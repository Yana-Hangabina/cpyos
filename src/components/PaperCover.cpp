#include "components/PaperCover.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "fontIds.h"

namespace papercover {
namespace {

struct Pen {
  const GfxRenderer& r;
  Rect area;
  float ux;  // device px per viewBox unit (100 wide)
  float vy;  // device px per viewBox unit (140 tall)

  int x(const float u) const { return area.x + static_cast<int>(std::lround(u * ux)); }
  int y(const float v) const { return area.y + static_cast<int>(std::lround(v * vy)); }
  int lw(const float units) const { return std::max(1, static_cast<int>(std::lround(units * ux))); }
};

struct Pt {
  float x;
  float y;
};

size_t utf8Len(const char c) {
  const auto u = static_cast<unsigned char>(c);
  return u >= 0xF0 ? 4 : u >= 0xE0 ? 3 : u >= 0xC0 ? 2 : 1;
}

// The cover SVG tones are opacities 0.10-0.85. A one-bit panel can only
// approximate them with ink lattices; each bucket below picks the period whose
// density is closest, and the >70 % end inverts to paper holes in a solid.
bool toneInk(const int x, const int y, const int percent) {
  if (percent >= 89) return true;
  if (percent >= 84) return !(x % 4 == 0 && y % 2 == 0);  // 87.5 %
  if (percent >= 70) return !(x % 2 == 0 && y % 2 == 0);  // 75 %
  if (percent >= 20) return x % 2 == 0 && y % 2 == 0;     // 25 %
  if (percent >= 15) return x % 3 == 0 && y % 2 == 0;     // 16.7 %
  if (percent >= 12) return x % 4 == 0 && y % 2 == 0;     // 12.5 %
  if (percent >= 9) return x % 3 == 0 && y % 3 == 0;      // 11.1 %
  return x % 4 == 0 && y % 4 == 0;                        // 6.25 %
}

void toneRow(const Pen& p, const int x0, const int x1, const int y, const int percent) {
  if (percent >= 89) {
    p.r.fillRect(x0, y, x1 - x0 + 1, 1, true);
    return;
  }
  for (int x = x0; x <= x1; ++x) {
    if (toneInk(x - p.area.x, y - p.area.y, percent)) p.r.fillRect(x, y, 1, 1, true);
  }
}

// Sans-only typography: the mock's serif faces are gone from the firmware
// (NOTOSERIF_* are retired ids). Cover art has its own fixed 10pt face and
// deliberately does not follow the UI role point scale, which was authored
// for chrome labels and reflows the templates.
constexpr int kArtFont = CJK_UI_10_FONT_ID;

size_t countGlyphs(const std::string& s) {
  size_t n = 0;
  for (size_t i = 0; i < s.size(); i += utf8Len(s[i])) ++n;
  return n;
}

enum class HAlign { Left, Center, Right };

// Typography is authored in the demo's 100x140 viewBox units (baselines, not
// top edges) so the preview and the card agree on line breaks and rhythm.
struct HText {
  HAlign align;
  float x;
  float w;
  float size;
  float startY;
  float lineH;
  float singleY;  // < 0: use startY
  bool black;
};

struct AText {
  HAlign align;
  float x;
  float w;
  float y;
  bool black;
};

struct VText {
  float x;
  float y;
  float w;
  float h;
  float size;
  float rowStep;
  float colGap;
  int maxCols;
  bool colRTL;
  bool black;
};

int baselineTopPx(const Pen& p, const int baselinePx) {
  // drawText anchors the top of the line box; the baseline sits about 3/4 of
  // the fixed 10pt cover face's line height below it.
  return baselinePx - p.r.getLineHeight(kArtFont) * 3 / 4;
}

int emAdvance(const Pen& p, const EpdFontFamily::Style style) {
  // One Han glyph spans the em box; boxes sized in ems keep the preview's
  // per-line glyph count despite the fixed firmware face being slightly wider.
  return std::max(1, p.r.getTextWidth(kArtFont, "\xE5\x9B\xBD", style));
}

void drawLinePx(const Pen& p, const std::string& s, const int left, const int boxW, const HAlign align,
                const int top, const bool black, const EpdFontFamily::Style style) {
  if (s.empty()) return;
  const int w = p.r.getTextWidth(kArtFont, s.c_str(), style);
  int x = left + (boxW - w) / 2;
  if (align == HAlign::Left) x = left;
  else if (align == HAlign::Right) x = left + boxW - w;
  p.r.drawText(kArtFont, x, top, s.c_str(), black, style);
}

// Byte offset of the longest prefix of s[start..] that fits maxW, preferring a
// space break so Latin words stay whole; CJK breaks between glyphs.
size_t prefixFit(const Pen& p, const std::string& s, const size_t start, const int maxW,
                 const EpdFontFamily::Style style) {
  size_t i = start;
  int w = 0;
  size_t lastSpace = std::string::npos;
  while (i < s.size()) {
    const size_t len = utf8Len(s[i]);
    const int gw = p.r.getTextWidth(kArtFont, s.substr(i, len).c_str(), style);
    if (w + gw > maxW && i > start) break;
    if (s[i] == ' ') lastSpace = i;
    w += gw;
    i += len;
  }
  if (i < s.size() && lastSpace != std::string::npos && lastSpace > start) return lastSpace;
  return i;
}

// Wraps the title over at most two lines inside its box; only what still does
// not fit on line two is ellipsized. Returns the line count.
int drawTitle(const Pen& p, const HText& t, const std::string& title) {
  if (title.empty()) return 0;
  const auto style = EpdFontFamily::BOLD;
  const int demoLeft = p.x(t.x);
  const int demoW = std::max(1, p.x(t.x + t.w) - demoLeft);
  const int scaledW = static_cast<int>(std::lround(t.w / t.size * emAdvance(p, style)));
  const int maxW = std::max(demoW, scaledW + p.lw(1.5f));
  int left = demoLeft + (demoW - maxW) / 2;
  if (t.align == HAlign::Left) left = demoLeft;
  else if (t.align == HAlign::Right) left = demoLeft + demoW - maxW;
  const size_t end1 = prefixFit(p, title, 0, maxW, style);
  const bool two = end1 < title.size();
  const float firstY = two ? t.startY : (t.singleY >= 0.0f ? t.singleY : t.startY);
  drawLinePx(p, title.substr(0, end1), left, maxW, t.align, baselineTopPx(p, p.y(firstY)), t.black, style);
  if (!two) return 1;
  size_t s2 = end1;
  while (s2 < title.size() && title[s2] == ' ') ++s2;
  const std::string shown = p.r.truncatedText(kArtFont, title.substr(s2).c_str(), maxW, style);
  drawLinePx(p, shown, left, maxW, t.align, baselineTopPx(p, p.y(t.startY + t.lineH)), t.black, style);
  return 2;
}

void drawAuthorText(const Pen& p, const AText& a, const std::string& author) {
  if (author.empty()) return;
  const auto style = EpdFontFamily::REGULAR;
  const int left = p.x(a.x);
  const int maxW = std::max(1, p.x(a.x + a.w) - left);
  const std::string shown = p.r.truncatedText(kArtFont, author.c_str(), maxW, style);
  drawLinePx(p, shown, left, maxW, a.align, baselineTopPx(p, p.y(a.y)), a.black, style);
}

// Balanced multi-column vertical text: rows fill top-down, then chunks flow
// into columns (right-to-left when colRTL). Overflow keeps cap-1 glyphs + '…'.
void drawVerticalTitle(const Pen& p, const VText& v, const std::string& title) {
  if (title.empty()) return;
  const auto style = EpdFontFamily::BOLD;
  const int rows = std::max(1, static_cast<int>(std::floor(v.h / v.rowStep + 0.001f)));
  const int cap = rows * std::max(1, v.maxCols);
  constexpr int kMaxGlyphs = 32;
  std::string glyphs[kMaxGlyphs];
  const size_t total = countGlyphs(title);
  const int n = static_cast<int>(std::min<size_t>(total, static_cast<size_t>(cap)));
  size_t offset = 0;
  for (int i = 0; i < n; ++i) {
    const size_t len = std::min(utf8Len(title[offset]), title.size() - offset);
    glyphs[i] = title.substr(offset, len);
    offset += len;
  }
  if (total > static_cast<size_t>(cap) && n > 0) glyphs[n - 1] = "\xE2\x80\xA6";
  if (n <= 0) return;
  const int colCount = (n + rows - 1) / rows;
  const int perCol = (n + colCount - 1) / colCount;
  const float totalW = static_cast<float>(colCount) * v.size + static_cast<float>(colCount - 1) * v.colGap;
  const float leftU = v.x + (v.w - totalW) / 2.0f;
  const int lineH = p.r.getLineHeight(kArtFont);
  const int centerLift = lineH * 9 / 20;
  for (int ci = 0; ci < colCount; ++ci) {
    const int slot = v.colRTL ? (colCount - 1 - ci) : ci;
    const float centerU = leftU + static_cast<float>(slot) * (v.size + v.colGap) + v.size / 2.0f;
    const int cx = p.x(centerU);
    for (int ri = 0; ri < perCol; ++ri) {
      const int k = ci * perCol + ri;
      if (k >= n) break;
      const float cyU = v.y + static_cast<float>(ri) * v.rowStep + v.rowStep / 2.0f;
      const int cy = p.y(cyU);
      const int gw = p.r.getTextWidth(kArtFont, glyphs[k].c_str(), style);
      p.r.drawText(kArtFont, cx - gw / 2, cy - centerLift, glyphs[k].c_str(), v.black, style);
    }
  }
}

void mapPoints(const Pen& p, const Pt* pts, const int n, int* xs, int* ys) {
  for (int i = 0; i < n; ++i) {
    xs[i] = p.x(pts[i].x);
    ys[i] = p.y(pts[i].y);
  }
}

void polySolid(const Pen& p, const Pt* pts, const int n, const bool ink) {
  int xs[48];
  int ys[48];
  mapPoints(p, pts, n, xs, ys);
  p.r.fillPolygon(xs, ys, n, ink);
}

// Scanline fill of a polygon with a one-bit tone.
void polyTint(const Pen& p, const Pt* pts, const int n, const int percent) {
  int xs[48];
  int ys[48];
  mapPoints(p, pts, n, xs, ys);
  int top = ys[0];
  int bottom = ys[0];
  for (int i = 1; i < n; ++i) {
    top = std::min(top, ys[i]);
    bottom = std::max(bottom, ys[i]);
  }
  int nodes[48];
  for (int sy = top; sy <= bottom; ++sy) {
    int count = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
      if ((ys[i] < sy && ys[j] >= sy) || (ys[j] < sy && ys[i] >= sy)) {
        const int dy = ys[j] - ys[i];
        if (dy != 0) nodes[count++] = xs[i] + (sy - ys[i]) * (xs[j] - xs[i]) / dy;
      }
    }
    std::sort(nodes, nodes + count);
    for (int i = 0; i + 1 < count; i += 2) {
      if (nodes[i + 1] >= nodes[i]) toneRow(p, nodes[i], nodes[i + 1], sy, percent);
    }
  }
}

void polyStroke(const Pen& p, const Pt* pts, const int n, const float widthUnits) {
  for (int i = 0; i < n; ++i) {
    const Pt& a = pts[i];
    const Pt& b = pts[(i + 1) % n];
    p.r.drawLine(p.x(a.x), p.y(a.y), p.x(b.x), p.y(b.y), p.lw(widthUnits), true);
  }
}

void appendQuad(Pt* pts, int& n, const float x0, const float y0, const float cx, const float cy, const float x1,
                const float y1) {
  for (int i = 1; i <= 8 && n < 40; ++i) {
    const float t = static_cast<float>(i) / 8.0f;
    const float m = 1.0f - t;
    pts[n++] = {m * m * x0 + 2 * m * t * cx + t * t * x1, m * m * y0 + 2 * m * t * cy + t * t * y1};
  }
}

void appendCubic(Pt* pts, int& n, const float x0, const float y0, const float c1x, const float c1y, const float c2x,
                 const float c2y, const float x1, const float y1) {
  for (int i = 1; i <= 8 && n < 40; ++i) {
    const float t = static_cast<float>(i) / 8.0f;
    const float m = 1.0f - t;
    pts[n++] = {m * m * m * x0 + 3 * m * m * t * c1x + 3 * m * t * t * c2x + t * t * t * x1,
                m * m * m * y0 + 3 * m * m * t * c1y + 3 * m * t * t * c2y + t * t * t * y1};
  }
}

void fillDiscTint(const Pen& p, const float cu, const float cv, const float rUnits, const int percent) {
  const int cx = p.x(cu);
  const int cy = p.y(cv);
  const int rx = static_cast<int>(std::lround(rUnits * p.ux));
  const int ry = static_cast<int>(std::lround(rUnits * p.vy));
  for (int dy = -ry; dy <= ry; ++dy) {
    const float k = static_cast<float>(dy) / static_cast<float>(ry);
    const int half = static_cast<int>(std::lround(rx * std::sqrt(std::max(0.0f, 1.0f - k * k))));
    if (half <= 0) continue;
    toneRow(p, cx - half, cx + half, cy + dy, percent);
  }
}

void discRing(const Pen& p, const float cu, const float cv, const float rUnits, const float widthUnits,
              const bool black) {
  const int r = static_cast<int>(std::lround(rUnits * p.ux));
  if (r <= 0) return;
  const int cx = p.x(cu);
  const int cy = p.y(cv);
  const int lw = p.lw(widthUnits);
  p.r.drawArc(r, cx, cy, -1, -1, lw, black);
  p.r.drawArc(r, cx, cy, 1, -1, lw, black);
  p.r.drawArc(r, cx, cy, -1, 1, lw, black);
  p.r.drawArc(r, cx, cy, 1, 1, lw, black);
}

void drawLighthouse(const Pen& p, const std::string& title, const std::string& author) {
  p.r.drawRect(p.x(6), p.y(6), p.x(94) - p.x(6), p.y(134) - p.y(6), p.lw(0.9), true);

  Pt far[40];
  int n = 0;
  far[n++] = {6, 94};
  appendQuad(far, n, 6, 94, 28, 86, 50, 94);
  appendQuad(far, n, 50, 94, 72, 102, 94, 94);
  far[n++] = {94, 134};
  far[n++] = {6, 134};
  polyTint(p, far, n, 14);

  Pt near[40];
  n = 0;
  near[n++] = {6, 108};
  appendQuad(near, n, 6, 108, 30, 100, 54, 108);
  appendQuad(near, n, 54, 108, 78, 116, 94, 108);
  near[n++] = {94, 134};
  near[n++] = {6, 134};
  polyTint(p, near, n, 80);

  const Pt tower[4] = {{44, 106}, {47, 58}, {53, 58}, {56, 106}};
  polySolid(p, tower, 4, false);
  polyStroke(p, tower, 4, 1.35f);
  p.r.fillRect(p.x(45.5f), p.y(52), p.x(54.5f) - p.x(45.5f), p.y(58) - p.y(52), true);
  const Pt roof[3] = {{44, 52}, {50, 45}, {56, 52}};
  polySolid(p, roof, 3, true);
  const Pt beam[3] = {{55, 55}, {94, 42}, {94, 64}};
  polyTint(p, beam, 3, 11);
  fillDiscTint(p, 26, 31, 7.5f, 18);

  drawTitle(p, {HAlign::Center, 16, 68, 10.2f, 19.5f, 12.8f, -1.0f, true}, title);
  drawAuthorText(p, {HAlign::Center, 12, 76, 127, false}, author);
}

void drawMountain(const Pen& p, const std::string& title, const std::string& author) {
  p.r.drawRect(p.x(7), p.y(7), p.x(93) - p.x(7), p.y(133) - p.y(7), p.lw(0.9), true);
  fillDiscTint(p, 72, 34, 10.5f, 85);

  const Pt far[7] = {{7, 104}, {34, 62}, {58, 92}, {76, 70}, {93, 104}, {93, 133}, {7, 133}};
  polyTint(p, far, 7, 22);
  const Pt near[7] = {{7, 116}, {28, 84}, {52, 108}, {74, 88}, {93, 116}, {93, 133}, {7, 133}};
  polyTint(p, near, 7, 72);

  p.r.fillRect(p.x(16), p.y(18), p.x(36) - p.x(16), p.y(76) - p.y(18), false);
  p.r.drawRect(p.x(16), p.y(18), p.x(36) - p.x(16), p.y(76) - p.y(18), p.lw(1.0f), true);
  drawVerticalTitle(p, {16.6f, 20, 18.8f, 54, 8.8f, 10.8f, 1.2f, 2, true, true}, title);
  drawAuthorText(p, {HAlign::Center, 10, 80, 127, false}, author);
}

void drawEditorial(const Pen& p, const std::string& title, const std::string& author) {
  p.r.fillRect(p.area.x, p.area.y, p.area.width, p.area.height, true);
  p.r.drawRect(p.x(8), p.y(8), p.x(92) - p.x(8), p.y(132) - p.y(8), p.lw(0.8f), false);
  p.r.drawLine(p.x(16), p.y(62), p.x(84), p.y(62), p.lw(0.8f), false);
  discRing(p, 50, 96, 18, 1.2f, false);
  const int cx = p.x(50);
  const int cy = p.y(96);
  const int r = static_cast<int>(std::lround(9.5f * p.ux));
  for (int dy = -r; dy <= r; ++dy) {
    for (int dx = -r; dx <= r; ++dx) {
      if (dx * dx + dy * dy > r * r) continue;
      if (((cx + dx) + 2 * (cy + dy)) % 5 == 0) p.r.fillRect(cx + dx, cy + dy, 1, 1, false);
    }
  }
  const int lines = drawTitle(p, {HAlign::Center, 14, 72, 10.8f, 29, 13, -1.0f, false}, title);
  drawAuthorText(p, {HAlign::Center, 8, 84, lines > 1 ? 55.0f : 51.0f, false}, "EDITION · 2026");
  drawAuthorText(p, {HAlign::Center, 12, 76, 127, false}, author);
}

void drawBotanical(const Pen& p, const std::string& title, const std::string& author) {
  p.r.drawRect(p.x(6), p.y(6), p.x(94) - p.x(6), p.y(134) - p.y(6), p.lw(0.9), true);
  p.r.drawLine(p.x(50), p.y(116), p.x(50), p.y(48), p.lw(1.4f), true);

  Pt left[24];
  int n = 0;
  left[n++] = {50, 92};
  appendCubic(left, n, 50, 92, 34, 86, 30, 74, 36, 68);
  appendCubic(left, n, 36, 68, 44, 68, 49, 78, 50, 92);
  polyTint(p, left, n, 24);
  polyStroke(p, left, n, 0.9f);

  Pt right[24];
  n = 0;
  right[n++] = {50, 78};
  appendCubic(right, n, 50, 78, 66, 72, 70, 60, 64, 54);
  appendCubic(right, n, 64, 54, 56, 54, 51, 64, 50, 78);
  polyTint(p, right, n, 74);

  const int lines = drawTitle(p, {HAlign::Center, 14, 72, 10, 22, 11.8f, -1.0f, true}, title);
  const float sepY = lines > 1 ? 42.5f : 32.0f;
  p.r.drawLine(p.x(26), p.y(sepY), p.x(74), p.y(sepY), p.lw(0.8f), true);
  drawAuthorText(p, {HAlign::Center, 12, 76, 127, true}, author);
}

void drawArch(const Pen& p, const std::string& title, const std::string& author) {
  // M16 126 V52 A34 34 0 0 1 84 52 V126 Z, fill 10 %, stroke 1.2.
  const int cx = p.x(50);
  const int xL = p.x(16);
  const int xR = p.x(84);
  const int shoulder = p.y(52);
  const int bottom = p.y(126);
  const int rOut = static_cast<int>(std::lround(34.0f * p.ux));
  for (int y = p.y(18); y <= bottom; ++y) {
    int x0 = xL;
    int x1 = xR;
    if (y < shoulder) {
      const double dy = static_cast<double>(shoulder - y);
      const int hw = static_cast<int>(std::lround(std::sqrt(std::max(0.0, 1.0 * rOut * rOut - dy * dy))));
      if (hw <= 0) continue;
      x0 = std::max(xL, cx - hw);
      x1 = std::min(xR, cx + hw);
    }
    toneRow(p, x0, x1, y, 10);
  }
  const int lw = p.lw(1.2f);
  p.r.drawLine(xL, shoulder, xL, bottom, lw, true);
  p.r.drawLine(xR, shoulder, xR, bottom, lw, true);
  p.r.drawArc(rOut, cx, shoulder, -1, -1, lw, true);
  p.r.drawArc(rOut, cx, shoulder, 1, -1, lw, true);

  // M26 126 V56 A24 24 0 0 1 74 56 V126 — dashed 2 2, stroke 0.85.
  const int dash = std::max(2, static_cast<int>(std::lround(2.0f * p.ux)));
  for (int y = bottom; y > p.y(56); y -= 1) {
    if (((bottom - y) / dash) % 2 == 0) {
      p.r.fillRect(p.x(26), y, p.lw(0.85f), 1, true);
      p.r.fillRect(p.x(74), y, p.lw(0.85f), 1, true);
    }
  }
  const int rIn = static_cast<int>(std::lround(24.0f * p.ux));
  const int arcCy = p.y(56);
  for (int deg = 180; deg < 360; deg += 2) {
    if (((deg - 180) / dash) % 2 != 0) continue;
    const double a0 = static_cast<double>(deg) * 3.141592653589793 / 180.0;
    const double a1 = static_cast<double>(deg + 2) * 3.141592653589793 / 180.0;
    p.r.drawLine(cx + static_cast<int>(std::lround(std::cos(a0) * rIn)),
                 arcCy + static_cast<int>(std::lround(std::sin(a0) * rIn)),
                 cx + static_cast<int>(std::lround(std::cos(a1) * rIn)),
                 arcCy + static_cast<int>(std::lround(std::sin(a1) * rIn)), p.lw(0.85f), true);
  }

  drawTitle(p, {HAlign::Center, 26, 48, 10.2f, 58, 12.4f, 64, true}, title);
  drawAuthorText(p, {HAlign::Center, 26, 48, 113, true}, author);
}

void drawStripe(const Pen& p, const std::string& title, const std::string& author) {
  p.r.fillRect(p.area.x, p.area.y, p.area.width, p.y(44) - p.area.y, true);
  drawTitle(p, {HAlign::Left, 12, 76, 10.2f, 19.5f, 12.4f, 27.5f, false}, title);
  p.r.drawLine(p.x(12), p.y(58), p.x(88), p.y(58), p.lw(1.4f), true);
  p.r.drawLine(p.x(12), p.y(64), p.x(62), p.y(64), p.lw(0.85f), true);
  p.r.drawRect(p.x(12), p.y(76), p.x(88) - p.x(12), p.y(112) - p.y(76), p.lw(1.0f), true);
  const Pt ridge[6] = {{12, 112}, {34, 86}, {56, 102}, {72, 82}, {88, 112}, {12, 112}};
  polyTint(p, ridge, 6, 22);
  drawAuthorText(p, {HAlign::Right, 12, 76, 129, true}, author);
}

void drawWaves(const Pen& p, const std::string& title, const std::string& author) {
  p.r.drawRect(p.x(6), p.y(6), p.x(94) - p.x(6), p.y(134) - p.y(6), p.lw(0.9f), true);
  drawTitle(p, {HAlign::Left, 12, 76, 10.4f, 19.5f, 12.4f, -1.0f, true}, title);
  drawAuthorText(p, {HAlign::Right, 12, 76, 76, true}, author);

  // Three stacked swells at falling densities: solid, 67 %, 50 %.
  for (int line = 0; line < 3; ++line) {
    const float baseV = 96.0f + static_cast<float>(line) * 12.0f;
    int prevX = p.x(8);
    int prevY = p.y(baseV);
    for (int xu = 8; xu <= 92; xu += 2) {
      const float yy = baseV + 3.5f * std::sin(static_cast<float>(xu - 8) * 0.22f);
      const int nx = p.x(xu);
      const int ny = p.y(yy);
      const int tick = (xu - 8) / 2;
      const bool ink = line == 0 || (line == 1 ? tick % 3 != 2 : tick % 2 == 0);
      if (ink) p.r.drawLine(prevX, prevY, nx, ny, p.lw(line == 0 ? 1.1f : 0.9f), true);
      prevX = nx;
      prevY = ny;
    }
  }
  for (int y = p.y(128); y <= p.y(134); ++y) toneRow(p, p.x(8), p.x(92), y, 12);
}

void drawRings(const Pen& p, const std::string& title, const std::string& author) {
  p.r.drawRect(p.x(6), p.y(6), p.x(94) - p.x(6), p.y(134) - p.y(6), p.lw(0.9f), true);
  const int cx = p.x(72);
  const int cy = p.y(40);
  discRing(p, 72, 40, 30, 1.2f, true);
  const int rDash = static_cast<int>(std::lround(22.0f * p.ux));
  for (int deg = 0; deg < 360; deg += 4) {
    if ((deg / 4) % 2 != 0) continue;
    const double a0 = static_cast<double>(deg) * 3.141592653589793 / 180.0;
    const double a1 = static_cast<double>(deg + 4) * 3.141592653589793 / 180.0;
    p.r.drawLine(cx + static_cast<int>(std::lround(std::cos(a0) * rDash)),
                 cy + static_cast<int>(std::lround(std::sin(a0) * rDash)),
                 cx + static_cast<int>(std::lround(std::cos(a1) * rDash)),
                 cy + static_cast<int>(std::lround(std::sin(a1) * rDash)), p.lw(0.9f), true);
  }
  fillDiscTint(p, 72, 40, 14, 12);
  fillDiscTint(p, 72, 40, 4, 89);

  drawTitle(p, {HAlign::Left, 12, 76, 10.4f, 84, 12.4f, -1.0f, true}, title);
  drawAuthorText(p, {HAlign::Right, 12, 76, 131, true}, author);
}

void drawGrid(const Pen& p, const std::string& title, const std::string& author) {
  p.r.drawRect(p.x(6), p.y(6), p.x(94) - p.x(6), p.y(134) - p.y(6), p.lw(0.9f), true);
  // Graph paper: dotted verticals and horizontals at ~20 % each.
  for (int xu = 10; xu <= 90; xu += 6) {
    for (int y = p.y(8); y <= p.y(64); y += 5) p.r.fillRect(p.x(xu), y, 1, 1, true);
  }
  for (int yu = 10; yu <= 64; yu += 6) {
    for (int x = p.x(8); x <= p.x(92); x += 5) p.r.fillRect(x, p.y(yu), 1, 1, true);
  }
  drawTitle(p, {HAlign::Right, 12, 76, 10.4f, 81, 12.4f, -1.0f, true}, title);
  drawAuthorText(p, {HAlign::Left, 12, 76, 131, true}, author);
}

void drawDiagonal(const Pen& p, const std::string& title, const std::string& author) {
  p.r.drawRect(p.x(6), p.y(6), p.x(94) - p.x(6), p.y(134) - p.y(6), p.lw(0.9f), true);
  const Pt wedge[3] = {{8, 132}, {92, 54}, {92, 132}};
  polyTint(p, wedge, 3, 10);
  p.r.drawLine(p.x(8), p.y(132), p.x(92), p.y(54), p.lw(1.3f), true);
  for (int i = 0; i < 5; ++i) {
    const float xu = 66.0f + static_cast<float>(i) * 6.0f;
    p.r.drawLine(p.x(xu), p.y(126), p.x(xu), p.y(132), p.lw(0.9f), true);
  }
  drawVerticalTitle(p, {14, 13, 24, 74, 9.8f, 12.2f, 1.4f, 2, true, true}, title);
  drawAuthorText(p, {HAlign::Right, 12, 76, 122, true}, author);
}

}  // namespace

Style styleFor(const std::string& key, const std::string& title) {
  static constexpr Style kShort[] = {Style::Mountain, Style::Editorial, Style::Grid, Style::Botanical};
  static constexpr Style kMedium[] = {Style::Lighthouse, Style::Botanical, Style::Arch,
                                      Style::Stripe,   Style::Rings,     Style::Grid};
  static constexpr Style kLong[] = {Style::Lighthouse, Style::Waves, Style::Diagonal,
                                    Style::Arch,       Style::Rings};
  const size_t n = countGlyphs(title);
  const Style* set = n <= 5 ? kShort : (n <= 12 ? kMedium : kLong);
  const int count = n <= 5 ? 4 : (n <= 12 ? 6 : 5);
  uint32_t h = 2166136261u;
  for (const char c : key) {
    h ^= static_cast<uint8_t>(c);
    h *= 16777619u;
  }
  return set[h % static_cast<uint32_t>(count)];
}

void drawFrame(const GfxRenderer& renderer, const Rect& b) {
  if (b.width < 12 || b.height < 16) return;
  const int right = b.x + b.width - 1;
  const int bottom = b.y + b.height - 1;
  // .book-cover-frame: border-radius 3px 5px 5px 3px at 684/372 ≈ 6/9 px.
  constexpr int rTL = 6;
  constexpr int rTR = 9;
  constexpr int rBR = 9;
  constexpr int rBL = 6;
  constexpr int kStroke = 2;

  // The 1 px (≈2 device px) ink border. Bands rather than drawLine: the wide
  // line primitive steps vertical runs downward instead of widening them, so
  // the left and right edges came out half as thick as the top.
  renderer.fillRect(b.x + rTL, b.y, right - rTR - (b.x + rTL) + 1, kStroke, true);
  renderer.fillRect(b.x + rBL, bottom - kStroke + 1, right - rBR - (b.x + rBL) + 1, kStroke, true);
  renderer.fillRect(b.x, b.y + rTL, kStroke, bottom - rBL - (b.y + rTL) + 1, true);
  renderer.fillRect(right - kStroke + 1, b.y + rTR, kStroke, bottom - rBR - (b.y + rTR) + 1, true);
  renderer.drawArc(rTL, b.x + rTL, b.y + rTL, -1, -1, kStroke, true);
  renderer.drawArc(rTR, right - rTR, b.y + rTR, 1, -1, kStroke, true);
  renderer.drawArc(rBR, right - rBR, bottom - rBR, 1, 1, kStroke, true);
  renderer.drawArc(rBL, b.x + rBL, bottom - rBL, -1, 1, kStroke, true);

  // box-shadow 2px 0 paper + 3px 0 ink .65 / 0 2px paper + 0 3px ink .45: the
  // mock's detached edge runs a few px outside the frame and follows its
  // contour around the corners -- the right edge wraps the top-right corner up
  // to the top line, the bottom edge wraps the bottom-left corner out to the
  // left line, and both turn the bottom-right corner.
  //
  // The mock's shadow is the border box translated, but a translated circle is
  // NOT concentric with the frame's corner: the gap pinches toward the
  // diagonal. Drawing the shadow as the outset annulus of the frame silhouette
  // (same corner centres, radius r + 3.5..r + 5.5) keeps the spacing constant
  // along the whole arc; per-pixel coverage then anti-aliases the arcs on the
  // 16-level canvas so the outer curve is as smooth as the border's.
  constexpr float kShadowIn = 3.5f;
  constexpr float kShadowOut = 5.5f;
  // 4-bit ink levels: .65 ink over paper ≈ level 6 (lum 98), .45 ≈ level 7
  // (lum 119, one step lighter and still below the 1-bit mirror's ink cut).
  constexpr int kShadowRightLevel = 6;
  constexpr int kShadowBottomLevel = 7;
  const bool grayPass = renderer.isGrayscale16Active();
  const auto diskCov = [](const int px, const int py, const int cx, const int cy, const float r) {
    const float dx = static_cast<float>(px - cx);
    const float dy = static_cast<float>(py - cy);
    const float c = r + 0.5f - std::sqrt(dx * dx + dy * dy);
    return c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
  };
  // Coverage of the frame silhouette expanded outward by `d` px.
  const auto silhouetteCov = [&](const int px, const int py, const float d) {
    if (px < static_cast<float>(b.x) - d || px > static_cast<float>(right) + d ||
        py < static_cast<float>(b.y) - d || py > static_cast<float>(bottom) + d) {
      return 0.0f;
    }
    if (px < b.x + rTL && py < b.y + rTL) return diskCov(px, py, b.x + rTL, b.y + rTL, rTL + d);
    if (px > right - rTR && py < b.y + rTR) return diskCov(px, py, right - rTR, b.y + rTR, rTR + d);
    if (px < b.x + rBL && py > bottom - rBL) return diskCov(px, py, b.x + rBL, bottom - rBL, rBL + d);
    if (px > right - rBR && py > bottom - rBR) return diskCov(px, py, right - rBR, bottom - rBR, rBR + d);
    return 1.0f;
  };
  const auto bandCov = [&](const int px, const int py) {
    // Clipped at the frame's top and left lines: the shadow only exists on the
    // right and bottom sides.
    if (py < b.y || px < b.x) return 0.0f;
    const float c = silhouetteCov(px, py, kShadowOut) - silhouetteCov(px, py, kShadowIn);
    return c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
  };
  // Right/dark takes the whole right side and its two corners (the mock lists
  // the right shadow above the bottom one); the rest is the bottom/light line.
  const auto rightSide = [&](const int px, const int py) {
    if (px > right - rBR && py > bottom - rBR) return true;
    if (px > right - rTR && py < b.y + rTR) return true;
    return px > right;
  };
  const auto plotShadow = [&](const int px, const int py) {
    const float cov = bandCov(px, py);
    if (cov <= 0.0f) return;
    const bool right = rightSide(px, py);
    if (grayPass) {
      const int level = right ? kShadowRightLevel : kShadowBottomLevel;
      int lv = static_cast<int>(15.0f + static_cast<float>(level - 15) * cov + 0.5f);
      lv = lv < 0 ? 0 : (lv > 15 ? 15 : lv);
      renderer.drawGrayscale16Pixel(px, py, static_cast<uint8_t>(lv * 17));
    } else if (cov >= 0.5f) {
      if (right ? (((px + py) & 1) == 0) : ((px & 1) == 0 && (py & 1) == 0)) {
        renderer.drawPixel(px, py, true);
      }
    }
  };

  const int shadowReach = static_cast<int>(kShadowOut) + 2;
  for (int py = bottom - rBL - 1; py <= bottom + shadowReach; ++py) {
    for (int px = b.x; px <= right + shadowReach; ++px) {
      if (!rightSide(px, py)) plotShadow(px, py);
    }
  }
  for (int py = b.y; py <= bottom + shadowReach; ++py) {
    for (int px = right - rTR - 1; px <= right + shadowReach; ++px) {
      if (rightSide(px, py)) plotShadow(px, py);
    }
  }

  // ::before spine crease: 1 px at 5 css (9 px) in from the left, 18 % ink.
  for (int y = b.y + 2; y < bottom - 2; y += 5) renderer.fillRect(b.x + 9, y, 1, 1, true);
}

void drawArt(const GfxRenderer& renderer, const Rect& bounds, const std::string& title,
             const std::string& author, const Style style) {
  if (bounds.width < 46 || bounds.height < 64) return;
  const Rect area{bounds.x + 2, bounds.y + 2, bounds.width - 4, bounds.height - 4};
  renderer.fillRect(area.x, area.y, area.width, area.height, false);
  // Art stays inside the cover interior: several motifs (Rings' outer disc
  // reaches u=102) draw past the 100x140 viewBox, which the mock's SVG clip
  // hides before the paper frame and shadow are painted.
  const GfxRenderer::ClipScope clip(renderer, area.x, area.y, area.width, area.height);
  const Pen pen{renderer, area, static_cast<float>(area.width) / 100.0f,
                static_cast<float>(area.height) / 140.0f};
  switch (style) {
    case Style::Lighthouse: drawLighthouse(pen, title, author); break;
    case Style::Mountain: drawMountain(pen, title, author); break;
    case Style::Editorial: drawEditorial(pen, title, author); break;
    case Style::Botanical: drawBotanical(pen, title, author); break;
    case Style::Arch: drawArch(pen, title, author); break;
    case Style::Stripe: drawStripe(pen, title, author); break;
    case Style::Waves: drawWaves(pen, title, author); break;
    case Style::Rings: drawRings(pen, title, author); break;
    case Style::Grid: drawGrid(pen, title, author); break;
    case Style::Diagonal: drawDiagonal(pen, title, author); break;
  }
}

}  // namespace papercover
