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

ENV=readpico_pdf_jjwxc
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

# One process at a time may touch the serial port.  Opening it while esptool is
# writing killed a flash mid-image once (the chip then stopped answering until a
# power cycle, and this model has no reset button), so the chain refuses to run
# beside any serial user instead of discovering the clash halfway through.
SERIAL_USERS="esptool|pdf_shot|pdf_verify_matrix|pdf_wifi_repro|mon_device|flash_pdf_xip"
if pgrep -fl "$SERIAL_USERS" >/dev/null 2>&1; then
  echo "another serial user is running; refusing to start:" >&2
  pgrep -fl "$SERIAL_USERS" >&2
  exit 4
fi

if [ "$VERIFY_ONLY" -eq 0 ]; then
  echo "=== 1. build $ENV ==="
  # Success is the log marker, not $?; the proxy wrapper swallows exit codes.
  PLATFORMIO_BUILD_CACHE_DIR="${PLATFORMIO_BUILD_CACHE_DIR:-/tmp/cpyos_pdf_chain_cache}" \
    ~/.platformio/penv/bin/pio run -e "$ENV" >/tmp/pdf_chain_build.log 2>&1 || true
  grep -E '\[(SUCCESS|FAILED)\]' /tmp/pdf_chain_build.log | tail -1
  grep -q '\[SUCCESS\]' /tmp/pdf_chain_build.log
  ls -l "$ELF"

  # The SCons cache regrows with every rebuild (measured at 1.1 GB after a
  # handful of cycles).  Drop it whenever the volume is close, because a full
  # disk turns into build failures that look like compiler bugs (AGENTS §4.5).
  FREE_KB=$(df -k / | awk 'NR==2 {print $4}')
  if [ "${FREE_KB:-99999999}" -lt 4194304 ]; then
    echo "disk: $((FREE_KB / 1024)) MB free; pruning this session's build cache"
    rm -rf "${PLATFORMIO_BUILD_CACHE_DIR:-/tmp/cpyos_pdf_chain_cache}"
  fi

  echo "=== 2. relink the module against the new ELF ==="
  ~/.platformio/penv/bin/python scripts/build_pdf_module.py --firmware-elf "$ELF" \
    >/tmp/pdf_chain_module.log 2>&1
  tail -3 /tmp/pdf_chain_module.log

  # The image must contain the behaviour, not just compile it (§11.10): the
  # module's step lines are what name a wedge, and the app's copies are what the
  # failure card says.  A string that went missing turns a diagnosis back into a
  # guess, and nothing else in the build would notice.
  # ★ Search the FILE, not `strings | grep -q`.  With `pipefail`, grep -q exits
  # at the first match, strings dies of SIGPIPE (141), and the pipeline reports
  # failure -- so the check failed on a module that contained every string.
  # It is race-dependent (it passed on earlier builds), i.e. a check that lies.
  for s in "render step: bmp header written" "render step: pixmap alloc" \
           "render step: draw device created, run_page start"; do
    if ! grep -a -qF -- "$s" build/pdfmod.bin; then
      echo "module is missing \"$s\" -- the step diagnostics did not link in" >&2
      exit 6
    fi
  done
  for s in "render-failure card: retry at" "pdf worker slow:" "deep radio release: mode="; do
    if ! grep -a -qF -- "$s" "$ELF"; then
      echo "firmware is missing \"$s\"" >&2
      exit 6
    fi
  done
  echo "image self-check: step lines and reader diagnostics present"

  # The data blobs (i18n pack included) must match THIS build: the pack carries a
  # key count, and a stale one is rejected whole -- 33 languages silently fall
  # back to English with no error anywhere.  Regenerating takes a second.
  echo "=== 2b. data manifest (i18n pack key count must match this build) ==="
  # --env is not optional here: the script's default table is the non-XIP layout, while
  # $ENV declares partitions_readpico_xip.csv. With the default the six packs get written
  # to spiffs+0x0.. measured from the wrong base (0xCD0000 instead of 0xDF0000).
  ~/.platformio/penv/bin/python scripts/generate_data_manifest.py --env "$ENV" >/tmp/pdf_chain_manifest.log 2>&1
  grep -E "blob|partition" /tmp/pdf_chain_manifest.log | tail -3

  if [ "$SKIP_FLASH" -eq 0 ]; then
    echo "=== 3. flash (app + pdfmod + data, pairing-checked by the script) ==="
    PORT=$(ls /dev/cu.usbmodem* | head -1)
    pkill -f mon_device.py 2>/dev/null || true
    sleep 2
    # ★ Success is the log marker, counted: app0 + app1 + pdfmod.  The exit code
    # was not a usable signal the day a flash was interrupted -- and a check that
    # asks "is the process gone?" answers "yes" for a killed esptool child while
    # the chip is still mid-write.
    set +e
    ~/.platformio/penv/bin/python scripts/flash_pdf_xip.py --port "$PORT" \
      >/tmp/pdf_chain_flash.log 2>&1
    set -e
    VERIFIED=$(grep -c 'Hash of data verified' /tmp/pdf_chain_flash.log || true)
    echo "flash: $VERIFIED/3 images verified"
    if [ "$VERIFIED" -lt 3 ]; then
      echo "flash did not verify all three images; NOT staging or verifying" >&2
      grep -E 'Failed|error|REFUSED' /tmp/pdf_chain_flash.log | tail -5 >&2 || true
      exit 5
    fi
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
  --out "$CHANNEL/manifest-v2.txt"
~/.platformio/penv/bin/python scripts/check_staged_engine.py "$ELF" site pdf-engine-test
echo "note: site/pdf-engine-test now matches this build; commit + push it to publish"
# (the chain refuses to push on its own: publishing a channel is a reviewable act)

echo "=== 5. verify on device ==="
~/.platformio/penv/bin/python exp/pdf_wifi_repro.py --rounds 2 --pages 2 || {
  echo "pdf+wifi repro failed; the crash class is back -- stop and read the log" >&2
  exit 1
}
