// Host regression for lib/Memory/NetworkReclaim.h.
//
// The field evidence behind this header: of 265 readpico reclaims, internal
// `largest` was under 32 KiB in 265/265 samples before the release and still under
// it in 264/265 after, internal free gained a median of 0 bytes, and the release
// paid out in PSRAM. A gate that fires on internal RAM therefore costs the UI its
// CJK coverage (the 0.8.2 tofu report) for no memory at all -- so the checks below
// pin the split: PSRAM decides, internal RAM is only reported.
#include <cstdio>

#include "NetworkReclaim.h"

namespace {

int checks = 0;
int failures = 0;

void check(const bool ok, const char* what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what);
  }
}

using memory::reclaim::Snapshot;

// A snapshot with every pool healthy.
Snapshot healthy() {
  return Snapshot{memory::reclaim::kMinFreePsram, memory::reclaim::kMinLargestPsramBlock,
                  memory::reclaim::kInternalFreeWatch, memory::reclaim::kInternalLargestWatch};
}

void testPsramShortReleases() {
  Snapshot freeLow = healthy();
  freeLow.freePsram = memory::reclaim::kMinFreePsram - 1;
  check(memory::reclaim::shouldReleaseRenderMemory(freeLow), "PSRAM free below the reserve releases");

  Snapshot largestLow = healthy();
  largestLow.largestPsramBlock = memory::reclaim::kMinLargestPsramBlock - 1;
  check(memory::reclaim::shouldReleaseRenderMemory(largestLow),
        "a fragmented PSRAM heap (largest block under the threshold) releases");

  // The case a free-bytes-only test cannot see: plenty free, nothing contiguous.
  Snapshot fragmented = healthy();
  fragmented.freePsram = 4u * 1024u * 1024u;
  fragmented.largestPsramBlock = 64u * 1024u;
  check(memory::reclaim::shouldReleaseRenderMemory(fragmented),
        "4 MB free but 64 KiB contiguous still releases: fragmentation is what breaks the consumers");

  Snapshot both = healthy();
  both.freePsram = 0;
  both.largestPsramBlock = 0;
  check(memory::reclaim::shouldReleaseRenderMemory(both), "nothing left in PSRAM at all releases");
}

void testInternalShortAloneKeepsFonts() {
  // The regression this header exists for: internal RAM starved exactly as the
  // field log shows it (largest 7,156 B), PSRAM healthy.
  Snapshot internalShort = healthy();
  internalShort.freeInternal = 0;
  internalShort.largestInternalBlock = 0;
  check(memory::reclaim::internalLooksShort(internalShort), "the internal shortfall is still visible");
  check(!memory::reclaim::shouldReleaseRenderMemory(internalShort),
        "internal RAM short alone must NOT release the UI fonts");

  // Each internal number separately, because either one used to sit in the OR.
  Snapshot freeOnly = healthy();
  freeOnly.freeInternal = memory::reclaim::kInternalFreeWatch - 1;
  check(!memory::reclaim::shouldReleaseRenderMemory(freeOnly), "internal free alone does not release");

  Snapshot largestOnly = healthy();
  largestOnly.largestInternalBlock = memory::reclaim::kInternalLargestWatch - 1;
  check(!memory::reclaim::shouldReleaseRenderMemory(largestOnly), "internal largest alone does not release");
}

void testHealthyKeepsFonts() {
  const Snapshot memory = healthy();
  check(!memory::reclaim::shouldReleaseRenderMemory(memory), "healthy PSRAM keeps the fonts loaded");
  check(!memory::reclaim::internalLooksShort(memory), "healthy internal RAM is not reported as short");

  Snapshot roomy = healthy();
  roomy.freePsram = 4u * 1024u * 1024u;
  roomy.largestPsramBlock = 3u * 1024u * 1024u;
  roomy.freeInternal = 80u * 1024u;
  roomy.largestInternalBlock = 40u * 1024u;
  check(!memory::reclaim::shouldReleaseRenderMemory(roomy), "a roomy device never reclaims");
}

void testBoundariesAreExclusive() {
  // Exactly at each threshold is healthy; one byte below is not. Both directions
  // are checked so neither `<` nor `<=` can drift without a red run.
  const Snapshot atFree{memory::reclaim::kMinFreePsram, memory::reclaim::kMinLargestPsramBlock,
                        memory::reclaim::kInternalFreeWatch, memory::reclaim::kInternalLargestWatch};
  const Snapshot belowFree{memory::reclaim::kMinFreePsram - 1, memory::reclaim::kMinLargestPsramBlock,
                           memory::reclaim::kInternalFreeWatch, memory::reclaim::kInternalLargestWatch};
  check(!memory::reclaim::shouldReleaseRenderMemory(atFree), "PSRAM free exactly at the reserve is healthy");
  check(memory::reclaim::shouldReleaseRenderMemory(belowFree), "one byte below the free reserve releases");

  const Snapshot atLargest{memory::reclaim::kMinFreePsram, memory::reclaim::kMinLargestPsramBlock,
                           memory::reclaim::kInternalFreeWatch, memory::reclaim::kInternalLargestWatch};
  const Snapshot belowLargest{memory::reclaim::kMinFreePsram, memory::reclaim::kMinLargestPsramBlock - 1,
                              memory::reclaim::kInternalFreeWatch, memory::reclaim::kInternalLargestWatch};
  check(!memory::reclaim::shouldReleaseRenderMemory(atLargest), "largest block exactly at the threshold is healthy");
  check(memory::reclaim::shouldReleaseRenderMemory(belowLargest),
        "one byte below the largest-block threshold releases");

  check(!memory::reclaim::internalLooksShort(atFree), "internal free exactly at the watch value is not short");
  check(memory::reclaim::internalLooksShort(
            Snapshot{memory::reclaim::kMinFreePsram, memory::reclaim::kMinLargestPsramBlock,
                     memory::reclaim::kInternalFreeWatch - 1, memory::reclaim::kInternalLargestWatch}),
        "internal free one byte under the watch value is short");
}

void testSimulatorSnapshotIsHealthy() {
  // The snapshot a build without esp heap caps reports
  // (NetworkStartup.cpp readMemorySnapshot()). It has to sit on the healthy side,
  // or the simulator would reclaim on every bring-up while a device does not.
  const Snapshot memory = memory::reclaim::kHealthySnapshot;
  check(!memory::reclaim::shouldReleaseRenderMemory(memory), "the simulator snapshot does not release");
  check(!memory::reclaim::internalLooksShort(memory), "the simulator snapshot is not reported as short");
  check(memory.freePsram == memory::reclaim::kMinFreePsram, "the simulator reports the PSRAM free boundary");
  check(memory.largestPsramBlock == memory::reclaim::kMinLargestPsramBlock,
        "the simulator reports the PSRAM largest-block boundary");
  check(memory.freeInternal == memory::reclaim::kInternalFreeWatch, "the simulator reports the internal watch value");
  check(memory.largestInternalBlock == memory::reclaim::kInternalLargestWatch,
        "the simulator reports the internal largest watch value");
}

void testThresholdsAreOrderedAsDocumented() {
  // kMinLargestPsramBlock must stay below the 2 MiB browser buffer that pairs its
  // own release, and above the per-allocation reserves the loaders keep (64 KiB).
  // A change that inverts either relationship is a policy change, not a tweak.
  check(memory::reclaim::kMinLargestPsramBlock < 2u * 1024u * 1024u,
        "the largest-block threshold stays under the browser's self-paired 2 MiB buffer");
  check(memory::reclaim::kMinLargestPsramBlock > 64u * 1024u,
        "the largest-block threshold stays above the per-allocation reserves");
  check(memory::reclaim::kMinFreePsram >= memory::reclaim::kMinLargestPsramBlock / 8,
        "the free reserve is not absurdly small next to the contiguous ask");
}

}  // namespace

int main() {
  testPsramShortReleases();
  testInternalShortAloneKeepsFonts();
  testHealthyKeepsFonts();
  testBoundariesAreExclusive();
  testSimulatorSnapshotIsHealthy();
  testThresholdsAreOrderedAsDocumented();
  std::printf("network_reclaim: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}