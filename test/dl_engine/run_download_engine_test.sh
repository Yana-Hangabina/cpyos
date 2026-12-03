#!/usr/bin/env bash
# Host regression for the download engine's policy layer (src/network/SegmentPlan.h).
#
# Two halves, both required:
#   1. the suite itself, compiled against the shipped header with ASan+UBSan;
#   2. a mutation pass that breaks one rule at a time in a copy of that header and
#      demands the suite go RED for each one. A policy suite that cannot fail is
#      not evidence -- the bug this round exists for (a route sorted behind the
#      slowest host) survived the previous suite exactly because nothing checked
#      that the suite could notice.
#
# Replacements are literal strings, not regexes: a stale pattern is reported as
# "did not change the header" instead of silently mutating nothing.
#
# Nothing here touches the network, the SD card, or a device.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
CXX=${CXX:-g++}
WORK="${TMPDIR:-/tmp}/cpyos_dl_engine_host_test"

cd "$ROOT"
rm -rf "$WORK"
mkdir -p "$WORK"

FLAGS="-std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined"
# Mutants drop -Werror on purpose: neutering a condition can legitimately strand
# the variable it used to read, and a mutation that fails for a *warning* proves
# nothing about whether the suite would catch the behaviour.
MUT_FLAGS="-std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined"

compile() {  # compile <output> <include-root> [flags]
  local out=$1 root=$2 flags=${3:-$FLAGS}
  # shellcheck disable=SC2086
  $CXX $flags -I "$root/src" -o "$out" test/dl_engine/SegmentPlanTest.cpp
}

mutate() {  # mutate <file> <literal-old> <literal-new>  -- rc 2 when the pattern is stale
  python3 - "$1" "$2" "$3" <<'PY'
import sys
path, old, new = sys.argv[1], sys.argv[2], sys.argv[3]
text = open(path).read()
count = text.count(old)
if count == 0:
    sys.exit(2)
open(path, "w").write(text.replace(old, new, 1))
PY
}

compile "$WORK/plan" "$ROOT"
echo "== segment plan (shipped header) =="
"$WORK/plan"

MUTATED=0
status=0

# Every entry: the rule, and what stops being enforced when it goes.
run_mutation() {  # run_mutation <name> <old> <new> <claim>
  local name=$1 old=$2 new=$3 claim=$4
  local mut="$WORK/mut-$name"
  mkdir -p "$mut/src/network"
  cp src/network/SegmentPlan.h "$mut/src/network/SegmentPlan.h"
  if ! mutate "$mut/src/network/SegmentPlan.h" "$old" "$new"; then
    echo "FAIL mutation '$name' matched nothing -- the pattern is stale, not the code"
    status=1
    return
  fi
  if ! compile "$mut/plan" "$mut" "$MUT_FLAGS" >/dev/null 2>"$mut/compile.log"; then
    echo "FAIL mutation '$name' does not compile: $claim"
    sed -n '1,12p' "$mut/compile.log"
    status=1
    return
  fi
  if "$mut/plan" >"$mut/run.log" 2>&1; then
    echo "FAIL mutation '$name' survived: $claim"
    tail -3 "$mut/run.log"
    status=1
    return
  fi
  MUTATED=$((MUTATED + 1))
  echo "ok   mutation '$name' caught: $claim"
}

run_mutation range-overflow-ignored \
  "if (parsed > (UINT64_MAX - static_cast<uint64_t>(*cursor - '0')) / 10ULL) return false;" \
  "if (false) return false;" \
  "a hostile Content-Range can wrap into a plausible small offset"

run_mutation range-total-unchecked \
  "&& first <= last && last < total;" \
  "&& first <= last;" \
  "last >= total is accepted, so the plan trusts an impossible resource size"

run_mutation range-wrong-start \
  "if (first != askedFrom) return Answer::BadRange;" \
  "" \
  "a 206 whose interval is not the one asked for is written at the wrong file offset"

run_mutation range-length-lie \
  "if (hasLength && declaredLength != last - first + 1) return Answer::BadRange;" \
  "" \
  "a Content-Length disagreeing with Content-Range is believed"

run_mutation ignored-range-believed \
  "return askedFrom == 0 ? Answer::Full : Answer::IgnoredRange;" \
  "return Answer::Full;" \
  "a server that ignores Range is still handed parallel segments"

run_mutation size-unknown-parallelised \
  "plan.reason = Stop::SizeUnknown;" \
  "plan.reason = Stop::None;" \
  "a resource with no known length gets a segment plan"

run_mutation no-psram-parallelised \
  "if (!caps.psram) return bySocket > 1 ? 1 : bySocket;" \
  "if (false) return bySocket;" \
  "the ESP32-C3 baseline opens several TLS sessions it cannot hold"

run_mutation memory-gate-ignored \
  "if (!caps.memoryOk) return 0;" \
  "" \
  "a failed hasMemoryForTls() preflight no longer stops extra connections"

run_mutation reserve-ignored \
  "if (caps.internalLargest < static_cast<uint64_t>(limits.internalReserve) + extra * limits.sessionInternalBytes) {" \
  "if (false) {" \
  "the 45 KB-class panel DMA block is no longer held back from segments"

run_mutation tail-not-folded \
  "if (tail.length < minSegmentBytes) {" \
  "if (false) {" \
  "a rounding remainder buys its own TLS handshake"

run_mutation minspan-while-removed \
  "while (count > 1 && size / count < minSegmentBytes) --count;" \
  "" \
  "four connections open on a file whose quarters are below the worth-it floor"

run_mutation clamp-removed \
  "if (wanted > affordable) wanted = affordable;" \
  "" \
  "the plan ignores what the heap can actually afford"

run_mutation hole-clamp-removed \
  "covered += got > segments[i].length ? segments[i].length : got;" \
  "covered += got;" \
  "one leg's surplus hides another leg's hole and a file with card data in it is published"

run_mutation hole-underflow \
  "return covered > size ? 0 : size - covered;" \
  "return size - covered;" \
  "a short transfer reports a colossal gap and the caller's zero test can go either way"

if [ "$status" -ne 0 ]; then
  echo "download engine policy suite: FAILED"
else
  echo "download engine policy suite: ${MUTATED} mutations caught, suite green on the shipped header"
fi
exit "$status"
