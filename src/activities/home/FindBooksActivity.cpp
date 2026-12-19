#include "FindBooksActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <WeReadStore.h>

#include <algorithm>

#include "MappedInputManager.h"
#include "activities/ActivityManager.h"
#include "components/UITheme.h"
#include "components/icons/inx_apps.h"
#include "fontIds.h"
#ifdef BOARD_HAS_PSRAM
#include "booksource/BookSource.h"
#endif
#ifdef ENABLE_CHINESE_VERSION
#include "activities/apps/weread/WeReadActivity.h"
#endif

namespace {

enum class Source : int {
  Jjwxc = 0,
  WeRead = 1,
  Local = 2,
  Opds = 3,
};

struct Entry {
  Source id;
  StrId title;
  StrId detail;
};

constexpr Entry kEntries[] = {
#ifdef ENABLE_CHINESE_VERSION
#ifdef BOARD_HAS_PSRAM
    {Source::Jjwxc, StrId::STR_JJWXC_TITLE, StrId::STR_JJWXC_LOGIN_HINT},
#endif
    {Source::WeRead, StrId::STR_WEREAD_TITLE, StrId::STR_WEREAD_SCAN_LOGIN},
#endif
    {Source::Local, StrId::STR_SOURCE_LOCAL, StrId::STR_FIND_LOCAL_DESC},
    {Source::Opds, StrId::STR_OPDS_BROWSER, StrId::STR_FIND_OTHER_DESC},
};

constexpr int kEntryCount = static_cast<int>(sizeof(kEntries) / sizeof(kEntries[0]));

// 03's geometry at 684 px: 32 px page margins, an arrival card with the
// design's dotted header, hairline and two outline buttons, then one outlined
// card whose source rows are separated by hairlines.
constexpr int16_t kSidePad = 32;
constexpr int16_t kTopMargin = 16;
constexpr int16_t kCardGap = 16;
constexpr int16_t kPillHeight = UiHighDpiProfile::enabled ? 56 : 40;
constexpr int16_t kPillPadX = UiHighDpiProfile::enabled ? 22 : 16;
constexpr int16_t kPillGap = 12;
constexpr int16_t kPadY = UiHighDpiProfile::enabled ? 18 : 12;
constexpr int16_t kPadX = UiHighDpiProfile::enabled ? 20 : 14;
constexpr int16_t kDot = UiHighDpiProfile::enabled ? 12 : 8;  // design's 1.5 = 6 px dot

// Capsule button: the design's .btn-ink-outline (paper fill, 1.25 px stroke)
// and .btn-ink-primary (ink fill, paper label).
void drawPill(const GfxRenderer& renderer, const Rect& rect, const char* label, const bool filled) {
  if (filled) {
    renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, rect.height / 2, Color::Black);
  } else {
    renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, rect.height / 2, Color::White);
    renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, 2, rect.height / 2, true);
  }
  const int font = UI_10_FONT_ID;
  const int textW = renderer.getTextWidth(font, label, filled ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
  renderer.drawText(font, rect.x + (rect.width - textW) / 2,
                    rect.y + (rect.height - renderer.getLineHeight(font)) / 2, label, !filled,
                    filled ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
}

}  // namespace

int FindBooksActivity::rowCount() const { return 1 + kEntryCount; }

FindBooksActivity::Action FindBooksActivity::primaryFor(const int row) {
  if (row == 0) return Action::Transfer;
  const int index = row - 1;
  if (index < 0 || index >= kEntryCount) return Action::None;
  switch (kEntries[index].id) {
    case Source::Jjwxc:
      // The row is the app's door. Landing straight on the online shelf made
      // the source row skip the app's own menu (发现/搜索/账号), which is what
      // "打开晋江" is expected to show.
      return Action::JjwxcApp;
    case Source::WeRead:
      return Action::WeRead;
    case Source::Local:
      return Action::LocalBrowser;
    case Source::Opds:
      return Action::Opds;
  }
  return Action::None;
}

void FindBooksActivity::refreshSourceState() {
  jjwxcSession_ = false;
  wereadSession_ = false;
#ifdef BOARD_HAS_PSRAM
  jjwxcSession_ = booksource::sessionPresent();
#endif
#ifdef ENABLE_CHINESE_VERSION
  // Local evidence only: a readable session file. Whether the server still
  // accepts it is the app's answer to give, which is why the card never says
  // "已登录".
  WeReadStore::Session session;
  wereadSession_ = WeReadStore::loadSession(session) && session.valid();
#endif
}

void FindBooksActivity::onEnter() {
  Activity::onEnter();
  selected_ = 0;
  refreshSourceState();
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  signInReminder_.maybeShow(renderer, mappedInput);
#endif
  requestUpdate();
}

void FindBooksActivity::onExit() {
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  signInReminder_.dismiss();
#endif
  Activity::onExit();
}

StrId FindBooksActivity::labelFor(const Action action) const {
  switch (action) {
    case Action::Transfer:
      return StrId::STR_OPEN;
    case Action::Hotspot:
      return StrId::STR_CREATE_HOTSPOT;
    case Action::UsbDrive:
      return StrId::STR_USB_DRIVE;
    case Action::JjwxcApp:
      // The pill is the app itself; the app menu owns shelf/search/…
      return StrId::STR_OPEN;
    case Action::WeRead:
      return StrId::STR_LIBRARY;
    case Action::LocalBrowser:
      return StrId::STR_BROWSE_FILES;
    case Action::Opds:
      return StrId::STR_OPDS_SERVERS;
    default:
      return StrId::STR_OPEN;
  }
}

void FindBooksActivity::openJjwxc(const Action action) {
  (void)action;
#ifdef ENABLE_CHINESE_VERSION
#ifdef BOARD_HAS_PSRAM
  booksource::ISource* source = booksource::active();
  if (source == nullptr) return;
  // 0xFF clears a pending shortcut so the app opens on its own menu, which owns
  // shelf / discovery / search / account.
  source->requestShortcut(0xFF);
  auto activity = source->newAppActivity(renderer, mappedInput);
  if (!activity) return;
  // Push, not replace: Back in the app must return to Find (the row the user
  // came from). replaceActivityWith dropped Find, so its root Back fell through
  // to the app grid.
  activityManager.pushActivity(std::move(activity));
#endif
#endif
}

void FindBooksActivity::openAction(const Action action) {
  switch (action) {
    case Action::Transfer:
      activityManager.goToFileTransfer();
      return;
    case Action::Hotspot:
      activityManager.goToTransferHotspot();
      return;
    case Action::UsbDrive:
      activityManager.goToUsbDrive();
      return;
    case Action::JjwxcApp:
      openJjwxc(action);
      return;
    case Action::LocalBrowser:
      activityManager.goToFileBrowser();
      return;
    case Action::Opds:
      activityManager.goToBrowser();
      return;
    case Action::None:
      return;
  }
}

void FindBooksActivity::debugMoveRing(const int delta) {
  if (delta == 0) return;
  selected_ = std::min(rowCount() - 1, std::max(0, selected_ + delta));
  requestUpdate();
}

void FindBooksActivity::loop() {
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  if (signInReminder_.handleInput(mappedInput, [this] { requestUpdate(); })) return;
#endif
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    activityManager.goHome();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Up)) {
    selected_ = std::max(0, selected_ - 1);
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    selected_ = std::min(rowCount() - 1, selected_ + 1);
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    openAction(primaryFor(selected_));
    return;
  }

  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    // Pills first: they sit inside a card, and a tap inside one must not fall
    // through to the card's own destination.
    for (int row = 0; row < rowCount(); row++) {
      for (int slot = 0; slot < kMaxPills; slot++) {
        const Rect& pill = pillRects_[row][slot];
        if (pill.width > 0 && x >= pill.x && x < pill.x + pill.width && y >= pill.y &&
            y < pill.y + pill.height) {
          selected_ = row;
          openAction(pillActions_[row][slot]);
          return;
        }
      }
    }
    for (int row = 0; row < rowCount(); row++) {
      const Rect& rect = rowRects_[row];
      if (rect.width > 0 && x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height) {
        selected_ = row;
        openAction(rowActions_[row]);
        return;
      }
    }
  }
}

void FindBooksActivity::render(RenderLock&&) {
  // 16-level canvas, same rule as Home and the shelf (see MyActivity::render).
  const bool gray = renderer.beginGrayscale16();
  if (!gray) renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  drawPageHeader(Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight}, tr(STR_FIND_BOOKS));

  for (int i = 0; i < kMaxRows; i++) {
    rowRects_[i] = Rect{};
    for (int slot = 0; slot < kMaxPills; slot++) {
      pillRects_[i][slot] = Rect{};
      pillActions_[i][slot] = Action::None;
    }
    rowActions_[i] = Action::None;
  }

  const Rect content = pageContentRect();
  const int left = content.x + kSidePad;
  const int width = std::max(1, content.width - 2 * kSidePad);
  const bool cpy = UITheme::getInstance().usesCpyLayout();
  const int radius = cpy ? 22 : 16;

  constexpr int titleFont = UI_12_FONT_ID;
  constexpr int detailFont = UI_10_FONT_ID;
  const int titleLine = renderer.getLineHeight(titleFont);
  const int detailLine = renderer.getLineHeight(detailFont);
  const int textBlock = titleLine + 3 + detailLine;
  const int noteLine = renderer.getLineHeight(SMALL_FONT_ID);

  // Vertical plan. The design is one outlined arrival card (status header,
  // hairline, two outline buttons) and one outlined card of divided source
  // rows. Above 100% the UI font grows while the band shrinks, so the
  // flexible insets give way first; a pill and the type block never shrink.
  int padY = kPadY;
  int gap = kCardGap;
  int rowH = 0;
  int arrivalH = 0;
  const int headerRowH = std::max<int>(kPillHeight, textBlock);
  const int band = content.height - 2 * kTopMargin - noteLine - 12;
  auto measure = [&] {
    rowH = std::max<int>(kPillHeight + 2 * padY, textBlock + 2 * padY);
    arrivalH = headerRowH + kPillHeight + 4 * padY;
  };
  measure();
  while (arrivalH + gap + kEntryCount * rowH > band && (padY > 8 || gap > 8)) {
    if (padY > 8) --padY;
    if (padY == 8 && gap > 8) gap = std::max(8, gap - 2);
    measure();
  }

  // ---- Arrival card: the LAN web transfer -------------------------------
  const Rect arrival{left, content.y + kTopMargin, width, arrivalH};
  renderer.fillRoundedRect(arrival.x, arrival.y, arrival.width, arrival.height, radius, Color::White);
  renderer.drawRoundedRect(arrival.x, arrival.y, arrival.width, arrival.height, 2, radius, true);
  if (selected_ == 0) renderer.drawRoundedRect(arrival.x - 2, arrival.y - 2, arrival.width + 4, arrival.height + 4, 2, radius + 2, true);
  {
    const char* title = tr(STR_WEB_TRANSFER);
    const char* detail = tr(STR_WEB_TRANSFER_DESC);
    const char* openLabel = tr(STR_OPEN);
    const int openW = renderer.getTextWidth(detailFont, openLabel, EpdFontFamily::BOLD) + 2 * kPillPadX;
    const Rect openPill{arrival.x + arrival.width - kPadX - openW,
                        arrival.y + padY + (headerRowH - kPillHeight) / 2, openW, kPillHeight};
    const int dotX = arrival.x + kPadX;
    const int dotY = arrival.y + padY + (titleLine - kDot) / 2;
    renderer.fillRoundedRect(dotX, dotY, kDot, kDot, kDot / 2, Color::Black);
    const int textX = dotX + kDot + 12;
    const int textRight = openPill.x - 12;
    renderer.drawText(titleFont, textX, arrival.y + padY,
                      renderer.truncatedText(titleFont, title, std::max(1, textRight - textX), EpdFontFamily::BOLD).c_str(),
                      true, EpdFontFamily::BOLD);
    renderer.drawText(detailFont, textX, arrival.y + padY + titleLine + 3,
                      renderer.truncatedText(detailFont, detail, std::max(1, textRight - textX)).c_str());
    drawPill(renderer, openPill, openLabel, true);

    // Hairline, then the two transport buttons as one equal pair.
    const int lineY = arrival.y + padY + headerRowH + padY;
    renderer.drawLine(arrival.x + kPadX, lineY, arrival.x + arrival.width - kPadX - 1, lineY, true);
    const int innerW = arrival.width - 2 * kPadX;
    const int btnW = (innerW - kPillGap) / 2;
    const int btnY = lineY + padY;
    const Rect hotspot{arrival.x + kPadX, btnY, btnW, kPillHeight};
    const Rect usb{arrival.x + kPadX + btnW + kPillGap, btnY, btnW, kPillHeight};
    drawPill(renderer, hotspot, tr(STR_CREATE_HOTSPOT), false);
    drawPill(renderer, usb, tr(STR_USB_DRIVE), false);

    rowRects_[0] = arrival;
    rowActions_[0] = Action::Transfer;
    pillRects_[0][0] = openPill;
    pillActions_[0][0] = Action::Transfer;
    pillRects_[0][1] = hotspot;
    pillActions_[0][1] = Action::Hotspot;
    pillRects_[0][2] = usb;
    pillActions_[0][2] = Action::UsbDrive;
  }

  // ---- Sources: one outlined card, divided rows --------------------------
  const Rect list{left, arrival.y + arrivalH + gap, width, kEntryCount * rowH};
  renderer.fillRoundedRect(list.x, list.y, list.width, list.height, radius, Color::White);
  renderer.drawRoundedRect(list.x, list.y, list.width, list.height, 2, radius, true);

  for (int i = 0; i < kEntryCount; i++) {
    const Entry& entry = kEntries[i];
    const int row = i + 1;
    const Rect rect{list.x, static_cast<int16_t>(list.y + i * rowH), list.width, static_cast<int16_t>(rowH)};
    if (i > 0) {
      const int lineY = rect.y;
      renderer.drawLine(list.x + kPadX, lineY, list.x + list.width - kPadX - 1, lineY, true);
    }
    if (selected_ == row) {
      if (cpy) {
        constexpr int kRowRadius = 16;
        const Rect sel{rect.x + 4, rect.y + 3, rect.width - 8, rect.height - 6};
        {
          const GfxRenderer::RoundedClipScope clip(renderer, sel.x, sel.y, sel.width, sel.height, kRowRadius);
          renderer.fillRectDither(sel.x, sel.y, sel.width, sel.height, Color::LightGray);
          renderer.fillRect(sel.x, sel.y + 2, 7, std::max(0, sel.height - 4), true);
        }
        renderer.drawRoundedRect(sel.x, sel.y, sel.width, sel.height, 2, kRowRadius, true);
      } else {
        renderer.drawRoundedRect(rect.x + 2, rect.y + 3, rect.width - 4, rect.height - 6, 2, 8, true);
      }
    }

    const char* title = I18N.get(entry.title);
    const char* status = nullptr;
    bool lampOn = false;
    switch (entry.id) {
      case Source::Jjwxc:
#ifdef BOARD_HAS_PSRAM
        status = jjwxcSession_ ? tr(STR_SESSION_SAVED) : tr(STR_JJWXC_NOT_LOGGED_IN);
        lampOn = jjwxcSession_;
#else
        status = I18N.get(entry.detail);
#endif
        break;
      case Source::WeRead:
#ifdef ENABLE_CHINESE_VERSION
        // The pill already says 书架; the status stays the same signed-in
        // wording the 晋江 row uses.
        status = wereadSession_ ? tr(STR_SESSION_SAVED) : tr(STR_JJWXC_NOT_LOGGED_IN);
        lampOn = wereadSession_;
#else
        status = I18N.get(entry.detail);
#endif
        break;
      case Source::Local:
        // The SD root is always available on this firmware.
        status = I18N.get(entry.detail);
        lampOn = true;
        break;
      default:
        // OPDS is configured by the user; without servers there is no lamp, the
        // design's hollow dot.
        status = I18N.get(entry.detail);
        lampOn = false;
        break;
    }

    const Action primary = primaryFor(row);
    const char* pillLabel = I18N.get(labelFor(primary));
    const int pillW = renderer.getTextWidth(detailFont, pillLabel) + 2 * kPillPadX;
    const Rect pill{rect.x + rect.width - kPadX - pillW, static_cast<int16_t>(rect.y + (rowH - kPillHeight) / 2),
                    static_cast<int16_t>(pillW), kPillHeight};
    const int dotX = rect.x + kPadX;
    const int dotY = rect.y + (rowH - textBlock) / 2 + (titleLine - kDot) / 2;
    if (lampOn) {
      renderer.fillRoundedRect(dotX, dotY, kDot, kDot, kDot / 2, Color::Black);
    } else {
      renderer.fillRoundedRect(dotX, dotY, kDot, kDot, kDot / 2, Color::White);
      renderer.drawRoundedRect(dotX, dotY, kDot, kDot, 2, kDot / 2, true);
    }
    const int textX = dotX + kDot + 12;
    const int textRight = pill.x - 12;
    const int textTop = rect.y + (rowH - textBlock) / 2;
    renderer.drawText(titleFont, textX, textTop,
                      renderer.truncatedText(titleFont, title, std::max(1, textRight - textX), EpdFontFamily::BOLD).c_str(),
                      true, EpdFontFamily::BOLD);
    renderer.drawText(detailFont, textX, textTop + titleLine + 3,
                      renderer.truncatedText(detailFont, status, std::max(1, textRight - textX)).c_str());
    drawPill(renderer, pill, pillLabel, false);

    rowRects_[row] = rect;
    rowActions_[row] = primary;
    pillRects_[row][0] = pill;
    pillActions_[row][0] = primary;
  }

  // The design closes the page with a quiet footnote. Keep it above the dock's
  // 30 px duck overhang and wave or the text gets sliced by the chrome.
  const int noteY = content.y + content.height - 30 - 6 - noteLine;
  const int stackBottom = list.y + list.height;
  if (cpy && noteY > stackBottom + 8) {
    const std::string note =
        renderer.truncatedText(SMALL_FONT_ID, tr(STR_FIND_FOOTNOTE), std::max(1, width));
    renderer.drawText(SMALL_FONT_ID, left, noteY, note.c_str());
  }

  if (gray) {
    renderer.commitGrayscale16(false);
  } else {
    renderer.displayBuffer();
  }
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  if (signInReminder_.processRender(renderer, mappedInput)) return;
#endif
}
