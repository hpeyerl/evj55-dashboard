// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_widgets.cpp - small builders shared by the dashboard screens:
//  labels, rects, the SoC / kW readout and the half-arc meter gauge.
// =============================================================
#include "dashboard_ui_priv.h"
#include "dashboard_layout.h"

lv_obj_t *make_label(lv_obj_t *parent, const char *txt,
                              lv_color_t col, const lv_font_t *font)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_color(l, col, 0);
    lv_obj_set_style_text_font(l, font, 0);
    return l;
}

// SoC / kW readout: small heading over a large value, both centered on cx.
// Returns the value label.
lv_obj_t *make_readout(lv_obj_t *parent, const char *hdr,
                              lv_coord_t cx, lv_coord_t y)
{
    const lv_coord_t RW = 140;
    lv_obj_t *h = make_label(parent, hdr, CLR_TEXT_BRIGHT, &lv_font_montserrat_14);
    lv_obj_set_width(h, RW);
    lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(h, cx - RW / 2, y);
    lv_obj_t *v = make_label(parent, "--", CLR_WHITE, &lv_font_montserrat_40);
    lv_obj_set_width(v, RW);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(v, cx - RW / 2, y + 18);
    return v;
}

lv_obj_t *make_rect(lv_obj_t *parent,
                             lv_coord_t x, lv_coord_t y,
                             lv_coord_t w, lv_coord_t h,
                             lv_color_t color, lv_coord_t radius)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_set_pos(r, x, y);
    lv_obj_set_size(r, w, h);
    lv_obj_set_style_bg_color(r, color, 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_radius(r, radius, 0);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    return r;
}

// Create one meter gauge.
// parent: container object
// cx, cy: center of the half-circle (flat side at cy, arc opens upward)
// green_end_deg, yellow_end_deg: arc zone boundaries (0-180°, left=0 right=180)
// label: short tag string
void make_meter(Meter *m, lv_obj_t *parent,
                        lv_coord_t cx, lv_coord_t cy,
                        int16_t green_end, int16_t yellow_end,
                        const char *tag)
{
    lv_coord_t sz = METER_R * 2;
    lv_coord_t ax = cx - METER_R;
    lv_coord_t ay = cy - METER_R;

    // Background arc (full 180° sweep, flat bottom)
    // In LVGL arc: 0=right, 90=bottom, 180=left, 270=top
    // Half circle flat-bottom = bg from 180 to 360(=0) going CW
    // But we want arc that goes from LEFT to RIGHT across the top.
    // bg_start=180 (left), bg_end=360(=0) (right) → 180° CW sweep
    lv_obj_t *bg = lv_arc_create(parent);
    lv_obj_set_pos(bg, ax, ay);
    lv_obj_set_size(bg, sz, sz);
    lv_arc_set_bg_angles(bg, 180, 360);
    lv_arc_set_angles(bg, 180, 180);
    lv_obj_set_style_arc_color(bg, CLR_BORDER, LV_PART_MAIN);
    lv_obj_set_style_arc_color(bg, CLR_BORDER, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(bg, METER_W, LV_PART_MAIN);
    lv_obj_set_style_arc_width(bg, METER_W, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bg, LV_OPA_TRANSP, 0);
    lv_obj_remove_style(bg, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(bg, LV_OBJ_FLAG_CLICKABLE);

    // Green zone arc (from 180° toward right by green_end degrees)
    int16_t g_end = 180 + green_end;
    lv_obj_t *ag = lv_arc_create(parent);
    lv_obj_set_pos(ag, ax, ay);
    lv_obj_set_size(ag, sz, sz);
    lv_arc_set_bg_angles(ag, 180, g_end);
    lv_arc_set_angles(ag, 180, g_end);
    lv_obj_set_style_arc_color(ag, CLR_GREEN, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ag, CLR_GREEN, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(ag, METER_W, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ag, METER_W, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ag, LV_OPA_TRANSP, 0);
    lv_obj_remove_style(ag, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(ag, LV_OBJ_FLAG_CLICKABLE);
    m->arc_green = ag;

    // Yellow zone
    int16_t y_end = 180 + yellow_end;
    lv_obj_t *ay2 = lv_arc_create(parent);
    lv_obj_set_pos(ay2, ax, ay);
    lv_obj_set_size(ay2, sz, sz);
    lv_arc_set_bg_angles(ay2, g_end, y_end);
    lv_arc_set_angles(ay2, g_end, y_end);
    lv_obj_set_style_arc_color(ay2, CLR_AMBER, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ay2, CLR_AMBER, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(ay2, METER_W, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ay2, METER_W, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ay2, LV_OPA_TRANSP, 0);
    lv_obj_remove_style(ay2, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(ay2, LV_OBJ_FLAG_CLICKABLE);
    m->arc_yellow = ay2;

    // Red zone (from yellow_end to 360)
    lv_obj_t *ar = lv_arc_create(parent);
    lv_obj_set_pos(ar, ax, ay);
    lv_obj_set_size(ar, sz, sz);
    lv_arc_set_bg_angles(ar, y_end, 360);
    lv_arc_set_angles(ar, y_end, 360);
    lv_obj_set_style_arc_color(ar, CLR_RED, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ar, CLR_RED, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(ar, METER_W, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ar, METER_W, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ar, LV_OPA_TRANSP, 0);
    lv_obj_remove_style(ar, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(ar, LV_OBJ_FLAG_CLICKABLE);
    m->arc_red = ar;

    // Needle: thin line widget rotated by transform
    // We use a narrow rect rotated via style transform
    lv_obj_t *nd = lv_obj_create(parent);
    lv_obj_set_size(nd, 2, METER_R - 6);
    lv_obj_set_style_bg_color(nd, CLR_WHITE, 0);
    lv_obj_set_style_bg_opa(nd, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(nd, 0, 0);
    lv_obj_set_style_radius(nd, 1, 0);
    // Position at center; rotation via transform_angle
    lv_obj_set_pos(nd, cx - 1, cy - METER_R + 6);
    lv_obj_set_style_transform_pivot_x(nd, 1, 0);
    lv_obj_set_style_transform_pivot_y(nd, METER_R - 6, 0);
    lv_obj_set_style_transform_angle(nd, 0, 0);
    lv_obj_clear_flag(nd, LV_OBJ_FLAG_SCROLLABLE);
    m->needle = nd;

    // Center dot
    lv_obj_t *dot = lv_obj_create(parent);
    lv_obj_set_size(dot, 6, 6);
    lv_obj_set_pos(dot, cx - 3, cy - 3);
    lv_obj_set_style_bg_color(dot, CLR_WHITE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);

    // Tag label
    lv_obj_t *tl = make_label(parent, tag, CLR_CYAN, &lv_font_montserrat_10);
    lv_obj_set_pos(tl, cx - 14, cy + 4);

    // Value label
    m->lbl_val = make_label(parent, "--", CLR_GREEN, &lv_font_montserrat_14);
    lv_obj_set_pos(m->lbl_val, cx - 20, cy + 16);
}

// Extra zone arc on a meter, a0..a1 in LVGL degrees (180 = left, 360 = right).
void make_zone_arc(lv_obj_t *parent, lv_coord_t cx, lv_coord_t cy,
                          int16_t a0, int16_t a1, lv_color_t c)
{
    lv_coord_t sz = METER_R * 2;
    lv_obj_t  *ar = lv_arc_create(parent);

    lv_obj_set_pos(ar, cx - METER_R, cy - METER_R);
    lv_obj_set_size(ar, sz, sz);
    lv_arc_set_bg_angles(ar, a0, a1);
    lv_arc_set_angles(ar, a0, a1);
    lv_obj_set_style_arc_color(ar, c, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ar, c, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(ar, METER_W, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ar, METER_W, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ar, LV_OPA_TRANSP, 0);
    lv_obj_remove_style(ar, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(ar, LV_OBJ_FLAG_CLICKABLE);
}

// Voltage meter zones from the left: red, orange to o_end, green to g_end,
// red above (LVGL degrees). make_meter() must have been given the red and
// orange ends as green_end / yellow_end.
void meter_volt_zones(Meter *m, lv_obj_t *parent, lv_coord_t cx,
                             lv_coord_t cy, int16_t o_end, int16_t g_end)
{
    lv_obj_set_style_arc_color(m->arc_green,  CLR_RED,    LV_PART_MAIN);
    lv_obj_set_style_arc_color(m->arc_green,  CLR_RED,    LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(m->arc_yellow, CLR_ORANGE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(m->arc_yellow, CLR_ORANGE, LV_PART_INDICATOR);
    lv_arc_set_bg_angles(m->arc_red, o_end, g_end);
    lv_arc_set_angles(m->arc_red,    o_end, g_end);
    lv_obj_set_style_arc_color(m->arc_red, CLR_GREEN, LV_PART_MAIN);
    lv_obj_set_style_arc_color(m->arc_red, CLR_GREEN, LV_PART_INDICATOR);
    make_zone_arc(parent, cx, cy, g_end, 358, CLR_RED);
}

// Update needle angle for a meter.
// pct: 0.0 (left/min) to 1.0 (right/max)
// Needle at pct=0 points left (270° in LVGL = pointing up when flat-bottom arc)
// Actually: flat-bottom arc left edge = 180°, right edge = 360°
// pct=0 → angle 270° (pointing straight up-left)
// pct=0.5 → angle 270° (pointing straight up)  
// Wait — let's think in terms of the needle rotation:
// Arc goes from 180° (left) to 360°(right) = 180° sweep
// pct=0 → needle points at 180° = left side = angle from vertical = -90°
// pct=1 → needle points at 360° = right side = angle from vertical = +90°
// pct=0.5 → needle points at 270° = straight up = angle 0°
// transform_angle in LVGL is in tenths of degrees, 0=pointing up
// At pct: needle_angle = (pct - 0.5) * 180 degrees
void update_needle(Meter *m, float pct)
{
    if (pct < 0) pct = 0;
    if (pct > 1) pct = 1;
    int16_t angle_deg = (int16_t)((pct - 0.5f) * 180.0f);
    lv_obj_set_style_transform_angle(m->needle, angle_deg * 10, 0);
    lv_obj_invalidate(m->needle);
}

