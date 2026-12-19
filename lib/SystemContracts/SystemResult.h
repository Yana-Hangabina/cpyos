#pragma once

#include <cstddef>
#include <cstdint>

namespace contracts {

// One vocabulary for every service boundary.  Unknown is deliberately distinct
// from Absent: a refused internal-flash read is not proof that the resource is
// missing, and Degraded must stay observable instead of collapsing into Success.
enum class Status : uint8_t {
  Success,
  Degraded,
  Busy,
  Unsupported,
  Absent,
  Unknown,
  ResourceExhausted,
  Cancelled,
  Timeout,
  PermissionDenied,
  Corrupted,
};

constexpr const char* statusName(Status status) {
  switch (status) {
    case Status::Success: return "Success";
    case Status::Degraded: return "Degraded";
    case Status::Busy: return "Busy";
    case Status::Unsupported: return "Unsupported";
    case Status::Absent: return "Absent";
    case Status::Unknown: return "Unknown";
    case Status::ResourceExhausted: return "ResourceExhausted";
    case Status::Cancelled: return "Cancelled";
    case Status::Timeout: return "Timeout";
    case Status::PermissionDenied: return "PermissionDenied";
    case Status::Corrupted: return "Corrupted";
  }
  return "Unknown";
}

enum class MemoryClass : uint8_t {
  InternalDMA,
  InternalHeap,
  PSRAM,
  Render,
  SD,
  TaskStack,
};

constexpr const char* memoryClassName(MemoryClass kind) {
  switch (kind) {
    case MemoryClass::InternalDMA: return "InternalDMA";
    case MemoryClass::InternalHeap: return "InternalHeap";
    case MemoryClass::PSRAM: return "PSRAM";
    case MemoryClass::Render: return "Render";
    case MemoryClass::SD: return "SD";
    case MemoryClass::TaskStack: return "TaskStack";
  }
  return "Unknown";
}

// Every memory refusal carries enough to explain and decide:
// what class ran out, how much was needed / available, who holds the pool,
// and whether degrade / retry / reboot is possible.
struct MemoryRefusal {
  MemoryClass resource = MemoryClass::InternalHeap;
  size_t required = 0;
  size_t available = 0;
  const char* mainHolder = "";
  bool canDegrade = false;
  bool canRetry = false;
  bool needsReboot = false;
};

struct Result {
  Status status = Status::Success;
  const char* detail = nullptr;
  int code = 0;
  bool hasMemory = false;
  MemoryRefusal memory{};

  constexpr bool ok() const { return status == Status::Success; }
  constexpr bool degraded() const { return status == Status::Degraded; }
  constexpr bool failed() const { return status != Status::Success && status != Status::Degraded; }

  static constexpr Result success() { return Result{}; }
  static constexpr Result degradedWith(const char* why, int faultCode = 0) {
    Result r;
    r.status = Status::Degraded;
    r.detail = why;
    r.code = faultCode;
    return r;
  }
  static constexpr Result failed(Status status, const char* why = nullptr, int faultCode = 0) {
    Result r;
    r.status = status;
    r.detail = why;
    r.code = faultCode;
    return r;
  }
  static constexpr Result refused(const MemoryRefusal& refusal, const char* why = nullptr) {
    Result r;
    r.status = Status::ResourceExhausted;
    r.detail = why;
    r.hasMemory = true;
    r.memory = refusal;
    return r;
  }
};

}  // namespace contracts
