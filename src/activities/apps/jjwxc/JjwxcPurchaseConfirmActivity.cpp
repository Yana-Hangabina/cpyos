#include "JjwxcPurchaseConfirmActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace {
constexpr int kSide = 40;
constexpr int kSheetRadius = 24;
constexpr int kGrabberW = 72;
constexpr int kGrabberH = 5;
constexpr int kGrabberTop = 14;
constexpr int kContentTop = 56;
constexpr int kRowH = 52;
constexpr int kBillH = 640;
constexpr int kPasswordH = 868;
constexpr int kPrimaryH = 64;
constexpr int kSecondaryH = 52;
constexpr int kBottomPad = 24;

// Keypad: three 120x96 cells with 12 px gaps. 120 keeps a comfortable target
// without the keys stretching into wide slabs on a 684 px panel; 96 matches the
// platform's minimum touch height, so the grid feels like a phone dialer rather
// than a form.
constexpr int kKeyW = 120;
constexpr int kKeyH = 96;
constexpr int kKeyGap = 12;
constexpr int kKeyRows = 4;
constexpr int kKeyCols = 3;
constexpr int kDotW = 52;
constexpr int kDotH = 60;
constexpr int kDotGap = 12;

int keyGridWidth() { return kKeyCols * kKeyW + (kKeyCols - 1) * kKeyGap; }
int keyGridHeight() { return kKeyRows * kKeyH + (kKeyRows - 1) * kKeyGap; }
}  // namespace

void JjwxcPurchaseConfirmActivity::onEnter() {
  Activity::onEnter();
  backdrop_.reset();
  backdropBytes_ = 0;
  const size_t bytes = renderer.getBufferSize();
  if (bytes > 0) {
    backdrop_ = memory::makePsramByteBufferUninitializedNoThrow(bytes);
    if (backdrop_) {
      backdropBytes_ = renderer.readFramebufferRegion(0, 0, renderer.getScreenWidth(), renderer.getScreenHeight(),
                                                      backdrop_.get(), bytes);
    }
  }
  requestUpdate(true);
}

void JjwxcPurchaseConfirmActivity::onExit() {
  backdrop_.reset();
  backdropBytes_ = 0;
  Activity::onExit();
}

void JjwxcPurchaseConfirmActivity::debugConfirm() {
  if (stage_ == Stage::Bill) {
    setStage(Stage::Password);
    return;
  }
  // Screenshot hook: on the password step each press adds the next digit, so
  // the dots can be photographed; the seventh press submits.
  if (digitCount_ < kPasswordLength) {
    appendDigit(static_cast<uint8_t>(digitCount_ + 1));
    return;
  }
  if (digitCount_ == kPasswordLength) {
    std::string password;
    password.reserve(kPasswordLength);
    for (int i = 0; i < kPasswordLength; ++i) password.push_back(static_cast<char>('0' + digits_[i]));
    ActivityResult result;
    result.isCancelled = false;
    result.data = KeyboardResult{password};
    setResult(std::move(result));
    finish();
  }
}

void JjwxcPurchaseConfirmActivity::setStage(const Stage stage) {
  stage_ = stage;
  digitCount_ = 0;
  std::fill(std::begin(digits_), std::end(digits_), 0);
  confirmRect_ = Rect{};
  cancelRect_ = Rect{};
  for (auto& r : keyRect_) r = Rect{};
  backspaceRect_ = Rect{};
  requestUpdate();
}

void JjwxcPurchaseConfirmActivity::appendDigit(const uint8_t digit) {
  if (digitCount_ >= kPasswordLength) return;
  digits_[digitCount_++] = digit;
  requestUpdate();
}

void JjwxcPurchaseConfirmActivity::backspace() {
  if (digitCount_ > 0) {
    digits_[--digitCount_] = 0;
    requestUpdate();
  }
}

void JjwxcPurchaseConfirmActivity::cancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

void JjwxcPurchaseConfirmActivity::loop() {
  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    const auto hit = [x, y](const Rect& r) {
      return r.width > 0 && x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
    };
    if (hit(cancelRect_)) {
      cancel();
      return;
    }
    if (hit(confirmRect_)) {
      if (stage_ == Stage::Bill) {
        setStage(Stage::Password);
      } else if (digitCount_ == kPasswordLength) {
        std::string password;
        password.reserve(kPasswordLength);
        for (int i = 0; i < kPasswordLength; ++i) password.push_back(static_cast<char>('0' + digits_[i]));
        ActivityResult result;
        result.isCancelled = false;
        result.data = KeyboardResult{password};
        setResult(std::move(result));
        finish();
      }
      return;
    }
    if (stage_ == Stage::Password) {
      if (hit(backspaceRect_)) {
        backspace();
        return;
      }
      for (int d = 0; d <= 9; ++d) {
        if (hit(keyRect_[d])) {
          appendDigit(static_cast<uint8_t>(d));
          return;
        }
      }
    }
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    // Password step: Back goes one step up the drawer instead of throwing the
    // whole purchase away.
    if (stage_ == Stage::Password) {
      setStage(Stage::Bill);
    } else {
      cancel();
    }
  }
}

int JjwxcPurchaseConfirmActivity::sheetHeight() const {
  const int screenH = renderer.getScreenHeight();
  const int wanted = stage_ == Stage::Bill ? kBillH : kPasswordH;
  return std::min(wanted, screenH - 96);
}

Rect JjwxcPurchaseConfirmActivity::sheetRect() const {
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  const int h = sheetHeight();
  return Rect{0, screenH - h, screenW, h};
}

void JjwxcPurchaseConfirmActivity::paintPrimary(const Rect& box, const char* label, const bool enabled) const {
  if (enabled) {
    renderer.fillRoundedRect(box.x, box.y, box.width, box.height, box.height / 2, Color::Black);
    const int w = renderer.getTextWidth(UI_10_FONT_ID, label, EpdFontFamily::BOLD);
    renderer.drawText(UI_10_FONT_ID, box.x + (box.width - w) / 2,
                      box.y + (box.height - renderer.getLineHeight(UI_10_FONT_ID)) / 2, label, false,
                      EpdFontFamily::BOLD);
    return;
  }
  renderer.drawRoundedRect(box.x, box.y, box.width, box.height, 2, box.height / 2, true);
  const int w = renderer.getTextWidth(UI_10_FONT_ID, label);
  renderer.drawText(UI_10_FONT_ID, box.x + (box.width - w) / 2,
                    box.y + (box.height - renderer.getLineHeight(UI_10_FONT_ID)) / 2, label, true);
}

void JjwxcPurchaseConfirmActivity::paintSheet(const Rect& sheet) {
  // One sheet language across the app: white body, 24 px on the free (top)
  // corners, a 2 px rule along that free edge, one grabber pill -- the same
  // chrome the reader panels and the control centre draw (fui::sheet). The
  // earlier side borders made this drawer read as a floating card instead.
  renderer.fillRoundedRect(sheet.x, sheet.y, sheet.width, sheet.height, kSheetRadius, true, true, false, false,
                           Color::White);
  renderer.fillRect(sheet.x, sheet.y, sheet.width, 2, true);
  renderer.fillRoundedRect(sheet.x + sheet.width / 2 - kGrabberW / 2, sheet.y + kGrabberTop, kGrabberW, kGrabberH,
                           kGrabberH / 2, Color::Black);
}

void JjwxcPurchaseConfirmActivity::paintBill(const Rect& sheet) {
  const int x = kSide;
  const int w = sheet.width - 2 * kSide;
  const int line = renderer.getLineHeight(UI_10_FONT_ID);
  int y = sheet.y + kContentTop;

  char priceValue[32];
  std::snprintf(priceValue, sizeof(priceValue), I18N.get(StrId::STR_JJWXC_PURCHASE_POINTS_FMT),
                static_cast<unsigned>(points_));

  renderer.drawText(UI_12_FONT_ID, x, y, tr(STR_JJWXC_PURCHASE_TITLE), true, EpdFontFamily::BOLD);
  const int priceW = renderer.getTextWidth(UI_12_FONT_ID, priceValue, EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, x + w - priceW, y, priceValue, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(UI_12_FONT_ID) + 10;
  renderer.drawLine(x, y, x + w, y, true);
  y += 2;

  const auto row = [&](const char* label, const std::string& value) {
    const int textY = y + (kRowH - line) / 2;
    renderer.drawText(UI_10_FONT_ID, x, textY, label);
    const std::string shown = renderer.truncatedText(UI_10_FONT_ID, value.c_str(), w / 2);
    const int valueW = renderer.getTextWidth(UI_10_FONT_ID, shown.c_str());
    renderer.drawText(UI_10_FONT_ID, x + w - valueW, textY, shown.c_str());
    renderer.drawLine(x, y + kRowH, x + w, y + kRowH, true);
    y += kRowH;
  };

  row(tr(STR_JJWXC_PURCHASE_WORK), work_);
  row(tr(STR_JJWXC_PURCHASE_CHAPTER_ROW), chapter_);
  row(tr(STR_JJWXC_PURCHASE_UNIT_PRICE), priceValue);
  row(tr(STR_JJWXC_PURCHASE_METHOD), tr(STR_JJWXC_PURCHASE_METHOD_JJWXC));

  // The two capsules anchor to the sheet's foot, so the primary action sits in
  // thumb reach whatever the row count is.
  cancelRect_ = Rect{x, sheet.y + sheet.height - kBottomPad - kSecondaryH, w, kSecondaryH};
  confirmRect_ = Rect{x, cancelRect_.y - 12 - kPrimaryH, w, kPrimaryH};

  int noteY = y + 10;
  const auto noteLines =
      renderer.wrappedText(SMALL_FONT_ID, tr(STR_JJWXC_PURCHASE_NOTE), w, 2, EpdFontFamily::REGULAR);
  for (const auto& ln : noteLines) {
    if (ln.empty()) continue;
    if (noteY + renderer.getLineHeight(SMALL_FONT_ID) > confirmRect_.y - 8) break;
    renderer.drawText(SMALL_FONT_ID, x, noteY, ln.c_str());
    noteY += renderer.getLineHeight(SMALL_FONT_ID) + 2;
  }

  paintPrimary(confirmRect_, tr(STR_JJWXC_PURCHASE_CONFIRM), true);
  renderer.drawRoundedRect(cancelRect_.x, cancelRect_.y, cancelRect_.width, cancelRect_.height, 2,
                           cancelRect_.height / 2, true);
  const char* cancelLabel = tr(STR_CANCEL);
  const int cancelW = renderer.getTextWidth(UI_10_FONT_ID, cancelLabel);
  renderer.drawText(UI_10_FONT_ID, cancelRect_.x + (cancelRect_.width - cancelW) / 2,
                    cancelRect_.y + (cancelRect_.height - line) / 2, cancelLabel);
}

void JjwxcPurchaseConfirmActivity::paintPassword(const Rect& sheet) {
  const int x = kSide;
  const int w = sheet.width - 2 * kSide;
  const int line = renderer.getLineHeight(UI_10_FONT_ID);
  int y = sheet.y + kContentTop;

  // One-line summary: what is being bought stays on screen while the password
  // is typed, so the user never confirms an amount they can no longer see.
  char priceValue[32];
  std::snprintf(priceValue, sizeof(priceValue), I18N.get(StrId::STR_JJWXC_PURCHASE_POINTS_FMT),
                static_cast<unsigned>(points_));
  const std::string summary = work_ + " · " + chapter_;
  const int priceW = renderer.getTextWidth(UI_10_FONT_ID, priceValue, EpdFontFamily::BOLD);
  const std::string shownSummary =
      renderer.truncatedText(SMALL_FONT_ID, summary.c_str(), w - priceW - 16, EpdFontFamily::REGULAR);
  renderer.drawText(SMALL_FONT_ID, x, y, shownSummary.c_str());
  renderer.drawText(UI_10_FONT_ID, x + w - priceW, y - 2, priceValue, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(SMALL_FONT_ID) + 6;
  renderer.drawLine(x, y, x + w, y, true);
  y += 12;

  renderer.drawText(UI_10_FONT_ID, x, y, tr(STR_JJWXC_PAY_PASSWORD), true, EpdFontFamily::BOLD);
  y += line + 14;

  // Six dots, centred. A filled disc is the only "typed" affordance; the empty
  // boxes keep the row's width stable so nothing shifts per keystroke.
  const int dotsW = kPasswordLength * kDotW + (kPasswordLength - 1) * kDotGap;
  int dotX = (sheet.width - dotsW) / 2;
  for (int i = 0; i < kPasswordLength; ++i) {
    const Rect box{dotX, y, kDotW, kDotH};
    renderer.drawRoundedRect(box.x, box.y, box.width, box.height, 2, 12, true);
    if (i < digitCount_) {
      const int cx = box.x + box.width / 2;
      const int cy = box.y + box.height / 2;
      renderer.fillRoundedRect(cx - 9, cy - 9, 18, 18, 9, Color::Black);
    }
    dotX += kDotW + kDotGap;
  }
  y += kDotH + 20;

  // Keypad. Digits 1-9 on the first three rows, [delete] [0] on the last; the
  // third cell of that row stays empty so the grid keeps its rhythm.
  const int gridX = (sheet.width - keyGridWidth()) / 2;
  const int gridY = y;
  for (int digit = 0; digit <= 9; ++digit) {
    int row = 0;
    int col = 0;
    if (digit >= 1 && digit <= 9) {
      row = (digit - 1) / 3;
      col = (digit - 1) % 3;
    } else {
      row = 3;
      col = 1;
    }
    keyRect_[digit] = Rect{gridX + col * (kKeyW + kKeyGap), gridY + row * (kKeyH + kKeyGap), kKeyW, kKeyH};
    const Rect& box = keyRect_[digit];
    renderer.fillRoundedRect(box.x, box.y, box.width, box.height, 16, Color::White);
    renderer.drawRoundedRect(box.x, box.y, box.width, box.height, 2, 16, true);
    char label[2] = {static_cast<char>('0' + digit), '\0'};
    const int labelW = renderer.getTextWidth(UI_12_FONT_ID, label, EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, box.x + (box.width - labelW) / 2,
                      box.y + (box.height - renderer.getLineHeight(UI_12_FONT_ID)) / 2, label, true,
                      EpdFontFamily::BOLD);
  }
  backspaceRect_ = Rect{gridX, gridY + 3 * (kKeyH + kKeyGap), kKeyW, kKeyH};
  renderer.fillRoundedRect(backspaceRect_.x, backspaceRect_.y, backspaceRect_.width, backspaceRect_.height, 16,
                           Color::White);
  renderer.drawRoundedRect(backspaceRect_.x, backspaceRect_.y, backspaceRect_.width, backspaceRect_.height, 2, 16,
                           true);
  const char* del = tr(STR_DELETE);
  const int delW = renderer.getTextWidth(SMALL_FONT_ID, del);
  renderer.drawText(SMALL_FONT_ID, backspaceRect_.x + (backspaceRect_.width - delW) / 2,
                    backspaceRect_.y + (backspaceRect_.height - renderer.getLineHeight(SMALL_FONT_ID)) / 2, del);

  cancelRect_ = Rect{x, sheet.y + sheet.height - kBottomPad - kSecondaryH, w, kSecondaryH};
  confirmRect_ = Rect{x, cancelRect_.y - 12 - kPrimaryH, w, kPrimaryH};
  paintPrimary(confirmRect_, tr(STR_JJWXC_PURCHASE_CONFIRM), digitCount_ == kPasswordLength);
  renderer.drawRoundedRect(cancelRect_.x, cancelRect_.y, cancelRect_.width, cancelRect_.height, 2,
                           cancelRect_.height / 2, true);
  const char* cancelLabel = tr(STR_CANCEL);
  const int cancelW = renderer.getTextWidth(UI_10_FONT_ID, cancelLabel);
  renderer.drawText(UI_10_FONT_ID, cancelRect_.x + (cancelRect_.width - cancelW) / 2,
                    cancelRect_.y + (cancelRect_.height - line) / 2, cancelLabel);
}

void JjwxcPurchaseConfirmActivity::render(RenderLock&&) {
  const int screenW = renderer.getScreenWidth();
  const int screenH = renderer.getScreenHeight();
  if (backdrop_ && backdropBytes_ > 0) {
    renderer.writeFramebufferRegion(0, 0, screenW, screenH, backdrop_.get());
  } else {
    // No captured frame (e.g. the drawer is the first thing drawn after a
    // cold route): keep a clean paper background instead of stale pixels.
    renderer.clearScreen();
  }
  GUI.drawModalScrim(renderer);
  const Rect sheet = sheetRect();
  paintSheet(sheet);
  if (stage_ == Stage::Bill) {
    paintBill(sheet);
  } else {
    paintPassword(sheet);
  }
  // Transient overlay: never inherits the GC16 promotion a grayscale page left
  // behind, so opening the drawer does not flash the page underneath.
  renderer.presentOverlay();
}
