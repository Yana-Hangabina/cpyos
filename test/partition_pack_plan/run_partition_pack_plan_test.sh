#!/bin/sh
# Host regression for the shared data-pack write policy.
#
#   src/network/PartitionPackPlan.h  -- which ranges may be erased, and how far
#
# The header is pure, so this compiles the shipped file itself; a copy would let the rule
# and its test drift, which is exactly how the reserved bytes at spiffs+0x80000 would get
# written some day.
#
# Each mutation removes one rule and must turn the suite red. Two silent-green shapes are
# refused outright (both have bitten this tree):
#   * a patch that does not modify the file at all        -- caught by cmp
#   * a patch that lands somewhere else in the file        -- caught by the marker grep
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
HEADER_REL="src/network/PartitionPackPlan.h"
CXX=${CXX:-g++}
BUILD_DIR=$(mktemp -d "${TMPDIR:-/tmp}/partition-pack-plan-test.XXXXXX")
trap 'rm -rf "$BUILD_DIR"' EXIT HUP INT TERM

run_suite() {
  out=$1
  root=$2
  mkdir -p "$(dirname "$out")"
  "$CXX" -std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$root/src" -o "$out" "$SCRIPT_DIR/PartitionPackPlanTest.cpp"
  "$out"
}

echo "== shipped policy =="
run_suite "$BUILD_DIR/real" "$REPO_ROOT"

# patch <file> <python-body>: applied to a *copy*, marker-verified afterwards.
patch_file() {
  file=$1
  body=$2
  python3 - "$file" <<PY
import pathlib, sys
path = pathlib.Path(sys.argv[1])
text = path.read_text(encoding='utf-8')
$body
PY
}

mutate() {
  label=$1
  marker=$2
  body=$3
  dir="$BUILD_DIR/m_$(printf '%s' "$label" | tr -cd '[:alnum:]')"
  mkdir -p "$dir/src/network"
  cp "$REPO_ROOT/$HEADER_REL" "$dir/$HEADER_REL"
  patch_file "$dir/$HEADER_REL" "$body"
  if cmp -s "$dir/$HEADER_REL" "$REPO_ROOT/$HEADER_REL"; then
    echo "FAIL: '$label' did not modify $HEADER_REL; the run below would pass vacuously" >&2
    exit 1
  fi
  if ! grep -qF "$marker" "$dir/$HEADER_REL"; then
    echo "FAIL: '$label' did not land where intended (missing '$marker')" >&2
    exit 1
  fi
  echo "== mutation: $label (must fail) =="
  if run_suite "$dir/bin" "$dir" >"$dir/log" 2>&1; then
    echo "FAIL: mutation '$label' was not detected" >&2
    cat "$dir/log" >&2
    exit 1
  fi
  grep -c '^FAIL line' "$dir/log" | sed 's/^/   detected by /'
}

mutate "reserved hole ignored" "XM-NOHOLE" '
text = text.replace(
    "  if (crosses(offset, end, reservedOffset, reservedBytes)) return {Problem::ReservedHole, end};",
    "  /* XM-NOHOLE */ (void)reservedOffset; (void)reservedBytes;",
    1)
path.write_text(text, encoding="utf-8")'

mutate "limit no longer bounds the erase" "XM-NOLIMIT" '
text = text.replace(
    "  if (end > limit) return {Problem::ErasePastLimit, end};",
    "  /* XM-NOLIMIT */ (void)limit;",
    1)
path.write_text(text, encoding="utf-8")'

mutate "partition bound dropped" "XM-NOPARTITION" '
text = text.replace(
    "  if (size == 0 || offset > partitionSize || size > partitionSize - offset) {",
    "  if (size == 0 || offset > partitionSize) {  // XM-NOPARTITION",
    1)
path.write_text(text, encoding="utf-8")'

mutate "erase rounding dropped" "XM-NOROUND" '
text = text.replace(
    "  return offset + ((size + (kSectorBytes - 1)) & ~(kSectorBytes - 1));",
    "  return offset + size;  // XM-NOROUND",
    1)
path.write_text(text, encoding="utf-8")'

echo "partition_pack_plan: all checks and mutations passed"