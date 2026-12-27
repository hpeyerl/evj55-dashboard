// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * trip_log.c - per-trip CSV recorder (Linux only).
 *
 * A trip starts when the Zombie reports Run or Precharge (0x510 opmode)
 * and ends 10 s after it stops doing so or 0x510 goes silent. While a
 * trip is open the main loop formats one row of decoded values every
 * 100 ms (the Zombie CAN map rate) and queues it; a writer thread owns
 * the file, so SD latency never reaches the render loop. Rows are synced
 * about once a second, so a power cut loses about a second.
 *
 * With a mount point given, the card stays read-only except while a trip
 * is open, so a power cut while parked can't touch it.
 *
 * Files are <dir>/trip-YYYYmmdd-HHMMSS.csv. When a trip opens, files
 * older than 30 days are deleted (skipped while the clock is unset), then
 * the oldest go until the total fits the size cap.
 */
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "can_parser.h"
#include "trip_log.h"

#define ROW_MS		100
#define END_MS		10000	/* not running this long closes the trip */
#define CAN_STALE_MS	3000
#define SYNC_ROWS	10
#define QLEN		256	/* rows, ~25 s of backlog */
#define LINE_LEN	384
#define KEEP_DAYS	30
#define MAX_BYTES	(8ULL << 30)
#define CLOCK_SET	1767225600	/* 2026-01-01; earlier = clock unset */
#define NAME_MAX_LEN	64

enum { Q_OPEN, Q_LINE, Q_CLOSE };

struct qent {
	int	kind;
	char	text[LINE_LEN];	/* the row, or the file name for Q_OPEN */
};

static const char header[] =
    "t_s,speed_kmh,motor_rpm,dir,opmode,potnom_pct,brake,torque,power_kw,"
    "udc_v,inv_udc_v,idc_a,soc_pct,cell_min_v,cell_max_v,bms_tmin_c,"
    "bms_tmax_c,motor_c,inverter_c,aux_c,uaux_v,range,gearfb,derate,"
    "lasterr,invstat,ax_g,ay_g,yaw_dps\n";

static char		 s_dir[256];
static char		 s_mnt[256];	/* "" = don't remount */
static bool		 s_enabled;
static pthread_mutex_t	 s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t	 s_cond = PTHREAD_COND_INITIALIZER;
static struct qent	 s_q[QLEN];
static int		 s_head, s_tail;	/* tail = next to write */
static unsigned		 s_dropped;

/* main-loop state */
static bool		 s_active;
static uint32_t		 s_t0, s_next, s_last_live;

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
	return (n > 9 && n < NAME_MAX_LEN && strncmp(name, "trip-", 5) == 0 &&
	    strcmp(name + n - 4, ".csv") == 0 && strchr(name, '/') == NULL);
}

struct tfile {
	char	name[NAME_MAX_LEN];
	off_t	size;
	time_t	mtime;
};

static int
tfile_cmp(const void *a, const void *b)
{

	return (strcmp(((const struct tfile *)a)->name,
	    ((const struct tfile *)b)->name));
}

/* Trip files in s_dir, oldest first. Caller frees. */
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
		snprintf(v[n].name, NAME_MAX_LEN, "%s", de->d_name);
		v[n].size = st.st_size;
		v[n].mtime = st.st_mtime;
		n++;
	}
	closedir(d);
	if (v != NULL)
		qsort(v, n, sizeof(*v), tfile_cmp);
	*np = n;
	return (v);
}

static void
expire(void)
{
	struct tfile *v;
	unsigned long long total;
	char path[512];
	time_t now;
	int i, n;

	v = list_trips(&n);
	now = time(NULL);
	total = 0;
	for (i = 0; i < n; i++)
		total += v[i].size;
	for (i = 0; i < n; i++) {
		if ((now >= CLOCK_SET &&
		    v[i].mtime < now - KEEP_DAYS * 86400) || total > MAX_BYTES) {
			snprintf(path, sizeof(path), "%s/%s", s_dir, v[i].name);
			if (unlink(path) == 0) {
				total -= v[i].size;
				printf("trip: expired %s\n", v[i].name);
			}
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

static void *
writer(void *arg)
{
	struct qent e;
	FILE *f;
	char path[512];
	int rows;

	(void)arg;
	f = NULL;
	rows = 0;
	for (;;) {
		pthread_mutex_lock(&s_lock);
		while (s_tail == s_head)
			pthread_cond_wait(&s_cond, &s_lock);
		e = s_q[s_tail];
		s_tail = (s_tail + 1) % QLEN;
		pthread_mutex_unlock(&s_lock);

		switch (e.kind) {
		case Q_OPEN:
			if (f != NULL)
				fclose(f);
			remount(true);
			expire();
			snprintf(path, sizeof(path), "%s/%.63s", s_dir, e.text);
			if ((f = fopen(path, "w")) == NULL)
				fprintf(stderr, "trip: %s: %s\n", path,
				    strerror(errno));
			else {
				fputs(header, f);
				printf("trip: recording %s\n", path);
			}
			rows = 0;
			break;
		case Q_LINE:
			if (f == NULL)
				break;
			fputs(e.text, f);
			if (++rows % SYNC_ROWS == 0) {
				fflush(f);
				fdatasync(fileno(f));
			}
			break;
		case Q_CLOSE:
			if (f == NULL)
				break;
			fflush(f);
			fsync(fileno(f));
			fclose(f);
			f = NULL;
			remount(false);
			printf("trip: closed after %d rows\n", rows);
			break;
		}
	}
	return (NULL);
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
	remount(false);		/* in case a restart left it rw mid-trip */
	s_enabled = true;
	printf("trip: recorder ready in %s\n", s_dir);
	return (0);
}

const char *
trip_log_dir(void)
{

	return (s_enabled ? s_dir : NULL);
}

static void
format_row(char *b, size_t len, uint32_t now)
{
	const DashData *d = &g_dash;

	snprintf(b, len,
	    "%.1f,%.1f,%d,%d,%u,%.1f,%u,%d,%.1f,%.1f,%.1f,%.1f,%.1f,"
	    "%.3f,%.3f,%.0f,%.0f,%.1f,%.1f,%.1f,%.2f,%d,%u,%u,%u,%u,"
	    "%.3f,%.3f,%.1f\n",
	    (now - s_t0) / 1000.0f, d->speed * 1.60934f, d->vcu_rpm,
	    d->vcu_dir, d->vcu_opmode, d->vcu_potnom, d->vcu_brake,
	    d->vcu_torque, d->power_kw, d->vcu_udc, d->vcu_inv_udc,
	    d->vcu_idc, d->soc_pct, d->bms_cell_min_v, d->bms_cell_max_v,
	    d->bms_temp_min_c, d->bms_temp_max_c, d->motor_temp_c,
	    d->inverter_temp_c, d->aux_temp_c, d->aux_volts, d->vcu_range,
	    d->vcu_gearfb, d->vcu_derate, d->vcu_lasterr, d->vcu_invstat,
	    d->imu_ax_g, d->imu_ay_g, d->imu_yaw_dps);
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

	if (!s_active) {
		if (!live)
			return;
		t = time(NULL);
		localtime_r(&t, &tm);
		strftime(line, sizeof(line), "trip-%Y%m%d-%H%M%S.csv", &tm);
		if (!enqueue(Q_OPEN, line))
			return;
		s_active = true;
		s_t0 = s_next = now;
	} else if (now - s_last_live >= END_MS) {
		enqueue(Q_CLOSE, "");
		s_active = false;
		return;
	}

	if ((int32_t)(now - s_next) < 0)
		return;
	format_row(line, sizeof(line), now);
	enqueue(Q_LINE, line);
	s_next += ROW_MS;
	if ((int32_t)(now - s_next) > 1000)	/* fell behind: resync */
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
	for (i = n - 1; i >= 0; i--)	/* newest first */
		off += snprintf(out + off, len - off,
		    "%s{\"name\":\"%s\",\"bytes\":%lld}",
		    i == n - 1 ? "" : ",", v[i].name, (long long)v[i].size);
	snprintf(out + off, len - off, "]");
	free(v);
	return (out);
}
