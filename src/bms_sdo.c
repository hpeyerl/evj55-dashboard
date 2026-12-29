// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * bms_sdo.c - read PolyBMS over CAN SDO (node 5) and fill g_bms.
 *
 * Objects (evj55_contexts/BMS_SDO_CONTEXT.md): 0x2002 pack summary, 0x2020
 * pack detail, 0x2021 names. Names are read only when the set of
 * (source_id, addr) in 0x2020 changes. One cycle is ~50 segments, so it runs
 * in its own thread on its own socket and waits on each reply; the main loop
 * only picks up finished snapshots.
 */
#include "bms_sdo.h"
#include "bms_data.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <linux/can.h>
#include <linux/can/raw.h>

#define BMS_SDO_TX 0x605
#define BMS_SDO_RX 0x585
#define OBJ_SUMMARY 0x2002
#define OBJ_DETAIL 0x2020
#define OBJ_NAMES 0x2021
#define SUMMARY_LEN 36
#define PERIOD_MS 2000
#define REPLY_MS 200  /* per-reply timeout */
#define BUF_MAX 1024  /* PolyBMS SDO_BUF_MAX is 776 */
#define WIRE_LABEL 12 /* char[12] on the wire, NUL-padded */
#define ABORT_TIMEOUT 0x05040000u

struct name_src {
	uint8_t id;
	char label[BMS_LABEL_LEN];
};

struct name_mod {
	uint8_t id;
	uint8_t addr;
	char slave[BMS_LABEL_LEN];
};

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static bool s_active; /* BMS screen is showing */
static bool s_fresh;  /* s_snap not yet copied to g_bms */
static BmsData s_snap;

/* Reader thread only. */
static char s_ifname[IFNAMSIZ];
static uint8_t s_sum[BUF_MAX], s_det[BUF_MAX], s_names[BUF_MAX];
static struct name_src s_src[BMS_MAX_MODULES];
static struct name_mod s_nmod[BMS_MAX_MODULES];
static int s_nsrc, s_nnmod;

static uint16_t
le16(const uint8_t *p)
{

	return ((uint16_t)(p[0] | p[1] << 8));
}

static uint32_t
le32(const uint8_t *p)
{

	return ((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	    (uint32_t)p[3] << 24);
}

static uint32_t
now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000));
}

static void
sleep_ms(unsigned int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000;
	nanosleep(&ts, NULL);
}

/* Blocking CAN socket that only receives the BMS SDO replies. */
static int
open_socket(const char *ifname)
{
	struct can_filter flt;
	struct sockaddr_can addr;
	struct ifreq ifr;
	struct timeval tv;
	int s;

	s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
	if (s < 0)
		return (-1);
	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
	if (ioctl(s, SIOCGIFINDEX, &ifr) < 0)
		goto fail;
	flt.can_id = BMS_SDO_RX;
	flt.can_mask = CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG;
	if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_FILTER, &flt, sizeof(flt)) < 0)
		goto fail;
	tv.tv_sec = 0;
	tv.tv_usec = REPLY_MS * 1000;
	if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0)
		goto fail;
	memset(&addr, 0, sizeof(addr));
	addr.can_family = AF_CAN;
	addr.can_ifindex = ifr.ifr_ifindex;
	if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0)
		goto fail;
	return (s);
fail:
	close(s);
	return (-1);
}

static int
send_req(int fd, uint8_t cmd, uint16_t index, uint32_t data)
{
	struct can_frame fr;

	memset(&fr, 0, sizeof(fr));
	fr.can_id = BMS_SDO_TX;
	fr.can_dlc = 8;
	fr.data[0] = cmd;
	fr.data[1] = (uint8_t)(index & 0xff);
	fr.data[2] = (uint8_t)(index >> 8);
	fr.data[4] = (uint8_t)(data & 0xff);
	fr.data[5] = (uint8_t)(data >> 8);
	fr.data[6] = (uint8_t)(data >> 16);
	fr.data[7] = (uint8_t)(data >> 24);
	return (write(fd, &fr, sizeof(fr)) == (ssize_t)sizeof(fr) ? 0 : -1);
}

/* Next 8-byte reply, or -1 on timeout or error. */
static int
recv_reply(int fd, uint8_t *d)
{
	struct can_frame fr;

	for (;;) {
		if (read(fd, &fr, sizeof(fr)) != (ssize_t)sizeof(fr))
			return (-1);
		if (fr.can_id == BMS_SDO_RX && fr.can_dlc == 8)
			break;
	}
	memcpy(d, fr.data, 8);
	return (0);
}

/* Drop replies left over from a transfer that was given up on. */
static void
flush_replies(int fd)
{
	struct can_frame fr;

	while (recv(fd, &fr, sizeof(fr), MSG_DONTWAIT) > 0)
		;
}

/*
 * Segmented upload of `index` (subindex 0) into buf. Returns the length,
 * or -1. On failure the server is sent an abort so it drops the transfer.
 */
static int
sdo_upload(int fd, uint16_t index, uint8_t *buf, size_t cap)
{
	uint8_t d[8];
	uint32_t size, len, n;
	bool toggle;

	flush_replies(fd);
	if (send_req(fd, 0x40, index, 0) < 0 || recv_reply(fd, d) < 0)
		goto fail;
	if (d[0] == 0x80 || (d[0] & 0xe2) != 0x40 || le16(&d[1]) != index)
		goto fail;
	size = (d[0] & 0x01) ? le32(&d[4]) : 0;
	if (size > cap)
		goto fail;
	len = 0;
	toggle = false;
	for (;;) {
		if (send_req(fd, 0x60 | (toggle ? 0x10 : 0), 0, 0) < 0 ||
		    recv_reply(fd, d) < 0)
			goto fail;
		if ((d[0] & 0xe0) != 0x00 || ((d[0] & 0x10) != 0) != toggle)
			goto fail;
		n = 7 - ((d[0] >> 1) & 0x07);
		if (len + n > cap)
			goto fail;
		memcpy(buf + len, &d[1], n);
		len += n;
		if (d[0] & 0x01)
			break;
		toggle = !toggle;
	}
	if (size != 0 && len != size)
		goto fail;
	return ((int)len);
fail:
	send_req(fd, 0x80, index, ABORT_TIMEOUT);
	return (-1);
}

static void
copy_label(char *dst, const uint8_t *src)
{

	memcpy(dst, src, WIRE_LABEL);
	dst[WIRE_LABEL] = '\0';
}

/* Parse 0x2021 into the name tables. Returns 0, or -1 if malformed. */
static int
parse_names(const uint8_t *b, int len)
{
	int i, nm, ns, pos;

	if (len < 3 || b[0] != 1)
		return (-1);
	ns = b[1];
	pos = 2;
	if (ns > BMS_MAX_MODULES || pos + ns * (1 + WIRE_LABEL) + 1 > len)
		return (-1);
	for (i = 0; i < ns; i++) {
		s_src[i].id = b[pos];
		copy_label(s_src[i].label, &b[pos + 1]);
		pos += 1 + WIRE_LABEL;
	}
	nm = b[pos++];
	if (nm > BMS_MAX_MODULES || pos + nm * (2 + WIRE_LABEL) > len)
		return (-1);
	for (i = 0; i < nm; i++) {
		s_nmod[i].id = b[pos];
		s_nmod[i].addr = b[pos + 1];
		copy_label(s_nmod[i].slave, &b[pos + 2]);
		pos += 2 + WIRE_LABEL;
	}
	s_nsrc = ns;
	s_nnmod = nm;
	return (0);
}

static const struct name_mod *
find_mod(uint8_t id, uint8_t addr)
{
	int i;

	for (i = 0; i < s_nnmod; i++)
		if (s_nmod[i].id == id && s_nmod[i].addr == addr)
			return (&s_nmod[i]);
	return (NULL);
}

static const char *
find_src(uint8_t id)
{
	int i;

	for (i = 0; i < s_nsrc; i++)
		if (s_src[i].id == id)
			return (s_src[i].label);
	return ("");
}

/* True if the name tables cover exactly the modules in t. */
static bool
names_match(const BmsData *t)
{
	int m;

	if (t->numModules != s_nnmod)
		return (false);
	for (m = 0; m < t->numModules; m++)
		if (find_mod(t->modules[m].bus, t->modules[m].addr) == NULL)
			return (false);
	return (true);
}

static int16_t
deci_to_deg(int16_t v)
{

	return ((int16_t)((v + (v >= 0 ? 5 : -5)) / 10));
}

/*
 * Parse 0x2020 into t's modules. Pack-wide average temperature comes from
 * here too (0x2002 has only min and max). Returns 0, or -1 if malformed.
 */
static int
parse_detail(const uint8_t *b, int len, BmsData *t)
{
	BmsModule *bm;
	float tsum;
	int c, i, n, nc, nt, pos, tcount;
	int16_t tv;
	uint16_t mv;

	if (len < 8 || b[0] != 1)
		return (-1);
	n = b[1];
	t->cfgModules = b[2];
	pos = 8;
	tsum = 0.0f;
	tcount = 0;
	for (i = 0; i < n; i++) {
		if (pos + 8 > len)
			return (-1);
		nc = b[pos + 2];
		nt = b[pos + 3];
		if (pos + 8 + 2 * nt + 2 * nc > len)
			return (-1);
		if (t->numModules >= BMS_MAX_MODULES) {
			pos += 8 + 2 * nt + 2 * nc;
			continue;
		}
		bm = &t->modules[t->numModules++];
		bm->bus = b[pos];
		bm->addr = b[pos + 1];
		bm->faulted = b[pos + 4] != 0 || b[pos + 5] != 0;
		pos += 8;
		for (c = 0; c < nt; c++) {
			tv = (int16_t)le16(&b[pos + 2 * c]);
			if (c == 0)
				bm->t1 = deci_to_deg(tv);
			else if (c == 1)
				bm->t2 = deci_to_deg(tv);
			if (tv > -700) { /* PolyBMS: below -70 C = no sensor */
				tsum += tv / 10.0f;
				tcount++;
			}
		}
		pos += 2 * nt;
		bm->voltage = 0.0f;
		for (c = 0; c < nc; c++) {
			mv = le16(&b[pos + 2 * c]);
			bm->voltage += mv / 1000.0f;
			if (c < BMS_MAX_CELLS)
				bm->cells[c] = mv / 1000.0f;
		}
		bm->num_cells =
		    (uint8_t)(nc < BMS_MAX_CELLS ? nc : BMS_MAX_CELLS);
		pos += 2 * nc;
	}
	t->avgTemp = tcount > 0 ? tsum / tcount : 0.0f;
	return (0);
}

/* PolyBMS lists modules in discovery order; sort so each keeps its place. */
static int
module_cmp(const void *a, const void *b)
{
	const BmsModule *ma = (const BmsModule *)a;
	const BmsModule *mb = (const BmsModule *)b;

	if (ma->bus != mb->bus)
		return ((int)ma->bus - (int)mb->bus);
	return ((int)ma->addr - (int)mb->addr);
}

/* One full read of PolyBMS into t. Returns 0, or -1. */
static int
read_cycle(int fd, BmsData *t)
{
	const struct name_mod *nm;
	BmsModule *bm;
	int len, m;

	memset(t, 0, sizeof(*t));
	if (sdo_upload(fd, OBJ_SUMMARY, s_sum, sizeof(s_sum)) < SUMMARY_LEN)
		return (-1);
	len = sdo_upload(fd, OBJ_DETAIL, s_det, sizeof(s_det));
	if (len < 0 || parse_detail(s_det, len, t) < 0)
		return (-1);
	if (!names_match(t)) {
		len = sdo_upload(fd, OBJ_NAMES, s_names, sizeof(s_names));
		if (len < 0 || parse_names(s_names, len) < 0)
			return (-1);
	}

	t->packV = le32(&s_sum[0]) / 1000.0f;
	t->currentA = (int32_t)le32(&s_sum[4]) / 1000.0f;
	t->soc = le16(&s_sum[8]) / 10.0f;
	t->lowCell = le16(&s_sum[12]) / 1000.0f;
	t->highCell = le16(&s_sum[14]) / 1000.0f;
	t->faulted = le32(&s_sum[32]) != 0;
	for (m = 0; m < t->numModules; m++) {
		bm = &t->modules[m];
		if (bm->faulted)
			t->faulted = true;
		snprintf(bm->src, sizeof(bm->src), "%s", find_src(bm->bus));
		nm = find_mod(bm->bus, bm->addr);
		snprintf(bm->slave, sizeof(bm->slave), "%s",
		    nm != NULL ? nm->slave : "");
	}
	qsort(t->modules, t->numModules, sizeof(t->modules[0]), module_cmp);
	t->valid = true;
	return (0);
}

static void *
reader_thread(void *arg)
{
	BmsData t;
	uint32_t t0, el;
	int fd;
	bool active;

	(void)arg;
	fd = -1;
	for (;;) {
		pthread_mutex_lock(&s_lock);
		active = s_active;
		pthread_mutex_unlock(&s_lock);
		if (!active) {
			sleep_ms(100);
			continue;
		}
		if (fd < 0 && (fd = open_socket(s_ifname)) < 0) {
			sleep_ms(1000);
			continue;
		}
		t0 = now_ms();
		if (read_cycle(fd, &t) == 0) {
			pthread_mutex_lock(&s_lock);
			s_snap = t;
			s_fresh = true;
			pthread_mutex_unlock(&s_lock);
		} else if (errno == ENETDOWN || errno == ENODEV) {
			close(fd);
			fd = -1;
		}
		el = now_ms() - t0;
		if (el < PERIOD_MS)
			sleep_ms(PERIOD_MS - el);
	}
	return (NULL);
}

int
bms_sdo_start(const char *ifname)
{
	pthread_t th;

	snprintf(s_ifname, sizeof(s_ifname), "%s", ifname);
	if (pthread_create(&th, NULL, reader_thread, NULL) != 0)
		return (-1);
	pthread_detach(th);
	return (0);
}

void
bms_sdo_poll(uint32_t now, bool active)
{

	pthread_mutex_lock(&s_lock);
	s_active = active;
	if (s_fresh) {
		g_bms = s_snap;
		g_bms.last_update_ms = now;
		s_fresh = false;
	}
	pthread_mutex_unlock(&s_lock);
}
