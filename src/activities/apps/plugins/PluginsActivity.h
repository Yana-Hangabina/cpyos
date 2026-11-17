#pragma once

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <memory>
#include <string>
#include <vector>

#include "components/InlineConfirm.h"
#include "plugins/PluginManager.h"
#include "activities/UiListActivity.h"

// SD-installed native plugin picker.
//
// The page deliberately follows the same CPYOS list grammar as the library and
// recent-books screens: a short utility section (rescan / open the folder),
// one row per package with an icon + version/arch/status, and swipe-to-delete
// with the standard inline confirmation. Launching a package pushes the plugin
// host; Back returns to this list.
class PluginsActivity final : public UiListActivity {
 public:
  explicit PluginsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("Plugins", renderer, mappedInput, /*wantsTouchLongPress=*/true) {}

  void onEnter() override;
  void onExit() override;

 private:
  static constexpr int kRescanRow = 0;
  static constexpr int kFirstPluginRow = 1;

  int listCount() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override;
  bool canSwipeDelete(int index) const override;
  void swipeDelete(int index) override;
  bool handleCustomInput() override;
  bool paintOverlayBeforePresent() override;
  const char* headerTitle() const override;

  void rescan();
  void rebuildRows();
  void promptRemove(int row);

  InlineConfirm confirm_;
  std::vector<native_plugins::PluginInfo> plugins_;
  std::vector<std::string> labels_;
  std::vector<std::string> subtitles_;
  std::vector<std::string> values_;
  std::vector<freeink::ui::ListItem> rows_;
};

#endif  // CROSSPOINT_PLUGIN_RUNTIME
