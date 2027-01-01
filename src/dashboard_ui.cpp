// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  dashboard_ui.cpp - EV Dashboard LVGL UI: screen management and
//  navigation. Screens: ui_home.cpp, ui_vcu.cpp, ui_bms.cpp; settings
//  below. Shared builders: ui_widgets.cpp.
// =============================================================

#include "dashboard_ui.h"
#include "dashboard_ui_priv.h"
#include "lvgl.h"

static lv_obj_t *s_scr_home;
static lv_obj_t *s_scr_settings;
static dash_screen_t s_cur_screen = DASH_SCREEN_HOME;

/* Set from other threads (HTTP); applied by dashboard_ui_update. */
static volatile dash_screen_t s_pending_screen = DASH_SCREEN_HOME;
static volatile bool s_screen_change_req;

/* Screen order for the prev / next buttons. */
static const dash_screen_t s_order[] = {
    DASH_SCREEN_HOME,
    DASH_SCREEN_VCU,
#ifdef BMS_SCREEN
    DASH_SCREEN_BMS,
#endif
    DASH_SCREEN_SETTINGS,
};
#define N_ORDER ((int)(sizeof(s_order) / sizeof(s_order[0])))

static void
prv_home_tap_cb(lv_event_t *e)
{

	(void)e;
	dashboard_ui_set_screen(DASH_SCREEN_HOME);
}

/* user_data: 0 = home, -1 = previous screen, +1 = next. */
static void
prv_nav_arrow_cb(lv_event_t *e)
{
	dash_screen_t cur;
	int dir, idx, i;

	dir = (int)(intptr_t)lv_event_get_user_data(e);
	if (dir == 0) {
		dashboard_ui_set_screen(DASH_SCREEN_HOME);
		return;
	}
	cur = dashboard_ui_get_screen();
	idx = 0;
	for (i = 0; i < N_ORDER; i++)
		if (s_order[i] == cur) {
			idx = i;
			break;
		}
	dashboard_ui_set_screen(s_order[(idx + dir + N_ORDER) % N_ORDER]);
}

/*
 * Lower-right cluster, one row: home (filled), prev, next. 64 px targets
 * with 16 px gaps; each takes 8 px of the gap as extra touch area.
 */
void
prv_add_arrow_nav(lv_obj_t *screen)
{
	static const struct {
		const char *sym;
		int dir;
		int xoff;
	} b[3] = {
	    {LV_SYMBOL_HOME, 0, -168},
	    {LV_SYMBOL_LEFT, -1, -88},
	    {LV_SYMBOL_RIGHT, +1, -8},
	};
	lv_obj_t *btn, *lbl;
	bool home;
	int i;

	for (i = 0; i < 3; i++) {
		home = b[i].dir == 0;
		btn = lv_obj_create(screen);
		lv_obj_set_size(btn, 64, 64);
		lv_obj_align(btn, LV_ALIGN_RIGHT_MID, b[i].xoff, 200);
		lv_obj_set_style_bg_color(btn, home ? CLR_CYAN : CLR_PANEL, 0);
		lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
		lv_obj_set_style_border_color(btn, CLR_CYAN, 0);
		lv_obj_set_style_border_width(btn, 1, 0);
		lv_obj_set_style_radius(btn, 12, 0);
		lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_ext_click_area(btn, 8);
		lv_obj_add_event_cb(btn, prv_nav_arrow_cb, LV_EVENT_CLICKED,
		    (void *)(intptr_t)b[i].dir);
		lbl = lv_label_create(btn);
		lv_label_set_text(lbl, b[i].sym);
		lv_obj_set_style_text_color(lbl, home ? CLR_BG : CLR_CYAN, 0);
		lv_obj_set_style_text_font(lbl, &lv_font_montserrat_24, 0);
		lv_obj_center(lbl);
	}
}

/*
 * Tap anywhere on a (non-interactive) sub-screen to go home. Not for
 * screens with their own controls: it would take their taps.
 */
void
prv_add_home_button(lv_obj_t *screen)
{

	lv_obj_add_flag(screen, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(screen, prv_home_tap_cb, LV_EVENT_CLICKED, NULL);
}

static lv_obj_t *
prv_settings_screen(void)
{
	lv_obj_t *lbl;

	if (s_scr_settings != NULL)
		return (s_scr_settings);
	s_scr_settings = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(s_scr_settings, CLR_BG, 0);
	lv_obj_set_style_bg_opa(s_scr_settings, LV_OPA_COVER, 0);

	lbl = lv_label_create(s_scr_settings);
	lv_label_set_text(lbl,
	    "Settings\nUse browser: http://ev-dashboard.local/settings");
	lv_obj_set_style_text_color(lbl, CLR_TEXT_MID, 0);
	lv_obj_set_style_text_font(lbl, &lv_font_montserrat_24, 0);
	lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
	prv_add_home_button(s_scr_settings);
	prv_add_arrow_nav(s_scr_settings);
	return (s_scr_settings);
}

void
dashboard_ui_create(lv_display_t *disp)
{

	s_scr_home = lv_display_get_screen_active(disp);
	ui_home_create(s_scr_home);
}

/*
 * Plugging in (not driving) brings up the charging screen from home;
 * unplugging returns to home. Other screens are left alone.
 */
static void
prv_charge_auto(const DashData *d)
{
	static bool was;
	bool want;

	want = ui_charge_wanted(d);
	if (want && !was && s_cur_screen == DASH_SCREEN_HOME)
		dashboard_ui_set_screen(DASH_SCREEN_CHARGE);
	else if (!want && was && s_cur_screen == DASH_SCREEN_CHARGE)
		dashboard_ui_set_screen(DASH_SCREEN_HOME);
	was = want;
}

void
dashboard_ui_update(const DashData *d)
{

	prv_charge_auto(d);
	if (s_screen_change_req) {
		s_screen_change_req = false;
		switch (s_pending_screen) {
		case DASH_SCREEN_HOME:
			lv_screen_load(s_scr_home);
			break;
		case DASH_SCREEN_SETTINGS:
			lv_screen_load(prv_settings_screen());
			break;
		case DASH_SCREEN_VCU:
			lv_screen_load(ui_vcu_screen());
			break;
		case DASH_SCREEN_CHARGE:
			lv_screen_load(ui_charge_screen());
			break;
#ifdef BMS_SCREEN
		case DASH_SCREEN_BMS:
			lv_screen_load(ui_bms_screen());
			break;
#endif
		default:
			break;
		}
		s_cur_screen = s_pending_screen;
	}

	ui_home_update(d);
	ui_vcu_update(d);    /* no-op until that screen is built */
	ui_charge_update(d); /* session kWh counts even when not shown */
#ifdef BMS_SCREEN
	ui_bms_update(); /* likewise */
#endif
}

/* Queue a screen switch; LVGL is not thread-safe, so the update loads it. */
extern "C" void
dashboard_ui_set_screen(dash_screen_t screen)
{

	s_pending_screen = screen;
	s_screen_change_req = true;
}

extern "C" dash_screen_t
dashboard_ui_get_screen(void)
{

	return (s_cur_screen);
}
