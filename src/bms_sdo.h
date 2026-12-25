// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * bms_sdo.h - read PolyBMS over CAN SDO (node 5) into g_bms (Linux only).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Start the reader thread on CAN interface `ifname` (the bus PolyBMS
 * answers SDO on: truck CAN1 = can0). Returns 0, or -1 if the thread could
 * not be started. The interface may come up later.
 */
int	bms_sdo_start(const char *ifname);

/*
 * Call from the main loop. `active` = the BMS screen is showing; the thread
 * only reads PolyBMS while it is. Copies a finished snapshot into g_bms.
 */
void	bms_sdo_poll(uint32_t now_ms, bool active);

#ifdef __cplusplus
}
#endif
