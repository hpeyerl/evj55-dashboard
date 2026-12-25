// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  bms_http.h - poll the PolyBMS web API (Linux only)
// =============================================================
#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Fetch http://$BMS_HOST/api/data (live modules, every ~2s) and /api/settings
// (configured module count, every ~60s) and fill g_bms. Rate-limited
// internally; only actually fetches when `active` is true (i.e. the BMS
// screen is on). Blocking, but bounded (~500ms timeout per request). Host defaults to
// "i3bms.beer.org", override with the BMS_HOST env var.
void bms_http_poll(uint32_t now_ms, bool active);

#ifdef __cplusplus
}
#endif
