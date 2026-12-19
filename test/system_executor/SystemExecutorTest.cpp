#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include "SystemExecutor.h"

using contracts::Status;
using namespace system_executor;

namespace {

void setFlag(void* context) { static_cast<std::atomic<int>*>(context)->store(1); }

std::atomic<int>* gNestedResult = nullptr;
void nestedWork(void*) {
  std::atomic<int> inner{0};
  const contracts::Result result = run(setFlag, &inner, 1000);
  assert(result.ok());
  assert(inner.load() == 1);
  gNestedResult->store(1);
}

struct Blocking {
  std::atomic<bool> release{false};
  std::atomic<bool> entered{false};
};

void blockWork(void* context) {
  auto* state = static_cast<Blocking*>(context);
  state->entered.store(true);
  while (!state->release.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

}  // namespace

int main() {
  assert(start());
  assert(running());

  // Runs on the executor task, not on the caller thread.
  std::thread::id workerId;
  std::thread::id callerId = std::this_thread::get_id();
  struct IdContext {
    std::thread::id* out;
  } idContext{&workerId};
  auto recordThread = [](void* raw) {
    *static_cast<IdContext*>(raw)->out = std::this_thread::get_id();
  };
  assert(run(recordThread, &idContext, 1000).ok());
  assert(workerId != callerId);

  std::atomic<int> flag{0};
  assert(run(setFlag, &flag, 1000).ok());
  assert(flag.load() == 1);

  // Nested submission on the executor task runs inline instead of deadlocking.
  std::atomic<int> nested{0};
  gNestedResult = &nested;
  assert(run(nestedWork, nullptr, 1000).ok());
  assert(nested.load() == 1);

  // A job that is still running when the wait expires reports Timeout and keeps
  // its slot until it finishes.
  Blocking blocker;
  const contracts::Result timedOut = run(blockWork, &blocker, 20);
  assert(timedOut.status == Status::Timeout);
  assert(blocker.entered.load());
  assert(queuedCount() == 1);
  blocker.release.store(true);
  for (int i = 0; i < 200 && queuedCount() != 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(queuedCount() == 0);
  assert(run(setFlag, &flag, 1000).ok());

  // A null job is refused without touching the queue.
  assert(run(nullptr, nullptr, 100).failed());
  assert(queuedCount() == 0);

  // Filling the bounded queue makes the next submission Busy.
  std::vector<Blocking> blockers(8);
  std::vector<std::thread> submitters;
  for (auto& entry : blockers) {
    submitters.emplace_back([&entry] { assert(run(blockWork, &entry, 4000).ok()); });
  }
  for (int i = 0; i < 400 && queuedCount() < 8; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(queuedCount() == 8);
  const contracts::Result saturated = run(setFlag, &flag, 50);
  assert(saturated.status == Status::Busy);
  for (auto& entry : blockers) entry.release.store(true);
  for (auto& thread : submitters) thread.join();
  for (int i = 0; i < 400 && queuedCount() != 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(queuedCount() == 0);

  stop();
  assert(!running());
  assert(run(setFlag, &flag, 100).status == Status::Busy);
  std::puts("system executor: all assertions passed");
  return 0;
}
