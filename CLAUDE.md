# Notes for Claude (and anyone else working on this repo)

## What this is

- **This repo:** the AC9HP fork (wrmichael/Tidy-Pro-Plus) of Charles KD8WKY's
  Tidy Pro Plus (hardwaremack-prog/Tidy-Pro-Plus).
- **Firmware:** ESP32 boards that run **TidyOS Pro** (a desktop OS) and
  **The Shelf** (a media/web server with a touch UI).
  - Boards that run both have a boot menu (**TidyBoot**) to pick between
    them.
- **The owner works only on the Waveshare ESP32-P4 7" board.**
  - It runs TidyOS Pro, The Shelf and the boot menu (dual boot).
- **The fork goes its own way** (owner's decision, 2026-12-25). Merging back
  into Charles's repo is not planned, so don't spend effort on keeping
  changes mergeable or splitting them for cherry-picking.
  `docs/MERGING-UPSTREAM.md` records where the two stood, in case that
  changes.
- **The other boards** (Heltec V3/V4/V4-R8/V4-MMC, Seeed XIAO) still have
  their code in shared files.
  - Keep P4 work in `p4_*` files or behind `#if defined(SHELF_P4)` /
    `#ifdef TIDYOS_P4` so those files still compile.
  - Ask the owner before removing other boards' code.
  - Releases are P4-only. The other boards' firmware in `firmware/` was last
    rebuilt at 3.6.8.
- **User manual:** the P4 manual is `MANUAL.md` at the root. Update it, don't
  write a new one.

## Before you start

- Run `git fetch origin` and bring `main` up to date first.
  - Releases land several times a day as three commits: source, then
    "firmware bins", then "OTA bins".
  - A stale clone cost a whole session once.
- Work on a branch. `p4-fixes` is the current one.
- `upstream` is Charles's repo (for reference only).

## Layout

| Path | What |
|---|---|
| `source/TidyOSPro/` | TidyOS Pro. P4 bits: `p4_board.cpp`, `p4_*`; version is `TIDYOS_VERSION` in `config.h` |
| `source/TidyBoot/` | boot menu |
| `source/ShelfDual/ShelfV4/` | The Shelf (all boards). P4 UI: `p4_touchui.cpp` (big); speaker/player: `p4_speaker.cpp`; ham tools: `p4_ham.cpp`; books/LibriVox: `p4_books.cpp`; web API: `api_files.cpp`, `api_tools.cpp`; version: `FW_VERSION` in `board.h` |
| `source/ShelfDual/ShelfV4/src/` | vendored opus, ft8lib, tjpgd |
| `libraries/` | FabGL, Sqlite3Esp32 (TidyOS Pro) |
| `tools/build-p4.sh` | builds the P4 pieces only: `all\|boot\|tidy\|shelf` |
| `build.sh` | builds every board (`ONLY=p4`, `ONLY="v4 r8"`, …) |
| `tools/package.py` | build output → `firmware/`, manifests, `shelf/ota/` |
| `tools/patch_p4_www.py` | patches The Shelf's prebuilt web app image for the P4 |
| `shelf/ota/shelf-p4-dual-www.bin.gz` | The Shelf's web app (a LittleFS image of gzipped files; **no source in this repo**) |
| `index.html`, `manifest-*.json` | web flasher (GitHub Pages) |

Duplicated files that must stay byte-identical (the build scripts check this):
- `p4_font.h`, `p4_lcd.h`, `p4_es8311.*` and `p4_seriallog.*`.
- They live in `source/TidyBoot`, `source/TidyOSPro` and
  `source/ShelfDual/ShelfV4`.

## Building (P4)

```sh
ARDUINO_CLI=<arduino-cli> ARDUINO_CONFIG=<arduino-cli.yaml> bash tools/build-p4.sh shelf   # or tidy / boot / all
```

- **Toolchain:**
  - arduino-esp32 core **3.3.13**. The P4 needs core 3.x; other boards use
    core 2.x through `build.sh`.
  - Libraries: U8g2, "ESP Async WebServer"@3.3.23 (installed `--no-deps`),
    and ArduinoJson 7.4.2.
  - Machine-specific paths are in `CLAUDE.local.md`.
- **Build time:** one image takes 2–10 minutes. Run builds in the
  background.
- **Outputs:**
  - `build/b-shelfp4/ShelfV4.ino.bin`. The Shelf is close to its 3 MB limit
    (about 97% used).
  - `build/b-p4/TidyOSPro.ino.bin`.
  - `build/b-bootp4/`.
- **Flash offsets (32 MB, `partitions-p4.csv`):** TidyOS Pro `0x110000`,
  The Shelf `0x710000`.

  ```sh
  esptool --chip esp32p4 -p <port> -b 921600 write-flash 0x710000 build/b-shelfp4/ShelfV4.ino.bin
  ```

## Debugging on the board (The Shelf, P4)

- **The serial log is copied to the SD card** at `/Logs/shelf-NNNN.txt` and
  kept for 7 days.
  - `GET /api/log`: the current run, as the first 8 KB plus the last 56 KB.
  - `?prev=1`: the previous run.
  - `?off=N&len=M` (M at most 48 KB): raw bytes. Headers `X-Log-Size` and
    `X-Log-Name` tell you which file you got. Logs are sorted by modification
    time, so check the name.
- **Heap line** every 30 s: `[shelf] heap free … largest block … lowest … dma
  free … psram free … reserve held`.
  - "Internal" RAM is the scarce resource. PSRAM has about 29 MB free.
  - Internal free normally sits around 80–95 KB after boot.
- **Routes under `/api/board/*` need POST.**
- **Find a leaking block:** heap poisoning is on, so blocks start with
  `0xabba1234`.
  1. Resolve pointers stored inside a block with
     `riscv32-esp-elf-objdump -s --start-address=…` on
     `build/b-shelfp4/ShelfV4.ino.elf`.
  2. A pointer into `.flash.rodata` (0x401d…) is often a string literal, such
     as a JSON key. That names the code that leaked the block.
  3. 252-byte blocks starting with the board's IP are lwIP TIME_WAIT
     connections. They free themselves after about 2 minutes.

## Rules learned the hard way

- **Never call `vTaskDelete(nullptr)` inside a task body that has C++
  locals.** The call never returns, so Strings, JsonDocuments and
  HTTPClients are never destroyed. Use the pattern:

  ```cpp
  static void fooTaskRun(void* a) { … }
  static void fooTask(void* a) { fooTaskRun(a); vTaskDelete(nullptr); }
  ```

  Before this was fixed, weather and alert fetches leaked about 1 KB an hour.
- **TLS:** the core allocates mbedTLS memory from internal RAM. The P4 builds
  redirect it to PSRAM with `mbedtls_platform_set_calloc_free` at the very
  start of `setup()`, in The Shelf's `main.cpp` and TidyOS Pro's `core.cpp`.
  Don't remove it.
- **NVS key names** can be at most 15 characters.
- **Google TTS (Read aloud)** uses `translate.googleapis.com/translate_tts`
  with `client=tw-ob`.
  - Text is sent in pieces of at most about 170 characters.
  - `ttsspeed` is ignored. Accents work through `tl=en-GB` / `en-AU` /
    `en-IN`.
  - The speaker playlist plays a finite list of URLs (`spkPlayUrls`) once, in
    order, with no retries or shuffle.
- **The P4 has no H.264 or AVIF decoding.** The web app is patched to send
  JPEG photos and MJPEG video (`tools/patch_p4_www.py`).
- **The Shelf's web pages.** The prebuilt app covers files, uploads, PDFs and
  settings. The firmware serves its own P4 pages:
  - `/radio` and `/read` (`p4_webmedia.cpp`), `/books` (`p4_books.cpp`),
    `/speaker` and `/websdr` (`api_files.cpp`).
  - New page routes must also be added to `ShelfHandler::canHandle` in
    `main.cpp`.
  - The side-menu links come from an `app.js` patch in
    `tools/patch_p4_www.py`. The published image
    `shelf/ota/shelf-p4-dual-www.bin.gz` already has it, and is flashed to
    the `www` partition at `0xE00000`.
  - `mklittlefs` needs forward-slash paths.

## Commits and releases

- Commit or push only when asked. Branch first if you're on `main`.
- A release:
  1. Bump `TIDYOS_VERSION` and/or `FW_VERSION`.
  2. Build.
  3. Run `tools/package.py`.
  4. Commit the source, then the firmware bins, then the OTA bins.
  5. Update `MANUAL.md` when behaviour changes.
