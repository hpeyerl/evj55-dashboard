// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  dashboard_ui.cpp — EV Dashboard LVGL UI: screen management and
//  navigation. Screens: ui_home.cpp, ui_vcu.cpp, ui_bms.cpp; settings
//  below. Shared builders: ui_widgets.cpp.
// =============================================================

#include "dashboard_ui.h"
#include "dashboard_ui_priv.h"
#include "lvgl.h"

// ── Screen management ────────────────────────────────────────
static lv_obj_t    *s_scr_home     = NULL;
static lv_obj_t    *s_scr_settings = NULL;
static lv_obj_t    *s_scr_vcu   = NULL;
static dash_screen_t s_cur_screen  = DASH_SCREEN_HOME;
static lv_display_t *s_disp        = NULL;
static volatile dash_screen_t s_pending_screen    = DASH_SCREEN_HOME;
static volatile bool          s_screen_change_req = false;

// Nav-bar button tap → switch screen. user_data is the dash_screen_t index
// (HOME=0, SETTINGS=1, STATUS=2), matching nav_labels order.
static void prv_nav_tap_cb(lv_event_t *e)
{
    int scr = (int)(intptr_t)lv_event_get_user_data(e);
    dashboard_ui_set_screen((dash_screen_t)scr);
}

// ── dashboard_ui_create ───────────────────────────────────────────────────
void dashboard_ui_create(lv_display_t *disp)
{
    s_disp = disp;
    lv_obj_t *scr = lv_display_get_screen_active(disp);
    s_scr_home = scr;
    ui_home_create(scr);
}
static void prv_ensure_settings_screen(void);

// ── dashboard_ui_update ───────────────────────────────────────────────────
void dashboard_ui_update(const DashData *d)
{
    // ── Pending screen switch (set from httpd task via dashboard_ui_set_screen) ─
    if (s_screen_change_req) {
        s_screen_change_req = false;
        switch (s_pending_screen) {
            case DASH_SCREEN_HOME:
                if (s_scr_home) lv_screen_load(s_scr_home);
                break;
            case DASH_SCREEN_SETTINGS:
                prv_ensure_settings_screen();
                lv_screen_load(s_scr_settings);
                break;
            case DASH_SCREEN_VCU:
                lv_screen_load(ui_vcu_screen());
                break;
#ifdef BMS_SCREEN
            case DASH_SCREEN_BMS:
                lv_screen_load(ui_bms_screen());
                break;
#endif
            default: break;
        }
        s_cur_screen = s_pending_screen;
    }

    ui_home_update(d);

    // ── Status screen live values (cheap; no-ops until that screen is built) ─
    ui_vcu_update(d);
#ifdef BMS_SCREEN
    ui_bms_update();   // no-op until BMS screen built
#endif

    // ── Invalidate ────────────────────────────────────────────────────────
    lv_obj_invalidate(lv_screen_active());
}

// ── Screen switch implementation ──────────────────────────────
// Give a sub-screen a way back HOME: the whole screen is tap-to-return
// (robust against z-order/hit-test quirks), plus a visible ◀ HOME button.
// Prev/next screen cycling for the far-right arrow buttons.
static void prv_nav_arrow_cb(lv_event_t *e)
{
    int dir = (int)(intptr_t)lv_event_get_user_data(e);
    if (dir == 0) { dashboard_ui_set_screen(DASH_SCREEN_HOME); return; }  // 🏠
#ifdef BMS_SCREEN
    static const dash_screen_t order[] = { DASH_SCREEN_HOME, DASH_SCREEN_VCU,
                                           DASH_SCREEN_BMS, DASH_SCREEN_SETTINGS };
#else
    static const dash_screen_t order[] = { DASH_SCREEN_HOME, DASH_SCREEN_VCU,
                                           DASH_SCREEN_SETTINGS };
#endif
    const int n = (int)(sizeof(order) / sizeof(order[0]));
    dash_screen_t cur = dashboard_ui_get_screen();
    int idx = 0;
    for (int i = 0; i < n; i++) if (order[i] == cur) { idx = i; break; }
    idx = (idx + dir + n) % n;
    dashboard_ui_set_screen(order[idx]);
}

// Two thumb-friendly ◀ ▶ buttons at far-right-middle to cycle screens.
void prv_add_arrow_nav(lv_obj_t *screen)
{
    // Lower-right cluster, one reachable row: home, prev, next (filled home
    // at the left). 64px targets with 16px gaps so fat fingers don't hit a
    // neighbour.
    const struct { const char *sym; int dir; int xoff; int yoff; int home; } b[3] = {
        { LV_SYMBOL_HOME,   0, -168, 200, 1 },
        { LV_SYMBOL_LEFT,  -1,  -88, 200, 0 },
        { LV_SYMBOL_RIGHT, +1,   -8, 200, 0 },
    };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = lv_obj_create(screen);
        lv_obj_set_size(btn, 64, 64);
        lv_obj_align(btn, LV_ALIGN_RIGHT_MID, b[i].xoff, b[i].yoff);
        lv_obj_set_style_bg_color(btn, b[i].home ? CLR_CYAN : CLR_PANEL, 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(btn, CLR_CYAN, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, 12, 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(btn, 8);   // 8+8 = 16 = the gap, no overlap
        lv_obj_add_event_cb(btn, prv_nav_arrow_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)b[i].dir);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, b[i].sym);
        lv_obj_set_style_text_color(lbl, b[i].home ? CLR_BG : CLR_CYAN, 0);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_24, 0);
        lv_obj_center(lbl);
    }
}

void prv_add_home_button(lv_obj_t *screen)
{
    // No visible top-left button (unreachable when steering-wheel-mounted — the
    // 🏠 in the right-middle nav cluster replaces it). Keep tap-anywhere-home as
    // a bonus reachability fallback on the (non-interactive) sub-screens.
    lv_obj_add_flag(screen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(screen, prv_nav_tap_cb, LV_EVENT_CLICKED, (void *)(intptr_t)DASH_SCREEN_HOME);
}

static void prv_ensure_settings_screen(void)
{
    if (s_scr_settings) return;
    s_scr_settings = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_settings, CLR_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_settings, LV_OPA_COVER, 0);

    lv_obj_t *lbl = lv_label_create(s_scr_settings);
    lv_label_set_text(lbl, "Settings\nUse browser: http://ev-dashboard.local/settings");
    lv_obj_set_style_text_color(lbl, CLR_TEXT_MID, 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_24, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    prv_add_home_button(s_scr_settings);
    prv_add_arrow_nav(s_scr_settings);
}

extern "C" void dashboard_ui_set_screen(dash_screen_t screen)
{
    // Queue the screen switch — actual LVGL call happens in dashboard_ui_update()
    // on the UI task, since LVGL is not thread-safe.
    s_pending_screen    = screen;
    s_screen_change_req = true;
}

extern "C" dash_screen_t dashboard_ui_get_screen(void)
{
    return s_cur_screen;
}

// ── C-compatible g_dash getters (used by status_page.c) ──────
extern "C" {
float dash_get_speed(void)        { return g_dash.speed; }
float dash_get_soc(void)          { return g_dash.soc_pct; }
float dash_get_power_kw(void)     { return g_dash.power_kw; }
float dash_get_pack_volts(void)   { return g_dash.pack_volts; }
float dash_get_pack_amps(void)    { return g_dash.pack_amps; }
float dash_get_inverter_temp(void){ return g_dash.inverter_temp_c; }
float dash_get_motor_temp(void)   { return g_dash.motor_temp_c; }
float dash_get_batt_temp(void)    { return g_dash.batt_temp_c; }
float dash_get_aux_volts(void)    { return g_dash.aux_volts; }
}
