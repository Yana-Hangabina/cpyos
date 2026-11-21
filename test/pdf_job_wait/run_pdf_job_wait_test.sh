#!/usr/bin/env bash
# Host regression for the PDF worker wait rule (src/activities/reader/PdfJobWait.h).
# The mutations below are the mistakes this file exists to make impossible to
# re-introduce quietly: a signed elapsed, a cadence that never fires, an
# unbounded zero timeout.
set -euo pipefail
cd "$(dirname "$0")/../.."

SRC=src/activities/reader/PdfJobWait.h
TEST=test/pdf_job_wait/PdfJobWaitTest.cpp
WORK=$(mktemp -d)
PRISTINE=$(shasum -a 256 "$SRC" | cut -d' ' -f1)

variant() {  # <dir> <binary>
  g++ -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined -I "$1" -o "$2" "$TEST"
}

echo "=== the rule as shipped (ASan+UBSan) ==="
cp "$SRC" "$WORK/ReflowScale-placeholder.h" 2>/dev/null || true
cp "$SRC" "$WORK/PdfJobWait.h"
variant "$WORK" "$WORK/base"
"$WORK/base"

echo "=== mutation 1: elapsed computed with a signed clamp ==="
mkdir -p "$WORK/m1"
sed 's|return nowMs - startedAtMs;|return nowMs > startedAtMs ? nowMs - startedAtMs : 0;|' \
    "$SRC" > "$WORK/m1/PdfJobWait.h"
cmp -s "$WORK/m1/PdfJobWait.h" "$SRC" && { echo "mutation 1 did not change the source" >&2; exit 1; }
variant "$WORK/m1" "$WORK/m1/bin"
if "$WORK/m1/bin" >/dev/null 2>&1; then
  echo "MUTATION SURVIVED: the millis() wrap would be swallowed (never times out)" >&2
  exit 1
fi
echo "killed (as intended)"

echo "=== mutation 2: announcements only on the timeout ==="
mkdir -p "$WORK/m2"
sed 's|const bool due = announced == 0u .*kProgressEveryMs;|const bool due = elapsed >= static_cast<uint32_t>(announced + 1u) * kProgressEveryMs;|' \
    "$SRC" > "$WORK/m2/PdfJobWait.h"
cmp -s "$WORK/m2/PdfJobWait.h" "$SRC" && { echo "mutation 2 did not change the source" >&2; exit 1; }
variant "$WORK/m2" "$WORK/m2/bin"
if "$WORK/m2/bin" >/dev/null 2>&1; then
  echo "MUTATION SURVIVED: a slow page would print nothing until it was already lost" >&2
  exit 1
fi
echo "killed (as intended)"

echo "=== mutation 3: the first check stops announcing (silence returns) ==="
mkdir -p "$WORK/m3"
~/.platformio/penv/bin/python - "$SRC" "$WORK/m3/PdfJobWait.h" <<'PYEOF'
import sys, pathlib
src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
text = src.read_text()
needle = "announced == 0u || elapsed >= static_cast<uint32_t>(announced) * kProgressEveryMs"
replacement = "elapsed >= static_cast<uint32_t>(announced + 1u) * kProgressEveryMs"
assert needle in text, "the announcement rule moved; update this mutation"
dst.write_text(text.replace(needle, replacement, 1))
PYEOF
cmp -s "$WORK/m3/PdfJobWait.h" "$SRC" && { echo "mutation 3 did not change the source" >&2; exit 1; }
variant "$WORK/m3" "$WORK/m3/bin"
if "$WORK/m3/bin" >/dev/null 2>&1; then
  echo "MUTATION SURVIVED: the special case is gone, so the first line waits 10 s" >&2
  exit 1
fi
echo "killed (as intended)"

echo "=== mutation 4: a zero timeout waits forever ==="
mkdir -p "$WORK/m3"
sed 's|const bool timedOut = elapsed >= timeoutMs;|const bool timedOut = timeoutMs != 0 \&\& elapsed >= timeoutMs;|' \
    "$SRC" > "$WORK/m3/PdfJobWait.h"
cmp -s "$WORK/m3/PdfJobWait.h" "$SRC" && { echo "mutation 3 did not change the source" >&2; exit 1; }
variant "$WORK/m3" "$WORK/m3/bin"
if "$WORK/m3/bin" >/dev/null 2>&1; then
  echo "MUTATION SURVIVED: 'no timeout' became reachable again" >&2
  exit 1
fi
echo "killed (as intended)"

NOW=$(shasum -a 256 "$SRC" | cut -d' ' -f1)
[ "$NOW" = "$PRISTINE" ] || { echo "the header changed under the test; not attributable" >&2; exit 1; }
echo "pdf job wait: all checks and four mutations pass"
