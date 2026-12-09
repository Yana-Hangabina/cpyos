// Host regression for src/network/SegmentPlan.h -- the download engine's policy.
//
// Compiles the shipped header, not a copy of its rules. The suite counts its own
// checks and refuses to report success below a floor, because a scanner that
// matched nothing and a scanner that found nothing look identical otherwise
// (AGENTS: "计数为 0 是'没有'还是'没查到'"). The harness beside this file then
// mutates the header and requires each mutation to turn this red.

#include <cstdio>
#include <string>
#include <vector>

#include "network/SegmentPlan.h"

using namespace netdl;

static int checks = 0;
static int failures = 0;
static const char* scene = "";

#define CHECK(cond)                                                            \
  do {                                                                         \
    ++checks;                                                                  \
    if (!(cond)) {                                                             \
      ++failures;                                                              \
      std::printf("FAIL [%s] %s:%d: %s\n", scene, __FILE__, __LINE__, #cond);  \
    }                                                                          \
  } while (0)

static void note(const char* name) { scene = name; }

// -- helpers used across scenes ------------------------------------------------

static Limits defaults() { return Limits{}; }

static Capability capable() {
  Capability caps;
  caps.psram = true;
  caps.memoryOk = true;
  caps.internalFree = 96 * 1024;
  caps.internalLargest = 64 * 1024;  // room for three sessions above the DMA reserve
  caps.psramFree = 6u * 1024 * 1024;
  caps.maxSockets = 16;
  return caps;
}

static bool rangesTile(const std::vector<Segment>& segments, uint64_t size) {
  uint64_t expected = 0;
  for (const auto& segment : segments) {
    if (segment.offset != expected) return false;
    if (segment.length == 0) return false;
    expected += segment.length;
  }
  return expected == size;
}

// -----------------------------------------------------------------------------

static void parseRangeScene() {
  note("parseContentRange");
  uint64_t first = 0, last = 0, total = 0;
  const std::string good = "bytes 100-999/1000";
  CHECK(parseContentRange(good.data(), good.size(), first, last, total));
  CHECK(first == 100 && last == 999 && total == 1000);

  const std::string padded = "bytes 0-5759/2553580   ";
  CHECK(parseContentRange(padded.data(), padded.size(), first, last, total));
  CHECK(first == 0 && last == 5759 && total == 2553580);

  const std::string single = "bytes 0-0/1";
  CHECK(parseContentRange(single.data(), single.size(), first, last, total));
  CHECK(first == 0 && last == 0 && total == 1);

  // Every one of these is a server the engine must not trust with an offset.
  const std::vector<std::string> rejects = {
      "",
      "bytes */1000",           // unsatisfied range
      "bytes 100-999",          // no total
      "bytes 100/1000",         // no interval
      "items 100-999/1000",     // wrong token
      "bytes 100-999/x",        // non-numeric total
      "bytes 999-100/1000",     // inverted interval
      "bytes 0-1000/1000",      // last == total is out of range
      "bytes 100-999/1000junk",  // trailing garbage
      "bytes 100-999/1000 ",    // ok after trim -> not a reject (checked below)
      "bytes -999/1000",        // no first
      "bytes 100-/1000",        // no last
      "bytes 018446744073709551616-1/2",  // total overflow on the first field
      "bytes 0-18446744073709551616/2",   // overflow on the last field
      "bytes 0-1/18446744073709551616",   // overflow on the total field
  };
  for (const auto& value : rejects) {
    // The one deliberately-valid entry documents the trailing-space trim.
    if (value == "bytes 100-999/1000 ") {
      CHECK(parseContentRange(value.data(), value.size(), first, last, total));
      continue;
    }
    first = last = total = 0;
    CHECK(!parseContentRange(value.data(), value.size(), first, last, total));
  }
}

static void responseScene() {
  note("classifyResponse");
  const std::string ok = "bytes 100-199/1000";
  CHECK(classifyResponse(206, 100, ok.data(), ok.size(), true, 100) == Answer::Partial);
  // Wrong start: the bytes would land at the wrong file offset.
  const std::string wrongStart = "bytes 0-999/1000";
  CHECK(classifyResponse(206, 100, wrongStart.data(), wrongStart.size(), true, 1000) == Answer::BadRange);
  // Content-Length disagreeing with the interval is a lie about the body length.
  CHECK(classifyResponse(206, 100, ok.data(), ok.size(), true, 999) == Answer::BadRange);
  CHECK(classifyResponse(206, 100, ok.data(), ok.size(), false, 0) == Answer::Partial);
  // A 206 with no Content-Range at all cannot be placed.
  CHECK(classifyResponse(206, 100, "", 0, true, 100) == Answer::BadRange);
  // 200 to a plain request is just a body; 200 to a Range request proves the
  // origin ignores Range, which is the parallel-download kill condition.
  CHECK(classifyResponse(200, 0, "", 0, true, 1000) == Answer::Full);
  CHECK(classifyResponse(200, 500, "", 0, true, 500) == Answer::IgnoredRange);
  CHECK(rangeUnsupported(Answer::IgnoredRange));
  CHECK(rangeUnsupported(Answer::BadRange));
  CHECK(!rangeUnsupported(Answer::Partial));
  CHECK(!rangeUnsupported(Answer::Full));
  CHECK(classifyResponse(404, 0, "", 0, false, 0) == Answer::NotFound);
  CHECK(classifyResponse(503, 100, ok.data(), ok.size(), false, 0) == Answer::NotFound);
}

static void planRefusalsScene() {
  note("planTransfer refusals");
  const Capability caps = capable();
  const Limits limits = defaults();

  CHECK(planTransfer(0, caps, limits).reason == Stop::SizeUnknown);
  CHECK(!planTransfer(0, caps, limits).parallel);
  CHECK(planTransfer(0, caps, limits).segments.empty());

  // Just under the floor and exactly at it.
  CHECK(planTransfer(limits.minParallelBytes - 1, caps, limits).reason == Stop::TooSmall);
  CHECK(planTransfer(limits.minParallelBytes, caps, limits).parallel);

  // The C3 baseline has no PSRAM: never a second session, whatever the size.
  Capability c3 = caps;
  c3.psram = false;
  const Plan noPsram = planTransfer(10u * 1024 * 1024, c3, limits);
  CHECK(!noPsram.parallel);
  CHECK(noPsram.reason == Stop::NoPsram);
  CHECK(noPsram.connections == 1);
  // ... and the same fact read straight off the budget function, so a plan-level
  // guard cannot hide a budget-level hole.
  CHECK(affordableConnections(c3, limits) == 1);

  // A widened TCP window removes the reason to parallelize: one connection already
  // fills 5760/RTT-no-longer, so extra legs only buy handshakes. This is the Plus
  // configuration after its lwIP widening, and the guard must be in the policy, not
  // in a per-board #if at the call site.
  Capability wide = caps;
  wide.narrowWindow = false;
  const Plan widePlan = planTransfer(10u * 1024 * 1024, wide, limits);
  CHECK(!widePlan.parallel);
  CHECK(widePlan.reason == Stop::WideWindow);
  CHECK(widePlan.connections == 1);
  // Narrow stays parallel with everything else equal, so the new guard cannot be a
  // blanket "never segment" dressed up as a window check.
  CHECK(planTransfer(10u * 1024 * 1024, caps, limits).parallel);

  // Failed preflight: not even one connection is allowed.
  Capability broke = caps;
  broke.memoryOk = false;
  CHECK(!planTransfer(10u * 1024 * 1024, broke, limits).parallel);
  CHECK(planTransfer(10u * 1024 * 1024, broke, limits).reason == Stop::MemoryGate);
  CHECK(affordableConnections(broke, limits) == 0);

  // Internal RAM that cannot carry another session, or cannot carry the panel's
  // contiguous block alongside one.
  Capability tight = caps;
  tight.internalFree = limits.sessionInternalBytes;  // one extra only
  CHECK(affordableConnections(tight, limits) == 2);
  Capability fragmented = caps;
  fragmented.internalLargest = limits.internalReserve;  // no room above the reserve
  CHECK(affordableConnections(fragmented, limits) == 1);
  Capability noPsramRoom = caps;
  noPsramRoom.psramFree = limits.sessionPsramBytes / 2;
  CHECK(affordableConnections(noPsramRoom, limits) == 1);

  // Zero sockets is a broken board fact, not a licence to open none.
  Capability noSockets = caps;
  noSockets.maxSockets = 0;
  CHECK(affordableConnections(noSockets, limits) >= 1);

  // The caller may force one connection (Plus, or a route that ignored Range).
  const Plan forced = planTransfer(10u * 1024 * 1024, caps, limits, true);
  CHECK(!forced.parallel);
  CHECK(forced.reason == Stop::SingleRoute);
  CHECK(forced.segments.size() == 1 && forced.segments[0].offset == 0 && forced.segments[0].length == 10u * 1024 * 1024);
}

static void planShapeScene() {
  note("planTransfer shapes");
  const Capability caps = capable();
  Limits limits = defaults();

  // The published pack sizes from the 2026-12-03 manifest.
  const uint64_t emoji = 844596, core = 2553580, world = 6757844, full = 10418152;
  for (uint64_t size : {emoji, core, world, full}) {
    const Plan plan = planTransfer(size, caps, limits);
    CHECK(plan.parallel);
    CHECK(plan.tiles());
    CHECK(plan.covered() == size);
    CHECK(plan.connections >= 2);
    CHECK(plan.connections <= limits.maxConnections);
    for (const auto& segment : plan.segments) {
      CHECK(segment.length >= limits.minSegmentBytes || segment.offset + segment.length == size);
      if (segment.offset) CHECK(segment.offset % limits.align == 0);
    }
  }

  // A pack that cannot be cut into two whole segments stays single.
  limits.desiredConnections = 4;
  limits.maxConnections = 4;
  const Plan thin = planTransfer(limits.minSegmentBytes + 1024, caps, limits);
  CHECK(!thin.parallel);
  CHECK(thin.reason == Stop::TooFewParts || thin.reason == Stop::TooSmall);
  CHECK(thin.segments.size() == 1);

  // Fewer available sockets must reduce the plan, not corrupt it.
  Capability twoSockets = capable();
  twoSockets.maxSockets = 2;
  const Plan pair = planTransfer(full, twoSockets, defaults());
  CHECK(pair.parallel && pair.connections == 2 && pair.tiles());

  // Fewer affordable sessions than the policy wants: the clamp has to bite here,
  // because this is the only place the heap gets a vote.
  Capability scarce = capable();
  scarce.internalFree = defaults().sessionInternalBytes;  // one extra session only
  const Plan reduced = planTransfer(full, scarce, defaults());
  CHECK(reduced.parallel);
  CHECK(reduced.connections == 2);
  CHECK(reduced.tiles());

  // A desired count above the hard maximum is clamped, not honoured.
  Limits silly = defaults();
  silly.desiredConnections = 9;
  silly.maxConnections = 3;
  const Plan clamped = planTransfer(full, capable(), silly);
  CHECK(clamped.connections == 3);
  CHECK(clamped.tiles());
}

static void splitScene() {
  note("splitSegments");
  const Limits limits = defaults();
  CHECK(splitSegments(0, 4, limits.align, limits.minSegmentBytes).empty());
  CHECK(splitSegments(1000, 0, limits.align, limits.minSegmentBytes).empty());

  const auto single = splitSegments(1000, 4, limits.align, limits.minSegmentBytes);
  CHECK(single.size() == 1 && single[0].offset == 0 && single[0].length == 1000);

  const uint64_t size = 10418152;
  const auto four = splitSegments(size, 4, limits.align, limits.minSegmentBytes);
  CHECK(rangesTile(four, size));
  CHECK(four.size() == 4);
  for (size_t i = 1; i < four.size(); ++i) CHECK(four[i].offset % limits.align == 0);

  // Alignment larger than a span collapses to one segment rather than producing
  // a plan whose cuts are not on sector boundaries.
  const auto wide = splitSegments(size, 4, 16u * 1024 * 1024, limits.minSegmentBytes);
  CHECK(wide.size() == 1 && wide[0].length == size);

  // The tail fold: no segment may be a rounding remainder nobody wants to pay a
  // handshake for. 4 quarters of this size are all above the floor, so only the
  // fold turns it into a plan worth running.
  const uint64_t odd = 3u * 1024 * 1024 + 4096;
  const auto folded = splitSegments(odd, 4, limits.align, limits.minSegmentBytes);
  CHECK(rangesTile(folded, odd));
  for (const auto& segment : folded) CHECK(segment.length >= limits.minSegmentBytes);

  // A tail that only the fold can save: quarters sit just under the floor and the
  // remainder just under that again.
  const uint64_t faddy = 4ULL * 262144 + 4;
  const auto foldedTail = splitSegments(faddy, 4, 4096, 262144);
  CHECK(foldedTail.size() == 3);
  CHECK(rangesTile(foldedTail, faddy));
  for (const auto& segment : foldedTail) CHECK(segment.length >= 262144);

  // Count clamped by the floor, not by the caller's wish: no segment may end up
  // below minSegmentBytes because four quarters of the file were too thin.
  const auto clampedCount = splitSegments(1000000, 4, 4096, 262144);
  CHECK(clampedCount.size() == 3);
  CHECK(rangesTile(clampedCount, 1000000));
  for (const auto& segment : clampedCount) CHECK(segment.length >= 262144);

  // Zero alignment must not divide by zero.
  const auto unaligned = splitSegments(size, 3, 0, limits.minSegmentBytes);
  CHECK(rangesTile(unaligned, size));
  CHECK(unaligned.size() == 3);
}

static void writerScene() {
  note("writer policy");
  CHECK(gapToFill(0, 0) == 0);
  CHECK(gapToFill(4096, 4096) == 0);
  CHECK(gapToFill(4096, 8192) == 4096);
  CHECK(gapToFill(9000, 8192) == 0);  // out-of-order behind the cursor: no padding
  CHECK(gapToFill(UINT64_MAX - 10, UINT64_MAX) == 10);
  const Segment segment{2 * 1024 * 1024, 1024 * 1024};
  CHECK(!segmentComplete(segment, 1024 * 1024 - 1));
  CHECK(segmentComplete(segment, 1024 * 1024));
  CHECK(segmentComplete(segment, 1024 * 1024 + 5));  // an over-read is still done

  // Hole accounting: the check that decides whether the file may be published.
  const std::vector<Segment> parts{{0, 100}, {100, 100}};
  CHECK(uncoveredBytes(200, parts, {100, 100}) == 0);
  CHECK(uncoveredBytes(200, parts, {100, 0}) == 100);
  CHECK(uncoveredBytes(200, parts, {50, 50}) == 100);
  // A leg that over-delivered must not hide a leg that under-delivered: without
  // the per-span clamp the surplus fills the arithmetic and a file with a hole in
  // it is published as complete.
  CHECK(uncoveredBytes(200, parts, {150, 50}) == 50);  // clamped: 100 + 50 covered
  CHECK(uncoveredBytes(200, parts, {150, 0}) == 100);  // clamped: 100 + 0 covered
  CHECK(uncoveredBytes(200, parts, {}) == 200);           // no counts at all
  CHECK(uncoveredBytes(200, parts, {100}) == 100);        // a missing entry is zero
  CHECK(uncoveredBytes(0, {}, {}) == 0);
  const std::vector<Segment> none;
  CHECK(uncoveredBytes(200, none, {}) == 200);
  // The function is promised a tiling (Plan::tiles) and the caller does check, but
  // it must not underflow if that promise is ever broken: a wrapped 64-bit gap
  // would be reported as the reason a 150-byte file failed.
  const std::vector<Segment> overlapping{{0, 100}, {50, 100}};
  CHECK(uncoveredBytes(150, overlapping, {100, 100}) == 0);
  CHECK(uncoveredBytes(150, overlapping, {0, 0}) == 150);
}

static void stringsScene() {
  note("stop names");
  // Every Stop must have a distinct name: the log line is how a field report
  // says why a download stayed single-connection.
  const Stop all[] = {Stop::None,      Stop::SizeUnknown, Stop::TooSmall,   Stop::NoPsram,
                      Stop::MemoryGate, Stop::TooFewParts, Stop::WideWindow, Stop::SingleRoute};
  std::vector<std::string> names;
  for (const auto stop : all) names.push_back(stopName(stop));
  for (const auto& name : names) CHECK(!name.empty());
  for (size_t i = 0; i < names.size(); ++i) {
    for (size_t j = i + 1; j < names.size(); ++j) CHECK(names[i] != names[j]);
  }
  CHECK(std::string(stopName(static_cast<Stop>(99))) == "unknown");
}

int main() {
  parseRangeScene();
  responseScene();
  planRefusalsScene();
  planShapeScene();
  splitScene();
  writerScene();
  stringsScene();

  // Positive control: the suite must have run. A harness that silently compiled
  // a stub header would otherwise report 0 failures and pass.
  const int floor = 120;
  if (checks < floor) {
    std::printf("FAIL: only %d checks ran (floor %d) -- the suite or the header moved\n", checks, floor);
    return 1;
  }
  std::printf("segment plan: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
