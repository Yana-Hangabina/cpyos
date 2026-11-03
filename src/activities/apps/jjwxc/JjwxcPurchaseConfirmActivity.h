#pragma once

#include <Memory.h>

#include <cstdint>
#include <string>

#include "activities/Activity.h"

// Purchase is one task in two stages, so it is one bottom drawer rather than
// two pages: the bill slides up over the page the user came from, and the same
// drawer rises to make room for the in-drawer numeric keypad. Nothing is
// pushed, so no full-page bill and no full-page keyboard interrupt the level
// the user is on.
//
// Stage BILL: work / chapter / unit price / method / total + one primary
// capsule. Stage PASSWORD: a one-line summary, six dots and a 3x4 keypad.
// Back on PASSWORD returns to BILL; Back on BILL cancels. A completed password
// is returned as KeyboardResult so the caller runs the existing purchase path.
class JjwxcPurchaseConfirmActivity final : public Activity {
 public:
  JjwxcPurchaseConfirmActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string work,
                               std::string chapter, uint32_t points)
      : Activity("JjwxcPurchase", renderer, mappedInput),
        work_(std::move(work)),
        chapter_(std::move(chapter)),
        points_(points) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Serial hook: same as tapping the primary capsule (bill -> password, then
  // submit when six digits are in).
  void debugConfirm() override;

  static constexpr int kPasswordLength = 6;

 private:
  enum class Stage : uint8_t { Bill, Password };

  void setStage(Stage stage);
  void appendDigit(uint8_t digit);
  void backspace();
  void cancel();

  int sheetHeight() const;
  Rect sheetRect() const;
  void paintSheet(const Rect& sheet);
  void paintBill(const Rect& sheet);
  void paintPassword(const Rect& sheet);
  void paintPrimary(const Rect& box, const char* label, bool enabled) const;

  std::string work_;
  std::string chapter_;
  uint32_t points_ = 0;

  Stage stage_ = Stage::Bill;
  uint8_t digits_[kPasswordLength] = {};
  int digitCount_ = 0;

  // Frame the drawer was opened over; restored under the scrim so the sheet
  // reads as a layer, not a new page.
  memory::ByteBuffer backdrop_;
  size_t backdropBytes_ = 0;

  Rect confirmRect_{};
  Rect cancelRect_{};
  Rect keyRect_[10]{};  // index = digit
  Rect backspaceRect_{};
};
