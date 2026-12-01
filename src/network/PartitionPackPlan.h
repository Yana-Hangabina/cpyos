#pragma once

#include <cstdint>

// Where a data pack may be written inside the data/spiffs partition, and how much may be
// erased to put it there.
//
// Why this is one owner and not a check copied into each writer: three ports write packs
// (Read Pico's OtaUpdater over the release manifest, the Plus pack channel over
// plus-packs.txt, and the flashing scripts on the host), and every rule below is a way to
// destroy a working device rather than to fail a download:
//
//   * the erasure is 4 KiB sectors, so a pack whose *size* ends mid-sector still erases to
//     the next boundary -- a size-only bound leaves that tail unprotected;
//   * `limit` is the next blob's offset, so an erase that runs past it wipes a pack the
//     caller did not download a replacement for;
//   * the partition carries 12 factory bytes at +0x80000 that no code reads and no tool may
//     write. They are not at a blob boundary, so nothing else in the chain would notice a
//     manifest that covered them.
//
// The header is pure (no Arduino, no ESP-IDF, no allocation) so the host test in
// test/partition_pack_plan/ compiles the shipped decision instead of re-typing it, and so
// both firmware writers and the Python manifest generator describe the same rule
// (scripts/generate_pack_manifest.py refuses a pack that crosses the reserved hole).
//
// Two writers, one policy -- but the *I/O* stays per port on purpose: Read Pico writes
// through its own OtaUpdater loop, the Plus through plus_ota.cpp, and each keeps its own
// task-context guard (memory::internalFlashAllowed) because that guard is about the caller,
// not about the range.
namespace partition_pack {

// Erase granularity of the SPI NOR on every target that writes packs.
inline constexpr uint32_t kSectorBytes = 4096;

// The factory bytes. Defaults match every CPYOS partition table today; callers pass the
// values their own manifest declares so a future layout is a parameter, not an edit here.
inline constexpr uint32_t kDefaultReservedOffset = 0x80000;
inline constexpr uint32_t kDefaultReservedBytes = 12;

// Why a range was refused. Reported to the log (and to the update page) so "the pack did
// not install" becomes a named reason instead of a silent no.
enum class Problem : uint8_t {
  None = 0,
  NoRange,           // size 0, or the range leaves the partition
  MisalignedOffset,  // offset is not a sector boundary
  BadLimit,          // limit outside the partition, or before the offset
  ErasePastLimit,    // the erasure would run past `limit` (the next blob)
  ReservedHole,      // the erasure would touch the reserved factory bytes
};

struct Verdict {
  Problem problem = Problem::NoRange;
  // Last byte touched by the erasure (exclusive). Only meaningful when the range is
  // inside the partition; 0 otherwise.
  uint32_t eraseEnd = 0;
  constexpr bool ok() const { return problem == Problem::None; }
};

// The end of the erasure for a pack of `size` bytes at `offset`: the size rounded up to a
// whole sector. Separate from validate() because the writers advance block by block and
// must use the same rounding for each block.
constexpr uint32_t eraseEndFor(const uint32_t offset, const uint32_t size) {
  return offset + ((size + (kSectorBytes - 1)) & ~(kSectorBytes - 1));
}

// How much to erase at `position` inside a pack of `remaining` bytes, given the writer's
// preferred block size. Rounded up to a sector for the same reason as eraseEndFor().
constexpr uint32_t eraseLengthAt(const uint32_t remaining, const uint32_t blockBytes) {
  const uint32_t len = remaining < blockBytes ? remaining : blockBytes;
  return (len + (kSectorBytes - 1)) & ~(kSectorBytes - 1);
}

// Whether an erase of `eraseLen` bytes at `offset + position` stays inside `limit`.
constexpr bool eraseFits(const uint32_t offset, const uint32_t position, const uint32_t eraseLen,
                         const uint32_t limit) {
  return offset + position + eraseLen <= limit;
}

// Whether [begin, end) overlaps [holeBegin, holeBegin + holeBytes). Empty halves never
// overlap, so a caller that knows of no reserved region can pass 0.
constexpr bool crosses(const uint32_t begin, const uint32_t end, const uint32_t holeBegin,
                       const uint32_t holeBytes) {
  const uint32_t holeEnd = holeBegin + holeBytes;
  return begin < holeEnd && end > holeBegin;
}

// The whole rule. Order matters only for which reason is reported first; every failing
// case refuses, so a caller cannot turn one problem into another by reordering the checks
// it makes -- it makes none.
constexpr Verdict validate(const uint32_t offset, const uint32_t size, const uint32_t limit,
                           const uint32_t partitionSize, const uint32_t reservedOffset = kDefaultReservedOffset,
                           const uint32_t reservedBytes = kDefaultReservedBytes) {
  // `offset > partitionSize` first: without it, `partitionSize - offset` wraps and a pack
  // written far outside the partition would pass.
  if (size == 0 || offset > partitionSize || size > partitionSize - offset) {
    return {Problem::NoRange, 0};
  }
  if ((offset & (kSectorBytes - 1)) != 0) return {Problem::MisalignedOffset, 0};
  if (limit > partitionSize || limit < offset) return {Problem::BadLimit, 0};
  const uint32_t end = eraseEndFor(offset, size);
  if (end > limit) return {Problem::ErasePastLimit, end};
  if (crosses(offset, end, reservedOffset, reservedBytes)) return {Problem::ReservedHole, end};
  return {Problem::None, end};
}

// True when `offset` starts at or after `previousEnd`: packs are written in partition order
// so a manifest cannot describe the same bytes twice or make the last pack's limit point
// backwards.
constexpr bool orderedAfter(const uint32_t previousEnd, const uint32_t offset) {
  return offset >= previousEnd;
}

// Short, ASCII, language-neutral label for logs and the update page (no tr(): an operator
// reading a log or a crash report is not the person choosing a UI language).
constexpr const char* problemName(const Problem problem) {
  switch (problem) {
    case Problem::None:
      return "ok";
    case Problem::NoRange:
      return "outside-partition";
    case Problem::MisalignedOffset:
      return "misaligned";
    case Problem::BadLimit:
      return "bad-limit";
    case Problem::ErasePastLimit:
      return "erase-past-limit";
    case Problem::ReservedHole:
      return "reserved-hole";
  }
  return "unknown";
}

}  // namespace partition_pack