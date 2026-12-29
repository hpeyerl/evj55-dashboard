// =============================================================
//  tab5_display.h — M5Stack Tab5 Display + Touch Backend
//
//  Internal backend — do NOT include this from app code.
//  Include display_driver.h instead.
//
//  Panel:  ST7123 MIPI-DSI, 2-lane, portrait 720×1280
//  Touch:  ST7123 combined touch, I2C 0x55
//  LVGL:   landscape 1280×720 (PPA-rotated in flush cb)
// =============================================================

#pragma once
#include "lvgl.h"
#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t tab5_display_init(lv_display_t **disp_out);
esp_lcd_panel_handle_t tab5_get_panel(void);

#ifdef __cplusplus
}
#endif
