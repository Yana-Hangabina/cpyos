#pragma once

#include <atomic>
#include <string>

#include "activities/Activity.h"
#include "plus_ota.h"

// Vendor OTA page (CloudZao Burner). Two buttons: check / switch channel, and
// install once an update is offered. All network + flash work runs on a PSRAM
// worker task (background_work guard), never on the UI task.
//
// It also owns the Plus data-pack channel (`plus-packs.txt`): a market update replaces
// only the app slot, so the language pack / emoji / pinyin / hyphenation / reading core
// stay from the previous build and the device silently falls back to English and tofu.
// The pack card below the version card reports that state and repairs it in place.
class PlusOtaActivity final : public Activity {
 public:
  explicit PlusOtaActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("PlusOta", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  void debugConfirm() override;
  void debugCancel() override;
  // Bench hooks (shell_demo): check now / install a direct URL / pick channel.
  void debugCheck() override;
  void debugInstallUrl(const char* url) override;
  void debugSetChannel(int channel) override;
  bool preventAutoSleep() override { return busy(); }
  bool skipLoopDelay() override { return busy(); }

 private:
  enum class State : uint8_t { Idle, Checking, Available, Downloading, Installing, Done, Failed };
  enum class Job : uint8_t { None, Check, Install, Packs };

  bool busy() const { return job_ != Job::None; }
  void startJob(Job job);
  void startInstall(const plus_ota::Info& info);
  void startInstallUrl(const char* url);
  void startPackSync();
  static void workerTrampoline(void* param);
  void runWorker();
  void pollWorker();
  void reapWorker();
  void onPrimary();
  void onSecondary();
  void setError(const std::string& text);
  bool ensureWifi();
 public:
  // Called from the download progress callback (worker task).
  void publishProgress(size_t done, size_t total) {
    progressBytes_.store(done);
    progressTotal_.store(total);
  }
 private:

  State state_ = State::Idle;
  Job job_ = Job::None;
  plus_ota::Channel channel_ = plus_ota::Channel::Stable;
  plus_ota::Info info_;
  std::string error_;
  // Last local verdict about the data packs. Inspected from loop() (UI task) because the
  // check reads internal flash, which a render-task onEnter may not do.
  plus_ota::PackStatus packs_;
  bool packsDirty_ = true;
  std::string packsError_;
  std::atomic<bool> workerDone_{false};
  std::atomic<size_t> progressBytes_{0};
  std::atomic<size_t> progressTotal_{0};
  std::atomic<int> stage_{0};  // 0 check, 1 download, 2 install, 3 packs
  bool cancelRequested_ = false;
  TaskHandle_t worker_ = nullptr;
  bool workerStackInPsram_ = false;
  bool rebootPending_ = false;
  unsigned long rebootAt_ = 0;
  // What the pending restart is for. The Done line has to say which, because "the update
  // was written" is true for both an app image and a set of data packs and the two mean
  // different things to the user.
  bool rebootForPacks_ = false;
  Rect primaryRect_{};
  Rect secondaryRect_{};
  Rect packsRect_{};
};
