# evj55-dashboard - code review findings

Human review by Herb, 2026-09-01. Actionable items; check off as fixed.
General style rules extracted to CLAUDE.md; the sweeps below apply them to existing code.

## Correctness / design
- [x] **`src/bms_http.c:29` - drop the default hostname.** Obsolete: bms_http.c is gone (BMS data comes over CAN SDO, bms_sdo.c). Require the env var to be set;
  if it is not, error out. Alternative: move it into `secrets.h`. No baked-in default.
- [ ] **Stale-value handling on long CAN failure.** Partly done: home dims speed / SoC / kW / arcs 3 s after the last frame; the 12 V amps gauge shows "--" when the DC-DC is silent; the trip recorder blanks stale sources. Still open: the other left gauges and the VCU screen hold the last value. The glitch gates don't account for a
  LONG period of CAN failure - a reading will display forever as a stale value. Add a
  staleness timeout that blanks or flags the value as stale after N seconds without an update.

## Structure
- [x] **`src/dashboard_ui.cpp` is too large - split it up.** Done: dashboard_ui.cpp (nav), ui_home, ui_vcu, ui_widgets. Likely per-screen (one file per
  screen/view). Unwieldy as a single file.

## Style cleanup (see CLAUDE.md for the rules)
- [x] **`src/dashboard_ui.cpp:318` - comment is a "conversation with yourself."** Done (update_needle, arc notes). Reduce it
  to the conclusion/answer, not the reasoning back-and-forth.
- [x] **Unicode -> ASCII** sweep in comments (and code).
- [x] **Variable-declaration hygiene:** move scattered locals to top of function/scope;
  remove duplicate declarations (e.g. repeated `int err;`).
- [x] **Reformat to BSD KNF.** `.clang-format` (style(9) approximation); run it on new code.
