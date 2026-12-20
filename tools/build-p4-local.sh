#!/usr/bin/env bash
# Build P4 pieces mirroring repo/build.sh ONLY=p4, with manual-sketchbook tool paths.
set -euo pipefail
cd ~/workspace/your_files/tidy-pro-plus-new/repo
export PATH=$HOME/.local/bin:$PATH
B=${BUILD:-build}
P4U=$HOME/Arduino-p4
DST=$P4U/hardware/espressif/esp32/tools
TP=(--build-property "runtime.tools.esptool_py.path=$DST/esptool"
    --build-property "runtime.tools.riscv32-esp-elf-gcc.path=$DST/riscv32-esp-elf"
    --build-property "runtime.tools.riscv32-esp-elf-gdb.path=$DST/riscv32-esp-elf-gdb"
    --build-property "runtime.tools.mklittlefs.path=$DST/mklittlefs"
    --build-property "runtime.tools.mkspiffs.path=$DST/mkspiffs"
    --build-property "runtime.tools.ctags.path=$HOME/.arduino15/packages/builtin/tools/ctags/5.8-arduino12" --build-property "runtime.tools.esp32p4-libs.path=$DST/esp32-arduino-libs/esp32p4" --build-property "runtime.tools.esp32p4_es-libs.path=$DST/esp32-arduino-libs/esp32p4" --build-property "runtime.tools.esp-rv32.path=$DST/riscv32-esp-elf")
F="espressif:esp32:esp32p4:ChipVariant=postv3,PSRAM=enabled,FlashSize=32M,FlashMode=qio,USBMode=hwcdc,CDCOnBoot=default,PartitionScheme=custom"
mkdir -p "$B"
if [ "${1:-all}" = shelf ] || [ "${1:-all}" = all ]; then
  rm -rf "$B/src-shelfp4"; mkdir -p "$B/src-shelfp4"; cp -a source/ShelfDual/ShelfV4 "$B/src-shelfp4/"
  cp source/TidyOSPro/partitions-p4.csv "$B/src-shelfp4/ShelfV4/partitions.csv"
  ARDUINO_DIRECTORIES_USER="$P4U" arduino-cli compile -j 0 "${TP[@]}" --fqbn "$F" --library "$PWD/source/ShelfDual/libraries/AsyncTCP" \
    --build-property "compiler.cpp.extra_flags=-DCONFIG_ASYNC_TCP_RUNNING_CORE=0 -DCONFIG_ASYNC_TCP_STACK_SIZE=16384 -DCONFIG_ASYNC_TCP_QUEUE_SIZE=256 -DSHELF_DUALBOOT -DSHELF_P4 -DHAVE_CONFIG_H -DFIXED_POINT=1 -DOPUS_BUILD -DUSE_ALLOCA -DDISABLE_FLOAT_API" \
    --build-property "compiler.c.extra_flags=-DSHELF_P4 -DHAVE_CONFIG_H -DFIXED_POINT=1 -DOPUS_BUILD -DUSE_ALLOCA -DDISABLE_FLOAT_API" \
    --build-property "upload.maximum_size=3145728" --build-path "$B/b-shelfp4" "$B/src-shelfp4/ShelfV4"
fi
if [ "${1:-all}" = tidy ] || [ "${1:-all}" = all ]; then
  rm -rf "$B/src-p4"; mkdir -p "$B/src-p4"; cp -a source/TidyOSPro source/TidyBoot "$B/src-p4/"
  cp source/TidyOSPro/partitions-p4.csv "$B/src-p4/TidyOSPro/partitions.csv"
  cp source/TidyOSPro/partitions-p4.csv "$B/src-p4/TidyBoot/partitions.csv"
  ARDUINO_DIRECTORIES_USER="$P4U" arduino-cli compile -j 0 "${TP[@]}" --fqbn "$F" --library "$PWD/libraries/FabGL" --library "$PWD/libraries/Sqlite3Esp32" \
    --build-property "compiler.cpp.extra_flags=-DTIDYOS_HTML5 -DTIDYOS_P4 -DTIDY_ALL_APPS=1" \
    --build-property "compiler.c.elf.extra_flags=-Wl,--wrap=ff_disk_read -Wl,--wrap=ff_disk_write" \
    --build-property "upload.maximum_size=6291456" --build-path "$B/b-p4" "$B/src-p4/TidyOSPro"
  ARDUINO_DIRECTORIES_USER="$P4U" arduino-cli compile -j 0 "${TP[@]}" --fqbn "$F" --build-property "compiler.cpp.extra_flags=-DTIDYOS_P4" \
    --build-property "upload.maximum_size=1048576" --build-path "$B/b-bootp4" "$B/src-p4/TidyBoot"
fi
