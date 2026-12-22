// ESP32-P4 board: the serial port also goes into log files on the SD card. See p4_seriallog.h.
// The same file is in source/TidyOSPro and source/ShelfDual/ShelfV4: keep the two copies the same.
#include "p4_seriallog.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <string>
#include <vector>
#include <algorithm>
#include <Preferences.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include <freertos/idf_additions.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_core_dump.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

LogSerial LogSer;

static const int KEEP_DAYS = 7, KEEP_FILES = 60;
static const size_t FILE_MAX = 2 * 1024 * 1024, PEND_MAX = 64 * 1024;

// ---- the last 4 KB, in RTC memory (kept through a crash or a restart)
#define TAIL_MAGIC 0x10C5A11Fu
static const size_t TAIL = 4096;
struct Tail { uint32_t magic, pos, len; char who[12]; char buf[TAIL]; };
static RTC_NOINIT_ATTR Tail s_tail;
static Tail * s_prev = nullptr;                           // the last run's, copied at the start of this one
static bool s_snapped = false;

static SemaphoreHandle_t lock()
{
  static SemaphoreHandle_t m = xSemaphoreCreateMutex();
  return m;
}
static void snapshot()                                    // (once, before anything new goes in)
{
  if (s_snapped) return;
  s_snapped = true;
  if (s_tail.magic == TAIL_MAGIC && s_tail.len <= TAIL && s_tail.pos < TAIL && s_tail.len > 0) {
    s_prev = (Tail *)heap_caps_malloc(sizeof(Tail), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_prev) s_prev = (Tail *)malloc(sizeof(Tail));
    if (s_prev) memcpy(s_prev, &s_tail, sizeof(Tail));
  }
  s_tail.magic = TAIL_MAGIC; s_tail.pos = 0; s_tail.len = 0;
  strcpy(s_tail.who, "?");
}
static void tailPut(const char * b, size_t n)
{
  for (size_t i = 0; i < n; ++i) {
    s_tail.buf[s_tail.pos] = b[i];
    s_tail.pos = (s_tail.pos + 1) % TAIL;
    if (s_tail.len < TAIL) ++s_tail.len;
  }
}

// ---- what waits to go to the card
static char * s_pend = nullptr;
static size_t s_pendLen = 0, s_dropped = 0;
static bool s_lineStart = true, s_ready = false;
static std::string s_dir, s_path, s_who;
static int s_run = 0, s_part = 0;
static size_t s_fileBytes = 0;

static bool clockSet() { return time(nullptr) > 1700000000; }
static void pendPut(const char * b, size_t n)
{
  if (!s_pend) {
    s_pend = (char *)heap_caps_malloc(PEND_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_pend) { s_dropped += n; return; }
  }
  if (s_pendLen + n > PEND_MAX) { s_dropped += n; return; }
  memcpy(s_pend + s_pendLen, b, n);
  s_pendLen += n;
}
static void stamp()                                       // a line's start: the time (or seconds since the start)
{
  char t[32];
  int k;
  if (clockSet()) { time_t now = time(nullptr); struct tm lt; localtime_r(&now, &lt); k = strftime(t, sizeof(t), "%H:%M:%S ", &lt); }
  else { uint64_t ms = esp_timer_get_time() / 1000; k = snprintf(t, sizeof(t), "+%lu.%03lus ", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000)); }
  pendPut(t, k);
}
static void capture(const char * b, size_t n)
{
  if (!n) return;
  SemaphoreHandle_t m = lock();
  bool locked = m && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && xSemaphoreTake(m, pdMS_TO_TICKS(200)) == pdTRUE;
  snapshot();
  tailPut(b, n);
  size_t s = 0;
  for (size_t i = 0; i < n; ++i) {
    if (s_lineStart && b[i] != '\r') { if (i > s) pendPut(b + s, i - s); s = i; stamp(); s_lineStart = false; }
    if (b[i] == '\n') { pendPut(b + s, i + 1 - s); s = i + 1; s_lineStart = true; }
  }
  if (s < n) pendPut(b + s, n - s);
  if (locked) xSemaphoreGive(m);
}

// ---- Serial, with a copy into the log
static int idfLog(const char * fmt, va_list ap);
void LogSerial::begin(unsigned long baud, uint32_t config, int8_t rx, int8_t tx, bool invert, unsigned long timeout, uint8_t rxfifo)
{
  snapshot();
  esp_log_set_vprintf(idfLog);   // IDF errors from the very start, not just after SD mount (3.6.85)
  Serial0.begin(baud, config, rx, tx, invert, timeout, rxfifo);
}
void LogSerial::end() { Serial0.end(); }
int LogSerial::available() { return Serial0.available(); }
int LogSerial::read() { return Serial0.read(); }
int LogSerial::peek() { return Serial0.peek(); }
void LogSerial::flush() { Serial0.flush(); }
int LogSerial::availableForWrite() { return Serial0.availableForWrite(); }
size_t LogSerial::setRxBufferSize(size_t n) { return Serial0.setRxBufferSize(n); }
void LogSerial::setDebugOutput(bool on) { Serial0.setDebugOutput(on); }
size_t LogSerial::write(uint8_t c) { capture((const char *)&c, 1); return Serial0.write(c); }
size_t LogSerial::write(const uint8_t * b, size_t n) { capture((const char *)b, n); return Serial0.write(b, n); }
size_t logRawWrite(const uint8_t * b, size_t n) { return Serial0.write(b, n); }

// ESP-IDF's own messages (Wi-Fi, the SD card driver, ...) too
static int idfLog(const char * fmt, va_list ap)
{
  char b[256];
  int k = vsnprintf(b, sizeof(b), fmt, ap);
  if (k < 0) return k;
  size_t n = (size_t)k < sizeof(b) ? (size_t)k : sizeof(b) - 1;
  LogSer.write((const uint8_t *)b, n);
  return k;
}

// FatFS is not thread-safe (3.6.71): the log writer fopen()ed the card every
// second with no lock, racing Songs scans / the player -- Opus scan read 0
// and abort() in writerTask>fopen (Wayne log). The Shelf defines these hooks
// (fsLock); TidyOS Pro, which has no such lock, leaves them weak/null.
extern "C" __attribute__((weak)) void logFsLock();
extern "C" __attribute__((weak)) void logFsUnlock();
struct LogFsGuard { LogFsGuard(){ if(logFsLock) logFsLock(); } ~LogFsGuard(){ if(logFsUnlock) logFsUnlock(); } };

// ---- the files
struct LogFile { std::string name; time_t mtime; };
static void purge()
{
  LogFsGuard fs;
  DIR * d = opendir(s_dir.c_str());
  if (!d) return;
  std::vector<LogFile> files;
  while (struct dirent * e = readdir(d)) {
    std::string n = e->d_name;
    if (n.size() < 5 || n.compare(n.size() - 4, 4, ".txt") != 0) continue;
    struct stat st;
    std::string p = s_dir + "/" + n;
    if (stat(p.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) continue;
    files.push_back({ n, st.st_mtime });
  }
  closedir(d);
  time_t now = time(nullptr);
  std::vector<LogFile> keep;
  for (auto & f : files) {
    bool dated = f.mtime > 1700000000;                       // (written while the clock was set)
    if (clockSet() && dated && now - f.mtime > (time_t)KEEP_DAYS * 86400) unlink((s_dir + "/" + f.name).c_str());
    else keep.push_back(f);
  }
  if ((int)keep.size() > KEEP_FILES) {                       // too many (a clock that's never set): the oldest go
    std::sort(keep.begin(), keep.end(), [](const LogFile & a, const LogFile & b) { return a.mtime != b.mtime ? a.mtime < b.mtime : a.name < b.name; });
    for (size_t i = 0; i + KEEP_FILES < keep.size(); ++i) unlink((s_dir + "/" + keep[i].name).c_str());
  }
}
static void newFile()
{
  char b[64];
  if (s_part) snprintf(b, sizeof(b), "/%s-%04d-%d.txt", s_who.c_str(), s_run, s_part);
  else snprintf(b, sizeof(b), "/%s-%04d.txt", s_who.c_str(), s_run);
  s_path = s_dir + b;
  s_fileBytes = 0;
}
static void writeOut(const char * b, size_t n)
{
  if (!n) return;
  LogFsGuard fs;
  if (s_fileBytes + n > FILE_MAX) { ++s_part; newFile(); }
  FILE * f = fopen(s_path.c_str(), "a");
  if (!f) return;                                          // (the card is out: these lines are lost)
  fwrite(b, 1, n, f);
  fclose(f);
  s_fileBytes += n;
}
static void writerTask(void *)
{
  const size_t CH = 8192;
  char * out = (char *)heap_caps_malloc(PEND_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  uint32_t lastPurge = millis();
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(250));   // flush often: less lost if it crashes
    if (!out) continue;
    size_t n = 0, dropped = 0;
    if (xSemaphoreTake(lock(), pdMS_TO_TICKS(500)) == pdTRUE) {
      n = s_pendLen; memcpy(out, s_pend, n); s_pendLen = 0;
      dropped = s_dropped; s_dropped = 0;
      xSemaphoreGive(lock());
    }
    for (size_t i = 0; i < n; i += CH) writeOut(out + i, std::min<size_t>(CH, n - i));
    if (dropped) { char b[80]; int k = snprintf(b, sizeof(b), "(log: %u bytes didn't fit and were left out)\n", (unsigned)dropped); writeOut(b, k); }
    if (millis() - lastPurge > 6UL * 3600 * 1000) { lastPurge = millis(); purge(); }
  }
}

// why the chip last restarted, and a crash's details if one was saved (the core dump partition): the reason,
// the task, the registers and the code addresses on its stack (to look up against the firmware's .elf)
static const char * resetText(esp_reset_reason_t r)
{
  switch (r) {
    case ESP_RST_POWERON:   return "power on";
    case ESP_RST_EXT:       return "the reset pin";
    case ESP_RST_SW:        return "a restart by the software";
    case ESP_RST_PANIC:     return "a crash (panic)";
    case ESP_RST_INT_WDT:   return "a crash (interrupt watchdog: something blocked too long)";
    case ESP_RST_TASK_WDT:  return "a crash (task watchdog: something blocked too long)";
    case ESP_RST_WDT:       return "a watchdog";
    case ESP_RST_DEEPSLEEP: return "waking from deep sleep";
    case ESP_RST_BROWNOUT:  return "a brownout (the power dipped)";
    case ESP_RST_SDIO:      return "SDIO";
    default:                return "unknown";
  }
}
static void crashReport()
{
  char b[400];
  int k = snprintf(b, sizeof(b), "--- this start came after %s ---\n", resetText(esp_reset_reason()));
  writeOut(b, k);
  if (esp_core_dump_image_check() != ESP_OK) return;
  esp_core_dump_summary_t * sm = (esp_core_dump_summary_t *)malloc(sizeof(esp_core_dump_summary_t));
  if (sm && esp_core_dump_get_summary(sm) == ESP_OK) {
    char reason[200] = "";
    esp_core_dump_get_panic_reason(reason, sizeof(reason));
    char mine[20] = "";
    esp_app_get_elf_sha256(mine, sizeof(mine));
    k = snprintf(b, sizeof(b), "--- a crash was saved (core dump) ---\n    reason: %s\n    task \"%.16s\"  PC 0x%08lx  RA 0x%08lx  SP 0x%08lx  MCAUSE %lu  MTVAL 0x%08lx\n"
                 "    firmware %.16s (this one is %s)\n    code addresses on its stack:",
                 reason[0] ? reason : "(none given)", sm->exc_task, (unsigned long)sm->exc_pc, (unsigned long)sm->ex_info.ra,
                 (unsigned long)sm->ex_info.sp, (unsigned long)sm->ex_info.mcause, (unsigned long)sm->ex_info.mtval,
                 (const char *)sm->app_elf_sha256, mine);
    writeOut(b, k);
    int found = 0;
    for (uint32_t i = 0; i + 4 <= sm->exc_bt_info.dump_size && i + 4 <= sizeof(sm->exc_bt_info.stackdump) && found < 32; i += 4) {
      uint32_t v;
      memcpy(&v, sm->exc_bt_info.stackdump + i, 4);
      if (v >= 0x40000000 && v < 0x50000000) { k = snprintf(b, sizeof(b), " 0x%08lx", (unsigned long)v); writeOut(b, k); ++found; }
    }
    writeOut("\n", 1);
    esp_core_dump_image_erase();                            // (reported: not again next time)
  } else { const char * m = "--- a crash dump is there but couldn't be read ---\n"; writeOut(m, strlen(m)); }
  free(sm);
}

void logBegin(const char * who, const char * root)
{
  if (s_ready) return;
  snapshot();
  s_who = who;
  s_dir = std::string(root) + "/Logs";
  mkdir(s_dir.c_str(), 0775);
  struct stat st;
  if (stat(s_dir.c_str(), &st) != 0) { Serial0.printf("[log] couldn't make %s\n", s_dir.c_str()); return; }
  strncpy(s_tail.who, who, sizeof(s_tail.who) - 1); s_tail.who[sizeof(s_tail.who) - 1] = 0;
  Preferences p;
  if (p.begin("seriallog", false)) { s_run = p.getInt(who, 0) + 1; p.putInt(who, s_run); p.end(); }
  purge();
  newFile();
  // the start of this file: what it is, and the end of the last run (from RTC memory)
  std::string head = "=== " + s_who + " run " + std::to_string(s_run) + ", ";
  if (clockSet()) { char t[40]; time_t now = time(nullptr); struct tm lt; localtime_r(&now, &lt); strftime(t, sizeof(t), "%Y-%m-%d %H:%M:%S", &lt); head += t; }
  else head += "started before the clock was set (times are seconds since the start)";
  head += " ===\n";
  writeOut(head.data(), head.size());
  crashReport();
  if (s_prev) {
    std::string pre = std::string("--- the end of the last run (") + (s_prev->who[0] && strcmp(s_prev->who, "?") ? s_prev->who : "the program before this start") +
                      "), kept in memory through the restart: ---\n";
    writeOut(pre.data(), pre.size());
    size_t start = (s_prev->pos + TAIL - s_prev->len) % TAIL;
    for (size_t i = 0; i < s_prev->len; ) {
      size_t k = std::min<size_t>(s_prev->len - i, TAIL - (start + i) % TAIL);
      writeOut(s_prev->buf + (start + i) % TAIL, k);
      i += k;
    }
    const char * end = "\n--- (that was the last run; this run starts here) ---\n";
    writeOut(end, strlen(end));
    free(s_prev); s_prev = nullptr;
  }
  s_ready = true;
  esp_log_set_vprintf(idfLog);
  // Internal stack (3.6.68): a flash write on the other core asserts if this
  // core's current task stack is in PSRAM, even though we only write SD.
  xTaskCreatePinnedToCore(writerTask, "seriallog", 4096, nullptr, 1, nullptr, 0);
  Serial.printf("[log] writing %s (kept %d days)\n", s_path.c_str(), KEEP_DAYS);
}
#endif
