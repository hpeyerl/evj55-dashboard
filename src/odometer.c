// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * odometer.c - ODO and TRIP distance (Linux only).
 *
 * Distance comes from the VSS pulse count when it is counting, else from
 * CAN speed while 0x510 is fresh. Both distances are saved to
 * odometer.txt in the trip recorder's directory every 10 s while they
 * change, and at once on a TRIP reset or an ODO set, through the
 * recorder's writer (it owns the card's read-write window). Without the
 * recorder they live in RAM only.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "can_parser.h"
#include "odometer.h"
#include "trip_log.h"
#include "vss_reader.h"

#define MI_TO_KM	1.609344
#define SAVE_MS		10000
#define CAN_FRESH_MS	1000
#define ODO_FILE	"odometer.txt"

volatile double	odo_req_set_km = -1.0;
volatile int	odo_req_trip_reset;

static double	s_odo_km, s_trip_km;
static double	s_vss_mi;
static uint32_t	s_prev_ms, s_save_ms;
static bool	s_dirty;

static void
odo_save(void)
{
	char buf[96];

	snprintf(buf, sizeof(buf), "odo_km %.3f\ntrip_km %.3f\n", s_odo_km,
	    s_trip_km);
	trip_log_save_file(ODO_FILE, buf);
	s_dirty = false;
}

void
odo_start(void)
{
	const char *dir;
	char path[512], key[16];
	FILE *f;
	double v;

	s_vss_mi = vss_miles();
	if ((dir = trip_log_dir()) == NULL) {
		printf("odo: no recorder, distances kept in RAM only\n");
		return;
	}
	snprintf(path, sizeof(path), "%s/%s", dir, ODO_FILE);
	if ((f = fopen(path, "r")) == NULL) {
		printf("odo: no %s, starting at 0\n", path);
		return;
	}
	while (fscanf(f, "%15s %lf", key, &v) == 2) {
		if (strcmp(key, "odo_km") == 0)
			s_odo_km = v;
		else if (strcmp(key, "trip_km") == 0)
			s_trip_km = v;
	}
	fclose(f);
	printf("odo: %.1f km, trip %.1f km\n", s_odo_km, s_trip_km);
}

void
odo_trip_reset(void)
{

	s_trip_km = 0.0;
	odo_save();
}

void
odo_set_km(double km)
{

	s_odo_km = km;
	odo_save();
}

void
odo_json(char *buf, int len)
{

	snprintf(buf, len, "{\"odo_km\":%.3f,\"trip_km\":%.3f}", s_odo_km,
	    s_trip_km);
}

void
odo_poll(uint32_t now)
{
	double vss, dkm;
	bool can_fresh;

	if (odo_req_trip_reset) {
		odo_req_trip_reset = 0;
		odo_trip_reset();
	}
	if (odo_req_set_km >= 0.0) {
		odo_set_km(odo_req_set_km);
		odo_req_set_km = -1.0;
	}

	vss = vss_miles();
	dkm = 0.0;
	if (vss > s_vss_mi)
		dkm = (vss - s_vss_mi) * MI_TO_KM;
	else if (s_prev_ms != 0 && now - s_prev_ms < 1000) {
		can_fresh = g_dash.last_ms_0x510 != 0 &&
		    now - g_dash.last_ms_0x510 < CAN_FRESH_MS;
		if (can_fresh && g_dash.speed > 0.0f)
			dkm = g_dash.speed * MI_TO_KM * (now - s_prev_ms) /
			    3600000.0;
	}
	s_vss_mi = vss;
	s_prev_ms = now;
	if (dkm > 0.0) {
		s_odo_km += dkm;
		s_trip_km += dkm;
		s_dirty = true;
	}

	g_dash.odo_total_miles = (float)(s_odo_km / MI_TO_KM);
	g_dash.trip_miles = (float)(s_trip_km / MI_TO_KM);

	if (s_dirty && now - s_save_ms >= SAVE_MS) {
		s_save_ms = now;
		odo_save();
	}
}
