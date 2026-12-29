// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  dashboard_ui_priv.h - shared by the dashboard UI source files
//  (dashboard_ui.cpp and the per-screen ui_*.cpp). Not a public API.
// =============================================================
#pragma once
#include "lvgl.h"

// Colour palette
#define CLR_BG          lv_color_hex(0x07090E)
#define CLR_PANEL       lv_color_hex(0x0B0F18)
#define CLR_BORDER      lv_color_hex(0x161C26)
#define CLR_CYAN        lv_color_hex(0x00E5FF)
#define CLR_GREEN       lv_color_hex(0x10B981)
#define CLR_AMBER       lv_color_hex(0xF59E0B)
#define CLR_RED         lv_color_hex(0xEF4444)
#define CLR_TEXT_DIM    lv_color_hex(0x2D3A50)
#define CLR_TEXT_MID    lv_color_hex(0x4A5A70)
#define CLR_TEXT_BRIGHT lv_color_hex(0xC8D6E5)
#define CLR_WHITE       lv_color_hex(0xFFFFFF)
#define CLR_ORANGE      lv_color_hex(0xF59E0B)

// Sub-screen "safe area": keep content clear of the top edge and of the
// far-right home/prev/next button cluster (3 x 64 px, 16 px gaps).
#define NAV_SAFE_TOP    16
#define NAV_SAFE_RIGHT  240

// Navigation controls (dashboard_ui.cpp)
void prv_add_arrow_nav(lv_obj_t *screen);
void prv_add_home_button(lv_obj_t *screen);

// Home screen SoC / power arcs (ui_comb.cpp). Ticks 0..n-1 run a0 -> a1
// (deg CW); lit ticks [lo, hi) ramp c0 -> c1 by distance from tick ramp0
// over ramp_len ticks; needle = tick index, -1 hides it.
typedef struct ui_comb ui_comb_t;
ui_comb_t *ui_comb_create(lv_obj_t *parent, int32_t cx, int32_t cy, int32_t r,
    int32_t w, float a0, float a1, int n, int majors);
void ui_comb_set(ui_comb_t *c, int lo, int hi, int ramp0, int ramp_len,
    lv_color_t c0, lv_color_t c1, int needle);
lv_color_t ui_comb_color(const ui_comb_t *c, int i);

// Home screen G meter and 0-100 km/h timer (ui_perf.cpp). Times in ms.
void ui_gmeter_create(lv_obj_t *parent, int32_t cx, int32_t cy, int32_t r);
void ui_gmeter_update(float ax_g, float ay_g, uint32_t last_ms, uint32_t now_ms);
void ui_launch_create(lv_obj_t *parent, int32_t x, int32_t y, int32_t w);
void ui_launch_update(float kmh, uint32_t now_ms);

// Home screen efficiency pane (ui_eco.cpp). live = 0x510 fresh; nmod =
// BMS module count, 0 = unknown (no range).
void ui_eco_create(lv_obj_t *parent, int32_t x, int32_t w);
void ui_eco_update(float kmh, float kw, int opmode, bool live, float soc,
    int nmod, uint32_t now_ms);

#ifdef BMS_SCREEN
// BMS screen (ui_bms.cpp)
lv_obj_t *ui_bms_screen(void);	// builds the screen on first use
void ui_bms_update(void);	// no-op until the screen is built
#endif
