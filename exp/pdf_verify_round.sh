#!/usr/bin/env bash
# Post-flash verification in one command: flash -> boot -> wifi+PDF repro ->
# the two cards photographed -> summary.  Exists because the steps were being
# retyped every cycle, and one of those hand-typed cycles opened the serial port
# during a flash and left the device needing a power cycle.
#
#   exp/pdf_verify_round.sh            full round
#   exp/pdf_verify_round.sh --no-flash skip the flash (device already running it)
set -euo pipefail
cd "$(dirname "$0")/.."

SERIAL_USERS="esptool|pdf_shot|pdf_verify_matrix|pdf_wifi_repro|mon_device|flash_pdf_xip"
if pgrep -fl "$SERIAL_USERS" >/dev/null 2>&1; then
  echo "another serial user is running; refusing to start" >&2
  exit 4
fi
PORT=$(ls /dev/cu.usbmodem* 2>/dev/null | head -1)
if [ -z "${PORT:-}" ]; then echo "no serial device found" >&2; exit 2; fi
echo "port: $PORT"

# --wait <seconds>: the device is sometimes unreachable (it needs a power cycle
# after an interrupted flash).  Poll for it instead of failing, so one command
# covers "power-cycle it and walk away".
WAIT_SECONDS=0
if [ "${1:-}" = "--wait" ]; then WAIT_SECONDS=${2:-1800}; shift 2 || true; fi
if [ "${1:-}" = "--no-flash" ]; then NO_FLASH=1; else NO_FLASH=0; fi
if [ "$WAIT_SECONDS" -gt 0 ]; then
  deadline=$(( $(date +%s) + WAIT_SECONDS ))
  printf "waiting for the device (up to %ss)" "$WAIT_SECONDS"
  while :; do
    # ★ Re-discover the port every attempt: a power cycle or a replug
    # re-enumerates the USB-Serial/JTAG node under a new number, so polling the
    # one we started with would keep knocking on a node that no longer exists
    # (AGENTS 4.4: "复位后端口号会变").
    PORT=$(ls /dev/cu.usbmodem* 2>/dev/null | tail -1 || true)
    if [ -n "${PORT:-}" ] && ~/.platformio/penv/bin/python -m esptool --chip esp32s3 \
          --port "$PORT" --connect-attempts 1 chip_id >/dev/null 2>&1; then
      break
    fi
    if [ "$(date +%s)" -ge "$deadline" ]; then echo " ...timed out"; exit 7; fi
    sleep 10; printf "."
  done
  echo " ...up on $PORT"
fi

if [ "$NO_FLASH" -eq 0 ]; then
  echo "=== pairing + data manifest ==="
  # The module must be built from THIS app ELF, and the data blobs must carry the
  # key count this build expects.  Both are cheap to check/rebuild here and both
  # fail silently on the device if wrong (a stale engine downloads fine and only
  # the device refuses it; a stale pack falls back to English in 33 languages).
  ELF=.pio/build/readpico_pdf/firmware.elf
  ~/.platformio/penv/bin/python scripts/check_staged_engine.py "$ELF" site pdf-engine-test
  ~/.platformio/penv/bin/python scripts/generate_data_manifest.py | tail -2

  echo "=== flash ==="
  ~/.platformio/penv/bin/python scripts/flash_pdf_xip.py --port "$PORT" \
    >/tmp/verify_round_flash.log 2>&1 || true
  VERIFIED=$(grep -c 'Hash of data verified' /tmp/verify_round_flash.log || true)
  echo "verified images: $VERIFIED/3"
  if [ "$VERIFIED" -lt 3 ]; then
    echo "flash incomplete; stopping (power-cycle the device if it stopped answering)" >&2
    tail -5 /tmp/verify_round_flash.log >&2
    exit 5
  fi
fi

echo "=== wifi + PDF repro ==="
~/.platformio/penv/bin/python exp/pdf_wifi_repro.py --rounds 2 --pages 2 2>&1 | tail -8

mkdir -p artifacts
echo "=== failure card ==="
~/.platformio/penv/bin/python - "$PORT" <<'PY'
import sys, time
sys.path.insert(0, "exp")
from pdf_wifi_repro import Port
p = Port(sys.argv[1])
p.send("CMD:HOME"); time.sleep(3)
p.send("CMD:PDF /testimg.pdf"); time.sleep(40)
p.send("CMD:PDFFAILDEMO"); time.sleep(4)
PY
~/.platformio/penv/bin/python exp/pdf_shot.py --raw /tmp/fail_card.raw
python3 exp/pdf_shot.py --png /tmp/fail_card.raw artifacts/fail_card.png
echo "card: artifacts/fail_card.png"

echo "=== wifi-off hint card ==="
~/.platformio/penv/bin/python - "$PORT" <<'PY'
import sys, time
sys.path.insert(0, "exp")
from pdf_wifi_repro import Port
p = Port(sys.argv[1])
p.send("CMD:HOME"); time.sleep(3)
p.send("CMD:HINTRESET"); time.sleep(1)
p.send("CMD:WIFICONNECT as"); time.sleep(16)
p.send("CMD:PDF /testcomplex.pdf"); time.sleep(26)
PY
~/.platformio/penv/bin/python exp/pdf_shot.py --raw /tmp/hint_card.raw
python3 exp/pdf_shot.py --png /tmp/hint_card.raw artifacts/wifi_hint.png
echo "card: artifacts/wifi_hint.png"

echo "=== acceptance matrix ==="
# Full output, not just the tail: the evidence table is filled from this file.
~/.platformio/penv/bin/python exp/pdf_verify_matrix.py /testcomplex.pdf >/tmp/matrix_full.log 2>&1
tail -14 /tmp/matrix_full.log
