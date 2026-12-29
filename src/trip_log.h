// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

/*
 * trip_log.h - per-trip CSV recorder (Linux only).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Start the writer thread, recording into `dir`. `mnt`, if not NULL, is the
 * mount point holding `dir`: it is remounted read-write while a trip is
 * open and read-only otherwise. Returns -1 (recorder off) if `dir` is NULL
 * or not an existing directory.
 */
int trip_log_start(const char *dir, const char *mnt);

/* Call from the main loop: opens / closes trips and queues rows. */
void trip_log_poll(uint32_t now_ms);

/* Recording directory, or NULL if the recorder is off. */
const char *trip_log_dir(void);

/* true if `name` is a trip file name (no path parts). */
bool trip_log_name_ok(const char *name);

/*
 * Replace <dir>/name with text (atomic: temp file + rename), through the
 * writer thread so the card is writable meanwhile. No-op without the
 * recorder.
 */
void trip_log_save_file(const char *name, const char *text);

/* JSON array of trips, newest first: [{"name":..,"bytes":..}]. free() it. */
char *trip_log_list_json(void);

#ifdef __cplusplus
}
#endif
