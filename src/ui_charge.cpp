// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_charge.cpp - charging screen: shown instead of home while the
//  J1772 plug is in and the truck is not driving.
//
//  SoC, the charge target (the Zombie's Voltspnt, a voltage: it ends an
//  AC charge at udc >= Voltspnt and idc <= IdcTerm), power and amps in
//  against the station's limit, kWh this session, a time-to-target
//  estimate from the pack voltage's slope, and one status line.
//
//  Sources: chassis_ecu 0x530 (PP, CP, station amps, PWM), the Dilong
//  OBC's Elcon status 0x18FF50E5 (output V / A, status), Zombie opmode
//  (0x510, 4 = Charge) and Voltspnt (SDO read-back).
// =============================================================
#include "dashboard_ui.h"
#include "dashboard_ui_priv.h"
#include "esp_timer.h"
#include "lvgl.h"
#include <math.h>
#include <stdio.h>
#include <time.h>

LV_FONT_DECLARE(lv_font_montserrat_150)

#define SRC_STALE_MS 3000
#define NOAC_MS 10000 /* pilot says charge, no current this long */
#define ETA_PTS 10    /* pack-V samples, one a minute */
#define ETA_PT_MS 60000
#define CHG_MIN_A 0.5f /* below this the OBC is not charging */

/* chassis_ecu 0x530 B3 / B4 */
enum { CP_NONE, CP_A, CP_B, CP_C, CP_D, CP_ERR };
enum { PP_OPEN, PP_PLUG, PP_LATCH, PP_ERR };

/* Elcon status byte (B4) bits, from the Elcon protocol (unverified here) */
#define ELCON_HW_FAIL 0x01
#define ELCON_OVERTEMP 0x02
#define ELCON_AC_WRONG 0x04
#define ELCON_COMM 0x10

#define CLR_OK lv_color_hex(0x5EF0B0)

static lv_obj_t *s_scr;
static lv_obj_t *s_soc, *s_bar, *s_pack, *s_status, *s_clock;
static lv_obj_t *s_kw, *s_amps, *s_kwh, *s_eta;

static struct {
	bool plugged; /* last update's view */
	uint32_t prev_ms, noac_since, eta_ms;
	double kwh;	  /* this session */
	float v[ETA_PTS]; /* pack V, oldest first once full */
	int nv;
} cs;

static bool
fresh(uint32_t last, uint32_t now)
{

	return (last != 0 && now - last < SRC_STALE_MS);
}

static uint32_t
now_ms(void)
{

	return ((uint32_t)(esp_timer_get_time() / 1000));
}

/* Plug in and not driving: the charging screen applies. */
bool
ui_charge_wanted(const DashData *d)
{
	uint32_t now;

	now = now_ms();
	if (d->vcu_opmode == 1 && d->speed > 0.5f) /* Run, moving */
		return (false);
	if (fresh(d->last_ms_0x530, now) &&
	    (d->pp_state == PP_PLUG || d->pp_state == PP_LATCH))
		return (true);
	return (fresh(d->last_ms_0x510, now) && d->vcu_opmode == 4);
}

/* A caption over a value, centered on cx. Returns the value label. */
static lv_obj_t *
stat(lv_obj_t *p, const char *cap, lv_coord_t cx, lv_coord_t y)
{
	lv_obj_t *c, *v;

	c = make_label(p, cap, CLR_TEXT_MID, &lv_font_montserrat_14);
	lv_obj_set_width(c, 360);
	lv_obj_set_style_text_align(c, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(c, cx - 180, y);
	v = make_label(p, "--", CLR_TEXT_BRIGHT, &lv_font_montserrat_48);
	lv_obj_set_width(v, 360);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(v, cx - 180, y + 22);
	return (v);
}

lv_obj_t *
ui_charge_screen(void)
{
	lv_obj_t *h;

	if (s_scr != NULL)
		return (s_scr);
	s_scr = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(s_scr, CLR_BG, 0);
	lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
	lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

	h = make_label(s_scr, "CHARGING", CLR_TEXT_MID, &lv_font_montserrat_18);
	lv_obj_set_pos(h, 80, 40);
	s_status =
	    make_label(s_scr, "", CLR_TEXT_BRIGHT, &lv_font_montserrat_24);
	lv_obj_set_pos(s_status, 80, 70);

	s_clock = make_label(s_scr, "--:--", CLR_WHITE, &lv_font_montserrat_48);
	lv_obj_set_width(s_clock, 200);
	lv_obj_set_style_text_align(s_clock, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(s_clock, LCD_H_RES - 200, 12);

	s_soc = make_label(s_scr, "--", CLR_WHITE, &lv_font_montserrat_150);
	lv_obj_align(s_soc, LV_ALIGN_TOP_MID, 0, 90);

	s_bar = lv_bar_create(s_scr);
	lv_obj_set_size(s_bar, 900, 20);
	lv_obj_align(s_bar, LV_ALIGN_TOP_MID, 0, 290);
	lv_bar_set_range(s_bar, 0, 100);
	lv_obj_set_style_bg_color(s_bar, CLR_BORDER, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x1D4ED8),
	    LV_PART_INDICATOR);
	lv_obj_set_style_bg_grad_color(s_bar, lv_color_hex(0xEAF2FF),
	    LV_PART_INDICATOR);
	lv_obj_set_style_bg_grad_dir(s_bar, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);

	s_pack = make_label(s_scr, "", CLR_TEXT_BRIGHT, &lv_font_montserrat_18);
	lv_obj_set_width(s_pack, 900);
	lv_obj_set_style_text_align(s_pack, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(s_pack, LV_ALIGN_TOP_MID, 0, 324);

	s_kw = stat(s_scr, "POWER IN", 300, 450);
	s_amps = stat(s_scr, "AMPS / STATION", 680, 450);
	s_kwh = stat(s_scr, "THIS SESSION", 1060, 450);
	s_eta = stat(s_scr, "TO TARGET (EST)", 1440, 450);

	prv_add_arrow_nav(s_scr);
	return (s_scr);
}

static void
clock_update(void)
{
	static int last_min = -1;
	struct tm tm;
	time_t t;
	char buf[8];

	t = time(NULL);
	localtime_r(&t, &tm);
	if (tm.tm_min == last_min)
		return;
	last_min = tm.tm_min;
	strftime(buf, sizeof(buf), "%H:%M", &tm);
	set_label(s_clock, buf);
}

static void
status(const char *txt, lv_color_t c)
{
	static lv_color_t last;

	set_label(s_status, txt);
	if (!lv_color_eq(c, last)) {
		lv_obj_set_style_text_color(s_status, c, 0);
		last = c;
	}
}

/*
 * Minutes to the target from the pack voltage's rise over the last
 * ETA_PTS minutes, or -1. Crude: the CV tail slows near the end.
 */
static float
eta_min(float pack_v, float target_v, uint32_t now)
{
	float slope;
	int i;

	if (now - cs.eta_ms >= ETA_PT_MS || cs.nv == 0) {
		cs.eta_ms = now;
		if (cs.nv == ETA_PTS) {
			for (i = 1; i < ETA_PTS; i++)
				cs.v[i - 1] = cs.v[i];
			cs.nv--;
		}
		cs.v[cs.nv++] = pack_v;
	}
	if (cs.nv < 5 || target_v <= 0.0f)
		return (-1.0f);
	slope = (cs.v[cs.nv - 1] - cs.v[0]) / (cs.nv - 1); /* V / min */
	if (slope <= 0.01f)
		return (-1.0f);
	return (fmaxf(0.0f, (target_v - pack_v) / slope));
}

void
ui_charge_update(const DashData *d)
{
	char buf[48];
	uint32_t now;
	float kw, amps, eta;
	bool plugged, obc, chg530, pilot, charging;

	now = now_ms();
	plugged = ui_charge_wanted(d);
	if (plugged && !cs.plugged) { /* a new session */
		cs.kwh = 0.0;
		cs.nv = 0;
		cs.noac_since = 0;
	}
	cs.plugged = plugged;

	obc = fresh(d->last_ms_chg, now);
	chg530 = fresh(d->last_ms_0x530, now);
	amps = obc ? d->chg_amps : 0.0f;
	kw = obc ? d->chg_volts * d->chg_amps / 1000.0f : 0.0f;
	charging = obc && amps >= CHG_MIN_A;
	if (cs.prev_ms != 0 && now - cs.prev_ms < 1000 && charging)
		cs.kwh += kw * (now - cs.prev_ms) / 3600000.0;
	cs.prev_ms = now;
	if (s_scr == NULL)
		return;

	clock_update();

	/* status, most important first */
	pilot = chg530 &&
	    (d->cp_state == CP_B || d->cp_state == CP_C ||
		d->cp_state == CP_D) &&
	    (d->chassis_flags & 0x02);
	if (pilot && !charging) {
		if (cs.noac_since == 0)
			cs.noac_since = now;
	} else
		cs.noac_since = 0;
	if (chg530 && (d->pp_state == PP_ERR || d->cp_state == CP_ERR))
		status("Charge port fault", CLR_RED);
	else if (obc && (d->chg_status & (ELCON_HW_FAIL | ELCON_OVERTEMP)))
		status("Charger fault", CLR_RED);
	else if (chg530 && d->pp_state == PP_LATCH)
		status("Plug latch pressed", CLR_AMBER);
	else if (chg530 && !pilot)
		status("Plugged in, no pilot from the station", CLR_AMBER);
	else if (pilot &&
	    ((obc && (d->chg_status & ELCON_AC_WRONG)) ||
		(cs.noac_since != 0 && now - cs.noac_since >= NOAC_MS)))
		status("Plugged in, no AC from the station", CLR_AMBER);
	else if (charging)
		status("Charging", CLR_OK);
	else if (fresh(d->last_ms_0x510, now) && d->vcu_opmode != 4 &&
	    d->chg_voltspnt > 0.0f && d->vcu_udc >= d->chg_voltspnt - 1.0f)
		status("Charge complete", CLR_OK);
	else
		status("Waiting", CLR_TEXT_BRIGHT);

	if (fresh(d->last_ms_0x355, now)) {
		snprintf(buf, sizeof(buf), "%d%%", (int)d->soc_pct);
		set_label(s_soc, buf);
		lv_bar_set_value(s_bar, (int32_t)lroundf(d->soc_pct),
		    LV_ANIM_OFF);
	} else
		set_label(s_soc, "--");

	if (d->chg_voltspnt > 0.0f)
		snprintf(buf, sizeof(buf), "Pack %.0f V    charging to %.0f V",
		    d->vcu_udc, d->chg_voltspnt);
	else
		snprintf(buf, sizeof(buf), "Pack %.0f V", d->vcu_udc);
	set_label(s_pack, buf);

	if (obc) {
		snprintf(buf, sizeof(buf), "%.1f kW", kw);
		set_label(s_kw, buf);
	} else
		set_label(s_kw, "--");
	if (obc && chg530 && d->evse_amps > 0)
		snprintf(buf, sizeof(buf), "%.0f / %d A", amps, d->evse_amps);
	else if (obc)
		snprintf(buf, sizeof(buf), "%.0f A", amps);
	else if (chg530 && d->evse_amps > 0)
		snprintf(buf, sizeof(buf), "-- / %d A", d->evse_amps);
	else
		snprintf(buf, sizeof(buf), "--");
	set_label(s_amps, buf);
	snprintf(buf, sizeof(buf), "%.2f kWh", cs.kwh);
	set_label(s_kwh, buf);

	eta = charging ? eta_min(d->vcu_udc, d->chg_voltspnt, now) : -1.0f;
	if (eta < 0.0f)
		set_label(s_eta, "--");
	else {
		snprintf(buf, sizeof(buf), "%d:%02d", (int)eta / 60,
		    (int)eta % 60);
		set_label(s_eta, buf);
	}
}
