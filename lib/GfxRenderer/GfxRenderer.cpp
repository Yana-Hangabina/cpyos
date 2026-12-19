#include "GfxRenderer.h"
#include <FaultLog.h>

namespace {
bool s_traceText = false;
}
void gfxSetTextTrace(bool on) { s_traceText = on; }
bool gfxTextTraceEnabled() { return s_traceText; }

#include "RoundedClip.h"

#include <BidiUtils.h>
#include <BoardConfig.h>
#include <BuildScratch.h>
#include <FontDecompressor.h>
#include <HalGPIO.h>
#include <Logging.h>


#include <MemoryManager.h>
#include <MissingGlyph.h>
#include <ResidentGlyphBitmap.h>
#include <SdCardFont.h>
#include <TtfEpdFont.h>
#include <Utf8.h>

#include <algorithm>
#include <cstring>
#include <string_view>

#if FREEINK_DEVICE_READPICO
// Scan watchdog owned by main.cpp: the windowed push has no bounded wait inside
// epdiy, so every area push arms a deadline first.
extern void armScanWatchdog(uint32_t timeoutMs);
extern void disarmScanWatchdog();
#endif

#if FREEINK_DEVICE_READPICO && !defined(SIMULATOR)
#include <rom/cache.h>
#endif

#include "../Memory/Memory.h"
#include "FontCacheManager.h"
#include "BandPolicy.h"
#include "ChangedBand.h"
#include "GlyphBitmap.h"
#include "GrayCoverage.h"
#include "Memory.h"

namespace {
constexpr int trackingBetween(const uint32_t leftCp, const uint32_t rightCp, const int8_t tracking) {
  const auto isSpace = [](const uint32_t cp) { return cp == ' ' || cp == 0xA0 || cp == 0x3000; };
  return leftCp == 0 || isSpace(leftCp) || isSpace(rightCp) ? 0 : tracking;
}

/**
 * Resolves the requested style to the best available style in the given SD card font.
 * Falls back gracefully when the font lacks the requested variant.
 */
uint8_t resolveSdCardStyle(const SdCardFont& font, const EpdFontFamily::Style style) {
  return font.resolveStyle(static_cast<uint8_t>(style));
}

template <typename Display>
bool combinesGrayscaleBase(const Display& display) {
  if constexpr (requires { display.combinesGrayscaleBase(); }) return display.combinesGrayscaleBase();
  return false;
}
template <typename Display>
bool supportsTextOnlyCombinedBase(const Display& display) {
  if constexpr (requires { display.supportsTextOnlyCombinedBase(); }) return display.supportsTextOnlyCombinedBase();
  return combinesGrayscaleBase(display);
}
template <typename Display>
uint8_t grayscaleLevels(const Display& display) {
  if constexpr (requires { display.getGrayscaleLevels(); }) return display.getGrayscaleLevels();
  return 4;  // Compatibility with HALs that expose only four-level images.
}
template <typename Display>
uint8_t* beginNativeGray(Display& display) {
  if constexpr (requires { display.beginGrayscale16(); }) return display.beginGrayscale16();
  return nullptr;
}
template <typename Display>
uint8_t* beginNativeGrayFrom1bpp(Display& display, const uint8_t* fb) {
  if constexpr (requires { display.beginGrayscale16From1bpp(fb); }) return display.beginGrayscale16From1bpp(fb);
  return nullptr;
}
template <typename Display>
bool commitNativeGrayArea(Display& display, const uint8_t* fb, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                          bool clean) {
  if constexpr (requires { display.commitGrayscale16Area(fb, x, y, w, h, clean); })
    return display.commitGrayscale16Area(fb, x, y, w, h, clean);
  return false;
}
template <typename Display>
bool commitNativeGrayAreas(Display& display, const freeink::GrayArea* areas, int count, bool clean) {
  if constexpr (requires { display.commitGrayscale16Areas(areas, count, clean); })
    return display.commitGrayscale16Areas(areas, count, clean);
  return false;
}
template <typename Display>
bool commitNativeGray(Display& display, bool clean) {
  if constexpr (requires { display.commitGrayscale16(clean); }) return display.commitGrayscale16(clean);
  if constexpr (requires { display.commitGrayscale16(); }) return display.commitGrayscale16();
  return false;
}
template <typename Display>
void cancelNativeGray(Display& display) {
  if constexpr (requires { display.cancelGrayscale16(); }) display.cancelGrayscale16();
}

template <typename Display>
void cancelGrayscale(Display& display) {
  if constexpr (requires { display.cancelGrayscale(); }) display.cancelGrayscale();
}

uint16_t getSdCardSpaceAdvance(SdCardFont& font, const EpdFontFamily::Style style) {
  const uint8_t resolvedStyle = resolveSdCardStyle(font, style);
  const uint16_t advance = font.getAdvance(' ', resolvedStyle);
  if (advance != 0) return advance;

  // Zero means uncached (full table, style not prewarmed, or failed
  // preparation): read the glyph, as the per-codepoint slow path does.
  const EpdFont* epdFont = font.getEpdFont(resolvedStyle);
  const EpdGlyph* glyph = epdFont ? epdFont->getGlyph(' ') : nullptr;
  return glyph ? glyph->advanceX : 0;
}
}  // namespace

namespace {
const char* resolveVisualText(const char* text, std::string& visualBuffer, BidiUtils::BidiBaseDir baseDir);

// Appends the shaped visual form of every RTL token in `text` to `shapedOut`.
// getTextAdvanceX() measures the bidi-reordered, Arabic-shaped codepoint stream,
// so the SD advance table must be warmed with the presentation forms as well as
// the logical codepoints — otherwise every RTL word measurement misses the fast
// path and falls through to onGlyphMiss(), which opens the .cpfont and reads
// glyph metadata + bitmap into the 8-slot overflow ring, once per glyph.
// Tokens without RTL lead bytes (0xD6-0xDB) are skipped with a byte scan, so
// pure-LTR text pays almost nothing.
void appendShapedRtlTokens(const char* text, std::string& shapedOut) {
  const auto isBreak = [](const char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; };
  std::string token;
  std::string visual;
  const char* p = text;
  while (*p) {
    while (*p && isBreak(*p)) ++p;
    const char* start = p;
    bool hasRtlBytes = false;
    while (*p && !isBreak(*p)) {
      const auto b = static_cast<unsigned char>(*p);
      hasRtlBytes = hasRtlBytes || (b >= 0xD6 && b <= 0xDB);
      ++p;
    }
    if (!hasRtlBytes) continue;
    token.assign(start, p - start);
    if (BidiUtils::applyBidiVisual(token.c_str(), visual, static_cast<int>(BidiUtils::BidiBaseDir::AUTO))) {
      shapedOut += visual;
    }
  }
}
}  // namespace

thread_local const GfxRenderer* GfxRenderer::tlsUiOwner_ = nullptr;
thread_local GfxRenderer::CoordSpace GfxRenderer::tlsUiSpace_ = GfxRenderer::CoordSpace::Native;

GfxRenderer::ScopedCoordSpace::ScopedCoordSpace(const GfxRenderer& renderer, const CoordSpace space)
    : renderer_(renderer), previousOwner_(tlsUiOwner_), previousSpace_(tlsUiSpace_) {
  tlsUiOwner_ = &renderer_;
  tlsUiSpace_ = space;
}

GfxRenderer::ScopedCoordSpace::~ScopedCoordSpace() {
  tlsUiOwner_ = previousOwner_;
  tlsUiSpace_ = previousSpace_;
}

GfxRenderer::CoordSpace GfxRenderer::coordSpace() const {
  return tlsUiOwner_ == this ? tlsUiSpace_ : CoordSpace::Native;
}

int GfxRenderer::getNativeWidth() const {
  return orientation == Portrait || orientation == PortraitInverted ? panelHeight : panelWidth;
}

int GfxRenderer::getNativeHeight() const {
  return orientation == Portrait || orientation == PortraitInverted ? panelWidth : panelHeight;
}

ui_viewport::Viewport GfxRenderer::uiViewport() const {
  return ui_viewport::resolve(uiDesignSpec_, getNativeWidth(), getNativeHeight(), uiScalePercent_);
}

int GfxRenderer::toNativeUi(const int value) const { return uiViewport().toNative(value); }

int GfxRenderer::toDesignUi(const int value) const { return uiViewport().toDesign(value); }

int GfxRenderer::toNativeUiLength(const int value) const { return uiViewport().lengthToNative(value); }

int GfxRenderer::toDesignUiLength(const int value) const { return uiViewport().lengthToDesign(value); }

void GfxRenderer::mapUiRect(int& x, int& y, int& w, int& h) const {
  if (!isUiSpace()) return;
  const auto vp = uiViewport();
  const int x2 = vp.toNative(x + w);
  const int y2 = vp.toNative(y + h);
  x = vp.toNative(x);
  y = vp.toNative(y);
  w = x2 - x;
  h = y2 - y;
}

const uint8_t* GfxRenderer::getGlyphBitmap(const EpdFontData* fontData, const EpdGlyph* glyph) const {
  // Vector (TTF) fonts: the glyph bitmap lives in the font's own cache, keyed by
  // the EpdGlyph the miss handler returned. Checked first so it never reaches the
  // SdCardFont overflow cast below. nullptr = zero-width glyph (e.g. space).
  if (fontData->vectorBitmapHandler != nullptr) {
    return fontData->vectorBitmapHandler(fontData->glyphMissCtx, glyph);
  }
  if (fontData->groups != nullptr) {
    auto* fd = fontCacheManager_ ? fontCacheManager_->getDecompressor() : nullptr;
    if (!fd) {
      LOG_ERR("GFX", "Compressed font but no FontDecompressor set");
      return nullptr;
    }
    uint32_t glyphIndex = static_cast<uint32_t>(glyph - fontData->glyph);
    // For page-buffer hits the pointer is stable for the page lifetime.
    // For hot-group hits it is valid only until the next getBitmap() call — callers
    // must consume it (draw the glyph) before requesting another bitmap.
    return fd->getBitmap(fontData, glyph, glyphIndex);
  }
  // For SD card fonts, check if the glyph was loaded on demand into the overflow
  // buffer.  getOverflowBitmap() returns:
  //   - bitmap pointer for overflow glyphs with bitmap data
  //   - nullptr for overflow glyphs without bitmap data (e.g. space: width=0, height=0)
  //   - nullptr for non-overflow glyphs (normal prewarmed path)
  // We distinguish overflow-with-no-bitmap from non-overflow by checking isOverflowGlyph().
  if (fontData->glyphMissCtx) {
    auto* sdFont = SdCardFont::fromMissCtx(fontData->glyphMissCtx);
    if (sdFont->isOverflowGlyph(glyph)) {
      return sdFont->getOverflowBitmap(glyph);  // may be nullptr for zero-width glyphs
    }
  }
  // The resident-bitmap fallback (with its null-base guard) lives in ResidentGlyphBitmap.h
  // so a host test can exercise the exact code the renderer runs: an SD face in stub mode
  // has bitmap == nullptr, and a missed overflow-ring lookup must report "no glyph" rather
  // than compute &nullptr[dataOffset].
  return residentGlyphBitmap(fontData, glyph);
}

void GfxRenderer::ensureSdCardFontReady(int fontId, const char* utf8Text, uint8_t styleMask) const {
  // Preload must target the face the text is drawn in, or the glyphs never reach the
  // SD font's resident cache and the text renders blank.
  fontId = resolveFontFamilyId(fontId);
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    std::string shaped;
    appendShapedRtlTokens(utf8Text, shaped);
    int missed = it->second->buildAdvanceTable(utf8Text, styleMask, shaped.empty() ? nullptr : shaped.c_str());
    if (missed > 0) {
      LOG_DBG("GFX", "ensureSdCardFontReady: %d glyph(s) not found", missed);
    }
    return;
  }
  // TTF (vector) fonts need nothing here: getGlyph faults glyphs in on demand
  // (glyphMissHandler), and the page's set is batch-warmed by the render scan's
  // prewarmCache(). Pre-faulting a whole chapter's text during layout would just
  // thrash the page-bounded cache, so it is intentionally omitted.
}

void GfxRenderer::ensureSdCardFontReady(int fontId, const char* const* segments, const size_t* segmentLens,
                                        const size_t segmentCount, const bool includeSpace, const bool includeHyphen,
                                        const uint8_t styleMask) const {
  fontId = resolveFontFamilyId(fontId);
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    // Augment the persistent advance-only table for layout measurement.
    // The table survives across paragraphs/sections (capped per font), so
    // repeated indexing of the same SD font amortizes glyph-metric SD reads.
    std::string shaped;
    for (size_t seg = 0; seg < segmentCount; seg++) {
      const char* p = segments[seg];
      const char* const end = p + segmentLens[seg];
      while (p < end) {
        appendShapedRtlTokens(p, shaped);
        p += strlen(p) + 1;
      }
    }
    int missed = it->second->buildAdvanceTablePacked(segments, segmentLens, segmentCount, includeSpace, includeHyphen,
                                                     styleMask, shaped.empty() ? nullptr : shaped.c_str());
    if (missed > 0) {
      LOG_DBG("GFX", "ensureSdCardFontReady: %d glyph(s) not found", missed);
    }
    return;
  }
  // TTF (vector) fonts: nothing to do — glyphs fault in on demand at getGlyph
  // and the page is batch-warmed by the render scan (see the other overload).
}

void GfxRenderer::begin() {
  frameBuffer = display.getFrameBuffer();
  if (!frameBuffer) {
    LOG_ERR("GFX", "!! No framebuffer");
    assert(false);
  }
  panelWidth = display.getDisplayWidth();
  panelHeight = display.getDisplayHeight();
  panelWidthBytes = display.getDisplayWidthBytes();
  frameBufferSize = display.getBufferSize();
  bwBufferChunks.assign((frameBufferSize + BW_BUFFER_CHUNK_SIZE - 1) / BW_BUFFER_CHUNK_SIZE, nullptr);

  // Evictable-cache sinks for the SDK memory manager: layout's OOM choke
  // points (WordStore/TextBlock) call ensureFree() to flush these and retry
  // before failing a section build. Both caches rebuild transparently from SD
  // or flash on the next glyph access. The SD-font persistent advance table is
  // deliberately NOT a sink: evicting it mid-paragraph would make later
  // measurements in the same layout pass return 0-width advances.
  auto& memoryManager = freeink::MemoryManager::instance();
  memoryManager.registerSink({"gfx.renderGlyphCache", 50, [this](size_t) -> size_t {
                                if (!fontCacheManager_ || fontCacheManager_->isScanning()) return 0;
                                const size_t before = freeink::MemoryManager::instance().freeBytes();
                                fontCacheManager_->clearCache();
                                const size_t after = freeink::MemoryManager::instance().freeBytes();
                                return after > before ? after - before : 0;
                              }});
  memoryManager.registerSink({"gfx.sdFontMini", 60, [this](size_t) -> size_t {
                                const size_t before = freeink::MemoryManager::instance().freeBytes();
                                for (auto& entry : sdCardFonts_) {
                                  if (entry.second) entry.second->clearCache();
                                }
                                const size_t after = freeink::MemoryManager::instance().freeBytes();
                                return after > before ? after - before : 0;
                              }});
#if CROSSPOINT_VECTOR_FONTS
  // TTF glyph arenas are safe to shed mid-layout, unlike the SD-font advance
  // table: metrics re-fault through FreeType with identical values, so layout
  // cannot silently corrupt — the cost is re-rasterizing on the next draw.
  memoryManager.registerSink({"gfx.ttfGlyphArenas", 70, [this](size_t) -> size_t {
                                const size_t before = freeink::MemoryManager::instance().freeBytes();
                                for (auto& entry : ttfFonts_) {
                                  if (entry.second) entry.second->releaseResidentCaches();
                                }
                                const size_t after = freeink::MemoryManager::instance().freeBytes();
                                return after > before ? after - before : 0;
                              }});
#endif
}

void GfxRenderer::releaseFrameBufferForBuild() {
  // Lend the framebuffer's bytes IN PLACE: the allocation is never freed, so
  // it cannot move and repeated loans cannot fragment the heap (the previous
  // free+realloc model measurably decayed the max contiguous block over a
  // session). The bytes are deposited in the build-scratch registry so
  // memory-hungry build phases (e.g. InflateStream's tinfl state + window)
  // can claim them instead of allocating.
  uint32_t size = 0;
  uint8_t* scratch = display.lendFrameBufferStorage(&size);
  frameBuffer = nullptr;
  frameBufferLoans++;
  if (scratch) {
    buildscratch::lend(scratch, size);
  }
}

bool GfxRenderer::restoreFrameBufferAfterBuild() {
  buildscratch::reclaim();
  display.returnFrameBufferStorage();  // cannot fail: the allocation was never freed
  frameBuffer = display.getFrameBuffer();
  return frameBuffer != nullptr;
}

GfxRenderer::FrameBufferLoan::FrameBufferLoan(GfxRenderer& renderer) : renderer_(renderer) {
  // Nesting guard: if the framebuffer is already lent out (an outer loan),
  // stay inert so this end() cannot return storage the outer loan still owns.
  if (!renderer_.hasFrameBuffer()) return;
  renderer_.releaseFrameBufferForBuild();
  active_ = true;
}

void GfxRenderer::FrameBufferLoan::end() {
  if (!active_) return;
  active_ = false;
  if (!renderer_.restoreFrameBufferAfterBuild()) {
    // Only reachable if the framebuffer never existed, which begin() already
    // asserts against; kept as a backstop since running blind helps nobody.
    LOG_ERR("GFX", "Framebuffer restore failed - restarting");
    ESP.restart();
  }
}

bool GfxRenderer::isFontCacheScanning() const { return fontCacheManager_ && fontCacheManager_->isScanning(); }

void GfxRenderer::noteFontRegistryChanged() {
#ifdef ENABLE_CHINESE_VERSION
  // The coverage epoch only exists on the Chinese-capable builds; everywhere else
  // this is intentionally empty code so the multi-tree build behaviour is
  // unchanged.
  if (fontCacheManager_ != nullptr) fontCacheManager_->noteFontMapChanged();
#endif
}

void GfxRenderer::insertFont(const int fontId, EpdFontFamily font) {
  auto result = fontMap.insert({fontId, font});
  if (!result.second) {
    LOG_ERR("GFX", "Font ID %d already registered, ignoring duplicate", fontId);
    return;
  }
  noteFontRegistryChanged();
}

int GfxRenderer::resolveFontFamilyId(const int fontId) const {
  const auto it = preferredFontMap_.find(fontId);
  const int candidate = (it != preferredFontMap_.end()) ? it->second : fontId;
  if (fontMap.find(candidate) != fontMap.end()) return candidate;
  return fontId;
}

int GfxRenderer::firstRegisteredFallback(const int fontId, const int resolvedFontId) const {
  // Walk the two chains the resolver itself consults, in the same order, and
  // return the first id that is actually in fontMap.
  const auto consider = [this](const int id) -> int {
    if (id == 0) return 0;
    if (fontMap.find(id) == fontMap.end()) return 0;
    return id;
  };
  for (const int start : {fontId, resolvedFontId}) {
    const auto chain = fallbackFontMap_.find(start);
    if (chain != fallbackFontMap_.end()) {
      for (const int id : chain->second) {
        if (const int hit = consider(id)) return hit;
      }
    }
    const auto supplements = supplementalFontMap_.find(start);
    if (supplements != supplementalFontMap_.end()) {
      for (const int id : supplements->second) {
        if (const int hit = consider(id)) return hit;
      }
    }
  }
  return 0;
}

void GfxRenderer::noteFontRouteMissing(const int fontId) const {
  // Once per boot per id in the log; the fault ring already de-duplicates by
  // code, and this line is what tells a reader which face went away.
  static bool logged = false;
  if (!logged) {
    logged = true;
    LOG_ERR("GFX", "Font %d is not registered; text would have been skipped", fontId);
  }
  fault::raise(fault::Code::GfxFontRouteMissing, static_cast<uint32_t>(fontId));
}

int GfxRenderer::resolveTextFontId(const int fontId, const char* text, const EpdFontFamily::Style style) const {
  // A target may rebind a UI id to the SD family its UI is drawn in (setPreferredFont).
  // Resolving it here, instead of swapping fontMap entries, keeps measuring and drawing
  // on one face -- both call this function.
  const int effectiveFontId = resolveFontFamilyId(fontId);
  if (text == nullptr || *text == '\0') return effectiveFontId;

  // Fallbacks stay keyed by the requested id; for a rebound id the entry names the
  // built-in family, which is exactly what the SD face should fall back to.
  const auto fbIt = fallbackFontMap_.find(fontId);
  const bool hasSupplement = supplementalFontMap_.find(fontId) != supplementalFontMap_.end() ||
                             supplementalFontMap_.find(effectiveFontId) != supplementalFontMap_.end();
  if (fbIt == fallbackFontMap_.end() && !hasSupplement) return effectiveFontId;
  const auto fontIt = fontMap.find(effectiveFontId);
  if (fontIt == fontMap.end()) return effectiveFontId;
  const EpdFontFamily& primary = fontIt->second;
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  // UI subsets can cover only part of a filename. Choose one face for the
  // complete run, following the existing CJK subset -> common CJK -> RTL chain,
  // plus any downloaded font-extension faces. Twelve IDs bound the chain;
  // duplicate IDs also break cycles.
  std::array<int, 12> candidates{};
  size_t count = 0;
  const auto addCandidate = [&](const int id) {
    if (id == 0 || count >= candidates.size()) return;
    if (std::find(candidates.begin(), candidates.begin() + static_cast<ptrdiff_t>(count), id) ==
        candidates.begin() + static_cast<ptrdiff_t>(count)) {
      candidates[count++] = id;
    }
  };
  // A fallback may name a logical UI role whose preferred face is the one
  // that actually holds the glyphs (e.g. UI_12 -> CJK_UI_12). Expand each id
  // to its preferred face, including ids discovered later in the chain.
  const auto expandPreferred = [&](const int id) {
    addCandidate(id);
    const int preferred = resolveFontFamilyId(id);
    if (preferred != id) addCandidate(preferred);
  };
  expandPreferred(fontId);
  expandPreferred(effectiveFontId);

  size_t bestMissing = 0;
  const char* cursor = text;
  uint32_t cp;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&cursor)))) {
    // Whitespace and other zero-ink codepoints must not demote the whole run.
    // A single missing NBSP used to drop an entire line to the 8pt emergency
    // face, which then disagreed with per-substring measurements (underlines
    // landed in empty space).
    if (!missingGlyph::isInvisible(cp) && !primary.hasCodepoint(cp, style)) ++bestMissing;
  }
  if (bestMissing == 0) return effectiveFontId;

  // Breadth-first expansion: a supplement can be attached to a UI id, to the
  // preferred face, or to another fallback in the chain.
  for (size_t i = 0; i < count; ++i) {
    const auto chain = fallbackFontMap_.find(candidates[i]);
    if (chain != fallbackFontMap_.end()) {
      for (const int id : chain->second) expandPreferred(id);
    }
    const auto supplements = supplementalFontMap_.find(candidates[i]);
    if (supplements != supplementalFontMap_.end()) {
      for (const int id : supplements->second) expandPreferred(id);
    }
  }

  int bestFontId = effectiveFontId;
  for (size_t i = 0; i < count; ++i) {
    if (candidates[i] == effectiveFontId) continue;  // already measured
    const auto candidate = fontMap.find(candidates[i]);
    if (candidate == fontMap.end()) continue;
    size_t missing = 0;
    cursor = text;
    while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&cursor)))) {
      if (!missingGlyph::isInvisible(cp) && !candidate->second.hasCodepoint(cp, style)) ++missing;
    }
    if (missing < bestMissing) {
      bestMissing = missing;
      bestFontId = candidates[i];
      if (missing == 0) return bestFontId;
    }
  }
  return bestFontId;
#else
  const auto coversWith = [&](const int candidateId) {
    const auto fallbackIt = fontMap.find(candidateId);
    if (fallbackIt == fontMap.end()) return false;
    const EpdFontFamily& fallback = fallbackIt->second;
    const char* cursor = text;
    uint32_t cp;
    while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&cursor)))) {
      const bool eligible = (effectiveFontId != fontId || cp >= 0x80) && !missingGlyph::isInvisible(cp);
      if (eligible && !primary.hasCodepoint(cp, style) && fallback.hasCodepoint(cp, style)) return true;
    }
    return false;
  };
  if (fbIt != fallbackFontMap_.end()) {
    for (const int fallbackFontId : fbIt->second) {
      if (fallbackFontId != 0 && coversWith(fallbackFontId)) return fallbackFontId;
    }
  }
  for (const int primaryId : {fontId, effectiveFontId}) {
    const auto supplements = supplementalFontMap_.find(primaryId);
    if (supplements == supplementalFontMap_.end()) continue;
    for (const int supplementId : supplements->second) {
      if (coversWith(supplementId)) return supplementId;
    }
    if (primaryId == effectiveFontId) break;
  }
  return effectiveFontId;
#endif
}

bool GfxRenderer::canRenderText(const int fontId, const char* text, const EpdFontFamily::Style style) const {
  if (text == nullptr || *text == '\0') return true;
  const auto family = fontMap.find(resolveTextFontId(fontId, text, style));
  if (family == fontMap.end()) return false;
  const char* cursor = text;
  uint32_t cp;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&cursor)))) {
    if (missingGlyph::isInvisible(cp)) continue;  // renders no ink by design
    bool usedReplacement = false;
    if (family->second.getGlyph(cp, style, &usedReplacement) == nullptr || usedReplacement) {
      if (hasEmojiGlyph(cp)) continue;  // drawText() will switch to the emoji face for this code point
      return false;
    }
  }
  return true;
}

void GfxRenderer::prewarmFallbackText(const int fontId, const TextGetter getter, const void* ctx,
                                      const uint32_t textCount, const EpdFontFamily::Style style) const {
  if (getter == nullptr || textCount == 0) return;

  auto sdIt = sdCardFonts_.end();
  for (uint32_t i = 0; i < textCount && sdIt == sdCardFonts_.end(); i++) {
    const char* text = getter(ctx, i);
    if (text == nullptr || *text == '\0') continue;
    const int fallbackFontId = resolveTextFontId(fontId, text, style);
    if (fallbackFontId != fontId) sdIt = sdCardFonts_.find(fallbackFontId);
  }
  if (sdIt == sdCardFonts_.end()) return;

  struct BatchContext {
    TextGetter getter;
    const void* context;
    uint32_t count;
  } batch{getter, ctx, textCount};
  const auto withEllipsis = [](const void* context, const uint32_t index) -> const char* {
    const auto* value = static_cast<const BatchContext*>(context);
    return index < value->count ? value->getter(value->context, index) : "\xe2\x80\xa6";
  };
  const uint8_t styleMask = static_cast<uint8_t>(1u << (static_cast<uint8_t>(style) & 0x03));
  sdIt->second->prewarm(withEllipsis, &batch, textCount + 1, styleMask, false, false);
}

void GfxRenderer::prewarmFallbackText(const int fontId, const char* text, const EpdFontFamily::Style style) const {
  if (text == nullptr || *text == '\0') return;
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  if (resolvedFontId != fontId) ensureSdGlyphsResident(resolvedFontId, text, style, false);
}

void GfxRenderer::ensureSdGlyphsResident(int fontId, const char* text, const EpdFontFamily::Style style,
                                         const bool metadataOnly) const {
  // Residency must be tracked against the face the text is drawn in.
  fontId = resolveFontFamilyId(fontId);
  const auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt == sdCardFonts_.end()) {
    return;
  }
  // SUP/SUB bits don't select a distinct .cpfont style bitstream — mask to the
  // base style. resolveStyleMask() inside prewarm folds absent styles.
  // loadKernLig=false: redirected fallback strings (CJK titles, filenames)
  // have no useful kern pairs, and the per-rebuild mini-matrix build costs
  // heap and SD time exactly where these strings live (heap-tight UI
  // screens). The reader's PrewarmScope path keeps kern; a kern-wanting
  // request that subset-hits a kern-free mini tops the matrix up in
  // prewarmStyle without re-reading glyphs.
  const uint8_t styleMask = static_cast<uint8_t>(1u << (static_cast<uint8_t>(style) & 0x03));
  sdIt->second->prewarm(text, styleMask, metadataOnly, false);
}

// Translate logical (x,y) coordinates to physical panel coordinates based on current orientation
// This should always be inlined for better performance
static inline void rotateCoordinates(const GfxRenderer::Orientation orientation, const int x, const int y, int* phyX,
                                     int* phyY, const uint16_t panelWidth, const uint16_t panelHeight) {
  switch (orientation) {
    case GfxRenderer::Portrait: {
      // Logical portrait (480x800) → panel (800x480)
      // Rotation: 90 degrees clockwise
      *phyX = y;
      *phyY = panelHeight - 1 - x;
      break;
    }
    case GfxRenderer::LandscapeClockwise: {
      // Logical landscape (800x480) rotated 180 degrees (swap top/bottom and left/right)
      *phyX = panelWidth - 1 - x;
      *phyY = panelHeight - 1 - y;
      break;
    }
    case GfxRenderer::PortraitInverted: {
      // Logical portrait (480x800) → panel (800x480)
      // Rotation: 90 degrees counter-clockwise
      *phyX = panelWidth - 1 - y;
      *phyY = x;
      break;
    }
    case GfxRenderer::LandscapeCounterClockwise: {
      // Logical landscape (800x480) aligned with panel orientation
      *phyX = x;
      *phyY = y;
      break;
    }
  }
}

// Output of screenRectToAlignedMemRect: a rectangle in panel-memory
// coordinates whose x and width are guaranteed to be multiples of 8 (the
// SDK's EInkDisplay::displayWindow alignment requirement). `valid == false`
// means the input was empty or fully outside the panel.
struct AlignedMemRect {
  uint16_t x = 0;
  uint16_t y = 0;
  uint16_t w = 0;
  uint16_t h = 0;
  bool valid = false;
};

// Translate a screen-coordinate rectangle (the coordinate system used by
// fillRect / drawText / the rest of the renderer's public API) into a
// panel-memory rectangle suitable for direct framebuffer indexing. Rotates
// the rectangle's two opposite corners with rotateCoordinates(), takes the
// bounding box (which naturally swaps width/height in Portrait /
// PortraitInverted), then snaps the x extent outward to multiples of 8 and
// clamps to panel bounds. Precondition: panel dims are multiples of 8 (true
// for the 800x480 panel), so clamping cannot re-break alignment.
static AlignedMemRect screenRectToAlignedMemRect(GfxRenderer::Orientation orientation, int sx, int sy, int sw, int sh,
                                                 uint16_t panelWidth, uint16_t panelHeight) {
  AlignedMemRect out;
  if (sw <= 0 || sh <= 0) return out;

  int x0, y0, x1, y1;
  rotateCoordinates(orientation, sx, sy, &x0, &y0, panelWidth, panelHeight);
  rotateCoordinates(orientation, sx + sw - 1, sy + sh - 1, &x1, &y1, panelWidth, panelHeight);

  const int memXLo = std::min(x0, x1);
  const int memYLo = std::min(y0, y1);
  const int memXHi = std::max(x0, x1) + 1;  // exclusive upper bound
  const int memYHi = std::max(y0, y1) + 1;

  // Snap x outward to multiples of 8.
  int alignedXLo = memXLo & ~0x7;        // round down
  int alignedXHi = (memXHi + 7) & ~0x7;  // round up

  if (alignedXLo < 0) alignedXLo = 0;
  if (alignedXHi > panelWidth) alignedXHi = panelWidth;
  int clampedYLo = memYLo;
  int clampedYHi = memYHi;
  if (clampedYLo < 0) clampedYLo = 0;
  if (clampedYHi > panelHeight) clampedYHi = panelHeight;

  if (alignedXHi <= alignedXLo || clampedYHi <= clampedYLo) return out;

  out.x = static_cast<uint16_t>(alignedXLo);
  out.y = static_cast<uint16_t>(clampedYLo);
  out.w = static_cast<uint16_t>(alignedXHi - alignedXLo);
  out.h = static_cast<uint16_t>(clampedYHi - clampedYLo);
  out.valid = true;
  return out;
}

enum class TextRotation { None, Rotated90CW };

static void drawGlyphPixel(const GfxRenderer& renderer, const int x, const int y, const bool pixelState,
                           const uint8_t syntheticBoldPixels) {
  renderer.drawPixel(x, y, pixelState);
  if (syntheticBoldPixels == 0) return;
  renderer.drawPixel(x + 1, y, pixelState);
  if (syntheticBoldPixels >= 2) renderer.drawPixel(x + 2, y, pixelState);
  if (syntheticBoldPixels >= 3) renderer.drawPixel(x + 3, y, pixelState);
}

constexpr uint8_t dilate2BitCoverage(const uint8_t current, const uint8_t previous1, const uint8_t previous2,
                                     const uint8_t previous3, const uint8_t pixels) {
  uint8_t darkest = current;
  if (pixels >= 1 && previous1 > darkest) darkest = previous1;
  if (pixels >= 2 && previous2 > darkest) darkest = previous2;
  if (pixels >= 3 && previous3 > darkest) darkest = previous3;
  return darkest;
}

static_assert(dilate2BitCoverage(0, 1, 0, 0, 1) == 1);  // Light extends one pixel.
static_assert(dilate2BitCoverage(3, 1, 0, 0, 1) == 3);  // A gray neighbor cannot lighten black.
static_assert(dilate2BitCoverage(0, 0, 3, 0, 2) == 3);  // Standard extends two pixels.
static_assert(dilate2BitCoverage(0, 0, 0, 3, 3) == 3);  // Heavy extends three pixels.
static_assert(dilate2BitCoverage(0, 3, 3, 3, 0) == 0);  // Off preserves the original coverage.

static void draw2BitGlyphPixel(const GfxRenderer& renderer, const GfxRenderer::RenderMode renderMode, const int x,
                               const int y, const bool pixelState, const uint8_t coverage) {
  // BW has no midtones: threshold at 50% like the reference firmware. The old
  // map treated any nonzero coverage as ink (25%), which fattened thin CJK
  // horizontals and left stair-stepped edges on every 1-bit page.
  if (renderMode == GfxRenderer::BW && coverage < GfxRenderer::bwGlyphThreshold()) return;
  if (renderMode != GfxRenderer::BW && GfxRenderer::grayscaleTextBinary()) {
    // Same 1-bit emulation for 2-bit (.cpfont) faces: 50% coverage is ink.
    if (coverage < 2) return;
    renderer.drawPixel(x, y, pixelState);
    return;
  }
  const auto pixel = GfxRenderer::mapTwoBitGlyphCoverage(renderMode, coverage);
  if (!pixel.draw) return;
  renderer.drawPixel(x, y, renderMode == GfxRenderer::BW ? pixelState : pixel.state);
}

// 4 位覆盖度：两个像素一字节，高半字节在前（与 .cpfont converter 的 4 位布局一致）。
static uint8_t get4BitCoverage(const uint8_t* bitmap, const int pixelPosition) {
  const uint8_t byte = bitmap[pixelPosition >> 1];
  return (byte >> ((1 - (pixelPosition & 1)) * 4)) & 0xF;
}

static uint8_t get2BitCoverage(const uint8_t* bitmap, const int pixelPosition, const bool fourBit = false) {
  if (fourBit) return get4BitCoverage(bitmap, pixelPosition) >> 2;
  const uint8_t byte = bitmap[pixelPosition >> 2];
  return (byte >> ((3 - (pixelPosition & 3)) * 2)) & 0x3;
}

// 把 4 位覆盖度写进 16 级灰度缓冲。drawGrayscale16Pixel() 的 gray 是 0 = 黑、255 = 白，
// 而覆盖度是 0 = 全透明、15 = 满墨，所以要取反。
//
// 覆盖度 0 必须**跳过**而不是画成白：那些像素不属于字形，画上去会把底图涂掉 —— 16 级
// 缓冲是整帧一次推出去的，不像 LSB/MSB 平面那样只表达"这个平面要不要点亮"。
// / Write 4-bit coverage into the 16-level buffer. drawGrayscale16Pixel() takes 0 = black
// and 255 = white while coverage runs 0 = transparent to 15 = full ink, hence the
// inversion. Coverage 0 must be SKIPPED rather than painted white: those pixels are not
// part of the glyph, and the 16-level buffer is pushed as a whole frame, unlike the
// LSB/MSB planes, where a zero bit only means "not this plane".
static void draw4BitGlyphPixel(const GfxRenderer& renderer, const int x, const int y, const uint8_t coverage,
                               const bool inverted) {
  // coverage 0 is background. For inverted text the button/card has already
  // painted that background black, so skipping is correct here too.
  if (coverage == 0) return;
  if (GfxRenderer::grayscaleTextBinary()) {
    // 1-bit emulation for the settings preview: ink or nothing, the same call the
    // reader's fast mode makes at the 1-bit buffer.
    if (coverage < GfxRenderer::grayscaleTextBinaryThreshold4()) return;
    renderer.drawGrayscale16Pixel(x, y, inverted ? 255 : 0);
    return;
  }
  const uint8_t gray = static_cast<uint8_t>((inverted ? coverage : 15u - coverage) * 17u);
  renderer.drawGrayscale16Pixel(x, y, gray);
}

// Outline fallback has no font bitmap and uses the same metrics as layout.
template <TextRotation rotation = TextRotation::None>
static void renderMissingGlyph(const GfxRenderer& renderer, const EpdFontData& fontData, const uint32_t cp,
                               const int cursorX, const int cursorY, const bool pixelState, const bool scaled = false) {
  const EpdGlyph glyph = missingGlyph::metrics(fontData.ascender, cp);
  if (glyph.width == 0) return;
  const int width = scaled ? (glyph.width + 1) / 2 : glyph.width;
  const int height = scaled ? (glyph.height + 1) / 2 : glyph.height;
  const int left = scaled ? glyph.left / 2 : glyph.left;
  const int top = scaled ? glyph.top / 2 : glyph.top;
  if constexpr (rotation == TextRotation::Rotated90CW) {
    const int x = cursorX + fontData.ascender - top;
    const int y = cursorY - left - width + 1;
    if (renderer.glyphIntersectsStrip(x, y, x + height - 1, y + width - 1)) {
      renderer.drawRect(x, y, height, width, pixelState);
    }
  } else {
    const int x = cursorX + left;
    const int y = cursorY - top;
    if (renderer.glyphIntersectsStrip(x, y, x + width - 1, y + height - 1)) {
      renderer.drawRect(x, y, width, height, pixelState);
    }
  }
}

// Shared glyph rendering logic for normal and rotated text.
// Coordinate mapping and cursor advance direction are selected at compile time via the template parameter.
// Render a glyph at 50% scale. Used for SUP/SUB style bits.
//
// Each destination pixel represents a 2x2 source block. Drawing when that block
// contains ink preserves thin strokes that nearest-neighbor sampling can skip.
//
// The advance width is also halved in drawText() so layout reserves exactly the right
// horizontal space for the scaled glyph.
static void renderCharScaled(const GfxRenderer& renderer, GfxRenderer::RenderMode renderMode,
                             const EpdFontFamily& fontFamily, const uint32_t cp, int cursorX, int cursorY,
                             const bool pixelState, const EpdFontFamily::Style style,
                             const uint8_t syntheticBoldPixels) {
  if (renderer.grayPlanesAreAbsolute()) renderMode = GfxRenderer::BW;
  EpdGlyph solidFallback;
  const EpdGlyph* glyph = fontFamily.getGlyphMetrics(cp, solidFallback, style);
  const EpdFontData* fontData = fontFamily.getData(style);
  if (!glyph) {
    renderMissingGlyph(renderer, *fontData, cp, cursorX, cursorY, pixelState, true);
    return;
  }
  if (glyph == &solidFallback) {
    // A missing full-block/black-square: half-scale like every other glyph here.
    renderer.fillRect(cursorX + glyph->left / 2, cursorY - glyph->top / 2, (glyph->width + 1) / 2,
                      (glyph->height + 1) / 2, pixelState);
    return;
  }

  const uint8_t* bitmap = renderer.getGlyphBitmap(fontData, glyph);
  if (!bitmap) return;

  const int srcW = glyph->width;
  const int srcH = glyph->height;
  const int dstW = (srcW + 1) / 2;  // ceil so odd-width glyphs aren't clipped
  const int dstH = (srcH + 1) / 2;
  // Scale the glyph bearing by the same factor so the scaled glyph sits at the correct
  // pixel offset from the (already-shifted) cursor position.
  const int baseX = cursorX + glyph->left / 2;
  const int baseY = cursorY - glyph->top / 2;

  if (fontData->is2Bit || fontData->is4Bit) {
    // 2-bit packed format: 4 pixels per byte, MSB first, 2 bits per pixel.
    // raw value: 0=white, 1=light-gray, 2=dark-gray, 3=black.
    for (int dstY = 0; dstY < dstH; dstY++) {
      const int srcY = dstY * 2;
      for (int dstX = 0; dstX < dstW; dstX++) {
        const int srcX = dstX * 2;
        uint8_t coverage = 0;
        uint8_t maxRaw = 0;
        for (int sampleY = 0; sampleY < 2 && srcY + sampleY < srcH; sampleY++) {
          for (int sampleX = 0; sampleX < 2 && srcX + sampleX < srcW; sampleX++) {
            const int pos = (srcY + sampleY) * srcW + srcX + sampleX;
            const uint8_t raw = get2BitCoverage(bitmap, pos, fontData->is4Bit);
            coverage += raw;
            if (raw > maxRaw) maxRaw = raw;
          }
        }
        if (maxRaw >= 2 || coverage >= 2) {
          drawGlyphPixel(renderer, baseX + dstX, baseY + dstY, pixelState, syntheticBoldPixels);
        }
      }
    }
  } else {
    // 1-bit packed format: 8 pixels per byte, MSB first.
    for (int dstY = 0; dstY < dstH; dstY++) {
      const int srcY = dstY * 2;
      for (int dstX = 0; dstX < dstW; dstX++) {
        const int srcX = dstX * 2;
        bool hasInk = false;
        for (int sampleY = 0; sampleY < 2 && srcY + sampleY < srcH; sampleY++) {
          for (int sampleX = 0; sampleX < 2 && srcX + sampleX < srcW; sampleX++) {
            const int pos = (srcY + sampleY) * srcW + srcX + sampleX;
            const uint8_t byte = bitmap[pos >> 3];
            const uint8_t bit = 7 - (pos & 7);
            if ((byte >> bit) & 1) {
              hasInk = true;
            }
          }
        }
        if (hasInk) {
          drawGlyphPixel(renderer, baseX + dstX, baseY + dstY, pixelState, syntheticBoldPixels);
        }
      }
    }
  }
}

template <TextRotation rotation = TextRotation::None>
static void renderCharImpl(const GfxRenderer& renderer, GfxRenderer::RenderMode renderMode,
                           const EpdFontFamily& fontFamily, const uint32_t cp, int cursorX, int cursorY,
                           const bool pixelState, const EpdFontFamily::Style style,
                           const uint8_t syntheticBoldPixels = 0) {
  if (renderer.grayPlanesAreAbsolute()) renderMode = GfxRenderer::BW;
  EpdGlyph solidFallback;
  const EpdGlyph* glyph = fontFamily.getGlyphMetrics(cp, solidFallback, style);
  const EpdFontData* fontData = fontFamily.getData(style);
  if (s_traceText) {
    // Glyph-level trace: the label-level trace cannot see paths that draw a
    // string in pieces, which is what the CJK settings ghosting turned out to
    // be. Only active under `tracetext 1`.
    LOG_DBG("GFX", "glyph U+%04X x=%d y=%d", static_cast<unsigned>(cp), cursorX, cursorY);
  }
  if (!glyph) {
    renderMissingGlyph<rotation>(renderer, *fontData, cp, cursorX, cursorY, pixelState);
    return;
  }

  const bool is2Bit = fontData->is2Bit;
  const bool is4Bit = fontData->is4Bit;
  const uint8_t width = glyph->width;
  const uint8_t height = glyph->height;
  const int left = glyph->left;
  const int top = glyph->top;

  // Tiled-grayscale band culling: if this glyph's physical y-extent is entirely
  // outside the active strip, skip it before the expensive bitmap decode. This
  // is what makes per-band re-rendering cheap. No-op outside strip mode.
  if constexpr (rotation == TextRotation::Rotated90CW) {
    const int ob = cursorX + fontData->ascender - top;
    const int ib = cursorY - left;
    if (!renderer.glyphIntersectsStrip(ob, ib - (width - 1), ob + height - 1, ib)) {
      return;
    }
  } else {
    const int gx0 = cursorX + left;
    const int gy0 = cursorY - top;
    if (!renderer.glyphIntersectsStrip(gx0, gy0, gx0 + width - 1 + syntheticBoldPixels, gy0 + height - 1)) {
      return;
    }
  }

  if (glyph == &solidFallback) {
    if constexpr (rotation == TextRotation::Rotated90CW) {
      renderer.fillRect(cursorX + fontData->ascender - top, cursorY - left - width + 1, height, width, pixelState);
    } else {
      renderer.fillRect(cursorX + left, cursorY - top, width, height, pixelState);
    }
    return;
  }
  const uint8_t* bitmap = renderer.getGlyphBitmap(fontData, glyph);
  if (bitmap == nullptr) return;

  if (bitmap != nullptr) {
    // For Normal:  outer loop advances screenY, inner loop advances screenX
    // For Rotated: outer loop advances screenX, inner loop advances screenY (in reverse)
    int outerBase, innerBase;
    if constexpr (rotation == TextRotation::Rotated90CW) {
      outerBase = cursorX + fontData->ascender - top;  // screenX = outerBase + glyphY
      innerBase = cursorY - left;                      // screenY = innerBase - glyphX
    } else {
      outerBase = cursorY - top;   // screenY = outerBase + glyphY
      innerBase = cursorX + left;  // screenX = innerBase + glyphX
    }

    if (is4Bit && renderer.isGrayscale16Active() && syntheticBoldPixels == 0) {
      // Native coverage works for inverted (white-on-black) text too. Leaving
      // it out was why the Home "continue reading" button's white glyphs fell
      // back to the 1-bit threshold path and showed diagonal stair-steps.
      const bool inverted = !pixelState;
      for (int glyphY = 0; glyphY < height; glyphY++) {
        const int outerCoord = outerBase + glyphY;
        for (int glyphX = 0; glyphX < width; glyphX++) {
          int screenX, screenY;
          if constexpr (rotation == TextRotation::Rotated90CW) {
            screenX = outerCoord;
            screenY = innerBase - glyphX;
          } else {
            screenX = innerBase + glyphX;
            screenY = outerCoord;
          }
          draw4BitGlyphPixel(renderer, screenX, screenY, get4BitCoverage(bitmap, glyphY * width + glyphX), inverted);
        }
      }
    } else if (is2Bit || is4Bit) {
      for (int glyphY = 0; glyphY < height; glyphY++) {
        const int outerCoord = outerBase + glyphY;
        if (syntheticBoldPixels == 0) {
          for (int glyphX = 0; glyphX < width; glyphX++) {
            int screenX, screenY;
            if constexpr (rotation == TextRotation::Rotated90CW) {
              screenX = outerCoord;
              screenY = innerBase - glyphX;
            } else {
              screenX = innerBase + glyphX;
              screenY = outerCoord;
            }
            const int pos = glyphY * width + glyphX;
            if (is4Bit && renderMode == GfxRenderer::BW) {
              // The 4-bit face carries 16 coverage nibbles. Threshold the raw
              // nibble so fast-turn readers can keep the old 25% weight while
              // UI pages stay at ~50%; reducing to 2 bits first would throw
              // away the intermediate level this tuning needs.
              if (get4BitCoverage(bitmap, pos) < GfxRenderer::bwGlyphThreshold4()) continue;
              renderer.drawPixel(screenX, screenY, pixelState);
            } else {
              draw2BitGlyphPixel(renderer, renderMode, screenX, screenY, pixelState,
                                 get2BitCoverage(bitmap, pos, is4Bit));
            }
          }
          continue;
        }

        uint8_t previous1 = 0;
        uint8_t previous2 = 0;
        uint8_t previous3 = 0;
        const int outputWidth = width + syntheticBoldPixels;
        for (int glyphX = 0; glyphX < outputWidth; glyphX++) {
          int screenX, screenY;
          if constexpr (rotation == TextRotation::Rotated90CW) {
            screenX = outerCoord;
            screenY = innerBase - glyphX;
          } else {
            screenX = innerBase + glyphX;
            screenY = outerCoord;
          }

          const uint8_t current = glyphX < width ? get2BitCoverage(bitmap, glyphY * width + glyphX, is4Bit)
                                                 : 0;  // White tail extends the edge.
          const uint8_t coverage = dilate2BitCoverage(current, previous1, previous2, previous3, syntheticBoldPixels);
          draw2BitGlyphPixel(renderer, renderMode, screenX, screenY, pixelState, coverage);
          previous3 = previous2;
          previous2 = previous1;
          previous1 = current;
        }
      }
    } else {
      int pixelPosition = 0;
      for (int glyphY = 0; glyphY < height; glyphY++) {
        const int outerCoord = outerBase + glyphY;
        for (int glyphX = 0; glyphX < width; glyphX++, pixelPosition++) {
          int screenX, screenY;
          if constexpr (rotation == TextRotation::Rotated90CW) {
            screenX = outerCoord;
            screenY = innerBase - glyphX;
          } else {
            screenX = innerBase + glyphX;
            screenY = outerCoord;
          }

          const uint8_t byte = bitmap[pixelPosition >> 3];
          const uint8_t bit_index = 7 - (pixelPosition & 7);

          if ((byte >> bit_index) & 1) {
            drawGlyphPixel(renderer, screenX, screenY, pixelState, syntheticBoldPixels);
          }
        }
      }
    }
  }
}

// Draw an unscaled glyph placed by a logical frame. Equivalent to calling
// drawPixel() for each ink pixel, but the clip test, orientation rotation,
// strip-band check and address math are resolved once per glyph rather than
// once per pixel.
void GfxRenderer::drawGlyphBitmap(const uint8_t* bitmap, const int width, const int height,
                                  const glyphBitmap::Frame& frame, const bool twoBit, const RenderMode mode,
                                  const bool state) const {
  // Apply the logical clip rectangle before rotating, in glyph-local pixels.
  glyphBitmap::Clip clip{0, 0, width, height};
  glyphBitmap::clipToRect(frame, clipLeft_, clipTop_, clipRight_, clipBottom_, clip);

  // Writes go to the framebuffer, or to the strip scratch in tiled grayscale
  // mode; getWriteOriginY()/getWriteRows() bound the rows that exist there.
  glyphBitmap::Target target{getWriteTarget(), panelWidth, panelWidthBytes, getWriteOriginY(), getWriteRows(), {}};
  // Rotate the glyph origin once, then derive the two physical axes by
  // rotating its neighbours along each logical axis. Together these encode
  // the text rotation and the panel orientation as one orthogonal transform.
  glyphBitmap::Frame& physical = target.frame;
  rotateCoordinates(orientation, frame.x, frame.y, &physical.x, &physical.y, panelWidth, panelHeight);
  int nextX, nextY;
  rotateCoordinates(orientation, frame.x + frame.dxX, frame.y + frame.dxY, &nextX, &nextY, panelWidth, panelHeight);
  physical.dxX = nextX - physical.x;
  physical.dxY = nextY - physical.y;
  rotateCoordinates(orientation, frame.x + frame.dyX, frame.y + frame.dyY, &nextX, &nextY, panelWidth, panelHeight);
  physical.dyX = nextX - physical.x;
  physical.dyY = nextY - physical.y;

  const glyphBitmap::Plane plane = mode == BW              ? glyphBitmap::Plane::BW
                                   : mode == GRAYSCALE_MSB ? glyphBitmap::Plane::GrayMSB
                                                           : glyphBitmap::Plane::GrayLSB;
  glyphBitmap::draw(bitmap, width, height, twoBit, plane, state, target, clip);
}

// IMPORTANT: This function is in critical rendering path and is called for every pixel. Please keep it as simple and
// efficient as possible.
void GfxRenderer::drawPixel(const int x, const int y, const bool state) const {
  if (isUiSpace()) {
    const auto vp = uiViewport();
    const int nx = vp.toNative(x);
    const int ny = vp.toNative(y);
    const int nw = std::max(1, vp.toNative(x + 1) - nx);
    const int nh = std::max(1, vp.toNative(y + 1) - ny);
    const ScopedCoordSpace native(*this);
    for (int py = ny; py < ny + nh; ++py) {
      for (int px = nx; px < nx + nw; ++px) drawPixel(px, py, state);
    }
    return;
  }
  if (x < clipLeft_ || y < clipTop_ || x >= clipRight_ || y >= clipBottom_) return;
  int phyX = 0;
  int phyY = 0;

  // Note: this call should be inlined for better performance
  rotateCoordinates(orientation, x, y, &phyX, &phyY, panelWidth, panelHeight);

  // Bounds checking against runtime panel dimensions
  if (phyX < 0 || phyX >= panelWidth || phyY < 0 || phyY >= panelHeight) {
    LOG_ERR("GFX", "!! Outside range (%d, %d) -> (%d, %d)", x, y, phyX, phyY);
    return;
  }

  // Tiled grayscale: redirect writes to the strip scratch and clip to the
  // current band. Single predictable branch on the hot per-pixel path.
  uint8_t* target = frameBuffer;
  uint32_t rowY = static_cast<uint32_t>(phyY);
  if (_stripActive) {
    if (phyY < _stripY0 || phyY >= _stripY0 + _stripRows) {
      return;  // pixel outside the band currently being rendered
    }
    target = _stripBuf;
    rowY = static_cast<uint32_t>(phyY - _stripY0);
  }

  // Calculate byte position and bit position
  const uint32_t byteIndex = rowY * panelWidthBytes + (phyX / 8);
  const uint8_t bitPosition = 7 - (phyX % 8);  // MSB first

  const bool eff = framebufferState(renderMode, state);
  if (eff) {
    target[byteIndex] &= ~(1 << bitPosition);  // Clear bit
  } else {
    target[byteIndex] |= 1 << bitPosition;  // Set bit
  }

  // 16 级通路下，把每一个 1 位写入也镜像进 4bpp 缓冲。
  //
  // 为什么必须：那一趟推到面板的是 4bpp 缓冲，只有字形通过 drawGrayscale16Pixel() 主动
  // 写进去过。状态栏、图标、参考线这些走普通 1 位绘制的东西就只会落在帧缓冲里 —— 推出的
  // 画面里它们直接消失（实测：状态栏整条不见了）。
  //
  // 灰度优先：drawGrayscale16Pixel() 先调这里（镜像成 0/15），随后再把精确灰度写回去，
  // 所以字形的中间调不会被这一步抹平成纯黑或纯白。
  //
  // 代价只有一次分支判断，且只在 16 级缓冲活跃时成立 —— 其它所有渲染路径不受影响。
  // / Mirror every 1-bit write into the 4bpp buffer while the 16-level path is active.
  //
  // Required because that pass pushes the 4bpp buffer, and only glyphs write into it by
  // themselves (via drawGrayscale16Pixel). The status bar, icons and guide lines draw with
  // plain 1-bit primitives and would otherwise exist only in the framebuffer -- they vanish
  // from the pushed frame, which is exactly how the status bar went missing on device.
  //
  // Greyscale wins: drawGrayscale16Pixel() calls this first (mirroring 0/15) and writes the
  // precise level afterwards, so glyph mid-tones are not flattened to black or white.
  //
  // One extra branch on the hot path, taken only when that buffer is active.
  if (grayscale16Buffer != nullptr) {
    const size_t grayIndex = static_cast<size_t>(phyY) * (panelWidth / 2) + (phyX / 2);
    const unsigned grayShift = (phyX & 1) * 4;
    const uint8_t level = eff ? 0u : 15u;
    grayscale16Buffer[grayIndex] = (grayscale16Buffer[grayIndex] & ~(0x0Fu << grayShift)) | (level << grayShift);
  }
}

uint8_t GfxRenderer::readRawBit(const int x, const int y) const {
  int px = 0;
  int py = 0;
  rotateCoordinates(orientation, x, y, &px, &py, panelWidth, panelHeight);
  if (px < 0 || py < 0 || px >= panelWidth || py >= panelHeight) return 0;
  const uint8_t byte = frameBuffer[static_cast<size_t>(py) * panelWidthBytes + (px >> 3)];
  return static_cast<uint8_t>((byte >> (7 - (px & 7))) & 1);
}

void GfxRenderer::writeRawBit(const int x, const int y, const uint8_t bit) const {
  int px = 0;
  int py = 0;
  rotateCoordinates(orientation, x, y, &px, &py, panelWidth, panelHeight);
  if (px < 0 || py < 0 || px >= panelWidth || py >= panelHeight) return;
  uint8_t* byte = &frameBuffer[static_cast<size_t>(py) * panelWidthBytes + (px >> 3)];
  const uint8_t mask = static_cast<uint8_t>(1u << (7 - (px & 7)));
  *byte = static_cast<uint8_t>((*byte & ~mask) | (bit != 0 ? mask : 0));
}

uint8_t GfxRenderer::readRawGray(const int x, const int y) const {
  if (grayscale16Buffer == nullptr) return 0xFF;
  int px = 0;
  int py = 0;
  rotateCoordinates(orientation, x, y, &px, &py, panelWidth, panelHeight);
  if (px < 0 || py < 0 || px >= panelWidth || py >= panelHeight) return 0xFF;
  const uint8_t byte = grayscale16Buffer[static_cast<size_t>(py) * (panelWidth / 2) + (px / 2)];
  return static_cast<uint8_t>((byte >> ((px & 1) * 4)) & 0x0F);
}

void GfxRenderer::writeRawGray(const int x, const int y, const uint8_t level) const {
  if (grayscale16Buffer == nullptr) return;
  int px = 0;
  int py = 0;
  rotateCoordinates(orientation, x, y, &px, &py, panelWidth, panelHeight);
  if (px < 0 || py < 0 || px >= panelWidth || py >= panelHeight) return;
  uint8_t* byte = &grayscale16Buffer[static_cast<size_t>(py) * (panelWidth / 2) + (px / 2)];
  const unsigned shift = (px & 1) * 4;
  *byte = static_cast<uint8_t>((*byte & ~(0x0Fu << shift)) | ((level & 0x0F) << shift));
}

namespace {


bool isEmojiBaseCp(const uint32_t cp) {
  return (cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF) ||
         (cp >= 0x2B00 && cp <= 0x2BFF) || cp == 0x00A9 || cp == 0x00AE || cp == 0x203C || cp == 0x2049 ||
         cp == 0x2122 || cp == 0x2139 || cp == 0x3030 || cp == 0x303D || cp == 0x3297 || cp == 0x3299;
}

bool isEmojiExtendCp(const uint32_t cp) {
  return cp == 0xFE0E || cp == 0xFE0F || cp == 0x200D || cp == 0x20E3 ||
         (cp >= 0x1F3FB && cp <= 0x1F3FF) || (cp >= 0xE0020 && cp <= 0xE007F);
}

// Length of a UTF-8 prefix that fits in a 255-byte stack buffer without
// splitting a code point.
size_t utf8Chunk(const char* text, const size_t len, const size_t off) {
  const auto* cursor = reinterpret_cast<const uint8_t*>(text + off);
  size_t used = 0;
  while (off + used < len) {
    const uint8_t* before = cursor;
    const uint32_t cp = utf8NextCodepoint(&cursor);
    if (cp == 0) break;
    const size_t step = static_cast<size_t>(cursor - before);
    if (used + step > 255) break;
    used += step;
  }
  return used == 0 ? (len - off < 255 ? len - off : 255) : used;
}

}  // namespace

bool GfxRenderer::hasEmojiGlyph(const uint32_t cp) const {
  if (emojiFontId_ == 0) return false;
  const auto it = fontMap.find(emojiFontId_);
  if (it == fontMap.end()) return false;
  bool usedReplacement = false;
  return it->second.getGlyph(cp, EpdFontFamily::REGULAR, &usedReplacement) != nullptr && !usedReplacement;
}

size_t GfxRenderer::nextEmojiRun(const char* text, const size_t len, const size_t pos, bool& emoji) const {
  const auto at = [&](const size_t p, uint32_t& cp) -> size_t {
    if (p >= len) {
      cp = 0;
      return 0;
    }
    const auto* cursor = reinterpret_cast<const uint8_t*>(text + p);
    cp = utf8NextCodepoint(&cursor);
    return static_cast<size_t>(cursor - reinterpret_cast<const uint8_t*>(text + p));
  };

  size_t p = pos;
  uint32_t cp = 0;
  const size_t first = at(p, cp);
  if (first == 0) {
    emoji = false;
    return 0;
  }
  if (isEmojiBaseCp(cp) && hasEmojiGlyph(cp)) {
    emoji = true;
    p += first;
    while (p < len) {
      uint32_t next = 0;
      const size_t n = at(p, next);
      if (n == 0) break;
      if (isEmojiBaseCp(next) && hasEmojiGlyph(next)) {
        p += n;
        continue;
      }
      if (isEmojiExtendCp(next)) {
        if (next == 0x200D) {
          // A joiner belongs to the run only when an emoji base follows it.
          size_t q = p + n;
          uint32_t after = 0;
          const size_t an = at(q, after);
          if (an != 0 && isEmojiBaseCp(after) && hasEmojiGlyph(after)) {
            q += an;
            p = q;
            continue;
          }
        } else {
          p += n;
          continue;
        }
      }
      break;
    }
    return p - pos;
  }

  emoji = false;
  p += first;
  while (p < len) {
    uint32_t next = 0;
    const size_t n = at(p, next);
    if (n == 0) break;
    if (isEmojiBaseCp(next) && hasEmojiGlyph(next)) break;
    p += n;
  }
  return p - pos;
}

int GfxRenderer::getTextWidth(const int fontId, const char* text, const EpdFontFamily::Style style,
                              const BidiUtils::BidiBaseDir baseDir) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getTextWidth(fontId, text, style, baseDir));
  }
  if (text == nullptr || *text == '\0') return 0;
  if (emojiFontId_ == 0) return getTextWidthRun(fontId, text, style, baseDir);
  const size_t len = strlen(text);
  bool any = false;
  for (size_t i = 0; i < len;) {
    bool emoji = false;
    const size_t n = nextEmojiRun(text, len, i, emoji);
    if (n == 0) break;
    any |= emoji;
    i += n;
  }
  if (!any) return getTextWidthRun(fontId, text, style, baseDir);

  int total = 0;
  for (size_t i = 0; i < len;) {
    bool emoji = false;
    const size_t n = nextEmojiRun(text, len, i, emoji);
    if (n == 0) break;
    const int runFont = emoji ? emojiFontId_ : fontId;
    size_t off = 0;
    while (off < n) {
      const size_t chunk = utf8Chunk(text + i, n, off);
      if (chunk == 0) break;
      char buf[256];
      memcpy(buf, text + i + off, chunk);
      buf[chunk] = '\0';
      total += getTextWidthRun(runFont, buf, style, baseDir);
      off += chunk;
    }
    i += n;
  }
  return total;
}

int GfxRenderer::getTextWidthRun(const int fontId, const char* text, const EpdFontFamily::Style style,
                              const BidiUtils::BidiBaseDir baseDir) const {
  if (text == nullptr || *text == '\0') {
    return 0;
  }

  // Measure with the same font drawText would render with (see resolveTextFontId)
  // so wrapping, truncation and centering of CJK strings stay consistent.
#ifndef CROSSMUX_UI_PROFILE_HIGH_DPI
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
#endif

  std::string visual;
  const char* renderedText = resolveVisualText(text, visual, baseDir);
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  const int resolvedFontId = resolveTextFontId(fontId, renderedText, style);
#endif
  auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    const int fallbackId = firstRegisteredFallback(fontId, resolvedFontId);
    if (fallbackId == 0) {
      noteFontRouteMissing(resolvedFontId);
      return 0;
    }
    fontIt = fontMap.find(fallbackId);
  }

  if (fontIt->first != fontId) ensureSdGlyphsResident(fontIt->first, renderedText, style, true);

  int w = 0, h = 0;
  fontIt->second.getTextDimensions(renderedText, &w, &h, style);
  return w;
}

void GfxRenderer::drawCenteredText(const int fontId, const int y, const char* text, const bool black,
                                   const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir) const {
  const int x = (getScreenWidth() - getTextWidth(fontId, text, style, baseDir)) / 2;
  drawText(fontId, x, y, text, black, style, baseDir);
}

void GfxRenderer::drawText(const int fontId, const int x, const int y, const char* text, const bool black,
                           const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir,
                           const int8_t tracking) const {
  if (isUiSpace()) {
    const int nativeX = toNativeUi(x);
    const int nativeY = toNativeUi(y);
    const ScopedCoordSpace native(*this);
    drawText(fontId, nativeX, nativeY, text, black, style, baseDir, tracking);
    return;
  }
  if (text == nullptr || *text == '\0') return;
  if (emojiFontId_ == 0) {
    drawTextRun(fontId, x, y, text, black, style, baseDir, tracking);
    return;
  }
  const size_t len = strlen(text);
  bool any = false;
  for (size_t i = 0; i < len;) {
    bool emoji = false;
    const size_t n = nextEmojiRun(text, len, i, emoji);
    if (n == 0) break;
    any |= emoji;
    i += n;
  }
  if (!any) {
    drawTextRun(fontId, x, y, text, black, style, baseDir, tracking);
    return;
  }

  const int normalAsc = getFontAscenderSize(fontId);
  int cursor = x;
  for (size_t i = 0; i < len;) {
    bool emoji = false;
    const size_t n = nextEmojiRun(text, len, i, emoji);
    if (n == 0) break;
    const int runFont = emoji ? emojiFontId_ : fontId;
    const int runY = emoji ? y + normalAsc - getFontAscenderSize(runFont) : y;
    size_t off = 0;
    while (off < n) {
      const size_t chunk = utf8Chunk(text + i, n, off);
      if (chunk == 0) break;
      char buf[256];
      memcpy(buf, text + i + off, chunk);
      buf[chunk] = '\0';
      drawTextRun(runFont, cursor, runY, buf, black, style, baseDir, tracking);
      cursor += getTextWidthRun(runFont, buf, style, baseDir);
      off += chunk;
    }
    i += n;
  }
}

namespace {
// Walks a small-caps run and reports each glyph's uppercase codepoint plus its
// x offset from the run start; returns the run width. Measurement and drawing
// both use this walk, so layout cannot disagree with the pixels. Kerning is
// dropped deliberately (pair metrics would have to be rescaled in both paths,
// and small caps is a Latin-only decoration); tracking still applies.
template <typename Emit>
int smallCapsRun(const EpdFontFamily& family, const char* text, const EpdFontFamily::Style baseStyle,
                 const int8_t tracking, Emit&& emit) {
  int width = 0;
  bool first = true;
  const uint8_t* cursor = reinterpret_cast<const uint8_t*>(text);
  while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
    const uint32_t upper = utf8UppercaseForSmallCaps(cp);
    EpdGlyph solid;
    const EpdGlyph* glyph = family.getGlyphMetrics(upper, solid, baseStyle);
    if (!first) width += tracking;
    emit(upper, width);
    if (glyph != nullptr && glyph != &solid) width += (fp4::toPixel(glyph->advanceX) * 3) / 4;
    first = false;
  }
  return width;
}
}  // namespace

void GfxRenderer::drawTextRun(const int fontId, const int x, const int y, const char* text, const bool black,
                           const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir,
                           const int8_t tracking) const {
  // cannot draw a NULL / empty string
  if (text == nullptr || *text == '\0') {
    return;
  }

  // CSS small caps: one contained branch, so every other text path is untouched.
  if ((style & EpdFontFamily::SMALL_CAPS) != 0) {
    const auto baseStyle = static_cast<EpdFontFamily::Style>(style & ~EpdFontFamily::SMALL_CAPS);
    const int resolvedFontId = resolveTextFontId(fontId, text, baseStyle);
    const auto family = fontMap.find(resolvedFontId);
    if (family != fontMap.end()) {
      // drawTextRun's `y` is the ascent top; the scaled primitive anchors on a baseline,
      // so a top-anchored span used to rise one ascender into the line above.
      const int baselineY = y + getFontAscenderSize(resolvedFontId);
      smallCapsRun(family->second, text, baseStyle, tracking, [&](const uint32_t upper, const int offset) {
        drawScaledCodepoint(family->second, upper, x + offset, baselineY, 192, baseStyle, black);
      });
      return;
    }
    // No resident face for this id: fall through to the normal path, which knows
    // how to draw from an SD font's side tables. Better a plain glyph than a
    // missing line.
  }

  // Weight rules, one place for all of them:
  //   * fake bold (SETTINGS.fakeBold) makes EVERY glyph heavier -- it is a user
  //     "make the text heavier" switch, so it is not gated on BOLD style;
  //   * a run the book marks BOLD must stay one step heavier than the body, so:
  //       - with fake bold off and a real bold design (vector families synthesize
  //         one via wght/embolden; built-in families ship one) the design is used;
  //       - with fake bold off and NO bold design (.cpfont families, single style)
  //         the run gets a 1 px faux bold. Before this, focus reading silently did
  //         nothing on those families while vector fonts showed bold word prefixes;
  //       - with fake bold on, the body gets N px and bold runs N+1 (capped at 3),
  //         so turning fake bold on does not flatten the emphasis;
  //   * when a dilation applies the regular design is drawn instead, so a bold
  //     run is never doubled (design bold + dilation).
  const bool boldRequested = (style & EpdFontFamily::BOLD) != 0;
  bool familyHasBoldDesign = true;
  {
    const auto probe = fontMap.find(fontId);
    if (probe != fontMap.end()) {
      familyHasBoldDesign = probe->second.getData(EpdFontFamily::BOLD) != probe->second.getData(EpdFontFamily::REGULAR);
    }
  }
  uint8_t boldPixels = syntheticBoldPixels;
  bool stripBoldStyle = boldPixels != 0;
  if (boldRequested) {
    if (!familyHasBoldDesign) {
      // No bold design to fall back on: a 1 px faux bold keeps focus-reading word
      // prefixes (and CSS bold) visible on .cpfont families too, one step heavier
      // than the body when fake bold is on.
      if (boldPixels < 3) ++boldPixels;
      stripBoldStyle = true;  // never request a face that does not exist
    } else {
      // A real/synthesized bold design: keep it and let fake bold dilate on top, so
      // "fake bold + focus reading" keeps the emphasis instead of flattening both
      // to the same dilation.
      stripBoldStyle = false;
    }
  }
  const uint8_t activeSyntheticBoldPixels = boldPixels;
  const auto renderStyle =
      stripBoldStyle
          ? static_cast<EpdFontFamily::Style>(static_cast<uint8_t>(style) & ~static_cast<uint8_t>(EpdFontFamily::BOLD))
          : style;

  // Route CJK-bearing strings to the fallback font when the requested font
  // lacks the glyphs (e.g. Chinese book titles drawn with a Latin UI font).
#ifndef CROSSMUX_UI_PROFILE_HIGH_DPI
  const int resolvedFontId = resolveTextFontId(fontId, text, renderStyle);
#endif

  std::string visual;
  const char* renderedText = resolveVisualText(text, visual, baseDir);
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  const int resolvedFontId = resolveTextFontId(fontId, renderedText, renderStyle);
#endif

  if (s_traceText) {
    LOG_DBG("GFX", "text f=%d r=%d x=%d y=%d lh=%d asc=%d '%.40s'", fontId, resolvedFontId, x, y,
            getLineHeight(resolvedFontId), getFontAscenderSize(resolvedFontId), renderedText);
  }
  int yPos = y + getFontAscenderSize(resolvedFontId);
  if (resolvedFontId != fontId) yPos += (getLineHeight(fontId) - getLineHeight(resolvedFontId)) / 2;
  int lastBaseX = x;
  int lastBaseLeft = 0;
  int lastBaseWidth = 0;
  int lastBaseTop = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap

  if (fontCacheManager_ && fontCacheManager_->isScanning()) {
    fontCacheManager_->recordText(renderedText, resolvedFontId, renderStyle);
    return;
  }

  if (resolvedFontId != fontId) ensureSdGlyphsResident(resolvedFontId, renderedText, renderStyle, false);

  int drawnFontId = resolvedFontId;
  auto fontIt = fontMap.find(drawnFontId);
  if (fontIt == fontMap.end()) {
    const int fallbackId = firstRegisteredFallback(fontId, drawnFontId);
    if (fallbackId == 0) {
      noteFontRouteMissing(drawnFontId);
      return;
    }
    drawnFontId = fallbackId;
    fontIt = fontMap.find(drawnFontId);
  }
  if (drawnFontId != resolvedFontId) {
    // Recompute the baseline for the face that will actually draw.
    yPos = y + getFontAscenderSize(drawnFontId);
    if (drawnFontId != fontId) yPos += (getLineHeight(fontId) - getLineHeight(drawnFontId)) / 2;
    if (drawnFontId != fontId) ensureSdGlyphsResident(drawnFontId, renderedText, style, false);
  }
  const auto& font = fontIt->second;

  const char* textCursor = renderedText;
  uint32_t cp;
  uint32_t prevCp = 0;
  bool prevMissing = false;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&textCursor)))) {
    // RTL vowel marks (Hebrew niqqud, Arabic harakat) ride the combining-mark
    // path: zero-advance overlays on the preceding base glyph (applyBidiVisual
    // emits base-then-marks per UAX#9 L3). anchorFor pins position-sensitive
    // niqqud (dagesh, shin/sin dots, holam) to their spot on the base; other
    // marks stay centered, raised above the base or (kasra) at their
    // font-native position. Fonts without their glyphs — the built-ins — miss
    // the getGlyph lookup and skip them, as before.
    if (utf8IsCombiningMark(cp) || BidiUtils::isTransparentMark(cp)) {
      const EpdGlyph* combiningGlyph = font.getGlyph(cp, renderStyle);
      if (!combiningGlyph) continue;
      const auto anchor = combiningMark::anchorFor(cp);
      const int raiseBy =
          combiningMark::raiseAboveBase(anchor, combiningGlyph->top, combiningGlyph->height, lastBaseTop);
      const int combiningX = combiningMark::anchorOver(anchor, lastBaseX, lastBaseLeft, lastBaseWidth,
                                                       combiningGlyph->left, combiningGlyph->width);
      renderCharImpl<TextRotation::None>(*this, renderMode, font, cp, combiningX, yPos - raiseBy, black, renderStyle,
                                         activeSyntheticBoldPixels);
      continue;
    }

#ifdef ENABLE_CHINESE_VERSION
    const uint32_t sourceCp = cp;
#endif
    cp = font.applyLigatures(cp, textCursor, renderStyle);

    // A missing full-block/black-square still gets font-matched metrics so the
    // cursor advances over the rectangle renderCharImpl draws below.
    EpdGlyph solidFallback;
#ifdef ENABLE_CHINESE_VERSION
    bool usedReplacement = false;
    const bool solidMissing = syntheticGlyph::isSolid(cp) && !font.hasCodepoint(cp, renderStyle);
    const EpdGlyph* glyph = solidMissing ? font.getGlyphMetrics(cp, solidFallback, renderStyle)
                                         : font.getGlyph(cp, renderStyle, &usedReplacement);
    if (usedReplacement && fontCacheManager_) {
      fontCacheManager_->reportMissingCodepoint(resolvedFontId, sourceCp, renderStyle);
    }
#else
    const bool solidMissing = syntheticGlyph::isSolid(cp) && !font.hasCodepoint(cp, renderStyle);
    const EpdGlyph* glyph =
        solidMissing ? font.getGlyphMetrics(cp, solidFallback, renderStyle) : font.getGlyph(cp, renderStyle);
#endif

    const bool missing = glyph == nullptr;
    if (prevCp != 0) {
      const auto kernFP = missing || prevMissing ? 0 : font.getKerning(prevCp, cp, renderStyle);
      lastBaseX += fp4::toPixel(prevAdvanceFP + kernFP) + trackingBetween(prevCp, cp, tracking);
    }
    const EpdGlyph placeholder = missing ? missingGlyph::metrics(font.getData(renderStyle)->ascender, cp) : EpdGlyph{};
    if (missing) glyph = &placeholder;

    lastBaseLeft = glyph->left;
    lastBaseWidth = glyph->width;
    lastBaseTop = glyph->top;
    prevAdvanceFP = glyph->advanceX;  // 12.4 fixed-point

    const bool isSupSub = (renderStyle & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    if (isSupSub) {
      // Halve the advance so the cursor advances by the same amount the scaled glyph
      // actually occupies, keeping spacing correct without needing a separate smaller font.
      prevAdvanceFP = (prevAdvanceFP + 1) / 2;
    }

    if (isSupSub) {
      // yPos already carries the vertical offset applied by TextBlock::render().
      renderCharScaled(*this, renderMode, font, cp, lastBaseX, yPos, black, renderStyle, activeSyntheticBoldPixels);
    } else {
      renderCharImpl<TextRotation::None>(*this, renderMode, font, cp, lastBaseX, yPos, black, renderStyle,
                                         activeSyntheticBoldPixels);
    }
    prevCp = cp;
    prevMissing = missing;
  }
}

namespace {
const char* resolveVisualText(const char* text, std::string& visualBuffer, const BidiUtils::BidiBaseDir baseDir) {
  if (!text || *text == '\0') return text;

  if (baseDir != BidiUtils::BidiBaseDir::RTL) {
    // Byte-level scan: skip BiDi when no RTL script lead bytes are present.
    // Hebrew UTF-8 lead bytes: 0xD6-0xD7; Arabic/Syriac: 0xD8-0xDB.
    // This covers all RTL content without false negatives and avoids triggering
    // the full UAX#9 algorithm for Latin-extended, em-dashes, accented text, etc.
    bool hasRtlBytes = false;
    for (const unsigned char* q = reinterpret_cast<const unsigned char*>(text); *q; ++q) {
      if (*q >= 0xD6 && *q <= 0xDB) {
        hasRtlBytes = true;
        break;
      }
    }
    if (!hasRtlBytes) return text;
  }

  if (BidiUtils::applyBidiVisual(text, visualBuffer, static_cast<int>(baseDir)) && !visualBuffer.empty()) {
    return visualBuffer.c_str();
  }
  return text;
}
}  // namespace

uint8_t GfxRenderer::grayLevelForColor(const Color color) {
  switch (color) {
    case Color::Black:
      return 0;
    case Color::White:
      return 15;
    case Color::LightGray:
      return 8;  // 136, slightly darker than the old 170 tone (2026-12-16 design pass)
    case Color::DarkGray:
      return 5;  // 85
    case Color::Clear:
    default:
      return 15;
  }
}

// Composite one pixel of AA geometry over whatever the 16-level canvas already
// holds. Compositing (rather than replacing) is what lets black ink sit on a
// black card and white ink on a black capsule without a fringe.
void GfxRenderer::plotCoverage(const int x, const int y, const float coverage, const uint8_t inkLevel) const {
  if (grayscale16Buffer == nullptr || coverage <= 0.0f) return;
  if (x < clipLeft_ || y < clipTop_ || x >= clipRight_ || y >= clipBottom_) return;
  if (_stripActive) return;  // native gray and strip targets are exclusive
  int phyX = 0;
  int phyY = 0;
  rotateCoordinates(orientation, x, y, &phyX, &phyY, panelWidth, panelHeight);
  if (phyX < 0 || phyX >= panelWidth || phyY < 0 || phyY >= panelHeight) return;
  const size_t index = static_cast<size_t>(phyY) * (panelWidth / 2) + (phyX / 2);
  const unsigned shift = (phyX & 1) * 4;
  const uint8_t oldLevel = static_cast<uint8_t>((grayscale16Buffer[index] >> shift) & 0x0F);
  const uint8_t level = gray_aa::blendLevel(oldLevel, coverage, inkLevel);
  // Interior pixels of a filled shape already hold the ink level. Skipping them
  // avoids the write path; the 1-bit proxy is consistent because every previous
  // write of this level went through the same threshold.
  if (level == oldLevel) return;
  ++s_aaStats_[0];
  // Write both planes here rather than calling drawGrayscale16Pixel(): that
  // would rotate/clip a second time and then call drawPixel() for a third pass.
  grayscale16Buffer[index] = static_cast<uint8_t>((grayscale16Buffer[index] & ~(0x0Fu << shift)) | (level << shift));
  const uint8_t bit = static_cast<uint8_t>(1u << (7 - (phyX & 7)));
  uint8_t* const row = frameBuffer + static_cast<size_t>(phyY) * panelWidthBytes;
  if (framebufferState(renderMode, level < 8)) {
    row[phyX >> 3] &= static_cast<uint8_t>(~bit);
  } else {
    row[phyX >> 3] |= bit;
  }
}

void GfxRenderer::drawLineAA(const int x1, const int y1, const int x2, const int y2, const float halfWidth,
                             const bool state) const {
  const uint8_t ink = state ? 0 : 15;
  const float pad = halfWidth + 1.0f;
  const int minX = static_cast<int>(std::floor(std::min(x1, x2) - pad));
  const int maxX = static_cast<int>(std::ceil(std::max(x1, x2) + pad));
  const int minY = static_cast<int>(std::floor(std::min(y1, y2) - pad));
  const int maxY = static_cast<int>(std::ceil(std::max(y1, y2) + pad));
  s_aaStats_[2] += static_cast<uint32_t>(maxX - minX + 1) * static_cast<uint32_t>(maxY - minY + 1);
  for (int y = minY; y <= maxY; ++y) {
    for (int x = minX; x <= maxX; ++x) {
      const float cov = gray_aa::lineCoverage(static_cast<float>(x), static_cast<float>(y), static_cast<float>(x1),
                                              static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2),
                                              halfWidth);
      if (cov > 0.0f) plotCoverage(x, y, cov, ink);
    }
  }
}

namespace {
// Largest integer dx whose pixel centre at row dy is within `radius` of the
// arc centre. -1 when the row is outside the circle.
int arcRowExtent(const float radius, const int dy) {
  const float t = radius * radius - static_cast<float>(dy) * static_cast<float>(dy);
  if (t <= 0.0f) return -1;
  return static_cast<int>(std::sqrt(t));
}

// Smallest integer dx at row dy whose centre is at or beyond `radius`.
int arcRowInner(const float radius, const int dy) {
  const float t = radius * radius - static_cast<float>(dy) * static_cast<float>(dy);
  if (t <= 0.0f) return 0;
  const float root = std::sqrt(t);
  const int whole = static_cast<int>(root);
  return static_cast<float>(whole) < root ? whole + 1 : whole;
}
}  // namespace

// The interior of a rounded corner is fully covered, so it is written as a
// row span; only the one or two pixels on the circle's edge need coverage. On
// the Home dashboard the corner squares were most of the AA pixel budget.
void GfxRenderer::drawArcAA(const int maxRadius, const int cx, const int cy, const int xDir, const int yDir,
                            const int lineWidth, const bool state) const {
  if (maxRadius <= 0) return;
  const int stroke = std::min(lineWidth, maxRadius);
  const uint8_t ink = state ? 0 : 15;
  const float rOuter = static_cast<float>(maxRadius);
  const float rInner = static_cast<float>(maxRadius - stroke);
  const float outerEdge = rOuter + 0.5f;
  const float outerFull = rOuter - 0.5f;
  const float innerEdge = rInner + 0.5f;
  const float innerFull = rInner - 0.5f;

  for (int dy = 0; dy <= maxRadius; ++dy) {
    const int py = cy + yDir * dy;
    const int xOutEdge = arcRowExtent(outerEdge, dy);
    if (xOutEdge < 0) continue;
    const int xOutFull = arcRowExtent(outerFull, dy);
    const int xInFull = innerEdge > 0.0f ? arcRowInner(innerEdge, dy) : 0;
    const int xInLow = innerFull > 0.0f ? arcRowExtent(innerFull, dy) : -1;
    s_aaStats_[3] += static_cast<uint32_t>(xOutEdge + 1);

    // Fully covered band -> opaque span.
    if (xOutFull >= xInFull) {
      const int start = xDir > 0 ? cx + xInFull : cx - xOutFull;
      fillRect(start, py, xOutFull - xInFull + 1, 1, state);
    }
    // Fractional edges.
    const int innerFirst = std::max(0, xInLow + 1);
    const int innerLast = xInFull - 1;
    for (int dx = innerFirst; dx <= innerLast && dx <= xOutEdge; ++dx) {
      const int px = cx + xDir * dx;
      const float cov = gray_aa::bandCoverage(static_cast<float>(px), static_cast<float>(py),
                                              static_cast<float>(cx), static_cast<float>(cy), rOuter, rInner);
      if (cov > 0.0f) plotCoverage(px, py, cov, ink);
    }
    for (int dx = std::max(0, xOutFull + 1); dx <= xOutEdge; ++dx) {
      const int px = cx + xDir * dx;
      const float cov = gray_aa::bandCoverage(static_cast<float>(px), static_cast<float>(py),
                                              static_cast<float>(cx), static_cast<float>(cy), rOuter, rInner);
      if (cov > 0.0f) plotCoverage(px, py, cov, ink);
    }
  }
}

void GfxRenderer::fillArcAA(const int maxRadius, const int cx, const int cy, const int xDir, const int yDir,
                            const uint8_t inkLevel) const {
  if (maxRadius <= 0) return;
  const Color color = inkLevel == 0     ? Color::Black
                      : inkLevel == 15  ? Color::White
                      : inkLevel == 8   ? Color::LightGray
                                        : Color::DarkGray;
  const float outerEdge = static_cast<float>(maxRadius) + 0.5f;
  const float outerFull = static_cast<float>(maxRadius) - 0.5f;
  for (int dy = 0; dy <= maxRadius; ++dy) {
    const int py = cy + yDir * dy;
    const int xEdge = arcRowExtent(outerEdge, dy);
    if (xEdge < 0) continue;
    const int xFull = arcRowExtent(outerFull, dy);
    s_aaStats_[3] += static_cast<uint32_t>(xEdge + 1);
    if (xFull >= 0) {
      const int start = xDir > 0 ? cx : cx - xFull;
      if (color == Color::Black) {
        fillRect(start, py, xFull + 1, 1, true);
      } else if (color == Color::White) {
        fillRect(start, py, xFull + 1, 1, false);
      } else {
        fillRectDither(start, py, xFull + 1, 1, color);
      }
    }
    for (int dx = std::max(0, xFull + 1); dx <= xEdge; ++dx) {
      const int px = cx + xDir * dx;
      const float cov =
          gray_aa::diskCoverage(static_cast<float>(px), static_cast<float>(py), static_cast<float>(cx),
                                static_cast<float>(cy), static_cast<float>(maxRadius));
      if (cov > 0.0f) plotCoverage(px, py, cov, inkLevel);
    }
  }
}

void GfxRenderer::drawLine(int x1, int y1, int x2, int y2, const bool state) const {
  if (isUiSpace()) {
    const auto vp = uiViewport();
    const int nx1 = vp.toNative(x1);
    const int ny1 = vp.toNative(y1);
    const int nx2 = vp.toNative(x2);
    const int ny2 = vp.toNative(y2);
    const ScopedCoordSpace native(*this);
    drawLine(nx1, ny1, nx2, ny2, state);
    return;
  }
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;
  if (x1 == x2) {
    if (y2 < y1) {
      std::swap(y1, y2);
    }
    for (int y = y1; y <= y2; y++) {
      drawPixel(x1, y, state);
    }
  } else if (y1 == y2) {
    if (x2 < x1) {
      std::swap(x1, x2);
    }
    for (int x = x1; x <= x2; x++) {
      drawPixel(x, y1, state);
    }
  } else {
    // Diagonal lines are the only ones that stair-step: an axis-aligned 1 px
    // line lands exactly on the pixel grid. On the 16-level canvas give the
    // diagonal a fractional edge; the 1-bit path keeps Bresenham byte for byte.
    if (grayscale16Buffer != nullptr && s_grayAA_) {
      drawLineAA(x1, y1, x2, y2, 0.5f, state);
      return;
    }
    // Bresenham's line algorithm — integer arithmetic only
    int dx = x2 - x1;
    int dy = y2 - y1;
    int sx = (dx > 0) ? 1 : -1;
    int sy = (dy > 0) ? 1 : -1;
    dx = sx * dx;  // abs
    dy = sy * dy;  // abs

    int err = dx - dy;
    while (true) {
      drawPixel(x1, y1, state);
      if (x1 == x2 && y1 == y2) break;
      int e2 = 2 * err;
      if (e2 > -dy) {
        err -= dy;
        x1 += sx;
      }
      if (e2 < dx) {
        err += dx;
        y1 += sy;
      }
    }
  }
}

void GfxRenderer::drawLine(int x1, int y1, int x2, int y2, const int lineWidth, const bool state) const {
  if (isUiSpace()) {
    const auto vp = uiViewport();
    const int nx1 = vp.toNative(x1);
    const int ny1 = vp.toNative(y1);
    const int nx2 = vp.toNative(x2);
    const int ny2 = vp.toNative(y2);
    const int nw = vp.lengthToNative(lineWidth);
    const ScopedCoordSpace native(*this);
    drawLine(nx1, ny1, nx2, ny2, nw, state);
    return;
  }
  for (int i = 0; i < lineWidth; i++) {
    drawLine(x1, y1 + i, x2, y2 + i, state);
  }
}

void GfxRenderer::drawRect(const int x, const int y, const int width, const int height, const bool state) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    drawRect(nx, ny, nw, nh, state);
    return;
  }
  drawLine(x, y, x + width - 1, y, state);
  drawLine(x + width - 1, y, x + width - 1, y + height - 1, state);
  drawLine(x + width - 1, y + height - 1, x, y + height - 1, state);
  drawLine(x, y, x, y + height - 1, state);
}

// Border is inside the rectangle
void GfxRenderer::drawRect(const int x, const int y, const int width, const int height, const int lineWidth,
                           const bool state) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const int nlw = toNativeUiLength(lineWidth);
    const ScopedCoordSpace native(*this);
    drawRect(nx, ny, nw, nh, nlw, state);
    return;
  }
  for (int i = 0; i < lineWidth && width - 2 * i > 0 && height - 2 * i > 0; i++) {
    drawRect(x + i, y + i, width - 2 * i, height - 2 * i, state);
  }
}

void GfxRenderer::drawArc(const int maxRadius, const int cx, const int cy, const int xDir, const int yDir,
                          const int lineWidth, const bool state) const {
  if (isUiSpace()) {
    const auto vp = uiViewport();
    const int nr = vp.lengthToNative(maxRadius);
    const int ncx = vp.toNative(cx);
    const int ncy = vp.toNative(cy);
    const int nlw = vp.lengthToNative(lineWidth);
    const ScopedCoordSpace native(*this);
    drawArc(nr, ncx, ncy, xDir, yDir, nlw, state);
    return;
  }
  if (grayscale16Buffer != nullptr && s_grayAA_) {
    drawArcAA(maxRadius, cx, cy, xDir, yDir, lineWidth, state);
    return;
  }
  const int stroke = std::min(lineWidth, maxRadius);
  const int innerRadius = std::max(maxRadius - stroke, 0);
  const int outerRadius = maxRadius;

  if (outerRadius <= 0) {
    return;
  }

  const int outerRadiusSq = outerRadius * outerRadius;
  const int innerRadiusSq = innerRadius * innerRadius;

  int xOuter = outerRadius;
  int xInner = innerRadius;

  for (int dy = 0; dy <= outerRadius; ++dy) {
    while (xOuter > 0 && (xOuter * xOuter + dy * dy) > outerRadiusSq) {
      --xOuter;
    }
    // Keep the smallest x that still lies outside/at the inner radius,
    // i.e. (x^2 + y^2) >= innerRadiusSq.
    while (xInner > 0 && ((xInner - 1) * (xInner - 1) + dy * dy) >= innerRadiusSq) {
      --xInner;
    }

    if (xOuter < xInner) {
      continue;
    }

    const int x0 = cx + xDir * xInner;
    const int x1 = cx + xDir * xOuter;
    const int left = std::min(x0, x1);
    const int width = std::abs(x1 - x0) + 1;
    const int py = cy + yDir * dy;

    fillRect(left, py, width, 1, state);
  }
};

// Border is inside the rectangle, rounded corners
void GfxRenderer::drawRoundedRect(const int x, const int y, const int width, const int height, const int lineWidth,
                                  const int cornerRadius, bool state) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const int nlw = toNativeUiLength(lineWidth);
    const int nr = toNativeUiLength(cornerRadius);
    const ScopedCoordSpace native(*this);
    drawRoundedRect(nx, ny, nw, nh, nlw, nr, state);
    return;
  }
  drawRoundedRect(x, y, width, height, lineWidth, cornerRadius, true, true, true, true, state);
}

// Border is inside the rectangle, rounded corners
void GfxRenderer::drawRoundedRect(const int x, const int y, const int width, const int height, const int lineWidth,
                                  const int cornerRadius, bool roundTopLeft, bool roundTopRight, bool roundBottomLeft,
                                  bool roundBottomRight, bool state) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const int nlw = toNativeUiLength(lineWidth);
    const int nr = toNativeUiLength(cornerRadius);
    const ScopedCoordSpace native(*this);
    drawRoundedRect(nx, ny, nw, nh, nlw, nr, roundTopLeft, roundTopRight, roundBottomLeft, roundBottomRight, state);
    return;
  }
  if (lineWidth <= 0 || width <= 0 || height <= 0) {
    return;
  }

  const int maxRadius = std::min({cornerRadius, width / 2, height / 2});
  if (maxRadius <= 0) {
    drawRect(x, y, width, height, lineWidth, state);
    return;
  }

  const int stroke = std::min(lineWidth, maxRadius);
  const int right = x + width - 1;
  const int bottom = y + height - 1;

  const int horizontalWidth = width - 2 * maxRadius;
  if (horizontalWidth > 0) {
    if (roundTopLeft || roundTopRight) {
      fillRect(x + maxRadius, y, horizontalWidth, stroke, state);
    }
    if (roundBottomLeft || roundBottomRight) {
      fillRect(x + maxRadius, bottom - stroke + 1, horizontalWidth, stroke, state);
    }
  }

  const int verticalHeight = height - 2 * maxRadius;
  if (verticalHeight > 0) {
    if (roundTopLeft || roundBottomLeft) {
      fillRect(x, y + maxRadius, stroke, verticalHeight, state);
    }
    if (roundTopRight || roundBottomRight) {
      fillRect(right - stroke + 1, y + maxRadius, stroke, verticalHeight, state);
    }
  }

  if (roundTopLeft) {
    drawArc(maxRadius, x + maxRadius, y + maxRadius, -1, -1, lineWidth, state);
  }
  if (roundTopRight) {
    drawArc(maxRadius, right - maxRadius, y + maxRadius, 1, -1, lineWidth, state);
  }
  if (roundBottomRight) {
    drawArc(maxRadius, right - maxRadius, bottom - maxRadius, 1, 1, lineWidth, state);
  }
  if (roundBottomLeft) {
    drawArc(maxRadius, x + maxRadius, bottom - maxRadius, -1, 1, lineWidth, state);
  }
}

void GfxRenderer::fillRect(const int x, const int y, const int width, const int height, const bool state) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    fillRect(nx, ny, nw, nh, state);
    return;
  }
  const bool eff = framebufferState(renderMode, state);
  if (eff) {
    fillRectImpl<Color::Black>(x, y, width, height);
  } else {
    fillRectImpl<Color::White>(x, y, width, height);
  }
}

// NOTE: Those are in critical path, and need to be templated to avoid runtime checks for every pixel.
// Any branching must be done outside the loops to avoid performance degradation.
template <>
void GfxRenderer::drawPixelDither<Color::Clear>(const int x, const int y) const {
  // Do nothing
}

template <>
void GfxRenderer::drawPixelDither<Color::Black>(const int x, const int y) const {
  drawPixel(x, y, true);
}

template <>
void GfxRenderer::drawPixelDither<Color::White>(const int x, const int y) const {
  drawPixel(x, y, false);
}

template <>
void GfxRenderer::drawPixelDither<Color::LightGray>(const int x, const int y) const {
  drawPixel(x, y, x % 2 == 0 && y % 2 == 0);
}

template <>
void GfxRenderer::drawPixelDither<Color::DarkGray>(const int x, const int y) const {
  drawPixel(x, y, (x + y) % 2 == 0);  // TODO: maybe find a better pattern?
}

void GfxRenderer::fillRectShade(const int x, const int y, const int width, const int height,
                                const uint8_t level) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    fillRectShade(nx, ny, nw, nh, level);
    return;
  }
  if (level == 0 || width <= 0 || height <= 0) return;
  if (level >= 15) {
    fillRect(x, y, width, height, true);
    return;
  }
  const int x0 = std::max(x, clipLeft_), y0 = std::max(y, clipTop_);
  const int x1 = std::min(x + width, clipRight_), y1 = std::min(y + height, clipBottom_);
  if (x0 >= x1 || y0 >= y1) return;
  if (grayscale16Buffer != nullptr) {
    // A 16-level canvas takes the tone itself. The previous full-height stripe
    // fill overlaid text with a vertical barcode and read far darker than the
    // "light gray" the book asked for.
    const uint8_t gray = static_cast<uint8_t>(level * 17);
    for (int py = y0; py < y1; ++py) {
      for (int px = x0; px < x1; ++px) drawGrayscale16Pixel(px, py, gray);
    }
    return;
  }
  // 1-bit pages: halftone dots. Continuous vertical lines look like a barcode
  // and darken glyph strokes they cross, so every level is a dot lattice whose
  // period follows the ink level (25% matches the LightGray dither elsewhere).
  const int period = level <= 2 ? 4 : level <= 5 ? 3 : level <= 8 ? 2 : 0;
  for (int py = y0; py < y1; ++py) {
    for (int px = x0; px < x1; ++px) {
      const bool ink = period == 0 ? ((px + py) & 1) == 0 : (px % period == 0 && py % period == 0);
      if (ink) drawPixel(px, py, true);
    }
  }
}

void GfxRenderer::fillRectDither(const int x, const int y, const int width, const int height, Color color) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    fillRectDither(nx, ny, nw, nh, color);
    return;
  }
  switch (color) {
    case Color::Clear:
      break;
    case Color::Black:
      fillRectImpl<Color::Black>(x, y, width, height);
      break;
    case Color::White:
      fillRectImpl<Color::White>(x, y, width, height);
      break;
    case Color::LightGray:
      fillRectImpl<Color::LightGray>(x, y, width, height);
      break;
    case Color::DarkGray:
      fillRectImpl<Color::DarkGray>(x, y, width, height);
      break;
  }
}

void GfxRenderer::fillRectScrim(const int x, const int y, const int width, const int height) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    fillRectScrim(nx, ny, nw, nh);
    return;
  }
  if (width <= 0 || height <= 0) return;
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;

  const int screenW = getScreenWidth();
  const int screenH = getScreenHeight();
  const int lx0 = std::max({0, x, clipLeft_});
  const int ly0 = std::max({0, y, clipTop_});
  const int lx1 = std::min({screenW, x + width, clipRight_});
  const int ly1 = std::min({screenH, y + height, clipBottom_});
  if (lx0 >= lx1 || ly0 >= ly1) return;

  int paX, paY, pbX, pbY;
  rotateCoordinates(orientation, lx0, ly0, &paX, &paY, panelWidth, panelHeight);
  rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &pbX, &pbY, panelWidth, panelHeight);
  const int phyX0 = std::min(paX, pbX);
  const int phyX1 = std::max(paX, pbX);
  int phyY0 = std::min(paY, pbY);
  int phyY1 = std::max(paY, pbY);

  uint8_t* target = getWriteTarget();
  const int originY = getWriteOriginY();
  const int writeRows = getWriteRows();
  phyY0 = std::max(phyY0, originY);
  phyY1 = std::min(phyY1, originY + writeRows - 1);
  if (phyY0 > phyY1) return;

  const int byteStart = phyX0 >> 3;
  const int byteEnd = phyX1 >> 3;
  const uint8_t headMask = static_cast<uint8_t>(0xFFu >> (phyX0 & 7));
  const uint8_t tailMask = static_cast<uint8_t>(0xFFu << (7 - (phyX1 & 7)));
  const int32_t stride = static_cast<int32_t>(panelWidthBytes);

  // FADE, never ink. The modal has to make the page behind it recede, and on
  // e-ink that means taking ink away, not adding a speckle: adding black can
  // only darken, never blur, and a uniform wash turns the panel into the grey
  // slab that reads as dirt. So one pixel in four keeps its ink (odd x on odd
  // rows) and everything else inside the rectangle goes to white. The covered
  // area becomes a pale ghost of the page, the modal card (white, 2 px
  // outline) is the only full-contrast object left, and the panel ends up with
  // a quarter of the ink it had -- less to ghost than a dark scrim, not more.
  //
  // framebuffer bit 1 is white, so OR-ing erases here (the opposite of the
  // earlier dark-scrim implementation, which AND-ed to add dots).
  constexpr uint8_t kClearEvenColumns = 0xAA;  // bits 7,5,3,1 -> even x

  const bool gray = grayscale16Buffer != nullptr;
  const int grayStride = panelWidth / 2;

  for (int py = phyY0; py <= phyY1; ++py) {
    const bool evenRow = (py & 1) == 0;
    const uint8_t clearMask = evenRow ? static_cast<uint8_t>(0xFF) : kClearEvenColumns;
    uint8_t* row = target + static_cast<int32_t>(py - originY) * stride;
    if (byteStart == byteEnd) {
      row[byteStart] |= static_cast<uint8_t>(clearMask & headMask & tailMask);
    } else {
      row[byteStart] |= static_cast<uint8_t>(clearMask & headMask);
      for (int i = byteStart + 1; i < byteEnd; ++i) row[i] |= clearMask;
      row[byteEnd] |= static_cast<uint8_t>(clearMask & tailMask);
    }
    if (gray) {
      // Same rule on the 16-level plane: the cleared pixels are raised to
      // white, the kept ones keep their tone (AA text, images), so the page
      // stays a faint ghost instead of a flat grey slab.
      uint8_t* grow = grayscale16Buffer + static_cast<size_t>(py) * grayStride;
      const int firstByte = phyX0 >> 1;
      const int lastByte = phyX1 >> 1;
      for (int i = firstByte; i <= lastByte; ++i) {
        const int x0 = i * 2;  // even pixel -> low nibble
        if (x0 >= phyX0 && x0 <= phyX1) {
          grow[i] = static_cast<uint8_t>((grow[i] & 0xF0u) | 0x0F);
        }
        if (evenRow && x0 + 1 >= phyX0 && x0 + 1 <= phyX1) {
          grow[i] = static_cast<uint8_t>((grow[i] & 0x0Fu) | 0xF0);
        }
      }
    }
  }
}

template <Color C>
void GfxRenderer::fillRectImpl(const int x, const int y, const int width, const int height) const {

  if constexpr (C == Color::Clear) return;
  if (width <= 0 || height <= 0) return;
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;

  // Clip in logical space.
  const int screenW = getScreenWidth();
  const int screenH = getScreenHeight();
  const int lx0 = std::max({0, x, clipLeft_});
  const int ly0 = std::max({0, y, clipTop_});
  const int lx1 = std::min({screenW, x + width, clipRight_});
  const int ly1 = std::min({screenH, y + height, clipBottom_});
  if (lx0 >= lx1 || ly0 >= ly1) return;

  // 16 级通路：矩形填充也要进 4bpp 缓冲。
  //
  // 下面那套字节级填充为了速度**直接写帧缓冲**，绕开 drawPixel()，因此不会被镜像 ——
  // 实测表现就是状态栏的文字回来了（字形走 drawPixel），而进度条整条不见（它是一块
  // 填充矩形）。这里在 16 级缓冲活跃时改走逐像素，让 drawPixel() 的镜像生效。
  //
  // 只有这一条路会变慢，而且只在 16 级那一趟；别的渲染路径仍然走下面的字节级填充。
  // / 16-level path: rectangle fills have to reach the 4bpp buffer too.
  //
  // The byte-level fill below writes the framebuffer DIRECTLY for speed and therefore
  // bypasses drawPixel(), so it is not mirrored -- on device that showed up as the status
  // bar text coming back (glyphs go through drawPixel) while the progress bar vanished
  // entirely (it is a filled rect). With that buffer active this walks pixel by pixel so
  // the mirroring applies. Only this path slows down, and only during the 16-level pass;
  // every other render path keeps the byte-level fill below.
  if (grayscale16Buffer != nullptr) {
    // Map every fill colour to its real 4-bit level. Treating LightGray/DarkGray
    // as "not black" painted them white, which is why the home dashboard's card
    // and chart frames vanished once the home screen moved onto the 16-level
    // canvas (their backgrounds are dithered grays).
    int gray = 0;
    if constexpr (C == Color::Black) {
      gray = 0;
    } else if constexpr (C == Color::White) {
      gray = 255;
    } else if constexpr (C == Color::LightGray) {
      gray = 136;
    } else if constexpr (C == Color::DarkGray) {
      gray = 85;
    } else {
      return;
    }

    // Large fills (the dashboard cards, chart and tiles are most of the home
    // page) must not call drawGrayscale16Pixel() once per pixel: that repeats
    // the rotation, the clip and the B/W-proxy write for every pixel. Rotate the
    // rect once, then write 4bpp nibbles and the 1-bit proxy row-wise. Rotation
    // is rigid, so the physical bbox of the two corners is exactly the filled
    // rect. The resulting image is identical to the per-pixel path.
    int paX, paY, pbX, pbY;
    rotateCoordinates(orientation, lx0, ly0, &paX, &paY, panelWidth, panelHeight);
    rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &pbX, &pbY, panelWidth, panelHeight);
    int phyX0 = std::max(0, std::min(paX, pbX));
    int phyX1 = std::min(panelWidth - 1, std::max(paX, pbX));
    int phyY0 = std::max(0, std::min(paY, pbY));
    int phyY1 = std::min(panelHeight - 1, std::max(paY, pbY));
    if (phyX0 > phyX1 || phyY0 > phyY1) return;

    const uint8_t level = static_cast<uint8_t>((static_cast<unsigned>(gray) + 8) / 17);
    const uint8_t pair = static_cast<uint8_t>((level << 4) | level);
    const int grayStride = panelWidth / 2;
    const int fbStartByte = phyX0 >> 3;
    const int fbEndByte = phyX1 >> 3;
    const uint8_t fbHeadMask = static_cast<uint8_t>(0xFFu >> (phyX0 & 7));
    const uint8_t fbTailMask = static_cast<uint8_t>(0xFFu << (7 - (phyX1 & 7)));
    const bool proxyBlack = level < 8;

    for (int py = phyY0; py <= phyY1; ++py) {
      uint8_t* grow = grayscale16Buffer + static_cast<size_t>(py) * grayStride;
      const int firstByte = phyX0 >> 1;
      const int lastByte = phyX1 >> 1;
      // 4bpp layout matches drawGrayscale16Pixel(): even x is the low nibble,
      // odd x the high nibble.
      if (firstByte == lastByte) {
        const uint8_t mask =
            (phyX0 != phyX1) ? 0xFF : ((phyX0 & 1) != 0 ? 0xF0 : 0x0F);
        grow[firstByte] = static_cast<uint8_t>((grow[firstByte] & ~mask) | (pair & mask));
      } else {
        if ((phyX0 & 1) != 0) {
          grow[firstByte] = static_cast<uint8_t>((grow[firstByte] & 0x0F) | (level << 4));
        } else {
          grow[firstByte] = pair;
        }
        if (lastByte > firstByte + 1) {
          memset(grow + firstByte + 1, pair, static_cast<size_t>(lastByte - firstByte - 1));
        }
        if ((phyX1 & 1) != 0) {
          grow[lastByte] = pair;
        } else {
          grow[lastByte] = static_cast<uint8_t>((grow[lastByte] & 0xF0) | level);
        }
      }

      uint8_t* brow = frameBuffer + static_cast<size_t>(py) * panelWidthBytes;
      if (fbStartByte == fbEndByte) {
        const uint8_t mask = static_cast<uint8_t>(fbHeadMask & fbTailMask);
        if (proxyBlack) {
          brow[fbStartByte] &= static_cast<uint8_t>(~mask);
        } else {
          brow[fbStartByte] |= mask;
        }
      } else if (proxyBlack) {
        brow[fbStartByte] &= static_cast<uint8_t>(~fbHeadMask);
        if (fbEndByte > fbStartByte + 1) {
          memset(brow + fbStartByte + 1, 0x00, static_cast<size_t>(fbEndByte - fbStartByte - 1));
        }
        brow[fbEndByte] &= static_cast<uint8_t>(~fbTailMask);
      } else {
        brow[fbStartByte] |= fbHeadMask;
        if (fbEndByte > fbStartByte + 1) {
          memset(brow + fbStartByte + 1, 0xFF, static_cast<size_t>(fbEndByte - fbStartByte - 1));
        }
        brow[fbEndByte] |= fbTailMask;
      }
    }
    return;
  }

  // Rotate the two opposing logical corners into physical-framebuffer space.
  // The bounding rect in physical space is the rect we need to fill — rotation
  // is rigid (no shear/stretch) so the bbox of the two corners IS the rect.
  int paX, paY, pbX, pbY;
  rotateCoordinates(orientation, lx0, ly0, &paX, &paY, panelWidth, panelHeight);
  rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &pbX, &pbY, panelWidth, panelHeight);

  const int phyX0 = std::min(paX, pbX);
  const int phyX1 = std::max(paX, pbX);  // inclusive
  int phyY0 = std::min(paY, pbY);
  int phyY1 = std::max(paY, pbY);

  // Strip mode: clip Y range to the active band and redirect writes.
  uint8_t* target = getWriteTarget();
  const int originY = getWriteOriginY();
  const int writeRows = getWriteRows();
  phyY0 = std::max(phyY0, originY);
  phyY1 = std::min(phyY1, originY + writeRows - 1);
  if (phyY0 > phyY1) return;

  // Bit/byte layout: MSB-first within a byte, so phyX → bit (7 - (phyX & 7)).
  // Head and tail masks cover only the in-rect bits of the first/last byte.
  const int byteStart = phyX0 >> 3;
  const int byteEnd = phyX1 >> 3;  // inclusive
  const uint8_t headMask = static_cast<uint8_t>(0xFFu >> (phyX0 & 7));
  const uint8_t tailMask = static_cast<uint8_t>(0xFFu << (7 - (phyX1 & 7)));
  const int32_t panelStride = static_cast<int32_t>(panelWidthBytes);

  if constexpr (C == Color::Black || C == Color::White) {
    // Solid fill. Framebuffer: 0 = black, 1 = white.
    const uint8_t fillByte = (C == Color::Black) ? 0x00u : 0xFFu;
    for (int py = phyY0; py <= phyY1; ++py) {
      uint8_t* row = target + static_cast<int32_t>(py - originY) * panelStride;
      if (byteStart == byteEnd) {
        const uint8_t mask = headMask & tailMask;
        if constexpr (C == Color::Black) {
          row[byteStart] &= static_cast<uint8_t>(~mask);
        } else {
          row[byteStart] |= mask;
        }
      } else {
        if constexpr (C == Color::Black) {
          row[byteStart] &= static_cast<uint8_t>(~headMask);
          if (byteEnd > byteStart + 1) {
            memset(row + byteStart + 1, fillByte, byteEnd - byteStart - 1);
          }
          row[byteEnd] &= static_cast<uint8_t>(~tailMask);
        } else {
          row[byteStart] |= headMask;
          if (byteEnd > byteStart + 1) {
            memset(row + byteStart + 1, fillByte, byteEnd - byteStart - 1);
          }
          row[byteEnd] |= tailMask;
        }
      }
    }
  } else {
    // Dither (LightGray / DarkGray). Both patterns have period 2 in logical
    // (x, y), so per physical row we precompute one byte that represents the
    // pattern across an 8-pixel stretch — every full byte in the row uses
    // that same value.
    //
    // dlxPerPhyX / dlyPerPhyX: how logical (x, y) change as phyX increments
    // along a physical row. Derived from inverting rotateCoordinates.
    int dlxPerPhyX = 0, dlyPerPhyX = 0;
    switch (orientation) {
      case Portrait:
        dlxPerPhyX = 0;
        dlyPerPhyX = 1;
        break;
      case PortraitInverted:
        dlxPerPhyX = 0;
        dlyPerPhyX = -1;
        break;
      case LandscapeClockwise:
        dlxPerPhyX = -1;
        dlyPerPhyX = 0;
        break;
      case LandscapeCounterClockwise:
        dlxPerPhyX = 1;
        dlyPerPhyX = 0;
        break;
    }

    // The dither pattern has period 2 in logical space, and each orientation
    // maps py to logical coords with a fixed parity relationship. The
    // blackMask byte therefore repeats with period 2 in py. Precompute both
    // variants outside the row loop to eliminate the per-row switch + 8-bit
    // construction loop.
    uint8_t blackMasks[2];
    for (int parityIdx = 0; parityIdx < 2; ++parityIdx) {
      const int samplePy = phyY0 + parityIdx;
      int lxBase = 0, lyBase = 0;
      switch (orientation) {
        case Portrait:
          lxBase = panelHeight - 1 - samplePy;
          lyBase = byteStart * 8;
          break;
        case PortraitInverted:
          lxBase = samplePy;
          lyBase = panelWidth - 1 - byteStart * 8;
          break;
        case LandscapeClockwise:
          lxBase = panelWidth - 1 - byteStart * 8;
          lyBase = panelHeight - 1 - samplePy;
          break;
        case LandscapeCounterClockwise:
          lxBase = byteStart * 8;
          lyBase = samplePy;
          break;
      }
      uint8_t mask = 0;
      for (int b = 0; b < 8; ++b) {
        const int lx = lxBase + b * dlxPerPhyX;
        const int ly = lyBase + b * dlyPerPhyX;
        bool isBlack;
        if constexpr (C == Color::LightGray) {
          isBlack = ((lx & 1) == 0) && ((ly & 1) == 0);
        } else {  // DarkGray
          isBlack = (((lx + ly) & 1) == 0);
        }
        if (isBlack) mask |= static_cast<uint8_t>(1u << (7 - b));
      }
      blackMasks[samplePy & 1] = mask;
    }

    for (int py = phyY0; py <= phyY1; ++py) {
      const uint8_t blackMask = blackMasks[py & 1];
      const uint8_t whiteMask = static_cast<uint8_t>(~blackMask);

      // Dither writes BOTH inks (the slow path called drawPixel for every
      // pixel — setting or clearing — so we must do the same). Inside the
      // rect mask: write whiteMask (1s where white, 0s where black). Outside
      // the rect mask: leave the framebuffer untouched.
      uint8_t* row = target + static_cast<int32_t>(py - originY) * panelStride;
      if (byteStart == byteEnd) {
        const uint8_t rectMask = headMask & tailMask;
        row[byteStart] = static_cast<uint8_t>((row[byteStart] & ~rectMask) | (rectMask & whiteMask));
      } else {
        row[byteStart] = static_cast<uint8_t>((row[byteStart] & ~headMask) | (headMask & whiteMask));
        if (byteEnd > byteStart + 1) {
          // Period 2, so every full byte in this row is exactly whiteMask.
          memset(row + byteStart + 1, whiteMask, byteEnd - byteStart - 1);
        }
        row[byteEnd] = static_cast<uint8_t>((row[byteEnd] & ~tailMask) | (tailMask & whiteMask));
      }
    }
  }
}

template void GfxRenderer::fillRectImpl<Color::Black>(int, int, int, int) const;
template void GfxRenderer::fillRectImpl<Color::White>(int, int, int, int) const;
template void GfxRenderer::fillRectImpl<Color::LightGray>(int, int, int, int) const;
template void GfxRenderer::fillRectImpl<Color::DarkGray>(int, int, int, int) const;

void GfxRenderer::maskRoundedRectOutsideCorners(const int x, const int y, const int width, const int height,
                                                const int radius, const Color color) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const int nr = toNativeUiLength(radius);
    const ScopedCoordSpace native(*this);
    maskRoundedRectOutsideCorners(nx, ny, nw, nh, nr, color);
    return;
  }
  if (radius <= 0 || color == Color::Clear) {
    return;
  }

  const int rr = radius - 1;
  const int rr2 = rr * rr;
  for (int dy = 0; dy < radius; dy++) {
    for (int dx = 0; dx < radius; dx++) {
      const int tx = rr - dx;
      const int ty = rr - dy;
      if (tx * tx + ty * ty > rr2) {
        if (color == Color::White || color == Color::Black) {
          bool state = color == Color::Black;
          drawPixel(x + dx, y + dy, state);                           // top-left
          drawPixel(x + width - 1 - dx, y + dy, state);               // top-right
          drawPixel(x + dx, y + height - 1 - dy, state);              // bottom-left
          drawPixel(x + width - 1 - dx, y + height - 1 - dy, state);  // bottom-right
        } else if (color == Color::LightGray) {
          drawPixelDither<Color::LightGray>(x + dx, y + dy);                           // top-left
          drawPixelDither<Color::LightGray>(x + width - 1 - dx, y + dy);               // top-right
          drawPixelDither<Color::LightGray>(x + dx, y + height - 1 - dy);              // bottom-left
          drawPixelDither<Color::LightGray>(x + width - 1 - dx, y + height - 1 - dy);  // bottom-right
        } else if (color == Color::DarkGray) {
          drawPixelDither<Color::DarkGray>(x + dx, y + dy);                           // top-left
          drawPixelDither<Color::DarkGray>(x + width - 1 - dx, y + dy);               // top-right
          drawPixelDither<Color::DarkGray>(x + dx, y + height - 1 - dy);              // bottom-left
          drawPixelDither<Color::DarkGray>(x + width - 1 - dx, y + height - 1 - dy);  // bottom-right
        }
      }
    }
  }
}

GfxRenderer::RoundedClipScope::RoundedClipScope(const GfxRenderer& r, int x, int y, int width, int height,
                                                int radius)
    : renderer_(r),
      previous_{r.clipLeft_, r.clipTop_, r.clipRight_, r.clipBottom_},
      x_(x),
      y_(y),
      width_(width),
      height_(height),
      radius_(radius) {
  if (r.isUiSpace()) {
    r.mapUiRect(x_, y_, width_, height_);
    radius_ = r.toNativeUiLength(radius_);
  }
  const int x0 = std::max(x_, previous_[0]);
  const int y0 = std::max(y_, previous_[1]);
  const int x1 = std::min(x_ + width_, previous_[0] + previous_[2]);
  const int y1 = std::min(y_ + height_, previous_[1] + previous_[3]);
  const auto setRawClip = [this](const int lx, const int ly, const int lw, const int lh) {
    renderer_.clipLeft_ = lx;
    renderer_.clipTop_ = ly;
    renderer_.clipRight_ = lx + lw;
    renderer_.clipBottom_ = ly + lh;
  };

  // Degenerate shapes and radii beyond the wedge budget still get the plain
  // rectangular clip: content is bounded, it just is not corner-masked.
  if (radius_ < 1 || width_ < radius_ * 2 || height_ < radius_ * 2 || radius_ > kMaxRadius || r._stripActive) {
    setRawClip(x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0));
    return;
  }

  setRawClip(x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0));

  const int screenW = renderer_.getNativeWidth();
  const int screenH = renderer_.getNativeHeight();
  int n = 0;
  bool overflow = false;
  for (int corner = 0; corner < 4; ++corner) {
    for (int dy = 0; dy < radius; ++dy) {
      for (int dx = 0; dx < radius; ++dx) {
        if (!rounded_clip::wedgePixel(dx, dy, radius)) continue;
        int px = 0;
        int py = 0;
        rounded_clip::cornerPixel(corner, dx, dy, x, y, width, height, &px, &py);
        if (px < 0 || py < 0 || px >= screenW || py >= screenH) continue;
        if (n >= kMaxWedge) {
          overflow = true;
          break;
        }
        ink_[n] = renderer_.readRawBit(px, py);
        gray_[n] = renderer_.readRawGray(px, py);
        ++n;
      }
      if (overflow) break;
    }
    if (overflow) break;
  }
  count_ = n;
  // A short buffer would restore only part of the corners, which looks worse
  // than the plain rectangular clip. Keep the clip, skip the restore.
  active_ = !overflow;
}

GfxRenderer::RoundedClipScope::~RoundedClipScope() {
  if (active_ && count_ > 0) {
    // Restore through a full-screen clip: the saved pixels may sit outside the
    // intersection this scope installed, and they must land exactly as saved.
    renderer_.clipLeft_ = 0;
    renderer_.clipTop_ = 0;
    renderer_.clipRight_ = 32767;
    renderer_.clipBottom_ = 32767;
    const int screenW = renderer_.getNativeWidth();
    const int screenH = renderer_.getNativeHeight();
    int n = 0;
    for (int corner = 0; corner < 4 && n < count_; ++corner) {
      for (int dy = 0; dy < radius_ && n < count_; ++dy) {
        for (int dx = 0; dx < radius_ && n < count_; ++dx) {
          if (!rounded_clip::wedgePixel(dx, dy, radius_)) continue;
          int px = 0;
          int py = 0;
          rounded_clip::cornerPixel(corner, dx, dy, x_, y_, width_, height_, &px, &py);
          if (px < 0 || py < 0 || px >= screenW || py >= screenH) continue;
          renderer_.writeRawBit(px, py, ink_[n]);
          if (gray_[n] != 0xFF) renderer_.writeRawGray(px, py, gray_[n]);
          ++n;
        }
      }
    }
  }
  renderer_.clipLeft_ = previous_[0];
  renderer_.clipTop_ = previous_[1];
  renderer_.clipRight_ = previous_[2];
  renderer_.clipBottom_ = previous_[3];
}

template <Color color>
void GfxRenderer::fillArc(const int maxRadius, const int cx, const int cy, const int xDir, const int yDir) const {
  if (maxRadius <= 0) return;

  if constexpr (color == Color::Clear) {
    return;
  }

  const int radiusSq = maxRadius * maxRadius;

  // Avoid sqrt by scanning from outer radius inward while y grows.
  int x = maxRadius;
  for (int dy = 0; dy <= maxRadius; ++dy) {
    while (x > 0 && (x * x + dy * dy) > radiusSq) {
      --x;
    }
    if (x < 0) break;

    const int py = cy + yDir * dy;
    if (py < 0 || py >= getScreenHeight()) continue;

    int x0 = cx;
    int x1 = cx + xDir * x;
    if (x0 > x1) std::swap(x0, x1);
    const int width = x1 - x0 + 1;

    if (width <= 0) continue;

    if constexpr (color == Color::Black) {
      fillRect(x0, py, width, 1, true);
    } else if constexpr (color == Color::White) {
      fillRect(x0, py, width, 1, false);
    } else {
      // LightGray / DarkGray: use existing dithered fill path.
      fillRectDither(x0, py, width, 1, color);
    }
  }
}

void GfxRenderer::fillRoundedRect(const int x, const int y, const int width, const int height, const int cornerRadius,
                                  const Color color) const {
  fillRoundedRect(x, y, width, height, cornerRadius, true, true, true, true, color);
}

void GfxRenderer::fillRoundedRect(const int x, const int y, const int width, const int height, const int cornerRadius,
                                  bool roundTopLeft, bool roundTopRight, bool roundBottomLeft, bool roundBottomRight,
                                  const Color color) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const int nr = toNativeUiLength(cornerRadius);
    const ScopedCoordSpace native(*this);
    fillRoundedRect(nx, ny, nw, nh, nr, roundTopLeft, roundTopRight, roundBottomLeft, roundBottomRight, color);
    return;
  }
  if (width <= 0 || height <= 0) {
    return;
  }

  // Assume if we're not rounding all corners then we are only rounding one side
  const int roundedSides = (!roundTopLeft || !roundTopRight || !roundBottomLeft || !roundBottomRight) ? 1 : 2;
  const int maxRadius = std::min({cornerRadius, width / roundedSides, height / roundedSides});
  if (maxRadius <= 0) {
    fillRectDither(x, y, width, height, color);
    return;
  }

  const int horizontalWidth = width - 2 * maxRadius;
  if (horizontalWidth > 0) {
    fillRectDither(x + maxRadius + 1, y, horizontalWidth - 2, height, color);
  }

  const int leftFillTop = y + (roundTopLeft ? (maxRadius + 1) : 0);
  const int leftFillBottom = y + height - 1 - (roundBottomLeft ? (maxRadius + 1) : 0);
  if (leftFillBottom >= leftFillTop) {
    fillRectDither(x, leftFillTop, maxRadius + 1, leftFillBottom - leftFillTop + 1, color);
  }

  const int rightFillTop = y + (roundTopRight ? (maxRadius + 1) : 0);
  const int rightFillBottom = y + height - 1 - (roundBottomRight ? (maxRadius + 1) : 0);
  if (rightFillBottom >= rightFillTop) {
    fillRectDither(x + width - maxRadius - 1, rightFillTop, maxRadius + 1, rightFillBottom - rightFillTop + 1, color);
  }

  auto fillArcTemplated = [this](int maxRadius, int cx, int cy, int xDir, int yDir, Color color) {
    // The straight bands above are pixel-exact; only the rounded corner can
    // stair-step. On the 16-level canvas rasterise it with coverage and the
    // same tone the band fill used.
    if (grayscale16Buffer != nullptr && s_grayAA_ && color != Color::Clear) {
      fillArcAA(maxRadius, cx, cy, xDir, yDir, grayLevelForColor(color));
      return;
    }
    switch (color) {
      case Color::Clear:
        break;
      case Color::Black:
        fillArc<Color::Black>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::White:
        fillArc<Color::White>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::LightGray:
        fillArc<Color::LightGray>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::DarkGray:
        fillArc<Color::DarkGray>(maxRadius, cx, cy, xDir, yDir);
        break;
    }
  };

  if (roundTopLeft) {
    fillArcTemplated(maxRadius, x + maxRadius, y + maxRadius, -1, -1, color);
  }

  if (roundTopRight) {
    fillArcTemplated(maxRadius, x + width - maxRadius - 1, y + maxRadius, 1, -1, color);
  }

  if (roundBottomRight) {
    fillArcTemplated(maxRadius, x + width - maxRadius - 1, y + height - maxRadius - 1, 1, 1, color);
  }

  if (roundBottomLeft) {
    fillArcTemplated(maxRadius, x + maxRadius, y + height - maxRadius - 1, -1, 1, color);
  }
}

void GfxRenderer::drawImage(const uint8_t bitmap[], const int x, const int y, const int width, const int height) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    drawImage(bitmap, nx, ny, nw, nh);
    return;
  }
  int rotatedX = 0;
  int rotatedY = 0;
  rotateCoordinates(orientation, x, y, &rotatedX, &rotatedY, panelWidth, panelHeight);
  // Rotate origin corner
  switch (orientation) {
    case Portrait:
      rotatedY = rotatedY - height;
      break;
    case PortraitInverted:
      rotatedX = rotatedX - width;
      break;
    case LandscapeClockwise:
      rotatedY = rotatedY - height;
      rotatedX = rotatedX - width;
      break;
    case LandscapeCounterClockwise:
      break;
  }
  // TODO: Rotate bits
  display.drawImage(bitmap, rotatedX, rotatedY, width, height);
}

void GfxRenderer::drawMaskAA(const uint8_t* bits, const int srcW, const int srcH, const int dx, const int dy,
                             const int dstW, const int dstH, const bool maskInverted, const bool inkBlack,
                             const bool rotate90, const bool mirrorX) const {
  if (isUiSpace()) {
    int nx = dx, ny = dy, nw = dstW, nh = dstH;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace pixelNative(*this);
    drawMaskAA(bits, srcW, srcH, nx, ny, nw, nh, maskInverted, inkBlack, rotate90, mirrorX);
    return;
  }
  if (bits == nullptr || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return;
  const bool aa = grayscale16Buffer != nullptr && s_grayAA_;
  const int rowBytes = (srcW + 7) / 8;
  const uint8_t inkLevel = inkBlack ? 0 : 15;
  const bool native = (dstW == srcW && dstH == srcH);
  if (aa) s_aaStats_[1] += static_cast<uint32_t>(dstW) * static_cast<uint32_t>(dstH);

  if (!aa) {
    // Historical nearest-neighbour plot. Kept byte-identical so every 1-bit
    // page (and every non-ReadPico panel) is unaffected.
    if (rotate90) {
      for (int row = 0; row < srcH; ++row) {
        for (int col = 0; col < srcW; ++col) {
          const uint8_t byte = bits[row * rowBytes + (col >> 3)];
          const bool ink = maskInverted ? ((byte >> (7 - (col & 7))) & 1u) == 0
                                        : ((byte >> (7 - (col & 7))) & 1u) != 0;
          if (ink) drawPixel(dx + (srcH - 1 - row), dy + col, inkBlack);
        }
      }
      return;
    }
    for (int oy = 0; oy < dstH; ++oy) {
      const int sy = oy * srcH / dstH;
      for (int ox = 0; ox < dstW; ++ox) {
        int sx = ox * srcW / dstW;
        if (mirrorX) sx = srcW - 1 - sx;
        const uint8_t byte = bits[sy * rowBytes + (sx >> 3)];
        const bool ink = maskInverted ? ((byte >> (7 - (sx & 7))) & 1u) == 0
                                      : ((byte >> (7 - (sx & 7))) & 1u) != 0;
        if (ink) drawPixel(dx + ox, dy + oy, inkBlack);
      }
    }
    return;
  }

  if (rotate90) {
    // 90-degree mapping used by drawIcon(): source row -> logical x, source
    // column -> logical y. Coverage is computed in source space, so the
    // rotation cannot change the anti-aliasing.
    for (int sy = 0; sy < srcH; ++sy) {
      for (int sx = 0; sx < srcW; ++sx) {
        const float cov = gray_aa::maskNeighbourhoodUniform(bits, rowBytes, srcW, srcH, sx, sy, maskInverted)
                              ? gray_aa::maskTexel(bits, rowBytes, srcW, srcH, sx, sy, maskInverted)
                              : gray_aa::maskCoverage(bits, rowBytes, srcW, srcH, static_cast<float>(sx),
                                                      static_cast<float>(sy), 1.0f, 1.0f, maskInverted);
        if (cov > 0.0f) plotCoverage(dx + (srcH - 1 - sy), dy + sx, cov, inkLevel);
      }
    }
    return;
  }

  const float su = static_cast<float>(srcW) / static_cast<float>(dstW);
  const float sv = static_cast<float>(srcH) / static_cast<float>(dstH);
  for (int oy = 0; oy < dstH; ++oy) {
    for (int ox = 0; ox < dstW; ++ox) {
      float cov;
      if (native && !mirrorX &&
          gray_aa::maskNeighbourhoodUniform(bits, rowBytes, srcW, srcH, ox, oy, maskInverted)) {
        cov = gray_aa::maskTexel(bits, rowBytes, srcW, srcH, ox, oy, maskInverted);
      } else {
        float u0 = static_cast<float>(ox) * su;
        const float v0 = static_cast<float>(oy) * sv;
        if (mirrorX) u0 = static_cast<float>(srcW) - u0 - su;
        cov = gray_aa::maskCoverage(bits, rowBytes, srcW, srcH, u0, v0, su, sv, maskInverted);
      }
      if (cov > 0.0f) plotCoverage(dx + ox, dy + oy, cov, inkLevel);
    }
  }
}

void GfxRenderer::drawIcon(const uint8_t bitmap[], const int x, const int y, const int size) const {
  // Icons are square and 1bpp (MSB-first, bit==0 = ink). drawMaskAA keeps the
  // legacy (size-1-row, col) mapping so callers do not change, and adds
  // coverage on the 16-level canvas.
  drawMaskAA(bitmap, size, size, x, y, size, size, true, true, true);
}

void GfxRenderer::drawIconInverted(const uint8_t bitmap[], const int x, const int y, const int size) const {
  drawMaskAA(bitmap, size, size, x, y, size, size, true, false, true);
}

bool GfxRenderer::drawBitmapCropToFill(const Bitmap& bitmap, const int x, const int y, const int targetWidth,
                                       const int targetHeight) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = targetWidth, nh = targetHeight;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    return drawBitmapCropToFill(bitmap, nx, ny, nw, nh);
  }
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return false;
  const int sourceWidth = bitmap.getWidth();
  const int sourceHeight = bitmap.getHeight();
  if (sourceWidth <= 0 || sourceHeight <= 0 || targetWidth <= 0 || targetHeight <= 0) return false;

  int scaledWidth = targetWidth;
  int scaledHeight =
      static_cast<int>((static_cast<int64_t>(sourceHeight) * targetWidth + sourceWidth - 1) / sourceWidth);
  if (scaledHeight < targetHeight) {
    scaledHeight = targetHeight;
    scaledWidth =
        static_cast<int>((static_cast<int64_t>(sourceWidth) * targetHeight + sourceHeight - 1) / sourceHeight);
  }
  const int cropLeft = (scaledWidth - targetWidth) / 2;
  const int cropTop = (scaledHeight - targetHeight) / 2;

  // On a 16-level canvas the cover can keep its continuous tones: drawBitmap-
  // Grayscale16() reads Gray8 rows and writes 4-bit levels. 1-bit sources keep
  // the run-based path below.
  if (grayscale16Buffer != nullptr && !bitmap.is1Bit()) {
    const float cropFX = scaledWidth > 0 ? (2.0f * cropLeft / scaledWidth) : 0.0f;
    const float cropFY = scaledHeight > 0 ? (2.0f * cropTop / scaledHeight) : 0.0f;
    return drawBitmapGrayscale16(bitmap, x, y, targetWidth, targetHeight, cropFX, cropFY, true);
  }

  // Same bounded two-row working set as drawBitmap(); a scaled image buffer would exceed the RAM budget.
  const int outputRowSize = (sourceWidth + 3) / 4;
  const size_t scratchSize = static_cast<size_t>(outputRowSize) + bitmap.getRowBytes();
  if (!bitmap.ensureDrawScratch(scratchSize)) {
    LOG_ERR("GFX", "Failed to allocate crop-fill row buffers (%u bytes)", static_cast<unsigned>(scratchSize));
    return false;
  }
  uint8_t* const outputRow = bitmap.drawScratch.get();
  uint8_t* const rowBytes = outputRow + outputRowSize;

  const GfxRenderer::RenderMode mode = getRenderMode();
  const auto runPixel = mapTwoBitPixel(mode, 0);
  for (int sourceRow = 0; sourceRow < sourceHeight; ++sourceRow) {
    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read crop-fill row %d", sourceRow);
      return false;
    }

    const int logicalRow = bitmap.isTopDown() ? sourceRow : sourceHeight - 1 - sourceRow;
    const int rowTop = logicalRow * scaledHeight / sourceHeight - cropTop;
    const int rowBottom = (logicalRow + 1) * scaledHeight / sourceHeight - cropTop;
    const int clippedTop = std::max(0, rowTop);
    const int clippedBottom = std::min(targetHeight, rowBottom);
    if (clippedTop >= clippedBottom) continue;

    int runStart = -1;
    for (int sourceX = 0; sourceX <= sourceWidth; ++sourceX) {
      bool draw = false;
      if (sourceX < sourceWidth) {
        const uint8_t value = outputRow[sourceX / 4] >> (6 - ((sourceX * 2) % 8)) & 0x3;
        draw = mapTwoBitPixel(mode, value).draw;
      }
      if (draw && runStart < 0) {
        runStart = sourceX;
      } else if (!draw && runStart >= 0) {
        const int runLeft = runStart * scaledWidth / sourceWidth - cropLeft;
        const int runRight = sourceX * scaledWidth / sourceWidth - cropLeft;
        const int clippedLeft = std::max(0, runLeft);
        const int clippedRight = std::min(targetWidth, runRight);
        if (clippedLeft < clippedRight) {
          fillRect(x + clippedLeft, y + clippedTop, clippedRight - clippedLeft, clippedBottom - clippedTop,
                   runPixel.state);
        }
        runStart = -1;
      }
    }
  }
  return true;
}

uint8_t GfxRenderer::getGrayscaleLevels() const { return grayscaleLevels(display); }

bool GfxRenderer::beginGrayscale16() {
  if (grayscale16Buffer || _stripActive || !frameBuffer || getGrayscaleLevels() != 16) return false;
  grayscale16Buffer = beginNativeGray(display);
  if (!grayscale16Buffer) return false;
  setRenderMode(BW);
  clearScreen();  // Retain a B/W proxy for popup drawing and subsequent AA.
  // A new UI viewport invalidates the retained canvas: pages only draw their
  // content, so the previous scale's pixels would survive in the gaps. Clear
  // both the 4bpp canvas and the proxy once per viewport change.
  const auto vp = uiViewport();
  if (vp.scalePermille != lastGrayScale_ || vp.width != lastGrayWidth_ || vp.height != lastGrayHeight_) {
    const ScopedCoordSpace native(*this);
    fillRect(0, 0, getNativeWidth(), getNativeHeight(), false);
    lastGrayScale_ = vp.scalePermille;
    lastGrayWidth_ = vp.width;
    lastGrayHeight_ = vp.height;
  }
  return true;
}

bool GfxRenderer::beginGrayscale16FromFrameBuffer() {
  if (grayscale16Buffer || _stripActive || !frameBuffer || getGrayscaleLevels() != 16) return false;
  grayscale16Buffer = beginNativeGrayFrom1bpp(display, frameBuffer);
  if (!grayscale16Buffer) return false;
  setRenderMode(BW);
  return true;
}

bool GfxRenderer::commitGrayscale16Area(int x, int y, int width, int height, const bool clean) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    return commitGrayscale16Area(nx, ny, nw, nh, clean);
  }
  if (!grayscale16Buffer || width <= 0 || height <= 0) return false;

  const int lx0 = std::max(0, x);
  const int ly0 = std::max(0, y);
  const int lx1 = std::min(getScreenWidth(), x + width);
  const int ly1 = std::min(getScreenHeight(), y + height);
  if (lx0 >= lx1 || ly0 >= ly1) return false;

  int paX, paY, pbX, pbY;
  rotateCoordinates(orientation, lx0, ly0, &paX, &paY, panelWidth, panelHeight);
  rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &pbX, &pbY, panelWidth, panelHeight);
  const int phyX0 = std::max(0, std::min(paX, pbX));
  const int phyY0 = std::max(0, std::min(paY, pbY));
  const int phyX1 = std::min(panelWidth - 1, std::max(paX, pbX));
  const int phyY1 = std::min(panelHeight - 1, std::max(paY, pbY));
  if (phyX0 > phyX1 || phyY0 > phyY1) return false;

  const bool committed =
      commitNativeGrayArea(display, frameBuffer, static_cast<uint16_t>(phyX0), static_cast<uint16_t>(phyY0),
                           static_cast<uint16_t>(phyX1 - phyX0 + 1), static_cast<uint16_t>(phyY1 - phyY0 + 1),
                           clean);
  if (!committed) cancelNativeGray(display);
  grayscale16Buffer = nullptr;
  if (committed) {
    uiFastRefreshCount = 0;
    // The glass now shows this frame; a later band diff is only meaningful
    // within the same screen session.
    noteFramePresented();
  }
  return committed;
}

bool GfxRenderer::commitGrayscale16Areas(const GrayAreaRect* areas, const int count, const bool clean) const {
  if (isUiSpace()) {
    if (areas == nullptr || count <= 0 || count > 12) return false;
    GrayAreaRect mapped[12];
    for (int i = 0; i < count; ++i) {
      mapped[i] = areas[i];
      mapUiRect(mapped[i].x, mapped[i].y, mapped[i].width, mapped[i].height);
    }
    const ScopedCoordSpace native(*this);
    return commitGrayscale16Areas(mapped, count, clean);
  }
  if (!grayscale16Buffer || areas == nullptr || count <= 0) return false;
  constexpr int kMaxAreas = 12;
  if (count > kMaxAreas) return false;

  freeink::GrayArea physical[kMaxAreas];
  int physicalCount = 0;
  for (int i = 0; i < count; ++i) {
    const GrayAreaRect& area = areas[i];
    if (area.width <= 0 || area.height <= 0) continue;
    const int lx0 = std::max(0, area.x);
    const int ly0 = std::max(0, area.y);
    const int lx1 = std::min(getScreenWidth(), area.x + area.width);
    const int ly1 = std::min(getScreenHeight(), area.y + area.height);
    if (lx0 >= lx1 || ly0 >= ly1) continue;

    int paX, paY, pbX, pbY;
    rotateCoordinates(orientation, lx0, ly0, &paX, &paY, panelWidth, panelHeight);
    rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &pbX, &pbY, panelWidth, panelHeight);
    const int phyX0 = std::max(0, std::min(paX, pbX));
    const int phyY0 = std::max(0, std::min(paY, pbY));
    const int phyX1 = std::min(panelWidth - 1, std::max(paX, pbX));
    const int phyY1 = std::min(panelHeight - 1, std::max(paY, pbY));
    if (phyX0 > phyX1 || phyY0 > phyY1) continue;
    physical[physicalCount++] = {static_cast<uint16_t>(phyX0), static_cast<uint16_t>(phyY0),
                                 static_cast<uint16_t>(phyX1 - phyX0 + 1),
                                 static_cast<uint16_t>(phyY1 - phyY0 + 1)};
  }
  if (physicalCount == 0) return false;

  const bool committed = commitNativeGrayAreas(display, physical, physicalCount, clean);
  if (!committed) cancelNativeGray(display);
  grayscale16Buffer = nullptr;
  if (committed) {
    uiFastRefreshCount = 0;
    noteFramePresented();
  }
  return committed;
}

void GfxRenderer::requestFullRefreshNext() const {
  nextRefreshOverridePending = true;
  nextRefreshOverride = HalDisplay::FULL_REFRESH;
  nextRefreshOverrideFromGray = false;
  uiFastRefreshCount = 0;
}

bool GfxRenderer::commitGrayscale16(bool clean) const {
  if (!grayscale16Buffer) return false;
  // An explicit one-shot promotion (screen repair, the tap-zone REFRESH action,
  // the control centre's ghost clean) targets the next present. A 16-level page
  // is such a present, but commitNativeGray() cannot see the flag, so without
  // this the request is swallowed: the page the user asked to clean never gets a
  // clean, and the stale flag later fires on an unrelated 1-bit frame. A FULL
  // promotion therefore turns this commit into a GC16 clean sweep; any other
  // promoted mode is already satisfied by the gray waveform itself, but the flag
  // is still consumed so it cannot fire later.
  const bool explicitPromotion = nextRefreshOverridePending && !nextRefreshOverrideFromGray;
  const bool promotedClean = explicitPromotion && nextRefreshOverride == HalDisplay::FULL_REFRESH;
  // This frame is about to rewrite every line with a gray-capable waveform, so a
  // promotion left by the previous gray frame is already satisfied (Home ->
  // Library, Home -> detail page).
  if (nextRefreshOverridePending && nextRefreshOverrideFromGray) {
    nextRefreshOverridePending = false;
  }
  const bool committed = commitNativeGray(display, clean || promotedClean);
  if (!committed) {
    cancelNativeGray(display);
  } else if (explicitPromotion) {
    // Consumed on success only: a failed gray pass leaves the request armed for
    // the caller's B/W fallback (which runs displayBuffer()).
    nextRefreshOverridePending = false;
  }
  grayscale16Buffer = nullptr;
  if (committed && !promotedClean) {
    // A 16-level frame leaves midtones on the glass. The next 1-bit page's
    // FAST/DU waveform cannot erase them, so a card, cover or anti-aliased
    // glyph turns into a ghost as soon as the user leaves the page. Promote the
    // next B/W presentation to a FULL GC16 sweep; the one-shot override is
    // consumed by displayBuffer()/displayBufferAsync(). Skipped when this very
    // commit ran a clean sweep: the midtones are already gone.
    nextRefreshOverridePending = true;
    nextRefreshOverride = HalDisplay::FULL_REFRESH;
    nextRefreshOverrideFromGray = true;
  }
  if (committed) noteFramePresented();
  return committed;
}

void GfxRenderer::presentOverlay() const {
  // A 16-level pass is still open: the page and the overlay are both in the
  // 4bpp front, so one gray commit presents them together. No GC16, no flash,
  // and the page keeps its anti-aliasing while the dialog is up.
  if (grayscale16Buffer != nullptr) {
    commitGrayscale16(false);
    return;
  }
  displayBuffer(HalDisplay::FAST_REFRESH, DisplayRefreshContext::TransientUi);
}

bool GfxRenderer::restartGrayscale16Canvas() const {
  if (!grayscale16Buffer) return false;
  grayscale16Buffer = beginNativeGray(display);
  if (!grayscale16Buffer) return false;
  clearScreen();  // B/W proxy, same as beginGrayscale16()
  return true;
}

void GfxRenderer::cancelGrayscale16() const {
  if (grayscale16Buffer) cancelNativeGray(display);
  grayscale16Buffer = nullptr;
}

void GfxRenderer::drawGrayscale16Pixel(const int x, const int y, const uint8_t gray) const {
  if (isUiSpace()) {
    const auto vp = uiViewport();
    const int nx = vp.toNative(x);
    const int ny = vp.toNative(y);
    const int nw = std::max(1, vp.toNative(x + 1) - nx);
    const int nh = std::max(1, vp.toNative(y + 1) - ny);
    const ScopedCoordSpace native(*this);
    for (int py = ny; py < ny + nh; ++py) {
      for (int px = nx; px < nx + nw; ++px) drawGrayscale16Pixel(px, py, gray);
    }
    return;
  }
  if (!grayscale16Buffer || x < 0 || y < 0 || x >= getScreenWidth() || y >= getScreenHeight()) return;
  if (x < clipLeft_ || y < clipTop_ || x >= clipRight_ || y >= clipBottom_) return;
  int px, py;
  rotateCoordinates(orientation, x, y, &px, &py, panelWidth, panelHeight);
  const size_t index = static_cast<size_t>(py) * (panelWidth / 2) + px / 2;
  const uint8_t level = (static_cast<unsigned>(gray) + 8) / 17;
  const unsigned shift = (px & 1) * 4;
  // 顺序很重要：drawPixel() 现在也会镜像进这个缓冲（把普通 1 位绘制带进来），所以先把
  // B/W 代理写掉，再把精确灰度覆盖上去 —— 反过来会把字形的中间调冲成纯黑或纯白。
  // / Order matters: drawPixel() now mirrors into this buffer too (that is what carries
  // plain 1-bit drawing such as the status bar), so write the B/W proxy first and overlay
  // the precise level after it; the other order would flatten mid-tones.
  drawPixel(x, y, level < 8);
  grayscale16Buffer[index] = (grayscale16Buffer[index] & ~(0x0Fu << shift)) | (level << shift);
}

bool GfxRenderer::drawBitmapGrayscale16(const Bitmap& bitmap, const int x, const int y, const int maxWidth,
                                        const int maxHeight, const float cropX, const float cropY,
                                        const bool fillBounds) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = maxWidth, nh = maxHeight;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace pixelNative(*this);
    return drawBitmapGrayscale16(bitmap, nx, ny, nw, nh, cropX, cropY, fillBounds);
  }
  // Match drawBitmap(): never drive the long per-row source read while the font cache is
  // mid-scan, so a cover draw cannot interleave with (or starve) a prewarm pass.
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return false;
  if (!grayscale16Buffer || !std::isfinite(cropX) || !std::isfinite(cropY) || cropX < 0 || cropX >= 1 || cropY < 0 ||
      cropY >= 1 || bitmap.getWidth() <= 0 || bitmap.getHeight() <= 0)
    return false;
  const int width = bitmap.getWidth(), height = bitmap.getHeight();
  const int cropPixX = std::floor(width * cropX / 2), cropPixY = std::floor(height * cropY / 2);
  float scale = 1;
  if (fillBounds) {
    const float sx = maxWidth > 0 ? maxWidth / ((1 - cropX) * width) : 1e9f;
    const float sy = maxHeight > 0 ? maxHeight / ((1 - cropY) * height) : 1e9f;
    scale = std::min(sx, sy);
  } else {
    if (maxWidth > 0) scale = std::min(scale, maxWidth / ((1 - cropX) * width));
    if (maxHeight > 0) scale = std::min(scale, maxHeight / ((1 - cropY) * height));
  }
  // At most 2048 Gray8 pixels + 8192 source bytes, bounded by Bitmap headers.
  if (!bitmap.ensureDrawScratch(static_cast<size_t>(width) + bitmap.getRowBytes())) {
    LOG_ERR("GFX", "Failed to allocate native BMP rows");
    return false;
  }
  const int sourceWidth = width - cropPixX * 2, sourceHeight = height - cropPixY * 2;
  if (sourceWidth <= 0 || sourceHeight <= 0) return false;
  const int targetWidth = fillBounds ? maxWidth : static_cast<int>(std::floor((sourceWidth - 1) * scale)) + 1;
  const int targetHeight = fillBounds ? maxHeight : static_cast<int>(std::floor((sourceHeight - 1) * scale)) + 1;
  uint8_t* row = bitmap.drawScratch.get();
  uint8_t* source = row + width;
  // Area-average downscale for shrinking draws (a 132x184 cover from a larger
  // thumbnail). Upscaling keeps the nearest/replication path: accumulating a box
  // while stretching leaves destination rows with no source row at all, which
  // reads as smeared/striped covers.
  const bool downscale = scale < 1.0f;
  if (downscale) {
    static memory::ByteBuffer boxScratch;
    const size_t boxBytes = static_cast<size_t>(panelWidth) * (2 + 2 + 4 + 4);
    if (!boxScratch) boxScratch = memory::makePsramByteBufferNoThrow(boxBytes);
    if (boxScratch) {
      uint16_t* boxX0 = reinterpret_cast<uint16_t*>(boxScratch.get());
      uint16_t* boxX1 = boxX0 + panelWidth;
      uint32_t* boxSum = reinterpret_cast<uint32_t*>(boxX1 + panelWidth);
      uint32_t* boxCnt = boxSum + panelWidth;
      const int accumWidth = std::min(targetWidth, static_cast<int>(panelWidth));
      for (int dx = 0; dx < accumWidth; ++dx) {
        boxX0[dx] = static_cast<uint16_t>(cropPixX + dx * sourceWidth / targetWidth);
        int x1 = cropPixX + (dx + 1) * sourceWidth / targetWidth;
        if (x1 <= boxX0[dx]) x1 = boxX0[dx] + 1;
        if (x1 > width) x1 = width;
        boxX1[dx] = static_cast<uint16_t>(x1);
      }
      int pendingDestY = -1;
      const auto flushBoxRow = [&](const int destY) {
        if (destY < 0) return;
        for (int destX = 0; destX < accumWidth; ++destX) {
          // Per-column count: at a fractional scale neighbouring columns map to
          // one or two source pixels; dividing both by the same number produced
          // alternating light/dark columns (vertical stripes on the cover).
          if (boxCnt[destX] == 0) continue;
          const int level = static_cast<int>((boxSum[destX] + boxCnt[destX] / 2) / boxCnt[destX]);
          drawGrayscale16Pixel(x + destX, y + destY, static_cast<uint8_t>(level));
        }
      };
      for (int fileY = 0; fileY < height; ++fileY) {
        if (bitmap.readNextRow(row, source, nullptr, Bitmap::RowOutput::Gray8) != BmpReaderError::Ok) return false;
        const int sourceY = bitmap.isTopDown() ? fileY : height - 1 - fileY;
        if (sourceY < cropPixY || sourceY >= height - cropPixY) continue;
        const int relativeY = sourceY - cropPixY;
        const int destY = (relativeY * targetHeight + sourceHeight - 1) / sourceHeight;
        if (destY >= targetHeight) continue;
        if (destY != pendingDestY) {
          flushBoxRow(pendingDestY);
          std::memset(boxSum, 0, sizeof(uint32_t) * static_cast<size_t>(accumWidth));
          std::memset(boxCnt, 0, sizeof(uint32_t) * static_cast<size_t>(accumWidth));
          pendingDestY = destY;
        }
        for (int destX = 0; destX < accumWidth; ++destX) {
          const int sx0 = boxX0[destX];
          const int sx1 = boxX1[destX];
          unsigned sum = 0;
          for (int sx = sx0; sx < sx1; ++sx) sum += row[sx];
          boxSum[destX] += sum;
          boxCnt[destX] += static_cast<uint32_t>(sx1 - sx0);
        }
      }
      flushBoxRow(pendingDestY);
      return true;
    }
  }
  if (fillBounds && (targetWidth > sourceWidth || targetHeight > sourceHeight)) {
    // Cover-fill upscales (a 162x270 cache thumbnail into a 193x270 cell).
    // Replicate each cropped source row across every destination row it owns
    // and sample each destination column directly, so no edge pixel is skipped.
    for (int fileY = 0; fileY < height; ++fileY) {
      if (bitmap.readNextRow(row, source, nullptr, Bitmap::RowOutput::Gray8) != BmpReaderError::Ok) return false;
      const int sourceY = bitmap.isTopDown() ? fileY : height - 1 - fileY;
      if (sourceY < cropPixY || sourceY >= height - cropPixY) continue;
      const int relativeY = sourceY - cropPixY;
      const int dy0 = (relativeY * targetHeight + sourceHeight - 1) / sourceHeight;
      int dy1 = ((relativeY + 1) * targetHeight + sourceHeight - 1) / sourceHeight;
      if (dy0 >= targetHeight) break;
      if (dy1 > targetHeight) dy1 = targetHeight;
      for (int destY = dy0; destY < dy1; ++destY) {
        for (int destX = 0; destX < targetWidth; ++destX) {
          const int sourceX = cropPixX + destX * sourceWidth / targetWidth;
          drawGrayscale16Pixel(x + destX, y + destY, row[sourceX]);
        }
      }
    }
    return true;
  }
  // Nearest/replication path: one source row per destination row.
  for (int fileY = 0; fileY < height; ++fileY) {
    if (bitmap.readNextRow(row, source, nullptr, Bitmap::RowOutput::Gray8) != BmpReaderError::Ok) return false;
    const int sourceY = bitmap.isTopDown() ? fileY : height - 1 - fileY;
    if (sourceY < cropPixY || sourceY >= height - cropPixY) continue;
    const int relativeY = sourceY - cropPixY;
    const int destY = (relativeY * targetHeight + sourceHeight - 1) / sourceHeight;
    if (destY >= targetHeight || destY * sourceHeight / targetHeight != relativeY) continue;
    for (int destX = 0; destX < targetWidth; ++destX) {
      const int sourceX = cropPixX + destX * sourceWidth / targetWidth;
      drawGrayscale16Pixel(x + destX, y + destY, row[sourceX]);
    }
  }
  return true;
}

bool GfxRenderer::drawBitmap(const Bitmap& bitmap, const int x, const int y, const int maxWidth, const int maxHeight,
                             const float cropX, const float cropY, const bool preserveTransparency) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = maxWidth, nh = maxHeight;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    return drawBitmap(bitmap, nx, ny, nw, nh, cropX, cropY, preserveTransparency);
  }
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return false;
  // For 1-bit bitmaps, use optimized 1-bit rendering path (no crop support for 1-bit)
  if (bitmap.is1Bit() && cropX == 0.0f && cropY == 0.0f) {
    return drawBitmap1Bit(bitmap, x, y, maxWidth, maxHeight);
  }

  float scale = 1.0f;
  bool isScaled = false;
  int cropPixX = std::floor(bitmap.getWidth() * cropX / 2.0f);
  int cropPixY = std::floor(bitmap.getHeight() * cropY / 2.0f);
  LOG_DBG("GFX", "Cropping %dx%d by %dx%d pix, is %s", bitmap.getWidth(), bitmap.getHeight(), cropPixX, cropPixY,
          bitmap.isTopDown() ? "top-down" : "bottom-up");

  const float croppedWidth = (1.0f - cropX) * static_cast<float>(bitmap.getWidth());
  const float croppedHeight = (1.0f - cropY) * static_cast<float>(bitmap.getHeight());
  bool hasTargetBounds = false;
  float fitScale = 1.0f;

  if (maxWidth > 0 && croppedWidth > 0.0f) {
    fitScale = static_cast<float>(maxWidth) / croppedWidth;
    hasTargetBounds = true;
  }

  if (maxHeight > 0 && croppedHeight > 0.0f) {
    const float heightScale = static_cast<float>(maxHeight) / croppedHeight;
    fitScale = hasTargetBounds ? std::min(fitScale, heightScale) : heightScale;
    hasTargetBounds = true;
  }

  if (hasTargetBounds && fitScale < 1.0f) {
    scale = fitScale;
    isScaled = true;
  }
  LOG_DBG("GFX", "Scaling by %f - %s", scale, isScaled ? "scaled" : "not scaled");

  // Calculate output row size (2 bits per pixel, packed into bytes)
  // IMPORTANT: Use int, not uint8_t, to avoid overflow for images > 1020 pixels wide
  const int outputRowSize = (bitmap.getWidth() + 3) / 4;
  const bool useTransparency = preserveTransparency && bitmap.hasTransparency();
  const size_t scratchSize = static_cast<size_t>(outputRowSize) + bitmap.getRowBytes() +
                             (useTransparency ? static_cast<size_t>(bitmap.getWidth()) : 0);
  if (!bitmap.ensureDrawScratch(scratchSize)) {
    LOG_ERR("GFX", "!! Failed to allocate BMP row buffers");
    return false;
  }
  uint8_t* const outputRow = bitmap.drawScratch.get();
  uint8_t* const rowBytes = outputRow + outputRowSize;
  uint8_t* const opacityRow = useTransparency ? rowBytes + bitmap.getRowBytes() : nullptr;

  for (int bmpY = 0; bmpY < (bitmap.getHeight() - cropPixY); bmpY++) {
    // The BMP's (0, 0) is the bottom-left corner (if the height is positive, top-left if negative).
    // Screen's (0, 0) is the top-left corner.
    int screenY = -cropPixY + (bitmap.isTopDown() ? bmpY : bitmap.getHeight() - 1 - bmpY);
    if (isScaled) {
      screenY = std::floor(screenY * scale);
    }
    screenY += y;  // the offset should not be scaled
    if (screenY >= getScreenHeight()) {
      break;
    }

    if (bitmap.readNextRow(outputRow, rowBytes, opacityRow) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from bitmap", bmpY);

      return false;
    }

    if (screenY < 0) {
      continue;
    }

    if (bmpY < cropPixY) {
      // Skip the row if it's outside the crop area
      continue;
    }

    for (int bmpX = cropPixX; bmpX < bitmap.getWidth() - cropPixX; bmpX++) {
      int screenX = bmpX - cropPixX;
      if (isScaled) {
        screenX = std::floor(screenX * scale);
      }
      screenX += x;  // the offset should not be scaled
      if (screenX >= getScreenWidth()) {
        break;
      }
      if (screenX < 0) {
        continue;
      }

      const uint8_t val = outputRow[bmpX / 4] >> (6 - ((bmpX * 2) % 8)) & 0x3;

      if (useTransparency && !opacityRow[bmpX]) {
        continue;
      }
      auto pixel = mapTwoBitPixel(renderMode, val);
      if (renderMode == BW && useTransparency && val >= 3) pixel = {true, false};
      if (pixel.draw) drawPixel(screenX, screenY, pixel.state);
    }
  }

  const int sourceWidth = bitmap.getWidth() - cropPixX * 2;
  const int sourceHeight = bitmap.getHeight() - cropPixY * 2;
  const int renderedWidth = isScaled ? static_cast<int>(std::floor((sourceWidth - 1) * scale)) + 1 : sourceWidth;
  const int renderedHeight = isScaled ? static_cast<int>(std::floor((sourceHeight - 1) * scale)) + 1 : sourceHeight;
  preserveImagePolarity(x, y, renderedWidth, renderedHeight);
  return true;
}

bool GfxRenderer::drawBitmap1Bit(const Bitmap& bitmap, const int x, const int y, const int maxWidth,
                                 const int maxHeight) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = maxWidth, nh = maxHeight;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    return drawBitmap1Bit(bitmap, nx, ny, nw, nh);
  }
  float scale = 1.0f;
  bool isScaled = false;
  if (maxWidth > 0 && bitmap.getWidth() > maxWidth) {
    scale = static_cast<float>(maxWidth) / static_cast<float>(bitmap.getWidth());
    isScaled = true;
  }
  if (maxHeight > 0 && bitmap.getHeight() > maxHeight) {
    scale = std::min(scale, static_cast<float>(maxHeight) / static_cast<float>(bitmap.getHeight()));
    isScaled = true;
  }

  // For 1-bit BMP, output is still 2-bit packed (for consistency with readNextRow)
  const int outputRowSize = (bitmap.getWidth() + 3) / 4;
  const size_t scratchSize = static_cast<size_t>(outputRowSize) + bitmap.getRowBytes();
  if (!bitmap.ensureDrawScratch(scratchSize)) {
    LOG_ERR("GFX", "!! Failed to allocate 1-bit BMP row buffers");
    return false;
  }
  uint8_t* const outputRow = bitmap.drawScratch.get();
  uint8_t* const rowBytes = outputRow + outputRowSize;

  for (int bmpY = 0; bmpY < bitmap.getHeight(); bmpY++) {
    // Read rows sequentially using readNextRow
    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from 1-bit bitmap", bmpY);

      return false;
    }

    // Calculate screen Y based on whether BMP is top-down or bottom-up
    const int bmpYOffset = bitmap.isTopDown() ? bmpY : bitmap.getHeight() - 1 - bmpY;
    int screenY = y + (isScaled ? static_cast<int>(std::floor(bmpYOffset * scale)) : bmpYOffset);
    if (screenY >= getScreenHeight()) {
      continue;  // Continue reading to keep row counter in sync
    }
    if (screenY < 0) {
      continue;
    }

    for (int bmpX = 0; bmpX < bitmap.getWidth(); bmpX++) {
      int screenX = x + (isScaled ? static_cast<int>(std::floor(bmpX * scale)) : bmpX);
      if (screenX >= getScreenWidth()) {
        break;
      }
      if (screenX < 0) {
        continue;
      }

      // Get 2-bit value (result of readNextRow quantization)
      const uint8_t val = outputRow[bmpX / 4] >> (6 - ((bmpX * 2) % 8)) & 0x3;

      // For 1-bit source: 0 or 1 -> map to black (0,1,2) or white (3)
      // val < 3 means black pixel (draw it)
      if (val < 3) {
        drawPixel(screenX, screenY, true);
      }
      // White pixels (val == 3) are not drawn (leave background)
    }
  }

  const int renderedWidth =
      isScaled ? static_cast<int>(std::floor((bitmap.getWidth() - 1) * scale)) + 1 : bitmap.getWidth();
  const int renderedHeight =
      isScaled ? static_cast<int>(std::floor((bitmap.getHeight() - 1) * scale)) + 1 : bitmap.getHeight();
  preserveImagePolarity(x, y, renderedWidth, renderedHeight);
  return true;
}

void GfxRenderer::preserveImagePolarity(const int x, const int y, const int width, const int height) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = width, nh = height;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    preserveImagePolarity(nx, ny, nw, nh);
    return;
  }
  if (renderMode != BW || !display.isInverted() || _stripActive || !frameBuffer || width <= 0 || height <= 0) return;

  const int lx0 = std::max(x, clipLeft_);
  const int ly0 = std::max(y, clipTop_);
  const int lx1 = std::min(x + width, clipRight_);
  const int ly1 = std::min(y + height, clipBottom_);
  if (lx0 >= lx1 || ly0 >= ly1) return;

  int ax, ay, bx, by;
  rotateCoordinates(orientation, lx0, ly0, &ax, &ay, panelWidth, panelHeight);
  rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &bx, &by, panelWidth, panelHeight);

  int left = std::max(0, std::min(ax, bx));
  int right = std::min(static_cast<int>(panelWidth) - 1, std::max(ax, bx));
  int top = std::max(0, std::min(ay, by));
  int bottom = std::min(static_cast<int>(panelHeight) - 1, std::max(ay, by));
  if (left > right || top > bottom) return;

  for (int row = top; row <= bottom; row++) {
    uint8_t* rowData = frameBuffer + static_cast<uint32_t>(row) * panelWidthBytes;
    int col = left;
    while (col <= right && (col & 7) != 0) {
      rowData[col >> 3] ^= static_cast<uint8_t>(0x80U >> (col & 7));
      col++;
    }
    while (col + 7 <= right) {
      rowData[col >> 3] ^= 0xFF;
      col += 8;
    }
    while (col <= right) {
      rowData[col >> 3] ^= static_cast<uint8_t>(0x80U >> (col & 7));
      col++;
    }
  }
}

void GfxRenderer::fillPolygon(const int* xPoints, const int* yPoints, int numPoints, bool state) const {
  if (isUiSpace()) {
    int xs[32];
    int ys[32];
    if (numPoints > 0 && numPoints <= 32) {
      const auto vp = uiViewport();
      for (int i = 0; i < numPoints; ++i) {
        xs[i] = vp.toNative(xPoints[i]);
        ys[i] = vp.toNative(yPoints[i]);
      }
      const ScopedCoordSpace native(*this);
      fillPolygon(xs, ys, numPoints, state);
    }
    return;
  }
  if (numPoints < 3) return;

  // Find bounding box
  int minX = xPoints[0], maxX = xPoints[0];
  int minY = yPoints[0], maxY = yPoints[0];
  for (int i = 1; i < numPoints; i++) {
    if (xPoints[i] < minX) minX = xPoints[i];
    if (xPoints[i] > maxX) maxX = xPoints[i];
    if (yPoints[i] < minY) minY = yPoints[i];
    if (yPoints[i] > maxY) maxY = yPoints[i];
  }

  // Clip to screen
  if (minX < 0) minX = 0;
  if (maxX >= getScreenWidth()) maxX = getScreenWidth() - 1;
  if (minY < 0) minY = 0;
  if (maxY >= getScreenHeight()) maxY = getScreenHeight() - 1;

  if (grayscale16Buffer != nullptr && s_grayAA_) {
    // 4x4 point-in-polygon coverage. The 1-bit scanline below is exact for a
    // 1bpp panel; on the 16-level canvas the integer steps of a small triangle
    // (the shelf sort arrow) read as jaggies. Vertices keep the pixel-centre
    // convention the scanline path uses, so the shape does not move.
    const uint8_t ink = state ? 0 : 15;
    constexpr int kSamples = 4;
    for (int y = minY; y <= maxY; ++y) {
      for (int x = minX; x <= maxX; ++x) {
        int inside = 0;
        for (int sy = 0; sy < kSamples; ++sy) {
          const float py = static_cast<float>(y) - 0.5f + (static_cast<float>(sy) + 0.5f) / kSamples;
          for (int sx = 0; sx < kSamples; ++sx) {
            const float px = static_cast<float>(x) - 0.5f + (static_cast<float>(sx) + 0.5f) / kSamples;
            bool in = false;
            for (int i = 0, j = numPoints - 1; i < numPoints; j = i++) {
              const float yi = static_cast<float>(yPoints[i]);
              const float yj = static_cast<float>(yPoints[j]);
              if ((yi > py) != (yj > py)) {
                const float xCross =
                    static_cast<float>(xPoints[i]) +
                    (py - yi) * static_cast<float>(xPoints[j] - xPoints[i]) / (yj - yi);
                if (px < xCross) in = !in;
              }
            }
            if (in) ++inside;
          }
        }
        if (inside > 0) plotCoverage(x, y, static_cast<float>(inside) / (kSamples * kSamples), ink);
      }
    }
    return;
  }

  // Allocate node buffer for scanline algorithm
  auto nodeX = makeUniqueNoThrow<int[]>(numPoints);
  if (!nodeX) {
    LOG_ERR("GFX", "!! Failed to allocate polygon node buffer");
    return;
  }

  // Scanline fill algorithm
  for (int scanY = minY; scanY <= maxY; scanY++) {
    int nodes = 0;

    // Find all intersection points with edges
    int j = numPoints - 1;
    for (int i = 0; i < numPoints; i++) {
      if ((yPoints[i] < scanY && yPoints[j] >= scanY) || (yPoints[j] < scanY && yPoints[i] >= scanY)) {
        // Calculate X intersection using fixed-point to avoid float
        int dy = yPoints[j] - yPoints[i];
        if (dy != 0) {
          nodeX[nodes++] = xPoints[i] + (scanY - yPoints[i]) * (xPoints[j] - xPoints[i]) / dy;
        }
      }
      j = i;
    }

    // Sort nodes by X
    std::sort(nodeX.get(), nodeX.get() + nodes);

    // Fill between pairs of nodes
    for (int i = 0; i < nodes - 1; i += 2) {
      int startX = nodeX[i];
      int endX = nodeX[i + 1];

      // Clip to screen
      if (startX < 0) startX = 0;
      if (endX >= getScreenWidth()) endX = getScreenWidth() - 1;

      // Draw horizontal line
      for (int x = startX; x <= endX; x++) {
        drawPixel(x, scanY, state);
      }
    }
  }
}

// For performance measurement (using static to allow "const" methods)
static unsigned long start_ms = 0;

void GfxRenderer::clearScreen(const uint8_t color) const {
  start_ms = millis();
  if (_stripActive) {
    // Clear only the active band's scratch, not the shared framebuffer.
    memset(_stripBuf, color, static_cast<size_t>(panelWidthBytes) * _stripRows);
    return;
  }
  display.clearScreen(color);
}

void GfxRenderer::beginStripTarget(uint8_t* scratch, int stripY0, int stripRows) const {
  // Band is caller-guaranteed in-bounds (the reader's grayscale loop computes
  // it); assert catches future misuse in debug before it mis-renders or wraps
  // the downstream uint16_t cast in writeGrayscalePlaneStrip.
  assert(scratch != nullptr && stripRows > 0 && stripY0 >= 0 && stripY0 <= static_cast<int>(panelHeight) - stripRows);
  _stripBuf = scratch;
  _stripY0 = stripY0;
  _stripRows = stripRows;
  _stripActive = true;
}

void GfxRenderer::endStripTarget() const {
  _stripActive = false;
  _stripBuf = nullptr;
  _stripY0 = 0;
  _stripRows = 0;
}

bool GfxRenderer::glyphIntersectsStrip(int x0, int y0, int x1, int y1) const {
  if (!_stripActive) {
    return true;
  }
  // Rotate the two opposite bbox corners to physical coords. For 90-degree
  // orientations the physical bbox stays axis-aligned, so min/max of the two
  // rotated corners' Y bounds the glyph's physical y-extent.
  int ax, ay, bx, by;
  rotateCoordinates(orientation, x0, y0, &ax, &ay, panelWidth, panelHeight);
  rotateCoordinates(orientation, x1, y1, &bx, &by, panelWidth, panelHeight);
  const int minY = ay < by ? ay : by;
  const int maxY = ay > by ? ay : by;
  return !(maxY < _stripY0 || minY >= _stripY0 + _stripRows);
}

void GfxRenderer::invertScreen() const {
  for (uint32_t i = 0; i < frameBufferSize; i++) {
    frameBuffer[i] = ~frameBuffer[i];
  }
}

namespace {
// Band updates are on. The 2026-10-28 crash that had them quarantined was
// Cache_WriteBack_All() running on a PSRAM-stack task (see
// docs/engineering/read-pico-refresh-stability.md); the call is gone. The kill
// switches below stay for future bisecting.
bool s_bandSuspended = false;
bool s_bandPushFullPage = false;
}  // namespace

void GfxRenderer::setBandPushFullPage(const bool fullPage) { s_bandPushFullPage = fullPage; }

bool GfxRenderer::s_areaPushAllowed_ = true;
bool GfxRenderer::s_grayAA_ = true;
uint32_t GfxRenderer::s_aaStats_[4] = {0, 0, 0, 0};
bool GfxRenderer::bandUpdatesSuspended() { return s_bandSuspended; }

// On by default: the 2026-10-29 photo gate compared PHOTODEMO 0 (two whole-screen
// GC16) against PHOTODEMO 1 (two dilated rect cleans) and the residue was
// indistinguishable, so a sweep can clean what changed instead of flashing the
// whole panel. CMD:CLEAN 0 and `localCleanFits` (union > 60%) keep the old path.
bool GfxRenderer::s_localClean_ = true;
uint8_t GfxRenderer::s_bwGlyphThreshold = 2;
bool GfxRenderer::s_grayscaleTextBinary = false;
uint8_t GfxRenderer::s_grayscaleTextBinaryThreshold4 = 7;
uint8_t GfxRenderer::s_bwGlyphThreshold4 = 10;
int GfxRenderer::s_localCleanMaxPercent = static_cast<int>(band_policy::kMaxLocalCleanPercent);

void GfxRenderer::setLocalCleanMaxPercent(const int percent) {
  s_localCleanMaxPercent = percent < 5 ? 5 : (percent > 100 ? 100 : percent);
}
int GfxRenderer::localCleanMaxPercent() { return s_localCleanMaxPercent; }

void GfxRenderer::setLocalCleanEnabled(const bool enabled) { s_localClean_ = enabled; }
bool GfxRenderer::localCleanEnabled() { return s_localClean_; }
void GfxRenderer::setBwGlyphThreshold(const uint8_t coverage) {
  s_bwGlyphThreshold = coverage > 3 ? 3 : coverage;
}
uint8_t GfxRenderer::bwGlyphThreshold() { return s_bwGlyphThreshold; }
void GfxRenderer::setGrayscaleTextBinary(const bool enabled, const uint8_t threshold4) {
  s_grayscaleTextBinary = enabled;
  s_grayscaleTextBinaryThreshold4 = threshold4 > 15 ? 15 : threshold4;
}
bool GfxRenderer::grayscaleTextBinary() { return s_grayscaleTextBinary; }
uint8_t GfxRenderer::grayscaleTextBinaryThreshold4() { return s_grayscaleTextBinaryThreshold4; }
void GfxRenderer::setBwGlyphThreshold4(const uint8_t nibble) {
  s_bwGlyphThreshold4 = nibble > 15 ? 15 : nibble;
}
uint8_t GfxRenderer::bwGlyphThreshold4() { return s_bwGlyphThreshold4; }

namespace {
GfxRenderer::RenderStats s_renderStats;
}  // namespace

GfxRenderer::RenderStats GfxRenderer::takeRenderStats() {
  const RenderStats out = s_renderStats;
  s_renderStats = RenderStats{};
  return out;
}
void GfxRenderer::setAreaPushAllowed(const bool allowed) { s_areaPushAllowed_ = allowed; }
bool GfxRenderer::areaPushAllowed() { return s_areaPushAllowed_; }

void GfxRenderer::setBandUpdatesSuspended(const bool suspended) { s_bandSuspended = suspended; }

void GfxRenderer::setBandUpdates(const bool on) {
#if defined(CROSSPOINT_PORT_NO_BAND_DIFF)
  // This port always pushes the whole frame (its displayWindow degrades area
  // updates to a full HGL16/HALF scan), so a band-only repaint would publish
  // whatever stale pixels sit outside the band: settings pages showed leftover
  // margins from the previous tab. Full redraw + full push is the only
  // coherent combination here.
  (void)on;
  bandUpdates_ = false;
#elif FREEINK_DEVICE_READPICO
  if (on == bandUpdates_) return;
  if (!on) {
    // The snapshot is deliberately NOT freed here. Mode changes are decided by
    // the loop task while the render task may still be inside a push that holds
    // this pointer; freeing it there is a use-after-free (suspected source of the
    // 2026-10-28 ActivityManager crashes). 104 KB of PSRAM stays allocated for
    // the life of the renderer instead -- the destructor releases it.
    bandUpdates_ = false;
    return;
  }
  if (bandSnapshot_ == nullptr) {
    auto buffer = memory::makePsramByteBufferNoThrow(getBufferSize());
    bandSnapshot_ = buffer.release();
    // PSRAM keeps its contents across a soft restart, and the allocator can hand
    // back the block this renderer owned before the reboot. A stale snapshot can
    // then match the first frame bit for bit ("no change, push skipped") and the
    // panel keeps whatever was on it -- e.g. the shutdown card survives a USB
    // restart until a manual refresh. A zeroed snapshot cannot match a rendered
    // frame, so the first push is guaranteed.
    if (bandSnapshot_ != nullptr) std::memset(bandSnapshot_, 0, getBufferSize());
  }
  // No snapshot means no way to prove what the panel already shows: stay off
  // rather than guess, and let the caller fall back to full-page pushes.
  bandUpdates_ = bandSnapshot_ != nullptr;
  if (!bandUpdates_) LOG_ERR("GFX", "band updates refused: no PSRAM snapshot");
#else
  (void)on;
#endif
}

bool GfxRenderer::frameChangedSinceSnapshot() const {
  if (bandSnapshot_ == nullptr) return true;
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  return computeChangedBand(&x, &y, &w, &h);
}

bool GfxRenderer::computeChangedBand(int* x, int* y, int* w, int* h) const {
  return changedBandBoundingBox(frameBuffer, bandSnapshot_, panelWidthBytes, panelHeight, x, y, w, h);
}

void GfxRenderer::displayBuffer(HalDisplay::RefreshMode refreshMode, DisplayRefreshContext context) const {
  auto elapsed = millis() - start_ms;
  LOG_DBG("GFX", "Time = %lu ms from clearScreen to displayBuffer", elapsed);
  HalDisplay::RefreshMode effectiveRefreshMode = refreshMode;
  // Source of a GC16, for CMD:PUSHSTATS (see RenderStats).
  enum : uint8_t { kFullCaller, kFullOverride, kFullCadence, kFullLocalFallback } fullSource = kFullCaller;
  if (refreshMode != HalDisplay::FULL_REFRESH) fullSource = kFullCadence;
  // An overlay push (dialog / wait / toast) covers a page that is still on the
  // glass. Promoting it to the GC16 the previous 16-level commit left behind
  // would flash the whole page black underneath the dialog; that page's own
  // next Normal push still performs the sweep. A caller-requested sweep
  // (screen repair) is not fromGray and is honoured as before.
  if (context == DisplayRefreshContext::TransientUi && nextRefreshOverridePending && nextRefreshOverrideFromGray) {
    nextRefreshOverridePending = false;
  }
  if (nextRefreshOverridePending) {
    effectiveRefreshMode = nextRefreshOverride;
    nextRefreshOverridePending = false;
    fullSource = kFullOverride;
  }
#if FREEINK_DEVICE_READPICO
  // This panel latches its source/gate driver state on the DU profile. FAST is
  // therefore never a safe presentation mode here, for UI or reader pages -- with
  // one experiment (CMD:DU): reader page turns may keep DU, which is ~40x less
  // panel time (1-2 phases vs 37). UI contexts are never exempted.
  if (effectiveRefreshMode == HalDisplay::FAST_REFRESH &&
      !(s_readerDuExperiment_ && context == DisplayRefreshContext::ContinuousReading)) {
    effectiveRefreshMode = HalDisplay::HALF_REFRESH;
  }
#endif
  // The periodic GC16 sweep is charged per DRIVEN PIXELS, not per call: a narrow
  // band push barely adds ghosting, so only a full-page HALF push (or a band
  // covering >= BAND_DEBT_PERCENT of the panel) advances the counter. Deciding
  // "due" before the band attempt keeps the one pass that must clean from being
  // downgraded to a band.
  bool sweepDue = false;
  if (context == DisplayRefreshContext::Normal) {
    // System UI pages must not use DU. The fast profile leaves a low-contrast
    // horizontal smear that no later GC16 reliably removes, which is exactly
    // the failure the reference reader documents for its 8-phase system-page
    // DU experiment. Promote every UI FAST push to GL16 (the driver maps Half
    // to the text-turn table) and run a true GC16 sweep periodically.
    if (effectiveRefreshMode == HalDisplay::FAST_REFRESH) {
      effectiveRefreshMode = HalDisplay::HALF_REFRESH;
    }
    if (effectiveRefreshMode == HalDisplay::HALF_REFRESH) {
      sweepDue = band_policy::sweepDue(uiFastRefreshCount, uiFullRefreshInterval);
      if (sweepDue && !s_localClean_) {
        fullSource = kFullCadence;
        // Classic sweep: this pass itself becomes the whole-screen GC16. With
        // local clean the decision moves into the band path, which knows what
        // actually changed since the last clean.
        effectiveRefreshMode = HalDisplay::FULL_REFRESH;
        uiFastRefreshCount = 0;
      }
    } else if (effectiveRefreshMode == HalDisplay::FULL_REFRESH) {
      uiFastRefreshCount = 0;
      // A full GC16 rewrote the whole panel; the union has nothing left to clean.
      dirtyX_ = 0;
      dirtyY_ = 0;
      dirtyW_ = 0;
      dirtyH_ = 0;
    }
    LOG_DBG("GFX", "UI push mode=%u fastCount=%u", static_cast<unsigned>(effectiveRefreshMode),
            static_cast<unsigned>(uiFastRefreshCount));
  }
#if FREEINK_DEVICE_READPICO
  // Band path: the caller opt-in'd (keyboard, list focus), the framebuffer is
  // complete, and only a strip changed -- push the strip instead of re-driving
  // the page. A FULL push keeps the full path so the sweep still resets the panel.
  if (bandUpdates_ && bandSnapshot_ != nullptr && presentedThisSession() && !s_bandSuspended &&
      effectiveRefreshMode != HalDisplay::FULL_REFRESH && !fadingFix) {
    int bx = 0;
    int by = 0;
    int bw = 0;
    int bh = 0;
    const long screenArea = static_cast<long>(panelWidth) * static_cast<long>(panelHeight);
    const auto clearDirtyUnion = [this]() {
      dirtyX_ = 0;
      dirtyY_ = 0;
      dirtyW_ = 0;
      dirtyH_ = 0;
    };
    const auto unionDirty = [this](const int x, const int y, const int w, const int h) {
      if (w <= 0 || h <= 0) return;
      if (dirtyW_ <= 0) {
        dirtyX_ = x;
        dirtyY_ = y;
        dirtyW_ = w;
        dirtyH_ = h;
        return;
      }
      const int x1 = std::max(dirtyX_ + dirtyW_, x + w);
      const int y1 = std::max(dirtyY_ + dirtyH_, y + h);
      dirtyX_ = std::min(dirtyX_, x);
      dirtyY_ = std::min(dirtyY_, y);
      dirtyW_ = x1 - dirtyX_;
      dirtyH_ = y1 - dirtyY_;
    };
    // One GC16 over exactly what changed since the last clean, taken from the
    // current framebuffer. False = the union is too large to be worth a rect and
    // the caller should schedule a whole-screen GC16 instead.
    const auto localClean = [&]() {
      if (dirtyW_ <= 0) return true;
      const long area = static_cast<long>(dirtyW_) * static_cast<long>(dirtyH_);
      if (!band_policy::localCleanFits(area, screenArea, s_localCleanMaxPercent)) return false;
      // Dilate: a rect edge can sit on the last driven pixel, where charge sharing
      // with an untouched neighbour may leave a faint line. Growing the clean into
      // already-clean pixels costs a few columns and removes that risk.
      const band_policy::Rect grown = band_policy::dilateRect(
          band_policy::Rect{dirtyX_, dirtyY_, dirtyW_, dirtyH_}, panelWidth, panelHeight);
      if (grown.w <= 0) return true;
      LOG_DBG("GFX", "local clean %d,%d %dx%d (union %d,%d %dx%d)", grown.x, grown.y, grown.w, grown.h, dirtyX_,
              dirtyY_, dirtyW_, dirtyH_);
      armScanWatchdog(3000);
      display.cleanWindow(static_cast<uint16_t>(grown.x), static_cast<uint16_t>(grown.y),
                          static_cast<uint16_t>(grown.w), static_cast<uint16_t>(grown.h));
      disarmScanWatchdog();
      ++s_renderStats.cleanPushes;
      s_renderStats.bandAreaPixels += static_cast<uint64_t>(area);
      clearDirtyUnion();
      uiFastRefreshCount = 0;
      std::memcpy(bandSnapshot_, frameBuffer, getBufferSize());
      presentedEpoch_ = contentEpoch_;
      return true;
    };
    const bool haveChange = computeChangedBand(&bx, &by, &bw, &bh);
    if (!haveChange) {
      ++s_renderStats.skippedPushes;
      if (sweepDue && s_localClean_ && dirtyW_ > 0) {
        // The frame matches the glass, but a clean is due: this is the quiet
        // moment to run it.
        if (localClean()) return;
        effectiveRefreshMode = HalDisplay::FULL_REFRESH;
        uiFastRefreshCount = 0;
        clearDirtyUnion();
      } else {
        LOG_DBG("GFX", "band: no change, push skipped");
        presentedEpoch_ = contentEpoch_;
        return;
      }
    } else {
      const long bandArea = static_cast<long>(bw) * static_cast<long>(bh);
      if (!band_policy::bandFitsWindow(bandArea, screenArea)) {
        // This frame changes a lot; the full push below rewrites everything, so
        // the dirty union resets with it.
        clearDirtyUnion();
      } else {
        unionDirty(bx, by, bw, bh);
        if (sweepDue && s_localClean_) {
          if (localClean()) return;
          effectiveRefreshMode = HalDisplay::FULL_REFRESH;
          fullSource = kFullLocalFallback;
          uiFastRefreshCount = 0;
          clearDirtyUnion();
        } else {
          LOG_DBG("GFX", "band: %d,%d %dx%d of %dx%d", bx, by, bw, bh, panelWidth, panelHeight);
          ++s_renderStats.bandPushes;
          s_renderStats.bandAreaPixels += static_cast<uint64_t>(bandArea);
          // Debt follows driven pixels (see the sweep block above).
          if (context == DisplayRefreshContext::Normal && band_policy::bandChargesDebt(bandArea, screenArea) &&
              uiFastRefreshCount < uiFullRefreshInterval) {
            ++uiFastRefreshCount;
          }
          // The column mask groups four pixels per byte, so a rect whose x/w are not
      // multiples of 4 would rely on the mask's sub-group bit order matching the
      // LUT's packing -- an order the host tests cannot see. Every rect this
      // renderer produces comes from a byte-aligned diff (multiples of 8), so the
      // invariant holds; log loudly if a future caller breaks it.
      if ((bx & 3) != 0 || (bw & 3) != 0) {
        ESP_LOGE("GFX", "unaligned band %d,%d %dx%d (needs multiples of 4)", bx, by, bw, bh);
        fault::raise(fault::Code::UnalignedBand, (static_cast<uint32_t>(bx) << 16) | by);
      }
      if (s_bandPushFullPage || !s_areaPushAllowed_) {
            display.displayBuffer(effectiveRefreshMode, fadingFix, context);
          } else {
            armScanWatchdog(3000);
            display.displayWindow(static_cast<uint16_t>(bx), static_cast<uint16_t>(by), static_cast<uint16_t>(bw),
                                  static_cast<uint16_t>(bh));
            disarmScanWatchdog();
          }
          std::memcpy(bandSnapshot_, frameBuffer, getBufferSize());
          presentedEpoch_ = contentEpoch_;
          return;
        }
      }
    }
  }
#endif
#ifdef SIMULATOR
  (void)context;
  display.displayBuffer(effectiveRefreshMode, fadingFix);
#else
  display.displayBuffer(effectiveRefreshMode, fadingFix, context);
#endif
  // A full-page HALF push is the unit of ghost debt; FULL just reset the counter.
  if (context == DisplayRefreshContext::Normal && effectiveRefreshMode == HalDisplay::HALF_REFRESH && !sweepDue) {
    if (uiFastRefreshCount < uiFullRefreshInterval) ++uiFastRefreshCount;
  }
#if FREEINK_DEVICE_READPICO
  // Keep the snapshot warm even while band updates are off for this screen: an
  // overlay opens during a tick whose mode was decided before it existed, and a
  // stale baseline would make its first row move a full-page diff.
  if (bandSnapshot_ != nullptr && !s_bandSuspended) {
    std::memcpy(bandSnapshot_, frameBuffer, getBufferSize());
  }
  presentedEpoch_ = contentEpoch_;
#endif
  ++s_renderStats.pagePushes;
  s_renderStats.pageAreaPixels += static_cast<uint64_t>(panelWidth) * panelHeight;
  if (effectiveRefreshMode == HalDisplay::FULL_REFRESH) {
    ++s_renderStats.sweepPushes;
    switch (fullSource) {
      case kFullOverride: ++s_renderStats.fullFromOverride; break;
      case kFullCadence: ++s_renderStats.fullFromCadence; break;
      case kFullLocalFallback: ++s_renderStats.fullFromLocalFallback; break;
      case kFullCaller:
      default: ++s_renderStats.fullFromCaller; break;
    }
  }
}

void GfxRenderer::displayBufferAsync(const HalDisplay::RefreshMode refreshMode, DisplayRefreshContext context) const {
  HalDisplay::RefreshMode effectiveRefreshMode = refreshMode;
  // Same rule as displayBuffer(): an overlay push never inherits a 16-level
  // page's GC16 promotion (it would flash the page under the dialog).
  if (context == DisplayRefreshContext::TransientUi && nextRefreshOverridePending && nextRefreshOverrideFromGray) {
    nextRefreshOverridePending = false;
  }
  if (nextRefreshOverridePending) {
    effectiveRefreshMode = nextRefreshOverride;
    nextRefreshOverridePending = false;
  }
#if FREEINK_DEVICE_READPICO
  if (effectiveRefreshMode == HalDisplay::FAST_REFRESH &&
      !(s_readerDuExperiment_ && context == DisplayRefreshContext::ContinuousReading)) {
    effectiveRefreshMode = HalDisplay::HALF_REFRESH;
  }
#endif
  if (context == DisplayRefreshContext::Normal) {
    if (effectiveRefreshMode == HalDisplay::FAST_REFRESH) {
      effectiveRefreshMode = HalDisplay::HALF_REFRESH;
    }
    if (effectiveRefreshMode == HalDisplay::HALF_REFRESH) {
      if (uiFastRefreshCount < uiFullRefreshInterval) ++uiFastRefreshCount;
      if (uiFastRefreshCount >= uiFullRefreshInterval) {
        effectiveRefreshMode = HalDisplay::FULL_REFRESH;
        uiFastRefreshCount = 0;
      }
    } else if (effectiveRefreshMode == HalDisplay::FULL_REFRESH) {
      uiFastRefreshCount = 0;
    }
  }
  // The async path has no turn-off-screen hook, which the sunlight fading fix
  // relies on; keep those users on the blocking path.
  if (fadingFix) {
#ifdef SIMULATOR
    (void)context;
    display.displayBuffer(effectiveRefreshMode, fadingFix);
#else
    display.displayBuffer(effectiveRefreshMode, fadingFix, context);
#endif
    noteFramePresented();
    return;
  }
#ifdef SIMULATOR
  (void)context;
  display.displayBufferAsync(effectiveRefreshMode);
#else
  display.displayBufferAsync(effectiveRefreshMode, context);
#endif
  // The scan is in flight, but the submitted frame is fixed: snapshot it now so a
  // band diff after waitRefreshComplete() compares against what will be on glass.
  if (bandSnapshot_ != nullptr && !s_bandSuspended) {
    std::memcpy(bandSnapshot_, frameBuffer, getBufferSize());
  }
  presentedEpoch_ = contentEpoch_;
}

void GfxRenderer::waitRefreshComplete() const { display.waitRefreshComplete(); }

bool GfxRenderer::supportsAsyncRefresh() const { return !fadingFix && display.supportsAsyncRefresh(); }

bool GfxRenderer::isInverted() const { return display.isInverted(); }
HalDisplay::GrayscaleCapabilities GfxRenderer::grayscaleCapabilities(HalDisplay::GrayscaleMode mode) const {
  auto caps = display.grayscaleCapabilities(mode);
  if (fadingFix) caps.asyncBase = false;
  return caps;
}

bool GfxRenderer::supportsAsyncGrayscaleBase() const { return grayscaleCapabilities().asyncBase; }

size_t GfxRenderer::readFramebufferRegion(int x, int y, int w, int h, uint8_t* dst, size_t dstCapacity) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = w, nh = h;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    return readFramebufferRegion(nx, ny, nw, nh, dst, dstCapacity);
  }
  if (dst == nullptr || w <= 0 || h <= 0) return 0;

  const AlignedMemRect mem = screenRectToAlignedMemRect(orientation, x, y, w, h, panelWidth, panelHeight);
  if (!mem.valid) return 0;

  const size_t rowBytes = mem.w / 8;  // exact: mem.w is a multiple of 8
  const size_t needed = rowBytes * mem.h;
  if (needed > dstCapacity) return 0;

  for (uint16_t row = 0; row < mem.h; ++row) {
    const uint8_t* srcRow = frameBuffer + (static_cast<uint32_t>(mem.y + row) * panelWidthBytes) + (mem.x / 8);
    uint8_t* dstRow = dst + (static_cast<size_t>(row) * rowBytes);
    memcpy(dstRow, srcRow, rowBytes);
  }
  return needed;
}

void GfxRenderer::writeFramebufferRegion(int x, int y, int w, int h, const uint8_t* src) {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = w, nh = h;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    writeFramebufferRegion(nx, ny, nw, nh, src);
    return;
  }
  if (src == nullptr || w <= 0 || h <= 0) return;

  const AlignedMemRect mem = screenRectToAlignedMemRect(orientation, x, y, w, h, panelWidth, panelHeight);
  if (!mem.valid) return;

  const size_t rowBytes = mem.w / 8;  // exact: mem.w is a multiple of 8

  for (uint16_t row = 0; row < mem.h; ++row) {
    const uint8_t* srcRow = src + (static_cast<size_t>(row) * rowBytes);
    uint8_t* dstRow = frameBuffer + (static_cast<uint32_t>(mem.y + row) * panelWidthBytes) + (mem.x / 8);
    memcpy(dstRow, srcRow, rowBytes);
  }
}

std::string GfxRenderer::truncatedText(const int fontId, const char* text, const int maxWidth,
                                       const EpdFontFamily::Style style) const {
  if (!text || maxWidth <= 0) return "";

  std::string item = text;
  // U+2026 HORIZONTAL ELLIPSIS (UTF-8: 0xE2 0x80 0xA6)
  const char* ellipsis = "\xe2\x80\xa6";
  int textWidth = getTextWidth(fontId, item.c_str(), style);
  if (textWidth <= maxWidth) {
    // Text fits, return as is
    return item;
  }

  size_t charCount = 0;
  for (const unsigned char c : item) {
    if ((c & 0xC0) != 0x80) ++charCount;
  }

  std::string candidate;
  candidate.reserve(item.size() + 3);
  const auto setCandidate = [&](const size_t characterCount) {
    size_t end = 0;
    for (size_t count = 0; end < item.size() && count < characterCount; ++count) {
      ++end;
      while (end < item.size() && (static_cast<unsigned char>(item[end]) & 0xC0) == 0x80) ++end;
    }
    candidate.assign(item.data(), end);
    candidate += ellipsis;
  };

  // Binary search avoids repeatedly measuring nearly the entire long title.
  size_t low = 0;
  size_t high = charCount;
  while (low < high) {
    const size_t mid = low + (high - low + 1) / 2;
    setCandidate(mid);
    if (getTextWidth(fontId, candidate.c_str(), style) < maxWidth) {
      low = mid;
    } else {
      high = mid - 1;
    }
  }

  setCandidate(low);
  return candidate;
}

std::vector<std::string> GfxRenderer::wrappedText(const int fontId, const char* text, const int maxWidth,
                                                  const int maxLines, const EpdFontFamily::Style style) const {
  std::vector<std::string> lines;

  if (!text || maxWidth <= 0 || maxLines <= 0) return lines;

  lines.reserve(static_cast<size_t>(maxLines));
  const size_t textLength = strlen(text);
  std::string_view remaining{text, textLength};
  std::string currentLine;
  std::string candidate;
  currentLine.reserve(textLength);
  candidate.reserve(textLength);

  while (!remaining.empty()) {
    if (static_cast<int>(lines.size()) == maxLines - 1) {
      // Last available line: combine any word already started on this line with
      // the rest of the text, then let truncatedText fit it with an ellipsis.
      candidate = currentLine;
      if (!candidate.empty() && !remaining.empty()) candidate.push_back(' ');
      candidate.append(remaining.data(), remaining.size());
      lines.push_back(truncatedText(fontId, candidate.c_str(), maxWidth, style));
      return lines;
    }

    // Find next word
    const size_t spacePos = remaining.find(' ');
    std::string_view word;

    if (spacePos == std::string::npos) {
      word = remaining;
      remaining = {};
    } else {
      word = remaining.substr(0, spacePos);
      remaining.remove_prefix(spacePos + 1);
    }

    candidate = currentLine;
    if (!candidate.empty()) candidate.push_back(' ');
    candidate.append(word.data(), word.size());

    if (getTextWidth(fontId, candidate.c_str(), style) <= maxWidth) {
      currentLine = candidate;
    } else {
      if (!currentLine.empty()) {
        lines.push_back(currentLine);
        // If the carried-over word itself exceeds maxWidth, truncate it and
        // push it as a complete line immediately — storing it in currentLine
        // would allow a subsequent short word to be appended after the ellipsis.
        candidate.assign(word.data(), word.size());
        if (getTextWidth(fontId, candidate.c_str(), style) > maxWidth) {
          lines.push_back(truncatedText(fontId, candidate.c_str(), maxWidth, style));
          currentLine.clear();
          if (static_cast<int>(lines.size()) >= maxLines) return lines;
        } else {
          currentLine.assign(word.data(), word.size());
        }
      } else {
        // Single word wider than maxWidth: truncate and stop to avoid complicated
        // splitting rules (different between languages). Results in an aesthetically
        // pleasing end.
        candidate.assign(word.data(), word.size());
        lines.push_back(truncatedText(fontId, candidate.c_str(), maxWidth, style));
        return lines;
      }
    }
  }

  if (!currentLine.empty() && static_cast<int>(lines.size()) < maxLines) {
    lines.push_back(currentLine);
  }

  return lines;
}

// Note: Internal driver treats screen in command orientation; this library exposes a logical orientation
int GfxRenderer::getScreenWidth() const {
  if (isUiSpace()) return uiViewport().width;
  return getNativeWidth();
}

int GfxRenderer::getScreenHeight() const {
  if (isUiSpace()) return uiViewport().height;
  return getNativeHeight();
}

void GfxRenderer::tapToLogical(float nx, float ny, int& outX, int& outY) const {
  int phyX = static_cast<int>(nx * panelWidth);
  int phyY = static_cast<int>(ny * panelHeight);
  if (phyX < 0) phyX = 0;
  if (phyX > panelWidth - 1) phyX = panelWidth - 1;
  if (phyY < 0) phyY = 0;
  if (phyY > panelHeight - 1) phyY = panelHeight - 1;

  switch (orientation) {
    case Portrait:
      outX = panelHeight - 1 - phyY;
      outY = phyX;
      break;
    case PortraitInverted:
      outX = phyY;
      outY = panelWidth - 1 - phyX;
      break;
    case LandscapeClockwise:
      outX = panelWidth - 1 - phyX;
      outY = panelHeight - 1 - phyY;
      break;
    case LandscapeCounterClockwise:
    default:
      outX = phyX;
      outY = phyY;
      break;
  }
  if (isUiSpace()) {
    const auto vp = uiViewport();
    outX = std::clamp(vp.toDesign(outX), 0, vp.width - 1);
    outY = std::clamp(vp.toDesign(outY), 0, vp.height - 1);
  }
}

void GfxRenderer::logicalToTap(const int lx, const int ly, float& nx, float& ny) const {
  const auto vp = uiViewport();
  const int nativeLx = isUiSpace() ? vp.toNative(lx) : lx;
  const int nativeLy = isUiSpace() ? vp.toNative(ly) : ly;
  int phyX = nativeLx;
  int phyY = nativeLy;
  switch (orientation) {
    case Portrait:
      phyY = panelHeight - 1 - nativeLx;
      phyX = nativeLy;
      break;
    case PortraitInverted:
      phyY = nativeLx;
      phyX = panelWidth - 1 - nativeLy;
      break;
    case LandscapeClockwise:
      phyX = panelWidth - 1 - nativeLx;
      phyY = panelHeight - 1 - nativeLy;
      break;
    case LandscapeCounterClockwise:
    default:
      break;
  }
  if (phyX < 0) phyX = 0;
  if (phyY < 0) phyY = 0;
  ny = static_cast<float>(phyY) / static_cast<float>(panelHeight);
  nx = static_cast<float>(phyX) / static_cast<float>(panelWidth);
}

// Translate a logical rect through rotateCoordinates and take the bounding
// box of its four corners on the physical panel. Output coords are inclusive
// and clamped. Returns false if the rect ends up fully off-panel.
static bool logicalRectToPhysicalBounds(GfxRenderer::Orientation orientation, int lx, int ly, int lw, int lh,
                                        uint16_t panelWidth, uint16_t panelHeight, int* outX0, int* outY0, int* outX1,
                                        int* outY1) {
  if (lw <= 0 || lh <= 0) return false;
  int minX = INT32_MAX;
  int minY = INT32_MAX;
  int maxX = INT32_MIN;
  int maxY = INT32_MIN;
  const int corners[4][2] = {{lx, ly}, {lx + lw - 1, ly}, {lx, ly + lh - 1}, {lx + lw - 1, ly + lh - 1}};
  for (auto& c : corners) {
    int phyX;
    int phyY;
    rotateCoordinates(orientation, c[0], c[1], &phyX, &phyY, panelWidth, panelHeight);
    if (phyX < minX) minX = phyX;
    if (phyY < minY) minY = phyY;
    if (phyX > maxX) maxX = phyX;
    if (phyY > maxY) maxY = phyY;
  }
  if (minX < 0) minX = 0;
  if (minY < 0) minY = 0;
  if (maxX >= panelWidth) maxX = panelWidth - 1;
  if (maxY >= panelHeight) maxY = panelHeight - 1;
  if (minX > maxX || minY > maxY) return false;
  *outX0 = minX;
  *outY0 = minY;
  *outX1 = maxX;
  *outY1 = maxY;
  return true;
}

size_t GfxRenderer::getRegionByteSize(int lx, int ly, int lw, int lh) const {
  if (isUiSpace()) {
    int nx = lx, ny = ly, nw = lw, nh = lh;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    return getRegionByteSize(nx, ny, nw, nh);
  }
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return 0;
  }
  // x bounds are in pixels; widen to byte boundaries on either side so per-row
  // memcpy stays byte-aligned even when the logical rect doesn't.
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  return static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
}

bool GfxRenderer::copyRegionToBuffer(int lx, int ly, int lw, int lh, uint8_t* buf, size_t bufSize) const {
  if (isUiSpace()) {
    int nx = lx, ny = ly, nw = lw, nh = lh;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    return copyRegionToBuffer(nx, ny, nw, nh, buf, bufSize);
  }
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return false;
  }
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  const size_t needed = static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
  if (bufSize < needed || !frameBuffer || !buf) return false;
  for (int row = 0; row < rowCount; row++) {
    const uint8_t* src = frameBuffer + (y0 + row) * panelWidthBytes + byteX0;
    memcpy(buf + row * bytesPerRow, src, bytesPerRow);
  }
  return true;
}

bool GfxRenderer::copyBufferToRegion(int lx, int ly, int lw, int lh, const uint8_t* buf, size_t bufSize) const {
  if (isUiSpace()) {
    int nx = lx, ny = ly, nw = lw, nh = lh;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    return copyBufferToRegion(nx, ny, nw, nh, buf, bufSize);
  }
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return false;
  }
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  const size_t needed = static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
  if (bufSize < needed || !frameBuffer || !buf) return false;
  for (int row = 0; row < rowCount; row++) {
    uint8_t* dst = frameBuffer + (y0 + row) * panelWidthBytes + byteX0;
    memcpy(dst, buf + row * bytesPerRow, bytesPerRow);
  }
  return true;
}

int GfxRenderer::getSpaceWidth(int fontId, const EpdFontFamily::Style style) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getSpaceWidth(fontId, style));
  }
  // Metrics must follow a rebound id, or a row is measured in the built-in face and
  // then drawn in the SD one. See setPreferredFont().
  fontId = resolveFontFamilyId(fontId);
  // Advance table fast-path for SD card fonts during layout
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    return fp4::toPixel(getSdCardSpaceAdvance(*sdIt->second, style));
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  const EpdGlyph* spaceGlyph = fontIt->second.getGlyph(' ', style);
  return spaceGlyph ? fp4::toPixel(spaceGlyph->advanceX) : 0;  // snap 12.4 fixed-point to nearest pixel
}

int GfxRenderer::getSpaceAdvance(int fontId, const uint32_t leftCp, const uint32_t rightCp,
                                 const EpdFontFamily::Style style) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getSpaceAdvance(fontId, leftCp, rightCp, style));
  }
  // Metrics must follow a rebound id (see setPreferredFont()).
  fontId = resolveFontFamilyId(fontId);
  // Advance table fast-path for SD card fonts during layout.
  // Kern data is not loaded during layout (consistent with previous metadataOnly behavior),
  // so we return just the space advance without kerning.
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    return fp4::toPixel(getSdCardSpaceAdvance(*sdIt->second, style));
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const auto& font = fontIt->second;
  const EpdGlyph* spaceGlyph = font.getGlyph(' ', style);
  const int32_t spaceAdvanceFP = spaceGlyph ? static_cast<int32_t>(spaceGlyph->advanceX) : 0;
  // Combine space advance + flanking kern into one fixed-point sum before snapping.
  // Snapping the combined value avoids the +/-1 px error from snapping each component separately.
  const int32_t kernFP = static_cast<int32_t>(font.getKerning(leftCp, ' ', style)) +
                         static_cast<int32_t>(font.getKerning(' ', rightCp, style));
  return fp4::toPixel(spaceAdvanceFP + kernFP);
}

int GfxRenderer::getKerning(int fontId, const uint32_t leftCp, const uint32_t rightCp, const EpdFontFamily::Style style,
                            const int8_t tracking) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getKerning(fontId, leftCp, rightCp, style, tracking));
  }
  fontId = resolveFontFamilyId(fontId);
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const int kernFP = fontIt->second.getKerning(leftCp, rightCp, style);      // 4.4 fixed-point
  return fp4::toPixel(kernFP) + trackingBetween(leftCp, rightCp, tracking);  // snap 4.4 fixed-point to nearest pixel
}

int GfxRenderer::getTextAdvanceX(int fontId, const char* text, EpdFontFamily::Style style, const int8_t tracking,
                                 const BidiUtils::BidiBaseDir baseDir, const TextMeasureMode mode) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getTextAdvanceX(fontId, text, style, tracking, baseDir, mode));
  }
  // Match the font drawText would use for CJK-bearing strings (see resolveTextFontId).
#ifndef CROSSMUX_UI_PROFILE_HIGH_DPI
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
#endif
  // Measure the exact codepoint stream drawText renders: bidi-reordered and
  // Arabic-shaped (contextual presentation forms, Lam-Alef collapse).
  // Measuring the raw logical text counts the Alef a ligature absorbs and
  // uses base-letter advances instead of presentation-form advances, so RTL
  // lines come out wider than they draw — uneven word gaps and a ragged
  // right margin.
  std::string visual;
  text = resolveVisualText(text, visual, baseDir);
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
#endif
  if ((style & EpdFontFamily::SMALL_CAPS) != 0) {
    const auto baseStyle = static_cast<EpdFontFamily::Style>(style & ~EpdFontFamily::SMALL_CAPS);
    const auto family = fontMap.find(resolvedFontId);
    if (family != fontMap.end()) {
      return smallCapsRun(family->second, text, baseStyle, tracking, [](uint32_t, int) {});
    }
    // Fall through to the normal measurement for fonts resolved from SD tables.
  }

  // Advance table fast-path for SD card fonts during layout.
  // No kerning/ligature lookup — consistent with previous metadataOnly behavior
  // where kern/lig data was not loaded.
  auto sdIt = sdCardFonts_.find(resolvedFontId);
  if (mode == TextMeasureMode::Layout && sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    const uint8_t styleIdx = resolveSdCardStyle(*sdIt->second, style);
    int widthPx = 0;
    int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: previous glyph's advance
    bool havePrev = false;
    uint32_t prevCp = 0;
    while (uint32_t cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text))) {
      // RTL vowel marks (niqqud/harakat) are zero-advance overlays in drawText — no width.
      if (missingGlyph::isCombining(cp)) {
        continue;
      }
      // Differential rounding: snap each glyph step to a pixel individually, matching
      // drawText so layout (wordXpos) and render geometry agree exactly. Snapping the
      // whole sum once (as before) under-counted the rendered width whenever per-glyph
      // advances carried a >=0.5px fraction, so trailing glyphs of a word spilled into
      // the next word — visible as overlap / right-edge overflow. SD layout stays
      // kern-free by design (full kern matrix is non-resident; see
      // SdCardFont::applyKernLigaturePointers), which only ever tightens render vs
      // this measurement, never widens it.
      if (havePrev) widthPx += fp4::toPixel(prevAdvanceFP) + trackingBetween(prevCp, cp, tracking);
      // getAdvanceOrLoad (not getAdvance): resolves codepoints missing from the
      // resident advance cache by reading the glyph's advance from SD on demand,
      // instead of treating them as 0-width. A 0 here used to silently corrupt
      // layout — e.g. the CJK reference probe "我" (used to size every Han column)
      // is rarely present in the page text, so it missed the cache, measured 0,
      // and fell back to a bogus 2×"M" column width that spread ideographs far
      // apart. See SdCardFont::getAdvanceOrLoad.
      // SD fonts draw solid blocks through their own glyph/advance path (there is
      // no EpdFontFamily here to synthesize one), so measure the same advance the
      // renderer will consume.
      prevAdvanceFP = static_cast<int32_t>(sdIt->second->getAdvanceOrLoad(cp, styleIdx));
      // SUP/SUB glyphs render at 50% scale (renderCharScaled), so halve the advance
      // to keep measurement consistent with drawText and the builtin-font path below.
      if (isSupSub) prevAdvanceFP = (prevAdvanceFP + 1) / 2;
      havePrev = true;
      prevCp = cp;
    }
    if (havePrev) widthPx += fp4::toPixel(prevAdvanceFP);  // final glyph's advance
    return widthPx;
  }

  const auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", resolvedFontId);
    return 0;
  }

  uint32_t cp;
  uint32_t prevCp = 0;
  bool prevMissing = false;
  int widthPx = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap
  const auto& font = fontIt->second;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    // RTL vowel marks (niqqud/harakat) are zero-advance overlays in drawText — no width.
    if (missingGlyph::isCombining(cp)) {
      continue;
    }
    cp = font.applyLigatures(cp, text, style);

    const EpdGlyph* glyph = font.getGlyph(cp, style);
    const bool missing = glyph == nullptr;
    // Differential rounding: snap (previous advance + current kern) together,
    // matching drawText so measurement and rendering agree exactly.
    if (prevCp != 0) {
      const auto kernFP = missing || prevMissing ? 0 : font.getKerning(prevCp, cp, style);  // 4.4 fixed-point kern
      widthPx += fp4::toPixel(prevAdvanceFP + kernFP) +
                 trackingBetween(prevCp, cp, tracking);  // snap 12.4 fixed-point to nearest pixel
    }

    if (syntheticGlyph::isSolid(cp) && !font.hasCodepoint(cp, style)) {
      EpdGlyph solidFallback;
      const EpdGlyph* solid = font.getGlyphMetrics(cp, solidFallback, style);
      prevAdvanceFP = solid ? solid->advanceX : 0;
    } else {
      prevAdvanceFP = glyph ? glyph->advanceX : missingGlyph::metrics(font.getData(style)->ascender, cp).advanceX;
    }
    if ((style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0) {
      prevAdvanceFP = (prevAdvanceFP + 1) / 2;
    }
    prevCp = cp;
    prevMissing = missing;
  }
  widthPx += fp4::toPixel(prevAdvanceFP);  // final glyph's advance
  return widthPx;
}

int GfxRenderer::getFontAscenderSize(int fontId) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getFontAscenderSize(fontId));
  }
  // Row height / ascender must follow a rebound id, or the row is sized for the
  // built-in face and the SD face is clipped out of it. See setPreferredFont().
  fontId = resolveFontFamilyId(fontId);
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  return fontIt->second.getData(EpdFontFamily::REGULAR)->ascender;
}

int GfxRenderer::getLineHeight(int fontId) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getLineHeight(fontId));
  }
  // Row height must follow a rebound id (see setPreferredFont()).
  fontId = resolveFontFamilyId(fontId);
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  return fontIt->second.getData(EpdFontFamily::REGULAR)->advanceY;
}

int GfxRenderer::getLineHeight(int fontId, const float compression) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getLineHeight(fontId, compression));
  }
  // Row height must follow a rebound id (see setPreferredFont()).
  fontId = resolveFontFamilyId(fontId);
  return static_cast<int>(getLineHeight(fontId) * compression + 0.5f);
}

int GfxRenderer::getTextHeight(int fontId) const {
  if (isUiSpace()) {
    const ScopedCoordSpace native(*this);
    return toDesignUiLength(getTextHeight(fontId));
  }
  // Text height must follow a rebound id (see setPreferredFont()).
  fontId = resolveFontFamilyId(fontId);
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  return fontIt->second.getData(EpdFontFamily::REGULAR)->ascender;
}

bool GfxRenderer::drawScaledCodepoint(const EpdFontFamily& fontFamily, const uint32_t codepoint, const int x,
                                      const int baselineY, const int scale256, const EpdFontFamily::Style style,
                                      const bool black) const {
  return drawScaledCodepointAt(fontFamily, codepoint, x, baselineY, scale256, style, black, /*yIsTop=*/false);
}

bool GfxRenderer::drawScaledCodepointTop(const EpdFontFamily& fontFamily, const uint32_t codepoint, const int x,
                                         const int topY, const int scale256, const EpdFontFamily::Style style,
                                         const bool black) const {
  return drawScaledCodepointAt(fontFamily, codepoint, x, topY, scale256, style, black, /*yIsTop=*/true);
}

bool GfxRenderer::drawScaledCodepointAt(const EpdFontFamily& fontFamily, const uint32_t codepoint, const int x,
                                        const int y, const int scale256, const EpdFontFamily::Style style,
                                        const bool black, const bool yIsTop) const {
  const int scale = std::clamp(scale256, 256, 1024);
  EpdGlyph solidFallback;
  const EpdGlyph* glyph = fontFamily.getGlyphMetrics(codepoint, solidFallback, style);
  const EpdFontData* fontData = fontFamily.getData(style);
  if (glyph == nullptr || fontData == nullptr) return false;
  const auto scaled = [scale](const int value) { return (value * scale + 128) / 256; };
  const int glyphTop = (glyph->top * scale) / 256;  // same truncation the baseline path always used
  if (glyph == &solidFallback) {
    const int w = scaled(glyph->width);
    const int h = scaled(glyph->height);
    const int top = yIsTop ? y : y - glyphTop;
    if (w > 0 && h > 0) fillRect(x + scaled(glyph->left), top, w, h, black);
    return true;
  }
  const uint8_t* bitmap = getGlyphBitmap(fontData, glyph);
  const int srcW = glyph->width;
  const int srcH = glyph->height;
  if (bitmap == nullptr || srcW <= 0 || srcH <= 0) return false;

  const int dstW = scaled(srcW);
  const int dstH = scaled(srcH);
  if (dstW <= 0 || dstH <= 0) return false;
  const int dstX = x + (glyph->left * scale) / 256;
  const int dstY = yIsTop ? y : y - glyphTop;
  const auto coverageAt = [&](int sx, int sy) -> int {
    sx = std::clamp(sx, 0, srcW - 1);
    sy = std::clamp(sy, 0, srcH - 1);
    const int pos = sy * srcW + sx;
    if (fontData->is4Bit) return get4BitCoverage(bitmap, pos) * 17;
    if (fontData->is2Bit) return get2BitCoverage(bitmap, pos) * 85;
    return (bitmap[pos >> 3] & (0x80 >> (pos & 7))) != 0 ? 255 : 0;
  };
  // Fixed point 8.8: source coordinate = (dst + 0.5) * 256 / scale - 0.5.
  const auto samplePos = [scale](const int dst) { return ((dst * 2 + 1) * 32768) / scale - 128; };
  for (int dy = 0; dy < dstH; ++dy) {
    const int syFp = samplePos(dy);
    const int y0 = syFp >= 0 ? syFp >> 8 : -(((-syFp) + 255) >> 8);
    const int fy = syFp - y0 * 256;
    for (int dx = 0; dx < dstW; ++dx) {
      const int sxFp = samplePos(dx);
      const int x0 = sxFp >= 0 ? sxFp >> 8 : -(((-sxFp) + 255) >> 8);
      const int fx = sxFp - x0 * 256;
      const int top = coverageAt(x0, y0) * (256 - fx) + coverageAt(x0 + 1, y0) * fx;
      const int bottom = coverageAt(x0, y0 + 1) * (256 - fx) + coverageAt(x0 + 1, y0 + 1) * fx;
      const int coverage = (top * (256 - fy) + bottom * fy) >> 16;
      const uint8_t level = static_cast<uint8_t>((coverage * 15 + 127) / 255);
      if (grayscale16Buffer != nullptr) {
        draw4BitGlyphPixel(*this, dstX + dx, dstY + dy, level, !black);
      } else if (level >= 8) {
        drawPixel(dstX + dx, dstY + dy, black);
      }
    }
  }
  return true;
}

bool GfxRenderer::getScaledCodepointMetrics(const int fontId, const uint32_t codepoint, const int scale256,
                                            const EpdFontFamily::Style style, int& width, int& height) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return false;
  EpdGlyph solidFallback;
  const EpdGlyph* glyph = fontIt->second.getGlyphMetrics(codepoint, solidFallback, style);
  if (glyph == nullptr || glyph == &solidFallback) return false;
  const int scale = std::clamp(scale256, 256, 1024);
  const auto scaled = [scale](const int value) { return (value * scale + 128) / 256; };
  // Measured from the pen, like drawScaledCodepoint draws it: the left bearing is part of
  // the space the glyph occupies, so the reserved column ends at the ink's right edge.
  width = scaled(glyph->width) + std::max(0, scaled(glyph->left));
  height = scaled(glyph->height);
  return width > 0 && height > 0;
}

void GfxRenderer::drawTextRotated90CW(const int fontId, const int x, const int y, const char* text, const bool black,
                                      const EpdFontFamily::Style style) const {
  if (isUiSpace()) {
    const int nativeX = toNativeUi(x);
    const int nativeY = toNativeUi(y);
    const ScopedCoordSpace native(*this);
    drawTextRotated90CW(fontId, nativeX, nativeY, text, black, style);
    return;
  }
  // Cannot draw a NULL / empty string
  if (text == nullptr || *text == '\0') {
    return;
  }

  // Route CJK-bearing strings to the fallback font (see resolveTextFontId).
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  if (resolvedFontId != fontId) ensureSdGlyphsResident(resolvedFontId, text, style, false);
  const auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", resolvedFontId);
    return;
  }

  const auto& font = fontIt->second;

  int lastBaseY = y;
  int lastBaseLeft = 0;
  int lastBaseWidth = 0;
  int lastBaseTop = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap

  uint32_t cp;
  uint32_t prevCp = 0;
  bool prevMissing = false;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    // RTL vowel marks (Hebrew niqqud, Arabic harakat) ride the combining-mark
    // path: zero-advance overlays on the preceding base glyph (applyBidiVisual
    // emits base-then-marks per UAX#9 L3). anchorFor pins position-sensitive
    // niqqud (dagesh, shin/sin dots, holam) to their spot on the base; other
    // marks stay centered, raised above the base or (kasra) at their
    // font-native position. Fonts without their glyphs — the built-ins — miss
    // the getGlyph lookup and skip them, as before.
    if (utf8IsCombiningMark(cp) || BidiUtils::isTransparentMark(cp)) {
      const EpdGlyph* combiningGlyph = font.getGlyph(cp, style);
      if (!combiningGlyph) continue;
      const auto anchor = combiningMark::anchorFor(cp);
      const int raiseBy =
          combiningMark::raiseAboveBase(anchor, combiningGlyph->top, combiningGlyph->height, lastBaseTop);
      const int combiningX = x - raiseBy;
      const int combiningY = combiningMark::anchorOverRotated90CW(anchor, lastBaseY, lastBaseLeft, lastBaseWidth,
                                                                  combiningGlyph->left, combiningGlyph->width);
      renderCharImpl<TextRotation::Rotated90CW>(*this, renderMode, font, cp, combiningX, combiningY, black, style);
      continue;
    }

#ifdef ENABLE_CHINESE_VERSION
    const uint32_t sourceCp = cp;
#endif
    cp = font.applyLigatures(cp, text, style);

    EpdGlyph solidFallback;
#ifdef ENABLE_CHINESE_VERSION
    bool usedReplacement = false;
    const bool solidMissing = syntheticGlyph::isSolid(cp) && !font.hasCodepoint(cp, style);
    const EpdGlyph* glyph = solidMissing ? font.getGlyphMetrics(cp, solidFallback, style)
                                         : font.getGlyph(cp, style, &usedReplacement);
    if (usedReplacement && fontCacheManager_) {
      fontCacheManager_->reportMissingCodepoint(resolvedFontId, sourceCp, style);
    }
#else
    const bool solidMissing = syntheticGlyph::isSolid(cp) && !font.hasCodepoint(cp, style);
    const EpdGlyph* glyph =
        solidMissing ? font.getGlyphMetrics(cp, solidFallback, style) : font.getGlyph(cp, style);
#endif

    const bool missing = glyph == nullptr;
    if (prevCp != 0) {
      const auto kernFP = missing || prevMissing ? 0 : font.getKerning(prevCp, cp, style);
      lastBaseY -= fp4::toPixel(prevAdvanceFP + kernFP);
    }
    const EpdGlyph placeholder = missing ? missingGlyph::metrics(font.getData(style)->ascender, cp) : EpdGlyph{};
    if (missing) glyph = &placeholder;

    lastBaseLeft = glyph->left;
    lastBaseWidth = glyph->width;
    lastBaseTop = glyph->top;
    prevAdvanceFP = glyph->advanceX;  // 12.4 fixed-point

    renderCharImpl<TextRotation::Rotated90CW>(*this, renderMode, font, cp, x, lastBaseY, black, style);
    prevCp = cp;
    prevMissing = missing;
  }
}

uint8_t* GfxRenderer::getFrameBuffer() const { return frameBuffer; }

size_t GfxRenderer::getBufferSize() const { return frameBufferSize; }

// unused
// void GfxRenderer::grayscaleRevert() const { display.grayscaleRevert(); }

void GfxRenderer::displayGrayscaleBase(HalDisplay::RefreshMode fallback, DisplayRefreshContext context) const {
  absoluteGrayPlanes = false;
  // Same one-shot contract as commitGrayscale16(): a gray base push is a present,
  // so an explicit promotion (screen repair / tap-zone REFRESH / ghost clean)
  // overrides the caller's fallback instead of being dropped -- otherwise the
  // antialiased reader page the user asked to clean never gets the GC16 sweep and
  // the flag fires later on an unrelated frame. The FromGray variant is a
  // different promise (it only protects the 1-bit page that follows a gray one),
  // and this gray -> gray transition already runs a gray-capable waveform, so it
  // is dropped here just like commitGrayscale16() drops it.
  if (nextRefreshOverridePending) {
    if (!nextRefreshOverrideFromGray) fallback = nextRefreshOverride;
    nextRefreshOverridePending = false;
  }
#ifdef SIMULATOR
  (void)context;
  display.displayGrayscaleBase(fallback, fadingFix);
#else
  display.displayGrayscaleBase(fallback, fadingFix, context);
#endif
  noteFramePresented();
}

bool GfxRenderer::displayGrayscaleBase(HalDisplay::GrayscaleMode mode, HalDisplay::RefreshMode fallback) const {
  absoluteGrayPlanes = false;
  // Consume a pending one-shot promotion as above; the flag is cleared only once
  // the base was accepted, so a refused base leaves the request for the caller's
  // fallback path.
  const bool explicitPromotion = nextRefreshOverridePending && !nextRefreshOverrideFromGray;
  if (!display.displayGrayscaleBase(mode, explicitPromotion ? nextRefreshOverride : fallback, fadingFix)) {
    return false;
  }
  if (nextRefreshOverridePending) nextRefreshOverridePending = false;
  absoluteGrayPlanes = mode != HalDisplay::GrayscaleMode::Overlay;
  noteFramePresented();
  return true;
}

void GfxRenderer::preconditionGrayscale() const { display.preconditionGrayscale(); }

void GfxRenderer::displayWindow(int x, int y, int w, int h, DisplayRefreshContext context) const {
  if (w <= 0 || h <= 0) return;
#if FREEINK_DEVICE_READPICO && !defined(CPYOS_PLUS_BOARD_PROFILE)
  // Partial-area scans are not safe on this panel yet: a 2026-10-28 soak of the
  // reader clock through the exact area path (epdiyLcdUpdateArea) left the unit
  // unresponsive after about a dozen forced ticks. Every caller stays on the
  // full-page differential push until that path has a bounded-timeout design and
  // a host test. The caller's context is preserved so an excluded cadence (the
  // reader's ContinuousReading clock) does not feed the periodic UI GC16 sweep.
  (void)x;
  (void)y;
  (void)w;
  (void)h;
  displayBuffer(HalDisplay::HALF_REFRESH, context);
  return;
#else
  displayPanelWindow(x, y, w, h, context);
#endif
}

void GfxRenderer::displayPanelWindow(int x, int y, int w, int h, DisplayRefreshContext context) const {
  if (w <= 0 || h <= 0) return;
#if FREEINK_DEVICE_READPICO && !defined(CPYOS_PLUS_BOARD_PROFILE)
  // Quarantined windowed scan (see setAreaPushAllowed): keep the caller's
  // contract by pushing the whole page, which is always correct.
  if (!s_areaPushAllowed_) {
    displayBuffer(HalDisplay::HALF_REFRESH, context);
    return;
  }
#endif
  // x/y/w/h are PHYSICAL panel-memory coordinates (framebuffer row bytes), not
  // logical screen coordinates: callers that scan the raw framebuffer (the
  // reader's clock bbox) already hold physical coords, and the display layer
  // wants them too. Callers starting from a logical rect rotate in first.
  int x0 = x < 0 ? 0 : x;
  int y0 = y < 0 ? 0 : y;
  int x1 = x + w - 1;
  int y1 = y + h - 1;
  if (x1 >= panelWidth) x1 = panelWidth - 1;
  if (y1 >= panelHeight) y1 = panelHeight - 1;
  if (x1 < x0 || y1 < y0) return;
  display.displayWindow(static_cast<uint16_t>(x0), static_cast<uint16_t>(y0), static_cast<uint16_t>(x1 - x0 + 1),
                        static_cast<uint16_t>(y1 - y0 + 1));
}

void GfxRenderer::preconditionGrayscale(int x, int y, int w, int h) const {
  if (isUiSpace()) {
    int nx = x, ny = y, nw = w, nh = h;
    mapUiRect(nx, ny, nw, nh);
    const ScopedCoordSpace native(*this);
    preconditionGrayscale(nx, ny, nw, nh);
    return;
  }
  if (w <= 0 || h <= 0) return;
  // Rotate the logical rect's opposite corners to physical panel coords; the
  // physical bbox stays axis-aligned for all four orientations.
  int ax, ay, bx, by;
  rotateCoordinates(orientation, x, y, &ax, &ay, panelWidth, panelHeight);
  rotateCoordinates(orientation, x + w - 1, y + h - 1, &bx, &by, panelWidth, panelHeight);
  int x0 = ax < bx ? ax : bx, x1 = ax > bx ? ax : bx;
  int y0 = ay < by ? ay : by, y1 = ay > by ? ay : by;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 >= panelWidth) x1 = panelWidth - 1;
  if (y1 >= panelHeight) y1 = panelHeight - 1;
  if (x1 < x0 || y1 < y0) return;
  display.preconditionGrayscale(static_cast<uint16_t>(x0), static_cast<uint16_t>(y0),
                                static_cast<uint16_t>(x1 - x0 + 1), static_cast<uint16_t>(y1 - y0 + 1));
}

void GfxRenderer::copyGrayscaleLsbBuffers() const { display.copyGrayscaleLsbBuffers(frameBuffer); }

void GfxRenderer::copyGrayscaleMsbBuffers() const { display.copyGrayscaleMsbBuffers(frameBuffer); }

void GfxRenderer::displayGrayBuffer() const {
  display.displayGrayBuffer(fadingFix);
  absoluteGrayPlanes = false;
  noteFramePresented();
}

void GfxRenderer::setRenderMode(RenderMode mode) {
  if (mode == BW && absoluteGrayPlanes) {
    display.cleanupGrayscaleBuffers(nullptr);  // cancel an unfinished absolute pass
    absoluteGrayPlanes = false;
  }
  renderMode = mode;
}

void GfxRenderer::writeGrayscalePlaneStrip(bool lsbPlane, const uint8_t* scratch, int yStart, int numRows) const {
  // Guard the uint16_t casts below: a negative would wrap to a huge length.
  assert(yStart >= 0 && numRows > 0 && yStart <= static_cast<int>(panelHeight) - numRows);
  display.writeGrayscalePlaneStrip(lsbPlane, scratch, static_cast<uint16_t>(yStart), static_cast<uint16_t>(numRows));
}

bool GfxRenderer::supportsStripGrayscale() const { return grayscaleCapabilities().stripUploads; }

bool GfxRenderer::combinesGrayscaleBase() const { return ::combinesGrayscaleBase(display); }

bool GfxRenderer::supportsTextOnlyCombinedBase() const { return ::supportsTextOnlyCombinedBase(display); }

bool GfxRenderer::supportsReaderTransitions() const {
#ifdef SIMULATOR
  return false;
#else
  return display.supportsReaderTransitions();
#endif
}

bool GfxRenderer::supportsContinuousImageReading() const {
#ifdef SIMULATOR
  return false;
#else
  return display.supportsContinuousImageReading();
#endif
}

bool GfxRenderer::canUseTextTransition() const {
#ifdef SIMULATOR
  return false;
#else
  return display.canUseTextTransition();
#endif
}

void GfxRenderer::cancelGrayscale() const { ::cancelGrayscale(display); }

void GfxRenderer::setPageTurnDirection(int direction) const {
#ifdef SIMULATOR
  (void)direction;
#else
  display.setPageTurnDirection(direction);
#endif
}

void GfxRenderer::freeBwBufferChunks() {
  for (auto& bwBufferChunk : bwBufferChunks) {
    if (bwBufferChunk) {
      free(bwBufferChunk);
      bwBufferChunk = nullptr;
    }
  }
}

/**
 * This should be called before grayscale buffers are populated.
 * A `restoreBwBuffer` call should always follow the grayscale render if this method was called.
 * Uses chunked allocation to avoid needing 48KB of contiguous memory.
 * Returns true if buffer was stored successfully, false if allocation failed.
 */
bool GfxRenderer::storeBwBuffer() {
  // A nested snapshot must never free the page snapshot an outer overlay still
  // owns: restoring the freed/overwritten frame later is what produced mixed
  // pages and a differential baseline that no refresh could repair. Keep the
  // first snapshot; every legitimate save/restore pair frees it before the
  // next store.
  bool allStored = !bwBufferChunks.empty();
  for (const uint8_t* chunk : bwBufferChunks) {
    if (chunk == nullptr) {
      allStored = false;
      break;
    }
  }
  if (allStored) {
    // A nested save/restore is legitimate (the page snapshot is still owned by
    // the outer overlay). Reuse it silently; the previous ERR here read like a
    // failure on every boot that resumed a reader page.
    LOG_DBG("GFX", "BW buffer already stored; reusing the existing snapshot");
    return true;
  }
  freeBwBufferChunks();

  // Allocate and copy each chunk
  for (size_t i = 0; i < bwBufferChunks.size(); i++) {
    const size_t offset = i * BW_BUFFER_CHUNK_SIZE;
    const size_t chunkSize = std::min(BW_BUFFER_CHUNK_SIZE, static_cast<size_t>(frameBufferSize - offset));
    bwBufferChunks[i] = static_cast<uint8_t*>(malloc(chunkSize));

    if (!bwBufferChunks[i]) {
      LOG_ERR("GFX", "!! Failed to allocate BW buffer chunk %zu (%zu bytes)", i, chunkSize);
      // Free previously allocated chunks
      freeBwBufferChunks();
      return false;
    }

    memcpy(bwBufferChunks[i], frameBuffer + offset, chunkSize);
  }

  LOG_DBG("GFX", "Stored BW buffer in %zu chunks (%zu bytes each)", bwBufferChunks.size(), BW_BUFFER_CHUNK_SIZE);
  return true;
}

/**
 * This can only be called if `storeBwBuffer` was called prior to the grayscale render.
 * It should be called to restore the BW buffer state after grayscale rendering is complete.
 * Uses chunked restoration to match chunked storage.
 */
void GfxRenderer::restoreBwBuffer(const bool resyncPanelBaseline) {
  // Check if all chunks are allocated
  bool missingChunks = false;
  for (const auto& bwBufferChunk : bwBufferChunks) {
    if (!bwBufferChunk) {
      missingChunks = true;
      break;
    }
  }

  if (missingChunks) {
    freeBwBufferChunks();
    return;
  }

  for (size_t i = 0; i < bwBufferChunks.size(); i++) {
    const size_t offset = i * BW_BUFFER_CHUNK_SIZE;
    const size_t chunkSize = std::min(BW_BUFFER_CHUNK_SIZE, static_cast<size_t>(frameBufferSize - offset));
    memcpy(frameBuffer + offset, bwBufferChunks[i], chunkSize);
  }

  if (resyncPanelBaseline) {
    display.cleanupGrayscaleBuffers(frameBuffer);
  }

  freeBwBufferChunks();
  LOG_DBG("GFX", "Restored and freed BW buffer chunks");
}

/**
 * Cleanup grayscale buffers using the current frame buffer.
 * Use this when BW buffer was re-rendered instead of stored/restored.
 */
void GfxRenderer::cleanupGrayscaleWithFrameBuffer() const {
  if (frameBuffer) {
    display.cleanupGrayscaleBuffers(frameBuffer);
  }
}

void GfxRenderer::getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const {
  struct Insets {
    int top;
    int right;
    int bottom;
    int left;
  };
  const auto boardInsets = []<typename Profile>(const Profile& profile) {
    if constexpr (requires { profile.viewableInsets; }) {
      return Insets{profile.viewableInsets.top, profile.viewableInsets.right, profile.viewableInsets.bottom,
                    profile.viewableInsets.left};
    }
    return Insets{VIEWABLE_MARGIN_TOP, VIEWABLE_MARGIN_RIGHT, VIEWABLE_MARGIN_BOTTOM, VIEWABLE_MARGIN_LEFT};
  };
  const Insets insets = boardInsets(BoardConfig::ACTIVE);
  switch (orientation) {
    case Portrait:
      *outTop = insets.top;
      *outRight = insets.right;
      *outBottom = insets.bottom;
      *outLeft = insets.left;
      break;
    case LandscapeClockwise:
      *outTop = insets.left;
      *outRight = insets.top;
      *outBottom = insets.right;
      *outLeft = insets.bottom;
      break;
    case PortraitInverted:
      *outTop = insets.bottom;
      *outRight = insets.left;
      *outBottom = insets.top;
      *outLeft = insets.right;
      break;
    case LandscapeCounterClockwise:
      *outTop = insets.right;
      *outRight = insets.bottom;
      *outBottom = insets.left;
      *outLeft = insets.top;
      break;
  }
  if (isUiSpace()) {
    const auto vp = uiViewport();
    *outTop = vp.lengthToDesign(*outTop);
    *outRight = vp.lengthToDesign(*outRight);
    *outBottom = vp.lengthToDesign(*outBottom);
    *outLeft = vp.lengthToDesign(*outLeft);
  }
}

