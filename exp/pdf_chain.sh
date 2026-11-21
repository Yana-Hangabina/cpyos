#!/usr/bin/env bash
# One full PDF/XIP iteration, in the order that is actually safe.
#
# This exists because the cycle has four steps whose *order* is the whole point:
# the engine module is bound to the firmware ELF (appTag = sha256 of it), so a
# staged channel that was not rebuilt after the last app change is silently
# unusable -- same file size, downloads fine, and only the device notices.
# Doing these by hand in a different order is how that happened.
#
#   exp/pdf_chain.sh              build -> module -> flash -> publish -> verify
#   exp/pdf_chain.sh --skip-flash build -> module only (bench-free iteration)
#   exp/pdf_chain.sh --verify-only  pairing check + harnesses, no writes
#
# Refuses to run over a concurrent build (docs say why: shared package thrash
# looks like a toolchain bug).
set -euo pipefail
cd "$(dirname "$0")/.."

ENV=readpico_pdf
ELF=.pio/build/$ENV/firmware.elf
CHANNEL=site/pdf-engine-test
SKIP_FLASH=0
VERIFY_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --skip-flash) SKIP_FLASH=1 ;;
    --verify-only) VERIFY_ONLY=1 ;;
    *) echo "unknown option: $arg" >&2; exit 2 ;;
  esac
done

if pgrep -fl "pio run|scons.py" >/dev/null 2>&1; then
  echo "another build is running; refusing to start" >&2
  exit 3
fi

if [ "$VERIFY_ONLY" -eq 0 ]; then
  echo "=== 1. build $ENV ==="
  # Success is the log marker, not $?; the proxy wrapper swallows exit codes.
  PLATFORMIO_BUILD_CACHE_DIR="${PLATFORMIO_BUILD_CACHE_DIR:-/tmp/cpyos_pdf_chain_cache}" \
    ~/.platformio/penv/bin/pio run -e "$ENV" >/tmp/pdf_chain_build.log 2>&1 || true
  grep -E '\[(SUCCESS|FAILED)\]' /tmp/pdf_chain_build.log | tail -1
  grep -q '\[SUCCESS\]' /tmp/pdf_chain_build.log
  ls -l "$ELF"

  echo "=== 2. relink the module against the new ELF ==="
  ~/.platformio/penv/bin/python scripts/build_pdf_module.py --firmware-elf "$ELF" \
    >/tmp/pdf_chain_module.log 2>&1
  tail -3 /tmp/pdf_chain_module.log

  if [ "$SKIP_FLASH" -eq 0 ]; then
    echo "=== 3. flash (app + pdfmod, pairing-checked by the script) ==="
    PORT=$(ls /dev/cu.usbmodem* | head -1)
    pkill -f mon_device.py 2>/dev/null || true
    sleep 2
    ~/.platformio/penv/bin/python scripts/flash_pdf_xip.py --port "$PORT" \
      >/tmp/pdf_chain_flash.log 2>&1
    grep -E 'Hash of data verified|REFUSED|layout' /tmp/pdf_chain_flash.log | tail -6
  fi
fi

echo "=== 4. stage the test channel from THIS build ==="
mkdir -p "$CHANNEL"
cp build/pdfmod.bin "$CHANNEL/pdfmod.bin"
# Pages serves `site/` at the site ROOT, so the URL must not carry `/site/`.
# (It did once, and the staged manifest was unfetchable: the pairing check only
# compares appTag/size/sha, which still matched -- a URL error is invisible to it.)
SITE_URL_BASE=https://yana-hangabina.github.io/cpyos
~/.platformio/penv/bin/python scripts/build_pdf_engine_manifest.py \
  --firmware-elf "$ELF" --pdfmod "$CHANNEL/pdfmod.bin" \
  --url "$SITE_URL_BASE/${CHANNEL#site/}/pdfmod.bin" \
  --out "$CHANNEL/manifest-v1.txt"
~/.platformio/penv/bin/python scripts/check_staged_engine.py "$ELF" site pdf-engine-test

echo "=== 5. verify on device ==="
~/.platformio/penv/bin/python exp/pdf_wifi_repro.py --rounds 2 --pages 2 || {
  echo "pdf+wifi repro failed; the crash class is back -- stop and read the log" >&2
  exit 1
}
