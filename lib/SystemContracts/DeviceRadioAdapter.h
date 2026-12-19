#pragma once

#include <cstdint>

#include "RadioSession.h"

namespace contracts {

// Board-independent radio policy.  Both the Read Pico adapter (Arduino-ESP32
// radio + internal flash driver) and the Metalio Plus compat adapter (ESP-IDF
// station events) drive the same session/latch semantics; only these numbers
// and capability flags differ.
enum class RadioDevice : uint8_t {
  ReadPico,
  MetalioPlus,
};

struct RadioDevicePolicy {
  bool driverStaysResident;
  bool coldInitGate;
  uint32_t coldInitNeedBytes;
  uint32_t deepReleaseNeedBytes;
  uint32_t handshakeHeadroomBytes;
  bool sleepQualified;
  bool sdReadOnlyEscape;
};

constexpr RadioDevicePolicy policyFor(RadioDevice device) {
  switch (device) {
    case RadioDevice::ReadPico:
      // Measured on readpico: 44 KiB cold init / 30 KiB after deep release,
      // 12 KiB handshake headroom.  Sleep is qualified on this board.
      return RadioDevicePolicy{true, true, 44u * 1024u, 30u * 1024u,
                               12u * 1024u, true, false};
    case RadioDevice::MetalioPlus:
      // ESP32-S31 compat adapter pays the driver cost through the same gate;
      // sleep is not qualified on Plus yet and must stay Unsupported.
      return RadioDevicePolicy{true, true, 44u * 1024u, 30u * 1024u,
                               12u * 1024u, false, true};
  }
  return RadioDevicePolicy{true, true, 44u * 1024u, 30u * 1024u,
                           12u * 1024u, false, false};
}

enum class StationEvent : uint8_t {
  Associated,
  GotIp,
  LostIp,
  Disconnected,
};

// Shared event latch for both device adapters.  Events carry the attempt
// generation they belong to; stale events cannot promote or fail a new attempt.
// LostIp before association means "no lease right now", not a failed attempt.
class StationEventLatch {
 public:
  uint32_t begin() {
    generation_ = tracker_.begin();
    failed_ = false;
    lastReason_ = 0;
    associated_ = false;
    gotIp_ = false;
    return generation_;
  }

  uint32_t generation() const { return generation_; }
  bool associated() const { return associated_; }
  bool gotIp() const { return gotIp_; }
  bool failed() const { return failed_; }
  uint8_t lastReason() const { return lastReason_; }

  bool onEvent(uint32_t generation, StationEvent event, uint8_t reason = 0) {
    if (generation == 0 || generation != generation_) return false;
    switch (event) {
      case StationEvent::Associated:
        associated_ = true;
        return tracker_.note(generation, LinkPhase::Associated);
      case StationEvent::GotIp:
        gotIp_ = true;
        associated_ = true;
        return tracker_.note(generation, LinkPhase::HasAddress);
      case StationEvent::LostIp:
        // Only a lease that existed can be lost; startup LOST_IP is ignored.
        if (!gotIp_) return false;
        gotIp_ = false;
        return true;
      case StationEvent::Disconnected:
        lastReason_ = reason;
        failed_ = true;
        gotIp_ = false;
        associated_ = false;
        return true;
    }
    return false;
  }

  bool tlsReady(uint32_t generation) {
    if (generation == 0 || generation != generation_) return false;
    if (!gotIp_ || failed_) return false;
    return tracker_.note(generation, LinkPhase::TlsReady);
  }

 private:
  AttemptTracker tracker_;
  uint32_t generation_ = 0;
  uint8_t lastReason_ = 0;
  bool associated_ = false;
  bool gotIp_ = false;
  bool failed_ = false;
};

}  // namespace contracts
