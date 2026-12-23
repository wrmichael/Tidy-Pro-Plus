#!/usr/bin/env bash
# TidyOS Pro - builds everything for the Heltec V3, V4, V4-R8 and the Seeed XIAO ESP32S3, and packages it for the web flasher.
# The V3 (8 MB flash, no PSRAM) and the XIAO (8 MB flash, 8 MB PSRAM) get TidyOS Pro only (no Shelf), with
# source/TidyOSPro/partitions-v3.csv (XIAO: partitions-xiao.csv, a bigger app slot). The XIAO build (-DTIDYOS_XIAO)
# adds a VGA monitor output (vga_s3.cpp) and Bluetooth keyboard + mouse.
# ONLY=v3 (or "v4 r8") builds just those boards. SKIP_SHELF=1 reuses The Shelf from the images already in firmware/.
#
#   TidyOSPro   TidyOS Pro itself                    -> the "tidyos" app slot
#   TidyBoot    the boot menu (and update installer)  -> the "menu" (factory) slot
#   ShelfDual   The Shelf, built for dual boot        -> the "shelf" app slot (+ its web app in "www")
#               (and for the Heltec V4 MMC, a V4 with a 4-bit SD/MMC card reader: -DSHELF_MMC, board id v4-mmc)
#
# Needs: arduino-cli, esp32 core 2.0.17 (FabGL doesn't build on 3.x), and the libraries:
#   libraries/FabGL      FabGL 1.0.9 with TidyOS's patches and the ESP32-S3 port (in this repo)
#   libraries/Sqlite3Esp32  siara-cc/esp32_arduino_sqlite3_lib 2.5 (Apache-2.0; SQLite itself is public domain), P4 only:
#                        Builder's Db... functions. Patched for IDF 5 (esp_spi_flash.h)
#   RadioLib 7.1.2, U8g2, NimBLE-Arduino 1.4.3, ESPAsyncWebServer 3.3.23 + ArduinoJson 7 (for The Shelf)
#   source/ShelfDual/libraries (The Shelf's own SD + AsyncTCP)
# The Shelf's web app image comes ready-made from The Shelf's installer site (SHELF_WWW=... to override).
#
# Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (ONLY=p4, or P4=1 to add it to a full build): the ESP32-P4 is only in
# arduino-esp32 core 3.x (3.3.13 used), so it builds from its own sketchbook, P4_USER_DIR (default ~/Arduino-p4),
# with that core in $P4_USER_DIR/hardware/espressif/esp32, and U8g2, ESPAsyncWebServer 3.3.23 and ArduinoJson 7 in
# its libraries (for the boot menu and The Shelf). Dual boot like the V4 (The Shelf built with -DSHELF_P4), every app
# on, source/TidyOSPro/partitions-p4.csv (32 MB flash). The songs for its Speaker app: tools/midi2h.py.
set -euo pipefail
cd "$(dirname "$0")"
VER=$(sed -n 's/^#define TIDYOS_VERSION "\(.*\)"/\1/p' source/TidyOSPro/config.h)
B=${BUILD:-build}; mkdir -p "$B"
CORE="$HOME/Arduino/hardware/espressif/esp32"
TP=()
if [ -d "$CORE/tools/xtensa-esp32s3-elf" ]; then      # core installed by hand rather than Boards Manager
  TP=(--build-property "runtime.tools.esptool_py.path=$CORE/tools/esptool"
      --build-property "runtime.tools.xtensa-esp32s3-elf-gcc.path=$CORE/tools/xtensa-esp32s3-elf"
      --build-property "runtime.tools.xtensa-esp32-elf-gcc.path=$CORE/tools/xtensa-esp32-elf")
  command -v ctags >/dev/null && TP+=(--build-property "runtime.tools.ctags.path=$(dirname "$(command -v ctags)")")
fi
# Each sketch keeps its own copy of these shared P4 files (arduino-cli builds a sketch from its own folder): make sure
# the copies haven't drifted apart before building anything with them
for f in TidyBoot/p4_font.h TidyBoot/p4_lcd.h TidyOSPro/p4_es8311.c TidyOSPro/p4_es8311.h TidyOSPro/p4_es8311_reg.h \
         TidyOSPro/p4_seriallog.cpp TidyOSPro/p4_seriallog.h; do
  cmp -s "source/$f" "source/ShelfDual/ShelfV4/$(basename "$f")" || { echo "source/$f and source/ShelfDual/ShelfV4/$(basename "$f") differ: copy the newer one over the other"; exit 1; }
done
cp source/TidyOSPro/partitions.csv source/TidyBoot/partitions.csv
cp source/TidyOSPro/partitions.csv source/ShelfDual/ShelfV4/partitions.csv

TARGETS="${ONLY:-v4 r8 v3 xiao${P4:+ p4}}"
for v in $TARGETS; do
  if [ $v = p4 ]; then                       # ESP32-P4 7" touch board: core 3.x from its own sketchbook
    P4U="${P4_USER_DIR:-$HOME/Arduino-p4}"
    rm -rf "$B/src-p4"; mkdir -p "$B/src-p4"; cp -a source/TidyOSPro source/TidyBoot "$B/src-p4/"
    cp source/TidyOSPro/partitions-p4.csv "$B/src-p4/TidyOSPro/partitions.csv"
    cp source/TidyOSPro/partitions-p4.csv "$B/src-p4/TidyBoot/partitions.csv"
    F="espressif:esp32:esp32p4:ChipVariant=postv3,PSRAM=enabled,FlashSize=32M,FlashMode=qio,USBMode=hwcdc,CDCOnBoot=default,PartitionScheme=custom"
    PT=(--build-property "runtime.tools.esptool_py.path=$P4U/hardware/espressif/esp32/tools/esptool" --build-property "runtime.tools.riscv32-esp-elf-gcc.path=$P4U/hardware/espressif/esp32/tools/riscv32-esp-elf" --build-property "runtime.tools.esp32p4-libs.path=$P4U/hardware/espressif/esp32/tools/esp32-arduino-libs/esp32p4" --build-property "runtime.tools.esp-rv32.path=$P4U/hardware/espressif/esp32/tools/riscv32-esp-elf"); command -v ctags >/dev/null && PT=(--build-property "runtime.tools.ctags.path=$(dirname "$(command -v ctags)")")
    ARDUINO_DIRECTORIES_USER="$P4U" arduino-cli compile "${PT[@]}" --fqbn "$F" --library "$PWD/libraries/FabGL" --library "$PWD/libraries/Sqlite3Esp32" \
      --build-property "compiler.cpp.extra_flags=-DTIDYOS_HTML5 -DTIDYOS_P4 -DTIDY_ALL_APPS=1" \
      --build-property "compiler.c.elf.extra_flags=-Wl,--wrap=ff_disk_read -Wl,--wrap=ff_disk_write" \
      --build-property "upload.maximum_size=6291456" --build-path "$B/b-p4" "$B/src-p4/TidyOSPro"
    ARDUINO_DIRECTORIES_USER="$P4U" arduino-cli compile "${PT[@]}" --fqbn "$F" --build-property "compiler.cpp.extra_flags=-DTIDYOS_P4" \
      --build-property "upload.maximum_size=1048576" --build-path "$B/b-bootp4" "$B/src-p4/TidyBoot"
    [ -n "${SKIP_SHELF:-}" ] && continue
    # The Shelf for the P4 (-DSHELF_P4): its screen pages on the 7" panel, the board's microSD slot, no radio
    rm -rf "$B/src-shelfp4"; mkdir -p "$B/src-shelfp4"; cp -a source/ShelfDual/ShelfV4 "$B/src-shelfp4/"
    cp source/TidyOSPro/partitions-p4.csv "$B/src-shelfp4/ShelfV4/partitions.csv"
    ARDUINO_DIRECTORIES_USER="$P4U" arduino-cli compile "${PT[@]}" --fqbn "$F" --library "$PWD/source/ShelfDual/libraries/AsyncTCP" \
      --build-property "compiler.cpp.extra_flags=-DCONFIG_ASYNC_TCP_RUNNING_CORE=0 -DCONFIG_ASYNC_TCP_STACK_SIZE=16384 -DCONFIG_ASYNC_TCP_QUEUE_SIZE=64 -DSHELF_DUALBOOT -DSHELF_P4 -DHAVE_CONFIG_H -DFIXED_POINT=1 -DOPUS_BUILD -DUSE_ALLOCA -DDISABLE_FLOAT_API" \
    --build-property "compiler.c.extra_flags=-DSHELF_P4 -DHAVE_CONFIG_H -DFIXED_POINT=1 -DOPUS_BUILD -DUSE_ALLOCA -DDISABLE_FLOAT_API" \
      --build-property "upload.maximum_size=3145728" --build-path "$B/b-shelfp4" "$B/src-shelfp4/ShelfV4"
    continue
  fi
  psram=enabled; sfx=""; flash=16M; xf=""; SK=source/TidyOSPro; BK=source/TidyBoot; usb="USBMode=hwcdc,CDCOnBoot=cdc"; maxapp=3145728
  [ $v = r8 ] && psram=opi && sfx=r8
  if [ $v = v3 ]; then                       # Heltec V3: 8 MB flash, no PSRAM, its own partition table
    # its USB-C goes through a CP2102 to UART0 (GPIO 43/44), not to the S3's own USB: Serial must be UART0,
    # or the console, Files over USB and the flasher's board checks hear nothing
    psram=disabled; sfx=v3; flash=8M; xf="-DTIDYOS_V3"; usb="USBMode=hwcdc,CDCOnBoot=default"
    rm -rf "$B/src-v3"; mkdir -p "$B/src-v3"; cp -a source/TidyOSPro source/TidyBoot "$B/src-v3/"
    cp source/TidyOSPro/partitions-v3.csv "$B/src-v3/TidyOSPro/partitions.csv"
    cp source/TidyOSPro/partitions-v3.csv "$B/src-v3/TidyBoot/partitions.csv"
    SK="$B/src-v3/TidyOSPro"; BK="$B/src-v3/TidyBoot"
  fi
  if [ $v = xiao ]; then                     # Seeed XIAO ESP32S3 + Wio-SX1262: 8 MB flash, 8 MB octal PSRAM, native USB,
    psram=opi; sfx=xiao; flash=8M; xf="-DTIDYOS_XIAO"; maxapp=3670016   # partitions-xiao.csv: a 3.5 MB TidyOS Pro slot
    rm -rf "$B/src-xiao"; mkdir -p "$B/src-xiao"; cp -a source/TidyOSPro source/TidyBoot "$B/src-xiao/"
    cp source/TidyOSPro/partitions-xiao.csv "$B/src-xiao/TidyOSPro/partitions.csv"
    cp source/TidyOSPro/partitions-xiao.csv "$B/src-xiao/TidyBoot/partitions.csv"
    SK="$B/src-xiao/TidyOSPro"; BK="$B/src-xiao/TidyBoot"
  fi
  F="espressif:esp32:esp32s3:FlashSize=$flash,FlashMode=qio,PSRAM=$psram,$usb,CPUFreq=240"
  XL=(); [ $v = xiao ] && XL=(--library "$PWD/libraries/Sqlite3Esp32")   # Builder's SQLite (the XIAO has the room)
  # (TidyOS Pro uses The Shelf's SD library too: it waits up to 2.5 s for a card busy tidying up inside, where the
  # stock one gave up after 0.5 s and the write failed - uploads failed part way with error 5)
  arduino-cli compile --fqbn "$F" ${TP[@]+"${TP[@]}"} ${XL[@]+"${XL[@]}"} --library "$PWD/libraries/FabGL" --library "$PWD/source/ShelfDual/libraries/SD" \
    --build-property "compiler.cpp.extra_flags=-DTIDYOS_HTML5 -mtext-section-literals $xf" \
    --build-property "compiler.c.elf.extra_flags=-Wl,--wrap=ff_disk_read -Wl,--wrap=ff_disk_write -Wl,--wrap=esp_panic_handler" \
    --build-property "upload.maximum_size=$maxapp" --build-path "$B/b-s3$sfx" "$SK"
  # the full build: every TidyOS-ESP32 app as well (the flasher picks which ones show). apps.cpp is big enough that
  # its literal pools end up out of l32r reach: -mtext-section-literals keeps each function's constants beside it
  arduino-cli compile --fqbn "$F" ${TP[@]+"${TP[@]}"} ${XL[@]+"${XL[@]}"} --library "$PWD/libraries/FabGL" --library "$PWD/source/ShelfDual/libraries/SD" \
    --build-property "compiler.cpp.extra_flags=-DTIDYOS_HTML5 -DTIDY_ALL_APPS=1 -mtext-section-literals $xf" \
    --build-property "compiler.c.elf.extra_flags=-Wl,--wrap=ff_disk_read -Wl,--wrap=ff_disk_write -Wl,--wrap=esp_panic_handler" \
    --build-property "upload.maximum_size=$maxapp" --build-path "$B/b-s3${sfx}full" "$SK"
  arduino-cli compile --fqbn "$F" ${TP[@]+"${TP[@]}"} --build-property "compiler.cpp.extra_flags=$xf" --build-property "upload.maximum_size=458752" --build-path "$B/b-boot$sfx" "$BK"
  [ $v = v3 ] && continue                    # no Shelf on the V3
  [ $v = xiao ] && continue                  # ...or on the XIAO (8 MB too)
  [ -n "${SKIP_SHELF:-}" ] && continue
  arduino-cli compile --fqbn "$F" ${TP[@]+"${TP[@]}"} \
    --build-property "compiler.cpp.extra_flags=-DCONFIG_ASYNC_TCP_RUNNING_CORE=0 -DCONFIG_ASYNC_TCP_STACK_SIZE=16384 -DCONFIG_ASYNC_TCP_QUEUE_SIZE=256 -DSHELF_DUALBOOT" \
    --build-property "compiler.c.elf.extra_flags=-Wl,--wrap=esp_panic_handler" \
    --build-property "upload.maximum_size=2097152" --library "$PWD/source/ShelfDual/libraries/SD" --library "$PWD/source/ShelfDual/libraries/AsyncTCP" \
    --build-path "$B/b-shelf$sfx" source/ShelfDual/ShelfV4
  [ $v = v4 ] || continue
  # Heltec V4 MMC: the same board with a 4-bit SD/MMC card reader (The Shelf's -DSHELF_MMC build). TidyOS Pro and
  # the boot menu are the V4's own (they find the card on its 4-bit pins); The Shelf gets its fast network library
  # (source/ShelfDual/fastnet), put into the core for this one build and then put back.
  SDKDIR="$CORE/tools/sdk/esp32s3"
  [ -d "$SDKDIR" ] || SDKDIR="$(ls -d "$HOME"/.arduino15/packages/esp32/hardware/esp32/2.0.17/tools/sdk/esp32s3 2>/dev/null | head -1)"
  cp "$SDKDIR/lib/liblwip.a" "$B/liblwip.stock.a"; cp "$SDKDIR/qio_qspi/include/sdkconfig.h" "$B/sdkconfig.stock.h"
  trap 'cp "$B/liblwip.stock.a" "$SDKDIR/lib/liblwip.a"; cp "$B/sdkconfig.stock.h" "$SDKDIR/qio_qspi/include/sdkconfig.h"' EXIT
  cp source/ShelfDual/fastnet/liblwip.a "$SDKDIR/lib/liblwip.a"; cp source/ShelfDual/fastnet/sdkconfig.h "$SDKDIR/qio_qspi/include/sdkconfig.h"
  arduino-cli compile --clean --fqbn "$F" ${TP[@]+"${TP[@]}"} \
    --build-property "compiler.cpp.extra_flags=-DCONFIG_ASYNC_TCP_RUNNING_CORE=0 -DCONFIG_ASYNC_TCP_STACK_SIZE=16384 -DCONFIG_ASYNC_TCP_QUEUE_SIZE=256 -DSHELF_DUALBOOT -DSHELF_MMC" \
    --build-property "compiler.c.elf.extra_flags=-Wl,--wrap=esp_panic_handler -Wl,--wrap=sdmmc_read_sectors -Wl,--wrap=sdmmc_write_sectors" \
    --build-property "upload.maximum_size=2097152" --library "$PWD/source/ShelfDual/libraries/SD" --library "$PWD/source/ShelfDual/libraries/AsyncTCP" \
    --build-path "$B/b-shelfmmc" source/ShelfDual/ShelfV4
  cp "$B/liblwip.stock.a" "$SDKDIR/lib/liblwip.a"; cp "$B/sdkconfig.stock.h" "$SDKDIR/qio_qspi/include/sdkconfig.h"; trap - EXIT
done
rm -f source/TidyBoot/partitions.csv source/ShelfDual/ShelfV4/partitions.csv
# The Shelf's web app (LittleFS image), as published by The Shelf's installer site
S=https://hardwaremack-prog.github.io/The-Shelf-Heltec-V4900mhzMesh/ota
[ -f "$B/shelf-v4-www.bin.gz" ]    || curl -fsSL -o "$B/shelf-v4-www.bin.gz"    "${SHELF_WWW:-$S/shelf-v4-www.bin.gz}"
[ -f "$B/shelf-v4-r8-www.bin.gz" ] || curl -fsSL -o "$B/shelf-v4-r8-www.bin.gz" "${SHELF_WWW_R8:-$S/shelf-v4-r8-www.bin.gz}"
[ -f "$B/shelf-v4-mmc-www.bin.gz" ] || curl -fsSL -o "$B/shelf-v4-mmc-www.bin.gz" "${SHELF_WWW_MMC:-$S/shelf-v4-mmc-www.bin.gz}"
python3 tools/package.py "$VER" "$B" "$B/shelf-v4-www.bin.gz" "$B/shelf-v4-r8-www.bin.gz" "$B/shelf-v4-mmc-www.bin.gz"
python3 tools/parts.py
ls -la firmware
