// The Shelf for Heltec V4 (and V3) - board pin map
// Heltec WiFi LoRa 32 V4 (ESP32-S3R2, 2 MB PSRAM), V4-R8 (ESP32-S3R8, 8 MB PSRAM),
// and, built with -DSHELF_V3, the V3 (ESP32-S3FN8: 8 MB flash, no PSRAM).
// Same microSD wiring as Heltec Shelf Lite, so a board wired for that works as-is.
#pragma once

#define FW_VERSION "1.22.55"
// SHELF_DUALBOOT: built for a Tidy Pro Plus dual-boot board (boot menu in the factory slot, The Shelf in the
// "shelf" slot, TidyOS Pro in "tidyos"): github.com/hardwaremack-prog/Tidy-Pro-Plus.
// Every board's own Wi-Fi has the same fixed address you can bookmark: http://10.1.1.250
// (phones and laptops that join get 10.1.1.100 and up).
#define AP_IP           10, 1, 1, 250
#define AP_DHCP_START   10, 1, 1, 100
// SHELF_XIAO: the Seeed XIAO ESP32S3 + Wio-SX1262 kit (ESP32-S3R8: 8 MB flash, 8 MB octal PSRAM).
// It's built as a V3 (8 MB layout, no front-end amplifier, no GNSS) with its own pins below.
#if defined(SHELF_XIAO) && !defined(SHELF_V3)
#define SHELF_V3 1
#endif
// SHELF_P4: the Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (ESP32-P4, 32 MB flash, 32 MB PSRAM), dual boot with
// TidyOS Pro (github.com/hardwaremack-prog/Tidy-Pro-Plus). Built on arduino-esp32 core 3.x. No LoRa radio or
// battery; its 4-bit microSD slot; the screen pages show 7x bigger on its 7" touch screen (p4_lcd.h), and a tap
// works like the PRG button. Wi-Fi is the board's ESP32-C6 (so no ESP-NOW Coms).
#if defined(SHELF_P4)
#define SHELF_NO_RADIO 1
#define SHELF_MMC 1
#ifdef __cplusplus
#include "p4_seriallog.h"     // the serial port also goes into /Logs on the SD card (kept 7 days)
#endif
#endif
// SHELF_ESP32: a plain ESP32 dev board (NodeMCU-32S / ESP32-DevKitC, ESP32-D0WD, 4 MB flash):
// no LoRa radio, no battery, and a screen only if you add one (SSD1306 on GPIO 21/22).
#if defined(SHELF_P4)
#define BOARD_NAME  "Waveshare ESP32-P4 7in"
#define BOARD_SHORT "P4"
#define HOST_PREFIX "shelf-p4-"
#define COMS_LOG_KEEP 300     // 32 MB of PSRAM
#define COMS_RCPT_KEEP 2000
#elif defined(SHELF_ESP32)
#define SHELF_NO_RADIO 1
#define BOARD_NAME  "ESP32"
#define BOARD_SHORT "ESP32"
#define HOST_PREFIX "shelf-esp32-"
#define COMS_LOG_KEEP 60      // no PSRAM: a short Coms log in RAM
#define COMS_RCPT_KEEP 300
// No screen, so it starts on its own Wi-Fi at a fixed address you can bookmark:
// named after the board (shelf-esp32-xxxx), password theshelf, http://10.1.1.250 (home Wi-Fi can still be set in settings)
#define DEFAULT_MODE    "hotspot"
#elif defined(SHELF_XIAO)
#define BOARD_NAME  "XIAO ESP32S3"
#define BOARD_SHORT "XIAO"
#define HOST_PREFIX "shelf-xiao-"
#define COMS_LOG_KEEP 300     // 8 MB of PSRAM: as much as a V4
#define COMS_RCPT_KEEP 2000
// No built-in screen: until one is added it starts on its own Wi-Fi (named after the board,
// password theshelf) at http://10.1.1.250, like the plain ESP32 (home Wi-Fi can be set in settings)
#define DEFAULT_MODE    "hotspot"
#elif defined(SHELF_V3)
#define BOARD_NAME  "Heltec V3"
#define BOARD_SHORT "V3"
#define HOST_PREFIX "shelf-v3-"
#define COMS_LOG_KEEP 150     // no PSRAM: keep less of the Coms log in RAM
#define COMS_RCPT_KEEP 600
#elif defined(SHELF_MMC)
#define BOARD_NAME  "Heltec V4 MMC"
#define BOARD_SHORT "V4"      // same radio and mesh as any V4
#define HOST_PREFIX "shelf-v4mmc-"
#define COMS_LOG_KEEP 300
#define COMS_RCPT_KEEP 2000
#else
#define BOARD_NAME  "Heltec V4"
#define BOARD_SHORT "V4"
#define HOST_PREFIX "shelf-v4-"
#define COMS_LOG_KEEP 300
#define COMS_RCPT_KEEP 2000
#endif
#ifndef DEFAULT_MODE
#define DEFAULT_MODE    ""        // first boot: the setup page
#endif

#if defined(SHELF_P4)
// --- Waveshare ESP32-P4-WIFI6-Touch-LCD-7B: the "OLED" is a picture in memory shown on the 7" panel
#define OLED_SDA   7      // (the board's I2C: touch screen + audio codec; nothing is sent to an OLED)
#define OLED_SCL   8
#define OLED_RST   255
#define OLED_ADDR  0x3C
#define PIN_BUTTON 35     // BOOT button (a tap on the screen does the same)
#define PIN_VEXT   255
#define PIN_VEXT_R8 255
#define PIN_VBAT   255
#define PIN_ADC_CTRL 255
#define SD_MMC_CLK 43     // the board's microSD slot: 4-bit SD/MMC on the P4's fixed pins
#define SD_MMC_CMD 44
#define SD_MMC_D0  39
#define SD_MMC_D1  40
#define SD_MMC_D2  41
#define SD_MMC_D3  42
#define SD_PINS  "the board's microSD slot (4-bit SD/MMC)"
#elif defined(SHELF_XIAO)
// --- Seeed XIAO ESP32S3 + Wio-SX1262
// An optional 4-pin SSD1306 128x64 screen on D4 / D5 (no reset pin, no Vext switch)
#define OLED_SDA   5      // D4
#define OLED_SCL   6      // D5
#define OLED_RST   255    // U8X8_PIN_NONE
#define OLED_ADDR  0x3C
#define PIN_BUTTON 21     // the Wio-SX1262's user button (it also lights the XIAO's orange LED)
#define PIN_VEXT   255    // none of these exist here; the code that uses them never runs on this board
#define PIN_VEXT_R8 255
#define PIN_VBAT   255
#define PIN_ADC_CTRL 255
// microSD module: shares the LoRa radio's SPI bus (D8 CLK, D9 MISO, D10 MOSI), its own chip select on D7
#define SD_CS    44       // D7
#define SD_SCK   7        // D8
#define SD_MISO  8        // D9
#define SD_MOSI  9        // D10
#define SD_PINS  "CS D7 (44), CLK D8 (7), MISO D9 (8), MOSI D10 (9), shared with the radio"
#define SD_SHARES_LORA_SPI 1
// the Wio-SX1262, on the board-to-board connector (as Meshtastic's seeed_xiao_s3 variant)
#define XIAO_LORA_NSS  41
#define XIAO_LORA_RST  42
#define XIAO_LORA_BUSY 40
#define XIAO_LORA_DIO1 39
#define XIAO_LORA_RXEN 38  // RF switch: high to receive (DIO2 switches it for sending)
#elif defined(SHELF_ESP32)
// --- ESP32 dev board: an optional SSD1306 128x64 screen on the usual I2C pins (no reset pin)
#define OLED_SDA   21
#define OLED_SCL   22
#define OLED_RST   255    // U8X8_PIN_NONE
#define OLED_ADDR  0x3C
#define OLED_INLINE_SDA 27   // a screen plugged straight onto 27 · 14 · 12 · GND (turned around): tried
#define OLED_INLINE_SCL 14   // if there's none on 21/22, with its power from GPIO 12
#define OLED_INLINE_VCC 12
#define PIN_BUTTON 0      // BOOT button
#define PIN_VEXT   255    // none of these exist here; the code that uses them never runs on this board
#define PIN_VEXT_R8 255
#define PIN_VBAT   255
#define PIN_ADC_CTRL 255
// microSD module on the ESP32's VSPI pins
#define SD_CS    5
#define SD_MOSI  23
#define SD_SCK   18
#define SD_MISO  19
#define SD_MOSI_INLINE 5     // in-line wiring (module plugged onto GND·19·18·5·17): tried if the above finds no card
#define SD_CS_INLINE   17
#define SD_PINS  "CS 5, MOSI 23, CLK 18, MISO 19"
#else
// --- Built in to the board ---
#define OLED_SDA   17
#define OLED_SCL   18
#define OLED_RST   21
#define OLED_ADDR  0x3C
#define PIN_BUTTON 0      // PRG button
#define PIN_VEXT   36     // LOW = OLED/Ve power on (V4 / ESP32-S3R2)
#define PIN_VEXT_R8 40    // Vext moved here on the V4-R8; GPIO36 belongs to its PSRAM
#define PIN_VBAT   1      // battery voltage (390k/100k divider)
#define PIN_ADC_CTRL 37   // connects the divider: HIGH on the V4; on the V3 it depends on the revision

// --- microSD module, on its own SPI bus.
// Standard V4 and V3: the "inline" layout (same as Heltec V4 MP3 + BT v2.0.1+). CS 42, MOSI 41,
// CLK 40, MISO 39 are four neighbouring J3 pins in the module's own order, so it can plug
// straight into the header. On the V4 they're shared with the GNSS connector: leave that empty.
// V4-R8: GPIO 40 switches its screen power, so it keeps the older layout (CS 4, MISO 6, CLK 47, MOSI 48).
#if defined(SHELF_MMC)
// Heltec V4 MMC (V4.3, ESP32-S3R2): a 4-bit SDIO card reader (3.3V GND D0 CMD CLK D3 D2 D1 CD)
// on the ESP32-S3's SD/MMC host, about three times as fast as SPI. Laid face down on J3,
// D2 D3 CLK CMD D0 drop straight into GPIO 38 39 40 41 42. Its 3.3V, GND, D1 and CD pins
// would land on GPIO 46, 45, 1 and 2 (boot straps, battery sense, LoRa front end), so they're
// snipped: 3.3V and GND go to the 3V3 and GND holes, D1 goes to GPIO 4, CD isn't used.
// GPIO 38-42 are the GNSS connector's pins: no GPS on this build.
#define SD_MMC_CLK 40
#define SD_MMC_CMD 41
#define SD_MMC_D0  42
#define SD_MMC_D1  4
#define SD_MMC_D2  38
#define SD_MMC_D3  39
#define SD_PINS  "SD/MMC 4-bit: CLK 40, CMD 41, D0 42, D1 4, D2 38, D3 39"
#elif defined(CONFIG_SPIRAM_MODE_OCT) && CONFIG_SPIRAM_MODE_OCT
#define SD_CS    4
#define SD_MISO  6
#define SD_SCK   47
#define SD_MOSI  48
#define SD_PINS  "CS 4, MISO 6, CLK 47, MOSI 48"
#else
#define SD_CS    42
#define SD_MOSI  41
#define SD_SCK   40
#define SD_MISO  39
#define SD_PINS  "CS 42, MOSI 41, CLK 40, MISO 39"
// Also looked for (if there's no card on the pins above): six wires to CS 4, MISO 6, CLK 47,
// MOSI 48, the R8's layout, which leaves the V4's GNSS connector free for the GPS kit.
#define SD_ALT_CS   4
#define SD_ALT_MISO 6
#define SD_ALT_SCK  47
#define SD_ALT_MOSI 48
#if !defined(SHELF_V3)
// The V4's GNSS connector (Heltec's L76K GPS kit), as in Meshtastic's heltec_v4 variant
#define HAS_GNSS     1
#define GNSS_RX      38   // data from the GPS
#define GNSS_TX      39   // data to the GPS
#define GNSS_EN      34   // LOW = GPS powered
#define GNSS_STANDBY 40   // HIGH = awake
#define GNSS_PPS     41
#define GNSS_RESET   42   // LOW resets it
#endif
#endif
#endif   // SHELF_XIAO / SHELF_ESP32

// ---- core 3.x / ESP-IDF 5 (the ESP32-P4) next to core 2.0.17 (the S3 boards)
#ifdef __cplusplus
#include "esp_idf_version.h"
#if ESP_IDF_VERSION_MAJOR >= 5
  #define SHELF_IDF5 1
  // mbedTLS 3 has only the _ext form of PBKDF2 (the md context argument is gone)
  #define mbedtls_pkcs5_pbkdf2_hmac(ctx, pw, pwlen, salt, saltlen, iter, keylen, out) \
          mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, pw, pwlen, salt, saltlen, iter, keylen, out)
#endif
#if defined(SHELF_P4)
  #define gpio_deep_sleep_hold_en()  ((void)0)   // (the P4 keeps held pins held through deep sleep by itself)
  #define gpio_deep_sleep_hold_dis() ((void)0)
#endif
#endif
