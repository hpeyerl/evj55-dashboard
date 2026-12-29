// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * sim.h - DASH_SIM data generator (Linux only).
 */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Advance the simulated drive to `now_ms` and write it into g_dash. */
void sim_step(uint32_t now_ms);

#ifdef __cplusplus
}
#endif
