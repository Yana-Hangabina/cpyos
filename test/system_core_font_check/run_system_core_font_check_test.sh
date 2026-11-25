#!/usr/bin/env bash
# Host check for the installed-core rule (src/SystemCoreFontCheck.h).
#
# The rule answers two questions that were both wrong on shipped firmware: does this
# device have a usable reading core, and may the installer overwrite the file on the
# card? An unchecked marker write made a good face read as absent (tofu for characters
# the partition carries); a size-only comparison made the installer delete the user's
# downloaded 8,105 pack. The test enumerates all 128 fact combinations, and every
# mutation below re-creates one of those mistakes to prove the pin is load-bearing.
#
# The mutations run against a copy. The original header is hashed before and after so
# a broken patch can never leave a marker behind in the tree of record.
set -euo pipefail

cd "$(dirname "$0")/../.."

HEADER=src/SystemCoreFontCheck.h
OUT=${TMPDIR:-/tmp}/system_core_font_check_host_test
MUTDIR=${TMPDIR:-/tmp}/system_core_font_check_mut
BEFORE=$(shasum -a 256 "$HEADER" | awk '{print $1}')

g++ -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined -I src \
    -o "$OUT" test/system_core_font_check/CoreCheckTest.cpp
"$OUT"

rm -rf "$MUTDIR"
mkdir -p "$MUTDIR"

mutate() {  # mutate.py <needle> <replacement>
  python3 - "$MUTDIR/SystemCoreFontCheck.h" "$1" "$2" <<'PY'
import sys
path, needle, replacement = sys.argv[1], sys.argv[2], sys.argv[3]
src = open(path).read()
if src.count(needle) != 1:
    sys.exit("mutation needle missing or ambiguous (%d occurrences): %s" % (src.count(needle), needle))
open(path, 'w').write(src.replace(needle, replacement))
PY
}

run_mutation() {  # run_mutation <name>
  local name=$1
  cp "$HEADER" "$MUTDIR/SystemCoreFontCheck.h"
  shift
  mutate "$1" "$2"
  if g++ -std=c++20 -O1 -Wall -Wextra -I "$MUTDIR" \
       -o "${MUTDIR}/test" test/system_core_font_check/CoreCheckTest.cpp > /dev/null 2>&1; then
    if "${MUTDIR}/test" > /dev/null 2>&1; then
      echo "FAIL: the ${name} mutation was not detected"
      exit 1
    fi
  else
    echo "FAIL: the ${name} mutation did not compile"
    exit 1
  fi
  echo "PASS: ${name} mutation detected"
}

# 1. The original bug shape: a matching size is treated as proof the face is ours,
#    so a downloaded 8,105 pack gets certified and then overwritten.
run_mutation "size-only trust" \
  '  if (!facts.sizeMatches) return Verdict::ForeignSize;' \
  '  if (!facts.sizeMatches) return Verdict::NotInstalled;'

# 2. Same-length foreign content certified from the size alone.
run_mutation "same-size foreign content" \
  '  if (!facts.contentMatches) return Verdict::ForeignContent;' \
  '  if (!facts.contentMatches && false) return Verdict::ForeignContent;'

# 3. The installer allowed to rewrite a face it just identified as foreign.
run_mutation "overwrite a foreign face" \
  '  return verdict == Verdict::NotInstalled || verdict == Verdict::Unreadable;' \
  '  return verdict == Verdict::NotInstalled || verdict == Verdict::Unreadable ||
         verdict == Verdict::ForeignSize;'

# 4. Repairing the marker without checking the bytes.
run_mutation "repair without verification" \
  '  if (!facts.contentReadable) return Verdict::Unreadable;' \
  '  if (!facts.contentReadable) return Verdict::RepairMarker;'

AFTER=$(shasum -a 256 "$HEADER" | awk '{print $1}')
if [ "$BEFORE" != "$AFTER" ]; then
  echo "FAIL: the mutation harness modified $HEADER"
  exit 1
fi
echo "PASS: $HEADER untouched by the harness (sha256 $BEFORE)"
