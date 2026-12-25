// =============================================================
//  bms_data.h - PolyBMS live snapshot (from its CAN SDO server)
//
//  Populated on Linux by bms_sdo_poll() (src/bms_sdo.c),
//  read by the BMS screen in ui_bms.cpp. g_bms is only written by
//  bms_sdo_poll() in the main loop (the reader thread hands over
//  under a lock), so the UI reads it without locking.
// =============================================================
#pragma once
#include <stdint.h>
#include <stdbool.h>

// Capacity only; the live geometry comes from PolyBMS. These match the
// PolyBMS defaults (pool_config.h, BMSModule.h).
#define BMS_MAX_MODULES 16
#define BMS_MAX_CELLS   16
#define BMS_LABEL_LEN   13      // 12 chars on the wire + NUL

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
    BmsModule modules[BMS_MAX_MODULES];   // sorted by (bus, addr)
} BmsData;

// Global instance (defined in src/bms_data.c).
extern BmsData g_bms;

#ifdef __cplusplus
}
#endif
