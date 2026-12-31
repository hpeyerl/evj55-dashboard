// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_widgets.cpp - small builders shared by the dashboard screens:
//  labels, rects, the SoC / kW readout and the half-arc meter gauge.
// =============================================================
#include "dashboard_ui_priv.h"
#include "dashboard_layout.h"

#include <string.h>

lv_obj_t *
make_label(lv_obj_t *parent, const char *txt, lv_color_t col,
    const lv_font_t *font)
{
	lv_obj_t *l;

	l = lv_label_create(parent);
	lv_label_set_text(l, txt);
	lv_obj_set_style_text_color(l, col, 0);
	lv_obj_set_style_text_font(l, font, 0);
	return (l);
}

/*
 * SoC / kW readout: small heading over a large value, both centered on cx.
 * Returns the value label.
 */
/*
 * lv_label_set_text, skipped when the text is unchanged: LVGL reallocates,
 * re-measures and redraws the label on every set, even with the same text.
 */
void
set_label(lv_obj_t *l, const char *txt)
{

	if (strcmp(lv_label_get_text(l), txt) == 0)
		return;
	lv_label_set_text(l, txt);
}

lv_obj_t *
make_readout(lv_obj_t *parent, const char *hdr, lv_coord_t cx, lv_coord_t y)
{
	const lv_coord_t rw = 140;
	lv_obj_t *h, *v;

	h = make_label(parent, hdr, CLR_TEXT_BRIGHT, &lv_font_montserrat_14);
	lv_obj_set_width(h, rw);
	lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(h, cx - rw / 2, y);
	v = make_label(parent, "--", CLR_WHITE, &lv_font_montserrat_40);
	lv_obj_set_width(v, rw);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(v, cx - rw / 2, y + 18);
	return (v);
}

lv_obj_t *
make_rect(lv_obj_t *parent, lv_coord_t x, lv_coord_t y, lv_coord_t w,
    lv_coord_t h, lv_color_t color, lv_coord_t radius)
{
	lv_obj_t *r;

	r = lv_obj_create(parent);
	lv_obj_set_pos(r, x, y);
	lv_obj_set_size(r, w, h);
	lv_obj_set_style_bg_color(r, color, 0);
	lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(r, 0, 0);
	lv_obj_set_style_radius(r, radius, 0);
	lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	return (r);
}

/*
 * One zone of a meter's half circle, a0..a1 in LVGL degrees (180 = left,
 * 270 = up, 360 = right).
 */
lv_obj_t *
make_zone_arc(lv_obj_t *parent, lv_coord_t cx, lv_coord_t cy, int16_t a0,
    int16_t a1, lv_color_t c)
{
	lv_obj_t *ar;

	ar = lv_arc_create(parent);
	lv_obj_set_pos(ar, cx - METER_R, cy - METER_R);
	lv_obj_set_size(ar, METER_R * 2, METER_R * 2);
	lv_arc_set_bg_angles(ar, a0, a1);
	lv_arc_set_angles(ar, a0, a1);
	lv_obj_set_style_arc_color(ar, c, LV_PART_MAIN);
	lv_obj_set_style_arc_color(ar, c, LV_PART_INDICATOR);
	lv_obj_set_style_arc_width(ar, METER_W, LV_PART_MAIN);
	lv_obj_set_style_arc_width(ar, METER_W, LV_PART_INDICATOR);
	lv_obj_set_style_bg_opa(ar, LV_OPA_TRANSP, 0);
	lv_obj_remove_style(ar, NULL, LV_PART_KNOB);
	lv_obj_clear_flag(ar, LV_OBJ_FLAG_CLICKABLE);
	return (ar);
}

/*
 * Half-circle meter gauge, flat side at cy, opening upward: a track, then
 * green / amber / red zones from the left ending green_end and yellow_end
 * degrees (0-180) in, a needle, a center dot, the tag and a value label.
 */
void
make_meter(Meter *m, lv_obj_t *parent, lv_coord_t cx, lv_coord_t cy,
    int16_t green_end, int16_t yellow_end, const char *tag)
{
	lv_obj_t *nd, *dot, *tl;
	int16_t g_end, y_end;

	g_end = 180 + green_end;
	y_end = 180 + yellow_end;
	make_zone_arc(parent, cx, cy, 180, 360, CLR_BORDER);
	m->arc_green = make_zone_arc(parent, cx, cy, 180, g_end, CLR_GREEN);
	m->arc_yellow = make_zone_arc(parent, cx, cy, g_end, y_end, CLR_AMBER);
	m->arc_red = make_zone_arc(parent, cx, cy, y_end, 360, CLR_RED);

	/* needle: a narrow rect rotated about its bottom end */
	nd = lv_obj_create(parent);
	lv_obj_set_size(nd, 2, METER_R - 6);
	lv_obj_set_style_bg_color(nd, CLR_WHITE, 0);
	lv_obj_set_style_bg_opa(nd, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(nd, 0, 0);
	lv_obj_set_style_radius(nd, 1, 0);
	lv_obj_set_pos(nd, cx - 1, cy - METER_R + 6);
	lv_obj_set_style_transform_pivot_x(nd, 1, 0);
	lv_obj_set_style_transform_pivot_y(nd, METER_R - 6, 0);
	lv_obj_set_style_transform_angle(nd, 0, 0);
	lv_obj_clear_flag(nd, LV_OBJ_FLAG_SCROLLABLE);
	m->needle = nd;

	dot = make_rect(parent, cx - 3, cy - 3, 6, 6, CLR_WHITE,
	    LV_RADIUS_CIRCLE);
	(void)dot;

	tl = make_label(parent, tag, CLR_CYAN, &lv_font_montserrat_10);
	lv_obj_set_pos(tl, cx - 14, cy + 4);
	m->lbl_val =
	    make_label(parent, "--", CLR_GREEN, &lv_font_montserrat_14);
	lv_obj_set_pos(m->lbl_val, cx - 20, cy + 16);
}

/*
 * Voltage meter zones from the left: red, orange to o_end, green to g_end,
 * red above (LVGL degrees). make_meter() must have been given the red and
 * orange ends as green_end / yellow_end.
 */
void
meter_volt_zones(Meter *m, lv_obj_t *parent, lv_coord_t cx, lv_coord_t cy,
    int16_t o_end, int16_t g_end)
{

	lv_obj_set_style_arc_color(m->arc_green, CLR_RED, LV_PART_MAIN);
	lv_obj_set_style_arc_color(m->arc_green, CLR_RED, LV_PART_INDICATOR);
	lv_obj_set_style_arc_color(m->arc_yellow, CLR_ORANGE, LV_PART_MAIN);
	lv_obj_set_style_arc_color(m->arc_yellow, CLR_ORANGE,
	    LV_PART_INDICATOR);
	lv_arc_set_bg_angles(m->arc_red, o_end, g_end);
	lv_arc_set_angles(m->arc_red, o_end, g_end);
	lv_obj_set_style_arc_color(m->arc_red, CLR_GREEN, LV_PART_MAIN);
	lv_obj_set_style_arc_color(m->arc_red, CLR_GREEN, LV_PART_INDICATOR);
	make_zone_arc(parent, cx, cy, g_end, 358, CLR_RED);
}

// Point a meter's needle: pct 0 = left end, 0.5 = straight up, 1 = right
// end (rotation (pct - 0.5) x 180 deg from vertical; LVGL takes tenths).
void
update_needle(Meter *m, float pct)
{
	int16_t deg;

	if (pct < 0)
		pct = 0;
	if (pct > 1)
		pct = 1;
	deg = (int16_t)((pct - 0.5f) * 180.0f);
	lv_obj_set_style_transform_angle(m->needle, deg * 10, 0);
	lv_obj_invalidate(m->needle);
}
