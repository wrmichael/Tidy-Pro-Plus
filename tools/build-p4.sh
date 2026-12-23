#!/usr/bin/env bash
# Build just the ESP32-P4 pieces (TidyOS Pro, the boot menu, The Shelf), the same way build.sh's ONLY=p4 does,
# but with arduino-esp32 core 3.3.13 installed by arduino-cli's board manager (no hand-installed core needed).
# Works on Windows (Git Bash), Linux and macOS.
#
#   tools/build-p4.sh [all|tidy|boot|shelf]     (default all)
#
#   ARDUINO_CLI     the arduino-cli to use               (default: arduino-cli on PATH)
#   ARDUINO_CONFIG  an arduino-cli.yaml to use with it   (optional: keeps this core apart from other installs)
#   BUILD           where the build goes                 (default build)
#   JOBS            parallel compile jobs                 (default 0 = every core)
#
# Needs in that arduino-cli: esp32:esp32@3.3.13, and the libraries U8g2, "ESP Async WebServer"@3.3.23 (--no-deps:
# The Shelf brings its own AsyncTCP) and ArduinoJson 7. Then tools/package.py packages the images as usual.
set -euo pipefail
cd "$(dirname "$0")/.."
CLI=(${ARDUINO_CLI:-arduino-cli}); [ -n "${ARDUINO_CONFIG:-}" ] && CLI+=(--config-file "$ARDUINO_CONFIG")
B=${BUILD:-build}; J=${JOBS:-0}; WHAT=${1:-all}
F="esp32:esp32:esp32p4:ChipVariant=postv3,PSRAM=enabled,FlashSize=32M,FlashMode=qio,USBMode=hwcdc,CDCOnBoot=default,PartitionScheme=custom"
mkdir -p "$B"
for f in TidyBoot/p4_font.h TidyBoot/p4_lcd.h TidyOSPro/p4_es8311.c TidyOSPro/p4_es8311.h TidyOSPro/p4_es8311_reg.h \
         TidyOSPro/p4_seriallog.cpp TidyOSPro/p4_seriallog.h; do
  cmp -s "source/$f" "source/ShelfDual/ShelfV4/$(basename "$f")" || { echo "source/$f and source/ShelfDual/ShelfV4/$(basename "$f") differ: copy the newer one over the other"; exit 1; }
done
if [ "$WHAT" = all ] || [ "$WHAT" = tidy ] || [ "$WHAT" = boot ]; then
  rm -rf "$B/src-p4"; mkdir -p "$B/src-p4"; cp -a source/TidyOSPro source/TidyBoot "$B/src-p4/"
  cp source/TidyOSPro/partitions-p4.csv "$B/src-p4/TidyOSPro/partitions.csv"
  cp source/TidyOSPro/partitions-p4.csv "$B/src-p4/TidyBoot/partitions.csv"
fi
if [ "$WHAT" = all ] || [ "$WHAT" = boot ]; then
  echo "== boot menu (TidyBoot)"
  "${CLI[@]}" compile -j "$J" --fqbn "$F" --build-property "compiler.cpp.extra_flags=-DTIDYOS_P4" \
    --build-property "upload.maximum_size=1048576" --build-path "$B/b-bootp4" "$B/src-p4/TidyBoot"
fi
if [ "$WHAT" = all ] || [ "$WHAT" = tidy ]; then
  echo "== TidyOS Pro"
  "${CLI[@]}" compile -j "$J" --fqbn "$F" --library "$PWD/libraries/FabGL" --library "$PWD/libraries/Sqlite3Esp32" \
    --build-property "compiler.cpp.extra_flags=-DTIDYOS_HTML5 -DTIDYOS_P4 -DTIDY_ALL_APPS=1" \
    --build-property "compiler.c.elf.extra_flags=-Wl,--wrap=ff_disk_read -Wl,--wrap=ff_disk_write" \
    --build-property "upload.maximum_size=6291456" --build-path "$B/b-p4" "$B/src-p4/TidyOSPro"
fi
if [ "$WHAT" = all ] || [ "$WHAT" = shelf ]; then
  echo "== The Shelf (-DSHELF_P4)"
  rm -rf "$B/src-shelfp4"; mkdir -p "$B/src-shelfp4"; cp -a source/ShelfDual/ShelfV4 "$B/src-shelfp4/"
  cp source/TidyOSPro/partitions-p4.csv "$B/src-shelfp4/ShelfV4/partitions.csv"
  "${CLI[@]}" compile -j "$J" --fqbn "$F" --library "$PWD/source/ShelfDual/libraries/AsyncTCP" \
    --build-property "compiler.cpp.extra_flags=-DCONFIG_ASYNC_TCP_RUNNING_CORE=0 -DCONFIG_ASYNC_TCP_STACK_SIZE=16384 -DCONFIG_ASYNC_TCP_QUEUE_SIZE=64 -DSHELF_DUALBOOT -DSHELF_P4 -DHAVE_CONFIG_H -DFIXED_POINT=1 -DOPUS_BUILD -DUSE_ALLOCA -DDISABLE_FLOAT_API" \
    --build-property "compiler.c.extra_flags=-DSHELF_P4 -DHAVE_CONFIG_H -DFIXED_POINT=1 -DOPUS_BUILD -DUSE_ALLOCA -DDISABLE_FLOAT_API" \
    --build-property "upload.maximum_size=3145728" --build-path "$B/b-shelfp4" "$B/src-shelfp4/ShelfV4"
fi
echo "done: $B/b-bootp4, $B/b-p4, $B/b-shelfp4"
