// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_home.cpp - home screen, 1920x720 landscape. Left to right:
//
//  - left gauges: inverter / motor / battery temps, pack V and A,
//    12 V volts and amps
//  - G meter over the 0-100 / quarter-mile timer (ui_perf.cpp)
//  - SoC arc "(" and power arc ")" around speed, ODO / TRIP / RANGE,
//    the SoC and kW readouts and PRND between the arcs' feet
//  - efficiency pane (ui_eco.cpp)
//  - right panel: clock and status block on top, nav and REGEN below
//
//  SoC arc fills bottom to top, blue to white, red below 21%. Power arc
//  is zero at its middle: drive lights upward in orange, regen downward
//  in green.
// =============================================================
#include "dashboard_ui.h"
#include "dashboard_layout.h"
#include "dashboard_ui_priv.h"
#include "can_signals.h"
#include "bms_data.h"
#include "units.h"
#include "wifi_manager.h"
#include "lvgl.h"
#include "esp_timer.h"
#include <stdio.h>
#include <math.h>
#include <time.h>
#ifdef __linux__
#include <sys/statvfs.h> // read-only-root health check (Pi/CM3 build)
#endif

LV_FONT_DECLARE(lv_font_montserrat_150)

#define SCR_W LCD_H_RES
#define SCR_H LCD_V_RES
#define SOC_TICKS 100
#define PWR_TICKS 100
#define PWR_HALF (PWR_TICKS / 2) /* the power arc's zero tick */
#define GEAR_ACK_MS 200
#define CAN_DIM_MS 3000	  /* no frame this long: dim the readouts */
#define SRC_STALE_MS 3000 /* a gauge's source quiet this long: "--" */

static Meter s_inv_meter;
static Meter s_mot_meter;
static Meter s_bat_meter;
static Meter s_pv_meter;
static Meter s_pa_meter;
static Meter s_aux_meter;
static Meter s_dcdc_meter;

static lv_obj_t *s_arc_combs; /* both arcs; one handle for the stale fade */
static ui_comb_t *s_soc_comb;
static ui_comb_t *s_pwr_comb;
static lv_obj_t *s_lbl_soc_pct;
static lv_obj_t *s_lbl_range;
static lv_obj_t *s_lbl_pwr_val;
static lv_obj_t *s_lbl_speed;
static lv_obj_t *s_lbl_prnd[4];
static lv_obj_t *s_lbl_range_badge; /* Zombie Gear (27), read back */
static lv_obj_t *s_lbl_motor_badge; /* Zombie MotActive (129), read back */
static lv_obj_t *s_lbl_clock;
static lv_obj_t *s_lbl_date;
static lv_obj_t *s_lbl_cruise;	  /* cruise speed target */
static lv_obj_t *s_lbl_cruise_st; /* CC / SET / RES */
static lv_obj_t *s_dot_can;	  /* can0 = truck CAN1 */
static lv_obj_t *s_dot_can1;	  /* can1 = truck CAN2 */
static lv_obj_t *s_dot_wifi;
static lv_obj_t *s_dot_rw;     /* eMMC left read-write */
static lv_obj_t *s_lte_bar[4]; /* LTE signal bars (no modem yet: dim) */
static lv_obj_t *s_lbl_odo_val;
static lv_obj_t *s_lbl_trip_odo_val;

/* RANGE / MOTOR names, by the Zombie's Gear and MotActive values. */
static const char *s_mode_names[2][4] = {
    {"LOW", "HIGH", "AUTO", "HI-LO"},
    {"MG1+2", "MG1", "MG2", "BLEND"},
};

static uint32_t
now_ms(void)
{

	return ((uint32_t)(esp_timer_get_time() / 1000));
}

/* true if a frame stamped `last` came within SRC_STALE_MS. */
static bool
src_fresh(uint32_t last, uint32_t now)
{

	return (last != 0 && now - last < SRC_STALE_MS);
}

/* A container covering (x, y, w, h): transparent, no border, no scroll. */
static lv_obj_t *
home_panel(lv_obj_t *scr, lv_coord_t x, lv_coord_t y, lv_coord_t w,
    lv_coord_t h)
{
	lv_obj_t *p;

	p = lv_obj_create(scr);
	lv_obj_set_pos(p, x, y);
	lv_obj_set_size(p, w, h);
	lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(p, 0, 0);
	lv_obj_set_style_radius(p, 0, 0);
	lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
	return (p);
}

/* "ODO" / "TRIP" / "RANGE" row in the center: heading and value label. */
static lv_obj_t *
home_dist_row(lv_obj_t *ctr, const char *hdr, const char *init, lv_coord_t y)
{
	lv_obj_t *h, *v;

	h = make_label(ctr, hdr, CLR_CYAN, &lv_font_montserrat_18);
	lv_obj_align(h, LV_ALIGN_CENTER, -60, y);
	v = make_label(ctr, init, CLR_WHITE, &lv_font_montserrat_18);
	lv_obj_align(v, LV_ALIGN_CENTER, 30, y);
	return (v);
}

static void
trip_reset_cb(lv_event_t *e)
{

	(void)e;
	dashboard_trip_reset();
}

/*
 * Left gauges. Each meter's zones are given as LVGL angles from the left
 * end (0-180); see make_meter() and meter_volt_zones().
 */
static void
home_left_gauges(lv_obj_t *scr)
{
	lv_obj_t *left;
	lv_coord_t cx, sp, cy0;

	left = home_panel(scr, 0, 0, LEFT_W, SCR_H);
	lv_obj_set_style_pad_all(left, 0, 0);
	lv_obj_add_flag(left, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

	/* coordinates relative to the left panel */
	cx = LEFT_W / 2;
	sp = (SCR_H - 20) / 7;
	cy0 = sp / 2 + 8; /* arc top clear of the edge */

	make_meter(&s_inv_meter, left, cx, cy0 + 0 * sp, 126, 153, "Inverter");
	make_meter(&s_mot_meter, left, cx, cy0 + 1 * sp, 126, 153, "Motor");
	make_meter(&s_bat_meter, left, cx, cy0 + 2 * sp, 126, 153,
	    "HV Battery");

	/*
	 * Pack V: 290-450 V over 180 deg. Red to 300, orange to 341, green to
	 * 430, red above.
	 */
	make_meter(&s_pv_meter, left, cx, cy0 + 3 * sp, 10, 55, "Pack V");
	meter_volt_zones(&s_pv_meter, left, cx, cy0 + 3 * sp, 235, 338);

	/* Pack A: green left half (regen), orange right half (drive). */
	make_meter(&s_pa_meter, left, cx, cy0 + 4 * sp, 90, 90, "Pack A");
	lv_obj_set_style_arc_color(s_pa_meter.arc_green, CLR_GREEN,
	    LV_PART_MAIN);
	lv_obj_set_style_arc_color(s_pa_meter.arc_green, CLR_GREEN,
	    LV_PART_INDICATOR);
	lv_obj_set_style_arc_color(s_pa_meter.arc_yellow, CLR_ORANGE,
	    LV_PART_MAIN);
	lv_obj_set_style_arc_color(s_pa_meter.arc_yellow, CLR_ORANGE,
	    LV_PART_INDICATOR);

	/* 12 V: 10-16 V. Red < 11.8, orange < 12.4, green to 14.8. */
	make_meter(&s_aux_meter, left, cx, cy0 + 5 * sp, 54, 72, "12V Aux");
	meter_volt_zones(&s_aux_meter, left, cx, cy0 + 5 * sp, 252, 324);

	/* 12 V load = DC-DC output: 0-120 A, amber from 90, red from 105. */
	make_meter(&s_dcdc_meter, left, cx, cy0 + 6 * sp, 135, 158, "12V Amps");
}

/*
 * SoC arc "(": centered ARC_INSET right of the left panel, so only the
 * left-facing part (ARC_START..ARC_END, LVGL degrees) shows. Also creates
 * the container both arcs' ticks live in.
 */
static void
home_soc_arc(lv_obj_t *scr)
{
	lv_coord_t cx, cy;

	cx = LEFT_W + ARC_INSET;
	cy = SCR_H / 2;

	s_arc_combs = lv_obj_create(scr);
	lv_obj_set_pos(s_arc_combs, 0, 0);
	lv_obj_set_size(s_arc_combs, SCR_W, SCR_H);
	lv_obj_set_style_bg_opa(s_arc_combs, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(s_arc_combs, 0, 0);
	lv_obj_set_style_pad_all(s_arc_combs, 0, 0);
	lv_obj_add_flag(s_arc_combs, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
	lv_obj_clear_flag(s_arc_combs, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_clear_flag(s_arc_combs, LV_OBJ_FLAG_SCROLLABLE);

	s_soc_comb = ui_comb_create(s_arc_combs, cx, cy, ARC_R, ARC_W,
	    ARC_START, ARC_END, SOC_TICKS, 10);
	/*
	 * Inside the bottom of the arc, as close to it as the needle allows:
	 * its inner tip (~250 px from the arc center) clears the label at
	 * every SoC; much closer and it crosses it around 10-15%.
	 */
	s_lbl_soc_pct = make_readout(scr, "SoC", cx - 60, cy + 160);
}

/* Speed, ODO / TRIP / RANGE and the cruise indicator. */
static void
home_center(lv_obj_t *scr)
{
	lv_obj_t *ctr, *unit;
	lv_coord_t x;

	x = LEFT_W + 30;
	ctr = home_panel(scr, x, 0, SCR_W - RIGHT_W - 30 - x, SCR_H);
	lv_obj_add_flag(ctr, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

	s_lbl_speed = make_label(ctr, "0", CLR_WHITE, &lv_font_montserrat_150);
	lv_obj_align(s_lbl_speed, LV_ALIGN_CENTER, 0, -55);
	unit = make_label(ctr, UNITS_SPEED_LABEL, CLR_TEXT_MID,
	    &lv_font_montserrat_18);
	lv_obj_align(unit, LV_ALIGN_CENTER, 0, 22);

	s_lbl_odo_val = home_dist_row(ctr, "ODO", "0.0 " UNITS_DIST_LABEL, 70);
	s_lbl_trip_odo_val =
	    home_dist_row(ctr, "TRIP", "0.0 " UNITS_DIST_LABEL, 98);
	s_lbl_range = home_dist_row(ctr, "RANGE", "-- " UNITS_DIST_LABEL, 126);

	/* long-press TRIP to zero it */
	lv_obj_add_flag(s_lbl_trip_odo_val, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(s_lbl_trip_odo_val, 20);
	lv_obj_add_event_cb(s_lbl_trip_odo_val, trip_reset_cb,
	    LV_EVENT_LONG_PRESSED, NULL);

	/* cruise: above the PRND row, empty until active */
	s_lbl_cruise_st =
	    make_label(ctr, "", CLR_TEXT_DIM, &lv_font_montserrat_14);
	lv_obj_align(s_lbl_cruise_st, LV_ALIGN_BOTTOM_MID, -40, -70);
	s_lbl_cruise = make_label(ctr, "", CLR_CYAN, &lv_font_montserrat_24);
	lv_obj_align(s_lbl_cruise, LV_ALIGN_BOTTOM_MID, 20, -66);
}

/*
 * Power arc ")", the SoC arc's mirror. a0..a0+160 crosses 0 deg at its
 * middle, so tick PWR_HALF is zero.
 */
static void
home_power_arc(lv_obj_t *scr)
{
	lv_coord_t cx, cy;

	cx = SCR_W - RIGHT_W - ARC_INSET;
	cy = SCR_H / 2;
	s_pwr_comb = ui_comb_create(s_arc_combs, cx, cy, ARC_R, ARC_W,
	    PWR_ARC_START, PWR_ARC_START + 160, PWR_TICKS, 8);
	s_lbl_pwr_val = make_readout(scr, "kW", cx + 60, cy + 160);
}

/*
 * Status block, top of the right panel: clock, date, bus / WiFi / LTE
 * icons with names, RANGE / MOTOR (status only; the M5Dial sets them).
 */
static void
home_status_block(lv_obj_t *scr)
{
	static const char *names[] = {"CAN1", "CAN2", "WiFi", "LTE"};
	static const char *caps[] = {"RANGE", "MOTOR"};
	lv_obj_t *lte, *n, *dots[4], **vals[2];
	lv_coord_t px, cx, row_y;
	int i;

	px = SCR_W - RIGHT_W;	  /* panel left edge */
	cx = SCR_W - RIGHT_W / 2; /* panel center */
	row_y = 104;

	s_lbl_clock =
	    make_label(scr, "--:--", CLR_WHITE, &lv_font_montserrat_48);
	lv_obj_set_width(s_lbl_clock, RIGHT_W);
	lv_obj_set_style_text_align(s_lbl_clock, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(s_lbl_clock, px, 12);
	s_lbl_date =
	    make_label(scr, "", CLR_TEXT_BRIGHT, &lv_font_montserrat_14);
	lv_obj_set_width(s_lbl_date, RIGHT_W);
	lv_obj_set_style_text_align(s_lbl_date, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(s_lbl_date, px, 70);

	s_dot_can =
	    make_label(scr, LV_SYMBOL_LOOP, CLR_RED, &lv_font_montserrat_14);
	lv_obj_set_pos(s_dot_can, cx - 76, row_y);
	s_dot_can1 =
	    make_label(scr, LV_SYMBOL_LOOP, CLR_RED, &lv_font_montserrat_14);
	lv_obj_set_pos(s_dot_can1, cx - 38, row_y);
	s_dot_wifi =
	    make_label(scr, LV_SYMBOL_WIFI, CLR_RED, &lv_font_montserrat_14);
	lv_obj_set_pos(s_dot_wifi, cx, row_y);

	/* LTE: four rising bars, dim until the modem (BG95) reports signal */
	lte = lv_obj_create(scr);
	lv_obj_remove_style_all(lte);
	lv_obj_set_size(lte, 18, 14);
	lv_obj_set_pos(lte, cx + 37, row_y + 1);
	lv_obj_clear_flag(lte, LV_OBJ_FLAG_SCROLLABLE);
	for (i = 0; i < 4; i++)
		s_lte_bar[i] = make_rect(lte, i * 5, 13 - (4 + 3 * i), 3,
		    4 + 3 * i, CLR_TEXT_DIM, 1);

	/* hidden unless the eMMC (/mnt/ro) is mounted rw */
	s_dot_rw = make_label(scr, LV_SYMBOL_WARNING, CLR_AMBER,
	    &lv_font_montserrat_14);
	lv_obj_set_pos(s_dot_rw, cx + 72, row_y);
	lv_obj_add_flag(s_dot_rw, LV_OBJ_FLAG_HIDDEN);

	dots[0] = s_dot_can;
	dots[1] = s_dot_can1;
	dots[2] = s_dot_wifi;
	dots[3] = lte;
	for (i = 0; i < 4; i++) {
		n = make_label(scr, names[i], CLR_TEXT_MID,
		    &lv_font_montserrat_10);
		lv_obj_set_width(n, 40);
		lv_obj_set_style_text_align(n, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_align_to(n, dots[i], LV_ALIGN_OUT_BOTTOM_MID, 0, 2);
	}

	vals[0] = &s_lbl_range_badge;
	vals[1] = &s_lbl_motor_badge;
	for (i = 0; i < 2; i++) {
		n = make_label(scr, caps[i], CLR_TEXT_MID,
		    &lv_font_montserrat_10);
		lv_obj_set_width(n, RIGHT_W / 2);
		lv_obj_set_style_text_align(n, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_pos(n, px + i * RIGHT_W / 2, 150);
		*vals[i] = make_label(scr, "--", CLR_TEXT_BRIGHT,
		    &lv_font_montserrat_18);
		lv_obj_set_width(*vals[i], RIGHT_W / 2);
		lv_obj_set_style_text_align(*vals[i], LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_pos(*vals[i], px + i * RIGHT_W / 2, 164);
	}
}

/*
 * PRND between the arcs' feet. Status only (the M5Dial shifts): cyan =
 * selected (0x312), box = confirmed by the Zombie. Constant padding with a
 * transparent background, so the box is just a bg opacity flip and the
 * glyph never shifts.
 */
static void
home_prnd(lv_obj_t *scr)
{
	static const char *gnames[] = {"P", "R", "N", "D"};
	static const int x_off[] = {-81, -27, 27, 81};
	lv_coord_t y;
	int i;

	y = SCR_H - 62;
	for (i = 0; i < 4; i++) {
		s_lbl_prnd[i] = make_label(scr, gnames[i], CLR_TEXT_DIM,
		    &lv_font_montserrat_40);
		lv_obj_set_style_pad_all(s_lbl_prnd[i], 8, 0);
		lv_obj_set_style_radius(s_lbl_prnd[i], 8, 0);
		lv_obj_set_style_bg_color(s_lbl_prnd[i], CLR_PANEL, 0);
		lv_obj_set_style_bg_opa(s_lbl_prnd[i], LV_OPA_TRANSP, 0);
		lv_obj_set_pos(s_lbl_prnd[i], SCR_W / 2 + x_off[i] - 22, y - 8);
	}
	lv_obj_set_style_text_color(s_lbl_prnd[0], CLR_CYAN, 0);
}

/* Build order is z-order: later objects draw (and take touches) on top. */
void
ui_home_create(lv_obj_t *scr)
{
	lv_obj_t *right;

	lv_obj_set_style_bg_color(scr, CLR_BG, 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_all(scr, 0, 0);
	lv_obj_add_flag(scr, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

	home_left_gauges(scr);
	home_soc_arc(scr);
	home_center(scr);
	home_power_arc(scr);

	ui_gmeter_create(scr, LEFT_W + 170, 175, 110);
	ui_launch_create(scr, LEFT_W + 60, 475, 250);
	ui_eco_create(scr, SCR_W - RIGHT_W - 60 - 250, 250);

	right = home_panel(scr, SCR_W - RIGHT_W, 0, RIGHT_W, SCR_H);
	lv_obj_set_style_pad_left(right, 14, 0);
	lv_obj_set_style_pad_top(right, 14, 0);

	home_status_block(scr);
	home_prnd(scr);
	prv_add_arrow_nav(scr);
	ui_regen_button_create(scr);
}

/* ---- update ---- */

/* Set a label's color, only when it changes (a style set redraws). */
static void
set_color(lv_obj_t *l, lv_color_t c, lv_color_t *last)
{

	if (lv_color_eq(c, *last))
		return;
	lv_obj_set_style_text_color(l, c, 0);
	*last = c;
}

/*
 * Values hold their last reading when CAN stops; after CAN_DIM_MS without
 * any frame, dim speed, SoC, kW and the arcs to show "held, not live".
 */
static void
home_stale_dim(const DashData *d)
{
	static int prev = -1;
	lv_opa_t o;
	bool stale;

	/* never heard anything counts too */
	stale = d->last_ms_any == 0 || now_ms() - d->last_ms_any > CAN_DIM_MS;
	if ((int)stale == prev)
		return;
	o = stale ? LV_OPA_40 : LV_OPA_COVER;
	lv_obj_set_style_text_opa(s_lbl_speed, o, 0);
	lv_obj_set_style_text_opa(s_lbl_soc_pct, o, 0);
	lv_obj_set_style_text_opa(s_lbl_pwr_val, o, 0);
	lv_obj_set_style_opa(s_arc_combs, o, 0);
	prev = (int)stale;
}

/*
 * Temperature meter, vmin..vmax. `stale` shows "--": the GS450H's
 * inverter-sourced temps only mean something while it runs.
 */
static void
meter_temp(Meter *m, float v, float vmin, float vmax, float warn, float crit,
    lv_color_t *last, bool stale)
{
	char b[12];

	if (stale) {
		if (!lv_color_eq(CLR_TEXT_DIM, *last)) {
			update_needle(m, 0.0f);
			set_label(m->lbl_val, "--");
			set_color(m->lbl_val, CLR_TEXT_DIM, last);
		}
		return;
	}
	update_needle(m, (v - vmin) / (vmax - vmin));
	snprintf(b, sizeof(b), "%.0f C", v);
	set_label(m->lbl_val, b);
	set_color(m->lbl_val,
	    v >= crit	  ? CLR_RED :
		v >= warn ? CLR_AMBER :
			    CLR_GREEN,
	    last);
}

/* A meter whose source has gone quiet: needle down, grey "--". */
static void
meter_blank(Meter *m, lv_color_t *last)
{

	update_needle(m, 0.0f);
	set_label(m->lbl_val, "--");
	set_color(m->lbl_val, CLR_TEXT_DIM, last);
}

/*
 * Each gauge shows "--" once its source has been quiet SRC_STALE_MS:
 * temps 0x513, pack V / A and battery temp 0x356 (PolyBMS), 12 V 0x511
 * or 0x210, 12 V amps the DC-DC. Inverter / motor temps also while the
 * Zombie is Off (GS450H: only meaningful running).
 */
static void
home_gauges_update(const DashData *d)
{
	static lv_color_t lc_inv, lc_mot, lc_bat, lc_pv, lc_pa, lc_aux, lc_dc;
	char buf[16];
	lv_color_t c;
	uint32_t now;
	bool inv, bms, aux;

	now = now_ms();
	inv = src_fresh(d->last_ms_0x125, now) && d->vcu_opmode != 0;
	bms = src_fresh(d->last_ms_0x356, now);
	aux = src_fresh(d->last_ms_0x511, now) ||
	    src_fresh(d->last_ms_0x210, now);

	meter_temp(&s_inv_meter, d->inverter_temp_c, 0, 150, WARN_INV_TEMP_C,
	    CRIT_INV_TEMP_C, &lc_inv, !inv);
	meter_temp(&s_mot_meter, d->motor_temp_c, 0, 150, WARN_MOTOR_TEMP_C,
	    CRIT_MOTOR_TEMP_C, &lc_mot, !inv);
	meter_temp(&s_bat_meter, d->batt_temp_c, 0, 60, WARN_BATT_TEMP_C,
	    CRIT_BATT_TEMP_C, &lc_bat, !bms);

	/* pack V, 290-450 V */
	if (bms) {
		update_needle(&s_pv_meter, (d->pack_volts - 290.0f) / 160.0f);
		snprintf(buf, sizeof(buf), "%.0f V", d->pack_volts);
		set_label(s_pv_meter.lbl_val, buf);
		c = d->pack_volts < 300.0f  ? CLR_RED :
		    d->pack_volts < 341.0f  ? CLR_ORANGE :
		    d->pack_volts <= 430.0f ? CLR_GREEN :
					      CLR_RED;
		set_color(s_pv_meter.lbl_val, c, &lc_pv);
	} else
		meter_blank(&s_pv_meter, &lc_pv);

	/* pack A, -500..+500 A, zero in the middle */
	if (bms) {
		update_needle(&s_pa_meter, (d->pack_amps + 500.0f) / 1000.0f);
		snprintf(buf, sizeof(buf), "%.0f A", d->pack_amps);
		set_label(s_pa_meter.lbl_val, buf);
		set_color(s_pa_meter.lbl_val,
		    d->pack_amps < 0 ? CLR_GREEN : CLR_ORANGE, &lc_pa);
	} else
		meter_blank(&s_pa_meter, &lc_pa);

	/* 12 V, 10-16 V */
	if (aux) {
		update_needle(&s_aux_meter, (d->aux_volts - 10.0f) / 6.0f);
		snprintf(buf, sizeof(buf), "%.1f V", d->aux_volts);
		set_label(s_aux_meter.lbl_val, buf);
		c = d->aux_volts < 11.8f  ? CLR_RED :
		    d->aux_volts < 12.4f  ? CLR_ORANGE :
		    d->aux_volts <= 14.8f ? CLR_GREEN :
					    CLR_RED;
		set_color(s_aux_meter.lbl_val, c, &lc_aux);
	} else
		meter_blank(&s_aux_meter, &lc_aux);

	/* 12 V amps (DC-DC output), 0-120 A */
	if (src_fresh(d->last_ms_dcdc, now)) {
		update_needle(&s_dcdc_meter, d->dcdc_amps / 120.0f);
		snprintf(buf, sizeof(buf), "%.0f A", d->dcdc_amps);
		set_label(s_dcdc_meter.lbl_val, buf);
		c = d->dcdc_amps >= 105.0f ? CLR_RED :
		    d->dcdc_amps >= 90.0f  ? CLR_AMBER :
					     CLR_GREEN;
		set_color(s_dcdc_meter.lbl_val, c, &lc_dc);
	} else
		meter_blank(&s_dcdc_meter, &lc_dc);
}

/*
 * SoC arc lights from the bottom, ramping deep blue to near white along
 * the whole arc; below 21% it goes red. The needle rides the top.
 */
static void
home_soc_update(const DashData *d)
{
	static lv_color_t lc_soc;
	char buf[32];
	float f;
	int lit;
	bool low;

	if (!src_fresh(d->last_ms_0x355, now_ms())) { /* no SoC: track only */
		ui_comb_set(s_soc_comb, 0, 0, 0, SOC_TICKS - 1, CLR_RED,
		    CLR_RED, -1);
		set_color(s_lbl_soc_pct, CLR_WHITE, &lc_soc);
		set_label(s_lbl_soc_pct, "--");
	} else {
		f = fminf(fmaxf(d->soc_pct / 100.0f, 0.0f), 1.0f);
		lit = (int)lroundf(f * SOC_TICKS);
		low = f < 0.21f;
		ui_comb_set(s_soc_comb, 0, lit, 0, low ? 0 : SOC_TICKS - 1,
		    low ? CLR_RED : lv_color_hex(0x1D4ED8),
		    low ? CLR_RED : lv_color_hex(0xEAF2FF),
		    lit > 0 ? lit - 1 : -1);
		set_color(s_lbl_soc_pct, low ? CLR_RED : CLR_WHITE, &lc_soc);
		snprintf(buf, sizeof(buf), "%d%%", (int)d->soc_pct);
		set_label(s_lbl_soc_pct, buf);
	}

	if (d->range_dist < 0.0f)
		snprintf(buf, sizeof(buf), "-- %s", UNITS_DIST_LABEL);
	else
		snprintf(buf, sizeof(buf), "%.0f %s",
		    DIST_TO_DISPLAY(d->range_dist), UNITS_DIST_LABEL);
	set_label(s_lbl_range, buf);
}

static void
home_perf_update(const DashData *d)
{
	uint32_t now;

	now = now_ms();
	ui_gmeter_update(d->imu_ax_g, d->imu_ay_g, d->last_ms_0x532, now);
	ui_launch_update(d->speed * 1.60934f, now);
	ui_eco_update(d->speed * 1.60934f, d->power_kw, d->vcu_opmode,
	    d->last_ms_0x510 != 0 && now - d->last_ms_0x510 < 3000, d->soc_pct,
	    g_bms.numModules ? g_bms.numModules : g_bms.cfgModules, now);
}

/*
 * PRND. Cyan = the gear selected (immediate). Box = confirmed: P from the
 * pawl contact, R / N / D from the Zombie's direction (DIRS: -1 R, 0 N,
 * 1 D, 2 P); without those, the M5Dial's own rule applies (acked
 * GEAR_ACK_MS after the selection changes).
 */
static void
home_gear_update(const DashData *d)
{
	static int last_gear = -1, last_boxed = -2, gear_prev = -1;
	static uint32_t gear_ms;
	uint32_t now;
	int g, conf, boxed, i;

	now = lv_tick_get();
	g = (d->gear >= 0 && d->gear < 4) ? d->gear : 0;
	if (g != gear_prev) {
		gear_prev = g;
		gear_ms = now;
	}
	switch (d->vcu_dir) {
	case 2:
		conf = 0;
		break;
	case -1:
		conf = 1;
		break;
	case 0:
		conf = 2;
		break;
	case 1:
		conf = 3;
		break;
	default:
		conf = -1;
		break;
	}
	if (d->vcu_park)
		boxed = 0;
	else if (d->vcu_dir >= -1 && d->vcu_dir <= 2)
		boxed = conf;
	else
		boxed = now - gear_ms >= GEAR_ACK_MS ? g : -1;
	if (g == last_gear && boxed == last_boxed)
		return;
	for (i = 0; i < 4; i++) {
		lv_obj_set_style_text_color(s_lbl_prnd[i],
		    i == g ? CLR_CYAN : CLR_TEXT_DIM, 0);
		lv_obj_set_style_bg_opa(s_lbl_prnd[i],
		    i == boxed ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
	}
	last_gear = g;
	last_boxed = boxed;
}

static void
home_badges_update(int hl, int mg)
{
	static int last[2] = {-2, -2};
	lv_obj_t *lbl[2];
	int v[2], k;

	lbl[0] = s_lbl_range_badge;
	lbl[1] = s_lbl_motor_badge;
	v[0] = hl;
	v[1] = mg;
	for (k = 0; k < 2; k++) {
		if (v[k] == last[k])
			continue;
		set_label(lbl[k],
		    (v[k] >= 0 && v[k] < 4) ? s_mode_names[k][v[k]] : "--");
		last[k] = v[k];
	}
}

/* Clock and date, local time; only touched when the minute changes. */
static void
home_clock_update(void)
{
	static int last_min = -1;
	struct tm tm;
	time_t t;
	char buf[32];

	t = time(NULL);
	localtime_r(&t, &tm);
	if (tm.tm_min == last_min)
		return;
	last_min = tm.tm_min;
	strftime(buf, sizeof(buf), "%H:%M", &tm);
	set_label(s_lbl_clock, buf);
	strftime(buf, sizeof(buf), "%a %d %b", &tm);
	set_label(s_lbl_date, buf);
}

static void
home_power_update(const DashData *d)
{
	static lv_color_t lc_pwr;
	char buf[16];
	uint32_t now;
	float kw;
	int k;

	now = now_ms();
	if (!src_fresh(d->last_ms_0x510, now) &&
	    !src_fresh(d->last_ms_0x356, now)) { /* no power source */
		ui_comb_set(s_pwr_comb, PWR_HALF, PWR_HALF, PWR_HALF,
		    PWR_HALF - 1, lv_color_hex(0xC2410C),
		    lv_color_hex(0xFFE2C2), -1);
		set_label(s_lbl_pwr_val, "--");
		return;
	}
	kw = d->power_kw;
	k = (int)lroundf(fminf(fabsf(kw) / PWR_FULL, 1.0f) * PWR_HALF);
	if (kw >= 0.0f) /* drive: dark to pale orange, upward */
		ui_comb_set(s_pwr_comb, PWR_HALF - k, PWR_HALF, PWR_HALF - 1,
		    PWR_HALF - 1, lv_color_hex(0xC2410C),
		    lv_color_hex(0xFFE2C2),
		    k > 0 ? PWR_HALF - k : PWR_HALF - 1);
	else /* regen: green, downward */
		ui_comb_set(s_pwr_comb, PWR_HALF, PWR_HALF + k, PWR_HALF,
		    PWR_HALF - 1, lv_color_hex(0x047857),
		    lv_color_hex(0xB7F5D8), PWR_HALF + k - 1);
	set_color(s_lbl_pwr_val,
	    kw >= 0.0f ? lv_color_hex(0xFFB866) : lv_color_hex(0x5EF0B0),
	    &lc_pwr);
	snprintf(buf, sizeof(buf), "%+d", (int)kw);
	set_label(s_lbl_pwr_val, buf);
}

static void
home_odo_update(const DashData *d)
{
	char buf[32];

	snprintf(buf, sizeof(buf), "%.1f %s",
	    DIST_TO_DISPLAY(d->odo_total_miles), UNITS_DIST_LABEL);
	set_label(s_lbl_odo_val, buf);
	snprintf(buf, sizeof(buf), "%.1f %s", DIST_TO_DISPLAY(d->trip_miles),
	    UNITS_DIST_LABEL);
	set_label(s_lbl_trip_odo_val, buf);
}

/* Bus icon color by its last frame: green < 2 s, amber < 10 s, else red. */
static lv_color_t
bus_color(uint32_t last, uint32_t now)
{

	if (last == 0 || now - last > 10000)
		return (CLR_RED);
	return (now - last > 2000 ? CLR_AMBER : CLR_GREEN);
}

static void
home_status_update(const DashData *d)
{
	static lv_color_t lc_can0, lc_can1, lc_wifi;
	uint32_t now;
#ifdef __linux__
	static int last_rw = -1;
	static uint32_t rw_next_ms;
	struct statvfs vfs;
	uint32_t t;
	int rw;
#endif

	now = now_ms();
	set_color(s_dot_can, bus_color(d->last_ms_can0, now), &lc_can0);
	set_color(s_dot_can1, bus_color(d->last_ms_can1, now), &lc_can1);
	set_color(s_dot_wifi, wifi_manager_is_connected() ? CLR_GREEN : CLR_RED,
	    &lc_wifi);
#ifdef __linux__
	/*
	 * Read-only-root check, every 2 s. "/" is a tmpfs overlay (always
	 * rw); the real disk is the lower at /mnt/ro, rw there = left
	 * unlocked after an upload.
	 */
	t = lv_tick_get();
	if ((int32_t)(t - rw_next_ms) < 0)
		return;
	rw_next_ms = t + 2000;
	rw = statvfs("/mnt/ro", &vfs) == 0 ? !(vfs.f_flag & ST_RDONLY) : 0;
	if (rw == last_rw)
		return;
	if (rw)
		lv_obj_clear_flag(s_dot_rw, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(s_dot_rw, LV_OBJ_FLAG_HIDDEN);
	last_rw = rw;
#endif
}

static void
home_cruise_update(const DashData *d)
{
	char buf[16];
	uint8_t cs;

	cs = d->cruise_state;
	if (cs == CRUISE_CC_NONE || cs == CRUISE_CC_CANCEL) {
		set_label(s_lbl_cruise_st, "");
		set_label(s_lbl_cruise, "");
	} else if (cs & (CRUISE_CC_SET | CRUISE_CC_RESUME)) {
		set_label(s_lbl_cruise_st,
		    (cs & CRUISE_CC_SET) ? "SET" : "RES");
		lv_obj_set_style_text_color(s_lbl_cruise_st,
		    (cs & CRUISE_CC_SET) ? CLR_CYAN : CLR_AMBER, 0);
		snprintf(buf, sizeof(buf), "%.0f",
		    KPH_TO_DISPLAY(d->cruise_kph));
		set_label(s_lbl_cruise, buf);
	} else if (cs & CRUISE_CC_ON) {
		set_label(s_lbl_cruise_st, "CC");
		lv_obj_set_style_text_color(s_lbl_cruise_st, CLR_TEXT_MID, 0);
		set_label(s_lbl_cruise, "");
	}
}

void
ui_home_update(const DashData *d)
{
	char buf[16];

	home_stale_dim(d);
	home_gauges_update(d);
	home_soc_update(d);
	home_perf_update(d);
	snprintf(buf, sizeof(buf), "%d", (int)SPEED_TO_DISPLAY(d->speed));
	set_label(s_lbl_speed, buf);
	home_gear_update(d);
	home_badges_update(d->hl_mode, d->mg_mode);
	home_clock_update();
	home_power_update(d);
	home_odo_update(d);
	home_status_update(d);
	home_cruise_update(d);
}
