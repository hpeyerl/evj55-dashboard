// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * odometer.h - ODO and TRIP distance, saved on the trip card (Linux only).
 */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Load the saved distances (call after trip_log_start). */
void	odo_start(void);

/* Call from the main loop: adds distance, saves now and then. */
void	odo_poll(uint32_t now_ms);

/* Main-loop thread only. */
void	odo_trip_reset(void);
void	odo_set_km(double km);

/* JSON {"odo_km":..,"trip_km":..} into buf. */
void	odo_json(char *buf, int len);

/* Requests from other threads (HTTP), applied by odo_poll. */
extern volatile double	odo_req_set_km;		/* < 0 = none */
extern volatile int	odo_req_trip_reset;

#ifdef __cplusplus
}
#endif
