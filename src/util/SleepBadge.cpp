#include "util/SleepBadge.h"

#include <GfxRenderer.h>

#include "fontIds.h"

void drawSleepStateBadge(const GfxRenderer& renderer, const char* text, const bool topLeft, const bool bottomLeft,
                         const freeink::Icon* icon) {
  if (text == nullptr || *text == '\0') return;

  constexpr int kPadX = 12;
  constexpr int kPadY = 6;
  constexpr int kMargin = 18;
  constexpr int kFont = UI_10_FONT_ID;
  constexpr int kIconSize = 24;
  constexpr int kIconGap = 8;
  const int textWidth = renderer.getTextWidth(kFont, text);
  const int textHeight = renderer.getLineHeight(kFont);
  const int iconSlot = icon != nullptr ? kIconSize + kIconGap : 0;
  const int width = textWidth + iconSlot + kPadX * 2;
  const int height = textHeight + kPadY * 2;
  const int x = (topLeft || bottomLeft) ? kMargin : renderer.getScreenWidth() - width - kMargin;
  const int y = topLeft ? kMargin : renderer.getScreenHeight() - height - kMargin;

  renderer.fillRect(x, y, width, height, false);
  renderer.drawRect(x, y, width, height, 1, true);
  if (icon != nullptr) {
    const int iconY = y + (height - kIconSize) / 2;
    // Black ink on the white capsule, like the label (fillRect(false) = paper,
    // drawText(black=true) = ink).
    renderer.drawMaskAA(icon->bits, icon->w, icon->h, x + kPadX, iconY, kIconSize, kIconSize, true, true);
  }
  renderer.drawText(kFont, x + kPadX + iconSlot, y + kPadY, text, true);
}