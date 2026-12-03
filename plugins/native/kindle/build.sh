#!/bin/sh
# Build the MOBI and AZW3 converter plugin packages for one architecture.
# Usage: ./build.sh xtensa|riscv32
set -eu
here="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
repo="$(CDPATH= cd -- "$here/../../.." && pwd)"
arch="${1:?usage: build.sh xtensa|riscv32}"

if [ "$arch" = "xtensa" ]; then
  TC="${TC:-$HOME/.platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-gcc}"
  ARCH_FLAGS="-mlongcalls -mno-text-section-literals"
  OUT="dist-xtensa"
  # -Os miscompiles the PDB path of this source for the S3: the loaded build
  # takes a double exception in ktl_pdb_load_section despite identical source
  # working at -O1 (and on RISC-V at -Os). Keep -O1 on Xtensa.
  OPT="${OPT:--O1}"
else
  TC="${TC:-$HOME/.espressif/tools/riscv32-esp-elf/esp-15.2.0_20251204/riscv32-esp-elf/bin/riscv32-esp-elf-gcc}"
  ARCH_FLAGS=""
  OUT="dist-e4p"
  OPT="${OPT:--Os}"
fi
STRIP="${TC%gcc}strip"
SRC="$here/src"

mkdir -p "$here/$OUT/mobi" "$here/$OUT/azw3" "$here/$OUT/fb2"

for id in mobi azw3 fb2; do
  out="$here/$OUT/$id/plugin.elf"
  "$TC" -std=gnu17 $OPT \
    -fPIC -shared -nostdlib -nostartfiles -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
    -fvisibility=hidden -fdata-sections -ffunction-sections \
    -Wl,--gc-sections -Wl,--strip-all -Wl,--strip-discarded -e app_main \
    $ARCH_FLAGS \
    -I "$repo/src/plugins" -I "$SRC" \
    -o "$out" \
    "$SRC/plugin_main.c" "$SRC/kindle_util.c" "$SRC/kindle_zip.c" "$SRC/kindle_html.c" \
    "$SRC/kindle_mobi.c" "$SRC/kindle_epub.c" "$SRC/kindle_convert.c" "$SRC/kindle_kf8.c" "$SRC/kindle_fb2.c"
  "$STRIP" --strip-unneeded --remove-section=.comment --remove-section=.dynamic "$out" 2>/dev/null || true
  cp "$here/manifest/$id-$arch.json" "$here/$OUT/$id/manifest.json"
  echo "== $id $arch"
  ls -l "$out"
done