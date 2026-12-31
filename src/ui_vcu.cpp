// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_vcu.cpp - VCU (status) screen: live-values grid and the guarded
//  regen-limit slider; also the home screen's REGEN button, which shares
//  the regen read-back state.
// =============================================================
#include "dashboard_ui.h"
#include "dashboard_ui_priv.h"
#include "units.h"
#include "lvgl.h"
#include "esp_timer.h"
#include <stdio.h>
#include <math.h>

static lv_obj_t *s_scr_vcu;

/* Live-values grid, fed from g_dash. */
enum {
	ST_SOC,
	ST_SPEED,
	ST_POWER,
	ST_PACKV,
	ST_PACKA,
	ST_RANGE,
	ST_MOTOR,
	ST_INV,
	ST_BATT,
	ST_SHUNT,
	ST_AUX,
	ST_GEAR,
	ST_ODO,
	ST_TRIP,
	ST_CANLOAD,
	ST_N
};
static const char *const st_name[ST_N] = {"SOC", "SPEED", "POWER", "PACK V",
    "PACK A", "RANGE", "MOTOR", "INVERTER", "BATTERY", "SHUNT", "AUX 12V",
    "GEAR", "ODO", "TRIP", "CAN LOAD"};
static lv_obj_t *s_st_val[ST_N];

/*
 * Regen limit: a guarded live tune of the Zombie's regenmax (param 61).
 * Regen is the truck's main deceleration until it has service brakes, so
 * the slider has a floor (never weaker than -10%) and writes only on
 * release, never while dragging.
 *
 * The home screen's REGEN button (snow / ice): long-press toggles regenmax
 * between 0 and the last non-zero value the Zombie reported, so a stray
 * tap can't drop regen. It shows the Zombie's read-back, never the value
 * asked for. Nothing is saved to flash: a Zombie power cycle returns to
 * its saved regenmax.
 */
#define REGEN_PARAM_ID 61    /* Zombie regenmax */
#define REGEN_MAG_MIN 10     /* % floor */
#define REGEN_MAG_MAX 35     /* % ceiling (the Zombie's clamp) */
#define REGEN_MAG_DEFAULT 20 /* slider start before a read-back */

static lv_obj_t *s_regen_slider;
static lv_obj_t *s_regen_lbl;
static int s_regen_current_mag = REGEN_MAG_DEFAULT; /* slider value */
static bool s_regen_have_current; /* the Zombie has reported a value */

static lv_obj_t *s_regen_btn;
static lv_obj_t *s_regen_btn_lbl;
static int s_regen_live_mag = -1; /* Zombie's magnitude, -1 = not read */
static int s_regen_on_mag = REGEN_MAG_MIN; /* restore value for ON */
static bool s_regen_pending; /* write sent, waiting for read-back */

static void
prv_regen_btn_refresh(void)
{
	lv_color_t fg, bg;

	if (s_regen_btn == NULL)
		return;
	if (s_regen_pending || s_regen_live_mag < 0) {
		set_label(s_regen_btn_lbl,
		    s_regen_pending ? "REGEN ..." : "REGEN ?");
		fg = CLR_TEXT_MID;
		bg = CLR_PANEL;
	} else if (s_regen_live_mag == 0) {
		set_label(s_regen_btn_lbl, "REGEN OFF");
		fg = CLR_BG;
		bg = CLR_AMBER;
	} else {
		lv_label_set_text_fmt(s_regen_btn_lbl, "REGEN -%d%%",
		    s_regen_live_mag);
		fg = CLR_GREEN;
		bg = CLR_PANEL;
	}
	lv_obj_set_style_text_color(s_regen_btn_lbl, fg, 0);
	lv_obj_set_style_bg_color(s_regen_btn, bg, 0);
	lv_obj_set_style_bg_opa(s_regen_btn, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(s_regen_btn,
	    s_regen_live_mag == 0 ? CLR_AMBER : CLR_GREEN, 0);
}

/* Long-press: toggle. Unknown state (no read-back yet) does nothing. */
static void
prv_regen_btn_cb(lv_event_t *e)
{
	int target;

	(void)e;
	if (s_regen_live_mag < 0 || s_regen_pending)
		return;
	target = (s_regen_live_mag == 0) ? s_regen_on_mag : 0;
	if (!dashboard_vcu_set_param(REGEN_PARAM_ID, -(float)target)) {
		set_label(s_regen_btn_lbl, "NO VCU");
		lv_obj_set_style_text_color(s_regen_btn_lbl, CLR_AMBER, 0);
		return;
	}
	s_regen_pending = true;
	prv_regen_btn_refresh();
}

/* Under the nav cluster, spanning the same 224 px as its three buttons. */
void
ui_regen_button_create(lv_obj_t *screen)
{
	lv_obj_t *btn;

	btn = lv_obj_create(screen);
	lv_obj_set_size(btn, 224, 64);
	lv_obj_align(btn, LV_ALIGN_RIGHT_MID, -8, 288);
	lv_obj_set_style_border_width(btn, 1, 0);
	lv_obj_set_style_border_width(btn, 3, LV_STATE_PRESSED);
	lv_obj_set_style_radius(btn, 12, 0);
	lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(btn, 8);
	lv_obj_add_event_cb(btn, prv_regen_btn_cb, LV_EVENT_LONG_PRESSED, NULL);
	s_regen_btn_lbl = lv_label_create(btn);
	lv_obj_set_style_text_font(s_regen_btn_lbl, &lv_font_montserrat_24, 0);
	lv_obj_center(s_regen_btn_lbl);
	s_regen_btn = btn;
	prv_regen_btn_refresh();
}

/* While dragging: update the readout only, never the Zombie. */
static void
prv_regen_changed_cb(lv_event_t *e)
{
	int mag;

	(void)e;
	mag = lv_slider_get_value(s_regen_slider);
	lv_label_set_text_fmt(s_regen_lbl, "REGEN LIMIT  -%d%%", mag);
	lv_obj_set_style_text_color(s_regen_lbl, CLR_TEXT_BRIGHT, 0);
}

/* On release: write the (negative) magnitude to regenmax. */
static void
prv_regen_released_cb(lv_event_t *e)
{
	int mag;
	bool ok;

	(void)e;
	mag = lv_slider_get_value(s_regen_slider);
	ok = dashboard_vcu_set_param(REGEN_PARAM_ID, -(float)mag);
	lv_label_set_text_fmt(s_regen_lbl,
	    ok ? "REGEN  -%d%%  " LV_SYMBOL_OK : "REGEN  -%d%%  (no VCU)", mag);
	lv_obj_set_style_text_color(s_regen_lbl, ok ? CLR_GREEN : CLR_AMBER, 0);
}

/*
 * Platform -> UI: the Zombie's regenmax, read back. Moves the slider to
 * it, except under a finger that is dragging.
 */
extern "C" void
dashboard_ui_set_regen_current(float pct)
{
	int mag;

	mag = (int)lroundf(-pct); /* regenmax is negative */
	if (mag < 0)
		mag = 0;
	s_regen_live_mag = mag; /* the button: raw, 0 = OFF */
	if (mag > 0)
		s_regen_on_mag = mag;
	s_regen_pending = false;
	prv_regen_btn_refresh();
	if (mag < REGEN_MAG_MIN)
		mag = REGEN_MAG_MIN;
	if (mag > REGEN_MAG_MAX)
		mag = REGEN_MAG_MAX;
	s_regen_current_mag = mag;
	s_regen_have_current = true;
	if (s_regen_slider == NULL || /* applied when built */
	    lv_obj_has_state(s_regen_slider, LV_STATE_PRESSED))
		return;
	lv_slider_set_value(s_regen_slider, mag, LV_ANIM_OFF);
	if (s_regen_live_mag == 0) {
		set_label(s_regen_lbl, "REGEN OFF  (release slider to set)");
		lv_obj_set_style_text_color(s_regen_lbl, CLR_AMBER, 0);
		return;
	}
	lv_label_set_text_fmt(s_regen_lbl, "REGEN LIMIT  -%d%%", mag);
	lv_obj_set_style_text_color(s_regen_lbl, CLR_TEXT_BRIGHT, 0);
}

static void
prv_vcu_grid(lv_obj_t *scr)
{
	const lv_coord_t card_w =
	    (LCD_H_RES - 12 - NAV_SAFE_RIGHT - 4 * 12) / 5;
	lv_obj_t *grid, *card, *nm;
	int i;

	grid = lv_obj_create(scr);
	lv_obj_set_size(grid, LCD_H_RES - 12 - NAV_SAFE_RIGHT,
	    LCD_V_RES - NAV_SAFE_TOP - 12);
	lv_obj_align(grid, LV_ALIGN_TOP_LEFT, 12, NAV_SAFE_TOP);
	lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(grid, 0, 0);
	lv_obj_set_style_pad_all(grid, 0, 0);
	lv_obj_set_style_pad_row(grid, 12, 0);
	lv_obj_set_style_pad_column(grid, 12, 0);
	lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLLABLE);

	for (i = 0; i < ST_N; i++) { /* five cards a row */
		card = lv_obj_create(grid);
		lv_obj_set_size(card, card_w, 118);
		lv_obj_set_style_bg_color(card, CLR_PANEL, 0);
		lv_obj_set_style_border_color(card, CLR_BORDER, 0);
		lv_obj_set_style_border_width(card, 1, 0);
		lv_obj_set_style_radius(card, 8, 0);
		lv_obj_set_style_pad_all(card, 10, 0);
		lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
		nm = lv_label_create(card);
		set_label(nm, st_name[i]);
		lv_obj_set_style_text_color(nm, CLR_TEXT_MID, 0);
		lv_obj_set_style_text_font(nm, &lv_font_montserrat_18, 0);
		lv_obj_align(nm, LV_ALIGN_TOP_LEFT, 0, 0);
		s_st_val[i] = lv_label_create(card);
		set_label(s_st_val[i], "--");
		lv_obj_set_style_text_color(s_st_val[i], CLR_TEXT_BRIGHT, 0);
		lv_obj_set_style_text_font(s_st_val[i], &lv_font_montserrat_40,
		    0);
		lv_obj_align(s_st_val[i], LV_ALIGN_BOTTOM_LEFT, 0, 0);
	}
}

/*
 * Regen strip along the bottom, clear of the nav cluster. It starts at
 * the Zombie's regenmax once read back, else at a default shown grey with
 * a "?".
 */
static void
prv_vcu_regen_strip(lv_obj_t *scr)
{
	lv_obj_t *rc;
	int start;

	rc = lv_obj_create(scr);
	lv_obj_set_size(rc, LCD_H_RES - NAV_SAFE_RIGHT - 24, 96);
	lv_obj_align(rc, LV_ALIGN_BOTTOM_LEFT, 12, -12);
	lv_obj_set_style_bg_color(rc, CLR_PANEL, 0);
	lv_obj_set_style_bg_opa(rc, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(rc, CLR_BORDER, 0);
	lv_obj_set_style_border_width(rc, 1, 0);
	lv_obj_set_style_radius(rc, 8, 0);
	lv_obj_set_style_pad_all(rc, 14, 0);
	lv_obj_clear_flag(rc, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(rc, LV_OBJ_FLAG_CLICKABLE); /* absorb near-misses */

	start = s_regen_have_current ? s_regen_current_mag : REGEN_MAG_DEFAULT;
	s_regen_lbl = lv_label_create(rc);
	if (s_regen_live_mag == 0)
		set_label(s_regen_lbl, "REGEN OFF  (release slider to set)");
	else if (s_regen_have_current)
		lv_label_set_text_fmt(s_regen_lbl, "REGEN LIMIT  -%d%%", start);
	else
		lv_label_set_text_fmt(s_regen_lbl, "REGEN LIMIT  -%d%%  ?",
		    start);
	lv_obj_set_style_text_color(s_regen_lbl,
	    s_regen_live_mag == 0    ? CLR_AMBER :
		s_regen_have_current ? CLR_TEXT_BRIGHT :
				       CLR_TEXT_MID,
	    0);
	lv_obj_set_style_text_font(s_regen_lbl, &lv_font_montserrat_24, 0);
	lv_obj_align(s_regen_lbl, LV_ALIGN_TOP_LEFT, 0, 0);

	/*
	 * Inset 68 px: the knob bulges 14 px past the bar and must not clip at
	 * the right end. Fat bar and 22 px extra touch area for a fingertip.
	 */
	s_regen_slider = lv_slider_create(rc);
	lv_obj_set_width(s_regen_slider, LCD_H_RES - NAV_SAFE_RIGHT - 24 - 68);
	lv_obj_set_height(s_regen_slider, 28);
	lv_obj_align(s_regen_slider, LV_ALIGN_BOTTOM_MID, 0, 0);
	lv_slider_set_range(s_regen_slider, REGEN_MAG_MIN, REGEN_MAG_MAX);
	lv_slider_set_value(s_regen_slider, start, LV_ANIM_OFF);
	lv_obj_set_style_bg_color(s_regen_slider, CLR_BORDER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(s_regen_slider, CLR_GREEN, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(s_regen_slider, CLR_GREEN, LV_PART_KNOB);
	lv_obj_set_style_pad_all(s_regen_slider, 14, LV_PART_KNOB);
	lv_obj_set_ext_click_area(s_regen_slider, 22);
	lv_obj_add_event_cb(s_regen_slider, prv_regen_changed_cb,
	    LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(s_regen_slider, prv_regen_released_cb,
	    LV_EVENT_RELEASED, NULL);
}

/*
 * Built on first use. No tap-anywhere-home here (prv_add_home_button):
 * it would take the slider's taps; home is in the nav cluster.
 */
lv_obj_t *
ui_vcu_screen(void)
{

	if (s_scr_vcu != NULL)
		return (s_scr_vcu);
	s_scr_vcu = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(s_scr_vcu, CLR_BG, 0);
	lv_obj_set_style_bg_opa(s_scr_vcu, LV_OPA_COVER, 0);
	lv_obj_clear_flag(s_scr_vcu, LV_OBJ_FLAG_SCROLLABLE);
	prv_vcu_grid(s_scr_vcu);
	prv_vcu_regen_strip(s_scr_vcu);
	prv_add_arrow_nav(s_scr_vcu);
	return (s_scr_vcu);
}

#define SRC_STALE_MS 3000 /* a card's source quiet this long: "--" */

static bool
src_fresh(uint32_t last, uint32_t now)
{

	return (last != 0 && now - last < SRC_STALE_MS);
}

/*
 * One card: the value, or a grey "--" when its source is quiet (`ok`
 * false). The color is only set when it changes.
 */
static void
set_val(int i, bool ok, const char *fmt, double v)
{
	static signed char shown[ST_N]; /* 0 unset, 1 live, -1 stale */
	char b[24];

	if (shown[i] != (ok ? 1 : -1)) {
		lv_obj_set_style_text_color(s_st_val[i],
		    ok ? CLR_TEXT_BRIGHT : CLR_TEXT_DIM, 0);
		shown[i] = ok ? 1 : -1;
	}
	if (!ok) {
		set_label(s_st_val[i], "--");
		return;
	}
	snprintf(b, sizeof(b), fmt, v);
	set_label(s_st_val[i], b);
}

/*
 * Sources: SoC 0x355; pack V / A, battery temp 0x356 (PolyBMS); power
 * 0x510 or 0x356; motor / inverter / shunt temps 0x513 (motor and
 * inverter also blank while the Zombie is Off: GS450H); 12 V 0x511 or
 * 0x210; gear the shifter (0x312).
 */
void
ui_vcu_update(const DashData *d)
{
	static const char *gnm[] = {"P", "R", "N", "D"};
	uint32_t now;
	bool bms, t513, run;

	if (s_st_val[0] == NULL) /* not built yet */
		return;
	now = (uint32_t)(esp_timer_get_time() / 1000);
	bms = src_fresh(d->last_ms_0x356, now);
	t513 = src_fresh(d->last_ms_0x125, now);
	run = t513 && d->vcu_opmode != 0;

	set_val(ST_SOC, src_fresh(d->last_ms_0x355, now), "%.0f %%",
	    d->soc_pct);
	set_val(ST_SPEED, true, "%.0f " UNITS_SPEED_LABEL,
	    SPEED_TO_DISPLAY(d->speed));
	set_val(ST_POWER, src_fresh(d->last_ms_0x510, now) || bms, "%.0f kW",
	    d->power_kw);
	set_val(ST_PACKV, bms, "%.0f V", d->pack_volts);
	set_val(ST_PACKA, bms, "%.0f A", d->pack_amps);
	set_val(ST_RANGE, d->range_dist >= 0.0f, "%.0f " UNITS_DIST_LABEL,
	    DIST_TO_DISPLAY(d->range_dist));
	set_val(ST_MOTOR, run, "%.0f C", d->motor_temp_c);
	set_val(ST_INV, run, "%.0f C", d->inverter_temp_c);
	set_val(ST_BATT, bms, "%.0f C", d->batt_temp_c);
	set_val(ST_SHUNT, t513, "%.0f C", d->aux_temp_c);
	set_val(ST_AUX,
	    src_fresh(d->last_ms_0x511, now) ||
		src_fresh(d->last_ms_0x210, now),
	    "%.1f V", d->aux_volts);
	set_label(s_st_val[ST_GEAR],
	    (src_fresh(d->last_ms_0x312, now) && d->gear < 4) ? gnm[d->gear] :
								"--");
	set_val(ST_ODO, true, "%.0f " UNITS_DIST_LABEL,
	    DIST_TO_DISPLAY(d->odo_total_miles));
	set_val(ST_TRIP, true, "%.1f " UNITS_DIST_LABEL,
	    DIST_TO_DISPLAY(d->trip_miles));
	set_val(ST_CANLOAD, true, "%.0f %%", d->can_load_pct);
}
