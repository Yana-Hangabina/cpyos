#pragma once

#include <SystemResult.h>

#include <cstdint>

// One privileged system task with an internal-RAM stack, plus a bounded job
// table.  NVS, internal-flash, partition/OTA, radio deep teardown and storage
// recovery work is submitted here instead of running on UI or PSRAM-stack
// workers.  The existing memory::guardInternalFlash() guard stays as a backstop.
namespace system_executor {

using Work = void (*)(void* context);

// Starts the executor task.  Safe to call more than once.  Must be called before
// work is submitted on firmware; callers get Busy instead of silently running
// a flash operation on the wrong stack when it is not running.
bool start();

// Host/test teardown.  Firmware never needs this.
void stop();

// Runs `work` on the executor task and waits up to `timeoutMs`.
// - If called from the executor task itself, runs inline (no deadlock).
// - If the queue is full, returns Busy without invoking `work`.
// - If the job is already running when the wait expires, it finishes in the
//   background: the caller must keep `context` alive on Timeout.  A queued job
//   that has not started is withdrawn from the queue before Timeout returns.
contracts::Result run(Work work, void* context, uint32_t timeoutMs = 5000);

bool running();
bool onExecutorTask();
uint32_t queuedCount();

}  // namespace system_executor
