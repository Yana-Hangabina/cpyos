#pragma once

// Host-test stand-in for lib/EpdFont/EpdFontFamily.h. Only the surface
// FontCacheManager.cpp actually touches is modelled:
//   * getData(style)          -- prewarm dispatch
//   * hasCodepoint(cp, style) -- the coverage question the missing-glyph path
//                                asks at record time and again at decision time
// Coverage is an explicit codepoint list so a test can add/remove a face and
// watch the queue react; a bold-only glyph is expressible because the real
// family answers hasCodepoint() for the requested design and then falls back to
// the regular one.

#include <cstddef>
#include <cstdint>
#include <initializer_list>

struct EpdFontData {
  const void* groups = nullptr;
};

class EpdFontFamily {
 public:
  enum Style : uint8_t { REGULAR = 0, BOLD = 1, ITALIC = 2, BOLD_ITALIC = 3 };

  static constexpr size_t kMaxCodepoints = 8;

  EpdFontFamily() = default;
  EpdFontFamily(std::initializer_list<uint32_t> regular, std::initializer_list<uint32_t> bold = {}) {
    for (const uint32_t cp : regular) {
      if (regularCount_ < kMaxCodepoints) regular_[regularCount_++] = cp;
    }
    for (const uint32_t cp : bold) {
      if (boldCount_ < kMaxCodepoints) bold_[boldCount_++] = cp;
    }
  }

  const EpdFontData* getData(Style = REGULAR) const { return &data_; }

  bool hasCodepoint(const uint32_t cp, const Style style = REGULAR) const {
    if ((static_cast<uint8_t>(style) & BOLD) != 0 && contains(bold_, boldCount_, cp)) return true;
    return contains(regular_, regularCount_, cp);
  }

 private:
  static bool contains(const uint32_t* list, const size_t count, const uint32_t cp) {
    for (size_t i = 0; i < count; ++i) {
      if (list[i] == cp) return true;
    }
    return false;
  }

  EpdFontData data_;
  uint32_t regular_[kMaxCodepoints] = {};
  size_t regularCount_ = 0;
  uint32_t bold_[kMaxCodepoints] = {};
  size_t boldCount_ = 0;
};