// Host regression for the data-pack write policy.
//
// This compiles the shipped header (src/network/PartitionPackPlan.h), not a re-typed copy
// of it, and asserts the four rules the two firmware writers and the manifest generator all
// depend on: sector alignment, the `limit` bound (the next blob), the partition bound, and
// the 12 reserved factory bytes at +0x80000.
//
// The parity sections at the end feed it the *real* layouts from build/data_manifest*.txt
// shapes (Read Pico XIP and Plus), so "the policy accepts what this repo actually ships" is
// an assertion rather than an observation.
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "network/PartitionPackPlan.h"

namespace pp = partition_pack;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(const bool ok, const char* what, int line) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  std::printf("FAIL line %d: %s\n", line, what);
}

#define CHECK(expr) check((expr), #expr, __LINE__)
#define CHECK_EQ(a, b)                                                     \
  do {                                                                     \
    const unsigned long long va = (a);                                      \
    const unsigned long long vb = (b);                                       \
    ++g_checks;                                                             \
    if (va != vb) {                                                         \
      ++g_failures;                                                         \
      std::printf("FAIL line %d: %s == %s (%llu vs %llu)\n", __LINE__, #a,   \
                  #b, va, vb);                                              \
    }                                                                       \
  } while (0)

constexpr uint32_t kPartitionSize = 0x320000;  // 3.125 MiB: the real spiffs size today
constexpr uint32_t kReserved = 0x80000;

void testEraseRounding() {
  CHECK_EQ(pp::eraseEndFor(0x000000, 1), 0x001000u);
  CHECK_EQ(pp::eraseEndFor(0x000000, 0x1000), 0x001000u);
  CHECK_EQ(pp::eraseEndFor(0x000000, 0x1001), 0x002000u);
  CHECK_EQ(pp::eraseEndFor(0x056000, 349500), 0x056000u + 0x56000u);
  CHECK_EQ(pp::eraseLengthAt(20000, 16384), 0x4000u);
  CHECK_EQ(pp::eraseLengthAt(5000, 16384), 0x2000u);
  CHECK_EQ(pp::eraseLengthAt(4096, 16384), 0x1000u);
  CHECK_EQ(pp::eraseLengthAt(1, 16384), 0x1000u);
  CHECK(pp::eraseFits(0x1000, 0x2000, 0x1000, 0x4000));
  CHECK(!pp::eraseFits(0x1000, 0x2000, 0x2000, 0x4000));
}

void testHappyPath() {
  const auto v = pp::validate(0x0e6000, 354379, 0x13d000, kPartitionSize);
  CHECK(v.ok());
  CHECK_EQ(v.eraseEnd, 0x0e6000u + 0x57000u);
  // A pack that ends exactly at its limit is accepted: the limit is exclusive.
  const auto tight = pp::validate(0x090000, 0x57000, 0x0e7000, kPartitionSize);
  CHECK(tight.ok());
  CHECK_EQ(tight.eraseEnd, 0x0e7000u);
}

void testRefusals() {
  CHECK_EQ(static_cast<int>(pp::validate(0x0e6000, 0, 0x13d000, kPartitionSize).problem),
           static_cast<int>(pp::Problem::NoRange));
  // No wrap: offset beyond the partition must not make `partitionSize - offset` huge.
  CHECK_EQ(static_cast<int>(pp::validate(0x7fffffff, 16, kPartitionSize, kPartitionSize).problem),
           static_cast<int>(pp::Problem::NoRange));
  CHECK_EQ(static_cast<int>(pp::validate(0x320000, 16, kPartitionSize, kPartitionSize).problem),
           static_cast<int>(pp::Problem::NoRange));
  // size fits at offset, but offset+size leaves the partition.
  CHECK_EQ(static_cast<int>(pp::validate(0x31f000, 0x2000, kPartitionSize, kPartitionSize).problem),
           static_cast<int>(pp::Problem::NoRange));
  CHECK_EQ(static_cast<int>(pp::validate(0x000100, 16, 0x002000, kPartitionSize).problem),
           static_cast<int>(pp::Problem::MisalignedOffset));
  CHECK_EQ(static_cast<int>(pp::validate(0x001000, 16, kPartitionSize + 0x1000, kPartitionSize).problem),
           static_cast<int>(pp::Problem::BadLimit));
  CHECK_EQ(static_cast<int>(pp::validate(0x001000, 16, 0x000800, kPartitionSize).problem),
           static_cast<int>(pp::Problem::BadLimit));
  // Size 5000 erases to 0x2000; a limit of one sector refuses even though the *size* fits.
  CHECK_EQ(static_cast<int>(pp::validate(0x001000, 5000, 0x002000, kPartitionSize).problem),
           static_cast<int>(pp::Problem::ErasePastLimit));
}

void testReservedHole() {
  // The hole sits inside a pack: 0x7f000 + 0x2000 spans 0x7f000..0x81000.
  const auto over = pp::validate(0x07f000, 0x2000, 0x100000, kPartitionSize);
  CHECK_EQ(static_cast<int>(over.problem), static_cast<int>(pp::Problem::ReservedHole));
  CHECK_EQ(over.eraseEnd, 0x081000u);
  // Ending exactly at the hole is fine: the last erased byte is 0x7ffff.
  CHECK(pp::validate(0x07c000, 0x4000, 0x0e6000, kPartitionSize).ok());
  // Starting after the hole is fine (sector-aligned, past 0x8000b).
  CHECK(pp::validate(0x081000, 0x1000, 0x0e6000, kPartitionSize).ok());
  // ... but the alignment of the *hole* is what makes that possible: 0x8000c is not a
  // sector boundary, so no pack can start there. Prove the rule looks at the hole end.
  CHECK(pp::crosses(0x080000, 0x081000, kReserved, 12));
  CHECK(!pp::crosses(0x08000c, 0x081000, kReserved, 12));
  CHECK(!pp::crosses(0x07c000, 0x080000, kReserved, 12));
  // A caller that declares no reserved region keeps the other three rules.
  CHECK(pp::validate(0x07f000, 0x2000, 0x100000, kPartitionSize, 0, 0).ok());
}

void testOrdering() {
  CHECK(pp::orderedAfter(0x056000, 0x056000));
  CHECK(pp::orderedAfter(0x056000, 0x090000));
  CHECK(!pp::orderedAfter(0x056000, 0x055000));
}

void testProblemNames() {
  const pp::Problem all[] = {pp::Problem::None,      pp::Problem::NoRange,   pp::Problem::MisalignedOffset,
                             pp::Problem::BadLimit,  pp::Problem::ErasePastLimit, pp::Problem::ReservedHole};
  for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
    const char* name = pp::problemName(all[i]);
    CHECK(name != nullptr && name[0] != '\0');
    CHECK(std::strcmp(name, "unknown") != 0);
    for (size_t j = i + 1; j < sizeof(all) / sizeof(all[0]); ++j) {
      CHECK(std::strcmp(name, pp::problemName(all[j])) != 0);
    }
  }
}

// The three data layouts this repository generates today. All must be accepted as shipped,
// and none may touch the reserved bytes -- if one ever did, the device would refuse a pack
// the release advertises, which is worse than a build failure.
void testRealLayouts() {
  struct Row {
    uint32_t offset;
    uint32_t size;
  };
  // build/data_manifest.txt (Read Pico, two i18n/web variants among the targets).
  const Row readpico[] = {
      {0x000000, 349500}, {0x056000, 124263}, {0x090000, 351756},
      {0x0e6000, 354380}, {0x13d000, 126544}, {0x15c000, 642887},
  };
  // build/data_manifest_plus.txt: same offsets, the Plus i18n pack is one byte longer.
  const Row plus[] = {
      {0x000000, 349500}, {0x056000, 124263}, {0x090000, 351756},
      {0x0e6000, 354379}, {0x13d000, 126544}, {0x15c000, 642887},
  };
  // build/data_manifest_xip.txt: the 2 MiB data partition, no reading core (it did not fit).
  const Row xip[] = {
      {0x000000, 349500}, {0x056000, 124263}, {0x090000, 351756},
      {0x100000, 354379}, {0x160000, 126544},
  };
  struct Layout {
    const Row* rows;
    size_t count;
    uint32_t partitionSize;
    const char* name;
  };
  const Layout layouts[] = {
      {readpico, sizeof(readpico) / sizeof(readpico[0]), 0x320000, "readpico"},
      {plus, sizeof(plus) / sizeof(plus[0]), 0x320000, "plus"},
      {xip, sizeof(xip) / sizeof(xip[0]), 0x200000, "xip"},
  };
  for (const Layout& layout : layouts) {
    uint32_t previousEnd = 0;
    for (size_t i = 0; i < layout.count; ++i) {
      const uint32_t limit = i + 1 < layout.count ? layout.rows[i + 1].offset : layout.partitionSize;
      const auto v = pp::validate(layout.rows[i].offset, layout.rows[i].size, limit, layout.partitionSize);
      if (!v.ok()) std::printf("  layout %s row %u refused: %s\n", layout.name, static_cast<unsigned>(i),
                               pp::problemName(v.problem));
      CHECK(v.ok());
      CHECK(pp::orderedAfter(previousEnd, layout.rows[i].offset));
      CHECK(!pp::crosses(layout.rows[i].offset, v.eraseEnd, kReserved, 12));
      previousEnd = v.eraseEnd;
    }
  }
}

}  // namespace

int main() {
  testEraseRounding();
  testHappyPath();
  testRefusals();
  testReservedHole();
  testOrdering();
  testProblemNames();
  testRealLayouts();
  std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}