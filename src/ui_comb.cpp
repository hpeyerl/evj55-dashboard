// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_comb.cpp - the home screen's SoC and power arcs.
//
//  Each arc is one object drawn in a single DRAW_MAIN callback: radial
//  ticks with a shaded face and a darker inner band (an extruded look),
//  a colour ramp along the lit ticks, a glowing needle and an outer
//  dotted scale. One object instead of one per tick keeps the software
//  renderer off a layer-per-tick path.
// =============================================================
#include "dashboard_ui_priv.h"
#include <math.h>
#include <stdlib.h>

#define FACE_L		36	/* outer (bright) band length */
#define BAND_GAP	3
#define FACE_SEGS	4	/* face shading steps, inner dark to outer light */
#define TICK_W		5
#define NEEDLE_OUT	8	/* needle overhang past the outer edge */
#define NEEDLE_IN	30	/* needle reach inside the inner edge */
#define DOT_R		5
#define SCALE_GAP	12	/* scale ring distance outside the band */
#define SCALE_MINOR	5	/* minor dots per major interval */

#define CLR_TRACK	lv_color_hex(0x142036)
#define CLR_NEEDLE	lv_color_hex(0xFFF6E8)
#define CLR_GLOW	lv_color_hex(0xFFB347)
#define CLR_SCALE_MIN	lv_color_hex(0x6B3A17)
#define CLR_SCALE_MAJ	lv_color_hex(0xE07B24)

struct ui_comb {
	lv_obj_t	*obj;
	int32_t		 cx, cy;	/* arc center, relative to obj */
	int32_t		 r_in, r_out;
	float		 a0, a1;	/* first and last tick angle, deg CW */
	int		 n;
	int		 majors;	/* major scale intervals */
	int		 lo, hi;	/* lit ticks [lo, hi) */
	int		 ramp0, ramp_len;
	lv_color_t	 c0, c1;
	int		 needle;	/* needle tick, -1 = hidden */
};

static float
comb_ang(const ui_comb_t *c, float t)
{

	return (c->a0 + t * (c->a1 - c->a0));
}

static void
polar(const ui_comb_t *c, const lv_area_t *a, float ang, float r,
    lv_point_precise_t *p)
{
	float rad;

	rad = ang * (float)M_PI / 180.0f;
	p->x = a->x1 + c->cx + (int32_t)lroundf(r * cosf(rad));
	p->y = a->y1 + c->cy + (int32_t)lroundf(r * sinf(rad));
}

lv_color_t
ui_comb_color(const ui_comb_t *c, int i)
{
	float t;

	if (c->ramp_len <= 0)
		return (c->c0);
	t = (float)abs(i - c->ramp0) / (float)c->ramp_len;
	if (t > 1.0f)
		t = 1.0f;
	t *= t;		/* stay saturated longer, brighten near the end */
	return (lv_color_mix(c->c1, c->c0, (uint8_t)lroundf(t * 255.0f)));
}

static void
draw_radial(lv_layer_t *layer, lv_draw_line_dsc_t *ld, const ui_comb_t *c,
    const lv_area_t *a, float ang, float r1, float r2)
{

	polar(c, a, ang, r1, &ld->p1);
	polar(c, a, ang, r2, &ld->p2);
	lv_draw_line(layer, ld);
}

static void
draw_dot(lv_layer_t *layer, lv_draw_rect_dsc_t *rd, lv_point_precise_t *p,
    int32_t r)
{
	lv_area_t da;

	da.x1 = p->x - r;
	da.y1 = p->y - r;
	da.x2 = p->x + r;
	da.y2 = p->y + r;
	lv_draw_rect(layer, rd, &da);
}

static void
draw_cb(lv_event_t *e)
{
	ui_comb_t *c;
	lv_layer_t *layer;
	lv_area_t a;
	lv_draw_line_dsc_t ld;
	lv_draw_rect_dsc_t rd;
	lv_point_precise_t p;
	lv_color_t col;
	float ang, seg_l, r, r_face;
	int i, s, nd, hi_nd;
	bool lit;

	c = (ui_comb_t *)lv_event_get_user_data(e);
	layer = lv_event_get_layer(e);
	lv_obj_get_coords(c->obj, &a);
	lv_draw_line_dsc_init(&ld);
	lv_draw_rect_dsc_init(&rd);
	r_face = c->r_out - FACE_L;
	seg_l = (float)FACE_L / FACE_SEGS;

	/* Ticks: shaded face, then the darker inner band. */
	ld.width = TICK_W;
	for (i = 0; i < c->n; i++) {
		ang = comb_ang(c, c->n > 1 ? (float)i / (c->n - 1) : 0.0f);
		lit = (i >= c->lo && i < c->hi);
		col = lit ? ui_comb_color(c, i) : CLR_TRACK;
		/* lit: -35% at the inner end up to +30% at the outer end;
		 * the unlit track gets a flatter +10% top so it stays back */
		hi_nd = lit ? 77 : 25;
		for (s = 0; s < FACE_SEGS; s++) {
			nd = -90 + s * (90 + hi_nd) / (FACE_SEGS - 1);
			ld.color = nd < 0 ? lv_color_darken(col, -nd) :
			    lv_color_lighten(col, nd);
			draw_radial(layer, &ld, c, &a, ang, r_face + s * seg_l,
			    r_face + (s + 1) * seg_l);
		}
		ld.color = lv_color_darken(col, 140);
		draw_radial(layer, &ld, c, &a, ang, c->r_in,
		    r_face - BAND_GAP);
	}

	/* Scale ring: minor dots, brighter square majors. */
	rd.radius = LV_RADIUS_CIRCLE;
	rd.bg_color = CLR_SCALE_MIN;
	for (i = 0; i <= c->majors * SCALE_MINOR; i++) {
		if (i % SCALE_MINOR == 0)
			continue;
		polar(c, &a, comb_ang(c, (float)i / (c->majors * SCALE_MINOR)),
		    c->r_out + SCALE_GAP, &p);
		draw_dot(layer, &rd, &p, 1);
	}
	rd.radius = 1;
	rd.bg_color = CLR_SCALE_MAJ;
	for (i = 0; i <= c->majors; i++) {
		polar(c, &a, comb_ang(c, (float)i / c->majors),
		    c->r_out + SCALE_GAP, &p);
		draw_dot(layer, &rd, &p, 3);
	}

	if (c->needle < 0)
		return;

	/* Needle: soft glow, bright core, glowing dot at the inner tip. */
	ang = comb_ang(c, c->n > 1 ? (float)c->needle / (c->n - 1) : 0.0f);
	ld.color = CLR_GLOW;
	ld.round_start = ld.round_end = 1;
	for (s = 0; s < 3; s++) {
		ld.width = 18 - 5 * s;
		ld.opa = (lv_opa_t)(30 + 25 * s);
		draw_radial(layer, &ld, c, &a, ang, c->r_in - NEEDLE_IN,
		    c->r_out + NEEDLE_OUT);
	}
	ld.width = 4;
	ld.opa = LV_OPA_COVER;
	ld.color = CLR_NEEDLE;
	draw_radial(layer, &ld, c, &a, ang, c->r_in - NEEDLE_IN,
	    c->r_out + NEEDLE_OUT);
	r = c->r_in - NEEDLE_IN - DOT_R - 2;
	polar(c, &a, ang, r, &p);
	rd.radius = LV_RADIUS_CIRCLE;
	rd.bg_color = CLR_NEEDLE;
	rd.shadow_color = CLR_GLOW;
	rd.shadow_width = 22;
	rd.shadow_spread = 2;
	rd.shadow_opa = LV_OPA_80;
	draw_dot(layer, &rd, &p, DOT_R);
}

ui_comb_t *
ui_comb_create(lv_obj_t *parent, int32_t cx, int32_t cy, int32_t r,
    int32_t w, float a0, float a1, int n, int majors)
{
	ui_comb_t *c;
	float ang, rad, rr[2];
	int32_t x, y, x1, y1, x2, y2;
	int d, k;

	c = (ui_comb_t *)calloc(1, sizeof(*c));
	if (c == NULL)
		return (NULL);
	c->r_in = r - w / 2;
	c->r_out = r + w / 2;
	c->a0 = a0;
	c->a1 = a1;
	c->n = n;
	c->majors = majors;
	c->needle = -1;

	/* Bounding box of everything drawn, so redraws stay local. */
	rr[0] = c->r_in - NEEDLE_IN - 2 * DOT_R - 30;
	rr[1] = c->r_out + SCALE_GAP + 12;
	x1 = y1 = INT32_MAX;
	x2 = y2 = INT32_MIN;
	for (d = 0; d <= 160; d++) {
		ang = a0 + (a1 - a0) * d / 160.0f;
		rad = ang * (float)M_PI / 180.0f;
		for (k = 0; k < 2; k++) {
			x = cx + (int32_t)lroundf(rr[k] * cosf(rad));
			y = cy + (int32_t)lroundf(rr[k] * sinf(rad));
			x1 = LV_MIN(x1, x - 30);
			y1 = LV_MIN(y1, y - 30);
			x2 = LV_MAX(x2, x + 30);
			y2 = LV_MAX(y2, y + 30);
		}
	}
	c->cx = cx - x1;
	c->cy = cy - y1;

	c->obj = lv_obj_create(parent);
	lv_obj_remove_style_all(c->obj);
	lv_obj_set_pos(c->obj, x1, y1);
	lv_obj_set_size(c->obj, x2 - x1 + 1, y2 - y1 + 1);
	lv_obj_clear_flag(c->obj, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_clear_flag(c->obj, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(c->obj, draw_cb, LV_EVENT_DRAW_MAIN, c);
	return (c);
}

void
ui_comb_set(ui_comb_t *c, int lo, int hi, int ramp0, int ramp_len,
    lv_color_t c0, lv_color_t c1, int needle)
{

	if (c->lo == lo && c->hi == hi && c->ramp0 == ramp0 &&
	    c->ramp_len == ramp_len && lv_color_eq(c->c0, c0) &&
	    lv_color_eq(c->c1, c1) && c->needle == needle)
		return;
	c->lo = lo;
	c->hi = hi;
	c->ramp0 = ramp0;
	c->ramp_len = ramp_len;
	c->c0 = c0;
	c->c1 = c1;
	c->needle = needle;
	lv_obj_invalidate(c->obj);
}
