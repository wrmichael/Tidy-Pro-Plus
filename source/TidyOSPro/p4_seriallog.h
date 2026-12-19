// ESP32-P4 board: everything the program prints on the serial port also goes into a log file on the microSD
// card, in /Logs (kept 7 days), so a problem can be looked at later without a console attached.
//   - Serial is redirected (#define Serial LogSer): the console still gets every byte, and so does the log
//   - before the card is mounted, the lines wait in memory; logBegin() writes them once it is
//   - the last 4 KB also sit in RTC memory, which a crash or a restart doesn't clear: the next start writes
//     them into its log as "the end of the last run", so a run that never reached the card still leaves a trace
//   - files: /Logs/<program>-<run number>.txt, a new one each start (and every 2 MB); ones older than 7 days
//     go, and there are never more than 60 (in case the clock is never set)
// The same file is in source/TidyOSPro and source/ShelfDual/ShelfV4: keep the two copies the same.
#pragma once
#include <Arduino.h>
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32P4

class LogSerial : public Stream {
public:
  void begin(unsigned long baud, uint32_t config = SERIAL_8N1, int8_t rx = -1, int8_t tx = -1, bool invert = false, unsigned long timeout = 20000UL, uint8_t rxfifo = 120);
  void end();
  int available() override;
  int read() override;
  int peek() override;
  void flush() override;
  size_t write(uint8_t c) override;
  size_t write(const uint8_t * b, size_t n) override;
  using Print::write;
  size_t setRxBufferSize(size_t n);
  void setDebugOutput(bool on);
  int availableForWrite() override;
  operator bool() const { return true; }
};
extern LogSerial LogSer;

// Call once the SD card is mounted. who: "shelf" / "tidyos"; root: where the card is ("/sd", "/SD").
void logBegin(const char * who, const char * root);
// Serial bytes that aren't log lines (a file-transfer protocol): straight to the port, not into the log
size_t logRawWrite(const uint8_t * b, size_t n);

#undef Serial
#define Serial LogSer
#endif
