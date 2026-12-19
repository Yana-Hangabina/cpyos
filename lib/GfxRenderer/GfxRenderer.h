#pragma once
#include <EpdFontFamily.h>
#include <HalDisplay.h>

#include "../hal/DisplayRefreshContext.h"
#include "UiViewport.h"

namespace BidiUtils {
// Paragraph base direction for the Unicode BiDi algorithm (UAX#9).
// AUTO: scan text for first strong directional character (P2/P3 rules)
// LTR:  force left-to-right paragraph embedding level
// RTL:  force right-to-left paragraph embedding level
enum class BidiBaseDir : signed char { AUTO = -1, LTR = 0, RTL = 1 };
}  // namespace BidiUtils

class FontCacheManager;
class SdCardFont;
class TtfEpdFont;

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "Bitmap.h"
#include "GfxFontMap.h"

namespace glyphBitmap {
struct Frame;
}

// Color representation: uint8_t mapped to 4x4 Bayer matrix dithering levels
// 0 = transparent, 1-16 = gray levels (white to black)
enum Color : uint8_t { Clear = 0x00, White = 0x01, LightGray = 0x05, DarkGray = 0x0A, Black = 0x10 };

// Diagnostic: log every drawText run (font, resolved face, x/y, text) when on.
void gfxSetTextTrace(bool on);
bool gfxTextTraceEnabled();

class GfxRenderer {
 public:
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };

  // UI code is authored in the viewport's design units; reader content and
  // framebuffer operations stay in native logical pixels. The default is
  // Native, so code that predates the contract keeps its old coordinates.
  enum class CoordSpace : uint8_t { Native, Ui };

  // RAII switch for one task. ActivityManager installs the activity's default
  // space around onEnter/loop/render/onExit; mixed surfaces (reader chrome over
  // native text) nest their own scope.
  class ScopedCoordSpace {
   public:
    explicit ScopedCoordSpace(const GfxRenderer& renderer, CoordSpace space = CoordSpace::Native);
    ~ScopedCoordSpace();
    ScopedCoordSpace(const ScopedCoordSpace&) = delete;
    ScopedCoordSpace& operator=(const ScopedCoordSpace&) = delete;

   private:
    const GfxRenderer& renderer_;
    const GfxRenderer* previousOwner_;
    CoordSpace previousSpace_;
  };

  // Theme/panel data for the logical viewport. A zero design size means the
  // theme is authored in native pixels (CPY); a non-zero portrait design size
  // lets one theme adapt to other panels/DPIs.
  void setUiDesignSpec(const ui_viewport::DesignSpec& spec) {
    if (spec.width != uiDesignSpec_.width || spec.height != uiDesignSpec_.height) fullRedrawPending_ = true;
    uiDesignSpec_ = spec;
  }
  ui_viewport::DesignSpec uiDesignSpec() const { return uiDesignSpec_; }
  void setUiScalePercent(uint16_t percent) {
    if (percent != uiScalePercent_) fullRedrawPending_ = true;
    uiScalePercent_ = percent;
  }
  // A viewport change invalidates every retained pixel; the render loop consumes
  // this once before the next activity render and starts from a cleared buffer.
  bool takeFullRedrawRequest() {
    const bool pending = fullRedrawPending_;
    fullRedrawPending_ = false;
    return pending;
  }
  uint16_t uiScalePercent() const { return uiScalePercent_; }
  ui_viewport::Viewport uiViewport() const;
  CoordSpace coordSpace() const;
  bool isUiSpace() const { return coordSpace() == CoordSpace::Ui; }
  int getNativeWidth() const;
  int getNativeHeight() const;

  struct TwoBitPixel {
    bool draw;
    bool state;
  };

  // Map 0=black, 1=dark gray, 2=light gray, 3=white into the active
  // framebuffer plane. Keep every 2-bit renderer on this single table.
  static constexpr TwoBitPixel mapTwoBitPixel(const RenderMode mode, const uint8_t value) {
    if (mode == BW) return {value < 3, true};
#if FREEINK_DEVICE_EEGO_A4
    if (mode == GRAYSCALE_MSB) return {value == 0 || value == 1, true};
    return {value == 0 || value == 2, true};
#else
    if (mode == GRAYSCALE_MSB) return {value == 1 || value == 2, false};
    return {value == 1, false};
#endif
  }

  static constexpr TwoBitPixel mapTwoBitGlyphCoverage(const RenderMode mode, const uint8_t coverage) {
    // Font coverage is 0=white..3=black; bitmap pixels use 0=black..3=white.
    return mapTwoBitPixel(mode, 3 - coverage);
  }

  static constexpr bool framebufferState(const RenderMode mode, const bool state) {
#if FREEINK_DEVICE_EEGO_A4
    return mode == BW ? state : !state;
#else
    (void)mode;
    return state;
#endif
  }

  // Logical screen orientation from the perspective of callers
  enum Orientation {
    Portrait,                  // 480x800 logical coordinates (current default)
    LandscapeClockwise,        // 800x480 logical coordinates, rotated 180° (swap top/bottom)
    PortraitInverted,          // 480x800 logical coordinates, inverted
    LandscapeCounterClockwise  // 800x480 logical coordinates, native panel orientation
  };

 private:
  static constexpr size_t BW_BUFFER_CHUNK_SIZE = 8000;  // 8KB chunks to allow for non-contiguous memory
  static constexpr uint8_t MAX_SYNTHETIC_BOLD_PIXELS = 3;

  // Shared body of the two scaled-glyph entries; `y` is a baseline unless yIsTop.
  bool drawScaledCodepointAt(const EpdFontFamily& fontFamily, uint32_t codepoint, int x, int y, int scale256,
                             EpdFontFamily::Style style, bool black, bool yIsTop) const;

  HalDisplay& display;
  mutable uint8_t* grayscale16Buffer = nullptr;
  RenderMode renderMode;
  mutable bool absoluteGrayPlanes = false;
  bool ditherImagesInBw = false;
  Orientation orientation;
  // The loop updates this flag while the render task reads refresh policy.
  std::atomic<bool> fadingFix;
  mutable uint8_t syntheticBoldPixels = 0;
  uint8_t* frameBuffer = nullptr;
  uint32_t frameBufferLoans = 0;
  // Band-update snapshot: the framebuffer as last pushed to the panel.
  bool bandUpdates_ = false;
  uint8_t* bandSnapshot_ = nullptr;
  // Quarantined windowed scan (see setAreaPushAllowed).
  static bool s_areaPushAllowed_;
  static bool s_localClean_;
  static int s_localCleanMaxPercent;
  // Anti-aliasing for non-glyph art on the 16-level canvas (diagonal lines,
  // arcs, icon masks). The 1-bit path is untouched. CMD:AA flips this so the
  // same screen can be compared on device.
  static bool s_grayAA_;
  // CMD:AASTATS: plotted pixels and destination pixels per primitive, used to
  // keep the AA paths inside the frame budget. Cheap integer increments only.
  static uint32_t s_aaStats_[4];
  // B/W text coverage thresholds. The 2-bit value is 0..3 (2 = 50%); the
  // 4-bit value is a raw nibble 0..15 (10 ~= 50%, 7 ~= the old 25% weight).
  // Reader fast-turn uses the 4-bit face, so it needs the nibble threshold.
  static uint8_t s_bwGlyphThreshold;
  static bool s_grayscaleTextBinary;
  static uint8_t s_grayscaleTextBinaryThreshold4;
  static uint8_t s_bwGlyphThreshold4;
  // Union (physical coords) of the rects driven since the last clean.
  mutable int dirtyX_ = 0;
  mutable int dirtyY_ = 0;
  mutable int dirtyW_ = 0;
  mutable int dirtyH_ = 0;

  uint16_t panelWidth = HalDisplay::DISPLAY_WIDTH;
  uint16_t panelHeight = HalDisplay::DISPLAY_HEIGHT;
  uint16_t panelWidthBytes = HalDisplay::DISPLAY_WIDTH_BYTES;
  uint32_t frameBufferSize = HalDisplay::BUFFER_SIZE;

  // UI viewport data. The active space is per task: the render task and the UI
  // task both install their own scope around an activity, and nested scopes
  // (reader chrome over native text) restore the previous value.
  ui_viewport::DesignSpec uiDesignSpec_{};
  uint16_t uiScalePercent_ = 100;
  // Last viewport the 4bpp canvas was cleared for. A scale change must repaint
  // every pixel; gray pages otherwise keep the previous layout's leftovers in
  // the areas the new page leaves blank.
  bool fullRedrawPending_ = false;
  mutable uint16_t lastGrayScale_ = 0;
  mutable int16_t lastGrayWidth_ = 0;
  mutable int16_t lastGrayHeight_ = 0;
  static thread_local const GfxRenderer* tlsUiOwner_;
  static thread_local CoordSpace tlsUiSpace_;
  int toNativeUi(int value) const;
  int toDesignUi(int value) const;
  int toNativeUiLength(int value) const;
  int toDesignUiLength(int value) const;
  void mapUiRect(int& x, int& y, int& w, int& h) const;
  // One-shot refresh-mode override consumed by the next displayBuffer() call.
  // Lets an activity force e.g. a HALF_REFRESH for a single frame (used by the
  // reading-stats screens) without threading the mode through every render path.
  mutable bool nextRefreshOverridePending = false;
  // True when the pending override came from a 16-level commit. A following gray
  // commit rewrites every line with a gray-capable waveform, so it may drop this
  // override instead of promoting an unrelated later 1-bit page to GC16.
  mutable bool nextRefreshOverrideFromGray = false;
  static inline bool s_readerDuExperiment_ = false;
  mutable uint32_t contentEpoch_ = 0;
  mutable uint32_t presentedEpoch_ = 0xFFFFFFFFu;
  mutable HalDisplay::RefreshMode nextRefreshOverride = HalDisplay::FAST_REFRESH;
  // UI pages run differential GL16, never DU. Even GL16 leaves a little
  // residue over a long chain, so promote every Nth UI push to a FULL GC16
  // sweep. ContinuousReading is excluded: the reader owns its cadence.
  // N defaults to the historical constant; src injects the user's refresh
  // frequency setting via setUiFullRefreshInterval (bounded, never disabled).
  static constexpr uint8_t kUiFastRefreshInterval = 6;
  mutable uint8_t uiFullRefreshInterval = kUiFastRefreshInterval;
  mutable uint8_t uiFastRefreshCount = 0;
  std::vector<uint8_t*> bwBufferChunks;
  GfxFontMap<int, EpdFontFamily> fontMap;
  // Mutable because ensureSdCardFontReady() is const (called from layout code
  // that holds a const GfxRenderer&) but triggers SD card reads and heap
  // allocation inside the SdCardFont objects. Same pragmatic compromise as
  // fontCacheManager_ below.
  mutable GfxFontMap<int, SdCardFont*> sdCardFonts_;
  mutable GfxFontMap<int, uint16_t> sdCardFontScales_;  // fontId -> 8.8 fixed point scale (256=1.0x)
  // TTF (vector) fonts: rebuilt per page by ensureSdCardFontReady(). Mutable for
  // the same reason as sdCardFonts_ (const layout path triggers a rebuild).
  mutable GfxFontMap<int, TtfEpdFont*> ttfFonts_;

  // Mutable because drawText() is const but needs to delegate scan-mode
  // recording to the (non-const) FontCacheManager. Same pragmatic compromise
  // as before, concentrated in a single pointer instead of four fields.
  mutable FontCacheManager* fontCacheManager_ = nullptr;

  // Tiled grayscale strip target. When active, drawPixel()/clearScreen()
  // operate on a caller-owned scratch holding one horizontal band of physical
  // rows [_stripY0, _stripY0 + _stripRows) (panelWidthBytes wide) instead of
  // the shared framebuffer, clipping pixels outside the band. Lets grayscale
  // planes render band-by-band straight to the controller without destroying
  // the BW framebuffer (no storeBwBuffer). Mutable because the render path is
  // const. See beginStripTarget()/endStripTarget().
  mutable uint8_t* _stripBuf = nullptr;
  mutable int _stripY0 = 0;
  mutable int _stripRows = 0;
  mutable bool _stripActive = false;
  mutable int clipLeft_ = 0;
  mutable int clipTop_ = 0;
  mutable int clipRight_ = 32767;
  mutable int clipBottom_ = 32767;

  // Ordered UI fallbacks: optional SD face, then the built-in CJK subset.
  // Resolve the whole string through one face for consistent draw/measure metrics.
  GfxFontMap<int, std::array<int, 2>> fallbackFontMap_;
  // Additive fallback chain for downloaded font-extension packs. Unlike
  // fallbackFontMap_ (exactly two slots owned by the built-in/SD setup), this
  // list only adds candidates: the existing chain stays intact.
  GfxFontMap<int, std::vector<int>> supplementalFontMap_;
  // fontId -> the family it should actually resolve to (see setPreferredFont()).
  GfxFontMap<int, int> preferredFontMap_;
  // The family a font id really resolves to (identity unless rebound). EVERY path that
  // looks a family up -- glyph coverage, metrics, preloading -- must go through this,
  // or a rebound id is laid out with the built-in face and drawn in the SD one.
  int resolveFontFamilyId(int fontId) const;
  // Tells the cache manager that the registered face set changed. Called from
  // insertFont()/removeFont() -- the only two places fontMap is mutated -- so the
  // missing-glyph queue is invalidated by the mutation itself. A codepoint
  // recorded while a face was absent (released for networking, for instance)
  // must not be offered as "download a font" after that face comes back.
  void noteFontRegistryChanged();

  // Resolve a missing-glyph fallback; the high-density profile checks whole-run coverage.
  int resolveTextFontId(int fontId, const char* text, EpdFontFamily::Style style) const;
  // The first id along this id's fallback/supplement chain that is actually
  // registered, or 0. resolveTextFontId() answers with the *requested* face when
  // it cannot find a better one, and that face can have been removed (a font
  // reclaim that outlived its restore) -- drawing then skipped the text in
  // silence, which is the 0.8.4 "labels vanished" report. Callers use this to
  // degrade to a registered face and to raise STR-05 once.
  int firstRegisteredFallback(int fontId, int resolvedFontId) const;
  void noteFontRouteMissing(int fontId) const;
  int getTextWidthRun(int fontId, const char* text, EpdFontFamily::Style style,
                      BidiUtils::BidiBaseDir baseDir) const;
  void drawTextRun(int fontId, int x, int y, const char* text, bool black, EpdFontFamily::Style style,
                   BidiUtils::BidiBaseDir baseDir, int8_t tracking) const;
  bool hasEmojiGlyph(uint32_t cp) const;
  size_t nextEmojiRun(const char* text, size_t len, size_t pos, bool& emoji) const;
  int emojiFontId_ = 0;
  void ensureSdGlyphsResident(int fontId, const char* text, EpdFontFamily::Style style, bool metadataOnly) const;

  void renderChar(const EpdFontFamily& fontFamily, uint32_t cp, int* x, int* y, bool pixelState,
                  EpdFontFamily::Style style) const;
  void freeBwBufferChunks();
  template <Color color>
  void drawPixelDither(int x, int y) const;
  template <Color color>
  void fillArc(int maxRadius, int cx, int cy, int xDir, int yDir) const;
  // 16-level coverage helpers (see GrayCoverage.h). No-ops unless the native
  // gray buffer is active; the 1-bit primitives below stay byte-identical.
  void plotCoverage(int x, int y, float coverage, uint8_t inkLevel) const;
  void drawLineAA(int x1, int y1, int x2, int y2, float halfWidth, bool state) const;
  void drawArcAA(int maxRadius, int cx, int cy, int xDir, int yDir, int lineWidth, bool state) const;
  void fillArcAA(int maxRadius, int cx, int cy, int xDir, int yDir, uint8_t inkLevel) const;
  static uint8_t grayLevelForColor(Color color);
  // Byte-aligned, orientation-specialized rectangle fill. Rotates the rect's
  // two opposing corners into physical-framebuffer space once, then walks each
  // physical row with head-mask / middle memset / tail-mask byte writes — no
  // per-pixel rotation, no per-pixel RMW.
  template <Color color>
  void fillRectImpl(int x, int y, int width, int height) const;
  // Raw plane access for RoundedClipScope's save/restore. Ground truth is the
  // stored bit / nibble, so no render-mode or orientation mapping is re-derived
  // (both come back exactly as they went in). Clip and strip are bypassed; the
  // scope only calls these with on-screen pixels and a non-strip target.
  uint8_t readRawBit(int x, int y) const;
  void writeRawBit(int x, int y, uint8_t bit) const;
  uint8_t readRawGray(int x, int y) const;  // 0xFF when no 16-level buffer
  void writeRawGray(int x, int y, uint8_t level) const;

 public:
  explicit GfxRenderer(HalDisplay& halDisplay)
      : display(halDisplay), renderMode(BW), orientation(Portrait), fadingFix(false) {}
  ~GfxRenderer() {
    cancelGrayscale16();
    freeBwBufferChunks();
    // Release the band snapshot here, never at a mode change: the render task can
    // be inside a push that still holds it (see setBandUpdates).
    if (bandSnapshot_ != nullptr) {
      std::free(bandSnapshot_);
      bandSnapshot_ = nullptr;
    }
  }
  GfxRenderer(const GfxRenderer&) = delete;
  GfxRenderer& operator=(const GfxRenderer&) = delete;
  GfxRenderer(GfxRenderer&&) = delete;
  GfxRenderer& operator=(GfxRenderer&&) = delete;

  static constexpr int VIEWABLE_MARGIN_TOP = 9;
  static constexpr int VIEWABLE_MARGIN_RIGHT = 3;
  static constexpr int VIEWABLE_MARGIN_BOTTOM = 3;
  static constexpr int VIEWABLE_MARGIN_LEFT = 3;

  // Setup
  void begin();  // must be called right after display.begin()
  void insertFont(int fontId, EpdFontFamily font);
  // Clears the font, its SD registration, and only fallback mappings that
  // reference fontId. Coupled to avoid dangling font pointers/ids when callers
  // free the underlying font and forget the renderer-side unregister.
  void removeFont(int fontId) {
    // Coverage first: erase() tells us whether this call really changed the face
    // set, and only a real change may invalidate recorded missing glyphs.
    const bool hadFamily = fontMap.erase(fontId) != 0;
    sdCardFonts_.erase(fontId);
    sdCardFontScales_.erase(fontId);
    std::erase_if(preferredFontMap_,
                  [fontId](const auto& mapping) { return mapping.first == fontId || mapping.second == fontId; });
    for (auto& [primary, fallbacks] : fallbackFontMap_) {
      std::replace(fallbacks.begin(), fallbacks.end(), fontId, 0);
    }
    std::erase_if(fallbackFontMap_, [fontId](const auto& mapping) {
      return mapping.first == fontId || (mapping.second[0] == 0 && mapping.second[1] == 0);
    });
    for (auto& [primary, supplements] : supplementalFontMap_) {
      std::erase(supplements, fontId);
    }
    std::erase_if(supplementalFontMap_,
                  [fontId](const auto& mapping) { return mapping.first == fontId || mapping.second.empty(); });
    if (hadFamily) noteFontRegistryChanged();
  }
  void setFontCacheManager(FontCacheManager* m) { fontCacheManager_ = m; }
  FontCacheManager* getFontCacheManager() const { return fontCacheManager_; }
  using TextGetter = const char* (*)(const void* ctx, uint32_t index);
  void prewarmFallbackText(int fontId, TextGetter getter, const void* ctx, uint32_t textCount,
                           EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  void prewarmFallbackText(int fontId, const char* text, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  bool isFontCacheScanning() const;
  const GfxFontMap<int, EpdFontFamily>& getFontMap() const { return fontMap; }
  // True when this id can actually be drawn. The main loop's font watchdog asks
  // this for the handful of UI roles so a half-built font state repairs itself
  // within a second instead of depending on each release path to restore.
  bool isFontRegistered(int fontId) const { return fontMap.find(fontId) != fontMap.end(); }
  void registerSdCardFont(int fontId, SdCardFont* font) { sdCardFonts_[fontId] = font; }
  void unregisterSdCardFont(int fontId) { removeFont(fontId); }
  void clearSdCardFonts() {
    sdCardFonts_.clear();
    sdCardFontScales_.clear();
  }
  void registerSdCardFontScale(int fontId, uint16_t scale) { sdCardFontScales_[fontId] = scale; }
  void clearSdCardFontScales() { sdCardFontScales_.clear(); }
  uint16_t getSdCardFontScale(int fontId) const {
    auto it = sdCardFontScales_.find(fontId);
    return (it != sdCardFontScales_.end()) ? it->second : 256;
  }
  const GfxFontMap<int, SdCardFont*>& getSdCardFonts() const { return sdCardFonts_; }
  bool isSdCardFont(int fontId) const { return sdCardFonts_.count(fontId) > 0; }
  // TTF (vector) fonts rendered via TtfEpdFont/FreeInkFont. Registered like an
  // ordinary EpdFontFamily (insertFont), plus tracked here so ensureSdCardFontReady()
  // rebuilds their per-page glyph set on demand — the eager analogue of the SD
  // font prewarm. The TtfEpdFont is owned by the caller (SdCardFontSystem).
  void registerTtfFont(int fontId, TtfEpdFont* font) { ttfFonts_[fontId] = font; }
  void unregisterTtfFont(int fontId) { ttfFonts_.erase(fontId); }
  const GfxFontMap<int, TtfEpdFont*>& getTtfFonts() const { return ttfFonts_; }
  // Register size-matched UI fallbacks; the built-in backup survives SD unload.
  void setFallbackFont(int primaryFontId, int fallbackFontId, int backupFontId = 0) {
    fallbackFontMap_[primaryFontId] = {fallbackFontId, backupFontId};
  }
  void clearFallbackFonts() { fallbackFontMap_.clear(); }
  // Append a downloaded font-extension face to the primary id's fallback chain.
  // Does not replace setFallbackFont's entries, so typography and the RTL chain
  // keep working.
  void addSupplementFont(int primaryFontId, int supplementFontId) {
    if (supplementFontId == 0) return;
    auto& chain = supplementalFontMap_[primaryFontId];
    if (std::find(chain.begin(), chain.end(), supplementFontId) == chain.end()) {
      chain.push_back(supplementFontId);
    }
  }
  void clearSupplementFonts() { supplementalFontMap_.clear(); }
  // Rebind which family a font id actually resolves to, leaving fontMap untouched.
  // Read Pico sets this so its whole UI renders in the selected reading family at the
  // UI's own point sizes; without it only the handful of screens that go through
  // uiScaleSpec() get those sizes, and the ~70 that pass UI_10_FONT_ID / UI_12_FONT_ID
  // straight to the renderer keep the built-in faces.
  //
  // Resolving here -- rather than swapping fontMap entries, which insertFont() refuses
  // -- keeps measuring and drawing on one face, because every text and metric path goes
  // through resolveFontFamilyId(). The built-in family stays reachable via this id's
  // fallback entry, so glyphs the SD face lacks still render. Empty by default, so
  // every other target behaves exactly as before.
  void setPreferredFont(int fontId, int preferredFontId) { preferredFontMap_[fontId] = preferredFontId; }
  void clearPreferredFonts() { preferredFontMap_.clear(); }
  // Ensure SD card font glyph data is loaded for the given text. Called from layout code
  // (which holds a const GfxRenderer&) before measuring word widths. Safe to call on non-SD fonts (no-op).
  // styleMask: bitmask of styles to prepare (bit 0=regular, 1=bold, 2=italic, 3=bold-italic).
  void ensureSdCardFontReady(int fontId, const char* utf8Text, uint8_t styleMask = 0x0F) const;
  // Packed variant for the paragraph layout path: each segment holds
  // consecutive NUL-terminated words (WordStore chunks), so a whole paragraph
  // is scanned without materializing per-word strings.
  void ensureSdCardFontReady(int fontId, const char* const* segments, const size_t* segmentLens, size_t segmentCount,
                             bool includeSpace, bool includeHyphen, uint8_t styleMask = 0x0F) const;

  // Orientation control (affects logical width/height and coordinate transforms)
  void setOrientation(const Orientation o) { orientation = o; }
  Orientation getOrientation() const { return orientation; }

  // Fading fix control
  void setFadingFix(const bool enabled) { fadingFix = enabled; }
  // Interval is clamped: a FULL on every push would make system UI unusable,
  // and the periodic sweep must never be turned off entirely on GL16 panels.
  void setUiFullRefreshInterval(const uint8_t interval) { uiFullRefreshInterval = interval < 2 ? 2 : interval; }

  // Screen ops
  int getScreenWidth() const;
  int getScreenHeight() const;
  void tapToLogical(float nx, float ny, int& outX, int& outY) const;
  // Inverse of tapToLogical for the current orientation: normalised touch
  // coordinates that land on the given logical pixel. Used by the serial tap
  // injector so host-driven checks hit the same geometry a finger would.
  void logicalToTap(int lx, int ly, float& nx, float& ny) const;
  void displayBuffer(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH,
                     DisplayRefreshContext context = DisplayRefreshContext::Normal) const;
  // Force the next displayBuffer() to use `mode`, overriding its argument once.
  void requestNextRefresh(const HalDisplay::RefreshMode mode) const {
    nextRefreshOverride = mode;
    nextRefreshOverridePending = true;
    nextRefreshOverrideFromGray = false;
  }
  void clearNextRefreshOverride() const {
    nextRefreshOverridePending = false;
    nextRefreshOverrideFromGray = false;
  }
  void requestNextFullRefresh() const { requestNextRefresh(HalDisplay::FULL_REFRESH); }
  // One-shot: the next displayBuffer(), displayBufferAsync(), displayGrayscaleBase()
  // or commitGrayscale16() call uses `mode` instead of what its caller asked for
  // (a gray commit turns it into a GC16 clean sweep), then the override clears
  // itself. Lets a closing overlay (the control center's refresh tile) or a
  // tap-zone refresh hand a ghost-cleanup waveform to the repaint of whatever
  // screen is underneath, which it cannot reach directly -- including
  // anti-aliased 16-level pages.
  void promoteNextRefresh(const HalDisplay::RefreshMode mode) const { requestNextRefresh(mode); }
  // Non-blocking refresh: starts the waveform and returns so CPU work (e.g.
  // grayscale strip rendering) can overlap the panel's refresh time. The
  // framebuffer must stay untouched until waitRefreshComplete(). Falls back to
  // a blocking refresh when fadingFix is enabled or the panel lacks deferral
  // support. See HalDisplay::displayBufferAsync for the baseline contract.
  void displayBufferAsync(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH,
                          DisplayRefreshContext context = DisplayRefreshContext::Normal) const;
  void waitRefreshComplete() const;
  // Bounding box of the differences against the band snapshot, in physical
  // panel coords. Returns false when the framebuffer matches the snapshot.
  bool computeChangedBand(int* x, int* y, int* w, int* h) const;
  // True when the framebuffer differs from the last presented frame (or no
  // snapshot exists yet). The 16-level path uses it to skip a commit when a
  // render produced an identical frame -- a gray commit always costs a full
  // panel scan, unlike the 1-bit band path.
  bool frameChangedSinceSnapshot() const;
  // Experiment (CMD:DU): let ContinuousReading FAST pushes reach the panel as DU
  // instead of being promoted to GL16. Off by default; UI pages are never DU.
  static void setExperimentalReaderDu(bool on) { s_readerDuExperiment_ = on; }
  static bool experimentalReaderDu() { return s_readerDuExperiment_; }

  // Idle rail release; the main loop calls it once per pass under a try-lock.
  // True when the panel's HV rails were dropped (image stays; next push re-raises).
#if defined(SIMULATOR)
  // The native panel stub has no rails to drop and no scan statistics.
  bool idlePowerTick(uint32_t) const { return false; }
  void takePanelPushStats(uint32_t* frames, uint64_t* us) const {
    if (frames) *frames = 0;
    if (us) *us = 0;
  }
#else
  bool idlePowerTick(uint32_t nowMs) const { return display.idlePowerTick(nowMs); }
  void takePanelPushStats(uint32_t* frames, uint64_t* us) const { display.takePanelPushStats(frames, us); }
#endif
  // Presentation epoch: bumped when the activity (screen) changes. A gray commit
  // may only be skipped when the frame did not change AND we already presented a
  // frame for this screen -- otherwise a preempted paint leaves a stale snapshot
  // and the screen never comes up ("tapping Library does nothing").
  void noteContentSwitch() const { ++contentEpoch_; }
  bool frameUnchangedThisSession() const {
    return presentedEpoch_ == contentEpoch_ && bandSnapshot_ != nullptr && !frameChangedSinceSnapshot();
  }
  // Record the current framebuffer as presented, for the gray-commit path that
  // bypasses displayBuffer().
  void noteFramePresented() const {
    if (bandSnapshot_ != nullptr) std::memcpy(bandSnapshot_, frameBuffer, getBufferSize());
    presentedEpoch_ = contentEpoch_;
  }
  // A band push diffs against bandSnapshot_, which describes the glass, not the
  // screen session. After an activity switch the glass still shows the previous
  // screen while the snapshot may coincidentally match the new framebuffer, so a
  // band push would leave the old screen up (keyboard entry after Home). Only a
  // presentation within the current epoch makes a diff meaningful.
  bool presentedThisSession() const { return presentedEpoch_ == contentEpoch_; }
  // True when displayBufferAsync() genuinely overlaps: panel defers and
  // fadingFix isn't forcing the blocking path. Callers can skip overlap
  // scaffolding (e.g. whole-plane grayscale buffers) when false.
  bool supportsAsyncRefresh() const;
  // True while the display renders inverted (night mode). Grayscale display
  // paths are deliberately disabled while inverted, so callers that defer the
  // B/W base to a gray pass must fall back to a per-page B/W display.
  // Non-inline: the host-test HalDisplay (crosspoint-simulator) lacks
  // isInverted(), and the header is compiled by test targets.
  bool isInverted() const;
  // True when the display can overlap an ordinary B/W refresh with grayscale
  // composition without bypassing a required grayscale base waveform.
  HalDisplay::GrayscaleCapabilities grayscaleCapabilities(
      HalDisplay::GrayscaleMode mode = HalDisplay::GrayscaleMode::Overlay) const;
  // Compatibility queries for Overlay mode.
  bool supportsAsyncGrayscaleBase() const;
  // EXPERIMENTAL: Windowed update - display only a rectangular region
  // void displayWindow(int x, int y, int width, int height) const;
  void invertScreen() const;
  void clearScreen(uint8_t color = 0xFF) const;
  void getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const;

  // Tiled grayscale strip target. While active, drawPixel() and clearScreen()
  // operate on `scratch` (panelWidthBytes * stripRows bytes, holding physical
  // rows [stripY0, stripY0 + stripRows)) instead of the framebuffer; pixels
  // whose physical row falls outside the band are clipped. The clip is applied
  // after the orientation rotate, so it is orientation-agnostic. Used to render
  // grayscale planes band-by-band without a full second buffer.
  void beginStripTarget(uint8_t* scratch, int stripY0, int stripRows) const;
  void endStripTarget() const;

  // Band culling for tiled grayscale. Takes a glyph bounding box in logical
  // screen coords and returns false only when a strip is active AND the box's
  // physical y-extent lies entirely outside the active band, letting callers
  // skip an expensive bitmap decode. Returns true when no strip is active.
  // Corners are rotated to physical, so it is orientation-aware.
  bool glyphIntersectsStrip(int x0, int y0, int x1, int y1) const;

  // Active pixel-write target for raw writers (DirectPixelWriter) that bypass
  // drawPixel for speed. When a strip target is active these return the band
  // scratch plus its physical-row origin and extent; otherwise the full
  // framebuffer ([0, panelHeight)). Writers subtract the origin and clip to the
  // extent, so they honor tiled-grayscale banding without per-pixel method calls.
  uint8_t* getWriteTarget() const { return _stripActive ? _stripBuf : frameBuffer; }
  int getWriteOriginY() const { return _stripActive ? _stripY0 : 0; }
  int getWriteRows() const { return _stripActive ? _stripRows : panelHeight; }

  // Logical-coordinate clip rectangle (scissor). While set, drawPixel() drops
  // pixels outside [x, x+width) x [y, y+height) without logging. Coordinates are
  // logical (pre-rotation), matching what activities pass to draw calls. Prefer
  // ClipScope below; bare setters exist for symmetry with the strip API.
  void clearClipRect() const { setClipRect(0, 0, 32767, 32767); }

  // RAII guard for setClipRect()/clearClipRect(). Restores the clip on scope
  // exit (including early returns), so a forgotten clear can never silently
  // clip a later frame or activity. Non-nesting: it clears on destruction
  // rather than restoring a previous rect (sufficient for the flat use here).
  struct ClipScope {
    const GfxRenderer& renderer;
    const std::array<int, 4> previous;  // native edges; never re-mapped on restore
    ClipScope(const GfxRenderer& r, const int x, const int y, const int width, const int height)
        : renderer(r), previous{r.clipLeft_, r.clipTop_, r.clipRight_, r.clipBottom_} {
      renderer.setClipRect(x, y, width, height);
    }
    ~ClipScope() {
      renderer.clipLeft_ = previous[0];
      renderer.clipTop_ = previous[1];
      renderer.clipRight_ = previous[2];
      renderer.clipBottom_ = previous[3];
    }
    ClipScope(const ClipScope&) = delete;
    ClipScope& operator=(const ClipScope&) = delete;
  };

  // Rounded clip for cards and dialogs. Sets the clip to the rectangle and, on
  // exit, puts back whatever was underneath in the four corner wedges (the
  // pixels outside the corner circles). A rectangular clip cannot express a
  // rounded outline, so square content inside a rounded shell -- a solid
  // selection row, a scrollbar thumb -- otherwise pokes through the corners.
  // Only wedge pixels are saved (a few dozen per corner), and the restore runs
  // after the content, so the shell's own ring/background survives underneath.
  // Create it AFTER the card/dialog background has been painted: those pixels
  // are what the corners return to.
  struct RoundedClipScope {
    // UI scale multiplies the design radius (20 -> 25 at 125%). Keep headroom
    // for the largest themed card and a 2x future scale; the wedge budget is
    // per corner (r^2 * (1 - pi/4) ~= 0.215 r^2).
    static constexpr int kMaxRadius = 32;
    static constexpr int kMaxWedge = 4 * 256;
    RoundedClipScope(const GfxRenderer& r, int x, int y, int width, int height, int radius);
    ~RoundedClipScope();
    RoundedClipScope(const RoundedClipScope&) = delete;
    RoundedClipScope& operator=(const RoundedClipScope&) = delete;

   private:
    const GfxRenderer& renderer_;
    std::array<int, 4> previous_;
    int x_ = 0;
    int y_ = 0;
    int width_ = 0;
    int height_ = 0;
    int radius_ = 0;
    int count_ = 0;
    bool active_ = false;
    std::array<uint8_t, kMaxWedge> ink_{};
    std::array<uint8_t, kMaxWedge> gray_{};
  };

  // Drawing
  // UI drawing clip in logical coordinates; independent of panel orientation.
  std::array<int, 4> getClipRect() const {
    if (!isUiSpace()) return {clipLeft_, clipTop_, clipRight_ - clipLeft_, clipBottom_ - clipTop_};
    const int left = toDesignUi(clipLeft_);
    const int top = toDesignUi(clipTop_);
    return {left, top, toDesignUi(clipRight_) - left, toDesignUi(clipBottom_) - top};
  }
  void setClipRect(int x, int y, int width, int height) const {
    if (isUiSpace()) {
      const int right = toNativeUi(x + width);
      const int bottom = toNativeUi(y + height);
      x = toNativeUi(x);
      y = toNativeUi(y);
      width = right - x;
      height = bottom - y;
    }
    clipLeft_ = x;
    clipTop_ = y;
    clipRight_ = x + width;
    clipBottom_ = y + height;
  }
  void drawPixel(int x, int y, bool state = true) const;
  // Draw glyph ink with clipping and orientation resolved once per glyph.
  void drawGlyphBitmap(const uint8_t* bitmap, int width, int height, const glyphBitmap::Frame& frame, bool twoBit,
                       RenderMode mode, bool state) const;
  void drawLine(int x1, int y1, int x2, int y2, bool state = true) const;
  void drawLine(int x1, int y1, int x2, int y2, int lineWidth, bool state) const;
  void drawArc(int maxRadius, int cx, int cy, int xDir, int yDir, int lineWidth, bool state) const;
  void drawRect(int x, int y, int width, int height, bool state = true) const;
  void drawRect(int x, int y, int width, int height, int lineWidth, bool state) const;
  void drawRoundedRect(int x, int y, int width, int height, int lineWidth, int cornerRadius, bool state) const;
  void drawRoundedRect(int x, int y, int width, int height, int lineWidth, int cornerRadius, bool roundTopLeft,
                       bool roundTopRight, bool roundBottomLeft, bool roundBottomRight, bool state) const;
  void maskRoundedRectOutsideCorners(int x, int y, int width, int height, int radius, Color color = Color::White) const;
  void fillRect(int x, int y, int width, int height, bool state = true) const;
  void fillRectDither(int x, int y, int width, int height, Color color) const;
  // 1-bit approximation of a background tone: ink level 1..15 (0 = nothing,
  // 15 = solid). Cheap vertical stripes rather than per-pixel dithering; a book
  // background this renderer can honour is light, so the coarse steps suffice.
  void fillRectShade(int x, int y, int width, int height, uint8_t level) const;
  // Modal scrim that FADES the covered area instead of darkening it: one pixel
  // in four keeps its ink, the rest goes to white (both planes, same 2x2 grid,
  // in physical space so it needs no per-pixel rotation). Adding black can only
  // darken -- 12.5 % read as a busy speckle, 25 % as a grey slab -- whereas
  // erasing pushes the page back to a quarter of its ink, so the modal card
  // (white, 2 px outline) is what the eye lands on and the panel has less to
  // ghost, not more.
  void fillRectScrim(int x, int y, int width, int height) const;
  void fillRoundedRect(int x, int y, int width, int height, int cornerRadius, Color color) const;
  void fillRoundedRect(int x, int y, int width, int height, int cornerRadius, bool roundTopLeft, bool roundTopRight,
                       bool roundBottomLeft, bool roundBottomRight, Color color) const;
  void drawImage(const uint8_t bitmap[], int x, int y, int width, int height) const;
  void drawIcon(const uint8_t bitmap[], int x, int y, int size) const;
  void drawIconInverted(const uint8_t bitmap[], int x, int y, int size) const;
  // Draw a 1-bit mask (row-major, MSB-first) into a destination box with
  // box-filtered coverage. maskInverted selects the freeink::Icon convention
  // (bit 0 = ink); rotate90 is the legacy drawIcon() mapping; mirrorX flips
  // the source horizontally (the swimming duck). On a 1-bit canvas this is the
  // historical nearest-neighbour plot, so callers can use it unconditionally.
  void drawMaskAA(const uint8_t* bits, int srcW, int srcH, int dx, int dy, int dstW, int dstH, bool maskInverted,
                  bool inkBlack, bool rotate90 = false, bool mirrorX = false) const;
  // 16-level anti-aliasing kill switch (CMD:AA). Default on.
  static void setGrayAAEnabled(bool on) { s_grayAA_ = on; }
  static bool grayAAEnabled() { return s_grayAA_; }
  // CMD:AASTATS counters: plotted coverage pixels, icon-mask destination
  // pixels, line/stroke destination pixels, arc destination pixels.
  static uint32_t aaStat(int index) { return index >= 0 && index < 4 ? s_aaStats_[index] : 0; }
  static void clearAAStats() {
    for (auto& value : s_aaStats_) value = 0;
  }
  bool drawBitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, float cropX = 0, float cropY = 0,
                  bool preserveTransparency = false) const;
  bool drawBitmapCropToFill(const Bitmap& bitmap, int x, int y, int width, int height) const;
  bool drawBitmap1Bit(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight) const;
  void preserveImagePolarity(int x, int y, int width, int height) const;
  void fillPolygon(const int* xPoints, const int* yPoints, int numPoints, bool state = true) const;

  // Snapshot / restore a screen-coordinate framebuffer region (byte-aligned in
  // panel memory). readFramebufferRegion returns the bytes written to dst, or
  // 0 when the region is empty, offscreen, or exceeds dstCapacity. Pass the
  // same rectangle to writeFramebufferRegion to restore the saved pixels.
  // Enables partial-repaint patterns (e.g. moving a selection highlight)
  // without re-rendering the whole page.
  size_t readFramebufferRegion(int x, int y, int w, int h, uint8_t* dst, size_t dstCapacity) const;
  void writeFramebufferRegion(int x, int y, int w, int h, const uint8_t* src);

  // Text
  // Page-local guard for synthetic bold. Restores the previous renderer state
  // so EPUB content cannot leak the effect into status bars or other UI.
  class SyntheticBoldScope {
   public:
    SyntheticBoldScope(const GfxRenderer& renderer, const uint8_t pixels)
        : renderer_(renderer), previous_(renderer.syntheticBoldPixels) {
      renderer_.syntheticBoldPixels = pixels <= MAX_SYNTHETIC_BOLD_PIXELS ? pixels : MAX_SYNTHETIC_BOLD_PIXELS;
    }
    ~SyntheticBoldScope() { renderer_.syntheticBoldPixels = previous_; }
    SyntheticBoldScope(const SyntheticBoldScope&) = delete;
    SyntheticBoldScope& operator=(const SyntheticBoldScope&) = delete;

   private:
    const GfxRenderer& renderer_;
    uint8_t previous_;
  };

  // Layout may use advance-only SD font tables; rendered measurement includes kerning and ligatures.
  enum class TextMeasureMode { Layout, Rendered };
  int getTextWidth(int fontId, const char* text, EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                   BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO) const;
  // Optional monochrome emoji face. When set, getTextWidth()/drawText() split a
  // text run at emoji boundaries and use this face only for the emoji segments.
  // The face's own point size is whatever EmojiFont loaded; the wrapper aligns
  // its baseline to the surrounding text. Zero (the default) keeps the old
  // one-font-per-run behaviour byte for byte.
  void setEmojiFont(int fontId) { emojiFontId_ = fontId; }
  int emojiFontId() const { return emojiFontId_; }
  /// True when every codepoint in `text` gets a real glyph from the face
  /// drawText would pick (the same fallback chain, including SD fonts) rather
  /// than the missing-glyph outline. Callers use it to avoid offering text
  /// that would draw as tofu.
  bool canRenderText(int fontId, const char* text, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  /// Pick the one face drawText would use for a whole string. Callers that draw
  /// several lines of one logical text (a comment body, a wrapped caption) use
  /// this once and pass the result to every line, so the fallback chain cannot
  /// choose a different size per line.
  int chooseFontForText(int fontId, const char* text, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const {
    return resolveTextFontId(fontId, text, style);
  }
  void drawCenteredText(int fontId, int y, const char* text, bool black = true,
                        EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                        BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO) const;
  void drawText(int fontId, int x, int y, const char* text, bool black = true,
                EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t tracking = 0) const;
  int getSpaceWidth(int fontId, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  /// Returns the total inter-word advance: fp4::toPixel(spaceAdvance + kern(leftCp,' ') + kern(' ',rightCp)).
  /// Using a single snap avoids the +/-1 px rounding error that arises when space advance and kern are
  /// snapped separately and then added as integers.
  int getSpaceAdvance(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style) const;
  /// Returns kerning plus optional tracking between two adjacent codepoints.
  int getKerning(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style, int8_t tracking = 0) const;
  int getTextAdvanceX(int fontId, const char* text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode mode = TextMeasureMode::Layout) const;
  int getFontAscenderSize(int fontId) const;
  int getLineHeight(int fontId) const;
  int getLineHeight(int fontId, float compression) const;
  std::string truncatedText(int fontId, const char* text, int maxWidth,
                            EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  /// Word-wrap \p text into at most \p maxLines lines, each no wider than
  /// \p maxWidth pixels. Overflowing words and excess lines are UTF-8-safely
  /// truncated with an ellipsis (U+2026).
  std::vector<std::string> wrappedText(int fontId, const char* text, int maxWidth, int maxLines,
                                       EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;

  // Helper for drawing rotated text (90 degrees clockwise, for side buttons)
  void drawTextRotated90CW(int fontId, int x, int y, const char* text, bool black = true,
                           EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  // Drop-cap primitive (layout milestone M6): draws one codepoint scaled by
  // scale256 (256 = 1:1, clamped to 1..4x) at the given baseline, sampling the
  // glyph with bilinear coverage so the 16-level canvas keeps its edge tones.
  // Returns false when the face has no bitmap (a missing glyph stays unrendered
  // and the caller draws the plain character instead).
  bool drawScaledCodepoint(const EpdFontFamily& fontFamily, uint32_t codepoint, int x, int baselineY, int scale256,
                           EpdFontFamily::Style style = EpdFontFamily::REGULAR, bool black = true) const;
  // Same primitive with `topY` anchoring the glyph's ink top instead of its baseline.
  // A drop cap spans several lines: a 3x glyph drawn from the line's baseline would rise
  // two lines above it and collide with whatever precedes the paragraph.
  bool drawScaledCodepointTop(const EpdFontFamily& fontFamily, uint32_t codepoint, int x, int topY, int scale256,
                              EpdFontFamily::Style style = EpdFontFamily::REGULAR, bool black = true) const;
  // Ink box of the same scaled codepoint, so the layout can reserve exactly the space
  // drawScaledCodepoint will cover. False means "no glyph", and no cap is laid out.
  bool getScaledCodepointMetrics(int fontId, uint32_t codepoint, int scale256, EpdFontFamily::Style style,
                                 int& width, int& height) const;
  int getTextHeight(int fontId) const;

  // Grayscale functions
  void setRenderMode(RenderMode mode);
  RenderMode getRenderMode() const { return renderMode; }
  // Grayscale preconditioning settle pass (no-op on X4). The rect overload
  // takes the gray region in LOGICAL screen coordinates and rotates it to the
  // panel; the no-arg overload settles the full frame. Call after the BW base
  // frame is displayed and before the grayscale planes are written.
  void preconditionGrayscale() const;
  void preconditionGrayscale(int x, int y, int w, int h) const;
  // Refresh only the rect [x, x+w) x [y, y+h) in PHYSICAL panel-memory coords
  // (framebuffer row bytes), not logical screen coords. Callers starting from a
  // logical rect rotate it in first. Panels without a windowed push fall back to
  // a full-frame Fast refresh, so callers may use it unconditionally. Used for
  // the reader's per-minute clock tick, where only the status strip changed and
  // the body must not re-drive. On Read Pico the area scan is unsafe, so this
  // degrades to a full-page differential push; `context` still governs whether
  // that push joins the periodic GC16 sweep (the clock passes ContinuousReading
  // so an idle read never flashes mid-page).
  void displayWindow(int x, int y, int w, int h,
                     DisplayRefreshContext context = DisplayRefreshContext::Normal) const;
  // Opt-in band updates for 1-bit screens that repaint the whole surface but
  // change only a strip (keyboard text line / candidates, list focus). While on,
  // displayBuffer() diffs the framebuffer against the last pushed frame and, when
  // the change fits in a small rect, pushes only that rect through the windowed
  // path instead of re-driving the page. The snapshot lives in PSRAM; turning it
  // off frees it. Never used for FULL pushes or grayscale bases.
  void setBandUpdates(bool on);
  bool bandUpdatesEnabled() const { return bandUpdates_; }
  // Global kill switch for the band path (serial CMD:BANDS 0), so a suspected
  // windowed-push problem can be A/B'd on one build. Off = every push is a full
  // page, exactly the pre-band behaviour.
  static void setBandUpdatesSuspended(bool suspended);
  // Bisect switch: still compute the band (and keep the snapshot), but send the
  // pass as a full-page push. Separates "diff/snapshot" problems from "windowed
  // scan" problems.
  static void setBandPushFullPage(bool fullPage);
  // Replace the periodic full-screen GC16 with a GC16 over the rect that has
  // actually changed since the last clean (CMD:CLEAN 1). Off by default: the
  // thresholds and the optics need on-glass comparison first.
  static void setLocalCleanEnabled(bool enabled);
  static bool localCleanEnabled();
  // Largest dirty union (percent of the panel) still cleaned with a rect GC16.
  // Runtime knob for the photo A/B; clamped to 5..100, default 60.
  static void setLocalCleanMaxPercent(int percent);
  static int localCleanMaxPercent();
  // Minimum 2-bit coverage (0..3) that prints ink in BW mode. Default 2 (50%).
  static void setBwGlyphThreshold(uint8_t coverage);
  // Preview-only: threshold glyph coverage to pure ink/blank while drawing on the
  // 16-level canvas. The text-settings sheet uses it to show the reader's 1-bit
  // (fast page turn) result next to the normal 16-level one; nothing else sets it.
  static void setGrayscaleTextBinary(bool enabled, uint8_t threshold4 = 7);
  static bool grayscaleTextBinary();
  static uint8_t grayscaleTextBinaryThreshold4();
  static uint8_t bwGlyphThreshold();
  // Minimum 4-bit nibble (0..15) for a 4-bit face in BW mode. Default 10
  // (~50%); the reader's fast turn uses 7 to keep the old 25% weight.
  static void setBwGlyphThreshold4(uint8_t nibble);
  static uint8_t bwGlyphThreshold4();
  // State dump for CMD:REFRESHMAP: why a pass would be banded, cleaned or full.
  static bool bandUpdatesSuspended();
  uint8_t refreshCounter() const { return uiFastRefreshCount; }
  uint8_t refreshInterval() const { return uiFullRefreshInterval; }
  bool bandModeActive() const { return bandUpdates_; }
  void dirtyUnionRect(int* x, int* y, int* w, int* h) const {
    *x = dirtyX_;
    *y = dirtyY_;
    *w = dirtyW_;
    *h = dirtyH_;
  }
  // The windowed scan (epdiyLcdUpdateArea) is QUARANTINED: repeated area pushes
  // with varying rects crashed the unit (Guru Meditation / double exception,
  // reproduced 2/3 runs; the same workload with full-page pushes is clean). Off
  // by default, so displayPanelWindow() degrades to a full-page push. Only the
  // serial AREATEST harness and an explicit CMD:AREAPUSH 1 re-enable it.
  static void setAreaPushAllowed(bool allowed);
  static bool areaPushAllowed();

  // Refresh accounting for the partial-refresh work (CMD:PUSHSTATS). Counts what
  // actually reached the glass: a full page, a band rect, or nothing because the
  // frame matched the last push. take() returns and clears the counters.
  struct RenderStats {
    uint32_t pagePushes = 0;   // every full-page push (HALF or FULL)
    uint32_t sweepPushes = 0;  // the subset that was a GC16 clean
    uint32_t bandPushes = 0;
    uint32_t cleanPushes = 0;  // local GC16 cleans that replaced a full sweep
    uint32_t skippedPushes = 0;
    uint64_t bandAreaPixels = 0;
    uint64_t pageAreaPixels = 0;
    // Why a pass became GC16: the caller asked for it, nextRefreshOverride
    // promoted it, the periodic UI cadence fired, or a local clean was declined
    // because the dirty union was too large.
    uint32_t fullFromCaller = 0;
    uint32_t fullFromOverride = 0;
    uint32_t fullFromCadence = 0;
    uint32_t fullFromLocalFallback = 0;
  };
  static RenderStats takeRenderStats();
  // Exact windowed push in PHYSICAL coords; never degrades to a full page.
  // Callers must arm the scan watchdog (armScanWatchdog) around it: the area path
  // has no bounded wait inside epdiy, and a scan that never returns would hang
  // the caller on a board with no reset button. Today the reader's minute clock
  // is the only caller; the body must sit outside the rect.
  void displayPanelWindow(int x, int y, int w, int h,
                          DisplayRefreshContext context = DisplayRefreshContext::Normal) const;
  // Display the framebuffer as the base frame for a grayscale overlay that
  // follows (X3: OEM differential base waveform; others: plain display with
  // `fallback`).
  void displayGrayscaleBase(HalDisplay::RefreshMode fallback = HalDisplay::HALF_REFRESH,
                            DisplayRefreshContext context = DisplayRefreshContext::Normal) const;
  bool displayGrayscaleBase(HalDisplay::GrayscaleMode mode,
                            HalDisplay::RefreshMode fallback = HalDisplay::HALF_REFRESH) const;
  void copyGrayscaleLsbBuffers() const;
  void copyGrayscaleMsbBuffers() const;
  void displayGrayBuffer() const;
  // Active input encoding, used when drawing monochrome overlays into planes.
  bool grayPlanesAreAbsolute() const { return absoluteGrayPlanes; }
  // BW pass: draw 2-bit image pixels as a 2x2 ordered dither instead of "any ink
  // is black". Only for pages that get no image grayscale pass (the reader's
  // Black & White image mode), because the gray planes expect every gray image
  // pixel black in the base.
  void setDitherImagesInBw(const bool enabled) { ditherImagesInBw = enabled; }
  bool imagesDitheredInBw() const { return ditherImagesInBw; }

  // Tiled grayscale (X4): stream one band of a plane straight to controller RAM
  // from `scratch` (panelWidthBytes * numRows, physical rows [yStart, yStart+
  // numRows)), bypassing the framebuffer. supportsStripGrayscale() gates use.
  void writeGrayscalePlaneStrip(bool lsbPlane, const uint8_t* scratch, int yStart, int numRows) const;
  bool supportsStripGrayscale() const;
  bool combinesGrayscaleBase() const;
  bool supportsTextOnlyCombinedBase() const;
  bool supportsReaderTransitions() const;
  bool supportsContinuousImageReading() const;
  bool canUseTextTransition() const;
  void cancelGrayscale() const;

  // Water-ripple page turn request (Read Pico only; no-op elsewhere and in the
  // simulator). >0 forward, <0 backward, 0 off; consumed by the next presented
  // frame. Call right before the commit of an ordinary sequential page turn.
  void setPageTurnDirection(int direction) const;
  bool storeBwBuffer();  // Returns true if buffer was stored successfully
  // Restore and free the stored buffer. resyncPanelBaseline rewrites the
  // controller's differential baseline to the restored frame — correct after
  // a grayscale render (the glass matches the stored BW plane), WRONG when
  // the glass shows content painted after the store (overlay chrome): the
  // next differential would treat that content as already erased and leave
  // it on the glass. Such callers pass false so the baseline keeps tracking
  // what was last pushed.
  void restoreBwBuffer(bool resyncPanelBaseline = true);
  // Free a stored buffer without restoring it (the page under it changed).
  void discardStoredBwBuffer() { freeBwBufferChunks(); }
  void cleanupGrayscaleWithFrameBuffer() const;

  // Font helpers
  const uint8_t* getGlyphBitmap(const EpdFontData* fontData, const EpdGlyph* glyph) const;

  // Lend the 48 KB framebuffer's bytes to a memory-hungry phase (chapter
  // builds) WITHOUT freeing the allocation, so it never moves and repeated
  // loans cannot fragment the heap. Between release and restore NOTHING may
  // draw or display — the panel keeps showing its last refreshed image. The
  // lent bytes are published via buildscratch::claim() for consumers like
  // InflateStream. restore returns the buffer white, so the caller must
  // redraw the full screen; it cannot fail (no allocation involved).
  void releaseFrameBufferForBuild();
  bool restoreFrameBufferAfterBuild();
  bool hasFrameBuffer() const { return frameBuffer != nullptr; }
  // Bumped by every loan. A loan returns the buffer white, so a caller that ran code which may lend
  // (e.g. a background chapter-build step) compares this to know the page it drew is gone.
  uint32_t frameBufferLoanCount() const { return frameBufferLoans; }

  // RAII form of the loan above, for blocking build regions with early-return
  // error paths: restores on scope exit (or explicitly via end()). Display the
  // popup/screen the panel should hold BEFORE constructing one. Constructing
  // while the framebuffer is already lent yields an inert loan (nesting-safe).
  class FrameBufferLoan {
   public:
    explicit FrameBufferLoan(GfxRenderer& renderer);
    ~FrameBufferLoan() { end(); }
    void end();
    FrameBufferLoan(const FrameBufferLoan&) = delete;
    FrameBufferLoan& operator=(const FrameBufferLoan&) = delete;

   private:
    GfxRenderer& renderer_;
    bool active_ = false;
  };

  // Low level functions
  uint8_t* getFrameBuffer() const;
  size_t getBufferSize() const;
  uint16_t getDisplayWidth() const { return panelWidth; }
  uint16_t getDisplayHeight() const { return panelHeight; }
  uint8_t getGrayscaleLevels() const;
  bool beginGrayscale16();
  // Start a 16-level pass without clearing the current 1bpp page, so fast UI
  // stays on screen and only a rectangle is redrawn with native grays.
  bool beginGrayscale16FromFrameBuffer();
  // clean=true commits through a full GC16 sweep (periodic/manual clean).
  bool commitGrayscale16(bool clean = false) const;
  // Commit one logical-coordinate rectangle of the native gray front, then
  // force the next full B/W page through GC16 to clear those midtones.
  bool commitGrayscale16Area(int x, int y, int width, int height, bool clean = false) const;
  struct GrayAreaRect {
    int x;
    int y;
    int width;
    int height;
  };
  // Commit several logical rectangles from the same native gray front in one
  // panel pass. Falls back to false when the driver cannot batch them.
  bool commitGrayscale16Areas(const GrayAreaRect* areas, int count, bool clean = false) const;
  // Schedule one GC16 sweep for the next B/W presentation. Used when an
  // activity that left native-gray pixels on the glass is being replaced.
  void requestFullRefreshNext() const;
  void cancelGrayscale16() const;
  // Clear both planes of an OPEN 16-level canvas. A list that has to rebuild its
  // layout repaints the same page a second time; on the 1-bit path that pass
  // starts with clearScreen(), but on the gray path re-beginning the canvas is
  // refused while it is active, so the first pass's rows used to stay visible
  // under the second one (CJK settings labels showed their tails one row higher).
  bool restartGrayscale16Canvas() const;
  bool isGrayscale16Active() const { return grayscale16Buffer != nullptr; }
  // Present a transient overlay (dialog / wait / toast) painted over the
  // current frame. Commits the native-gray front when a 16-level pass is still
  // open, so a dialog over a grayscale page keeps its anti-aliasing and no
  // GC16 black-flash lands on the page underneath; otherwise a FAST push that
  // is never promoted to GC16 (see displayBuffer's TransientUi rule).
  void presentOverlay() const;
  void drawGrayscale16Pixel(int x, int y, uint8_t gray) const;
  // fillBounds: rescale/crop so the destination rectangle is always painted
  // edge-to-edge (crop-fill covers); otherwise fit inside and never upscale.
  bool drawBitmapGrayscale16(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, float cropX = 0,
                             float cropY = 0, bool fillBounds = false) const;
  uint16_t getDisplayWidthBytes() const { return panelWidthBytes; }

  // Region cache: take a logical (orientation-aware) rect, hit the framebuffer
  // bytes that the rect can have touched, and pump them in or out of a caller-
  // supplied buffer. Used by HomeActivity to snapshot just the cover tile
  // (~16 KB in Portrait) instead of cloning the entire 48 KB framebuffer.
  //
  // getRegionByteSize: required buffer length for the rect at current orientation.
  // copyRegionToBuffer / copyBufferToRegion: false if `bufSize` is smaller than that.
  size_t getRegionByteSize(int logicalX, int logicalY, int logicalW, int logicalH) const;
  bool copyRegionToBuffer(int logicalX, int logicalY, int logicalW, int logicalH, uint8_t* buf, size_t bufSize) const;
  bool copyBufferToRegion(int logicalX, int logicalY, int logicalW, int logicalH, const uint8_t* buf,
                          size_t bufSize) const;
};

#if FREEINK_DEVICE_EEGO_A4
static_assert(GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_MSB, 0).draw);
static_assert(GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_MSB, 1).draw);
static_assert(!GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_MSB, 2).draw);
static_assert(GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_LSB, 0).draw);
static_assert(!GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_LSB, 1).draw);
static_assert(GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_LSB, 2).draw);
#else
static_assert(!GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_MSB, 0).draw);
static_assert(GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_MSB, 1).draw);
static_assert(GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_MSB, 2).draw);
static_assert(!GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_LSB, 0).draw);
static_assert(GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_LSB, 1).draw);
static_assert(!GfxRenderer::mapTwoBitPixel(GfxRenderer::GRAYSCALE_LSB, 2).draw);
#endif
