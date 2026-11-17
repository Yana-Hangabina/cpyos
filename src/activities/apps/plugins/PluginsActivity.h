#pragma once

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <string>
#include <vector>

#include "plugins/PluginManager.h"
#include "activities/UiListActivity.h"

// SD-installed native plugin picker: rescan row + one row per package.
class PluginsActivity final : public UiListActivity {
 public:
  explicit PluginsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("Plugins", renderer, mappedInput) {}

  void onEnter() override;

 private:
  int listCount() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;

  void rebuildRows();

  std::vector<native_plugins::PluginInfo> plugins_;
  std::vector<std::string> labels_;
  std::vector<std::string> subtitles_;
  std::vector<std::string> values_;
  std::vector<freeink::ui::ListItem> rows_;
};

#endif  // CROSSPOINT_PLUGIN_RUNTIME
