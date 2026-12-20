// Photo Frame: JPEG photos + MJPEG video (hardware JPEG decoder), scaled to fit.
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>
bool frameShowJpegFile(const String& path);          // decode + draw full screen
struct MjpegPlayer {
  File f; bool open(const String& path); bool nextFrame(bool draw = true); void close();
};
#endif
