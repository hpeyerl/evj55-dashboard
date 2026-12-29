// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_eco.cpp - home screen efficiency pane, in km/kWh.
//
//  NOW is the last 30 s of distance over net pack energy, blank below
//  5 km/h; REGEN when the window recovered more than it used. TRIP is the
//  same since the Zombie last went Off -> Run (or a long-press). The chart
//  shows NOW for the last 5 minutes against the trip average.
//
//  Energy is power_kw integrated while the Zombie is in Run, so charging
//  never counts. Range = SoC x (modules x 5.27 kWh, i3 120 Ah gross) x
//  trip average.
// =============================================================
#include "dashboard_ui_priv.h"
#include <math.h>
#include <stdio.h>

#define EC_WIN		30	/* 1 s buckets in NOW */
#define EC_PTS		150	/* chart samples */
#define EC_PT_MS	2000	/* -> 5 minutes */
#define EC_MAX		10.0f	/* km/kWh at the chart top */
#define EC_MIN_KMH	5.0f
#define EC_TEXT_MS	500
#define EC_GAP_MS	1000	/* longer = a stall or suspend, not driving */
#define EC_AVG_KM	1.0f	/* trip distance before TRIP / range show */
#define KWH_PER_MOD	5.27f	/* BMW i3 120 Ah module, gross */

#define CLR_RING	lv_color_hex(0x22324F)
#define CLR_DISC	lv_color_hex(0x0B1220)
#define CLR_ECO		lv_color_hex(0x5EF0B0)

static struct {
	lv_obj_t	*chart, *lbl_now, *lbl_avg, *lbl_kwh, *lbl_dist;
	lv_obj_t	*lbl_range, *lbl_regen, *bar;
	float		 wd[EC_WIN], we[EC_WIN];	/* km, kWh per bucket */
	int		 wh;
	uint32_t	 w_ms;
	float		 pts[EC_PTS];		/* NAN = no value */
	int		 ph;
	uint32_t	 pt_ms, txt_ms, prev_ms;
	float		 prev_kmh;
	float		 used, regen, dist;	/* this trip */
	bool		 was_off;
} ec;

/* km/kWh, or NAN (too little distance) or INFINITY (net regen). */
static float
ec_ratio(float km, float kwh, float min_km)
{

	if (km < min_km)
		return (NAN);
	if (kwh <= 0.0f)
		return (INFINITY);
	return (km / kwh);
}

static float
ec_now(float kmh)
{
	float d, e;
	int i;

	if (kmh < EC_MIN_KMH)
		return (NAN);
	d = e = 0.0f;
	for (i = 0; i < EC_WIN; i++) {
		d += ec.wd[i];
		e += ec.we[i];
	}
	return (ec_ratio(d, e, 0.05f));
}

static float
ec_avg(void)
{

	return (ec_ratio(ec.dist, ec.used - ec.regen, EC_AVG_KM));
}

static int32_t
ec_y(const lv_area_t *a, float v)
{

	v = fminf(fmaxf(v, 0.0f), EC_MAX);
	return (a->y2 - 1 - (int32_t)lroundf(v / EC_MAX * (a->y2 - a->y1 - 2)));
}

static void
ec_draw_cb(lv_event_t *e)
{
	lv_layer_t *layer;
	lv_area_t a, ta;
	lv_draw_rect_dsc_t rd;
	lv_draw_line_dsc_t ld;
	lv_draw_label_dsc_t td;
	float v0, v1, avg, step;
	int i, k, i0, i1;

	layer = lv_event_get_layer(e);
	lv_obj_get_coords(ec.chart, &a);

	lv_draw_rect_dsc_init(&rd);
	rd.radius = 6;
	rd.bg_color = CLR_DISC;
	lv_draw_rect(layer, &rd, &a);

	lv_draw_line_dsc_init(&ld);
	ld.color = CLR_RING;
	ld.width = 1;
	ld.p1.x = a.x1 + 1;
	ld.p2.x = a.x2 - 1;
	for (k = 1; k < 5; k++) {
		ld.p1.y = ld.p2.y = ec_y(&a, EC_MAX * k / 5);
		lv_draw_line(layer, &ld);
	}

	lv_draw_label_dsc_init(&td);
	td.font = &lv_font_montserrat_10;
	td.color = CLR_TEXT_MID;
	ta.x1 = a.x1 + 4;
	ta.x2 = a.x1 + 30;
	for (k = 1; k < 5; k++) {
		if (k % 2)
			continue;
		ta.y1 = ec_y(&a, EC_MAX * k / 5) - 12;
		ta.y2 = ta.y1 + 11;
		td.text = k == 2 ? "4" : "8";
		lv_draw_label(layer, &td, &ta);
	}

	avg = ec_avg();
	if (!isnan(avg)) {
		ld.color = CLR_ECO;
		ld.opa = LV_OPA_50;
		ld.dash_width = 6;
		ld.dash_gap = 4;
		ld.p1.y = ld.p2.y = ec_y(&a, avg);
		lv_draw_line(layer, &ld);
	}

	/* Oldest sample on the left. */
	lv_draw_line_dsc_init(&ld);
	ld.color = CLR_ECO;
	ld.width = 2;
	ld.round_start = ld.round_end = 1;
	step = (float)(a.x2 - a.x1 - 2) / (EC_PTS - 1);
	for (i = 0; i < EC_PTS - 1; i++) {
		i0 = (ec.ph + i) % EC_PTS;
		i1 = (i0 + 1) % EC_PTS;
		v0 = ec.pts[i0];
		v1 = ec.pts[i1];
		if (isnan(v0) || isnan(v1))
			continue;
		ld.p1.x = a.x1 + 1 + (int32_t)lroundf(i * step);
		ld.p2.x = a.x1 + 1 + (int32_t)lroundf((i + 1) * step);
		ld.p1.y = ec_y(&a, v0);
		ld.p2.y = ec_y(&a, v1);
		lv_draw_line(layer, &ld);
	}
}

static void
ec_reset(void)
{
	int i;

	ec.used = ec.regen = ec.dist = 0.0f;
	for (i = 0; i < EC_WIN; i++)
		ec.wd[i] = ec.we[i] = 0.0f;
	for (i = 0; i < EC_PTS; i++)
		ec.pts[i] = NAN;
	if (ec.chart != NULL)
		lv_obj_invalidate(ec.chart);
}

static void
ec_reset_cb(lv_event_t *e)
{

	(void)e;
	ec_reset();
	ec.txt_ms = 0;
}

static lv_obj_t *
ec_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t c, int32_t x,
    int32_t y, const char *text)
{
	lv_obj_t *l;

	l = lv_label_create(parent);
	lv_obj_set_style_text_font(l, font, 0);
	lv_obj_set_style_text_color(l, c, 0);
	lv_obj_set_pos(l, x, y);
	lv_label_set_text(l, text);
	return (l);
}

void
ui_eco_create(lv_obj_t *parent, int32_t x, int32_t w)
{
	lv_obj_t *l, *box;

	ec_reset();
	ec_label(parent, &lv_font_montserrat_14, CLR_TEXT_BRIGHT, x, 35,
	    "EFFICIENCY");
	l = ec_label(parent, &lv_font_montserrat_14, CLR_TEXT_MID, x, 35,
	    "km/kWh");
	lv_obj_set_width(l, w);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);

	ec_label(parent, &lv_font_montserrat_10, CLR_TEXT_MID, x, 62, "NOW");
	l = ec_label(parent, &lv_font_montserrat_10, CLR_TEXT_MID, x, 62,
	    "TRIP");
	lv_obj_set_width(l, w);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
	ec.lbl_now = ec_label(parent, &lv_font_montserrat_48, CLR_WHITE, x, 76,
	    "--");
	ec.lbl_avg = ec_label(parent, &lv_font_montserrat_40, CLR_TEXT_BRIGHT,
	    x, 82, "--");
	lv_obj_set_width(ec.lbl_avg, w);
	lv_obj_set_style_text_align(ec.lbl_avg, LV_TEXT_ALIGN_RIGHT, 0);

	ec.chart = lv_obj_create(parent);
	lv_obj_remove_style_all(ec.chart);
	lv_obj_set_pos(ec.chart, x, 150);
	lv_obj_set_size(ec.chart, w, 180);
	lv_obj_clear_flag(ec.chart, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_clear_flag(ec.chart, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(ec.chart, ec_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
	l = ec_label(parent, &lv_font_montserrat_10, CLR_TEXT_MID, x, 336,
	    "LAST 5 MIN");
	lv_obj_set_width(l, w);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);

	/* Trip box, level with the launch timer. */
	box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_set_pos(box, x, 475);
	lv_obj_set_size(box, w, 172);
	lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(box, ec_reset_cb, LV_EVENT_LONG_PRESSED, NULL);

	ec_label(box, &lv_font_montserrat_14, CLR_TEXT_BRIGHT, 0, 0,
	    "TRIP ENERGY");
	ec.lbl_dist = ec_label(box, &lv_font_montserrat_14, CLR_TEXT_BRIGHT,
	    0, 0, "0.0 km");
	lv_obj_set_width(ec.lbl_dist, w);
	lv_obj_set_style_text_align(ec.lbl_dist, LV_TEXT_ALIGN_RIGHT, 0);
	ec.lbl_kwh = ec_label(box, &lv_font_montserrat_48, CLR_WHITE, 0, 26,
	    "0.0 kWh");

	/* share of the used energy that regen gave back */
	ec.bar = lv_bar_create(box);
	lv_obj_set_pos(ec.bar, 0, 92);
	lv_obj_set_size(ec.bar, w, 8);
	lv_bar_set_range(ec.bar, 0, 100);
	lv_obj_set_style_bg_color(ec.bar, CLR_RING, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(ec.bar, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(ec.bar, lv_color_hex(0x047857),
	    LV_PART_INDICATOR);
	lv_obj_set_style_bg_grad_color(ec.bar, lv_color_hex(0xB7F5D8),
	    LV_PART_INDICATOR);
	lv_obj_set_style_bg_grad_dir(ec.bar, LV_GRAD_DIR_HOR,
	    LV_PART_INDICATOR);

	ec.lbl_range = ec_label(box, &lv_font_montserrat_18, CLR_WHITE, 0, 112,
	    "RANGE --");
	ec.lbl_regen = ec_label(box, &lv_font_montserrat_14, CLR_TEXT_BRIGHT,
	    0, 146, "REGEN 0.0 kWh");
}

static void
ec_show(lv_obj_t *l, float v)
{
	char buf[16];

	if (isnan(v))
		snprintf(buf, sizeof(buf), "--");
	else if (isinf(v))
		snprintf(buf, sizeof(buf), "REGEN");
	else if (v >= 99.9f)
		snprintf(buf, sizeof(buf), "99+");
	else
		snprintf(buf, sizeof(buf), "%.1f", v);
	lv_label_set_text(l, buf);
}

void
ui_eco_update(float kmh, float kw, int opmode, bool live, float soc, int nmod,
    uint32_t now)
{
	char buf[48];
	float dt, dd, de, avg, net, v;
	bool run;

	if (ec.chart == NULL)
		return;
	if (opmode == 0)
		ec.was_off = true;
	else if (opmode == 1 && ec.was_off) {
		ec.was_off = false;
		ec_reset();
	}

	run = live && opmode == 1;
	if (ec.prev_ms != 0 && now - ec.prev_ms <= EC_GAP_MS && run) {
		dt = (now - ec.prev_ms) / 3600000.0f;	/* h */
		dd = (ec.prev_kmh + kmh) / 2.0f * dt;
		de = kw * dt;
		ec.dist += dd;
		if (de > 0.0f)
			ec.used += de;
		else
			ec.regen -= de;
		ec.wd[ec.wh] += dd;
		ec.we[ec.wh] += de;
	}
	ec.prev_ms = now;
	ec.prev_kmh = kmh;

	if (now - ec.w_ms >= 1000) {
		ec.w_ms = now;
		ec.wh = (ec.wh + 1) % EC_WIN;
		ec.wd[ec.wh] = ec.we[ec.wh] = 0.0f;
	}

	v = run ? ec_now(kmh) : NAN;
	if (now - ec.pt_ms >= EC_PT_MS) {
		ec.pt_ms = now;
		ec.pts[ec.ph] = isinf(v) ? EC_MAX : v;
		ec.ph = (ec.ph + 1) % EC_PTS;
		lv_obj_invalidate(ec.chart);
	}

	if (ec.txt_ms != 0 && now - ec.txt_ms < EC_TEXT_MS)
		return;
	ec.txt_ms = now;
	avg = ec_avg();
	ec_show(ec.lbl_now, v);
	ec_show(ec.lbl_avg, avg);
	net = ec.used - ec.regen;
	snprintf(buf, sizeof(buf), "%.1f kWh", net);
	lv_label_set_text(ec.lbl_kwh, buf);
	snprintf(buf, sizeof(buf), "%.1f km", ec.dist);
	lv_label_set_text(ec.lbl_dist, buf);
	lv_bar_set_value(ec.bar, ec.used > 0.0f ?
	    (int32_t)lroundf(100.0f * ec.regen / ec.used) : 0, LV_ANIM_OFF);
	snprintf(buf, sizeof(buf), "REGEN %.1f kWh   %.0f%%", ec.regen,
	    ec.used > 0.0f ? 100.0f * ec.regen / ec.used : 0.0f);
	lv_label_set_text(ec.lbl_regen, buf);
	if (isnan(avg) || isinf(avg) || nmod <= 0)
		snprintf(buf, sizeof(buf), "RANGE --");
	else
		snprintf(buf, sizeof(buf), "RANGE %.0f km at trip avg",
		    soc / 100.0f * nmod * KWH_PER_MOD * avg);
	lv_label_set_text(ec.lbl_range, buf);
}
