#pragma once

// Host-test stub: the missing-glyph suite registers no SD fonts, but
// FontCacheManager.cpp compiles its prewarm/clear dispatch unconditionally.
#include <cstdint>

class SdCardFont {
 public:
  void clearCache() {}
  void releaseResidentCaches() {}
  int prewarm(const char*, uint8_t, bool, bool, bool) { return 0; }
  uint8_t resolveStyle(uint8_t style) const { return static_cast<uint8_t>(style & 0x03); }
  void logStats(const char*) {}
  void resetStats() {}
};
