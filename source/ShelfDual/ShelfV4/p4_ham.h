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
void hamStart(int kind, bool force = false);   // fetch (no-op if busy; fresh <60 s unless force)
bool hamBusy(int kind);
String hamStuckNote(int kind);   // "" unless the running fetch is overdue (90 s): what it is stuck on
uint32_t hamVersion(int kind);                 // bumps when lines change
std::vector<String> hamLines(int kind);        // copy of current lines
String hamStatus(int kind);                    // "updated 12:03 UTC" / error

// Structured data for the graphical Ham Clock / DX table screens.
struct HamBand { String band; String cond; int level; };  // level 0 Poor, 1 Fair, 2 Good, 3 Excellent
std::vector<HamBand> hamBandOutlook();                    // empty until first successful fetch
struct HamSpot { String dx; String freq; String de; String info; };  // freq in kHz, as spotted
std::vector<HamSpot> hamDxSpots();                        // newest first
struct HamActivator { String prog; String call; String ref; String freq; String mode; String info; };  // freq MHz
std::vector<HamActivator> hamActivators();                // POTA then SOTA, newest first in each

// APRS stations heard near the weather location (newest first), with the
// map tiles under them: OpenStreetMap PNG tiles at zoom 9, cached on
// the SD card in /Maps (same approach as the weather radar basemap).
struct AprsStation { String call; float lat; float lon; float distKm; int bearing; String comment; };
std::vector<AprsStation> aprsStations();
bool aprsMapInfo(int* zoom, double* originWorldX, double* originWorldY, float* centerLat, float* centerLon);
bool aprsMapTile(int i, const uint8_t** buf, size_t* len, int* tileX, int* tileY);  // i in 0..7

// ISS position + world map tiles (zoom 2, SD-cached in /Maps like APRS).
struct IssPos { bool valid; float lat; float lon; float altKm; float velKmh; String visibility; };
IssPos issPosition();
bool issMapInfo(int* zoom, double* originWorldX, double* originWorldY);
bool issMapTile(int i, const uint8_t** buf, size_t* len, int* tileX, int* tileY);  // i in 0..7

// DX cluster telnet node (Settings, Accounts). Empty host = DXSummit only;
// with a host set, telnet is tried first and DXSummit is the fallback.
String dxCfgHost(); int dxCfgPort(); String dxCfgCall();
void dxCfgSetHost(const String& v); void dxCfgSetPort(int v); void dxCfgSetCall(const String& v);

// Internet radio directory (Radio Browser API, keyless): hundreds of MP3
// stations by category tag or name search, fetched in a task.
// Fixed-size, PSRAM-resident (3.6.85): 1,258 stations as Arduino Strings
// (name+url+info each on internal heap, whole vector copied per draw)
// exhausted internal heap and crashed Update Channels on 1.22.58.
struct RadioStation { char name[80]; char url[448]; char info[40]; };  // info: category/country/bitrate
int radioStationCount(); bool radioStationAt(int i, RadioStation& out);
int radioChannelCount(); bool radioChannelAt(int i, RadioStation& out);
void radioFetchTag(const String& tag);       // "" = most popular
void radioFetchSearch(const String& name);
bool radioBusy();
uint32_t radioVersion();
String radioStatus();
// Common channels file: radio/channels.json in the GitHub repo, downloaded
// to the SD card at /Radio/channels.json (editable there). Empty until loaded.
void radioLoadChannels();      // from SD if present (quick, no network)
void radioUpdateChannels();    // download from GitHub to SD, then load (task)
// Local FM reference list: radio/local-fm.json in the repo, downloaded to
// SD /Radio/local-fm.json (editable there). Reference only, no playback.
struct LocalFm { String freq; String call; String format; String city; };
std::vector<LocalFm> localFmStations();
String localFmArea();
void localFmLoad();            // from SD if present (quick, no network)
void localFmUpdate();          // download from GitHub to SD, then load (task)

// Logbook: ADIF on the card at /Logbook/log.adi
int logCount();
std::vector<String> logRecent(int max);        // newest first, display lines
bool logAdd(const String& call, const String& band, const String& mode, const String& rst);
#endif
