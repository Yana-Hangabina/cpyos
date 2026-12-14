#include "FontCacheManager.h"

#include <FontDecompressor.h>
#include <Logging.h>
#include <SdCardFont.h>
#include <TtfEpdFont.h>
#include <Utf8.h>

#include <algorithm>
#include <cstring>

namespace {

char* appendUtf8Codepoint(char* output, const uint32_t codepoint) {
  if (codepoint < 0x80) {
    *output++ = static_cast<char>(codepoint);
  } else if (codepoint < 0x800) {
    *output++ = static_cast<char>(0xC0 | (codepoint >> 6));
    *output++ = static_cast<char>(0x80 | (codepoint & 0x3F));
  } else if (codepoint < 0x10000) {
    *output++ = static_cast<char>(0xE0 | (codepoint >> 12));
    *output++ = static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
    *output++ = static_cast<char>(0x80 | (codepoint & 0x3F));
  } else {
    *output++ = static_cast<char>(0xF0 | (codepoint >> 18));
    *output++ = static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F));
    *output++ = static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
    *output++ = static_cast<char>(0x80 | (codepoint & 0x3F));
  }
  return output;
}

#ifdef ENABLE_CHINESE_VERSION
constexpr bool isDownloadableChineseCodepoint(const uint32_t cp) {
  return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF);
}

static_assert(isDownloadableChineseCodepoint(0x4E00));
static_assert(isDownloadableChineseCodepoint(0xFAFF));
static_assert(!isDownloadableChineseCodepoint(0x4DFF));
static_assert(!isDownloadableChineseCodepoint(0xFB00));
#endif

}  // namespace

FontCacheManager::FontCacheManager(const GfxFontMap<int, EpdFontFamily>& fontMap,
                                   const GfxFontMap<int, SdCardFont*>& sdCardFonts,
                                   const GfxFontMap<int, TtfEpdFont*>& ttfFonts)
    : fontMap_(fontMap), sdCardFonts_(sdCardFonts), ttfFonts_(ttfFonts) {}

void FontCacheManager::setFontDecompressor(FontDecompressor* d) { fontDecompressor_ = d; }

void FontCacheManager::clearCache() {
  // Preserve bounded TTF glyph caches across renders; memory pressure uses releaseResidentCaches().
  if (fontDecompressor_) fontDecompressor_->clearCache();
  for (auto& [id, font] : sdCardFonts_) {
    font->clearCache();
  }
}

void FontCacheManager::releaseSdFontCaches() {
  if (releaseCb_) releaseCb_(releaseCtx_);
  if (fontDecompressor_) fontDecompressor_->clearCache();
  for (auto& [id, font] : sdCardFonts_) {
    font->releaseResidentCaches();
  }
#if CROSSPOINT_VECTOR_FONTS
  for (auto& [id, font] : ttfFonts_) {
    if (font) font->releaseResidentCaches();
  }
#endif
}

void FontCacheManager::prewarmCache(int fontId, const char* utf8Text, uint8_t styleMask, bool accumulate) {
  // TTF (vector) font prewarm path. This is the single dispatch every draw path
  // funnels through (reader endScanAndPrewarm, the settings preview, UI text),
  // so building here covers them all. accumulate=false means "this is the whole
  // glyph set for this render" → replace; accumulate=true → add incrementally.
#if CROSSPOINT_VECTOR_FONTS
  auto tit = ttfFonts_.find(fontId);
  if (tit != ttfFonts_.end() && tit->second) {
    for (uint8_t i = 0; i < 4; ++i) {
      if (styleMask & (1 << i)) {
        if (accumulate) {
          tit->second->addCoverage(utf8Text, i);
        } else {
          tit->second->build(utf8Text, i);
        }
      }
    }
    return;
  }
#endif

  // SD card font prewarm path: prewarm all requested styles in one call
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    int missed = it->second->prewarm(utf8Text, styleMask, /*metadataOnly=*/false, /*loadKernLig=*/true, accumulate);
    if (missed > 0) {
      LOG_DBG("FCM", "prewarmCache(SD): %d glyph(s) not found (styleMask=0x%02X)", missed, styleMask);
    }
    return;
  }

  // Standard compressed font prewarm path: loop over all requested styles
  if (!fontDecompressor_ || fontMap_.count(fontId) == 0) return;

  for (uint8_t i = 0; i < 4; i++) {
    if (!(styleMask & (1 << i))) continue;
    auto style = static_cast<EpdFontFamily::Style>(i);
    const EpdFontData* data = fontMap_.at(fontId).getData(style);
    if (!data || !data->groups) continue;
    int missed = fontDecompressor_->prewarmCache(data, utf8Text);
    if (missed > 0) {
      LOG_DBG("FCM", "prewarmCache: %d glyph(s) not cached for style %d", missed, i);
    }
  }
}

void FontCacheManager::logStats(const char* label) {
  if (fontDecompressor_) fontDecompressor_->logStats(label);
  for (auto& [id, font] : sdCardFonts_) {
    font->logStats(label);
  }
}

void FontCacheManager::resetStats() {
  if (fontDecompressor_) fontDecompressor_->resetStats();
  for (auto& [id, font] : sdCardFonts_) {
    font->resetStats();
  }
}

bool FontCacheManager::canIdlePrewarm(const int fontId) const { return sdCardFonts_.count(fontId) != 0; }

bool FontCacheManager::needsPrewarmScan(const int fontId) const {
  if (sdCardFonts_.count(fontId) != 0) return true;

  const auto family = fontMap_.find(fontId);
  if (family == fontMap_.end()) return false;
  for (uint8_t style = 0; style < 4; style++) {
    const EpdFontData* data = family->second.getData(static_cast<EpdFontFamily::Style>(style));
    if (data && data->groups) return true;
  }
  return false;
}

bool FontCacheManager::isScanning() const { return scanMode_ == ScanMode::Scanning; }

uint8_t FontCacheManager::resolveScanStyle(int fontId, EpdFontFamily::Style style) const {
  const uint8_t baseStyle = static_cast<uint8_t>(style) & 0x03;

  const auto sdFont = sdCardFonts_.find(fontId);
  if (sdFont != sdCardFonts_.end()) return sdFont->second->resolveStyle(baseStyle);

  const auto font = fontMap_.find(fontId);
  if (font == fontMap_.end()) return baseStyle;

  const EpdFontData* resolvedData = font->second.getData(static_cast<EpdFontFamily::Style>(baseStyle));
  for (uint8_t candidate = 0; candidate < 4; candidate++) {
    if (font->second.getData(static_cast<EpdFontFamily::Style>(candidate)) == resolvedData) return candidate;
  }
  return baseStyle;
}

void FontCacheManager::recordText(const char* text, int fontId, EpdFontFamily::Style style) {
  if (!text || *text == '\0') return;

  uint8_t fontSlot = scanFontCount_;
  for (uint8_t i = 0; i < scanFontCount_; i++) {
    if (scanFontIds_[i] == fontId) {
      fontSlot = i;
      break;
    }
  }
  if (fontSlot == scanFontCount_) {
    if (scanFontCount_ >= MAX_SCAN_FONTS) return;
    scanFontIds_[scanFontCount_++] = fontId;
  }

  const uint8_t resolvedStyle = resolveScanStyle(fontId, style);
  const uint8_t group = fontSlot * 4 + resolvedStyle;
  const unsigned char* cursor = reinterpret_cast<const unsigned char*>(text);
  while (*cursor) {
    const uint32_t codepoint = utf8NextCodepoint(&cursor);
    if (codepoint == 0) break;

    const uint32_t packed = (static_cast<uint32_t>(fontSlot) << SCAN_FONT_SHIFT) |
                            (static_cast<uint32_t>(resolvedStyle) << SCAN_STYLE_SHIFT) | codepoint;
    bool found = false;
    for (uint16_t i = 0; i < scanCodepointCount_; i++) {
      if (scanCodepoints_[i] == packed) {
        found = true;
        break;
      }
    }
    if (found) continue;

    if (scanCodepointCount_ >= MAX_SCAN_CODEPOINTS) {
      if (!scanOverflowWarned_) {
        LOG_DBG("FCM", "Scan codepoint cap (%u) reached; excess glyphs will load on demand",
                static_cast<unsigned>(MAX_SCAN_CODEPOINTS));
        scanOverflowWarned_ = true;
      }
      continue;
    }

    scanCodepoints_[scanCodepointCount_++] = packed;
    scanGroupCounts_[group]++;
  }
}

#ifdef ENABLE_CHINESE_VERSION
namespace {
bool isIgnorableMissingCodepoint(const uint32_t cp) {
  if (cp < 0x20 || cp == 0x7f || cp == 0x00AD) return true;  // controls / soft hyphen
  if (cp >= 0xE000 && cp <= 0xF8FF) return true;             // private use (watermarks)
  if (cp >= 0xFE00 && cp <= 0xFE0F) return true;             // variation selectors
  if (cp >= 0xE0100 && cp <= 0xE01EF) return true;           // variation selectors supplement
  if (cp >= 0x200B && cp <= 0x200F) return true;             // zero-width / bidi controls
  if (cp >= 0x202A && cp <= 0x202E) return true;
  if (cp >= 0x2060 && cp <= 0x206F) return true;
  return false;
}
}  // namespace

bool FontCacheManager::anyRegisteredFaceCovers(const uint32_t codepoint, const EpdFontFamily::Style style) const {
  // Only a registered face decides this: if another face covers the codepoint,
  // resolveTextFontId() should have selected that face and a report here would
  // make the prompt fire on every render of a fallback run.
  for (const auto& [id, family] : fontMap_) {
    (void)id;
    if (family.hasCodepoint(codepoint, style)) return true;
  }
  return false;
}

void FontCacheManager::reportMissingCodepoint(const int fontId, const uint32_t codepoint,
                                              const EpdFontFamily::Style style) {
  (void)fontId;  // kept for symmetry with the old API / future per-face policy
  if (codepoint == 0 || isIgnorableMissingCodepoint(codepoint)) return;
  if (anyRegisteredFaceCovers(codepoint, style)) return;
  if (missingCodepointCount_ >= MAX_MISSING_CODEPOINTS) return;
  for (uint8_t i = 0; i < missingCodepointCount_; ++i) {
    if (missingCodepoints_[i].codepoint != codepoint) continue;
    // Re-stamp an entry that is still being reported: this draw proves the miss
    // is current, so the prompt must not discard it as stale merely because the
    // face set changed since it was first noticed. Without this, a genuinely
    // uncovered codepoint (e.g. one outside the 3,500-glyph core) would go
    // silent forever after the first font reclaim/restore pair.
    missingCodepoints_[i].style = style;
    missingCodepoints_[i].epoch = coverageEpoch_;
    return;
  }
  // The diagnostic line is deliberately not gated by the epoch: it is how field
  // reports are read, and it describes a draw that just happened.
  LOG_INF("FCM", "missing glyph U+%04X; no registered face covers it", static_cast<unsigned>(codepoint));
  missingCodepoints_[missingCodepointCount_++] = MissingCodepoint{codepoint, style, coverageEpoch_};
}

void FontCacheManager::reportMissingChineseCodepoint(const int fontId, const uint32_t codepoint) {
  if (!isDownloadableChineseCodepoint(codepoint)) return;
  reportMissingCodepoint(fontId, codepoint, EpdFontFamily::REGULAR);
}

uint32_t FontCacheManager::consumeMissingChineseCodepoint() {
  uint32_t first = 0;
  for (uint8_t i = 0; i < missingCodepointCount_; ++i) {
    if (isDownloadableChineseCodepoint(missingCodepoints_[i].codepoint)) {
      first = missingCodepoints_[i].codepoint;
      break;
    }
  }
  if (first == 0 && missingCodepointCount_ != 0) first = missingCodepoints_[0].codepoint;
  clearMissingCodepoints();
  return first;
}

uint8_t FontCacheManager::consumeMissingCodepoints(uint32_t* out, const uint8_t capacity) {
  if (out == nullptr || capacity == 0) {
    clearMissingCodepoints();
    return 0;
  }
  const uint8_t count = missingCodepointCount_ < capacity ? missingCodepointCount_ : capacity;
  for (uint8_t i = 0; i < count; ++i) out[i] = missingCodepoints_[i].codepoint;
  clearMissingCodepoints();
  return count;
}

uint8_t FontCacheManager::consumeStillMissing(uint32_t* out, const uint8_t capacity) {
  if (out == nullptr || capacity == 0) {
    clearMissingCodepoints();
    return 0;
  }
  // Two independent gates, on purpose. The epoch catches "the faces that were
  // released are back" (the common false prompt); the coverage query catches
  // "a face was added after the entry was recorded but before the next
  // mutation". Either one alone leaves a path to a prompt for a glyph that is
  // drawable right now.
  uint8_t kept = 0;
  for (uint8_t i = 0; i < missingCodepointCount_; ++i) {
    const MissingCodepoint& entry = missingCodepoints_[i];
    if (entry.epoch != coverageEpoch_) continue;
    if (anyRegisteredFaceCovers(entry.codepoint, entry.style)) continue;
    if (kept >= capacity) continue;
    out[kept++] = entry.codepoint;
  }
  clearMissingCodepoints();
  return kept;
}

void FontCacheManager::clearMissingCodepoints() {
  missingCodepointCount_ = 0;
  for (auto& entry : missingCodepoints_) entry = MissingCodepoint{};
}
#endif

// --- PrewarmScope implementation ---

FontCacheManager::PrewarmScope::PrewarmScope(FontCacheManager& manager) : manager_(&manager) {
  manager_->scanMode_ = ScanMode::Scanning;
  manager_->clearCache();
  manager_->resetStats();
  manager_->scanCodepointCount_ = 0;
  manager_->scanFontCount_ = 0;
  manager_->scanOverflowWarned_ = false;
  memset(manager_->scanGroupCounts_, 0, sizeof(manager_->scanGroupCounts_));
#ifdef ENABLE_CHINESE_VERSION
  manager_->clearMissingCodepoints();
#endif
}

void FontCacheManager::PrewarmScope::endScanAndPrewarm() {
  manager_->scanMode_ = ScanMode::None;
  if (manager_->scanCodepointCount_ == 0) return;

  std::sort(manager_->scanCodepoints_, manager_->scanCodepoints_ + manager_->scanCodepointCount_);

  uint16_t groupStarts[SCAN_GROUP_COUNT] = {};
  for (uint8_t group = 1; group < SCAN_GROUP_COUNT; group++) {
    groupStarts[group] = groupStarts[group - 1] + manager_->scanGroupCounts_[group - 1];
  }

  // Each packed entry provides four bytes, enough for one UTF-8 codepoint.
  // Encoding high groups first means a terminator can overwrite only a group
  // that has already been prewarmed; unread lower groups remain intact.
  for (int group = SCAN_GROUP_COUNT - 1; group >= 0; group--) {
    const uint16_t groupCount = manager_->scanGroupCounts_[group];
    if (groupCount == 0) continue;

    const uint16_t groupStart = groupStarts[group];
    char* const utf8Text = reinterpret_cast<char*>(manager_->scanCodepoints_ + groupStart);
    char* output = utf8Text;
    for (uint16_t i = 0; i < groupCount; i++) {
      const uint32_t codepoint = manager_->scanCodepoints_[groupStart + i] & SCAN_CODEPOINT_MASK;
      output = appendUtf8Codepoint(output, codepoint);
    }
    *output = '\0';

    const uint8_t fontSlot = static_cast<uint8_t>(group) / 4;
    const uint8_t style = static_cast<uint8_t>(group) & 0x03;
    // This group is the complete glyph set for one font/style in this render.
    manager_->prewarmCache(manager_->scanFontIds_[fontSlot], utf8Text, 1 << style, /*accumulate=*/false);
  }

  manager_->scanCodepointCount_ = 0;
  manager_->scanFontCount_ = 0;
  memset(manager_->scanGroupCounts_, 0, sizeof(manager_->scanGroupCounts_));
}

FontCacheManager::PrewarmScope::~PrewarmScope() {
  if (active_) {
    endScanAndPrewarm();  // no-op if already called
    manager_->clearCache();
  }
}

FontCacheManager::PrewarmScope::PrewarmScope(PrewarmScope&& other) noexcept
    : manager_(other.manager_), active_(other.active_) {
  other.active_ = false;
}

FontCacheManager::PrewarmScope FontCacheManager::createPrewarmScope() { return PrewarmScope(*this); }
