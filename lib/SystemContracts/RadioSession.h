#pragma once

#include <atomic>
#include <cstdint>

#include "SystemResult.h"

namespace contracts {

// Cancellation that is allowed to reach the transport.  Binding after cancel is
// legal and fires immediately: a cancellation racing the handshake setup must not
// disappear into the gap between request and callback registration.
class CancellationToken {
 public:
  using Callback = void (*)(void*);

  void bind(Callback callback, void* context) {
    callback_ = callback;
    context_ = context;
    if (callback_ && cancelled_.load(std::memory_order_acquire)) callback_(context_);
  }

  void clear() {
    callback_ = nullptr;
    context_ = nullptr;
  }

  void cancel() {
    const bool wasCancelled = cancelled_.exchange(true, std::memory_order_acq_rel);
    if (!wasCancelled && callback_) callback_(context_);
  }

  void reset() {
    cancelled_.store(false, std::memory_order_release);
    callback_ = nullptr;
    context_ = nullptr;
  }

  bool cancelled() const { return cancelled_.load(std::memory_order_acquire); }

 private:
  std::atomic<bool> cancelled_{false};
  Callback callback_ = nullptr;
  void* context_ = nullptr;
};

enum class LinkPhase : uint8_t {
  Associated = 1u << 0,
  HasAddress = 1u << 1,
  TlsReady = 1u << 2,
};

// Attempt generation and phase bits.  A late event tagged with an older generation
// is refused instead of promoting the new attempt; phases stay distinguishable.
class AttemptTracker {
 public:
  uint32_t begin() {
    ++next_;
    if (next_ == 0) ++next_;
    current_ = next_;
    phases_ = 0;
    return current_;
  }

  uint32_t current() const { return current_; }

  bool note(uint32_t generation, LinkPhase phase) {
    if (generation == 0 || generation != current_) return false;
    const uint8_t bit = static_cast<uint8_t>(phase);
    if (phase == LinkPhase::HasAddress) {
      phases_ = static_cast<uint8_t>(phases_ | static_cast<uint8_t>(LinkPhase::Associated));
    } else if (phase == LinkPhase::TlsReady) {
      if ((phases_ & static_cast<uint8_t>(LinkPhase::HasAddress)) == 0) return false;
    }
    phases_ = static_cast<uint8_t>(phases_ | bit);
    return true;
  }

  bool has(LinkPhase phase) const {
    return (phases_ & static_cast<uint8_t>(phase)) != 0;
  }

  void invalidate() {
    phases_ = 0;
  }

 private:
  uint32_t next_ = 0;
  uint32_t current_ = 0;
  uint8_t phases_ = 0;
};

// The adapter owns the real operations; this contract owns order, pairing and
// partial-failure rollback.  Fixed order:
//   DriverLease -> MemoryReservation -> FontLease -> SntpHold -> CpuPolicy -> Claim
// and the reverse on the last release.  releaseFonts() must restore the faces
// synchronously: the session's lifetime, not a later main-loop tick, is the restore
// trigger.
class RadioSessionHooks {
 public:
  virtual ~RadioSessionHooks() = default;
  virtual Result acquireDriver() = 0;
  virtual void releaseDriver() = 0;
  virtual Result reserveMemory() = 0;
  virtual void releaseMemory() = 0;
  virtual Result acquireFonts() = 0;
  virtual void releaseFonts() = 0;
  virtual Result suspendSntp() = 0;
  virtual void resumeSntp() = 0;
  virtual Result applyCpuPolicy() = 0;
  virtual void releaseCpuPolicy() = 0;
  virtual Result acquireClaim() = 0;
  virtual void releaseClaim() = 0;
};

class RadioSession {
 public:
  enum Resource : uint8_t {
    Driver = 1u << 0,
    Memory = 1u << 1,
    Font = 1u << 2,
    Sntp = 1u << 3,
    Cpu = 1u << 4,
    Claim = 1u << 5,
  };

  explicit RadioSession(RadioSessionHooks& hooks) : hooks_(hooks) {}
  ~RadioSession() { release(); }

  RadioSession(const RadioSession&) = delete;
  RadioSession& operator=(const RadioSession&) = delete;

  Result begin() {
    if (depth_ > 0) {
      ++depth_;
      return Result::success();
    }
    Result result = Result::success();
    for (uint8_t index = 0; index < kResourceCount; ++index) {
      const Resource resource = kOrder[index];
      result = acquire(resource);
      if (!result.ok()) {
        releaseAcquired();
        lastError_ = result;
        return result;
      }
    }
    depth_ = 1;
    lastError_ = Result::success();
    return Result::success();
  }

  bool release() {
    if (depth_ == 0) return false;
    --depth_;
    if (depth_ == 0) releaseAcquired();
    return true;
  }

  bool active() const { return depth_ > 0; }
  int depth() const { return depth_; }
  const Result& lastError() const { return lastError_; }

 private:
  static constexpr uint8_t kResourceCount = 6;
  static constexpr Resource kOrder[kResourceCount] = {
      Driver, Memory, Font, Sntp, Cpu, Claim,
  };

  Result acquire(Resource resource) {
    Result result;
    switch (resource) {
      case Driver: result = hooks_.acquireDriver(); break;
      case Memory: result = hooks_.reserveMemory(); break;
      case Font: result = hooks_.acquireFonts(); break;
      case Sntp: result = hooks_.suspendSntp(); break;
      case Cpu: result = hooks_.applyCpuPolicy(); break;
      case Claim: result = hooks_.acquireClaim(); break;
    }
    if (result.ok()) acquired_ = static_cast<uint8_t>(acquired_ | resource);
    return result;
  }

  void releaseOne(Resource resource) {
    if ((acquired_ & resource) == 0) return;
    acquired_ = static_cast<uint8_t>(acquired_ & ~resource);
    switch (resource) {
      case Driver: hooks_.releaseDriver(); break;
      case Memory: hooks_.releaseMemory(); break;
      case Font: hooks_.releaseFonts(); break;
      case Sntp: hooks_.resumeSntp(); break;
      case Cpu: hooks_.releaseCpuPolicy(); break;
      case Claim: hooks_.releaseClaim(); break;
    }
  }

  void releaseAcquired() {
    for (int index = kResourceCount - 1; index >= 0; --index) {
      releaseOne(kOrder[index]);
    }
  }

  RadioSessionHooks& hooks_;
  uint8_t acquired_ = 0;
  int depth_ = 0;
  Result lastError_{};
};

}  // namespace contracts
