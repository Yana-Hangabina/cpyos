#!/usr/bin/env bash
# Everything the device owes this round, in one unattended run.
#
#   exp/pdf_accept_all.sh                 # wait up to 55 min for the port to answer
#   exp/pdf_accept_all.sh --wait=600
#
# ★ Stop this script (pkill -f pdf_accept_all; pkill -f 'esptool.*chip_id') before
#   re-running pdf_chain.sh:
#   its 10 s port probe IS a serial user, and the chain refuses to build beside one.
#
# Order matters: flash first (the module is paired to the flashed ELF), then the
# two fixtures over serial (PUTFILE, because no one is there to open File
# Transfer), then the UX scenarios, then the matrix.  Each step's log stays in
# /tmp so a failure names itself.
set -uo pipefail
cd "$(dirname "$0")/.."

WAIT=3300
for arg in "$@"; do
  case "$arg" in
    --wait=*) WAIT="${arg#--wait=}" ;;
    *) echo "unknown option: $arg (only --wait=<seconds>)" >&2; exit 2 ;;
  esac
done

PIO=$HOME/.platformio/penv/bin/python
PY=$PIO

echo "waiting for the device (up to ${WAIT}s); a power cycle re-enumerates the port"
deadline=$(( $(date +%s) + WAIT ))
PORT=""
while [ "$(date +%s)" -lt "$deadline" ]; do
  PORT=$(ls /dev/cu.usbmodem* 2>/dev/null | tail -1 || true)
  if [ -n "$PORT" ] && $PIO -m esptool --chip esp32s3 --port "$PORT" chip_id >/tmp/accept_probe.log 2>&1; then
    echo "up on $PORT"
    break
  fi
  PORT=""
  sleep 10
done
if [ -z "$PORT" ]; then
  echo "device never answered on serial -- it needs a physical power cycle (no reset button)" >&2
  exit 9
fi

# Wake it out of standby before speaking PUTFILE: a sleeping loop does not
# service commands, and the port still answers the probe.
$PY - "$PORT" <<'PYEOF'
import sys, time, serial
p = serial.Serial(sys.argv[1], 115200, timeout=0.2)
time.sleep(0.3)
p.reset_input_buffer()
for cmd in ("CMD:HOME", "CMD:NOSLEEP 1"):
    p.write((cmd + "\n").encode()); time.sleep(1.0)
p.close()
PYEOF

echo "=== 1. fixtures over serial (before the round: its screenshots and matrix open these names) ==="
$PY exp/putfile_serial.py exp/fixtures/hard_scan_tiny.pdf /hard_scan_tiny.pdf || exit 4
$PY exp/putfile_serial.py exp/fixtures/slow_scan.pdf /slow_scan.pdf || exit 4
# A file that is not a PDF at all: row 13's "stay and say so" path.
printf '%s\n' '%PDF-1.4 (not a real document)' 'this file only exists to fail the loader' > /tmp/bad.pdf
$PY exp/putfile_serial.py /tmp/bad.pdf /bad.pdf || exit 4
# The round's card screenshots and the whole matrix open these two names.  They
# used to be left over from an older bench session; a fresh card would have made
# every one of those checks run against a missing file.  Upload our own copy.
$PY exp/make_hard_scan_pdf.py exp/fixtures/test_book.pdf 8 text
$PY exp/putfile_serial.py exp/fixtures/test_book.pdf /testcomplex.pdf || exit 4
$PY exp/putfile_serial.py exp/fixtures/test_book.pdf /testimg.pdf || exit 4

echo "=== 2. flash + cards + matrix ==="
bash exp/pdf_verify_round.sh >/tmp/accept_round.log 2>&1
RC=$?
grep -E "verified|matrix|PASS|FAIL|fail" /tmp/accept_round.log | tail -12
if [ $RC -ne 0 ]; then
  echo "round failed (see /tmp/accept_round.log); stopping before the UX scenarios" >&2
  exit $RC
fi

echo "=== 3. failure-card, slow-page and non-PDF scenarios ==="
$PY exp/pdf_ux_scenarios.py --coarse /hard_scan_tiny.pdf --slow /slow_scan.pdf --bad /bad.pdf \
  | tee /tmp/accept_ux.log
UX=${PIPESTATUS[0]}
echo "=== 4. evidence table (device column, generated from the logs) ==="
$PY exp/pdf_fill_evidence.py /tmp/matrix_full.log /tmp/accept_ux.log | tee /tmp/device_column.md

echo "=== done: round ok, ux rc=$UX ==="
echo "evidence: /tmp/matrix_full.log /tmp/accept_ux.log /tmp/device_column.md artifacts/pdfux_*.png"
exit "$UX"
