#pragma once

#if defined(CROSSPOINT_PLUGIN_RUNTIME)

#include <cstdint>
#include <utility>

#include "activities/Activity.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginManager.h"

// Full-surface host for one native plugin. The plugin task owns rendering and
// presentation through the ABI; this activity only forwards input and enforces
// Back as a cooperative shutdown. A converter launch carries one source file
// and returns a ConvertedBookResult when the host committed an EPUB.
class PluginActivity final : public Activity {
 public:
  PluginActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                 native_plugins::PluginInfo info)
      : Activity("Plugin", renderer, mappedInput), info_(std::move(info)) {}

  PluginActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                 native_plugins::PluginInfo info, PluginLaunchRequest request)
      : Activity("Plugin", renderer, mappedInput), info_(std::move(info)), request_(std::move(request)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Bench hooks: replay a d-pad press through the same plugin event queue.
  void debugMoveRing(int delta) override;
  void debugConfirm() override;
  void debugBack() override;

 private:
  void beginExit();
  void forwardButtons();
  void forwardTouch();
  void publishConversionResult();

  native_plugins::PluginInfo info_;
  PluginLaunchRequest request_;
  bool resultPublished_ = false;
  bool startFailed_ = false;
  bool firstFrame_ = true;
  bool exitPending_ = false;
  uint32_t exitRequestedAtMs_ = 0;
};

#endif  // CROSSPOINT_PLUGIN_RUNTIME
