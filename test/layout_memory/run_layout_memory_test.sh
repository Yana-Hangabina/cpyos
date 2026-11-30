#!/usr/bin/env bash
# Host regression for the layout working-set policy ("no transient, no content
# threshold, no degraded typography" on PSRAM targets).
#
# It compiles the shipped parser/layout sources three times against the bare-g++
# stubs used by test/layout_m6:
#
#   bounded    production no-PSRAM shape (no define)
#   unbounded  production PSRAM shape (-DCROSSPOINT_LAYOUT_UNBOUNDED)
#   mutant     the unbounded build with the 750-word soft flush restored by sed
#
# and asserts on what each build reports:
#   * every build's own unit checks pass (refusal/fallback/determinism/words);
#   * the short chapter is byte-identical in all three (normal content unchanged);
#   * the long single paragraph differs between bounded and unbounded, and the
#     mutant reproduces the bounded result exactly -- so the difference is the
#     threshold, not allocator noise;
#   * the unbounded long paragraph HOLDS a much larger working set through the
#     layout pool (peak > 100 KB) while the bounded/mutant builds stay windowed
#     (< 60 KB). That is the mechanism: the whole paragraph lives in the layout
#     pool instead of being cut to fit the internal heap.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${TMPDIR:-/tmp}/layout_memory_build"
CXX="${CXX:-g++}"
CC="${CC:-cc}"

INCLUDES=(
  -I"$ROOT/test/layout_m2/stubs"
  -I"$ROOT/test/chapter_html_slim_parser/stubs"
  -I"$ROOT/lib"
  -I"$ROOT/lib/Epub"
  -I"$ROOT/lib/Epub/Epub"
  -I"$ROOT/lib/Epub/Epub/parsers"
  -I"$ROOT/lib/Epub/Epub/css"
  -I"$ROOT/lib/Epub/Epub/blocks"
  -I"$ROOT/lib/EpdFont"
  -I"$ROOT/lib/Utf8"
  -I"$ROOT/lib/Memory"
  -I"$ROOT/lib/Serialization"
  -I"$ROOT/lib/MiniBidi"
  -I"$ROOT/lib/FsHelpers"
  -I"$ROOT/lib/XmlParserUtils"
  -I"$ROOT/lib/Logging"
  -I"$ROOT/lib/Callbacks"
  -I"$ROOT/lib/Diagnostics"
  -I"$ROOT/src"
)

COMMON_SOURCES=(
  "$ROOT/test/layout_memory/LayoutMemoryTest.cpp"
  "$ROOT/test/host_stubs/CallbackStubs.cpp"
  "$ROOT/lib/Memory/LayoutMemory.cpp"
  "$ROOT/test/chapter_html_slim_parser/UpstreamParserLinkStubs.cpp"
  "$ROOT/lib/Epub/Epub/Page.cpp"
  "$ROOT/lib/Epub/Epub/blocks/TextBlock.cpp"
  "$ROOT/lib/MiniBidi/BidiUtils.cpp"
  "$ROOT/lib/Epub/Epub/css/CssParser.cpp"
  "$ROOT/lib/Epub/Epub/CjkBreaks.cpp"
  "$ROOT/lib/Epub/Epub/WordStore.cpp"
  "$ROOT/lib/Epub/Epub/converters/ImageDimsProbe.cpp"
  "$ROOT/lib/Utf8/Utf8.cpp"
  "$ROOT/lib/Epub/Epub/ParsedText.cpp"
)

mkdir -p "$BUILD"

echo "== compiling minibidi"
"$CC" -std=c11 -O1 -c "$ROOT/lib/MiniBidi/minibidi.c" -o "$BUILD/minibidi.o"

build_one() {
  local name="$1"
  shift
  echo "== building layout_memory ($name)"
  "$CXX" -std=c++20 -O1 -g "${INCLUDES[@]}" "$@" -o "$BUILD/$name" \
    "${COMMON_SOURCES[@]}" \
    "$ROOT/lib/Epub/Epub/parsers/ChapterHtmlSlimParser.cpp" \
    "$BUILD/minibidi.o" -lexpat
}

MUTANT_DIR="$BUILD/mutant_src"
mkdir -p "$MUTANT_DIR"
sed 's/static_cast<size_t>(-1)/750/g' \
  "$ROOT/lib/Epub/Epub/parsers/ChapterHtmlSlimParser.cpp" > "$MUTANT_DIR/ChapterHtmlSlimParser.cpp"

build_one bounded
build_one unbounded -DCROSSPOINT_LAYOUT_UNBOUNDED
# e4plus shape: no compile-time define, PSRAM discovered at runtime.
build_one runtime -I"$ROOT/test/layout_memory/caps_stub"
# Same shape with a pool too small for a 5000-word block: the resource guard
# (not a content rule) must fall back to the bounded window.
build_one guard -I"$ROOT/test/layout_memory/caps_stub_small"
echo "== building layout_memory (mutant: 750-word window restored inside the unbounded build)"
"$CXX" -std=c++20 -O1 -g "${INCLUDES[@]}" -DCROSSPOINT_LAYOUT_UNBOUNDED \
  -DCROSSPOINT_LAYOUT_BUDGET_WORDS=0 -o "$BUILD/mutant" \
  "${COMMON_SOURCES[@]}" \
  "$MUTANT_DIR/ChapterHtmlSlimParser.cpp" \
  "$BUILD/minibidi.o" -lexpat

run_one() {
  local name="$1"
  local out
  if ! out="$("$BUILD/$name")"; then
    echo "FAIL: $name exited non-zero" >&2
    echo "$out" >&2
    exit 1
  fi
  echo "$out"
}

BOUNDED_LINE="$(run_one bounded)"
UNBOUNDED_LINE="$(run_one unbounded)"
RUNTIME_LINE="$(run_one runtime)"
GUARD_LINE="$(run_one guard)"
MUTANT_LINE="$(run_one mutant)"
printf '%s\n%s\n%s\n%s\n%s\n' "$BOUNDED_LINE" "$UNBOUNDED_LINE" "$RUNTIME_LINE" "$GUARD_LINE" "$MUTANT_LINE"

field() {
  # field <line> <NAME=>
  printf '%s\n' "$1" | tr ' ' '\n' | sed -n "s/^$2//p"
}

fail=0
require_eq() {
  local what="$1" a="$2" b="$3"
  if [ "$a" != "$b" ]; then
    echo "FAIL: $what ($a != $b)" >&2
    fail=1
  fi
}
require_gt() {
  local what="$1" a="$2" b="$3"
  if [ "$a" -le "$b" ]; then
    echo "FAIL: $what ($a <= $b)" >&2
    fail=1
  fi
}
require_lt() {
  local what="$1" a="$2" b="$3"
  if [ "$a" -ge "$b" ]; then
    echo "FAIL: $what ($a >= $b)" >&2
    fail=1
  fi
}

for line in "$BOUNDED_LINE" "$UNBOUNDED_LINE" "$RUNTIME_LINE" "$GUARD_LINE" "$MUTANT_LINE"; do
  require_eq "unit checks" "$(field "$line" UNIT=)" "ok"
  require_eq "long paragraph word count" "$(field "$line" LONG_WORDS=)" "5000"
done
require_eq "runtime build uses the unbounded path" "$(field "$RUNTIME_LINE" MODE=)" "runtime"
require_eq "guard build uses the runtime path" "$(field "$GUARD_LINE" MODE=)" "runtime"

# Normal content must be identical across the three builds: the mechanism only
# removes a content threshold, it does not change ordinary pagination.
SHORT_B="$(field "$BOUNDED_LINE" SHORT=)"
SHORT_U="$(field "$UNBOUNDED_LINE" SHORT=)"
SHORT_M="$(field "$MUTANT_LINE" SHORT=)"
SHORT_R="$(field "$RUNTIME_LINE" SHORT=)"
SHORT_G="$(field "$GUARD_LINE" SHORT=)"
require_eq "short chapter digest (bounded vs guard)" "$SHORT_B" "$SHORT_G"
require_eq "short chapter digest (bounded vs unbounded)" "$SHORT_B" "$SHORT_U"
require_eq "short chapter digest (bounded vs runtime)" "$SHORT_B" "$SHORT_R"
require_eq "short chapter digest (bounded vs mutant)" "$SHORT_B" "$SHORT_M"

# The long paragraph must change when the threshold goes away, and the mutant
# must put it back exactly. This is what makes the unbounded result meaningful
# rather than "some output".
LONG_B="$(field "$BOUNDED_LINE" LONG=)"
LONG_U="$(field "$UNBOUNDED_LINE" LONG=)"
LONG_M="$(field "$MUTANT_LINE" LONG=)"
LONG_R="$(field "$RUNTIME_LINE" LONG=)"
LONG_G="$(field "$GUARD_LINE" LONG=)"
# A pool too small for the block must produce the bounded window's result: the
# guard is a resource fallback, not a silent truncation.
require_eq "guard falls back to the bounded result" "$LONG_B" "$LONG_G"
# e4plus decides from the runtime pool, not a macro: its digest must equal the
# macro-driven unbounded build, or the two device paths would differ.
require_eq "runtime build matches the unbounded result" "$LONG_U" "$LONG_R"
if [ "$LONG_B" = "$LONG_U" ]; then
  echo "FAIL: the soft-flush threshold made no difference to a 5000-word paragraph" >&2
  fail=1
fi
require_eq "mutant restores the bounded long-paragraph result" "$LONG_B" "$LONG_M"

# Working-set size is the mechanism itself: unbounded holds the whole paragraph
# through the layout pool; bounded/mutant stay at the window.
PEAK_B="$(field "$BOUNDED_LINE" LONG_PEAK=)"
PEAK_U="$(field "$UNBOUNDED_LINE" LONG_PEAK=)"
PEAK_M="$(field "$MUTANT_LINE" LONG_PEAK=)"
PEAK_R="$(field "$RUNTIME_LINE" LONG_PEAK=)"
PEAK_G="$(field "$GUARD_LINE" LONG_PEAK=)"
require_lt "guard long-paragraph working set" "$PEAK_G" 60000
require_gt "runtime long-paragraph working set" "$PEAK_R" 150000
require_lt "bounded long-paragraph working set" "$PEAK_B" 60000
require_lt "mutant long-paragraph working set" "$PEAK_M" 60000
require_gt "unbounded long-paragraph working set" "$PEAK_U" 150000

if [ "$fail" -ne 0 ]; then
  exit 1
fi
echo "PASS: layout working set is pool-routed, unbounded on PSRAM, deterministic, and equivalent for short content"