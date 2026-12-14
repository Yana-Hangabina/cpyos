#include "LibraryBuildJob.h"

#include <Arduino.h>
#include <Logging.h>

#if defined(ESP_PLATFORM)
#include <HalPowerManager.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>  // xTaskCreatePinnedToCoreWithCaps / vTaskDeleteWithCaps
#include <freertos/task.h>

#include "BackgroundWork.h"
#endif

namespace {
#if defined(ESP_PLATFORM)
// Same stack geometry as the other card/network workers: PSRAM when the board
// has it (the walk's recursion and string temporaries are what need it), a
// smaller internal stack on the C3. The large sort arrays are all heap-allocated
// inside the builder, so this only has to hold the walk's frames.
[[maybe_unused]] constexpr uint32_t kPsramStackBytes = 16 * 1024;
constexpr uint32_t kInternalStackBytes = 8 * 1024;
#endif
}  // namespace

LibraryBuildJob& LibraryBuildJob::instance() {
  static LibraryBuildJob job;
  return job;
}

bool LibraryBuildJob::start(const bool readMetadata) {
  // A finished-but-unreaped worker still owns its handle and stack: reset()
  // must reap it first (the activity calls reset() before start()).
  if (worker_ != nullptr) return false;
  done_.store(false, std::memory_order_relaxed);
  cancel_.store(false, std::memory_order_relaxed);
  progressBooks_.store(0, std::memory_order_relaxed);
  stats_ = library::BuildStats{};
  readMetadata_ = readMetadata;
  // Running is published BEFORE the task exists: an empty card can finish the
  // walk before this function even returns, and a late store here would
  // overwrite its terminal state with Running forever.
  state_.store(State::Running, std::memory_order_release);

#if defined(ESP_PLATFORM)
  TaskHandle_t handle = nullptr;
  BaseType_t ok = pdFAIL;
#if defined(BOARD_HAS_PSRAM)
  ok = xTaskCreatePinnedToCoreWithCaps(workerTrampoline, "libraryIdx", kPsramStackBytes / sizeof(StackType_t), this,
                                       tskIDLE_PRIORITY, &handle, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  workerStackInPsram_ = ok == pdPASS;
#endif
  if (ok != pdPASS) {
    workerStackInPsram_ = false;
    ok = xTaskCreatePinnedToCore(workerTrampoline, "libraryIdx", kInternalStackBytes / sizeof(StackType_t), this,
                                 tskIDLE_PRIORITY, &handle, 0);
  }
  if (ok != pdPASS) {
    state_.store(State::Failed, std::memory_order_release);
    LOG_ERR("LIBIDX", "cannot start the index worker");
    return false;
  }
  // Published after creation but before this task can poll: a worker that
  // already finished is parked, not lost -- poll() reaps it on this task's next
  // turn.
  worker_ = handle;
  LOG_INF("LIBIDX", "index worker up (%s), metadata %d", workerStackInPsram_ ? "PSRAM" : "internal",
          readMetadata ? 1 : 0);
  return true;
#else
  // The host simulator's FreeRTOS shim has no task API (and no task watchdog):
  // the freeze this job exists for is device-only, so the walk runs inline and
  // the activity still sees the same terminal states through poll().
  runWorker();
  reapWorker();
  return state() == State::Done;
#endif
}

void LibraryBuildJob::requestCancel() { cancel_.store(true, std::memory_order_relaxed); }

#if defined(ESP_PLATFORM)
void LibraryBuildJob::workerTrampoline(void* param) {
  auto* self = static_cast<LibraryBuildJob*>(param);
  self->runWorker();
  self->done_.store(true, std::memory_order_release);
  // Park until the owner reaps us; vTaskDelete() on a self-terminated task with
  // a caps-allocated stack is what the reaper exists for.
  vTaskSuspend(nullptr);
}
#endif

void LibraryBuildJob::runWorker() {
  const bool readMetadata = readMetadata_;
  bool ok = false;
  {
#if defined(ESP_PLATFORM)
    // Keeps standby from suspending the CPU mid-walk, and tells the sleep path
    // a long job is in flight. Both are quiet: a render pass may hold its own
    // power lock and this must not log a collision per rebuild.
    background_work::Guard guard;
    HalPowerManager::Lock powerLock(/*quiet=*/true);
#endif
    ok = library::buildLibraryIndex("/", stats_, readMetadata, &cancel_, &progressBooks_);
  }
  const State terminal = ok ? State::Done : (stats_.cancelled ? State::Cancelled : State::Failed);
  state_.store(terminal, std::memory_order_release);
  LOG_INF("LIBIDX", "index worker finished: %s (%u books)",
          terminal == State::Done ? "done" : terminal == State::Cancelled ? "cancelled" : "failed",
          static_cast<unsigned>(stats_.books));
}

LibraryBuildJob::State LibraryBuildJob::poll() {
  if (worker_ == nullptr) return state();
  if (!done_.load(std::memory_order_acquire)) return State::Running;
  reapWorker();
  return state();
}

void LibraryBuildJob::reset() {
  if (worker_ != nullptr) {
    if (!done_.load(std::memory_order_acquire)) return;  // still walking: never free its stack
    reapWorker();
  }
  state_.store(State::Idle, std::memory_order_release);
}

void LibraryBuildJob::detach() {
  if (worker_ == nullptr) return;
  requestCancel();
  // Short grace only: a cancel normally lands at the next directory entry, and
  // the worker owns no screen state, so a slow card must not turn "leave the
  // shelf" into a multi-second stall. Anything still running is reaped by the
  // next poll()/reset()/start(), never by deleting a live stack.
  if (!waitForWorker(250)) {
    LOG_INF("LIBIDX", "index worker still stopping; leaving it to finish");
    return;
  }
  reapWorker();
}

bool LibraryBuildJob::waitForWorker(const uint32_t timeoutMs) {
  const uint32_t deadline = millis() + timeoutMs;
  while (!done_.load(std::memory_order_acquire) && static_cast<int32_t>(deadline - millis()) > 0) {
    delay(20);
  }
  return done_.load(std::memory_order_acquire);
}

void LibraryBuildJob::reapWorker() {
#if defined(ESP_PLATFORM)
  if (worker_ == nullptr) return;
  auto handle = reinterpret_cast<TaskHandle_t>(worker_);
  if (workerStackInPsram_) {
    vTaskDeleteWithCaps(handle);
  } else {
    vTaskDelete(handle);
  }
#endif
  worker_ = nullptr;
  workerStackInPsram_ = false;
}