#pragma once

#include <EpdFontFamily.h>

#include <cstdint>
#include <map>

#include "GfxFontMap.h"

class FontDecompressor;
class SdCardFont;
class TtfEpdFont;

class FontCacheManager {
 public:
  FontCacheManager(const GfxFontMap<int, EpdFontFamily>& fontMap, const GfxFontMap<int, SdCardFont*>& sdCardFonts,
                   const GfxFontMap<int, TtfEpdFont*>& ttfFonts);

  void setFontDecompressor(FontDecompressor* d);

  void clearCache();
  // Release every rebuildable font cache while keeping the fonts loaded:
  //   * SD (.cpfont): mini glyph/kern arenas, ligature tables, overflow
  //     rings, advance tables (SdCardFont::releaseResidentCaches).
  //   * TTF (vector): byte arenas, glyph tables, and the lazy bold/italic
  //     FreeType faces (TtfEpdFont::releaseResidentCaches).
  // Everything faults back in on demand. For heap-critical transitions (e.g.
  // web-server + WiFi startup, image decode, dictionary, sleep).
  using ReleaseCallback = void (*)(void* ctx);
  void setReleaseCallback(ReleaseCallback cb, void* ctx) {
    releaseCb_ = cb;
    releaseCtx_ = ctx;
  }
  void releaseSdFontCaches();
  void prewarmCache(int fontId, const char* utf8Text, uint8_t styleMask = 0x0F, bool accumulate = true);
  void logStats(const char* label = "render");
  void resetStats();
  bool canIdlePrewarm(int fontId) const;
  bool needsPrewarmScan(int fontId) const;

  // Scan-mode API: called by GfxRenderer::drawText() during scan pass
  bool isScanning() const;
  void recordText(const char* text, int fontId, EpdFontFamily::Style style);
#ifdef ENABLE_CHINESE_VERSION
  // Records a codepoint that no registered face can render. The original
  // Chinese-only entry point stays as a wrapper for older callers/tests.
  void reportMissingCodepoint(int fontId, uint32_t codepoint, EpdFontFamily::Style style = EpdFontFamily::REGULAR);
  void reportMissingChineseCodepoint(int fontId, uint32_t codepoint);
  uint32_t consumeMissingChineseCodepoint();
  // Copies up to `capacity` distinct missing codepoints and clears the list.
  // Blind: it hands back whatever was recorded, however old (the reader uses it
  // to annotate a page it is rendering right now, where age does not matter).
  uint8_t consumeMissingCodepoints(uint32_t* out, uint8_t capacity);
  // Same, but only for entries that are still missing *now*: the entry must have
  // been recorded under the current coverage epoch (so the face set it was
  // measured against is the one registered today) and no registered face may
  // cover it. Everything else is dropped. This is what the "download fonts?"
  // prompt must use: a codepoint noticed only because the UI faces were released
  // for networking (NetworkStartup::prepare() -> releaseLoadedFont()) must not
  // survive the restore that follows in the same main-loop pass.
  uint8_t consumeStillMissing(uint32_t* out, uint8_t capacity);
  void clearMissingCodepoints();
  bool hasMissingCodepoint() const { return missingCodepointCount_ != 0; }
  // Called by GfxRenderer on every registered face-set change (insertFont /
  // removeFont). Bumping the epoch here -- at the only place the map is mutated,
  // not at each release call site -- is what makes "a queue entry cannot outlive
  // the face set it was recorded under" a property of the data instead of a
  // rule callers have to remember.
  void noteFontMapChanged() { ++coverageEpoch_; }
  uint32_t coverageEpoch() const { return coverageEpoch_; }
#endif

  // The FontDecompressor pointer, needed by GfxRenderer::getGlyphBitmap()
  FontDecompressor* getDecompressor() const { return fontDecompressor_; }

  // RAII scope for two-pass prewarm pattern
  class PrewarmScope {
   public:
    explicit PrewarmScope(FontCacheManager& manager);
    ~PrewarmScope();
    void endScanAndPrewarm();
    PrewarmScope(PrewarmScope&& other) noexcept;
    PrewarmScope& operator=(PrewarmScope&&) = delete;
    PrewarmScope(const PrewarmScope&) = delete;
    PrewarmScope& operator=(const PrewarmScope&) = delete;

   private:
    FontCacheManager* manager_;
    bool active_ = true;
  };
  PrewarmScope createPrewarmScope();

 private:
  ReleaseCallback releaseCb_ = nullptr;
  void* releaseCtx_ = nullptr;
  const GfxFontMap<int, EpdFontFamily>& fontMap_;
  const GfxFontMap<int, SdCardFont*>& sdCardFonts_;
  // Read only when CROSSPOINT_VECTOR_FONTS is on (PSRAM boards).
  [[maybe_unused]] const GfxFontMap<int, TtfEpdFont*>& ttfFonts_;
  FontDecompressor* fontDecompressor_ = nullptr;

  enum class ScanMode : uint8_t { None, Scanning };
  ScanMode scanMode_ = ScanMode::None;

  // A render pass touches at most a handful of font ids. Codepoints are packed
  // with a compact font slot and resolved style, then grouped for prewarming.
  static constexpr uint8_t MAX_SCAN_FONTS = 4;
  static constexpr uint16_t MAX_SCAN_CODEPOINTS = 512;
  static constexpr uint8_t SCAN_STYLE_SHIFT = 21;
  static constexpr uint8_t SCAN_FONT_SHIFT = SCAN_STYLE_SHIFT + 2;
  static constexpr uint32_t SCAN_CODEPOINT_MASK = (1U << SCAN_STYLE_SHIFT) - 1;
  static constexpr uint8_t SCAN_GROUP_COUNT = MAX_SCAN_FONTS * 4;

  uint8_t resolveScanStyle(int fontId, EpdFontFamily::Style style) const;
  int scanFontIds_[MAX_SCAN_FONTS] = {};
  uint32_t scanCodepoints_[MAX_SCAN_CODEPOINTS + 1] = {};
  uint16_t scanGroupCounts_[SCAN_GROUP_COUNT] = {};
  uint16_t scanCodepointCount_ = 0;
  uint8_t scanFontCount_ = 0;
  bool scanOverflowWarned_ = false;
#ifdef ENABLE_CHINESE_VERSION
  static constexpr uint8_t MAX_MISSING_CODEPOINTS = 4;
  // The style is kept because the recorder had it: a codepoint can be covered in
  // one design and absent in another, so re-validating with REGULAR would keep a
  // stale bold-only miss alive. The epoch says which face set produced it.
  struct MissingCodepoint {
    uint32_t codepoint = 0;
    EpdFontFamily::Style style = EpdFontFamily::REGULAR;
    uint32_t epoch = 0;
  };
  MissingCodepoint missingCodepoints_[MAX_MISSING_CODEPOINTS] = {};
  uint8_t missingCodepointCount_ = 0;
  // Starts at 0; every boot re-registers the faces, so the first recorded entry
  // already carries a non-zero epoch.
  uint32_t coverageEpoch_ = 0;
  // The single definition of "no registered face covers this codepoint".
  // reportMissingCodepoint() and consumeStillMissing() both go through it, so the
  // answer cannot differ between recording time and decision time.
  bool anyRegisteredFaceCovers(uint32_t codepoint, EpdFontFamily::Style style) const;
#endif
};
