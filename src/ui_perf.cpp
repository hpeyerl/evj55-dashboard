// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_perf.cpp - home screen G meter and 0-100 km/h timer.
//
//  G meter: friction circle fed by the chassis_ecu IMU (0x532). The dot
//  shows the force felt in the seat: braking pushes it up, accelerating
//  down, a right turn to the left. A fading trail and peak-hold numbers
//  sit with it; long-press clears the peaks.
//
//  Timer: arms when stopped, starts on the first movement and stops at
//  100 km/h, both moments interpolated between speed samples. It keeps
//  running to a quarter mile (402.3 m, distance integrated from speed) for
//  the elapsed time and trap speed. Keeps the best of each; long-press
//  clears them.
// =============================================================
#include "dashboard_ui_priv.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define GM_FULL_G 0.8f /* g at the outer ring */
#define GM_SIGN 1.0f   /* +1 felt force, -1 acceleration vector */
#define GM_TRAIL 40    /* samples, ~1.6 s at 25 Hz */
#define GM_STALE_MS 500

#define LT_STOP_KMH 0.5f
#define LT_START_KMH 1.0f
#define LT_END_KMH 100.0f
#define LT_QTR_M 402.336f
#define LT_ARM_MS 500
#define LT_MAX_MS 60000

#define CLR_RING lv_color_hex(0x22324F)
#define CLR_DISC lv_color_hex(0x0B1220)
#define CLR_DOT lv_color_hex(0xFFF6E8)
#define CLR_GLOW lv_color_hex(0xFFB347)
#define CLR_READY lv_color_hex(0x5EF0B0)

/* ---- G meter ---- */

static struct {
	lv_obj_t *obj;
	lv_obj_t *lbl_g, *lbl_peak;
	int32_t r;
	float tx[GM_TRAIL], ty[GM_TRAIL]; /* dot offsets, px */
	int head, count;
	bool live;
	float acc, brk, lat;
} gm;

static void
gm_to_px(float ax, float ay, float *x, float *y)
{
	float k, m;

	k = gm.r / GM_FULL_G;
	*x = GM_SIGN * ay * k;
	*y = GM_SIGN * ax * k;
	m = sqrtf(*x * *x + *y * *y);
	if (m > gm.r) {
		*x *= gm.r / m;
		*y *= gm.r / m;
	}
}

static void
gm_dot(lv_layer_t *layer, lv_draw_rect_dsc_t *rd, int32_t x, int32_t y,
    int32_t r)
{
	lv_area_t a;

	a.x1 = x - r;
	a.y1 = y - r;
	a.x2 = x + r;
	a.y2 = y + r;
	lv_draw_rect(layer, rd, &a);
}

static void
gm_draw_cb(lv_event_t *e)
{
	lv_layer_t *layer;
	lv_area_t a;
	lv_draw_arc_dsc_t ad;
	lv_draw_line_dsc_t ld;
	lv_draw_rect_dsc_t rd;
	int32_t cx, cy;
	int i, k, idx;

	layer = lv_event_get_layer(e);
	lv_obj_get_coords(gm.obj, &a);
	cx = (a.x1 + a.x2) / 2;
	cy = (a.y1 + a.y2) / 2;

	lv_draw_rect_dsc_init(&rd);
	rd.radius = LV_RADIUS_CIRCLE;
	rd.bg_color = CLR_DISC;
	gm_dot(layer, &rd, cx, cy, gm.r);

	/* Rings every 0.2 g, outer one brighter. */
	lv_draw_arc_dsc_init(&ad);
	ad.center.x = cx;
	ad.center.y = cy;
	ad.start_angle = 0;
	ad.end_angle = 360;
	for (k = 1; k <= 4; k++) {
		ad.radius = (uint16_t)lroundf(gm.r * 0.2f * k / GM_FULL_G);
		ad.width = k == 4 ? 2 : 1;
		ad.color = k == 4 ? CLR_TEXT_MID : CLR_RING;
		lv_draw_arc(layer, &ad);
	}

	lv_draw_line_dsc_init(&ld);
	ld.color = CLR_RING;
	ld.width = 1;
	ld.p1.x = cx - gm.r;
	ld.p1.y = cy;
	ld.p2.x = cx + gm.r;
	ld.p2.y = cy;
	lv_draw_line(layer, &ld);
	ld.p1.x = cx;
	ld.p1.y = cy - gm.r;
	ld.p2.x = cx;
	ld.p2.y = cy + gm.r;
	lv_draw_line(layer, &ld);

	if (!gm.live || gm.count == 0)
		return;

	/* Trail, oldest first, fading in. */
	rd.bg_color = CLR_GLOW;
	for (i = 0; i < gm.count - 1; i++) {
		idx = (gm.head - gm.count + i + GM_TRAIL) % GM_TRAIL;
		rd.bg_opa = (lv_opa_t)(20 + 160 * i / gm.count);
		gm_dot(layer, &rd, cx + (int32_t)lroundf(gm.tx[idx]),
		    cy + (int32_t)lroundf(gm.ty[idx]), 3);
	}

	idx = (gm.head - 1 + GM_TRAIL) % GM_TRAIL;
	rd.bg_opa = LV_OPA_COVER;
	rd.bg_color = CLR_DOT;
	rd.shadow_color = CLR_GLOW;
	rd.shadow_width = 22;
	rd.shadow_spread = 2;
	rd.shadow_opa = LV_OPA_80;
	gm_dot(layer, &rd, cx + (int32_t)lroundf(gm.tx[idx]),
	    cy + (int32_t)lroundf(gm.ty[idx]), 8);
}

static void
gm_reset_cb(lv_event_t *e)
{

	(void)e;
	gm.acc = gm.brk = gm.lat = 0.0f;
}

void
ui_gmeter_create(lv_obj_t *parent, int32_t cx, int32_t cy, int32_t r)
{
	lv_obj_t *h;

	gm.r = r;
	h = lv_label_create(parent);
	lv_label_set_text(h, "G-FORCE");
	lv_obj_set_style_text_color(h, CLR_TEXT_BRIGHT, 0);
	lv_obj_set_style_text_font(h, &lv_font_montserrat_14, 0);
	lv_obj_set_pos(h, cx - r, cy - r - 30);

	/* margin for the dot's glow at the rim */
	gm.obj = lv_obj_create(parent);
	lv_obj_remove_style_all(gm.obj);
	lv_obj_set_pos(gm.obj, cx - r - 24, cy - r - 24);
	lv_obj_set_size(gm.obj, 2 * r + 49, 2 * r + 49);
	lv_obj_clear_flag(gm.obj, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(gm.obj, gm_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
	lv_obj_add_event_cb(gm.obj, gm_reset_cb, LV_EVENT_LONG_PRESSED, NULL);

	gm.lbl_g = lv_label_create(parent);
	lv_obj_set_width(gm.lbl_g, 2 * r);
	lv_obj_set_style_text_align(gm.lbl_g, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(gm.lbl_g, CLR_WHITE, 0);
	lv_obj_set_style_text_font(gm.lbl_g, &lv_font_montserrat_40, 0);
	lv_obj_set_pos(gm.lbl_g, cx - r, cy + r + 16);
	lv_label_set_text(gm.lbl_g, "--");

	gm.lbl_peak = lv_label_create(parent);
	lv_obj_set_width(gm.lbl_peak, 2 * r + 40);
	lv_obj_set_style_text_align(gm.lbl_peak, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(gm.lbl_peak, CLR_TEXT_BRIGHT, 0);
	lv_obj_set_style_text_font(gm.lbl_peak, &lv_font_montserrat_14, 0);
	lv_obj_set_pos(gm.lbl_peak, cx - r - 20, cy + r + 66);
	lv_label_set_text(gm.lbl_peak, "");
}

void
ui_gmeter_update(float ax, float ay, uint32_t last_ms, uint32_t now)
{
	char buf[64];
	float x, y;
	bool live;
	int prev;

	if (gm.obj == NULL)
		return;
	live = last_ms != 0 && now - last_ms <= GM_STALE_MS;
	if (!live) {
		if (gm.live) {
			gm.live = false;
			gm.count = 0;
			lv_label_set_text(gm.lbl_g, "--");
			lv_obj_invalidate(gm.obj);
		}
		return;
	}
	gm.live = true;

	gm_to_px(ax, ay, &x, &y);
	prev = (gm.head - 1 + GM_TRAIL) % GM_TRAIL;
	if (gm.count > 0 && lroundf(x) == lroundf(gm.tx[prev]) &&
	    lroundf(y) == lroundf(gm.ty[prev]))
		return;
	gm.tx[gm.head] = x;
	gm.ty[gm.head] = y;
	gm.head = (gm.head + 1) % GM_TRAIL;
	if (gm.count < GM_TRAIL)
		gm.count++;
	lv_obj_invalidate(gm.obj);

	gm.acc = fmaxf(gm.acc, ax);
	gm.brk = fmaxf(gm.brk, -ax);
	gm.lat = fmaxf(gm.lat, fabsf(ay));
	snprintf(buf, sizeof(buf), "%.2f g", sqrtf(ax * ax + ay * ay));
	lv_label_set_text(gm.lbl_g, buf);
	snprintf(buf, sizeof(buf), "ACC %.2f   BRK %.2f   LAT %.2f", gm.acc,
	    gm.brk, gm.lat);
	lv_label_set_text(gm.lbl_peak, buf);
}

/* ---- 0-100 km/h timer ---- */

enum { LT_IDLE, LT_ARMED, LT_RUN, LT_DONE };

static struct {
	lv_obj_t *lbl_time, *lbl_state, *lbl_best, *lbl_qtr, *bar;
	int st;
	uint32_t stop_since;
	float t0;	   /* run start, ms (interpolated) */
	float best;	   /* 0-100 s, 0 = none */
	float best_q;	   /* 1/4 mi s, 0 = none */
	bool got100, gotq; /* this run */
	float dist;	   /* m since start */
	float prev_kmh;
	uint32_t prev_ms;
} lt;

/* Time (ms) at which speed crossed `kmh` between the last two samples. */
static float
lt_cross(float kmh, float v1, uint32_t t1)
{
	float f;

	if (v1 <= lt.prev_kmh)
		return ((float)t1);
	f = (kmh - lt.prev_kmh) / (v1 - lt.prev_kmh);
	return (lt.prev_ms + f * (float)(t1 - lt.prev_ms));
}

static void
lt_show_state(const char *s, lv_color_t c)
{

	lv_label_set_text(lt.lbl_state, s);
	lv_obj_set_style_text_color(lt.lbl_state, c, 0);
}

static void
lt_show_best(void)
{
	char buf[48], q[16];

	if (lt.best_q > 0.0f)
		snprintf(q, sizeof(q), "%.2f", lt.best_q);
	else
		snprintf(q, sizeof(q), "--");
	if (lt.best > 0.0f)
		snprintf(buf, sizeof(buf), "BEST %.2f s   1/4 %s", lt.best, q);
	else
		snprintf(buf, sizeof(buf), "BEST --   1/4 %s", q);
	lv_label_set_text(lt.lbl_best, buf);
}

static void
lt_reset_cb(lv_event_t *e)
{

	(void)e;
	lt.best = lt.best_q = 0.0f;
	lt_show_best();
}

void
ui_launch_create(lv_obj_t *parent, int32_t x, int32_t y, int32_t w)
{
	lv_obj_t *box, *h;

	box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_set_pos(box, x, y);
	lv_obj_set_size(box, w, 172);
	lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(box, lt_reset_cb, LV_EVENT_LONG_PRESSED, NULL);

	h = lv_label_create(box);
	lv_label_set_text(h, "0-100 km/h");
	lv_obj_set_style_text_color(h, CLR_TEXT_BRIGHT, 0);
	lv_obj_set_style_text_font(h, &lv_font_montserrat_14, 0);
	lv_obj_set_pos(h, 0, 0);

	lt.lbl_state = lv_label_create(box);
	lv_obj_set_style_text_font(lt.lbl_state, &lv_font_montserrat_14, 0);
	lv_obj_align(lt.lbl_state, LV_ALIGN_TOP_RIGHT, 0, 0);

	lt.lbl_time = lv_label_create(box);
	lv_obj_set_style_text_color(lt.lbl_time, CLR_WHITE, 0);
	lv_obj_set_style_text_font(lt.lbl_time, &lv_font_montserrat_48, 0);
	lv_obj_set_pos(lt.lbl_time, 0, 26);
	lv_label_set_text(lt.lbl_time, "--.--");

	lt.bar = lv_bar_create(box);
	lv_obj_set_pos(lt.bar, 0, 92);
	lv_obj_set_size(lt.bar, w, 8);
	lv_bar_set_range(lt.bar, 0, (int32_t)LT_END_KMH);
	lv_obj_set_style_bg_color(lt.bar, CLR_RING, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(lt.bar, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(lt.bar, lv_color_hex(0xC2410C),
	    LV_PART_INDICATOR);
	lv_obj_set_style_bg_grad_color(lt.bar, lv_color_hex(0xFFE2C2),
	    LV_PART_INDICATOR);
	lv_obj_set_style_bg_grad_dir(lt.bar, LV_GRAD_DIR_HOR,
	    LV_PART_INDICATOR);

	lt.lbl_qtr = lv_label_create(box);
	lv_obj_set_style_text_color(lt.lbl_qtr, CLR_WHITE, 0);
	lv_obj_set_style_text_font(lt.lbl_qtr, &lv_font_montserrat_18, 0);
	lv_obj_set_pos(lt.lbl_qtr, 0, 112);
	lv_label_set_text(lt.lbl_qtr, "1/4 mi --");

	lt.lbl_best = lv_label_create(box);
	lv_obj_set_style_text_color(lt.lbl_best, CLR_TEXT_BRIGHT, 0);
	lv_obj_set_style_text_font(lt.lbl_best, &lv_font_montserrat_14, 0);
	lv_obj_set_pos(lt.lbl_best, 0, 146);

	lt_show_state("WAIT", CLR_TEXT_MID);
	lt_show_best();
}

void
ui_launch_update(float kmh, uint32_t now)
{
	char buf[48];
	float t1, el, dd, f;

	if (lt.lbl_time == NULL)
		return;
	if (kmh >= LT_STOP_KMH)
		lt.stop_since = 0;
	else if (lt.stop_since == 0)
		lt.stop_since = now;

	switch (lt.st) {
	case LT_IDLE:
	case LT_DONE:
		if (lt.stop_since != 0 && now - lt.stop_since >= LT_ARM_MS) {
			lt.st = LT_ARMED;
			lv_bar_set_value(lt.bar, 0, LV_ANIM_OFF);
			lt_show_state("READY", CLR_READY);
		}
		break;
	case LT_ARMED:
		if (kmh >= LT_START_KMH) {
			lt.t0 = lt_cross(LT_START_KMH, kmh, now);
			lt.st = LT_RUN;
			lt.got100 = lt.gotq = false;
			lt.dist = 0.0f;
			lt_show_state("GO", CLR_GLOW);
			lv_label_set_text(lt.lbl_qtr, "1/4 mi --");
		}
		break;
	case LT_RUN:
		el = (now - lt.t0) / 1000.0f;
		dd = (lt.prev_kmh + kmh) / 2.0f / 3.6f * (now - lt.prev_ms) /
		    1000.0f;
		if (!lt.got100 && kmh >= LT_END_KMH) {
			t1 = lt_cross(LT_END_KMH, kmh, now);
			lt.got100 = true;
			if (lt.best == 0.0f || (t1 - lt.t0) / 1000.0f < lt.best)
				lt.best = (t1 - lt.t0) / 1000.0f;
			lt_show_best();
			snprintf(buf, sizeof(buf), "%.2f s",
			    (t1 - lt.t0) / 1000.0f);
			lv_label_set_text(lt.lbl_time, buf);
			lv_bar_set_value(lt.bar, (int32_t)LT_END_KMH,
			    LV_ANIM_OFF);
		}
		if (!lt.gotq && dd > 0.0f && lt.dist + dd >= LT_QTR_M) {
			f = (LT_QTR_M - lt.dist) / dd;
			t1 = lt.prev_ms + f * (float)(now - lt.prev_ms);
			lt.gotq = true;
			if (lt.best_q == 0.0f ||
			    (t1 - lt.t0) / 1000.0f < lt.best_q)
				lt.best_q = (t1 - lt.t0) / 1000.0f;
			lt_show_best();
			snprintf(buf, sizeof(buf), "1/4 mi %.2f s @ %.0f km/h",
			    (t1 - lt.t0) / 1000.0f,
			    lt.prev_kmh + f * (kmh - lt.prev_kmh));
			lv_label_set_text(lt.lbl_qtr, buf);
		}
		lt.dist += dd;
		if (lt.got100 && lt.gotq) {
			lt.st = LT_DONE;
			lt_show_state("DONE", CLR_TEXT_BRIGHT);
		} else if (kmh < LT_STOP_KMH || el * 1000.0f > LT_MAX_MS) {
			lt.st = LT_IDLE;
			lt_show_state(lt.got100 ? "DONE" : "ABORT",
			    lt.got100 ? CLR_TEXT_BRIGHT : CLR_RED);
		} else {
			if (!lt.got100) {
				snprintf(buf, sizeof(buf), "%.2f s", el);
				lv_label_set_text(lt.lbl_time, buf);
				lv_bar_set_value(lt.bar,
				    (int32_t)fminf(kmh, LT_END_KMH),
				    LV_ANIM_OFF);
			}
			if (!lt.gotq) {
				snprintf(buf, sizeof(buf),
				    "1/4 mi %.2f s  %.0f m", el, lt.dist);
				lv_label_set_text(lt.lbl_qtr, buf);
			}
		}
		break;
	}
	lt.prev_kmh = kmh;
	lt.prev_ms = now;
}
