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
#include <stdio.h>
#include <math.h>

static lv_obj_t *s_scr_vcu = NULL;

// ── Status screen: clean live-values grid, fed from g_dash (CAN) ─────────
enum { ST_SOC, ST_SPEED, ST_POWER, ST_PACKV, ST_PACKA, ST_RANGE,
       ST_MOTOR, ST_INV, ST_BATT, ST_SHUNT, ST_AUX, ST_GEAR, ST_ODO,
       ST_TRIP, ST_CANLOAD, ST_N };
static const char *st_name[ST_N] = {
    "SOC", "SPEED", "POWER", "PACK V", "PACK A", "RANGE",
    "MOTOR", "INVERTER", "BATTERY", "SHUNT", "AUX 12V", "GEAR", "ODO",
    "TRIP", "CAN LOAD" };
static lv_obj_t *s_st_val[ST_N];

// ── Regen limit slider (guarded live-tune of ZombieVerter regenmax #61) ──────
// Regen is the truck's PRIMARY decel right now (no service brakes yet), so this
// widget is deliberately guarded: a FLOOR so you can't weaken braking past
// -10%, and it applies ONLY on finger-release (not during drag). Park-test only.
#define REGEN_PARAM_ID   61        // ZombieVerter "regenmax"
#define REGEN_MAG_MIN    10        // % floor: always at least -10% regen
#define REGEN_MAG_MAX    35        // % ceiling of regen magnitude
#define REGEN_MAG_DEFAULT 20       // slider start position (not applied until release)
static lv_obj_t *s_regen_slider = NULL;
static lv_obj_t *s_regen_lbl    = NULL;
static int  s_regen_current_mag = REGEN_MAG_DEFAULT;  // magnitude to show; from VCU once read
static bool s_regen_have_current = false;             // true once the VCU has reported a value

// Regen ON/OFF button (home screen, snow/ice). OFF writes regenmax = 0; ON
// restores the last non-zero value the VCU reported. Long-press only, so a
// stray tap while driving can't drop regen. The button shows the VCU's
// read-back value, never the value we asked for. Never saved to flash: a
// Zombie power cycle returns to its saved regenmax.
static lv_obj_t *s_regen_btn     = NULL;
static lv_obj_t *s_regen_btn_lbl = NULL;
static int  s_regen_live_mag = -1;             // VCU regenmax magnitude, -1 = not read yet
static int  s_regen_on_mag   = REGEN_MAG_MIN;  // restore value for ON (last non-zero read)
static bool s_regen_pending  = false;          // write sent, waiting for read-back

static void prv_regen_btn_refresh(void)
{
    lv_color_t fg, bg;
    lv_opa_t   bg_opa;

    if (!s_regen_btn) return;
    if (s_regen_pending || s_regen_live_mag < 0) {
        lv_label_set_text(s_regen_btn_lbl, s_regen_pending ? "REGEN ..." : "REGEN ?");
        fg = CLR_TEXT_MID; bg = CLR_PANEL; bg_opa = LV_OPA_COVER;
    } else if (s_regen_live_mag == 0) {
        lv_label_set_text(s_regen_btn_lbl, "REGEN OFF");
        fg = CLR_BG; bg = CLR_AMBER; bg_opa = LV_OPA_COVER;
    } else {
        lv_label_set_text_fmt(s_regen_btn_lbl, "REGEN -%d%%", s_regen_live_mag);
        fg = CLR_GREEN; bg = CLR_PANEL; bg_opa = LV_OPA_COVER;
    }
    lv_obj_set_style_text_color(s_regen_btn_lbl, fg, 0);
    lv_obj_set_style_bg_color(s_regen_btn, bg, 0);
    lv_obj_set_style_bg_opa(s_regen_btn, bg_opa, 0);
    lv_obj_set_style_border_color(s_regen_btn,
                                  s_regen_live_mag == 0 ? CLR_AMBER : CLR_GREEN, 0);
}

// Long-press: toggle. Unknown state (no read-back yet) does nothing.
static void prv_regen_btn_cb(lv_event_t *e)
{
    int target;

    (void)e;
    if (s_regen_live_mag < 0 || s_regen_pending) return;
    target = (s_regen_live_mag == 0) ? s_regen_on_mag : 0;
    if (dashboard_vcu_set_param(REGEN_PARAM_ID, -(float)target)) {
        s_regen_pending = true;
    } else {
        lv_label_set_text(s_regen_btn_lbl, "NO VCU");
        lv_obj_set_style_text_color(s_regen_btn_lbl, CLR_AMBER, 0);
        return;
    }
    prv_regen_btn_refresh();
}

// Right panel, under the nav cluster; same 224px span as the three nav buttons.
void ui_regen_button_create(lv_obj_t *screen)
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

// While dragging: update the readout only — do NOT touch the VCU.
static void prv_regen_changed_cb(lv_event_t *e)
{
    (void)e;
    int mag = lv_slider_get_value(s_regen_slider);
    lv_label_set_text_fmt(s_regen_lbl, "REGEN LIMIT  -%d%%", mag);
    lv_obj_set_style_text_color(s_regen_lbl, CLR_TEXT_BRIGHT, 0);
}

// On release: commit the (negative) magnitude to regenmax and flag it applied.
static void prv_regen_released_cb(lv_event_t *e)
{
    (void)e;
    int mag = lv_slider_get_value(s_regen_slider);
    bool ok = dashboard_vcu_set_param(REGEN_PARAM_ID, -(float)mag);
    lv_label_set_text_fmt(s_regen_lbl, ok ? "REGEN  -%d%%  " LV_SYMBOL_OK
                                          : "REGEN  -%d%%  (no VCU)", mag);
    lv_obj_set_style_text_color(s_regen_lbl, ok ? CLR_GREEN : CLR_AMBER, 0);
}

// Platform → UI: the VCU's current regenmax. Boots the slider at the real value;
// won't yank the knob out from under a finger that's mid-drag.
extern "C" void dashboard_ui_set_regen_current(float pct)
{
    int mag = (int)lroundf(-pct);                 // regenmax is negative → magnitude
    if (mag < 0) mag = 0;
    s_regen_live_mag = mag;                       // regen button: raw, 0 = OFF
    if (mag > 0) s_regen_on_mag = mag;
    s_regen_pending = false;
    prv_regen_btn_refresh();
    if (mag < REGEN_MAG_MIN) mag = REGEN_MAG_MIN;
    if (mag > REGEN_MAG_MAX) mag = REGEN_MAG_MAX;
    s_regen_current_mag  = mag;
    s_regen_have_current = true;
    if (!s_regen_slider) return;                  // not built yet → applied on build
    if (lv_obj_has_state(s_regen_slider, LV_STATE_PRESSED)) return;  // don't fight a drag
    lv_slider_set_value(s_regen_slider, mag, LV_ANIM_OFF);
    if (s_regen_live_mag == 0) {
        lv_label_set_text(s_regen_lbl, "REGEN OFF  (release slider to set)");
        lv_obj_set_style_text_color(s_regen_lbl, CLR_AMBER, 0);
        return;
    }
    lv_label_set_text_fmt(s_regen_lbl, "REGEN LIMIT  -%d%%", mag);
    lv_obj_set_style_text_color(s_regen_lbl, CLR_TEXT_BRIGHT, 0);
}

lv_obj_t *ui_vcu_screen(void)
{
    if (s_scr_vcu) return s_scr_vcu;
    s_scr_vcu = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_vcu, CLR_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_vcu, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_scr_vcu, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *grid = lv_obj_create(s_scr_vcu);
    lv_obj_set_size(grid, LCD_H_RES - 12 - NAV_SAFE_RIGHT, LCD_V_RES - NAV_SAFE_TOP - 12);
    lv_obj_align(grid, LV_ALIGN_TOP_LEFT, 12, NAV_SAFE_TOP);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_set_style_pad_all(grid, 0, 0);
    lv_obj_set_style_pad_row(grid, 12, 0);
    lv_obj_set_style_pad_column(grid, 12, 0);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLLABLE);

    const lv_coord_t card_w = (LCD_H_RES - 12 - NAV_SAFE_RIGHT - 4 * 12) / 5;  // 5/row
    for (int i = 0; i < ST_N; i++) {
        lv_obj_t *card = lv_obj_create(grid);
        lv_obj_set_size(card, card_w, 118);
        lv_obj_set_style_bg_color(card, CLR_PANEL, 0);
        lv_obj_set_style_border_color(card, CLR_BORDER, 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_radius(card, 8, 0);
        lv_obj_set_style_pad_all(card, 10, 0);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *nm = lv_label_create(card);
        lv_label_set_text(nm, st_name[i]);
        lv_obj_set_style_text_color(nm, CLR_TEXT_MID, 0);
        lv_obj_set_style_text_font(nm, &lv_font_montserrat_18, 0);
        lv_obj_align(nm, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_obj_t *vl = lv_label_create(card);
        lv_label_set_text(vl, "--");
        lv_obj_set_style_text_color(vl, CLR_TEXT_BRIGHT, 0);
        lv_obj_set_style_text_font(vl, &lv_font_montserrat_40, 0);
        lv_obj_align(vl, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        s_st_val[i] = vl;
    }

    // ── Regen limit strip: lower band, clear of the right-middle nav cluster ──
    lv_obj_t *rc = lv_obj_create(s_scr_vcu);
    lv_obj_set_size(rc, LCD_H_RES - NAV_SAFE_RIGHT - 24, 96);
    lv_obj_align(rc, LV_ALIGN_BOTTOM_LEFT, 12, -12);
    lv_obj_set_style_bg_color(rc, CLR_PANEL, 0);
    lv_obj_set_style_bg_opa(rc, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(rc, CLR_BORDER, 0);
    lv_obj_set_style_border_width(rc, 1, 0);
    lv_obj_set_style_radius(rc, 8, 0);
    lv_obj_set_style_pad_all(rc, 14, 0);
    lv_obj_clear_flag(rc, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(rc, LV_OBJ_FLAG_CLICKABLE);   // absorb taps so a near-miss doesn't nav home

    // Start at the VCU's real regenmax if we've read it back; else a safe default
    // (shown greyed with a "?" so it's obvious it isn't the confirmed live value).
    int start_mag = s_regen_have_current ? s_regen_current_mag : REGEN_MAG_DEFAULT;

    s_regen_lbl = lv_label_create(rc);
    if (s_regen_live_mag == 0)
        lv_label_set_text(s_regen_lbl, "REGEN OFF  (release slider to set)");
    else if (s_regen_have_current)
        lv_label_set_text_fmt(s_regen_lbl, "REGEN LIMIT  -%d%%", start_mag);
    else
        lv_label_set_text_fmt(s_regen_lbl, "REGEN LIMIT  -%d%%  ?", start_mag);
    lv_obj_set_style_text_color(s_regen_lbl, s_regen_live_mag == 0 ? CLR_AMBER :
                                s_regen_have_current ? CLR_TEXT_BRIGHT : CLR_TEXT_MID, 0);
    lv_obj_set_style_text_font(s_regen_lbl, &lv_font_montserrat_24, 0);
    lv_obj_align(s_regen_lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_regen_slider = lv_slider_create(rc);
    // -68 (not -28): extra inset so the knob, which bulges 14px past the bar,
    // isn't clipped by rc's right edge at the full-right (max) position.
    lv_obj_set_width(s_regen_slider, LCD_H_RES - NAV_SAFE_RIGHT - 24 - 68);
    lv_obj_set_height(s_regen_slider, 28);                 // fat bar for a fingertip
    lv_obj_align(s_regen_slider, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_slider_set_range(s_regen_slider, REGEN_MAG_MIN, REGEN_MAG_MAX);  // magnitude; floor guards weak end
    lv_slider_set_value(s_regen_slider, start_mag, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_regen_slider, CLR_BORDER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_regen_slider, CLR_GREEN, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_regen_slider, CLR_GREEN, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_regen_slider, 14, LV_PART_KNOB);  // knob bulges past the bar
    lv_obj_set_ext_click_area(s_regen_slider, 22);        // vertical near-misses still grab it
    lv_obj_add_event_cb(s_regen_slider, prv_regen_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_regen_slider, prv_regen_released_cb, LV_EVENT_RELEASED, NULL);

    // NOTE: no prv_add_home_button() here — that makes the WHOLE screen a
    // tap-to-home target, which steals taps meant for the slider. This screen is
    // now interactive; home is still reachable via the 🏠 in the arrow cluster.
    prv_add_arrow_nav(s_scr_vcu);
    return s_scr_vcu;
}

void ui_vcu_update(const DashData *d)
{
    if (!s_st_val[0]) return;   // status screen not built yet
    static const char *gnm[] = {"P", "R", "N", "D"};
    char b[24];
    snprintf(b, sizeof b, "%.0f %%", d->soc_pct);         lv_label_set_text(s_st_val[ST_SOC],   b);
    snprintf(b, sizeof b, "%.0f",    d->speed);           lv_label_set_text(s_st_val[ST_SPEED], b);
    snprintf(b, sizeof b, "%.0f kW", d->power_kw);        lv_label_set_text(s_st_val[ST_POWER], b);
    snprintf(b, sizeof b, "%.0f V",  d->pack_volts);      lv_label_set_text(s_st_val[ST_PACKV], b);
    snprintf(b, sizeof b, "%.0f A",  d->pack_amps);       lv_label_set_text(s_st_val[ST_PACKA], b);
    if (d->range_dist < 0.0f) snprintf(b, sizeof b, "--");
    else snprintf(b, sizeof b, "%.0f %s", DIST_TO_DISPLAY(d->range_dist), UNITS_DIST_LABEL);
    lv_label_set_text(s_st_val[ST_RANGE], b);
    // Motor/inverter temps are inverter-sourced (GS450H) — grey + "--" when Off.
    int t_stale = (d->vcu_opmode == 0);
    static int last_t_stale = -1;
    if (t_stale != last_t_stale) {
        lv_color_t c = t_stale ? CLR_TEXT_DIM : CLR_TEXT_BRIGHT;
        lv_obj_set_style_text_color(s_st_val[ST_MOTOR], c, 0);
        lv_obj_set_style_text_color(s_st_val[ST_INV],   c, 0);
        last_t_stale = t_stale;
    }
    if (t_stale) {
        lv_label_set_text(s_st_val[ST_MOTOR], "--");
        lv_label_set_text(s_st_val[ST_INV],   "--");
    } else {
        snprintf(b, sizeof b, "%.0f C", d->motor_temp_c);    lv_label_set_text(s_st_val[ST_MOTOR], b);
        snprintf(b, sizeof b, "%.0f C", d->inverter_temp_c); lv_label_set_text(s_st_val[ST_INV],   b);
    }
    snprintf(b, sizeof b, "%.0f C",  d->batt_temp_c);     lv_label_set_text(s_st_val[ST_BATT],  b);
    snprintf(b, sizeof b, "%.0f C",  d->aux_temp_c);      lv_label_set_text(s_st_val[ST_SHUNT], b);
    snprintf(b, sizeof b, "%.1f V",  d->aux_volts);       lv_label_set_text(s_st_val[ST_AUX],   b);
    lv_label_set_text(s_st_val[ST_GEAR], d->gear < 4 ? gnm[d->gear] : "-");
    snprintf(b, sizeof b, "%.0f",    d->odo_total_miles); lv_label_set_text(s_st_val[ST_ODO],   b);
    snprintf(b, sizeof b, "%.1f",    d->trip_miles);      lv_label_set_text(s_st_val[ST_TRIP],  b);
    snprintf(b, sizeof b, "%.0f %%", d->can_load_pct);    lv_label_set_text(s_st_val[ST_CANLOAD], b);
}

