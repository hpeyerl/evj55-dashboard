// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * trip_log.c - per-trip CSV recorder and event log (Linux only).
 *
 * A trip starts when the Zombie reports Run or Precharge (0x510 opmode)
 * and ends 10 s after it stops doing so or 0x510 goes silent. While a
 * trip is open the main loop formats one row of decoded values every
 * 100 ms (the Zombie CAN map rate) and queues it; a writer thread owns
 * the files, so SD latency never reaches the render loop. Rows are synced
 * about once a second, so a power cut loses about a second. A source that
 * has missed a few frames leaves its columns empty.
 *
 * Events (opmode, lasterr, derate bits, InvStat, a source going silent or
 * coming back, 12 V low) go to <trip>-events.csv while a trip is open.
 * Outside a trip they are held in RAM: a trip opening within a minute
 * takes them, otherwise they are appended to idle-<time>-events.csv.
 *
 * With a mount point given, the card stays read-only except while a trip
 * is open or idle events are being written, so a power cut while parked
 * can't touch it.
 *
 * Retention: before a trip opens (and every 10 minutes during one), the
 * oldest files go until the total fits MAX_BYTES and the filesystem has
 * MIN_FREE left. There is no age limit, so a wrong clock can't delete
 * anything.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "can_parser.h"
#include "trip_log.h"

#define ROW_MS 100
#define END_MS 10000 /* not running this long closes the trip */
#define CAN_STALE_MS 3000
#define SYNC_ROWS 10
#define EXPIRE_ROWS 6000 /* 10 minutes */
#define QLEN 256	 /* entries, ~25 s of rows */
#define LINE_LEN 384
#define MAX_BYTES (8ULL << 30)
#define MIN_FREE (64ULL << 20)
#define NAME_MAX_LEN 64
#define IDLE_BUF 32768 /* idle events held in RAM */
#define IDLE_FLUSH_S 60
#define AUX_LOW_V 11.8f
#define AUX_OK_V 12.2f
#define AUX_LOW_MS 2000

enum { Q_OPEN, Q_LINE, Q_CLOSE, Q_EVENT, Q_FILE };

struct qent {
	int kind;
	char text[LINE_LEN]; /* row, event, Q_OPEN name, Q_FILE "name\ntext" */
};

static const char header[] =
    "t_s,speed_kmh,motor_rpm,dir,opmode,potnom_pct,brake,torque,power_kw,"
    "udc_v,inv_udc_v,idc_a,soc_pct,cell_min_v,cell_max_v,bms_tmin_c,"
    "bms_tmax_c,motor_c,inverter_c,aux_c,uaux_v,range,gearfb,derate,"
    "lasterr,invstat,ax_g,ay_g,yaw_dps,dcdc_v,dcdc_a\n";
static const char ev_header[] = "time,t_s,source,event,detail\n";

/*
 * Sources: `stale_ms` blanks the columns, `silent_ms` logs an event.
 * Indexes are the S_* values below.
 */
enum {
	S_VCU1,
	S_VCU2,
	S_VCU4,
	S_VCU5,
	S_SOC,
	S_CELLS,
	S_IMU,
	S_DCDC,
	S_SHIFT,
	S_N
};

static const struct {
	const char *name;
	uint32_t stale_ms, silent_ms;
} src_tab[S_N] = {
    {"VCU 0x510", 500, 1000},
    {"VCU 0x511", 500, 1000},
    {"VCU 0x513", 500, 1000},
    {"VCU 0x514", 500, 1000},
    {"BMS 0x355", 2000, 5000},
    {"BMS 0x373", 2000, 5000},
    {"IMU 0x532", 200, 1000},
    {"DCDC", 2000, 5000},
    {"Shifter 0x312", 2000, 5000},
};

static const char *const opmodes[] = {"Off", "Run", "Precharge", "PchFail",
    "Charge", "Preheat"};
static const char *const derates[] = {"UDClimLow", "UDClimHigh", "IDClimLow",
    "IDClimHigh", "TempLim"};

static char s_dir[256];
static char s_mnt[256]; /* "" = don't remount */
static bool s_enabled;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cond = PTHREAD_COND_INITIALIZER;
static struct qent s_q[QLEN];
static int s_head, s_tail; /* tail = next to write */
static unsigned s_dropped;

/* main-loop state */
static bool s_active;
static uint32_t s_t0, s_next, s_last_live;
static bool s_heard[S_N];
static bool s_v5_init; /* 0x514 values seen once */
static int s_opmode, s_lasterr, s_derate, s_invstat;
static bool s_aux_low;
static uint32_t s_aux_low_since;

static bool
enqueue(int kind, const char *text)
{
	int next;
	bool ok;

	pthread_mutex_lock(&s_lock);
	next = (s_head + 1) % QLEN;
	ok = next != s_tail;
	if (ok) {
		s_q[s_head].kind = kind;
		snprintf(s_q[s_head].text, LINE_LEN, "%s", text);
		s_head = next;
		pthread_cond_signal(&s_cond);
	} else
		s_dropped++;
	pthread_mutex_unlock(&s_lock);
	return (ok);
}

bool
trip_log_name_ok(const char *name)
{
	size_t n;

	n = strlen(name);
	return (n > 9 && n < NAME_MAX_LEN &&
	    (strncmp(name, "trip-", 5) == 0 ||
		strncmp(name, "idle-", 5) == 0) &&
	    strcmp(name + n - 4, ".csv") == 0 && strchr(name, '/') == NULL);
}

struct tfile {
	char name[NAME_MAX_LEN];
	off_t size;
};

/* By the time in the name, so trip- and idle- files interleave. */
static int
tfile_cmp(const void *a, const void *b)
{

	return (strcmp(((const struct tfile *)a)->name + 5,
	    ((const struct tfile *)b)->name + 5));
}

/* Recorder files in s_dir, oldest first. Caller frees. */
static struct tfile *
list_trips(int *np)
{
	DIR *d;
	struct dirent *de;
	struct stat st;
	struct tfile *v, *nv;
	char path[512];
	int n, cap;

	*np = 0;
	if ((d = opendir(s_dir)) == NULL)
		return (NULL);
	v = NULL;
	n = cap = 0;
	while ((de = readdir(d)) != NULL) {
		if (!trip_log_name_ok(de->d_name))
			continue;
		snprintf(path, sizeof(path), "%s/%s", s_dir, de->d_name);
		if (stat(path, &st) != 0)
			continue;
		if (n == cap) {
			cap = cap ? 2 * cap : 64;
			if ((nv = realloc(v, cap * sizeof(*v))) == NULL)
				break;
			v = nv;
		}
		snprintf(v[n].name, NAME_MAX_LEN, "%.63s", de->d_name);
		v[n].size = st.st_size;
		n++;
	}
	closedir(d);
	if (v != NULL)
		qsort(v, n, sizeof(*v), tfile_cmp);
	*np = n;
	return (v);
}

static unsigned long long
free_bytes(void)
{
	struct statvfs vfs;

	if (statvfs(s_dir, &vfs) != 0)
		return (~0ULL);
	return ((unsigned long long)vfs.f_bavail * vfs.f_frsize);
}

/* Delete the oldest files, never `keep1` / `keep2`, until both limits fit. */
static void
expire(const char *keep1, const char *keep2)
{
	struct tfile *v;
	unsigned long long total, avail;
	char path[512];
	int i, n;

	v = list_trips(&n);
	total = 0;
	for (i = 0; i < n; i++)
		total += v[i].size;
	avail = free_bytes();
	for (i = 0; i < n && (total > MAX_BYTES || avail < MIN_FREE); i++) {
		if ((keep1 != NULL && strcmp(v[i].name, keep1) == 0) ||
		    (keep2 != NULL && strcmp(v[i].name, keep2) == 0))
			continue;
		snprintf(path, sizeof(path), "%s/%s", s_dir, v[i].name);
		if (unlink(path) == 0) {
			total -= v[i].size;
			avail = free_bytes();
			printf("trip: expired %s\n", v[i].name);
		}
	}
	free(v);
}

/* Remount s_mnt read-write (rw) or read-only. */
static void
remount(bool rw)
{
	unsigned long fl;

	if (s_mnt[0] == '\0')
		return;
	fl = MS_REMOUNT | MS_NOATIME | (rw ? 0 : MS_RDONLY);
	if (mount(NULL, s_mnt, NULL, fl, NULL) != 0)
		fprintf(stderr, "trip: remount %s %s: %s\n", s_mnt,
		    rw ? "rw" : "ro", strerror(errno));
}

/*
 * want ("trip-...csv") in out, or "trip-...-2.csv", "-3" and so on if
 * that exists: before the clock is set every boot starts at the same
 * time, so names can repeat and must never overwrite.
 */
static void
unique_name(const char *want, char *out, size_t len)
{
	struct stat st;
	char path[512];
	size_t n;
	int k;

	snprintf(out, len, "%.63s", want);
	n = strlen(want);
	for (k = 2; k < 1000; k++) {
		snprintf(path, sizeof(path), "%s/%s", s_dir, out);
		if (stat(path, &st) != 0)
			return;
		snprintf(out, len, "%.*s-%d.csv", (int)(n > 4 ? n - 4 : n),
		    want, k);
	}
}

static FILE *
open_file(const char *name, const char *mode, const char *hdr)
{
	char path[512];
	FILE *f;
	long pos;

	snprintf(path, sizeof(path), "%s/%.63s", s_dir, name);
	if ((f = fopen(path, mode)) == NULL) {
		fprintf(stderr, "trip: %s: %s\n", path, strerror(errno));
		return (NULL);
	}
	pos = ftell(f);
	if (hdr != NULL && pos <= 0)
		fputs(hdr, f);
	return (f);
}

static void
close_file(FILE *f)
{

	fflush(f);
	fsync(fileno(f));
	fclose(f);
}

/* Replace s_dir/name with text: temp file, fsync, rename, fsync the dir. */
static void
save_file(const char *name, const char *text, bool rw)
{
	char path[512], tmp[512];
	FILE *f;
	int dfd;

	snprintf(path, sizeof(path), "%s/%.63s", s_dir, name);
	snprintf(tmp, sizeof(tmp), "%s/.%.63s.tmp", s_dir, name);
	if (!rw)
		remount(true);
	if ((f = fopen(tmp, "w")) == NULL)
		fprintf(stderr, "trip: %s: %s\n", tmp, strerror(errno));
	else {
		fputs(text, f);
		close_file(f);
		if (rename(tmp, path) != 0)
			fprintf(stderr, "trip: %s: %s\n", path,
			    strerror(errno));
		if ((dfd = open(s_dir, O_RDONLY | O_DIRECTORY)) >= 0) {
			fsync(dfd);
			close(dfd);
		}
	}
	if (!rw)
		remount(false);
}

/* Idle events: writer-thread state. */
static char w_idle[IDLE_BUF];
static size_t w_idle_len;
static time_t w_idle_first;
static char w_idle_name[NAME_MAX_LEN]; /* "" = start a new file */

/* Append the held idle events, the card writable only meanwhile. */
static void
idle_flush(void)
{
	struct tm tm;
	FILE *f;

	if (w_idle_len == 0)
		return;
	if (w_idle_name[0] == '\0') {
		localtime_r(&w_idle_first, &tm);
		strftime(w_idle_name, sizeof(w_idle_name),
		    "idle-%Y%m%d-%H%M%S-events.csv", &tm);
	}
	remount(true);
	if ((f = open_file(w_idle_name, "a", ev_header)) != NULL) {
		fwrite(w_idle, 1, w_idle_len, f);
		close_file(f);
	}
	remount(false);
	w_idle_len = 0;
}

static void
idle_add(const char *line)
{
	size_t n;

	n = strlen(line);
	if (w_idle_len == 0)
		w_idle_first = time(NULL);
	if (w_idle_len + n > sizeof(w_idle))
		return; /* full until the next flush */
	memcpy(w_idle + w_idle_len, line, n);
	w_idle_len += n;
}

static void *
writer(void *arg)
{
	struct qent e;
	struct timespec ts;
	FILE *f, *fe;
	char name[NAME_MAX_LEN], ename[NAME_MAX_LEN], *nl;
	size_t n;
	int rows;
	bool got;

	(void)arg;
	f = fe = NULL;
	rows = 0;
	name[0] = ename[0] = '\0';
	for (;;) {
		pthread_mutex_lock(&s_lock);
		got = s_tail != s_head;
		if (!got) {
			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_sec += 1;
			pthread_cond_timedwait(&s_cond, &s_lock, &ts);
			got = s_tail != s_head;
		}
		if (got) {
			e = s_q[s_tail];
			s_tail = (s_tail + 1) % QLEN;
		}
		pthread_mutex_unlock(&s_lock);

		if (!got) {
			if (f == NULL && w_idle_len > 0 &&
			    time(NULL) - w_idle_first >= IDLE_FLUSH_S)
				idle_flush();
			continue;
		}

		switch (e.kind) {
		case Q_OPEN:
			if (f != NULL)
				close_file(f);
			if (fe != NULL)
				close_file(fe);
			remount(true);
			w_idle_name[0] = '\0';
			unique_name(e.text, name, sizeof(name));
			n = strlen(name);
			snprintf(ename, sizeof(ename), "%.*s-events.csv",
			    (int)(n > 4 ? n - 4 : n), name);
			expire(NULL, NULL);
			f = open_file(name, "w", header);
			fe = open_file(ename, "w", ev_header);
			if (fe != NULL) /* events held since the last trip */
				fwrite(w_idle, 1, w_idle_len, fe);
			w_idle_len = 0;
			if (f != NULL)
				printf("trip: recording %s/%s\n", s_dir, name);
			rows = 0;
			break;
		case Q_LINE:
			if (f == NULL)
				break;
			fputs(e.text, f);
			if (++rows % SYNC_ROWS == 0) {
				fflush(f);
				fdatasync(fileno(f));
				if (fe != NULL) {
					fflush(fe);
					fdatasync(fileno(fe));
				}
			}
			if (rows % EXPIRE_ROWS == 0)
				expire(name, ename);
			break;
		case Q_FILE:
			if ((nl = strchr(e.text, '\n')) != NULL) {
				*nl = '\0';
				save_file(e.text, nl + 1, f != NULL);
			}
			break;
		case Q_EVENT:
			if (fe != NULL)
				fputs(e.text, fe);
			else
				idle_add(e.text);
			break;
		case Q_CLOSE:
			if (f == NULL)
				break;
			close_file(f);
			f = NULL;
			if (fe != NULL)
				close_file(fe);
			fe = NULL;
			remount(false);
			printf("trip: closed after %d rows\n", rows);
			break;
		}
	}
	return (NULL);
}

/* Queue one event line; t_s is trip-relative, blank outside a trip. */
static void
event(uint32_t now, const char *src, const char *what, const char *detail)
{
	char line[LINE_LEN], ts[32], rel[16];
	struct tm tm;
	time_t t;

	t = time(NULL);
	localtime_r(&t, &tm);
	strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm);
	if (s_active)
		snprintf(rel, sizeof(rel), "%.1f", (now - s_t0) / 1000.0f);
	else
		rel[0] = '\0';
	snprintf(line, sizeof(line), "%s,%s,%s,%s,%s\n", ts, rel, src, what,
	    detail);
	enqueue(Q_EVENT, line);
}

static const char *
opmode_name(int m)
{

	return (m >= 0 && m < (int)(sizeof(opmodes) / sizeof(opmodes[0])) ?
		opmodes[m] :
		"?");
}

static uint32_t
src_last(int s)
{
	const DashData *d = &g_dash;

	switch (s) {
	case S_VCU1:
		return (d->last_ms_0x510);
	case S_VCU2:
		return (d->last_ms_0x511);
	case S_VCU4:
		return (d->last_ms_0x125);
	case S_VCU5:
		return (d->last_ms_0x514);
	case S_SOC:
		return (d->last_ms_0x355);
	case S_CELLS:
		return (d->last_ms_0x373);
	case S_IMU:
		return (d->last_ms_0x532);
	case S_DCDC:
		return (d->last_ms_dcdc);
	case S_SHIFT:
		return (d->last_ms_0x312);
	}
	return (0);
}

static bool
src_fresh(int s, uint32_t now, uint32_t ms)
{
	uint32_t last;

	last = src_last(s);
	return (last != 0 && now - last < ms);
}

static void
check_events(uint32_t now)
{
	const DashData *d = &g_dash;
	char buf[64];
	bool fresh;
	int s, b;

	for (s = 0; s < S_N; s++) {
		fresh = src_fresh(s, now, src_tab[s].silent_ms);
		if (fresh != s_heard[s])
			event(now, src_tab[s].name, fresh ? "heard" : "silent",
			    "");
		s_heard[s] = fresh;
	}

	if (s_heard[S_VCU1] && d->vcu_opmode != s_opmode) {
		if (s_opmode < 0)
			snprintf(buf, sizeof(buf), "%s",
			    opmode_name(d->vcu_opmode));
		else
			snprintf(buf, sizeof(buf), "%s->%s",
			    opmode_name(s_opmode), opmode_name(d->vcu_opmode));
		event(now, "VCU", "opmode", buf);
		s_opmode = d->vcu_opmode;
	}
	if (s_heard[S_VCU5]) {
		if (s_v5_init && d->vcu_lasterr != s_lasterr) {
			snprintf(buf, sizeof(buf), "%d", d->vcu_lasterr);
			event(now, "VCU", "lasterr", buf);
		}
		for (b = 0; s_v5_init && b < 5; b++)
			if ((d->vcu_derate ^ s_derate) & (1 << b))
				event(now, "VCU",
				    (d->vcu_derate & (1 << b)) ? "derate set" :
								 "derate clear",
				    derates[b]);
		if (s_v5_init && d->vcu_invstat != s_invstat) {
			snprintf(buf, sizeof(buf), "%d->%d", s_invstat,
			    d->vcu_invstat);
			event(now, "VCU", "invstat", buf);
		}
		s_lasterr = d->vcu_lasterr;
		s_derate = d->vcu_derate;
		s_invstat = d->vcu_invstat;
		s_v5_init = true;
	}

	if (!src_fresh(S_VCU2, now, src_tab[S_VCU2].stale_ms))
		s_aux_low_since = 0;
	else if (!s_aux_low && d->aux_volts < AUX_LOW_V) {
		if (s_aux_low_since == 0)
			s_aux_low_since = now;
		else if (now - s_aux_low_since >= AUX_LOW_MS) {
			s_aux_low = true;
			snprintf(buf, sizeof(buf), "%.2f V", d->aux_volts);
			event(now, "12V", "low", buf);
		}
	} else if (s_aux_low && d->aux_volts > AUX_OK_V) {
		s_aux_low = false;
		s_aux_low_since = 0;
		snprintf(buf, sizeof(buf), "%.2f V", d->aux_volts);
		event(now, "12V", "ok", buf);
	} else if (d->aux_volts >= AUX_LOW_V)
		s_aux_low_since = 0;
}

int
trip_log_start(const char *dir, const char *mnt)
{
	struct stat st;
	pthread_t th;

	if (dir == NULL || stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
		printf("trip: no recorder (%s missing)\n", dir ? dir : "dir");
		return (-1);
	}
	snprintf(s_dir, sizeof(s_dir), "%s", dir);
	snprintf(s_mnt, sizeof(s_mnt), "%s", mnt ? mnt : "");
	if (pthread_create(&th, NULL, writer, NULL) != 0)
		return (-1);
	pthread_detach(th);
	remount(false); /* in case a restart left it rw mid-trip */
	s_enabled = true;
	s_opmode = -1;
	event(0, "DASH", "start", "");
	printf("trip: recorder ready in %s\n", s_dir);
	return (0);
}

void
trip_log_save_file(const char *name, const char *text)
{
	char buf[LINE_LEN];

	if (!s_enabled)
		return;
	snprintf(buf, sizeof(buf), "%s\n%s", name, text);
	enqueue(Q_FILE, buf);
}

const char *
trip_log_dir(void)
{

	return (s_enabled ? s_dir : NULL);
}

/* Append ",<value>" to b, or "," alone if the source is stale. */
static void
put(char *b, size_t len, size_t *off, bool ok, const char *fmt, double v)
{
	int n;

	if (*off >= len)
		return;
	b[(*off)++] = ',';
	if (!ok || *off >= len)
		return;
	n = snprintf(b + *off, len - *off, fmt, v);
	if (n > 0)
		*off += (size_t)n;
}

static void
format_row(char *b, size_t len, uint32_t now)
{
	const DashData *d = &g_dash;
	bool f[S_N];
	size_t off;
	int s, n;

	for (s = 0; s < S_N; s++)
		f[s] = src_fresh(s, now, src_tab[s].stale_ms);
	n = snprintf(b, len, "%.1f", (now - s_t0) / 1000.0f);
	off = n > 0 ? (size_t)n : 0;
	put(b, len, &off, true, "%.1f", d->speed * 1.60934f);
	put(b, len, &off, f[S_VCU1], "%.0f", d->vcu_rpm);
	put(b, len, &off, f[S_VCU1], "%.0f", d->vcu_dir);
	put(b, len, &off, f[S_VCU1], "%.0f", d->vcu_opmode);
	put(b, len, &off, f[S_VCU2], "%.1f", d->vcu_potnom);
	put(b, len, &off, f[S_VCU2], "%.0f", d->vcu_brake);
	put(b, len, &off, f[S_VCU5], "%.0f", d->vcu_torque);
	put(b, len, &off, f[S_VCU1], "%.1f", d->power_kw);
	put(b, len, &off, f[S_VCU1], "%.1f", d->vcu_udc);
	put(b, len, &off, f[S_VCU5], "%.1f", d->vcu_inv_udc);
	put(b, len, &off, f[S_VCU2], "%.1f", d->vcu_idc);
	put(b, len, &off, f[S_SOC], "%.1f", d->soc_pct);
	put(b, len, &off, f[S_CELLS], "%.3f", d->bms_cell_min_v);
	put(b, len, &off, f[S_CELLS], "%.3f", d->bms_cell_max_v);
	put(b, len, &off, f[S_CELLS], "%.0f", d->bms_temp_min_c);
	put(b, len, &off, f[S_CELLS], "%.0f", d->bms_temp_max_c);
	put(b, len, &off, f[S_VCU4], "%.1f", d->motor_temp_c);
	put(b, len, &off, f[S_VCU4], "%.1f", d->inverter_temp_c);
	put(b, len, &off, f[S_VCU4], "%.1f", d->aux_temp_c);
	put(b, len, &off, f[S_VCU2], "%.2f", d->aux_volts);
	put(b, len, &off, f[S_VCU2], "%.0f", d->vcu_range);
	put(b, len, &off, f[S_VCU5], "%.0f", d->vcu_gearfb);
	put(b, len, &off, f[S_VCU5], "%.0f", d->vcu_derate);
	put(b, len, &off, f[S_VCU5], "%.0f", d->vcu_lasterr);
	put(b, len, &off, f[S_VCU5], "%.0f", d->vcu_invstat);
	put(b, len, &off, f[S_IMU], "%.3f", d->imu_ax_g);
	put(b, len, &off, f[S_IMU], "%.3f", d->imu_ay_g);
	put(b, len, &off, f[S_IMU], "%.1f", d->imu_yaw_dps);
	put(b, len, &off, f[S_DCDC], "%.1f", d->dcdc_volts);
	put(b, len, &off, f[S_DCDC], "%.1f", d->dcdc_amps);
	if (off + 1 < len) {
		b[off++] = '\n';
		b[off] = '\0';
	} else
		b[len - 1] = '\0';
}

void
trip_log_poll(uint32_t now)
{
	char line[LINE_LEN];
	struct tm tm;
	time_t t;
	bool live;

	if (!s_enabled)
		return;
	live = g_dash.last_ms_0x510 != 0 &&
	    now - g_dash.last_ms_0x510 < CAN_STALE_MS &&
	    (g_dash.vcu_opmode == 1 || g_dash.vcu_opmode == 2);
	if (live)
		s_last_live = now;

	if (!s_active && live) {
		t = time(NULL);
		localtime_r(&t, &tm);
		strftime(line, sizeof(line), "trip-%Y%m%d-%H%M%S.csv", &tm);
		if (enqueue(Q_OPEN, line)) {
			s_active = true;
			s_t0 = s_next = now;
		}
	}
	check_events(now);
	if (!s_active)
		return;
	if (now - s_last_live >= END_MS) {
		enqueue(Q_CLOSE, "");
		s_active = false;
		return;
	}

	if ((int32_t)(now - s_next) < 0)
		return;
	format_row(line, sizeof(line), now);
	enqueue(Q_LINE, line);
	s_next += ROW_MS;
	if ((int32_t)(now - s_next) > 1000) /* fell behind: resync */
		s_next = now + ROW_MS;
}

char *
trip_log_list_json(void)
{
	struct tfile *v;
	char *out;
	size_t len, off;
	int i, n;

	v = list_trips(&n);
	len = 32 + (size_t)n * (NAME_MAX_LEN + 48);
	if ((out = malloc(len)) == NULL) {
		free(v);
		return (NULL);
	}
	off = snprintf(out, len, "[");
	for (i = n - 1; i >= 0; i--) /* newest first */
		off += snprintf(out + off, len - off,
		    "%s{\"name\":\"%s\",\"bytes\":%lld}", i == n - 1 ? "" : ",",
		    v[i].name, (long long)v[i].size);
	snprintf(out + off, len - off, "]");
	free(v);
	return (out);
}
