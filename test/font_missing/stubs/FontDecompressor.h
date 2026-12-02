#pragma once

// Host-test stub: FontCacheManager only forwards cache calls to it. The
// missing-glyph suite never exercises prewarming, so nothing needs recording.
#include <cstdint>

#include "EpdFontFamily.h"

class FontDecompressor {
 public:
  void clearCache() {}
  int prewarmCache(const EpdFontData*, const char*) { return 0; }
  void logStats(const char*) {}
  void resetStats() {}
};
