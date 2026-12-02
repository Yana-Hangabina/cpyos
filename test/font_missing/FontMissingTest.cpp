// Host regression for the missing-glyph coverage epoch.
//
// What is under test is the REAL lib/GfxRenderer/FontCacheManager.cpp, compiled
// against the minimal doubles in stubs/. The behaviour being pinned:
//
//   A codepoint is recorded only when no registered face covers it *at draw
//   time*. The decision to offer the font-extras download happens later and
//   elsewhere (src/main.cpp's maybeOfferFontExtrasForMissingUiGlyph), in the same
//   main-loop pass that font_health::tick() uses to restore the UI faces
//   NetworkStartup::prepare() released for networking. So "missing" recorded
//   while the faces were gone is not evidence of anything once they are back --
//   and on the device that produced this fix (265 reclaims in one log) it raised
//   a "missing characters, download fonts" prompt one line after a successful
//   restore.
//
// consumeStillMissing() answers "is this still missing, under the face set that
// is registered right now": the entry must carry the current coverage epoch AND
// no registered face may cover it. Both gates are tested on their own, because
// each one alone leaves a route to a false prompt.
//
// Run through run_font_missing_test.sh, which also mutates the source.

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>

#include "FontCacheManager.h"
#include "Logging.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void checkImpl(const bool ok, const char* expr, const int line) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  std::printf("FAIL line %d: %s\n", line, expr);
}

template <typename A, typename B>
void checkEqImpl(const A& actual, const B& expected, const char* expr, const int line) {
  ++g_checks;
  if (actual == expected) return;
  ++g_failures;
  std::printf("FAIL line %d: %s\n", line, expr);
}

#define CHECK(cond) checkImpl((cond), #cond, __LINE__)
#define CHECK_EQ(actual, expected) checkEqImpl((actual), (expected), #actual " == " #expected, __LINE__)

// 冥 U+51A5: inside the CJK block, outside the 3,500-glyph core. The codepoint in
// the field report, used throughout so the fixture reads like the bug.
constexpr uint32_t kUncovered = 0x51A5;
// 好 U+597D: inside the 3,500-glyph core, so a normally registered face covers it.
constexpr uint32_t kCovered = 0x597D;

struct Fixture {
  std::map<int, EpdFontFamily> fontMap;
  std::map<int, SdCardFont*> sdFonts;
  std::map<int, TtfEpdFont*> ttfFonts;
  FontCacheManager manager{fontMap, sdFonts, ttfFonts};

  // What GfxRenderer::insertFont() does: mutate the map, then tell the manager
  // the face set changed. Kept as a pair so a test cannot accidentally do only
  // half of it and mistake the missing notification for the other gate.
  void addFace(const int id, std::initializer_list<uint32_t> regular,
               std::initializer_list<uint32_t> bold = {}) {
    fontMap.insert_or_assign(id, EpdFontFamily(regular, bold));
    manager.noteFontMapChanged();
  }
  // What GfxRenderer::removeFont() does (releaseLoadedFont() -> removeFont).
  void removeFace(const int id) {
    if (fontMap.erase(id) == 0) return;
    manager.noteFontMapChanged();
  }
};

uint32_t consumeOne(FontCacheManager& manager, uint8_t* outCount = nullptr) {
  uint32_t codepoints[4] = {};
  const uint8_t count = manager.consumeStillMissing(codepoints, 4);
  if (outCount != nullptr) *outCount = count;
  return count == 0 ? 0 : codepoints[0];
}

// (a) Recorded while the face was absent, then the face comes back -> dropped.
void recordedThenCoveredIsDropped() {
  Fixture f;
  f.addFace(1, {kCovered});
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  CHECK(f.manager.hasMissingCodepoint());

  f.addFace(7, {kUncovered});
  uint8_t count = 0;
  CHECK_EQ(consumeOne(f.manager, &count), 0u);
  CHECK_EQ(count, 0);
}

// (a') The same drop with the epoch held still: were the epoch the only gate, a
// coverage change that arrived without a registry notification would survive.
void coveredWithoutEpochBumpIsDropped() {
  Fixture f;
  f.addFace(1, {kCovered});
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  f.fontMap.insert_or_assign(9, EpdFontFamily({kUncovered}));  // no noteFontMapChanged()
  uint8_t count = 0;
  CHECK_EQ(consumeOne(f.manager, &count), 0u);
  CHECK_EQ(count, 0);
}

// (b) Recorded and still uncovered under the same face set -> kept.
void stillUncoveredSameEpochIsKept() {
  Fixture f;
  f.addFace(1, {kCovered});
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  uint8_t count = 0;
  CHECK_EQ(consumeOne(f.manager, &count), kUncovered);
  CHECK_EQ(count, 1);
  CHECK(!f.manager.hasMissingCodepoint());  // consuming clears the queue
}

// (c) The face set changed (epoch moved) and the codepoint is *still* uncovered:
// the entry is stale, so it is dropped rather than offered from an old measurement.
void staleEntryIsDroppedEvenIfStillUncovered() {
  Fixture f;
  f.addFace(1, {kCovered});
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  f.removeFace(1);  // faces released for networking
  f.addFace(1, {kCovered});  // and restored
  uint8_t count = 0;
  CHECK_EQ(consumeOne(f.manager, &count), 0u);
  CHECK_EQ(count, 0);
}

// (d) Two entries, only one of them covered by what is registered now.
void onlyUncoveredEntrySurvives() {
  // Same epoch, different coverage: this is the coverage gate on its own, so the
  // map is mutated without a notification on purpose (any real face change also
  // moves the epoch; that case is the block below).
  {
    Fixture f;
    f.addFace(1, {});
    f.manager.reportMissingCodepoint(0, kCovered, EpdFontFamily::REGULAR);
    f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
    f.fontMap.insert_or_assign(2, EpdFontFamily({kCovered}));

    uint32_t codepoints[4] = {};
    CHECK_EQ(f.manager.consumeStillMissing(codepoints, 4), 1);
    CHECK_EQ(codepoints[0], kUncovered);
  }
  // The same shape as it happens on the device: a face arrives (epoch moves), and
  // only the codepoint that is still being reported afterwards is re-stamped.
  {
    Fixture f;
    f.addFace(1, {});
    f.manager.reportMissingCodepoint(0, kCovered, EpdFontFamily::REGULAR);
    f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
    f.addFace(2, {kCovered});
    f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);

    uint32_t codepoints[4] = {};
    CHECK_EQ(f.manager.consumeStillMissing(codepoints, 4), 1);
    CHECK_EQ(codepoints[0], kUncovered);
  }
}

// (e) Codepoints nothing can be done about are never queued, and therefore can
// never prompt: controls, soft hyphen, PUA (watermarks), variation selectors,
// zero-width/bidi controls. This behaviour predates the epoch and must survive it.
void invisibleCodepointsAreNeverRecorded() {
  Fixture f;
  f.addFace(1, {kCovered});
  const uint32_t invisible[] = {0x0000, 0x0007, 0x001F, 0x007F, 0x00AD, 0xE000, 0xF8FF,
                                0xFE0F, 0xE0100, 0x200B, 0x200F, 0x202A, 0x202E, 0x2060};
  for (const uint32_t cp : invisible) f.manager.reportMissingCodepoint(0, cp, EpdFontFamily::REGULAR);
  CHECK(!f.manager.hasMissingCodepoint());
  uint8_t count = 0;
  CHECK_EQ(consumeOne(f.manager, &count), 0u);
  CHECK_EQ(count, 0);
}

// (f) A caller with nowhere to put the answer clears the queue instead of leaving
// it to fire again on the next pass.
void capacityZeroOrNullClears() {
  Fixture f;
  f.addFace(1, {kCovered});
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  CHECK_EQ(f.manager.consumeStillMissing(nullptr, 4), 0);
  CHECK(!f.manager.hasMissingCodepoint());

  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  uint32_t codepoints[4] = {};
  CHECK_EQ(f.manager.consumeStillMissing(codepoints, 0), 0);
  CHECK(!f.manager.hasMissingCodepoint());
}

// A miss that keeps being reported must survive epoch changes: otherwise a
// codepoint outside the 3,500-glyph core (this whole feature's reason to exist)
// would go silent after the first reclaim/restore pair, because the release
// bumps the epoch and the record it stamped is then older than the current set.
void restampKeepsALiveMissAcrossEpochChanges() {
  Fixture f;
  f.addFace(1, {kCovered});
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  f.removeFace(1);
  f.addFace(1, {kCovered});
  // The post-restore draw reports it again; this is what re-stamps the entry.
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  uint8_t count = 0;
  CHECK_EQ(consumeOne(f.manager, &count), kUncovered);
  CHECK_EQ(count, 1);
}

// The style recorded at draw time is kept: a glyph present only in the bold
// design is covered for BOLD and uncovered for REGULAR. Dropping the style (the
// old storage) would let a bold-only miss prompt forever, or hide a real one.
void recordedStyleIsHonoured() {
  Fixture f;
  f.addFace(1, {kCovered}, {kUncovered});  // bold-only glyph
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  uint8_t count = 0;
  CHECK_EQ(consumeOne(f.manager, &count), kUncovered);
  CHECK_EQ(count, 1);

  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::BOLD);
  CHECK_EQ(consumeOne(f.manager, &count), 0u);
  CHECK_EQ(count, 0);
}

// Repeating a report must not grow the queue (the prompt takes one codepoint and
// reports it as the reason).
void duplicateReportDoesNotGrowTheQueue() {
  Fixture f;
  f.addFace(1, {kCovered});
  for (int i = 0; i < 5; ++i) f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  uint8_t count = 0;
  CHECK_EQ(consumeOne(f.manager, &count), kUncovered);
  CHECK_EQ(count, 1);
}

// The diagnostic line still fires for a newly recorded miss. It is how field
// reports are read ("missing glyph U+51A5"), so the epoch work must not have
// silenced it.
void diagnosticLogStillFires() {
  Fixture f;
  f.addFace(1, {kCovered});
  const int before = g_fontMissingLogCount;
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  CHECK_EQ(g_fontMissingLogCount, before + 1);
  bool found = false;
  for (int i = 0; i < g_fontMissingLogCount; ++i) {
    if (std::string(g_fontMissingLog[i].message).find("missing glyph U+51A5") != std::string::npos) {
      found = true;
    }
  }
  CHECK(found);
}

// The reader path keeps the blind consume: it annotates a page it is rendering
// right now, where the age of an entry does not matter, and changing it would move
// a different feature.
void blindConsumeIsUnchanged() {
  Fixture f;
  f.addFace(1, {kCovered});
  f.manager.reportMissingCodepoint(0, kUncovered, EpdFontFamily::REGULAR);
  f.addFace(2, {kUncovered});  // now covered, so the still-missing gate would drop it
  uint32_t codepoints[4] = {};
  const uint8_t count = f.manager.consumeMissingCodepoints(codepoints, 4);
  CHECK_EQ(count, 1);
  CHECK_EQ(codepoints[0], kUncovered);
}

// More survivors than the caller's capacity: the cap truncates, it does not
// resurrect dropped entries or overrun the buffer.
void capacityTruncatesSurvivors() {
  Fixture f;
  f.addFace(1, {kCovered});
  f.manager.reportMissingCodepoint(0, 0x4E01, EpdFontFamily::REGULAR);
  f.manager.reportMissingCodepoint(0, 0x4E02, EpdFontFamily::REGULAR);
  uint32_t codepoints[1] = {};
  CHECK_EQ(f.manager.consumeStillMissing(codepoints, 1), 1);
  CHECK(codepoints[0] == 0x4E01 || codepoints[0] == 0x4E02);
}

}  // namespace

int main() {
  recordedThenCoveredIsDropped();
  coveredWithoutEpochBumpIsDropped();
  stillUncoveredSameEpochIsKept();
  staleEntryIsDroppedEvenIfStillUncovered();
  onlyUncoveredEntrySurvives();
  invisibleCodepointsAreNeverRecorded();
  capacityZeroOrNullClears();
  restampKeepsALiveMissAcrossEpochChanges();
  recordedStyleIsHonoured();
  duplicateReportDoesNotGrowTheQueue();
  diagnosticLogStillFires();
  blindConsumeIsUnchanged();
  capacityTruncatesSurvivors();

  std::printf("font missing coverage epoch: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}