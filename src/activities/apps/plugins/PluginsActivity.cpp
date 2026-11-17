#include "PluginsActivity.h"

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <cstdio>
#include <utility>

#include "I18n.h"
#include "I18nKeys.h"
#include "Logging.h"
#include "Memory.h"
#include "activities/ActivityManager.h"
#include "activities/apps/plugins/PluginActivity.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "components/icons/listIcons.h"
#include "HalStorage.h"

namespace fui = freeink::ui;

void PluginsActivity::onEnter() {
  UiListActivity::onEnter();
  rescan();
}

void PluginsActivity::onExit() {
  confirm_.dismiss();
  UiListActivity::onExit();
}

void PluginsActivity::rescan() {
  plugins_ = native_plugins::scan();
  rebuildRows();
}

void PluginsActivity::rebuildRows() {
  labels_.clear();
  subtitles_.clear();
  values_.clear();
  rows_.clear();

  const size_t rowCount = static_cast<size_t>(kFirstPluginRow) + plugins_.size();
  labels_.reserve(rowCount);
  subtitles_.reserve(rowCount);
  values_.reserve(rowCount);
  rows_.reserve(rowCount);

  labels_.emplace_back(tr(STR_RETRY));
  subtitles_.emplace_back(native_plugins::kPluginRoot);
  values_.emplace_back(std::to_string(plugins_.size()));
  rows_.push_back(fui::ListItem{});
  rows_.back().label = labels_.back().c_str();
  rows_.back().subtitle = subtitles_.back().c_str();
  rows_.back().value = values_.back().c_str();
  rows_.back().actionValue = kRescanRow;
  rows_.back().icon = fui::bitmapFromIcon(icon_refresh_cw_32);

  if (plugins_.empty()) {
    subtitles_[kRescanRow] = tr(STR_NO_PLUGINS_INSTALLED);
  }

  for (size_t i = 0; i < plugins_.size(); ++i) {
    const auto& plugin = plugins_[i];
    char meta[96];
    std::snprintf(meta, sizeof(meta), "%s  ·  %u KB  ·  %s", plugin.version.c_str(),
                  static_cast<unsigned>((plugin.elfSize + 1023) / 1024), native_plugins::expectedArch());

    std::string subtitle(meta);
    std::string value;
    bool enabled = true;
    if (!plugin.error.empty()) {
      subtitle = plugin.error;
      value = tr(STR_ERROR_MSG);
      enabled = false;
    } else {
      value = tr(STR_INSTALLED);
      if (plugin.crashed) subtitle += "  ·  [crashed last run]";
    }

    labels_.push_back(plugin.name.empty() ? plugin.dirName : plugin.name);
    subtitles_.push_back(std::move(subtitle));
    values_.push_back(std::move(value));

    rows_.push_back(fui::ListItem{});
    auto& row = rows_.back();
    row.label = labels_.back().c_str();
    row.subtitle = subtitles_.back().c_str();
    row.value = values_.back().c_str();
    row.actionValue = static_cast<int16_t>(kFirstPluginRow + i);
    row.icon = listIconFor(UIIcon::Plugins, 32);
    row.enabled = enabled;
  }
}

int PluginsActivity::listCount() const { return static_cast<int>(rows_.size()); }

const char* PluginsActivity::headerTitle() const { return tr(STR_PLUGINS); }

void PluginsActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) return;
  nav.selected = index;
  app.clearTapFlash();

  if (index == kRescanRow) {
    rescan();
    nav.follow(listCount());
    requestUpdate(true);
    return;
  }
  const size_t pluginIndex = static_cast<size_t>(index - kFirstPluginRow);
  if (pluginIndex >= plugins_.size() || !plugins_[pluginIndex].error.empty()) return;
  auto activity = makeUniqueNoThrow<PluginActivity>(renderer, mappedInput, plugins_[pluginIndex]);
  if (!activity) {
    LOG_ERR("PLUG", "OOM: plugin activity");
    return;
  }
  activityManager.pushActivity(std::move(activity));
}

bool PluginsActivity::canSwipeDelete(const int index) const {
  return index >= kFirstPluginRow && index < listCount();
}

void PluginsActivity::swipeDelete(const int index) { promptRemove(index); }

void PluginsActivity::onRowLongPress(const int index) { promptRemove(index); }

void PluginsActivity::promptRemove(const int row) {
  if (row < kFirstPluginRow || row >= listCount()) return;
  const size_t pluginIndex = static_cast<size_t>(row - kFirstPluginRow);
  if (pluginIndex >= plugins_.size()) return;
  const std::string name = plugins_[pluginIndex].name.empty() ? plugins_[pluginIndex].dirName
                                                              : plugins_[pluginIndex].name;
  const std::string dir = std::string(native_plugins::kPluginRoot) + "/" + plugins_[pluginIndex].dirName;
  app.clearTapFlash();
  confirm_.ask(tr(STR_DELETE_ITEM_CONFIRM), name.c_str(), tr(STR_DELETE), [this, dir] {
    closeSwipeDelete();
    const bool ok = Storage.removeDir(dir.c_str());
    LOG_INF("PLUG", "remove %s: %s", dir.c_str(), ok ? "ok" : "failed");
    rescan();
    nav.follow(listCount());
    requestUpdate(true);
  });
  requestUpdate();
}

bool PluginsActivity::handleCustomInput() {
  return confirm_.handleInput(mappedInput, [this] { requestUpdate(); });
}

bool PluginsActivity::paintOverlayBeforePresent() {
  if (!confirm_.active()) return false;
  confirm_.paint(renderer);
  return true;
}

void PluginsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  fui::ListProps props;
  props.items = rows_.data();
  props.count = static_cast<uint16_t>(rows_.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.valueInset = 8;
  configureSwipeDelete(screen, props);
  syncListViewport(screen, props, /*selectionOffset=*/0);
  screen.list(props);
}

#endif  // CROSSPOINT_PLUGIN_RUNTIME
