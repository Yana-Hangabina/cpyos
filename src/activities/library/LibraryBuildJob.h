#pragma once

#include <atomic>
#include <cstdint>

#include "LibraryBuilder.h"

// One card-wide library index walk, owned by no screen.
//
// LibraryListActivity::onEnter used to run library::buildLibraryIndex()
// synchronously while holding the RenderLock. On a cold card that is a
// multi-second directory walk with the render task blocked behind the lock --
// the second confirmed "freeze" (the first was the storage reader starving the
// idle task). The walk now runs on a PSRAM-stacked IDLE-priority worker on core
// 0, the screen paints the wait card before returning from onEnter, and it
// polls this singleton.
//
// The worker never sees the activity: leaving the screen mid-walk cannot leave
// it with a dangling `this`, and on re-entry the screen attaches to whatever
// state the job is in. That is why the class is a singleton rather than a
// member: its lifetime must outlive the activity that started it.
class LibraryBuildJob {
 public:
  enum class State : uint8_t { Idle, Running, Done, Failed, Cancelled };

  static LibraryBuildJob& instance();

  // Starts the walk unless one is already in flight (or a finished worker is
  // still waiting to be reaped). `readMetadata` is the settings mode at the
  // moment the user asked for the rebuild.
  bool start(bool readMetadata);

  // Safe from any task. The builder checks it between directory entries and
  // before each metadata read, so a cancel lands in well under a second even
  // mid-walk, and the live index is never touched.
  void requestCancel();

  // Polls the UI-facing state and reaps a finished worker. Call from the UI
  // loop (or on entry to attach to a job left behind by a previous visit).
  State poll();

  // Returns a finished job to Idle so the next entry can start a new one.
  void reset();

  // Called when the screen exits: asks the worker to stop but NEVER frees its
  // stack while it runs (the PluginsActivity rule -- a task that still holds
  // the card would corrupt the heap from under itself). A worker that finishes
  // later is reaped by the next poll(), reset() or start().
  void detach();

  State state() const { return state_.load(std::memory_order_acquire); }
  // Books walked so far; the wait card's once-a-second repaint logs it so a slow
  // card can be told apart from a hung walk without a coredump.
  uint32_t progressBooks() const { return progressBooks_.load(std::memory_order_relaxed); }
  // "In flight", not "state == Running": the worker can publish its terminal
  // state before the owner reaps it, and starting then would fail on the still
  // allocated handle while poll() would report the OLD walk's result.
  bool running() const { return worker_ != nullptr && !done_.load(std::memory_order_acquire); }
  const library::BuildStats& stats() const { return stats_; }

 private:
  LibraryBuildJob() = default;

#if defined(ESP_PLATFORM)
  static void workerTrampoline(void* param);
#endif
  void runWorker();
  void reapWorker();
  bool waitForWorker(uint32_t timeoutMs);

  // TaskHandle_t on the device, always null in the host-simulator (which has no
  // FreeRTOS task API and runs the walk inline instead). Kept type-erased so
  // this header stays free of FreeRTOS includes.
  void* worker_ = nullptr;
  bool workerStackInPsram_ = false;
  std::atomic<bool> done_{false};
  std::atomic<bool> cancel_{false};
  std::atomic<State> state_{State::Idle};
  std::atomic<uint32_t> progressBooks_{0};
  // Written by the worker, published through done_'s release; only read after
  // an acquire load of done_ (see poll()).
  library::BuildStats stats_{};
  bool readMetadata_ = false;
};
