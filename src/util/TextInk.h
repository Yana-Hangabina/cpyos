#pragma once

#include <GfxRenderer.h>
#include <Utf8.h>

#include <algorithm>
#include <climits>

// Optical vertical centring for text drawn with drawText(). The ascender is
// the line-box top, not the ink: CJK glyphs sit well below it, so centring the
// ascender leaves them visibly low inside tight pills and badges.
namespace text_ink {

struct VerticalSpan {
  int top;
  int bottom;
};

inline bool measureVerticalSpan(const GfxRenderer& renderer, const int fontId, const char* text,
                                const EpdFontFamily::Style style, VerticalSpan& out) {
  if (text == nullptr || *text == '\0') return false;
  const int resolved = renderer.chooseFontForText(fontId, text, style);
  const auto fontIt = renderer.getFontMap().find(resolved);
  if (fontIt == renderer.getFontMap().end()) return false;

  int baselineRel = renderer.getFontAscenderSize(resolved);
  if (resolved != fontId) {
    baselineRel += (renderer.getLineHeight(fontId) - renderer.getLineHeight(resolved)) / 2;
  }

  // In UI space getFontAscenderSize() is already in design units while glyph
  // metrics remain native pixels; map them through the same viewport ratio.
  const int scalePermille = renderer.isUiSpace()
                                ? (renderer.getNativeHeight() * 1000 + renderer.getScreenHeight() / 2) /
                                      std::max(1, renderer.getScreenHeight())
                                : 1000;
  const auto toCurrentSpace = [scalePermille](const int nativePixels) {
    if (scalePermille == 1000) return nativePixels;
    return (nativePixels * 1000 + (nativePixels < 0 ? -scalePermille / 2 : scalePermille / 2)) / scalePermille;
  };

  int top = INT_MAX;
  int bottom = INT_MIN;
  const auto* cursor = reinterpret_cast<const unsigned char*>(text);
  while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
    EpdGlyph solid{};
    const EpdGlyph* glyph = fontIt->second.getGlyphMetrics(cp, solid, style);
    if (glyph == nullptr || glyph->width == 0 || glyph->height == 0) continue;
    const int glyphTop = baselineRel - toCurrentSpace(glyph->top);
    const int glyphHeight = toCurrentSpace(glyph->height);
    top = std::min(top, glyphTop);
    bottom = std::max(bottom, glyphTop + glyphHeight);
  }
  if (top > bottom) return false;
  out.top = top;
  out.bottom = bottom;
  return true;
}

inline int verticallyCenteredY(const GfxRenderer& renderer, const int fontId, const char* text, const int bandY,
                               const int heightPx, const EpdFontFamily::Style style = EpdFontFamily::REGULAR) {
  VerticalSpan span{};
  if (!measureVerticalSpan(renderer, fontId, text, style, span)) {
    return bandY + (heightPx - renderer.getFontAscenderSize(fontId)) / 2;
  }
  const int inkHeight = span.bottom - span.top;
  return bandY + (heightPx - inkHeight) / 2 - span.top;
}

}  // namespace text_ink
