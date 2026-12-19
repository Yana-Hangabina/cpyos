#pragma once

#include <I18n.h>

#include "activities/Activity.h"
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
#include "JjwxcSignInReminderPopup.h"
#endif

// Third main tab: a source directory, not a merged ranking (Pond v5 frame 08 /
// Editorial Paper & Ink 03). One outlined arrival card holds the LAN web
// transfer (status dot, Wi-Fi line, 开启, then hotspot / USB-drive buttons);
// below it a single outlined card lists every source as a divided row with a
// status dot, the source name, an honest status line and one action pill.
//
// Nothing here invents a count: this screen never reads the shelf, so the rows
// say "会话有效" / "未登录" (or the local/OPDS description) and the lamp only
// reports what the firmware can verify locally — a stored session file, never
// "the server still accepts it".
class FindBooksActivity final : public Activity {
 public:
  FindBooksActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("FindBooks", renderer, mappedInput) {}

  MainTab mainTab() const override { return MainTab::Apps; }
  // Pure 1-bit cards that repaint in full; moving the ring changes only the two
  // outline rings, so the diff stays a small band.
  bool wantsBandUpdates() const override { return true; }
  void debugMoveRing(int delta) override;
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  // Every destination the page can reach, in one enum: the row rects recorded
  // by render() carry these instead of indices into a table that the
  // compile-time source gating can shorten.
  enum class Action : uint8_t {
    None,
    Transfer,      // arrival card: the web upload page
    Hotspot,       // arrival card: start the transfer in AP mode
    UsbDrive,      // arrival card: expose the card as a USB drive
    JjwxcApp,      // 晋江 app, landing on its menu (the row's action)
    WeRead,        // 微信读书 app, shelf
    LocalBrowser,  // file browser at the card root
    Opds,          // OPDS server list / browser
  };

  static constexpr int kMaxRows = 5;
  // 开启 + the two transport buttons on the arrival card; source rows use one.
  static constexpr int kMaxPills = 3;

  int rowCount() const;
  static Action primaryFor(int row);
  StrId labelFor(Action action) const;

  // Reads the local session state once per entry: the cards' lamps and status
  // lines are drawn from this, never from a network probe.
  void refreshSourceState();
  void openAction(Action action);
  void openJjwxc(Action action);
  int selected_ = 0;
  bool jjwxcSession_ = false;
  bool wereadSession_ = false;
#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)
  jjwxc_signin::ReminderPopup signInReminder_;
#endif

  // Hit rects recorded while drawing (render runs on the render task; loop()
  // is the only reader). Width 0 = no such control this frame.
  Rect rowRects_[kMaxRows];
  Rect pillRects_[kMaxRows][kMaxPills];
  Action rowActions_[kMaxRows] = {};
  Action pillActions_[kMaxRows][kMaxPills] = {};
};
