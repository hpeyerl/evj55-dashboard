// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * sim.c - DASH_SIM data for bench work (Linux only).
 *
 * A repeating drive: stopped, a full-throttle launch past 100 km/h, a
 * slalom, a hard stop. Speed, power and the IMU G values follow it; SoC
 * and the temperatures sweep. GET /api/sim can pin SoC and power, or
 * plug in: charge=1 charging, 2 plugged with no pilot, 3 pilot but no AC.
 */
#include <math.h>
#include <stdlib.h>

#include "bms_data.h"
#include "can_parser.h"
#include "http_api.h"
#include "sim.h"

#define G 9.81f
#define MASS_KG 2600.0f
#define MS_TO_MPH 2.23694f
#define STOP_MS 3000
#define SLALOM_MS 10000

enum { PH_STOP, PH_LAUNCH, PH_SLALOM, PH_BRAKE };

static int phase = PH_STOP;
static uint32_t phase_t0, last_ms;
static float v; /* m/s */

static float
noise(float amp)
{

	return (amp * ((float)rand() / RAND_MAX * 2.0f - 1.0f));
}

static float chg_soc = -1.0f; /* the charge session's SoC */

/*
 * Parked and plugged in, overriding the drive: a 6 kW AC charge that
 * tapers and ends at Voltspnt (395 V), or the two "no power" cases.
 */
static void
sim_charge(uint32_t now, float dt)
{
	const float target = 395.0f;
	float pack_v, amps;
	int mode;

	mode = http_sim_charge;
	phase = PH_STOP;
	phase_t0 = now;
	v = 0.0f;
	if (chg_soc < 0.0f)
		chg_soc = g_dash.soc_pct;
	pack_v = 330.0f + 0.7f * chg_soc;
	amps = 0.0f;
	if (mode == 1 && pack_v < target)
		amps = fminf(16.0f, (target - pack_v) * 2.0f + 0.6f);
	chg_soc = fminf(100.0f,
	    chg_soc + amps * pack_v * dt / 3600.0f / 42200.0f * 100.0f * 20.0f);

	g_dash.speed = 0.0f;
	g_dash.vcu_rpm = 0;
	g_dash.soc_pct = chg_soc;
	g_dash.pack_volts = g_dash.vcu_udc = pack_v;
	g_dash.pack_amps = -amps;
	g_dash.power_kw = -amps * pack_v / 1000.0f;
	g_dash.vcu_opmode = (mode == 1 && amps > 0.0f) || mode == 3 ? 4 : 0;
	g_dash.pp_state = 1;
	g_dash.cp_state = mode == 2 ? 1 : 3;
	g_dash.chassis_flags = mode == 2 ? 0 : 0x02;
	g_dash.evse_amps = 32;
	g_dash.last_ms_0x530 = now;
	g_dash.chg_volts = pack_v;
	g_dash.chg_amps = amps;
	g_dash.chg_status = mode == 3 ? 0x04 : 0;
	g_dash.last_ms_chg = now;
	g_dash.chg_voltspnt = target;
}

void
sim_step(uint32_t now)
{
	float dt, t, ax, ay, kw;

	if (last_ms == 0)
		last_ms = phase_t0 = now;
	dt = (now - last_ms) / 1000.0f;
	last_ms = now;
	t = (now - phase_t0) / 1000.0f;
	ax = ay = 0.0f;

	switch (phase) {
	case PH_STOP:
		v = 0.0f;
		if (now - phase_t0 >= STOP_MS) {
			phase = PH_LAUNCH;
			phase_t0 = now;
		}
		break;
	case PH_LAUNCH:
		ax = 0.42f * (1.0f - v / 40.0f);
		if (v >= 31.0f) {
			phase = PH_SLALOM;
			phase_t0 = now;
		}
		break;
	case PH_SLALOM:
		ay = 0.45f * sinf(2.0f * (float)M_PI * t / 3.5f);
		if (now - phase_t0 >= SLALOM_MS) {
			phase = PH_BRAKE;
			phase_t0 = now;
		}
		break;
	case PH_BRAKE:
		ax = -0.55f;
		if (v <= 0.0f) {
			phase = PH_STOP;
			phase_t0 = now;
		}
		break;
	}
	v += ax * G * dt;
	if (v < 0.0f)
		v = 0.0f;
	if (v > 0.0f) {
		ax += noise(0.015f);
		ay += noise(0.015f);
	}

	/* traction + aero + rolling, regen capped like a real pack would be */
	kw = (MASS_KG * ax * G * v + 0.5f * 1.2f * 0.9f * 3.0f * v * v * v +
		 0.015f * MASS_KG * G * v) /
	    1000.0f;
	kw = fmaxf(-80.0f, fminf(200.0f, kw));

	t = now / 1000.0f;
	g_dash.speed = v * MS_TO_MPH;
	g_dash.power_kw = isnan(http_sim_kw) ? kw : http_sim_kw;
	g_dash.soc_pct = isnan(http_sim_soc) ?
	    50.0f + 45.0f * sinf(t * 0.015f) :
	    http_sim_soc;
	g_dash.pack_volts = 390.0f + 10.0f * sinf(t * 0.01f);
	g_dash.pack_amps = g_dash.power_kw * 1000.0f / g_dash.pack_volts;
	g_dash.inverter_temp_c = 40.0f + 20.0f * sinf(t * 0.0075f);
	g_dash.motor_temp_c = 60.0f + 30.0f * sinf(t * 0.01f);
	g_dash.batt_temp_c = 25.0f + 10.0f * sinf(t * 0.005f);
	g_dash.aux_volts = 13.5f + 0.5f * sinf(t * 0.02f);
	g_dash.gear = 3;
	g_bms.cfgModules = 8; /* the eco pane's range */
	g_dash.dcdc_volts = g_dash.aux_volts;
	g_dash.dcdc_amps = 25.0f + 15.0f * sinf(t * 0.05f) +
	    (phase == PH_BRAKE ? 20.0f : 0.0f);
	g_dash.dcdc_temp_c = 35.0f;
	g_dash.last_ms_dcdc = now;
	g_dash.last_ms_0x511 = g_dash.last_ms_0x125 = g_dash.last_ms_0x514 =
	    now;
	g_dash.last_ms_0x355 = g_dash.last_ms_0x373 = g_dash.last_ms_0x356 =
	    now;
	g_dash.last_ms_0x312 = now;
	g_dash.last_ms_any = now; /* "CAN is alive" for the readout dimming */
	/* Run (temps not greyed) unless /api/sim pins it, e.g. 0 to end a trip */
	g_dash.vcu_opmode = http_sim_opmode >= 0 ? (uint8_t)http_sim_opmode : 1;
	g_dash.last_ms_0x510 = now; /* the trip recorder keys on 0x510 */
	g_dash.vcu_rpm = (int16_t)(v * MS_TO_MPH / 0.0085f);
	g_dash.vcu_dir = 1;
	g_dash.vcu_potnom = phase == PH_LAUNCH ? 100.0f :
	    phase == PH_SLALOM		       ? 25.0f :
						 0.0f;
	g_dash.vcu_brake = phase == PH_BRAKE;
	g_dash.vcu_torque = (int16_t)(g_dash.vcu_potnom * 30.0f);
	g_dash.vcu_udc = g_dash.pack_volts - g_dash.pack_amps * 0.05f;
	g_dash.vcu_inv_udc = g_dash.vcu_udc - 1.5f;
	g_dash.vcu_idc = -g_dash.pack_amps; /* Zombie: - = discharging */
	g_dash.vcu_range = 1;
	g_dash.vcu_gearfb = 1;
	g_dash.vcu_invstat = 1;
	g_dash.bms_cell_min_v =
	    3.40f + g_dash.soc_pct * 0.007f - g_dash.pack_amps * 0.0004f;
	g_dash.bms_cell_max_v = g_dash.bms_cell_min_v + 0.03f;
	g_dash.bms_temp_min_c = 18.0f;
	g_dash.bms_temp_max_c = 22.0f;
	g_dash.imu_ax_g = ax;
	g_dash.imu_ay_g = ay;
	g_dash.imu_yaw_dps = v > 0.5f ? ay * G / v * 57.3f : 0.0f;
	g_dash.imu_flags = IMU_FLAG_OK | IMU_FLAG_CAL;
	g_dash.last_ms_0x532 = now;
	if (http_sim_charge > 0)
		sim_charge(now, dt);
	else
		chg_soc = -1.0f;
}
