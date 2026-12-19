#include "util/SleepBadge.h"

#include <GfxRenderer.h>

#include <algorithm>

#include "fontIds.h"
#include "util/TextInk.h"

void drawSleepStateBadge(const GfxRenderer& renderer, const char* text, const bool topLeft, const bool bottomLeft,
                         const freeink::Icon* icon) {
  if (text == nullptr || *text == '\0') return;

  constexpr int kPadX = 18;
  constexpr int kPadY = 8;
  constexpr int kMinHeight = 36;
  constexpr int kMargin = 36;
  constexpr int kFont = UI_10_FONT_ID;
  constexpr int kIconSize = 24;
  constexpr int kIconGap = 8;
  const int textWidth = renderer.getTextWidth(kFont, text);
  text_ink::VerticalSpan span{};
  const int textInkHeight = text_ink::measureVerticalSpan(renderer, kFont, text, EpdFontFamily::REGULAR, span)
                                ? span.bottom - span.top
                                : renderer.getFontAscenderSize(kFont);
  const int iconSlot = icon != nullptr ? kIconSize + kIconGap : 0;
  const int width = textWidth + iconSlot + kPadX * 2;
  const int height = std::max(kMinHeight, std::max(textInkHeight, icon != nullptr ? kIconSize : 0) + kPadY * 2);
  const int x = (topLeft || bottomLeft) ? kMargin : renderer.getScreenWidth() - width - kMargin;
  const int y = topLeft ? kMargin : renderer.getScreenHeight() - height - kMargin;

  renderer.fillRoundedRect(x, y, width, height, height / 2, Color::White);
  renderer.drawRoundedRect(x, y, width, height, 1, height / 2, true);
  if (icon != nullptr) {
    const int iconY = y + (height - kIconSize) / 2;
    // Black ink on the white capsule, like the label (fillRect(false) = paper,
    // drawText(black=true) = ink).
    renderer.drawMaskAA(icon->bits, icon->w, icon->h, x + kPadX, iconY, kIconSize, kIconSize, true, true);
  }
  renderer.drawText(kFont, x + kPadX + iconSlot,
                    text_ink::verticallyCenteredY(renderer, kFont, text, y, height), text, true);
}