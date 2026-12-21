// Ham Tools data (p4_ham.cpp): live feeds for the Ham Tools submenu.
// Each kind fetches in its own task and publishes display lines; the touch
// UI just draws them. Sources are public/keyless: NOAA SWPC (propagation),
// DXSummit (DX spots), POTA + SOTAwatch (activators), APRS-IS read-only
// feed near the weather location, wheretheiss.at (ISS position).
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>
#include <vector>

enum HamKind { HAM_CLOCK = 0, HAM_DX, HAM_POTA, HAM_APRS, HAM_SAT, HAM_KINDS };
void hamStart(int kind);                       // fetch (no-op if busy/fresh)
bool hamBusy(int kind);
uint32_t hamVersion(int kind);                 // bumps when lines change
std::vector<String> hamLines(int kind);        // copy of current lines
String hamStatus(int kind);                    // "updated 12:03 UTC" / error

// Logbook: ADIF on the card at /Logbook/log.adi
int logCount();
std::vector<String> logRecent(int max);        // newest first, display lines
bool logAdd(const String& call, const String& band, const String& mode, const String& rst);
#endif
