// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  http_api.h - tiny HTTP control/status API for the Linux dashboard
// =============================================================
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

// Start a background HTTP server thread on the given TCP port.
//   GET /api/status          -> live g_dash values (JSON)
//   GET /api/nav?screen=NAME  -> home|settings|status|vcu|bms
//   GET /api/sim?soc=N&kw=N&opmode=N -> pin SIM values (N or "auto")
void http_api_start(int port);

// SIM values pinned by GET /api/sim?soc=N&kw=N (DASH_SIM mode only).
// NAN = follow the sine sweep ("auto").
extern volatile float http_sim_soc;
extern volatile float http_sim_kw;
extern volatile int http_sim_opmode; // -1 = auto (Run)
// SIM charge: 0 off, 1 charging, 2 plugged / no pilot, 3 pilot / no AC
extern volatile int http_sim_charge;

#ifdef __cplusplus
}
#endif
