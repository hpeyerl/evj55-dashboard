// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_home.cpp — home screen
//
//  Layout (landscape 1280×720):
//
//  ┌──────────────┬──┬──────────────────────┬──┬────────────┐
//  │ 5× half-arc  │S │                      │P │ Efficiency │
//  │ meter gauges │O │    157  km/h          │W │ Trip kWh  │
//  │ inv/mot/bat  │C │    D  PRND            │R │ Range     │
//  │ pack V/A     │  │                      │  │ 12V aux   │
//  ├──────────────┴──┴──────────────────────┴──┴────────────┤
//  │  CAN 500kbps            ESP32-P4 | M5Stack Tab5    ●   │
//  └──────────────────────────────────────────────────────────┘
//
//  Left/right panels have large inner border-radius for bracket effect.
//  Meter gauges: half-circle arc + colored zone arcs + needle line.
//  SOC arc:   "(" shape left of speed. fills CW. cyan≥50% amber 21-49% red≤20%.
//  Power arc: ")" shape right of speed. zero=center, orange=drive, green=regen.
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
#include <cstring>
#ifdef __linux__
#include <sys/statvfs.h>   // read-only-root health check (Pi/CM3 build)
#endif

LV_FONT_DECLARE(lv_font_montserrat_150)

static Meter s_inv_meter;
static Meter s_mot_meter;
static Meter s_bat_meter;
static Meter s_pv_meter;
static Meter s_pa_meter;
static Meter s_aux_meter;
static Meter s_dcdc_meter;

#define SOC_TICKS 100
#define PWR_TICKS 100
static lv_obj_t *s_arc_combs   = NULL;   // container for both comb arcs (single fade handle)
static ui_comb_t *s_soc_comb   = NULL;   // SOC comb: fills bottom->top
static ui_comb_t *s_pwr_comb   = NULL;   // power comb: center-zero, drive up / regen down
static lv_obj_t *s_lbl_soc_pct = NULL;
static lv_obj_t *s_lbl_range   = NULL;
static lv_obj_t *s_lbl_pwr_val = NULL;
static lv_obj_t *s_lbl_speed   = NULL;
static lv_obj_t *s_lbl_prnd[4];
static lv_obj_t *s_lbl_range_badge = NULL;   // VCU Gear (27), read back over SDO
static lv_obj_t *s_lbl_motor_badge = NULL;   // VCU MotActive (129), read back over SDO
static lv_obj_t *s_lbl_clock       = NULL;
static lv_obj_t *s_lbl_date        = NULL;
static lv_obj_t *s_lbl_cruise    = NULL;  // cruise speed target
static lv_obj_t *s_lbl_cruise_st = NULL;  // CC / SET / RES indicator
static lv_obj_t *s_dot_can     = NULL;   // CAN0 liveness
static lv_obj_t *s_dot_can1    = NULL;   // CAN1 liveness
static lv_obj_t *s_dot_wifi    = NULL;
static lv_obj_t *s_dot_rw      = NULL;   // read-write-root warning (should be ro)
static lv_obj_t *s_lte_bar[4];           // LTE signal bars (no modem yet: dim)
static lv_obj_t *s_lbl_odo_val      = NULL;
static lv_obj_t *s_lbl_trip_odo_val = NULL;


// ── ui_home_create ────────────────────────────────────────────────────────
void ui_home_create(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, CLR_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    const lv_coord_t W      = LCD_H_RES;
    const lv_coord_t H      = LCD_V_RES;
    const lv_coord_t MAIN_H = H;          // full height — bottom tab bar removed


    // ── Left panel — bracket shape via radius on inner-top and inner-bottom corners
    lv_obj_t *left = lv_obj_create(scr);
    lv_obj_set_pos(left, 0, 0);
    lv_obj_set_size(left, LEFT_W, MAIN_H);
    lv_obj_set_style_bg_opa(left, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(left, 0, 0);
    lv_obj_set_style_radius(left, 0, 0);
    // Bracket curve: large radius on right side
    lv_obj_set_style_pad_all(left, 0, 0);
    lv_obj_clear_flag(left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(left, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    // Meters are children of left panel — coords relative to left panel
    lv_coord_t meter_cx = LEFT_W / 2;
    lv_coord_t meter_spacing = (MAIN_H - 20) / 7;
    lv_coord_t cy0 = meter_spacing / 2 + 8;   // arc top clear of the edge

    make_meter(&s_inv_meter, left, meter_cx, cy0 + 0*meter_spacing,
               126, 153, "Inverter");
    make_meter(&s_mot_meter, left, meter_cx, cy0 + 1*meter_spacing,
               126, 153, "Motor");
    make_meter(&s_bat_meter, left, meter_cx, cy0 + 2*meter_spacing,
               126, 153, "HV Battery");
    // Pack V: range 290-450V = 160V = 180°
    // Zones: 290-299 (10°)=red, 300-340 (45°)=orange, 341-430 (100°)=green, 430-450 (22°)=red
    // green_end=10°, yellow_end=55° passed to make_meter; arc_red resized + extra arc added
    make_meter(&s_pv_meter,  left, meter_cx, cy0 + 3*meter_spacing,
               10, 55, "Pack V");
    meter_volt_zones(&s_pv_meter, left, meter_cx, cy0 + 3*meter_spacing,
                     235, 338);

    make_meter(&s_pa_meter,  left, meter_cx, cy0 + 4*meter_spacing,
               90, 90, "Pack A");

    // Pack A: green left half, orange right half (regen / drive)
    lv_obj_set_style_arc_color(s_pa_meter.arc_green, CLR_GREEN, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_pa_meter.arc_green, CLR_GREEN, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_pa_meter.arc_yellow, CLR_ORANGE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_pa_meter.arc_yellow, CLR_ORANGE, LV_PART_INDICATOR);

    // 12 V aux: 10-16 V = 180 deg. Red < 11.8, orange < 12.4, green to 14.8.
    make_meter(&s_aux_meter, left, meter_cx, cy0 + 5*meter_spacing,
               54, 72, "12V Aux");
    meter_volt_zones(&s_aux_meter, left, meter_cx, cy0 + 5*meter_spacing,
                     252, 324);

    // 12 V load = DC-DC output current: 0-120 A, amber from 90, red from 105.
    make_meter(&s_dcdc_meter, left, meter_cx, cy0 + 6*meter_spacing,
               135, 158, "12V Amps");

    // ── SOC arc — "(" shape ───────────────────────────────────────────────
    // Arc center is placed to the RIGHT of left panel edge so only the
    // left-curving inner portion is visible on screen.
    // LVGL arc: 0=right/3-o'clock, goes CW. 
    // For a "(" shape we need the arc to sweep from ~top-left to bottom-left.
    // Center at (LEFT_W + ARC_R, MAIN_H/2), radius ARC_R.
    // Sweep from 120° to 240° (CW) = left-facing 120° arc.
    // 50% thicker than SVG sketch: stroke width = 21
    // ARC_R, ARC_W, ARC_START, ARC_END from dashboard_layout.h

    lv_coord_t soc_cx = LEFT_W + ARC_INSET;    // center x — off right edge of left panel
    lv_coord_t soc_cy = MAIN_H / 2;         // center y — vertical midpoint

    // Comb container — holds both arcs' ticks; single handle for the stale fade.
    // Full main area, transparent, overflow visible (ticks sit at arc radius).
    s_arc_combs = lv_obj_create(scr);
    lv_obj_set_pos(s_arc_combs, 0, 0);
    lv_obj_set_size(s_arc_combs, W, MAIN_H);
    lv_obj_set_style_bg_opa(s_arc_combs, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_arc_combs, 0, 0);
    lv_obj_set_style_pad_all(s_arc_combs, 0, 0);
    lv_obj_add_flag(s_arc_combs, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_clear_flag(s_arc_combs, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_arc_combs, LV_OBJ_FLAG_SCROLLABLE);

    // SOC comb — radial ticks along the "(" arc. Unlit ticks form the track;
    // update lights ticks bottom->top; a longer white marker rides the level.
    s_soc_comb = ui_comb_create(s_arc_combs, soc_cx, soc_cy, ARC_R, ARC_W,
                                ARC_START, ARC_END, SOC_TICKS, 10);

    // SoC readout inside the bottom of the arc, clear of the needle tip's sweep.
    s_lbl_soc_pct = make_readout(scr, "SoC", soc_cx - 20, soc_cy + 160);

    // ── Center ────────────────────────────────────────────────────────────
    const lv_coord_t CTR_X  = LEFT_W + 30;
    const lv_coord_t CTR_W  = W - RIGHT_W - 30 - CTR_X;
    lv_obj_t *ctr = lv_obj_create(scr);
    lv_obj_set_pos(ctr, CTR_X, 0);
    lv_obj_set_size(ctr, CTR_W, MAIN_H);
    lv_obj_set_style_bg_opa(ctr, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ctr, 0, 0);
    lv_obj_set_style_radius(ctr, 0, 0);
    lv_obj_clear_flag(ctr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ctr, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    s_lbl_speed = make_label(ctr, "0", CLR_WHITE, &lv_font_montserrat_150);
    lv_obj_align(s_lbl_speed, LV_ALIGN_CENTER, 0, -55);

    lv_obj_t *unit = make_label(ctr, UNITS_SPEED_LABEL, CLR_TEXT_MID,
                                 &lv_font_montserrat_18);
    lv_obj_align(unit, LV_ALIGN_CENTER, 0, 22);

    // PRND labels moved to right panel — see below

    // ── Odometer / Trip ───────────────────────────────────────────────────
    {
        lv_obj_t *h = make_label(ctr, "ODO", CLR_CYAN, &lv_font_montserrat_18);
        lv_obj_align(h, LV_ALIGN_CENTER, -60, 70);
    }
    s_lbl_odo_val = make_label(ctr, "0.0 " UNITS_DIST_LABEL, CLR_WHITE, &lv_font_montserrat_18);
    lv_obj_align(s_lbl_odo_val, LV_ALIGN_CENTER, 30, 70);

    {
        lv_obj_t *h = make_label(ctr, "TRIP", CLR_CYAN, &lv_font_montserrat_18);
        lv_obj_align(h, LV_ALIGN_CENTER, -60, 98);
    }
    s_lbl_trip_odo_val = make_label(ctr, "0.0 " UNITS_DIST_LABEL, CLR_WHITE, &lv_font_montserrat_18);
    lv_obj_align(s_lbl_trip_odo_val, LV_ALIGN_CENTER, 30, 98);
    // Long-press TRIP to zero it.
    lv_obj_add_flag(s_lbl_trip_odo_val, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_lbl_trip_odo_val, 20);
    lv_obj_add_event_cb(s_lbl_trip_odo_val,
                        [](lv_event_t *) { dashboard_trip_reset(); },
                        LV_EVENT_LONG_PRESSED, NULL);

    {
        lv_obj_t *h = make_label(ctr, "RANGE", CLR_CYAN, &lv_font_montserrat_18);
        lv_obj_align(h, LV_ALIGN_CENTER, -60, 126);
    }
    s_lbl_range = make_label(ctr, "-- " UNITS_DIST_LABEL, CLR_WHITE, &lv_font_montserrat_18);
    lv_obj_align(s_lbl_range, LV_ALIGN_CENTER, 30, 126);

    // Cruise indicator — sits above PRND row, hidden until active
    s_lbl_cruise_st = make_label(ctr, "", CLR_TEXT_DIM,
                                  &lv_font_montserrat_14);
    lv_obj_align(s_lbl_cruise_st, LV_ALIGN_BOTTOM_MID, -40, -70);

    s_lbl_cruise = make_label(ctr, "", CLR_CYAN,
                               &lv_font_montserrat_24);
    lv_obj_align(s_lbl_cruise, LV_ALIGN_BOTTOM_MID, 20, -66);

    // ── Power arc — ")" shape ─────────────────────────────────────────────
    // Mirror of SOC arc. Center to the LEFT of right panel edge.
    // Sweep from 300° to 60° (CW) = right-facing 120° arc.
    // PWR_ARC_START, PWR_ARC_END from dashboard_layout.h

    lv_coord_t pwr_cx = W - RIGHT_W - ARC_INSET;
    lv_coord_t pwr_cy = MAIN_H / 2;

    // Power comb — radial ticks along the ")" arc. a0..a0+160 crosses 0° (=360°)
    // at the midpoint, so tick PWR_TICKS/2 is the center/zero: drive lights
    // upward (orange), regen downward (green); a longer white marker rides it.
    s_pwr_comb = ui_comb_create(s_arc_combs, pwr_cx, pwr_cy, ARC_R, ARC_W,
                                PWR_ARC_START, PWR_ARC_START + 160, PWR_TICKS, 8);

    // kW readout, mirror of the SoC one.
    s_lbl_pwr_val = make_readout(scr, "kW", pwr_cx + 20, pwr_cy + 160);

    // G meter with the 0-100 timer under it, in the gap left of the SoC arc.
    ui_gmeter_create(scr, LEFT_W + 170, 175, 110);
    ui_launch_create(scr, LEFT_W + 60, 475, 250);
    ui_eco_create(scr, W - RIGHT_W - 60 - 250, 250);

    // ── Right panel ───────────────────────────────────────────────────────
    lv_obj_t *right = lv_obj_create(scr);
    lv_obj_set_pos(right, W - RIGHT_W, 0);
    lv_obj_set_size(right, RIGHT_W, MAIN_H);
    lv_obj_set_style_bg_opa(right, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(right, 0, 0);
    lv_obj_set_style_radius(right, 0, 0);
    lv_obj_set_style_pad_left(right, 14, 0);
    lv_obj_set_style_pad_top(right, 14, 0);
    lv_obj_clear_flag(right, LV_OBJ_FLAG_SCROLLABLE);

    // -- Status block, top of the right panel: clock, bus / WiFi icons,
    //    RANGE / MOTOR (status only; the M5Dial sets them).
    {
        lv_coord_t px = W - RIGHT_W;             // panel left edge
        lv_coord_t panel_cx = W - RIGHT_W / 2;   // horizontal center of right panel
        lv_coord_t row_y    = 104;

        s_lbl_clock = make_label(scr, "--:--", CLR_WHITE, &lv_font_montserrat_48);
        lv_obj_set_width(s_lbl_clock, RIGHT_W);
        lv_obj_set_style_text_align(s_lbl_clock, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(s_lbl_clock, px, 12);
        s_lbl_date = make_label(scr, "", CLR_TEXT_BRIGHT, &lv_font_montserrat_14);
        lv_obj_set_width(s_lbl_date, RIGHT_W);
        lv_obj_set_style_text_align(s_lbl_date, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(s_lbl_date, px, 70);

        s_dot_can = make_label(scr, LV_SYMBOL_LOOP, CLR_RED, &lv_font_montserrat_14);
        lv_obj_set_pos(s_dot_can, panel_cx - 76, row_y);
        s_dot_can1 = make_label(scr, LV_SYMBOL_LOOP, CLR_RED, &lv_font_montserrat_14);
        lv_obj_set_pos(s_dot_can1, panel_cx - 38, row_y);
        s_dot_wifi = make_label(scr, LV_SYMBOL_WIFI, CLR_RED, &lv_font_montserrat_14);
        lv_obj_set_pos(s_dot_wifi, panel_cx, row_y);

        // LTE: four bars, rising. Dim until the modem (BG95) reports signal.
        lv_obj_t *lte = lv_obj_create(scr);
        lv_obj_remove_style_all(lte);
        lv_obj_set_size(lte, 18, 14);
        lv_obj_set_pos(lte, panel_cx + 37, row_y + 1);
        lv_obj_clear_flag(lte, LV_OBJ_FLAG_SCROLLABLE);
        for (int i = 0; i < 4; i++) {
            s_lte_bar[i] = make_rect(lte, i * 5, 13 - (4 + 3 * i), 3, 4 + 3 * i,
                                     CLR_TEXT_DIM, 1);
        }

        // rw-root warning: hidden unless the eMMC (/mnt/ro) is mounted rw
        s_dot_rw = make_label(scr, LV_SYMBOL_WARNING, CLR_AMBER, &lv_font_montserrat_14);
        lv_obj_set_pos(s_dot_rw, panel_cx + 72, row_y);
        lv_obj_add_flag(s_dot_rw, LV_OBJ_FLAG_HIDDEN);
        // Names under the icons: can0 = truck CAN1, can1 = truck CAN2.
        const char *names[] = {"CAN1", "CAN2", "WiFi", "LTE"};
        lv_obj_t   *dots[]  = {s_dot_can, s_dot_can1, s_dot_wifi, lte};
        for (int i = 0; i < 4; i++) {
            lv_obj_t *n = make_label(scr, names[i], CLR_TEXT_MID,
                                     &lv_font_montserrat_10);
            lv_obj_set_width(n, 40);
            lv_obj_set_style_text_align(n, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_align_to(n, dots[i], LV_ALIGN_OUT_BOTTOM_MID, 0, 2);
        }

        const char *caps[] = {"RANGE", "MOTOR"};
        lv_obj_t  **vals[] = {&s_lbl_range_badge, &s_lbl_motor_badge};
        for (int i = 0; i < 2; i++) {
            lv_obj_t *c = make_label(scr, caps[i], CLR_TEXT_MID, &lv_font_montserrat_10);
            lv_obj_set_width(c, RIGHT_W / 2);
            lv_obj_set_style_text_align(c, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_pos(c, px + i * RIGHT_W / 2, 150);
            *vals[i] = make_label(scr, "--", CLR_TEXT_BRIGHT, &lv_font_montserrat_18);
            lv_obj_set_width(*vals[i], RIGHT_W / 2);
            lv_obj_set_style_text_align(*vals[i], LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_pos(*vals[i], px + i * RIGHT_W / 2, 164);
        }
    }

    // -- PRND between the arcs, under the SoC / kW readouts --
    {
        lv_coord_t prnd_y    = MAIN_H - 62;
        const char *gnames[] = {"P","R","N","D"};
        int x_off[]          = {-81, -27, 27, 81};
        for (int i = 0; i < 4; i++) {
            s_lbl_prnd[i] = make_label(scr, gnames[i], CLR_TEXT_DIM,
                                        &lv_font_montserrat_40);
            // Constant padding + (transparent) panel background: the "acked"
            // box is toggled on in the update by just flipping bg opacity, so
            // the glyph never shifts. Position compensates for the 8px pad.
            lv_obj_set_style_pad_all(s_lbl_prnd[i], 8, 0);
            lv_obj_set_style_radius(s_lbl_prnd[i], 8, 0);
            lv_obj_set_style_bg_color(s_lbl_prnd[i], CLR_PANEL, 0);
            lv_obj_set_style_bg_opa(s_lbl_prnd[i], LV_OPA_TRANSP, 0);
            lv_obj_set_pos(s_lbl_prnd[i], W / 2 + x_off[i] - 22, prnd_y - 8);
            // Read-only: the M5Dial is the shifter. PRND just reflects
            // selected gear (cyan, from 0x312) + confirmed dir (box, from VCU).
        }
        lv_obj_set_style_text_color(s_lbl_prnd[0], CLR_CYAN, 0);

    }

    // (bottom tab bar removed — navigation is the 🏠 ◀ ▶ cluster added below;
    //  MAIN_H now spans full height so the combs aren't cut off.)
    prv_add_arrow_nav(scr);
    ui_regen_button_create(scr);
}

// -- RANGE / MOTOR: Zombie Gear (27) / MotActive (129), read back over SDO.
//    Status only; the M5Dial sets them.
static const char *s_mode_names[2][4] = {
    { "LOW", "HIGH", "AUTO", "HI-LO" },
    { "MG1+2", "MG1", "MG2", "BLEND" },
};

static void prv_mode_badges_update(int hl, int mg)
{
    static int last[2] = { -2, -2 };
    lv_obj_t *lbl[2] = { s_lbl_range_badge, s_lbl_motor_badge };
    int v[2] = { hl, mg };
    int k;

    for (k = 0; k < 2; k++) {
        if (lbl[k] == NULL || v[k] == last[k])
            continue;
        lv_label_set_text(lbl[k], (v[k] >= 0 && v[k] < 4) ?
                          s_mode_names[k][v[k]] : "--");
        last[k] = v[k];
    }
}

// Clock and date, local time; only touched when the minute changes.
static void prv_clock_update(void)
{
    static int last_min = -1;
    struct tm tm;
    time_t t;
    char buf[32];

    if (s_lbl_clock == NULL)
        return;
    t = time(NULL);
    localtime_r(&t, &tm);
    if (tm.tm_min == last_min)
        return;
    last_min = tm.tm_min;
    strftime(buf, sizeof(buf), "%H:%M", &tm);
    lv_label_set_text(s_lbl_clock, buf);
    strftime(buf, sizeof(buf), "%a %d %b", &tm);
    lv_label_set_text(s_lbl_date, buf);
}

// ── ui_home_update ────────────────────────────────────────────────────────
void ui_home_update(const DashData *d)
{
    char buf[32];

    // ── CAN staleness dim ─────────────────────────────────────────────────
    // g_dash values FREEZE when frames stop (held, not zeroed — see the CAN read
    // loop in main_linux.cpp), so on a stale/dropped feed the numbers already hold;
    // we just dim the primary readouts by opacity to signal "held, not live". The
    // CAN dot (green<2s / amber<10s / red) conveys the severity; this is the cluster.
    {
        uint32_t sn_ms    = (uint32_t)(esp_timer_get_time() / 1000);
        bool     can_stale = (d->last_ms_any != 0) && ((sn_ms - d->last_ms_any) > 3000);
        static int stale_prev = -1;
        if ((int)can_stale != stale_prev) {
            lv_opa_t o = can_stale ? LV_OPA_40 : LV_OPA_COVER;
            if (s_lbl_speed)   lv_obj_set_style_text_opa(s_lbl_speed,   o, 0);
            if (s_lbl_soc_pct) lv_obj_set_style_text_opa(s_lbl_soc_pct, o, 0);
            if (s_lbl_pwr_val) lv_obj_set_style_text_opa(s_lbl_pwr_val, o, 0);
            if (s_arc_combs)   lv_obj_set_style_opa      (s_arc_combs, o, 0);
            stale_prev = (int)can_stale;
        }
    }

    // ── Meter gauge update helper ─────────────────────────────────────────
    // Updates needle position and value label; only calls set_style on color change
    // `stale` greys the readout: on GS450H the inverter-sourced motor/heatsink
    // temps are only meaningful while running, so dim them when opmode==Off.
    auto uptemp = [](Meter *m, float v, float vmin, float vmax,
                     float warn, float crit, lv_color_t *last_col, bool stale) {
        if (stale) {
            lv_color_t nc = CLR_TEXT_DIM;
            if (memcmp(&nc, last_col, sizeof nc) != 0) {
                update_needle(m, 0.0f);
                lv_label_set_text(m->lbl_val, "--");
                lv_obj_set_style_text_color(m->lbl_val, nc, 0);
                *last_col = nc;
            }
            return;
        }
        float pct = (v - vmin) / (vmax - vmin);
        update_needle(m, pct);
        char b[12];
        snprintf(b, sizeof(b), "%.0f C", v);
        lv_label_set_text(m->lbl_val, b);
        lv_color_t nc = v >= crit ? CLR_RED : v >= warn ? CLR_AMBER : CLR_GREEN;
        if (memcmp(&nc, last_col, sizeof(lv_color_t)) != 0) {
            lv_obj_set_style_text_color(m->lbl_val, nc, 0);
            *last_col = nc;
        }
    };

    static lv_color_t lc_inv = {0}, lc_mot = {0}, lc_bat = {0};
    static lv_color_t lc_pv  = {0}, lc_pa  = {0};

    // Temp meters: scale 0-150°C. Motor/inverter grey out when the VCU is Off.
    bool temp_stale = (d->vcu_opmode == 0);
    uptemp(&s_inv_meter, d->inverter_temp_c, 0, 150,
           WARN_INV_TEMP_C, CRIT_INV_TEMP_C, &lc_inv, temp_stale);
    uptemp(&s_mot_meter, d->motor_temp_c,    0, 150,
           WARN_MOTOR_TEMP_C, CRIT_MOTOR_TEMP_C, &lc_mot, temp_stale);
    uptemp(&s_bat_meter, d->batt_temp_c,     0,  60,
           WARN_BATT_TEMP_C, CRIT_BATT_TEMP_C, &lc_bat, false);

    // Pack voltage meter: scale 300-420V
    {
        float pct = (d->pack_volts - 290.0f) / 160.0f;
        update_needle(&s_pv_meter, pct);
        snprintf(buf, sizeof(buf), "%.0f V", d->pack_volts);
        lv_label_set_text(s_pv_meter.lbl_val, buf);
        lv_color_t nc = d->pack_volts < 300.0f ? CLR_RED   :
                        d->pack_volts < 341.0f ? CLR_ORANGE :
                        d->pack_volts <= 430.0f ? CLR_GREEN : CLR_RED;
        if (memcmp(&nc, &lc_pv, sizeof(lv_color_t)) != 0) {
            lv_obj_set_style_text_color(s_pv_meter.lbl_val, nc, 0);
            lc_pv = nc;
        }
    }

    // Pack amps meter: scale -500 to +500A, zero at center
    {
        float pct = (d->pack_amps + 500.0f) / 1000.0f;
        update_needle(&s_pa_meter, pct);
        snprintf(buf, sizeof(buf), "%.0f A", d->pack_amps);
        lv_label_set_text(s_pa_meter.lbl_val, buf);
        lv_color_t nc = d->pack_amps < 0 ? CLR_GREEN : CLR_ORANGE;
        if (memcmp(&nc, &lc_pa, sizeof(lv_color_t)) != 0) {
            lv_obj_set_style_text_color(s_pa_meter.lbl_val, nc, 0);
            lc_pa = nc;
        }
    }

    // 12 V aux meter: scale 10-16 V
    {
        static lv_color_t lc_aux = {0};
        float pct = (d->aux_volts - 10.0f) / 6.0f;
        update_needle(&s_aux_meter, pct);
        snprintf(buf, sizeof(buf), "%.1f V", d->aux_volts);
        lv_label_set_text(s_aux_meter.lbl_val, buf);
        lv_color_t nc = d->aux_volts < 11.8f ? CLR_RED   :
                        d->aux_volts < 12.4f ? CLR_ORANGE :
                        d->aux_volts <= 14.8f ? CLR_GREEN : CLR_RED;
        if (memcmp(&nc, &lc_aux, sizeof(lv_color_t)) != 0) {
            lv_obj_set_style_text_color(s_aux_meter.lbl_val, nc, 0);
            lc_aux = nc;
        }
    }

    // 12 V amps meter (DC-DC output): scale 0-120 A, dim when not heard
    {
        static lv_color_t lc_dc = {0};
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        bool fresh = d->last_ms_dcdc != 0 && now_ms - d->last_ms_dcdc < 2000;
        lv_color_t nc;
        if (fresh) {
            update_needle(&s_dcdc_meter, d->dcdc_amps / 120.0f);
            snprintf(buf, sizeof(buf), "%.0f A", d->dcdc_amps);
            nc = d->dcdc_amps >= 105.0f ? CLR_RED :
                 d->dcdc_amps >= 90.0f ? CLR_AMBER : CLR_GREEN;
        } else {
            update_needle(&s_dcdc_meter, 0.0f);
            snprintf(buf, sizeof(buf), "--");
            nc = CLR_TEXT_DIM;
        }
        lv_label_set_text(s_dcdc_meter.lbl_val, buf);
        if (memcmp(&nc, &lc_dc, sizeof(lv_color_t)) != 0) {
            lv_obj_set_style_text_color(s_dcdc_meter.lbl_val, nc, 0);
            lc_dc = nc;
        }
    }

    // ── SOC arc ───────────────────────────────────────────────────────────
    // Arc sweeps from ARC_START(120°) to ARC_END(240°) = 120° total.
    // Fill from start(120°) upward: 0%=empty, 100%=full 120° sweep.
    // Lit ticks ramp deep blue -> near white along the whole arc; below 21%
    // the fill goes red. The white needle rides the top of the fill.
    float soc_f = d->soc_pct / 100.0f;
    if (soc_f < 0.0f) soc_f = 0.0f; if (soc_f > 1.0f) soc_f = 1.0f;
    int  soc_lit = (int)lroundf(soc_f * SOC_TICKS);
    bool soc_low = soc_f < 0.21f;
    ui_comb_set(s_soc_comb, 0, soc_lit, 0, soc_low ? 0 : SOC_TICKS - 1,
                soc_low ? CLR_RED : lv_color_hex(0x1D4ED8),
                soc_low ? CLR_RED : lv_color_hex(0xEAF2FF),
                soc_lit > 0 ? soc_lit - 1 : -1);
    static int last_soc_low = -1;
    if ((int)soc_low != last_soc_low) {
        lv_obj_set_style_text_color(s_lbl_soc_pct,
                                    soc_low ? CLR_RED : CLR_WHITE, 0);
        last_soc_low = (int)soc_low;
    }
    snprintf(buf, sizeof(buf), "%d%%", (int)d->soc_pct);
    lv_label_set_text(s_lbl_soc_pct, buf);
    if (d->range_dist < 0.0f)
        snprintf(buf, sizeof(buf), "-- %s", UNITS_DIST_LABEL);
    else
        snprintf(buf, sizeof(buf), "%.0f %s",
                 DIST_TO_DISPLAY(d->range_dist), UNITS_DIST_LABEL);
    lv_label_set_text(s_lbl_range, buf);

    // -- G meter + 0-100 timer --
    {
        uint32_t pf_ms = (uint32_t)(esp_timer_get_time() / 1000);
        ui_gmeter_update(d->imu_ax_g, d->imu_ay_g, d->last_ms_0x532, pf_ms);
        ui_launch_update(d->speed * 1.60934f, pf_ms);
        ui_eco_update(d->speed * 1.60934f, d->power_kw, d->vcu_opmode,
                      d->last_ms_0x510 != 0 && pf_ms - d->last_ms_0x510 < 3000,
                      d->soc_pct, g_bms.numModules ? g_bms.numModules :
                      g_bms.cfgModules, pf_ms);
    }

    // ── Speed ─────────────────────────────────────────────────────────────
    snprintf(buf, sizeof(buf), "%d", (int)SPEED_TO_DISPLAY(d->speed));
    lv_label_set_text(s_lbl_speed, buf);

    // ── Gear ──────────────────────────────────────────────────────────────
    // Optimistic gear ack, matching the M5Dial JLR shifter
    // (m5dial-jlr1-shifter): the Zombie has no dedicated gear-ack broadcast,
    // so a selection is treated as acked GEAR_ACK_MS after it changes. Cyan =
    // selected (immediate); Home-button-style box = acked (after the delay).
    const uint32_t GEAR_ACK_MS = 200;
    uint32_t now_ms = lv_tick_get();
    static int      last_gear  = -1;
    static int      last_boxed = -2;
    static int      gear_prev  = -1;
    static uint32_t gear_ms    = 0;
    int g = (d->gear >= 0 && d->gear < 4) ? d->gear : 0;
    if (g != gear_prev) { gear_prev = g; gear_ms = now_ms; }
    // Prefer the Zombie's confirmed direction (dir, DIRS: -1=R 0=N 1=D 2=P) for
    // a REAL ack; fall back to the M5Dial-style optimistic timer if 0x510 isn't
    // being received.
    int conf;
    switch (d->vcu_dir) {
        case  2: conf = 0; break;   // Park    -> P
        case -1: conf = 1; break;   // Reverse -> R
        case  0: conf = 2; break;   // Neutral -> N
        case  1: conf = 3; break;   // Drive   -> D
        default: conf = -1; break;  // unknown
    }
    bool dir_known = (d->vcu_dir >= -1 && d->vcu_dir <= 2);
    int boxed = d->vcu_park ? 0                 // P: pawl engaged (lever contact)
              : dir_known   ? conf              // R/N/D from Zombie dir
              : (((uint32_t)(now_ms - gear_ms) >= GEAR_ACK_MS) ? g : -1);
    if (g != last_gear || boxed != last_boxed) {
        for (int i = 0; i < 4; i++) {
            lv_obj_set_style_text_color(s_lbl_prnd[i],
                i == g ? CLR_CYAN : CLR_TEXT_DIM, 0);
            lv_obj_set_style_bg_opa(s_lbl_prnd[i],
                i == boxed ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        last_gear  = g;
        last_boxed = boxed;
    }

    // ── Range + motor-config badges (VCU read-back; long-press to change) ──
    prv_mode_badges_update(d->hl_mode, d->mg_mode);
    prv_clock_update();

    // ── Power arc ─────────────────────────────────────────────────────────
    // Arc sweeps PWR_ARC_START(300°) to PWR_ARC_END(60°) = 120° total.
    // Zero at arc midpoint (300+60°/2 = 330°... wraps = center at 0°/360°).
    // Drive (+kW): fills upper half from center toward PWR_ARC_END(60°).
    // Regen (-kW): fills lower half from center toward PWR_ARC_START(300°).
    float kw      = d->power_kw;
    float kw_frac = fabsf(kw) / PWR_FULL;
    if (kw_frac > 1.0f) kw_frac = 1.0f;
    lv_color_t pwr_col = kw >= 0.0f ? lv_color_hex(0xFFB866) : lv_color_hex(0x5EF0B0);

    // Comb center (index PWR_HALF) = zero. Drive lights upward in a dark ->
    // pale orange ramp, regen downward in green; the needle marks the level
    // and sits at center when idle.
    const int PWR_HALF = PWR_TICKS / 2;
    int pwr_k = (int)lroundf(kw_frac * PWR_HALF);   // lit ticks this side
    if (kw >= 0.0f)
        ui_comb_set(s_pwr_comb, PWR_HALF - pwr_k, PWR_HALF, PWR_HALF - 1,
                    PWR_HALF - 1, lv_color_hex(0xC2410C), lv_color_hex(0xFFE2C2),
                    pwr_k > 0 ? PWR_HALF - pwr_k : PWR_HALF - 1);
    else
        ui_comb_set(s_pwr_comb, PWR_HALF, PWR_HALF + pwr_k, PWR_HALF,
                    PWR_HALF - 1, lv_color_hex(0x047857), lv_color_hex(0xB7F5D8),
                    PWR_HALF + pwr_k - 1);
    static int last_pwr_drive = -1;
    if ((int)(kw >= 0.0f) != last_pwr_drive) {
        lv_obj_set_style_text_color(s_lbl_pwr_val, pwr_col, 0);
        last_pwr_drive = (int)(kw >= 0.0f);
    }
    snprintf(buf, sizeof(buf), "%+d", (int)kw);
    lv_label_set_text(s_lbl_pwr_val, buf);

    // ── Odometer ──────────────────────────────────────────────────────────
    snprintf(buf, sizeof(buf), "%.1f %s",
             DIST_TO_DISPLAY(d->odo_total_miles), UNITS_DIST_LABEL);
    lv_label_set_text(s_lbl_odo_val, buf);
    snprintf(buf, sizeof(buf), "%.1f %s",
             DIST_TO_DISPLAY(d->trip_miles), UNITS_DIST_LABEL);
    lv_label_set_text(s_lbl_trip_odo_val, buf);


    // ── CAN + WiFi status indicators ──────────────────────────────────────
    {
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        // Per-bus CAN liveness (each icon keyed on its own interface's last frame):
        //   <2s fresh (green), 2-10s stale/holding (amber), >10s or never dead (red)
        auto bus_state = [now_ms](uint32_t last) -> int {
            if (last == 0) return 2;
            uint32_t age = now_ms - last;
            return age > 10000 ? 2 : (age > 2000 ? 1 : 0);
        };
        auto st_color = [](int s) -> lv_color_t {
            return s == 0 ? CLR_GREEN : (s == 1 ? CLR_AMBER : CLR_RED);
        };
        int  can0_state = bus_state(d->last_ms_can0);
        int  can1_state = bus_state(d->last_ms_can1);
        bool wifi_ok = wifi_manager_is_connected();
        static int  last_can0    = -1;
        static int  last_can1    = -1;
        static bool last_wifi_ok = false;
        if (can0_state != last_can0) {
            lv_obj_set_style_text_color(s_dot_can,  st_color(can0_state), 0);
            last_can0 = can0_state;
        }
        if (can1_state != last_can1) {
            lv_obj_set_style_text_color(s_dot_can1, st_color(can1_state), 0);
            last_can1 = can1_state;
        }
        if (wifi_ok != last_wifi_ok) {
            lv_obj_set_style_text_color(s_dot_wifi, wifi_ok ? CLR_GREEN : CLR_RED, 0);
            last_wifi_ok = wifi_ok;
        }
#ifdef __linux__
        // read-only-root health: warn (⚠) if the eMMC is unlocked. Root "/" is a
        // tmpfs overlay (always rw); the real disk is the ro lower at /mnt/ro, so
        // check THAT — rw there = someone left it unlocked after an upload.
        {
            static int32_t  last_rw    = -1;
            static uint32_t rw_next_ms = 0;
            uint32_t t = lv_tick_get();
            if (s_dot_rw && (int32_t)(t - rw_next_ms) >= 0) {
                rw_next_ms = t + 2000;   // poll every 2s
                struct statvfs vfs;
                int rw = (statvfs("/mnt/ro", &vfs) == 0) ? !(vfs.f_flag & ST_RDONLY) : 0;
                if (rw != last_rw) {
                    if (rw) lv_obj_clear_flag(s_dot_rw, LV_OBJ_FLAG_HIDDEN);
                    else    lv_obj_add_flag  (s_dot_rw, LV_OBJ_FLAG_HIDDEN);
                    last_rw = rw;
                }
            }
        }
#endif
    }

    // ── Cruise control ────────────────────────────────────────────────────
    {
        uint8_t cs = d->cruise_state;
        if (cs == CRUISE_CC_NONE || cs == CRUISE_CC_CANCEL) {
            lv_label_set_text(s_lbl_cruise_st, "");
            lv_label_set_text(s_lbl_cruise, "");
        } else if (cs & CRUISE_CC_SET) {
            lv_label_set_text(s_lbl_cruise_st, "SET");
            lv_obj_set_style_text_color(s_lbl_cruise_st, CLR_CYAN, 0);
            snprintf(buf, sizeof(buf), "%.0f", KPH_TO_DISPLAY(d->cruise_kph));
            lv_label_set_text(s_lbl_cruise, buf);
        } else if (cs & CRUISE_CC_RESUME) {
            lv_label_set_text(s_lbl_cruise_st, "RES");
            lv_obj_set_style_text_color(s_lbl_cruise_st, CLR_AMBER, 0);
            snprintf(buf, sizeof(buf), "%.0f", KPH_TO_DISPLAY(d->cruise_kph));
            lv_label_set_text(s_lbl_cruise, buf);
        } else if (cs & CRUISE_CC_ON) {
            lv_label_set_text(s_lbl_cruise_st, "CC");
            lv_obj_set_style_text_color(s_lbl_cruise_st, CLR_TEXT_MID, 0);
            lv_label_set_text(s_lbl_cruise, "");
        }
    }
}
