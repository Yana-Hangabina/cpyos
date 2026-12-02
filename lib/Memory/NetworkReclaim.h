#pragma once

#include <cstddef>
#include <cstdint>

// Whether a radio bring-up may take the UI's CJK faces away.
//
// The rule used to OR two internal-RAM conditions into the decision (internal
// free, internal largest block). The field trace of 265 readpico reclaims says
// that was the wrong pool: internal `largest` was below 32 KiB in 265/265 samples
// *before* the release and still below it in 264/265 *after* it, internal free
// gained a median of 0 bytes (max 9,240), and the release paid out in PSRAM
// (gain < 8 KiB in 156/265). A condition the action cannot influence fired it on
// every Wi-Fi bring-up, and each firing opened a window where every list drew
// from app0's ~1,500-codepoint UI subset -- the 0.8.2 tofu report, plus a false
// "install font extras" prompt (docs/plans/...-fonts.md §20).
//
// What actually needs room are large *contiguous* PSRAM blocks, so a free-bytes
// test alone cannot see the failure they hit: fragmentation. Hence both PSRAM
// numbers are part of the gate.
namespace memory::reclaim {

struct Snapshot {
  size_t freePsram = 0;
  size_t largestPsramBlock = 0;
  size_t freeInternal = 0;
  size_t largestInternalBlock = 0;
};

// Same reserve the rest of the tree keeps for a PSRAM allocation
// (lib/Memory/Memory.h:53 PSRAM_FREE_RESERVE): below this the heap has no room
// for TLS contexts and page scratch, not merely a fragmented one.
constexpr size_t kMinFreePsram = 256 * 1024;

// The largest contiguous PSRAM ask this gate can honestly serve is the PDF
// engine's 1 MiB emergency reserve (src/pdf/PdfDocument.cpp:72, one
// heap_caps_malloc of MALLOC_CAP_SPIRAM), which is reachable right after a
// network session ends.
//
// The bigger contiguous requests in the tree are deliberately NOT what this gate
// is for -- citing them here is why the threshold is not simply "the biggest
// number we could find":
//   * 6 MiB: a resident TTF copy (src/SdCardFontSystem.cpp:578). That *is* font
//     memory, so releasing fonts cannot make room for it (it has its own
//     headroom gate, kResidentContiguousReserve).
//   * 2.5 MB: the system font carrier inflate (src/SystemFontPack.cpp), also font
//     memory, same reasoning.
//   * 2 MiB: the browser body buffer (src/activities/apps/webbrowser/
//     WebBrowserActivity.cpp:56). That path already calls
//     font_reclaim::releaseForMemory() itself (line 836) before allocating, so
//     making every Wi-Fi bring-up pay for it would be the bug, not the fix.
constexpr size_t kMinLargestPsramBlock = 1 * 1024 * 1024;

// Reported, never decisive. Kept as named constants because the log lines quote
// them and because a reader coming from the 0.8.x code expects to find the two
// numbers that used to be part of the decision.
//
// One nuance, so this is not read as "internal RAM never matters": on a target
// without PSRAM (C3) the snapshot is all zeros, i.e. "release", and that is
// correct there -- the fonts live in internal RAM, so it is the useful pool.
// The rule removed here is the one that released them for an internal shortfall
// on a PSRAM device, where fonts do not live in that pool at all.
constexpr size_t kInternalFreeWatch = 64 * 1024;
constexpr size_t kInternalLargestWatch = 32 * 1024;

// The snapshot a build without esp heap caps reports (the simulator, and any
// target without PSRAM accounting through this path). It sits exactly on the
// healthy boundary, so those builds take the same branch as a device with room to
// spare instead of silently reclaiming on every bring-up.
inline constexpr Snapshot kHealthySnapshot{kMinFreePsram, kMinLargestPsramBlock, kInternalFreeWatch,
                                          kInternalLargestWatch};

constexpr bool psramIsShort(const Snapshot& memory) {
  return memory.freePsram < kMinFreePsram || memory.largestPsramBlock < kMinLargestPsramBlock;
}

// Internal RAM is the Wi-Fi driver's pool, not the renderer's. A shortfall there
// is answered where it can be answered: canAffiliate() (src/NetworkStartup.cpp)
// refuses a bring-up the driver could not survive, bleinput::stop() hands the
// driver what BLE was holding (setModeInternal), and the Plus port calls
// plus_audio_release_i2s() before the reclaim decision is even read.
//
// Do not add this back to psramIsShort(): the UI CJK faces do not live in
// internal RAM, so testing it there only manufactures the tofu window this header
// exists to close.
constexpr bool internalLooksShort(const Snapshot& memory) {
  return memory.freeInternal < kInternalFreeWatch || memory.largestInternalBlock < kInternalLargestWatch;
}

// True when a radio bring-up should release the UI CJK faces and the SD font
// arenas. Only PSRAM decides.
constexpr bool shouldReleaseRenderMemory(const Snapshot& memory) { return psramIsShort(memory); }

// The four thresholds, checked at compile time so a later edit cannot invert one
// silently (test/network_reclaim covers the same edges from the outside).
static_assert(!shouldReleaseRenderMemory(kHealthySnapshot));
static_assert(shouldReleaseRenderMemory({kMinFreePsram - 1, kMinLargestPsramBlock, kInternalFreeWatch,
                                         kInternalLargestWatch}));
static_assert(shouldReleaseRenderMemory({kMinFreePsram, kMinLargestPsramBlock - 1, kInternalFreeWatch,
                                         kInternalLargestWatch}));
// The regression this file exists for: internal RAM short, PSRAM healthy.
static_assert(!shouldReleaseRenderMemory({kMinFreePsram, kMinLargestPsramBlock, 0, 0}));
static_assert(internalLooksShort({kMinFreePsram, kMinLargestPsramBlock, 0, 0}));
static_assert(!internalLooksShort(kHealthySnapshot));
static_assert(internalLooksShort({kMinFreePsram, kMinLargestPsramBlock, kInternalFreeWatch, kInternalLargestWatch - 1}));

}  // namespace memory::reclaim