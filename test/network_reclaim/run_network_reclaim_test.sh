#!/usr/bin/env bash
# Host regression for lib/Memory/NetworkReclaim.h -- the PSRAM-only rule that
# decides whether a radio bring-up may take the UI's CJK faces away.
#
# Why this file exists: the old rule ORed two internal-RAM conditions into the
# decision. Of 265 readpico reclaims, internal `largest` was under 32 KiB in 265/265
# "before" samples and still under it in 264/265 "after" ones, internal free gained
# a median of 0 bytes, and the release paid out in PSRAM -- so it fired on every
# Wi-Fi bring-up for no memory, and every firing opened a window where the UI drew
# from app0's ~1,500-codepoint subset (0.8.2 tofu).
#
# Mutations are the ways this rule silently returns to that state:
#   * the internal condition re-added to the OR (the exact regression),
#   * the largest-block test dropped, so fragmentation stops counting,
#   * the simulator snapshot left at zeros, so a host build reclaims forever.
#
#   bash test/network_reclaim/run_network_reclaim_test.sh
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
HEADER="$REPO_ROOT/lib/Memory/NetworkReclaim.h"
TEST="$SCRIPT_DIR/NetworkReclaimTest.cpp"
CXX=${CXX:-g++}
OUT_DIR=${TMPDIR:-/tmp}/network_reclaim_host_test
MUT_DIR=${TMPDIR:-/tmp}/network_reclaim_mut

# A mutation harness must never be able to edit the tree it tests (a real accident
# in test/selection_hold rewrote the pristine header when a perl file argument was
# lost). Digest taken now, re-checked before PASS.
BEFORE=$(shasum -a 256 "$HEADER" | awk '{print $1}')

run_suite() {  # run_suite <include-dir> <binary>
  "$CXX" -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined \
    -I "$1" -o "$2" "$TEST"
  "$2"
}

echo "== network_reclaim suite =="
run_suite "$REPO_ROOT/lib/Memory" "$OUT_DIR.base"

rm -rf "$MUT_DIR"
mkdir -p "$MUT_DIR"

mutate() {  # mutate <out-dir> <needle> <replacement>
  local out=$1 needle=$2 replacement=$3
  mkdir -p "$out"
  python3 - "$HEADER" "$out/NetworkReclaim.h" "$needle" "$replacement" <<'PY'
import sys
src_path, out_path, needle, replacement = sys.argv[1:5]
src = open(src_path).read()
if src.count(needle) != 1:
    sys.exit("mutation needle missing or ambiguous (%d occurrences): %r" % (src.count(needle), needle))
open(out_path, "w").write(src.replace(needle, replacement))
PY
}

run_mutation() {  # run_mutation <name> <needle> <replacement> <marker>
  local name=$1 needle=$2 replacement=$3 marker=$4
  local dir="$MUT_DIR/$(printf '%s' "$name" | tr -cd '[:alnum:]')"
  mutate "$dir" "$needle" "$replacement"
  if cmp -s "$dir/NetworkReclaim.h" "$HEADER"; then
    echo "FAIL: the '$name' mutation did not change the header; the run below would pass vacuously" >&2
    exit 1
  fi
  if ! grep -qF "$marker" "$dir/NetworkReclaim.h"; then
    echo "FAIL: the '$name' mutation did not land where intended (missing '$marker')" >&2
    exit 1
  fi
  if "$CXX" -std=c++20 -O1 -Wall -Wextra -I "$dir" -o "$dir/test" "$TEST" >/dev/null 2>&1; then
    if "$dir/test" >/dev/null 2>&1; then
      echo "FAIL: mutation not detected ($name)" >&2
      exit 1
    fi
  fi
  echo "ok: mutation detected ($name)"
}

# 1. The regression itself: put the internal shortfall back into the OR. The
#    internal-only case (PSRAM healthy) must go red.
run_mutation 'internal condition re-added to the PSRAM rule' \
  'return memory.freePsram < kMinFreePsram || memory.largestPsramBlock < kMinLargestPsramBlock;' \
  'return memory.freePsram < kMinFreePsram || memory.largestPsramBlock < kMinLargestPsramBlock ||
         memory.freeInternal < kInternalFreeWatch; /* XM-INTERNAL */' \
  'XM-INTERNAL'

# 2. Drop the largest-block test: a fragmented heap would stop releasing even
#    though nothing contiguous is left (the 2 MiB browser buffer / 1 MiB PDF
#    reserve case).
run_mutation 'largest-block fragmentation test dropped' \
  'return memory.freePsram < kMinFreePsram || memory.largestPsramBlock < kMinLargestPsramBlock;' \
  'return memory.freePsram < kMinFreePsram; /* XM-LARGEST */' \
  'XM-LARGEST'

# 3. Leave the simulator snapshot at zeros: a build without esp heap caps would
#    then reclaim on every bring-up while the device does not.
run_mutation 'simulator snapshot left at zeros' \
  'inline constexpr Snapshot kHealthySnapshot{kMinFreePsram, kMinLargestPsramBlock, kInternalFreeWatch,
                                          kInternalLargestWatch};' \
  'inline constexpr Snapshot kHealthySnapshot{0, 0, 0, 0}; /* XM-SIMZERO */' \
  'XM-SIMZERO'

AFTER=$(shasum -a 256 "$HEADER" | awk '{print $1}')
if [ "$AFTER" != "$BEFORE" ]; then
  echo "FAIL: the pristine header changed during the run" >&2
  exit 1
fi

echo "network_reclaim: ALL PASS (pristine header untouched)"