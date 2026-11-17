#include "PluginsActivity.h"

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <cstdio>

#include "I18n.h"
#include "I18nKeys.h"
#include "Memory.h"
#include "activities/ActivityManager.h"
#include "activities/apps/plugins/PluginActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

void PluginsActivity::onEnter() {
  UiListActivity::onEnter();
  plugins_ = native_plugins::scan();
  rebuildRows();
}

void PluginsActivity::rebuildRows() {
  labels_.clear();
  subtitles_.clear();
  values_.clear();
  rows_.clear();

  labels_.reserve(plugins_.size() + 1);
  subtitles_.reserve(plugins_.size() + 1);
  values_.reserve(plugins_.size() + 1);
  rows_.reserve(plugins_.size() + 1);

  labels_.emplace_back(tr(STR_RETRY));
  subtitles_.emplace_back(native_plugins::kPluginRoot);
  values_.emplace_back("");
  rows_.push_back(fui::ListItem{});
  rows_.back().label = labels_.back().c_str();
  rows_.back().subtitle = subtitles_.back().c_str();
  rows_.back().value = values_.back().c_str();
  rows_.back().actionValue = 0;

  for (size_t i = 0; i < plugins_.size(); ++i) {
    const auto& plugin = plugins_[i];
    std::string subtitle;
    if (!plugin.error.empty()) {
      subtitle = plugin.error;
    } else {
      char sizeText[32];
      std::snprintf(sizeText, sizeof(sizeText), "%u KB", static_cast<unsigned>((plugin.elfSize + 1023) / 1024));
      subtitle = sizeText;
      if (plugin.crashed) subtitle += "  [crashed last run]";
      if (!plugin.author.empty()) subtitle += "  " + plugin.author;
      if (!plugin.description.empty()) subtitle += "  — " + plugin.description;
    }

    labels_.push_back(plugin.name.empty() ? plugin.dirName : plugin.name);
    subtitles_.push_back(std::move(subtitle));
    values_.push_back(plugin.version);

    rows_.push_back(fui::ListItem{});
    auto& row = rows_.back();
    row.label = labels_.back().c_str();
    row.subtitle = subtitles_.back().c_str();
    row.value = values_.back().c_str();
    row.actionValue = static_cast<int16_t>(i + 1);
    row.enabled = plugin.error.empty();
  }
}

int PluginsActivity::listCount() const { return static_cast<int>(rows_.size()); }

const char* PluginsActivity::headerTitle() const { return tr(STR_PLUGINS); }

void PluginsActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) return;
  nav.selected = index;
  app.clearTapFlash();

  if (index == 0) {
    plugins_ = native_plugins::scan();
    rebuildRows();
    nav.selected = 0;
    requestUpdate();
    return;
  }

  const size_t pluginIndex = static_cast<size_t>(index - 1);
  if (pluginIndex >= plugins_.size()) return;
  auto activity = makeUniqueNoThrow<PluginActivity>(renderer, mappedInput, plugins_[pluginIndex]);
  if (!activity) {
    LOG_ERR("PLUG", "OOM: plugin activity");
    return;
  }
  activityManager.pushActivity(std::move(activity));
}

void PluginsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMargin(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                      static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  fui::ListProps props;
  props.items = rows_.data();
  props.count = static_cast<uint16_t>(rows_.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  props.valueInset = 8;
  syncListViewport(screen, props);
  screen.list(props);
}

#endif  // CROSSPOINT_PLUGIN_RUNTIME
