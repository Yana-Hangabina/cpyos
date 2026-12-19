#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "SystemContracts/AtomicWrite.h"
#include "SystemContracts/DeviceRadioAdapter.h"
#include "SystemContracts/DisplayIntent.h"
#include "SystemContracts/FontResourceSet.h"
#include "SystemContracts/MemoryBudget.h"
#include "SystemContracts/RadioSession.h"
#include "SystemContracts/StorageState.h"
#include "SystemContracts/SystemResult.h"

using contracts::AttemptTracker;
using contracts::CancellationToken;
using contracts::LinkPhase;
using contracts::MemoryClass;
using contracts::MemoryRefusal;
using contracts::RadioSession;
using contracts::RadioSessionHooks;
using contracts::Result;
using contracts::AtomicWriteOps;
using contracts::AtomicWriteStage;
using contracts::DisplayWaveform;
using contracts::FontReclaimLevel;
using contracts::FontResourceSet;
using contracts::FontRole;
using contracts::MemoryBudget;
using contracts::RadioDevice;
using contracts::RefreshIntent;
using contracts::StationEvent;
using contracts::StationEventLatch;
using contracts::Status;
using contracts::StorageState;
using contracts::StorageStateMachine;

namespace {

struct FakeHooks final : RadioSessionHooks {
  std::vector<std::string> log;
  int failAt = -1;
  Result failure = Result::failed(Status::Unknown, "injected");

  Result step(int index, const char* name) {
    log.emplace_back(name);
    if (index == failAt) return failure;
    return Result::success();
  }
  Result acquireDriver() override { return step(0, "acquireDriver"); }
  void releaseDriver() override { log.emplace_back("releaseDriver"); }
  Result reserveMemory() override { return step(1, "reserveMemory"); }
  void releaseMemory() override { log.emplace_back("releaseMemory"); }
  Result acquireFonts() override { return step(2, "acquireFonts"); }
  void releaseFonts() override { log.emplace_back("releaseFonts"); }
  Result suspendSntp() override { return step(3, "suspendSntp"); }
  void resumeSntp() override { log.emplace_back("resumeSntp"); }
  Result applyCpuPolicy() override { return step(4, "applyCpuPolicy"); }
  void releaseCpuPolicy() override { log.emplace_back("releaseCpuPolicy"); }
  Result acquireClaim() override { return step(5, "acquireClaim"); }
  void releaseClaim() override { log.emplace_back("releaseClaim"); }
};

const char* const kAcquireOrder[] = {
    "acquireDriver", "reserveMemory", "acquireFonts",
    "suspendSntp", "applyCpuPolicy", "acquireClaim",
};
const char* const kReleaseOrder[] = {
    "releaseClaim", "releaseCpuPolicy", "resumeSntp",
    "releaseFonts", "releaseMemory", "releaseDriver",
};

void test_fixed_order_and_reverse_release() {
  FakeHooks hooks;
  RadioSession session(hooks);
  const Result result = session.begin();
  assert(result.ok());
  assert(session.active());
  assert(hooks.log.size() == 6);
  for (size_t i = 0; i < 6; ++i) assert(hooks.log[i] == kAcquireOrder[i]);

  assert(session.release());
  assert(!session.active());
  assert(hooks.log.size() == 12);
  for (size_t i = 0; i < 6; ++i) assert(hooks.log[6 + i] == kReleaseOrder[i]);
  // Extra release is refused and calls no hook a second time.
  assert(!session.release());
  assert(hooks.log.size() == 12);
}

void test_nested_session_acquires_once_and_releases_once() {
  FakeHooks hooks;
  RadioSession session(hooks);
  assert(session.begin().ok());
  assert(session.begin().ok());
  assert(session.depth() == 2);
  assert(hooks.log.size() == 6);
  assert(session.release());
  assert(hooks.log.size() == 6);
  assert(session.active());
  assert(session.release());
  assert(hooks.log.size() == 12);
  assert(!session.active());
}

void test_destructor_releases_like_explicit_release() {
  FakeHooks hooks;
  {
    RadioSession session(hooks);
    assert(session.begin().ok());
  }
  assert(hooks.log.size() == 12);
  assert(hooks.log.back() == "releaseDriver");
}

void test_failure_rolls_back_only_what_was_acquired() {
  FakeHooks hooks;
  MemoryRefusal refusal;
  refusal.resource = MemoryClass::InternalDMA;
  refusal.required = 43000;
  refusal.available = 18000;
  refusal.mainHolder = "render";
  refusal.canRetry = true;
  hooks.failAt = 2;
  hooks.failure = Result::refused(refusal, "radio headroom");

  RadioSession session(hooks);
  const Result result = session.begin();
  assert(result.status == Status::ResourceExhausted);
  assert(result.hasMemory);
  assert(result.memory.resource == MemoryClass::InternalDMA);
  assert(result.memory.required == 43000);
  assert(result.memory.available == 18000);
  assert(result.memory.mainHolder == std::string("render"));
  assert(result.memory.canRetry);
  assert(!session.active());
  assert(session.lastError().status == Status::ResourceExhausted);
  assert(session.lastError().hasMemory);

  const std::vector<std::string> expected = {
      "acquireDriver", "reserveMemory", "acquireFonts",
      "releaseMemory", "releaseDriver",
  };
  assert(hooks.log == expected);

  // A second attempt after the cause clears starts from a clean slate.
  hooks.failAt = -1;
  hooks.log.clear();
  assert(session.begin().ok());
  assert(hooks.log.size() == 6);
}

void test_failure_at_every_stage_never_leaks_a_resource() {
  for (int fail = 0; fail < 6; ++fail) {
    FakeHooks hooks;
    hooks.failAt = fail;
    RadioSession session(hooks);
    assert(!session.begin().ok());
    assert(!session.active());
    int releases = 0;
    for (const auto& entry : hooks.log) {
      if (entry.rfind("release", 0) == 0 || entry == "resumeSntp") ++releases;
    }
    assert(releases == fail);
  }
}

void test_cancellation_reaches_late_bound_transport_once() {
  CancellationToken token;
  int calls = 0;
  int contextValue = 0;
  const auto callback = [](void* context) {
    ++*static_cast<int*>(context);
  };
  token.bind(callback, &calls);
  token.cancel();
  token.cancel();
  assert(token.cancelled());
  assert(calls == 1);

  // Binding after cancellation fires immediately: the gap cannot swallow it.
  token.bind(callback, &contextValue);
  assert(contextValue == 1);
  token.reset();
  assert(!token.cancelled());
  token.cancel();
  assert(calls == 1);
  assert(contextValue == 1);
}

void test_attempt_generation_isolates_stale_events() {
  AttemptTracker tracker;
  const uint32_t first = tracker.begin();
  assert(first != 0);
  assert(tracker.note(first, LinkPhase::Associated));
  assert(tracker.has(LinkPhase::Associated));
  assert(!tracker.has(LinkPhase::HasAddress));

  const uint32_t second = tracker.begin();
  assert(second != first && second != 0);
  assert(!tracker.note(first, LinkPhase::HasAddress));
  assert(!tracker.has(LinkPhase::Associated));
  assert(!tracker.has(LinkPhase::HasAddress));

  assert(!tracker.note(second, LinkPhase::TlsReady));
  assert(!tracker.has(LinkPhase::TlsReady));
  assert(tracker.note(second, LinkPhase::HasAddress));
  assert(tracker.has(LinkPhase::Associated));
  assert(tracker.has(LinkPhase::HasAddress));
  assert(tracker.note(second, LinkPhase::TlsReady));
  assert(tracker.has(LinkPhase::TlsReady));
  assert(tracker.note(second, LinkPhase::Associated));
  assert(!tracker.note(0, LinkPhase::Associated));
  tracker.invalidate();
  assert(!tracker.has(LinkPhase::TlsReady));
}

void test_status_vocabulary_and_refusal_fields() {
  assert(Status::Unknown != Status::Absent);
  assert(std::string(contracts::statusName(Status::Success)) == "Success");
  assert(std::string(contracts::statusName(Status::ResourceExhausted)) == "ResourceExhausted");
  assert(std::string(contracts::statusName(Status::PermissionDenied)) == "PermissionDenied");
  assert(Result::success().ok());
  assert(!Result::success().degraded());
  assert(Result::degradedWith("cache stale", 7).degraded());
  assert(Result::degradedWith("cache stale", 7).code == 7);
  assert(Result::failed(Status::Unknown, "guarded read refused").failed());

  MemoryRefusal memory;
  memory.resource = MemoryClass::InternalDMA;
  memory.required = 1024;
  memory.available = 512;
  memory.mainHolder = "font-cache";
  memory.canDegrade = true;
  memory.canRetry = true;
  memory.needsReboot = false;
  const Result refused = Result::refused(memory, "no contiguous block");
  assert(refused.status == Status::ResourceExhausted);
  assert(refused.hasMemory);
  assert(refused.memory.required == 1024);
  assert(refused.memory.canDegrade);
  assert(!refused.memory.needsReboot);
}

void test_device_radio_policies_and_shared_latch() {
  const auto pico = contracts::policyFor(RadioDevice::ReadPico);
  const auto plus = contracts::policyFor(RadioDevice::MetalioPlus);
  assert(pico.sleepQualified);
  assert(!plus.sleepQualified);
  assert(plus.sdReadOnlyEscape && !pico.sdReadOnlyEscape);
  assert(pico.coldInitNeedBytes == plus.coldInitNeedBytes);

  for (int device = 0; device < 2; ++device) {
    StationEventLatch latch;
    const uint32_t first = latch.begin();
    assert(!latch.onEvent(0, StationEvent::Associated));
    assert(!latch.onEvent(first, StationEvent::LostIp));
    assert(latch.onEvent(first, StationEvent::Associated));
    assert(latch.onEvent(first, StationEvent::GotIp));
    assert(latch.associated() && latch.gotIp());
    assert(latch.tlsReady(first));
    const uint32_t second = latch.begin();
    assert(second != first);
    assert(!latch.onEvent(first, StationEvent::Disconnected, 202));
    assert(!latch.failed());
    assert(!latch.tlsReady(first));
    assert(latch.onEvent(second, StationEvent::Disconnected, 201));
    assert(latch.failed() && latch.lastReason() == 201);
    assert(!latch.associated() && !latch.gotIp());
  }
}

void test_memory_budget_refusal_is_explainable() {
  MemoryBudget budget;
  budget.resource = MemoryClass::InternalDMA;
  budget.required = 44000;
  budget.holder = "render";
  budget.canDegrade = false;
  budget.canRetry = true;
  assert(contracts::chargeBudget(budget, 50000).ok());
  const Result refused = contracts::chargeBudget(budget, 18000);
  assert(refused.status == Status::ResourceExhausted);
  assert(refused.hasMemory);
  assert(refused.memory.resource == MemoryClass::InternalDMA);
  assert(refused.memory.required == 44000);
  assert(refused.memory.available == 18000);
  assert(refused.memory.mainHolder == std::string("render"));
  assert(refused.memory.canRetry);
}

void test_storage_state_machine_keeps_unknown_distinct() {
  assert(StorageState::Unknown != StorageState::Unmounted);
  assert(contracts::storageStatus(StorageState::Unknown) == Status::Unknown);
  assert(contracts::storageStatus(StorageState::Unmounted) == Status::Absent);
  assert(!contracts::storageReadable(StorageState::Unknown));
  assert(contracts::storageReadable(StorageState::MountedRO));
  assert(!contracts::storageWritable(StorageState::MountedRO));

  StorageStateMachine machine;
  assert(machine.transition(StorageState::Mounting));
  assert(machine.transition(StorageState::MountedRW));
  assert(machine.transition(StorageState::MountedRO));
  assert(machine.transition(StorageState::Recovering));
  assert(machine.transition(StorageState::MountedRW));
  assert(machine.transition(StorageState::Recovering));
  assert(machine.transition(StorageState::MountedRW));
  assert(machine.transition(StorageState::Unmounted));
  assert(!machine.transition(StorageState::MountedRW));
}

void test_font_resource_set_missing_glyph_regression() {
  FontResourceSet set;
  assert(set.registerFace(FontRole::UiBody, 1, 0x20, 0x7E, FontReclaimLevel::UiFaces));
  assert(set.registerFace(FontRole::UiBody, 2, 0x4E00, 0x9FFF, FontReclaimLevel::UiFaces));
  assert(set.covers(FontRole::UiBody, 0x4E2D));
  assert(!set.covers(FontRole::ReaderBody, 0x4E2D));
  assert(set.acquire(FontRole::UiBody));
  assert(set.release(FontRole::UiBody, FontReclaimLevel::UiFaces) == 2);
  assert(set.activeReclaim() == FontReclaimLevel::UiFaces);
  const Result failed = set.restore(false);
  assert(failed.degraded());
  assert(!set.covers(FontRole::UiBody, 0x4E2D));
  assert(set.restore(true).ok());
  assert(set.covers(FontRole::UiBody, 0x4E2D));
  assert(set.activeReclaim() == FontReclaimLevel::None);
  assert(set.restoreGeneration() >= 2);
}

void test_display_intents_map_to_device_policy() {
  const auto pico = contracts::displayPolicyFor(false);
  const auto plus = contracts::displayPolicyFor(true);
  assert(!contracts::planRefresh(RefreshIntent::StandbyFrame, plus, 0, false).supported);
  assert(contracts::planRefresh(RefreshIntent::TextQuality, pico, 0, false).waveform == DisplayWaveform::GL16);
  assert(contracts::planRefresh(RefreshIntent::TextQuality, pico, 32, false).waveform == DisplayWaveform::GC16);
  assert(contracts::planRefresh(RefreshIntent::FastPage, pico, 0, true).deferred);
  const auto plusStandby = contracts::planRefresh(RefreshIntent::StandbyFrame, plus, 0, false);
  assert(!plusStandby.supported);
  const auto plusRegional = contracts::planRefresh(RefreshIntent::RegionalChange, plus, 0, false);
  assert(!plusRegional.supported && plusRegional.fullScreen);
}

struct FakeAtomicOps final : AtomicWriteOps {
  bool existing = true;
  int failAt = 0;  // 0 none, 1 write, 2 verify, 3 backup, 4 replace, 5 verifyFinal
  int stage = 0;
  std::string live = "old-data";
  std::string temp;
  std::string backup;
  bool tempDiscarded = false;

  bool hasExisting() override { return existing; }
  bool writeTemp() override { temp = "new-data"; return failAt != 1; }
  bool verifyTemp() override { return failAt != 2; }
  bool backupExisting() override {
    if (failAt == 3) return false;
    backup = live;
    return true;
  }
  bool replaceFinal() override {
    if (failAt == 4) return false;
    live = temp;
    return true;
  }
  bool verifyFinal() override { return failAt != 5; }
  bool restoreBackup() override {
    if (backup.empty()) return false;
    live = backup;
    return true;
  }
  void discardTemp() override {
    temp.clear();
    tempDiscarded = true;
  }
};

void test_atomic_write_never_loses_previous_data() {
  for (int fault = 1; fault <= 5; ++fault) {
    FakeAtomicOps ops;
    ops.failAt = fault;
    AtomicWriteStage failedAt = AtomicWriteStage::WriteTemp;
    const Result result = contracts::executeAtomicWrite(ops, &failedAt);
    assert(result.failed());
    assert(ops.live == "old-data");
    assert(ops.tempDiscarded);
    if (fault == 1) assert(failedAt == AtomicWriteStage::WriteTemp);
    if (fault == 2) assert(failedAt == AtomicWriteStage::VerifyTemp);
    if (fault == 3) assert(failedAt == AtomicWriteStage::BackupExisting);
    if (fault == 4) assert(failedAt == AtomicWriteStage::ReplaceFinal);
    if (fault == 5) assert(failedAt == AtomicWriteStage::VerifyFinal);
  }
  FakeAtomicOps ok;
  assert(contracts::executeAtomicWrite(ok).ok());
  assert(ok.live == "new-data");
  FakeAtomicOps fresh;
  fresh.existing = false;
  assert(contracts::executeAtomicWrite(fresh).ok());
  assert(fresh.live == "new-data");
}

}  // namespace

int main() {
  test_fixed_order_and_reverse_release();
  test_nested_session_acquires_once_and_releases_once();
  test_destructor_releases_like_explicit_release();
  test_failure_rolls_back_only_what_was_acquired();
  test_failure_at_every_stage_never_leaks_a_resource();
  test_cancellation_reaches_late_bound_transport_once();
  test_attempt_generation_isolates_stale_events();
  test_status_vocabulary_and_refusal_fields();
  test_device_radio_policies_and_shared_latch();
  test_memory_budget_refusal_is_explainable();
  test_storage_state_machine_keeps_unknown_distinct();
  test_font_resource_set_missing_glyph_regression();
  test_display_intents_map_to_device_policy();
  test_atomic_write_never_loses_previous_data();
  std::puts("system contracts: all assertions passed");
  return 0;
}
