// =============================================================
//  bms_data.h - PolyBMS live snapshot (from its HTTP API)
//
//  Populated on Linux by bms_http_poll() (src/bms_http.c),
//  read by the BMS screen in ui_bms.cpp. Single-threaded:
//  the poll runs in the same loop as dashboard_ui_update(), so no
//  locking is needed.
// =============================================================
#pragma once
#include <stdint.h>
#include <stdbool.h>

// Capacity only; the live geometry comes from PolyBMS. These match the
// PolyBMS defaults (pool_config.h, BMSModule.h).
#define BMS_MAX_MODULES 16
#define BMS_MAX_CELLS   16
#define BMS_LABEL_LEN   12

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // (bus, addr) identifies a module; addr alone repeats across buses.
    uint8_t bus;
    uint8_t addr;
    char    src[BMS_LABEL_LEN];     // PolyBMS source label, e.g. "CAN0"
    char    slave[BMS_LABEL_LEN];   // source's own module id, e.g. "CSC5"
    float   voltage;      // module voltage, V
    int16_t t1, t2;       // module temps, degC
    bool    faulted;
    uint8_t num_cells;
    float   cells[BMS_MAX_CELLS];   // per-cell voltage, V
} BmsModule;

typedef struct {
    bool     valid;           // true after the first successful fetch
    uint32_t last_update_ms;  // millis of last successful fetch (staleness)
    float    packV;           // pack voltage, V
    float    soc;             // %
    float    lowCell;         // V
    float    highCell;        // V
    float    avgTemp;         // degC
    float    currentA;        // A
    uint8_t  numModules;      // live modules, = entries used in modules[]
    uint8_t  cfgModules;      // modules PolyBMS is configured for, 0 = unknown
    bool     faulted;
    bool     chargerActive;
    BmsModule modules[BMS_MAX_MODULES];   // sorted by (bus, addr)
} BmsData;

// Global instance (defined in src/bms_data.c).
extern BmsData g_bms;

#ifdef __cplusplus
}
#endif
