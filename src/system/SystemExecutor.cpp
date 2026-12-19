#include "SystemExecutor.h"

#include <atomic>

#if defined(ESP_PLATFORM) && !defined(SYSTEM_EXECUTOR_HOST)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#define SYSTEM_EXECUTOR_FREERTOS 1
#else
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#define SYSTEM_EXECUTOR_FREERTOS 0
#endif

namespace system_executor {
namespace {

#if SYSTEM_EXECUTOR_FREERTOS
constexpr uint32_t kTaskStackBytes = 6144;
#endif
constexpr uint32_t kQueueDepth = 8;

enum State : uint8_t {
  Free = 0,
  Claimed = 1,
  Queued = 2,
  Executing = 3,
  Done = 4,
};

struct Slot {
  std::atomic<uint8_t> state{Free};
  std::atomic<bool> abandoned{false};
  Work work = nullptr;
  void* context = nullptr;
};

Slot gSlots[kQueueDepth];
std::atomic<bool> gRunning{false};

#if SYSTEM_EXECUTOR_FREERTOS
TaskHandle_t gTask = nullptr;
StaticTask_t gTaskBuffer;
StackType_t gTaskStack[kTaskStackBytes / sizeof(StackType_t)];
#else
std::thread gThread;
std::mutex gWakeMutex;
std::condition_variable gWake;
#endif

bool isExecutorTask() {
#if SYSTEM_EXECUTOR_FREERTOS
  return gRunning.load(std::memory_order_acquire) && xTaskGetCurrentTaskHandle() == gTask;
#else
  return gRunning.load(std::memory_order_acquire) && std::this_thread::get_id() == gThread.get_id();
#endif
}

bool hasQueuedJob() {
  for (auto& slot : gSlots) {
    const uint8_t state = slot.state.load(std::memory_order_acquire);
    if (state == Queued || state == Executing) return true;
  }
  return false;
}

void drainOnce() {
  for (auto& slot : gSlots) {
    uint8_t expected = Queued;
    if (!slot.state.compare_exchange_strong(expected, Executing, std::memory_order_acq_rel)) continue;
    const Work work = slot.work;
    void* const context = slot.context;
    if (work != nullptr) work(context);
    slot.work = nullptr;
    slot.context = nullptr;
    slot.state.store(Done, std::memory_order_release);
    if (slot.abandoned.exchange(false, std::memory_order_acq_rel)) {
      uint8_t expectedDone = Done;
      slot.state.compare_exchange_strong(expectedDone, Free, std::memory_order_acq_rel);
    }
    return;
  }
}

#if SYSTEM_EXECUTOR_FREERTOS
void executorTask(void*) {
  for (;;) {
    drainOnce();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}
#else
void hostThread() {
  for (;;) {
    {
      std::unique_lock<std::mutex> lock(gWakeMutex);
      gWake.wait_for(lock, std::chrono::milliseconds(2), [] { return hasQueuedJob(); });
    }
    if (!gRunning.load(std::memory_order_acquire)) break;
    drainOnce();
  }
}
#endif

}  // namespace

bool start() {
  bool expected = false;
  if (!gRunning.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return true;
#if SYSTEM_EXECUTOR_FREERTOS
  gTask = xTaskCreateStaticPinnedToCore(executorTask, "sysexec", kTaskStackBytes / sizeof(StackType_t),
                                        nullptr, 2, gTaskStack, &gTaskBuffer, 0);
  if (gTask == nullptr) {
    gRunning.store(false, std::memory_order_release);
    return false;
  }
#else
  gThread = std::thread(hostThread);
#endif
  return true;
}

void stop() {
  if (!gRunning.exchange(false, std::memory_order_acq_rel)) return;
#if SYSTEM_EXECUTOR_FREERTOS
  // Firmware does not call stop(); tests use the host branch.
  gTask = nullptr;
#else
  {
    std::lock_guard<std::mutex> lock(gWakeMutex);
    gWake.notify_all();
  }
  if (gThread.joinable()) gThread.join();
  for (auto& slot : gSlots) {
    slot.abandoned.store(false, std::memory_order_release);
    slot.state.store(Free, std::memory_order_release);
  }
#endif
}

bool running() { return gRunning.load(std::memory_order_acquire); }

bool onExecutorTask() { return isExecutorTask(); }

uint32_t queuedCount() {
  uint32_t count = 0;
  for (const auto& slot : gSlots) {
    if (slot.state.load(std::memory_order_acquire) != Free) ++count;
  }
  return count;
}

contracts::Result run(Work work, void* context, uint32_t timeoutMs) {
  if (work == nullptr) {
    return contracts::Result::failed(contracts::Status::Unknown, "system executor: null work");
  }
  if (!running()) {
    return contracts::Result::failed(contracts::Status::Busy, "system executor not started");
  }
  if (isExecutorTask()) {
    work(context);
    return contracts::Result::success();
  }

  Slot* slot = nullptr;
  for (auto& candidate : gSlots) {
    uint8_t expected = Free;
    if (candidate.state.compare_exchange_strong(expected, Claimed, std::memory_order_acq_rel)) {
      slot = &candidate;
      break;
    }
  }
  if (slot == nullptr) {
    return contracts::Result::failed(contracts::Status::Busy, "system executor queue full");
  }
  slot->work = work;
  slot->context = context;
  slot->state.store(Queued, std::memory_order_release);

#if SYSTEM_EXECUTOR_FREERTOS
  const TickType_t startTick = xTaskGetTickCount();
  const TickType_t timeoutTicks = pdMS_TO_TICKS(timeoutMs);
#else
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  {
    std::lock_guard<std::mutex> lock(gWakeMutex);
    gWake.notify_all();
  }
#endif

  for (;;) {
    if (slot->state.load(std::memory_order_acquire) == Done) {
      slot->state.store(Free, std::memory_order_release);
      slot->abandoned.store(false, std::memory_order_release);
      return contracts::Result::success();
    }
#if SYSTEM_EXECUTOR_FREERTOS
    if (xTaskGetTickCount() - startTick >= timeoutTicks) break;
    vTaskDelay(1);
#else
    if (std::chrono::steady_clock::now() >= deadline) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
  }

  // Withdraw a job that never started.  For a running job, mark the slot
  // abandoned so the worker frees it on return; the caller's context must stay
  // valid until that work returns.
  uint8_t expected = Queued;
  if (slot->state.compare_exchange_strong(expected, Free, std::memory_order_acq_rel)) {
    slot->work = nullptr;
    slot->context = nullptr;
    slot->abandoned.store(false, std::memory_order_release);
    return contracts::Result::failed(contracts::Status::Timeout, "system executor timed out before start");
  }
  if (slot->state.load(std::memory_order_acquire) == Done) {
    uint8_t expectedDone = Done;
    if (slot->state.compare_exchange_strong(expectedDone, Free, std::memory_order_acq_rel)) {
      slot->abandoned.store(false, std::memory_order_release);
      return contracts::Result::success();
    }
  }
  slot->abandoned.store(true, std::memory_order_release);
  if (slot->state.load(std::memory_order_acquire) == Done) {
    uint8_t expectedDone = Done;
    if (slot->state.compare_exchange_strong(expectedDone, Free, std::memory_order_acq_rel)) {
      slot->abandoned.store(false, std::memory_order_release);
    }
  }
  return contracts::Result::failed(contracts::Status::Timeout, "system executor job still running");
}

}  // namespace system_executor
