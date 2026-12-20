// eQSL Photo Frame: download own eQSL graphics per eQSL.cc spec.
// DownloadInBox.cfm (ADIF) + GeteQSL.cfm per card, throttled to slower than
// 6/minute as eQSL requires; existing files skipped (resumable).
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>
void eqslStartDownload(bool force = false);  // background task; credentials from NVS "eqsl"; force re-downloads even valid cards
void eqslStopDownload();
bool eqslDownloading();
String eqslStatus();
#endif
