// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  http_api.c - tiny HTTP control/status API for the Linux dashboard
//
//  A single background thread, minimal HTTP/1.1: remote navigation,
//  live state, screenshots, SIM pins, trip files, odometer. Screen
//  switches go through dashboard_ui_set_screen() (a thread-safe queue).
// =============================================================
#include "http_api.h"
#include "can_parser.h"
#include "dashboard_ui.h"
#include "cJSON.h"
#include "trip_log.h"
#include "odometer.h"

#include <pthread.h>
#include <sys/time.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>

#define FB_W 720 /* physical framebuffer, portrait, BGRX */
#define FB_H 1920
#define SHOT_W 1920 /* screenshot, landscape */
#define SHOT_H 720
#define BMP_HDR 54

volatile float http_sim_soc = NAN;
volatile float http_sim_kw = NAN;
volatile int http_sim_opmode = -1;
volatile int http_sim_charge;

/* Write all of buf; false on a short write. */
static bool
write_all(int fd, const unsigned char *buf, size_t len)
{
	ssize_t w;
	size_t off;

	for (off = 0; off < len; off += (size_t)w)
		if ((w = write(fd, buf + off, len - off)) <= 0)
			return (false);
	return (true);
}

static void
send_resp(int fd, const char *status, const char *ctype, const char *body)
{
	char hdr[256];
	int n;

	n = snprintf(hdr, sizeof(hdr),
	    "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
	    "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
	    status, ctype, strlen(body));
	if (write(fd, hdr, (size_t)n) >= 0)
		write_all(fd, (const unsigned char *)body, strlen(body));
}

static void
handle_status(int fd)
{
	const DashData *d = &g_dash;
	cJSON *o;
	char *js;

	o = cJSON_CreateObject();
	cJSON_AddNumberToObject(o, "soc", d->soc_pct);
	cJSON_AddNumberToObject(o, "speed", d->speed);
	cJSON_AddNumberToObject(o, "power_kw", d->power_kw);
	cJSON_AddNumberToObject(o, "pack_v", d->pack_volts);
	cJSON_AddNumberToObject(o, "vcu_udc", d->vcu_udc);
	cJSON_AddNumberToObject(o, "vcu_idc", d->vcu_idc);
	cJSON_AddNumberToObject(o, "rpm", d->vcu_rpm);
	cJSON_AddNumberToObject(o, "dir", d->vcu_dir);
	cJSON_AddNumberToObject(o, "opmode", d->vcu_opmode);
	cJSON_AddNumberToObject(o, "range", d->vcu_range);
	cJSON_AddNumberToObject(o, "motor_c", d->motor_temp_c);
	cJSON_AddNumberToObject(o, "inv_c", d->inverter_temp_c);
	cJSON_AddNumberToObject(o, "batt_c", d->batt_temp_c);
	cJSON_AddNumberToObject(o, "aux_v", d->aux_volts);
	cJSON_AddNumberToObject(o, "potnom", d->vcu_potnom);
	cJSON_AddBoolToObject(o, "brake", d->vcu_brake);
	cJSON_AddBoolToObject(o, "park", d->vcu_park);
	cJSON_AddNumberToObject(o, "cruise_state", d->cruise_state);
	cJSON_AddNumberToObject(o, "cruise_kph", d->cruise_kph);
	cJSON_AddNumberToObject(o, "gear", d->gear);
	cJSON_AddNumberToObject(o, "hl_mode", d->hl_mode);
	cJSON_AddNumberToObject(o, "mg_mode", d->mg_mode);
	cJSON_AddNumberToObject(o, "can_load", d->can_load_pct);
	cJSON_AddNumberToObject(o, "screen", dashboard_ui_get_screen());
	js = cJSON_PrintUnformatted(o);
	send_resp(fd, "200 OK", "application/json", js ? js : "{}");
	free(js);
	cJSON_Delete(o);
}

/* "screen=NAME" in the query -> *out; false if absent or unknown. */
static bool
parse_screen_q(const char *path, dash_screen_t *out)
{
	const char *q;

	if ((q = strstr(path, "screen=")) == NULL)
		return (false);
	q += 7;
	if (!strncasecmp(q, "home", 4))
		*out = DASH_SCREEN_HOME;
	else if (!strncasecmp(q, "settings", 8))
		*out = DASH_SCREEN_SETTINGS;
	else if (!strncasecmp(q, "status", 6) || !strncasecmp(q, "vcu", 3))
		*out = DASH_SCREEN_VCU;
	else if (!strncasecmp(q, "bms", 3))
		*out = DASH_SCREEN_BMS;
	else if (!strncasecmp(q, "charge", 6))
		*out = DASH_SCREEN_CHARGE;
	else
		return (false);
	return (true);
}

static void
handle_nav(int fd, const char *path)
{
	dash_screen_t scr;

	if (!parse_screen_q(path, &scr)) {
		send_resp(fd, "400 Bad Request", "application/json",
		    "{\"ok\":false,\"err\":\"screen=home|settings|status|vcu|bms|charge\"}");
		return;
	}
	dashboard_ui_set_screen(scr);
	send_resp(fd, "200 OK", "application/json", "{\"ok\":true}");
}

/* Set *v from "key=N" in the query; "key=auto" clears it back to NAN. */
static void
sim_param(const char *path, const char *key, volatile float *v)
{
	const char *q;

	if ((q = strstr(path, key)) == NULL)
		return;
	q += strlen(key);
	*v = strncasecmp(q, "auto", 4) ? strtof(q, NULL) : NAN;
}

static void
sim_fmt(char *buf, size_t len, float v)
{

	if (isnan(v))
		snprintf(buf, len, "\"auto\"");
	else
		snprintf(buf, len, "%g", v);
}

/*
 * GET /api/sim?soc=N&kw=N&opmode=N - pin SIM SoC % / power kW / Zombie
 * opmode; "auto" returns each to the simulated value.
 */
static void
handle_sim(int fd, const char *path)
{
	char soc[16], kw[16], body[96];
	const char *q;

	sim_param(path, "soc=", &http_sim_soc);
	sim_param(path, "kw=", &http_sim_kw);
	if ((q = strstr(path, "opmode=")) != NULL)
		http_sim_opmode =
		    strncasecmp(q + 7, "auto", 4) ? atoi(q + 7) : -1;
	if ((q = strstr(path, "charge=")) != NULL)
		http_sim_charge = atoi(q + 7);
	sim_fmt(soc, sizeof(soc), http_sim_soc);
	sim_fmt(kw, sizeof(kw), http_sim_kw);
	snprintf(body, sizeof(body),
	    "{\"soc\":%s,\"kw\":%s,\"opmode\":%d,\"charge\":%d}", soc, kw,
	    http_sim_opmode, http_sim_charge);
	send_resp(fd, "200 OK", "application/json", body);
}

/*
 * GET /api/odo[?trip=reset][?set=KM] - ODO / TRIP km; reset TRIP or set
 * ODO (applied by the main loop, so the reply may show the old value).
 */
static void
handle_odo(int fd, const char *path)
{
	char body[96];
	const char *q;

	if (strstr(path, "trip=reset") != NULL)
		odo_req_trip_reset = 1;
	if ((q = strstr(path, "set=")) != NULL && strtod(q + 4, NULL) >= 0.0)
		odo_req_set_km = strtod(q + 4, NULL);
	odo_json(body, sizeof(body));
	send_resp(fd, "200 OK", "application/json", body);
}

/*
 * GET /api/trips - recorded trips, newest first.
 * GET /api/trips/NAME - one file as CSV (a trip still recording is sent
 * as far as it has been written).
 */
static void
handle_trips(int fd, const char *path)
{
	char hdr[256], buf[8192], fpath[512];
	const char *name, *dir;
	struct stat st;
	char *json;
	off_t left;
	ssize_t n;
	int f, hn;

	if ((dir = trip_log_dir()) == NULL) {
		send_resp(fd, "404 Not Found", "application/json",
		    "{\"ok\":false,\"err\":\"recorder off\"}");
		return;
	}
	if (strncmp(path, "/api/trips/", 11) != 0) {
		json = trip_log_list_json();
		send_resp(fd, json ? "200 OK" : "500 Internal Server Error",
		    "application/json", json ? json : "[]");
		free(json);
		return;
	}
	name = path + 11;
	snprintf(fpath, sizeof(fpath), "%s/%s", dir, name);
	if (!trip_log_name_ok(name) || (f = open(fpath, O_RDONLY)) < 0) {
		send_resp(fd, "404 Not Found", "text/plain", "no such trip\n");
		return;
	}
	fstat(f, &st);
	hn = snprintf(hdr, sizeof(hdr),
	    "HTTP/1.1 200 OK\r\nContent-Type: text/csv\r\nContent-Length: %lld\r\n"
	    "Content-Disposition: attachment; filename=\"%s\"\r\n"
	    "Connection: close\r\n\r\n",
	    (long long)st.st_size, name);
	if (write(fd, hdr, (size_t)hn) < 0) {
		close(f);
		return;
	}
	for (left = st.st_size; left > 0; left -= n) {
		n = read(f, buf,
		    left < (off_t)sizeof(buf) ? (size_t)left : sizeof(buf));
		if (n <= 0 || write(fd, buf, (size_t)n) != n)
			break;
	}
	close(f);
}

static void
put_le(unsigned char *p, uint32_t v, int bytes)
{
	int i;

	for (i = 0; i < bytes; i++)
		p[i] = (unsigned char)(v >> (8 * i));
}

/*
 * GET /api/screenshot[?screen=NAME] - /dev/fb0 rotated to landscape, as a
 * 24-bit BMP (no deps; browsers show it).
 */
static void
handle_screenshot(int fd, const char *path)
{
	const size_t fbsz = (size_t)FB_W * FB_H * 4;
	const size_t rowsz = SHOT_W * 3; /* 5760, already 4-aligned */
	const size_t pixsz = rowsz * SHOT_H;
	const size_t filesz = BMP_HDR + pixsz;
	const unsigned char *src;
	unsigned char *fb, *bmp, *drow;
	dash_screen_t scr;
	char hdr[256];
	ssize_t rd;
	int f, hn, r, xo, fx;

	if (parse_screen_q(path, &scr)) {
		dashboard_ui_set_screen(scr);
		usleep(150 * 1000); /* let the UI thread render it */
	}
	fb = (unsigned char *)malloc(fbsz);
	bmp = (unsigned char *)calloc(1, filesz);
	if (fb == NULL || bmp == NULL) {
		free(fb);
		free(bmp);
		send_resp(fd, "500 Internal Server Error", "text/plain", "oom");
		return;
	}
	f = open("/dev/fb0", O_RDONLY);
	rd = f >= 0 ? read(f, fb, fbsz) : -1;
	if (f >= 0)
		close(f);
	if (rd != (ssize_t)fbsz) {
		free(fb);
		free(bmp);
		send_resp(fd, "500 Internal Server Error", "text/plain",
		    "fb read failed");
		return;
	}

	bmp[0] = 'B';
	bmp[1] = 'M';
	put_le(bmp + 2, (uint32_t)filesz, 4);
	put_le(bmp + 10, BMP_HDR, 4); /* pixel data offset */
	put_le(bmp + 14, 40, 4);      /* info header size */
	put_le(bmp + 18, SHOT_W, 4);
	put_le(bmp + 22, SHOT_H, 4); /* positive = bottom-up */
	put_le(bmp + 26, 1, 2);	     /* planes */
	put_le(bmp + 28, 24, 2);     /* bits per pixel */
	put_le(bmp + 34, (uint32_t)pixsz, 4);

	/*
	 * 90 deg CCW: out(xo, yo) = fb(FB_W - 1 - yo, xo). BMP rows run
	 * bottom-up, BGR; the fb is BGRX, so 3 bytes copy straight over.
	 */
	for (r = 0; r < SHOT_H; r++) {
		drow = bmp + BMP_HDR + (size_t)r * rowsz;
		fx = FB_W - 1 - (SHOT_H - 1 - r);
		for (xo = 0; xo < SHOT_W; xo++) {
			src = fb + ((size_t)xo * FB_W + fx) * 4;
			memcpy(drow + xo * 3, src, 3);
		}
	}
	free(fb);

	hn = snprintf(hdr, sizeof(hdr),
	    "HTTP/1.1 200 OK\r\nContent-Type: image/bmp\r\nContent-Length: %zu\r\n"
	    "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
	    filesz);
	if (write(fd, hdr, (size_t)hn) > 0)
		write_all(fd, bmp, filesz);
	free(bmp);
}

static void
handle(int c, const char *path)
{

	if (!strncmp(path, "/api/status", 11))
		handle_status(c);
	else if (!strncmp(path, "/api/screenshot", 15))
		handle_screenshot(c, path);
	else if (!strncmp(path, "/api/nav", 8))
		handle_nav(c, path);
	else if (!strncmp(path, "/api/sim", 8))
		handle_sim(c, path);
	else if (!strncmp(path, "/api/trips", 10))
		handle_trips(c, path);
	else if (!strncmp(path, "/api/odo", 8))
		handle_odo(c, path);
	else
		send_resp(c, "200 OK", "text/plain",
		    "EV Dashboard API\n"
		    "  GET /api/status                   live values (JSON)\n"
		    "  GET /api/nav?screen=NAME          home|settings|status|vcu|bms\n"
		    "  GET /api/screenshot[?screen=NAME] framebuffer as BMP\n"
		    "  GET /api/sim?soc=N&kw=N&opmode=N  pin SIM values (N|auto)\n"
		    "  GET /api/trips[/NAME]             recorded trips / one as CSV\n"
		    "  GET /api/odo[?trip=reset|?set=KM] ODO / TRIP km\n");
}

static void *
server_thread(void *arg)
{
	/*
	 * One thread serves everyone: a client that stops sending or reading
	 * must not block it, so both directions time out.
	 */
	struct timeval rcv_to = {2, 0}, snd_to = {5, 0};
	struct sockaddr_in a;
	char buf[1024], method[8], path[512];
	ssize_t n;
	int port, s, c, one;

	port = (int)(intptr_t)arg;
	signal(SIGPIPE, SIG_IGN);
	if ((s = socket(AF_INET, SOCK_STREAM, 0)) < 0)
		return (NULL);
	one = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = INADDR_ANY;
	a.sin_port = htons((uint16_t)port);
	if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
		fprintf(stderr, "http_api: bind :%d failed\n", port);
		close(s);
		return (NULL);
	}
	listen(s, 8);
	printf("http api: listening on :%d\n", port);

	for (;;) {
		if ((c = accept(s, NULL, NULL)) < 0)
			continue;
		setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rcv_to, sizeof(rcv_to));
		setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &snd_to, sizeof(snd_to));
		if ((n = read(c, buf, sizeof(buf) - 1)) > 0) {
			buf[n] = '\0';
			method[0] = path[0] = '\0';
			sscanf(buf, "%7s %511s", method, path);
			handle(c, path);
		}
		close(c);
	}
	return (NULL);
}

void
http_api_start(int port)
{
	pthread_t t;

	if (pthread_create(&t, NULL, server_thread, (void *)(intptr_t)port) ==
	    0)
		pthread_detach(t);
}
