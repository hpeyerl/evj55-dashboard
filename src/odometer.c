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
 *
 * Range: SoC x modules x PACK_KWH_PER_MODULE x km/kWh. The km/kWh is a
 * running figure over about the last EFF_WINDOW_KM of driving (net pack
 * energy while the Zombie is in Run, regen subtracts), saved with the
 * distances; EFF_DEFAULT until EFF_MIN_KM have been driven.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "bms_data.h"
#include "can_parser.h"
#include "can_signals.h"
#include "odometer.h"
#include "trip_log.h"
#include "vss_reader.h"

#define MI_TO_KM	1.609344
#define SAVE_MS		10000
#define CAN_FRESH_MS	1000
#define ODO_FILE	"odometer.txt"
#define EFF_WINDOW_KM	100.0
#define EFF_MIN_KM	10.0
#define EFF_DEFAULT	3.5	/* km/kWh, a guess until there is data */
#define SOC_FRESH_MS	5000

volatile double	odo_req_set_km = -1.0;
volatile int	odo_req_trip_reset;

static double	s_odo_km, s_trip_km;
static double	s_eff_km, s_eff_kwh;	/* running efficiency window */
static double	s_vss_mi;
static uint32_t	s_prev_ms, s_save_ms;
static bool	s_dirty;

static void
odo_save(void)
{
	char buf[96];

	snprintf(buf, sizeof(buf),
	    "odo_km %.3f\ntrip_km %.3f\neff_km %.3f\neff_kwh %.4f\n",
	    s_odo_km, s_trip_km, s_eff_km, s_eff_kwh);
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
		else if (strcmp(key, "eff_km") == 0)
			s_eff_km = v;
		else if (strcmp(key, "eff_kwh") == 0)
			s_eff_kwh = v;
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

/* Running km/kWh, or EFF_DEFAULT with too little data. */
static double
odo_km_per_kwh(void)
{

	if (s_eff_km < EFF_MIN_KM || s_eff_kwh <= 0.0)
		return (EFF_DEFAULT);
	return (s_eff_km / s_eff_kwh);
}

/* Range in km, or -1 without a fresh SoC or a module count. */
static double
odo_range_km(uint32_t now)
{
	int nmod;

	nmod = g_bms.numModules ? g_bms.numModules : g_bms.cfgModules;
	if (nmod <= 0 || g_dash.last_ms_0x355 == 0 ||
	    now - g_dash.last_ms_0x355 >= SOC_FRESH_MS)
		return (-1.0);
	return (g_dash.soc_pct / 100.0 * nmod * PACK_KWH_PER_MODULE *
	    odo_km_per_kwh());
}

void
odo_json(char *buf, int len)
{

	snprintf(buf, len,
	    "{\"odo_km\":%.3f,\"trip_km\":%.3f,\"km_per_kwh\":%.2f}",
	    s_odo_km, s_trip_km, odo_km_per_kwh());
}

void
odo_poll(uint32_t now)
{
	double vss, dkm, dkwh, range;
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
	dkm = dkwh = 0.0;
	can_fresh = g_dash.last_ms_0x510 != 0 &&
	    now - g_dash.last_ms_0x510 < CAN_FRESH_MS;
	if (vss > s_vss_mi)
		dkm = (vss - s_vss_mi) * MI_TO_KM;
	else if (s_prev_ms != 0 && now - s_prev_ms < 1000 && can_fresh &&
	    g_dash.speed > 0.0f)
		dkm = g_dash.speed * MI_TO_KM * (now - s_prev_ms) / 3600000.0;
	if (s_prev_ms != 0 && now - s_prev_ms < 1000 && can_fresh &&
	    g_dash.vcu_opmode == 1)
		dkwh = g_dash.power_kw * (now - s_prev_ms) / 3600000.0;
	s_vss_mi = vss;
	s_prev_ms = now;
	if (dkm > 0.0) {
		s_odo_km += dkm;
		s_trip_km += dkm;
		s_dirty = true;
	}
	s_eff_km += dkm;
	s_eff_kwh += dkwh;
	if (s_eff_km > EFF_WINDOW_KM) {		/* keep the ratio, drop the oldest */
		s_eff_kwh *= EFF_WINDOW_KM / s_eff_km;
		s_eff_km = EFF_WINDOW_KM;
	}
	range = odo_range_km(now);
	g_dash.range_dist = range < 0.0 ? -1.0f : (float)(range / MI_TO_KM);

	g_dash.odo_total_miles = (float)(s_odo_km / MI_TO_KM);
	g_dash.trip_miles = (float)(s_trip_km / MI_TO_KM);

	if (s_dirty && now - s_save_ms >= SAVE_MS) {
		s_save_ms = now;
		odo_save();
	}
}
