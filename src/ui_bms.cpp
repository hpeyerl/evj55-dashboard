// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  ui_bms.cpp - BMS screen: pack summary + one card per module.
//
//  The module count, names and cells per module all come from PolyBMS
//  (g_bms); the cards are rebuilt whenever that set changes.
// =============================================================
#ifdef BMS_HTTP
#include "dashboard_ui_priv.h"
#include "dashboard_layout.h"
#include "bms_data.h"
#include <stdio.h>
#include <string.h>

#define GRID_X		12
#define GRID_Y		110
#define GRID_W		(LCD_H_RES - GRID_X - NAV_SAFE_RIGHT)
#define GRID_H		(LCD_V_RES - BOT_H - 92 - 34)
#define CARD_GAP	8
#define CARD_PAD	6
#define CARD_BORDER	2
#define CARD_HDR_H	62	/* name + voltage + temperature lines */
#define CELL_GAP	3
#define ONE_ROW_MAX	10	/* more modules than this use two rows */

enum {
	BS_MODS, BS_PACK, BS_SOC, BS_LOW, BS_HIGH, BS_DELTA, BS_MODDLT,
	BS_TEMP, BS_CURR, BS_N
};

static const char *const bs_name[BS_N] = {
	"MODULES", "PACK", "SOC", "MIN CELL", "MAX CELL", "CELL DLT",
	"MOD DLT", "AVG TEMP", "CURRENT"
};

struct mod_card {
	lv_obj_t *card;
	lv_obj_t *volts;
	lv_obj_t *temps;
	lv_obj_t *cell[BMS_MAX_CELLS];
	lv_obj_t *cell_lbl[BMS_MAX_CELLS];
};

/*
 * Where each module sits in the truck, so the front and rear thermal groups
 * are visually separable. Keyed by PolyBMS (bus, addr); an i3 "CSCn" is
 * addr n + 1. Modules not listed get a neutral name color and no tag.
 */
static const struct {
	uint8_t bus;
	uint8_t addr;
	bool front;
} mod_place[] = {
	{ 0, 1, true },
	{ 0, 2, false },
	{ 0, 3, false },
	{ 0, 4, true },
	{ 0, 5, true },
	{ 0, 6, false },
	{ 0, 7, false },
	{ 0, 8, false },
};

static lv_obj_t *s_scr;
static lv_obj_t *s_grid;
static lv_obj_t *s_sumval[BS_N];
static struct mod_card s_card[BMS_MAX_MODULES];
static BmsData s_built;		/* snapshot the current cards were built for */
static uint32_t s_drawn_ms;	/* g_bms.last_update_ms last drawn */
static bool s_drawn;

/* f: 0 (lowest) .. 1 (highest). Blue -> green -> red, dimmed by scale. */
static lv_color_t
bms_heat(float f, float scale)
{
	float r, g, b, u;

	if (f < 0.0f)
		f = 0.0f;
	if (f > 1.0f)
		f = 1.0f;
	if (f < 0.5f) {
		u = f / 0.5f;
		r = 0x22 + u * (0x10 - 0x22);
		g = 0x66 + u * (0xB9 - 0x66);
		b = 0xEF + u * (0x81 - 0xEF);
	} else {
		u = (f - 0.5f) / 0.5f;
		r = 0x10 + u * (0xEF - 0x10);
		g = 0xB9 + u * (0x44 - 0xB9);
		b = 0x81 + u * (0x44 - 0x81);
	}
	return (lv_color_make((uint8_t)(r * scale), (uint8_t)(g * scale),
	    (uint8_t)(b * scale)));
}

/* "FWD", "REAR", or "" when the module's position is not mapped. */
static const char *
place_tag(const BmsModule *bm)
{
	size_t i;

	for (i = 0; i < sizeof(mod_place) / sizeof(mod_place[0]); i++) {
		if (mod_place[i].bus == bm->bus &&
		    mod_place[i].addr == bm->addr)
			return (mod_place[i].front ? "FWD" : "REAR");
	}
	return ("");
}

static lv_color_t
place_color(const BmsModule *bm, lv_color_t unmapped)
{
	const char *tag;

	tag = place_tag(bm);
	if (tag[0] == '\0')
		return (unmapped);
	return (tag[0] == 'F' ? CLR_CYAN : CLR_AMBER);
}

static lv_obj_t *
make_box(lv_obj_t *parent, lv_color_t bg, int radius)
{
	lv_obj_t *box;

	box = lv_obj_create(parent);
	lv_obj_set_style_bg_color(box, bg, 0);
	lv_obj_set_style_border_width(box, 0, 0);
	lv_obj_set_style_radius(box, radius, 0);
	lv_obj_set_style_pad_all(box, 0, 0);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	return (box);
}

static lv_obj_t *
make_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
    lv_color_t color)
{
	lv_obj_t *lbl;

	lbl = lv_label_create(parent);
	lv_label_set_text(lbl, text);
	lv_obj_set_style_text_font(lbl, font, 0);
	lv_obj_set_style_text_color(lbl, color, 0);
	return (lbl);
}

/* Format one float into a label; LVGL's own printf may lack %f support. */
static void
set_text(lv_obj_t *lbl, const char *fmt, float v)
{
	char buf[24];

	snprintf(buf, sizeof(buf), fmt, v);
	lv_label_set_text(lbl, buf);
}

static void
build_card(struct mod_card *mc, const BmsModule *bm, int x, int y, int w,
    int h, int cols)
{
	char name[2 * BMS_LABEL_LEN + 2];
	lv_obj_t *lbl;
	int c, cw, ch, rows;

	/* Same naming as the PolyBMS web page. */
	if (bm->slave[0] != '\0')
		snprintf(name, sizeof(name), "%s:%s", bm->src, bm->slave);
	else
		snprintf(name, sizeof(name), "%s #%d", bm->src, bm->addr);

	mc->card = make_box(s_grid, CLR_PANEL, 8);
	lv_obj_set_pos(mc->card, x, y);
	lv_obj_set_size(mc->card, w, h);
	lv_obj_set_style_border_width(mc->card, CARD_BORDER, 0);
	lv_obj_set_style_pad_all(mc->card, CARD_PAD, 0);
	w -= 2 * (CARD_PAD + CARD_BORDER);
	h -= 2 * (CARD_PAD + CARD_BORDER) + CARD_HDR_H;

	lbl = make_label(mc->card, name, &lv_font_montserrat_18,
	    place_color(bm, CLR_TEXT_BRIGHT));
	lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(lbl, w);
	mc->volts = make_label(mc->card, "--", &lv_font_montserrat_14,
	    CLR_TEXT_BRIGHT);
	lv_obj_set_pos(mc->volts, 0, 23);
	lbl = make_label(mc->card, place_tag(bm), &lv_font_montserrat_14,
	    place_color(bm, CLR_TEXT_MID));
	lv_obj_align(lbl, LV_ALIGN_TOP_RIGHT, 0, 23);
	mc->temps = make_label(mc->card, "--", &lv_font_montserrat_14,
	    CLR_TEXT_MID);
	lv_obj_set_pos(mc->temps, 0, 41);

	if (bm->num_cells == 0)
		return;
	rows = (bm->num_cells + cols - 1) / cols;
	cw = (w - (cols - 1) * CELL_GAP) / cols;
	ch = (h - (rows - 1) * CELL_GAP) / rows;
	for (c = 0; c < bm->num_cells; c++) {
		mc->cell[c] = make_box(mc->card, CLR_BG, 4);
		lv_obj_set_pos(mc->cell[c], (c % cols) * (cw + CELL_GAP),
		    CARD_HDR_H + (c / cols) * (ch + CELL_GAP));
		lv_obj_set_size(mc->cell[c], cw, ch);
		mc->cell_lbl[c] = make_label(mc->cell[c], "--",
		    &lv_font_montserrat_14, CLR_TEXT_BRIGHT);
		lv_obj_center(mc->cell_lbl[c]);
	}
}

/* True if g_bms holds the same modules, in the same shape, as the cards. */
static bool
same_modules(void)
{
	const BmsModule *a, *b;
	int m;

	if (g_bms.numModules != s_built.numModules)
		return (false);
	for (m = 0; m < g_bms.numModules; m++) {
		a = &g_bms.modules[m];
		b = &s_built.modules[m];
		if (a->bus != b->bus || a->addr != b->addr ||
		    a->num_cells != b->num_cells ||
		    strcmp(a->src, b->src) != 0 ||
		    strcmp(a->slave, b->slave) != 0)
			return (false);
	}
	return (true);
}

static void
build_cards(void)
{
	int cols, h, m, n, per_row, rows, w;

	lv_obj_clean(s_grid);
	s_built = g_bms;
	n = g_bms.numModules;
	if (n == 0)
		return;
	rows = (n > ONE_ROW_MAX) ? 2 : 1;
	per_row = (n + rows - 1) / rows;
	cols = (rows > 1) ? 4 : 2;
	w = (GRID_W - (per_row - 1) * CARD_GAP) / per_row;
	h = (GRID_H - (rows - 1) * CARD_GAP) / rows;
	for (m = 0; m < n; m++)
		build_card(&s_card[m], &g_bms.modules[m],
		    (m % per_row) * (w + CARD_GAP),
		    (m / per_row) * (h + CARD_GAP), w, h, cols);
}

lv_obj_t *
ui_bms_screen(void)
{
	lv_obj_t *sum, *tile, *lbl;
	int i;

	if (s_scr != NULL)
		return (s_scr);
	s_scr = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(s_scr, CLR_BG, 0);
	lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
	lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

	/* Summary strip, same span as the module cards below it. */
	sum = make_box(s_scr, CLR_BG, 0);
	lv_obj_set_pos(sum, GRID_X, 10);
	lv_obj_set_size(sum, GRID_W, 92);
	lv_obj_set_style_pad_column(sum, 8, 0);
	lv_obj_set_flex_flow(sum, LV_FLEX_FLOW_ROW);
	for (i = 0; i < BS_N; i++) {
		tile = make_box(sum, CLR_PANEL, 8);
		lv_obj_set_flex_grow(tile, 1);
		lv_obj_set_height(tile, LV_PCT(100));
		lv_obj_set_style_border_color(tile, CLR_BORDER, 0);
		lv_obj_set_style_border_width(tile, 1, 0);
		lv_obj_set_style_pad_all(tile, 8, 0);
		make_label(tile, bs_name[i], &lv_font_montserrat_14,
		    CLR_TEXT_MID);
		lbl = make_label(tile, "--", &lv_font_montserrat_24,
		    CLR_TEXT_BRIGHT);
		lv_obj_align(lbl, LV_ALIGN_BOTTOM_LEFT, 0, 0);
		s_sumval[i] = lbl;
	}
	lv_label_set_text(s_sumval[BS_PACK], "...");

	s_grid = make_box(s_scr, CLR_BG, 0);
	lv_obj_set_pos(s_grid, GRID_X, GRID_Y);
	lv_obj_set_size(s_grid, GRID_W, GRID_H);

	prv_add_home_button(s_scr);
	prv_add_arrow_nav(s_scr);
	return (s_scr);
}

static void
update_summary(float mod_span)
{
	lv_color_t color;
	int dmv;

	/* Show "live/configured" in red only when modules are missing. */
	if (g_bms.numModules < g_bms.cfgModules) {
		lv_label_set_text_fmt(s_sumval[BS_MODS], "%d/%d",
		    g_bms.numModules, g_bms.cfgModules);
		color = CLR_RED;
	} else {
		lv_label_set_text_fmt(s_sumval[BS_MODS], "%d",
		    g_bms.numModules);
		color = g_bms.numModules > 0 ? CLR_TEXT_BRIGHT : CLR_RED;
	}
	lv_obj_set_style_text_color(s_sumval[BS_MODS], color, 0);

	dmv = (int)((g_bms.highCell - g_bms.lowCell) * 1000.0f + 0.5f);
	set_text(s_sumval[BS_PACK], "%.1f V", g_bms.packV);
	set_text(s_sumval[BS_SOC], "%.1f %%", g_bms.soc);
	set_text(s_sumval[BS_LOW], "%.3f", g_bms.lowCell);
	set_text(s_sumval[BS_HIGH], "%.3f", g_bms.highCell);
	set_text(s_sumval[BS_DELTA], "%.0f mV", (float)dmv);
	set_text(s_sumval[BS_MODDLT], "%.2f V", mod_span);
	set_text(s_sumval[BS_TEMP], "%.1f C", g_bms.avgTemp);
	set_text(s_sumval[BS_CURR], "%.1f A", g_bms.currentA);
	lv_obj_set_style_text_color(s_sumval[BS_DELTA],
	    dmv < 30 ? CLR_GREEN : dmv < 100 ? CLR_ORANGE : CLR_RED, 0);
	lv_obj_set_style_text_color(s_sumval[BS_MODDLT],
	    mod_span < 0.30f ? CLR_GREEN :
	    mod_span < 1.0f ? CLR_ORANGE : CLR_RED, 0);
}

void
ui_bms_update(void)
{
	const BmsModule *bm;
	struct mod_card *mc;
	float cell_span, mod_hi, mod_lo, mod_span;
	int c, m;

	if (s_scr == NULL || !g_bms.valid)
		return;
	if (s_drawn && s_drawn_ms == g_bms.last_update_ms)
		return;
	s_drawn = true;
	s_drawn_ms = g_bms.last_update_ms;

	if (!same_modules())
		build_cards();

	/*
	 * Module-to-module spread. The CSCs balance within a module but never
	 * across modules, so this is the pack's real imbalance. It also drives
	 * the per-module voltage color so the outliers stand out.
	 */
	mod_lo = mod_hi = g_bms.modules[0].voltage;
	for (m = 1; m < g_bms.numModules; m++) {
		mod_lo = LV_MIN(mod_lo, g_bms.modules[m].voltage);
		mod_hi = LV_MAX(mod_hi, g_bms.modules[m].voltage);
	}
	mod_span = mod_hi - mod_lo;
	update_summary(mod_span);

	cell_span = LV_MAX(g_bms.highCell - g_bms.lowCell, 0.001f);
	for (m = 0; m < g_bms.numModules; m++) {
		bm = &g_bms.modules[m];
		mc = &s_card[m];
		set_text(mc->volts, "%.2f V", bm->voltage);
		lv_obj_set_style_text_color(mc->volts,
		    bms_heat(mod_span > 0.001f ?
		    (bm->voltage - mod_lo) / mod_span : 0.5f, 1.0f), 0);
		lv_label_set_text_fmt(mc->temps, "%d/%d C", bm->t1, bm->t2);
		lv_obj_set_style_border_color(mc->card,
		    bm->faulted ? CLR_RED : CLR_BORDER, 0);
		for (c = 0; c < bm->num_cells; c++) {
			lv_obj_set_style_bg_color(mc->cell[c],
			    bms_heat((bm->cells[c] - g_bms.lowCell) /
			    cell_span, 0.55f), 0);
			set_text(mc->cell_lbl[c], "%.3f", bm->cells[c]);
		}
	}
}
#endif /* BMS_HTTP */
