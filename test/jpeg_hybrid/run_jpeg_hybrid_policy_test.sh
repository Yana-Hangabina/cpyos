#!/usr/bin/env bash
# Host gate for lib/JpegHybrid/JpegHybridPolicy.h: the shipped rules, then four
# deliberate breakages that must each turn the suite red. A policy that no mutation
# can kill is a policy nobody checked.
set -euo pipefail
cd "$(dirname "$0")/../.."
SRC=lib/JpegHybrid/JpegHybridPolicy.h
TEST=test/jpeg_hybrid/JpegHybridPolicyTest.cpp
WORK=$(mktemp -d)
PRISTINE=$(shasum -a 256 "$SRC" | cut -d' ' -f1)

variant() { g++ -std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -I "$1" -o "$2" "$TEST"; }

patch() {
  mkdir -p "$WORK/$1"
  cp "$SRC" "$WORK/$1/JpegHybridPolicy.h"
  python3 - "$WORK/$1/JpegHybridPolicy.h" "$2" "$3" <<'PYEOF'
import pathlib
import sys

path, needle, replacement = pathlib.Path(sys.argv[1]), sys.argv[2], sys.argv[3]
text = path.read_text()
assert needle in text, f"the rule moved: {needle}"
path.write_text(text.replace(needle, replacement, 1))
PYEOF
  cmp -s "$WORK/$1/JpegHybridPolicy.h" "$SRC" && {
    echo "mutation $1 changed nothing" >&2
    exit 1
  }
  variant "$WORK/$1" "$WORK/$1/bin"
  if "$WORK/$1/bin" >/dev/null 2>&1; then
    echo "MUTATION SURVIVED ($1): $4" >&2
    exit 1
  fi
  echo "killed (as intended)"
}

echo "=== the policy as shipped (ASan + UBSan) ==="
mkdir -p "$WORK/base"
cp "$SRC" "$WORK/base/JpegHybridPolicy.h"
variant "$WORK/base" "$WORK/base/bin"
"$WORK/base/bin"

echo "=== mutation 1: the budgets drift ==="
patch m1 "constexpr uint32_t kMaxPlaneBytes = 4u << 20;" "constexpr uint32_t kMaxPlaneBytes = 8u << 20;" \
  "a plane the reader cannot afford would be handed to the codec"

echo "=== mutation 2: the plane size is computed in 32 bits ==="
patch m2 "const uint64_t bytes = static_cast<uint64_t>(g.paddedWidth) * g.paddedHeight;" \
  "const uint32_t bytes = g.paddedWidth * g.paddedHeight;" \
  "a 65535x65535 frame would wrap into a plane that looks affordable"

echo "=== mutation 3: the MCU padding stops following the sampling factors ==="
patch m3 "return (facts.components == 3 && facts.vSamp == 2) ? 16u : 8u;" "return (facts.components == 4 && facts.vSamp == 2) ? 16u : 8u;" \
  "a 4:2:0 frame would be written past the end of its plane"

echo "=== mutation 4: reduced-DCT requests are sent to the codec anyway ==="
patch m4 "if (idctScaleDenominator != 1) {" "if (idctScaleDenominator == 0) {" \
  "thumbnail work would lose JPEGDEC's free IDCT downscale and pay for a full frame"

echo "=== mutation 5: the PSRAM reserve is off by one ==="
patch m5 "if (psramLargestFreeBytes < g.planeBytes + kPsramReserveBytes) {" \
  "if (psramLargestFreeBytes <= g.planeBytes + kPsramReserveBytes) {" \
  "a frame that exactly fits would be refused, and the boundary test is the only thing that notices"

NOW=$(shasum -a 256 "$SRC" | cut -d' ' -f1)
[ "$NOW" = "$PRISTINE" ] || {
  echo "header changed under the test" >&2
  exit 1
}
echo "jpeg hybrid policy: all checks and five mutations pass"
