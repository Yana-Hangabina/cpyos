#pragma once

#include <cstddef>
#include <cstdint>

#include "SystemResult.h"

namespace contracts {

struct MemoryBudget {
  MemoryClass resource = MemoryClass::InternalHeap;
  size_t required = 0;
  const char* holder = "";
  bool canDegrade = false;
  bool canRetry = true;
  bool needsReboot = false;
};

inline Result chargeBudget(const MemoryBudget& budget, size_t available) {
  if (available >= budget.required) return Result::success();
  MemoryRefusal refusal;
  refusal.resource = budget.resource;
  refusal.required = budget.required;
  refusal.available = available;
  refusal.mainHolder = budget.holder;
  refusal.canDegrade = budget.canDegrade;
  refusal.canRetry = budget.canRetry;
  refusal.needsReboot = budget.needsReboot;
  return Result::refused(refusal, "memory budget insufficient");
}

}  // namespace contracts
