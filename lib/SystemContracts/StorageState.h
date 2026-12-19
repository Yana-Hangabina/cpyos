#pragma once

#include <cstdint>
#include <initializer_list>

#include "SystemResult.h"

namespace contracts {

// Single owner for SD mount states.  MountedRO is a write self-test verdict,
// not permanent absence; recovery may return to RW or Degraded.  Unknown means
// the guard refused to answer, and must never be reported as Absent.
enum class StorageState : uint8_t {
  Unmounted,
  Mounting,
  MountedRW,
  MountedRO,
  Degraded,
  Recovering,
  Unknown,
};

constexpr const char* storageStateName(StorageState state) {
  switch (state) {
    case StorageState::Unmounted: return "Unmounted";
    case StorageState::Mounting: return "Mounting";
    case StorageState::MountedRW: return "MountedRW";
    case StorageState::MountedRO: return "MountedRO";
    case StorageState::Degraded: return "Degraded";
    case StorageState::Recovering: return "Recovering";
    case StorageState::Unknown: return "Unknown";
  }
  return "Unknown";
}

constexpr bool storageReadable(StorageState state) {
  return state == StorageState::MountedRW || state == StorageState::MountedRO ||
         state == StorageState::Degraded;
}

constexpr bool storageWritable(StorageState state) {
  return state == StorageState::MountedRW;
}

constexpr Status storageStatus(StorageState state) {
  switch (state) {
    case StorageState::MountedRW: return Status::Success;
    case StorageState::MountedRO:
    case StorageState::Degraded: return Status::Degraded;
    case StorageState::Unknown: return Status::Unknown;
    case StorageState::Unmounted: return Status::Absent;
    case StorageState::Mounting:
    case StorageState::Recovering: return Status::Busy;
  }
  return Status::Unknown;
}

// Transition table.  Unknown and Absent are distinct answers; a degraded card
// can be retried without pretending it was removed.
struct StorageStateMachine {
  StorageState state = StorageState::Unknown;

  bool transition(StorageState next) {
    if (state == next) return true;
    switch (state) {
      case StorageState::Unknown:
        return go(next, {StorageState::Unmounted, StorageState::Mounting, StorageState::Unknown});
      case StorageState::Unmounted:
        return go(next, {StorageState::Mounting, StorageState::Unknown});
      case StorageState::Mounting:
        return go(next, {StorageState::MountedRW, StorageState::MountedRO,
                         StorageState::Degraded, StorageState::Unmounted,
                         StorageState::Unknown});
      case StorageState::MountedRW:
        return go(next, {StorageState::MountedRO, StorageState::Degraded,
                         StorageState::Recovering, StorageState::Unmounted,
                         StorageState::Unknown});
      case StorageState::MountedRO:
        return go(next, {StorageState::MountedRW, StorageState::Degraded,
                         StorageState::Recovering, StorageState::Unmounted,
                         StorageState::Unknown});
      case StorageState::Degraded:
        return go(next, {StorageState::MountedRW, StorageState::MountedRO,
                         StorageState::Recovering, StorageState::Unmounted,
                         StorageState::Unknown});
      case StorageState::Recovering:
        return go(next, {StorageState::MountedRW, StorageState::MountedRO,
                         StorageState::Degraded, StorageState::Unmounted,
                         StorageState::Unknown});
    }
    return false;
  }

 private:
  bool go(StorageState next, std::initializer_list<StorageState> allowed) {
    if (!anyOf(next, allowed)) return false;
    state = next;
    return true;
  }

  static bool anyOf(StorageState next, std::initializer_list<StorageState> allowed) {
    for (StorageState candidate : allowed) {
      if (candidate == next) return true;
    }
    return false;
  }
};

}  // namespace contracts
