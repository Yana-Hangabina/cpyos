#pragma once

// Download-engine policy: everything that decides *what* to fetch, and nothing
// that touches a socket, a TLS context or the SD card.
//
// This header deliberately includes no Arduino, HAL or SDK headers. The host
// suite (test/dl_engine/run_download_engine_test.sh) compiles it as shipped, so
// the numbers below are the same code the firmware runs rather than a
// description of it. `SegmentedDownload.cpp` is the thin socket/SD half.
//
// Why parallel segments at all: on readpico lwIP is linked from the precompiled
// liblwip.a, so CONFIG_LWIP_TCP_WND_DEFAULT in sdkconfig.readpico_pdf_jjwxc
// never reaches the shipping image and pcb->rcv_wnd is fixed at 5760 by tcp.c at
// pcb creation. Throughput per connection is therefore capped at 5760/RTT
// (~20 KB/s at the 0.26-0.29 s RTT measured to the mirrors on 2026-12-03) and
// the only remaining lever is the number of connections.

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace netdl {

// ---------------------------------------------------------------------------
// Interpreting one response
// ---------------------------------------------------------------------------

// What a server's answer means for a transfer we asked to resume at `askedFrom`.
enum class Answer : uint8_t {
  Full,         // body starts at byte 0 and the request asked for byte 0
  Partial,      // 206 whose Content-Range starts exactly at askedFrom
  IgnoredRange,  // 200 to a request that asked for askedFrom > 0: restart at 0,
                 // and the origin has now proved it does not answer Range
  BadRange,     // a 206 that does not match what we asked for
  NotFound,     // any other status: not our body at all
};

// Parses "bytes 100-999/1000". Strict: a malformed or self-contradictory value
// is a BadRange, never a guess. lwIP's own fetch helper applies the same rule
// (freeink-sdk ResumableFetch.h) and a segment plan built on a mis-parsed
// interval would write bytes at the wrong file offset, so this stays a copy of
// the rule rather than a looser one.
inline bool parseContentRange(const char* data, size_t len, uint64_t& first, uint64_t& last, uint64_t& total) {
  std::string_view value(data, len);
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
  if (value.substr(0, 6) != "bytes ") return false;
  const char* cursor = value.data() + 6;
  const char* end = value.data() + value.size();
  const auto number = [&](uint64_t& out, char separator) {
    const char* start = cursor;
    uint64_t parsed = 0;
    int digits = 0;
    for (; cursor != end; ++cursor) {
      if (*cursor < '0' || *cursor > '9') break;
      // Overflow guard: a hostile header must fail closed, not wrap to a small
      // number that then looks plausible.
      if (parsed > (UINT64_MAX - static_cast<uint64_t>(*cursor - '0')) / 10ULL) return false;
      parsed = parsed * 10ULL + static_cast<uint64_t>(*cursor - '0');
      ++digits;
    }
    if (digits == 0 || cursor == start) return false;
    out = parsed;  // assign before any early return: the last field has no separator
    if (separator == '\0') return cursor == end;
    if (cursor == end || *cursor != separator) return false;
    ++cursor;
    return true;
  };
  return number(first, '-') && number(last, '/') && number(total, '\0') && first <= last && last < total;
}

// Classifies one response for a request that asked for `askedFrom`-onwards and,
// when it answered 206, reported `contentRange` and a Content-Length of
// `declaredLength` (0 with hasLength false when the server framed it another
// way). `askedFrom == 0` means no Range was sent, so a 200 is the expected
// answer and not evidence of anything.
inline Answer classifyResponse(int status, uint64_t askedFrom, const char* contentRange, size_t contentRangeLen,
                               bool hasLength, uint64_t declaredLength) {
  if (status == 206) {
    uint64_t first = 0, last = 0, total = 0;
    if (!parseContentRange(contentRange, contentRangeLen, first, last, total)) return Answer::BadRange;
    if (first != askedFrom) return Answer::BadRange;
    if (hasLength && declaredLength != last - first + 1) return Answer::BadRange;
    return Answer::Partial;
  }
  if (status == 200) return askedFrom == 0 ? Answer::Full : Answer::IgnoredRange;
  return Answer::NotFound;
}

// True when an answer proves the origin cannot be driven with Range requests,
// which is the condition that removes parallel segments (and, per the measured
// behaviour of the mirrors, the honest signal: 206 is the whole contract).
inline bool rangeUnsupported(Answer answer) { return answer == Answer::BadRange || answer == Answer::IgnoredRange; }

// ---------------------------------------------------------------------------
// Whether to parallelize, and how
// ---------------------------------------------------------------------------

// What this device/build can put behind one extra TLS connection right now.
// Filled in by the caller from HalMemory/compile-time board facts; every field
// is a fact, not a wish.
struct Capability {
  bool psram = false;      // BOARD_HAS_PSRAM and a PSRAM heap that answers
  bool memoryOk = false;   // HttpDownloader::hasMemoryForTls() passed for session 1
  // True when this build's TCP receive window is narrow enough that one
  // connection cannot fill the pipe, which is the only condition parallelism
  // pays for. readpico's precompiled lwIP ships 5760 B
  // (framework-arduinoespressif32-libs/esp32s3/*/include/sdkconfig.h), so it is
  // narrow by construction; the Plus port is a source build and its widened
  // CONFIG_LWIP_TCP_WND_DEFAULT flips this on its own, with no per-board macro.
  bool narrowWindow = true;
  uint32_t internalFree = 0;
  uint32_t internalLargest = 0;
  uint32_t psramFree = 0;
  uint8_t maxSockets = 16;  // CONFIG_LWIP_MAX_SOCKETS of the target being built
};

// The tunables, in one place so a host test can pin every boundary and a field
// report can name the constant that produced it.
struct Limits {
  // Under this the whole transfer costs less than the extra handshakes would.
  // 512 KiB is the same threshold FontExtras already uses for deciding to probe
  // at all (kProbeMinBytes), so the two policy points cannot disagree.
  uint64_t minParallelBytes = 512ULL * 1024;
  // A connection is only worth opening for at least this much of the body: a
  // segment smaller than this pays a handshake (4-11 s measured on device) to
  // move a few seconds of data.
  uint64_t minSegmentBytes = 256ULL * 1024;
  uint8_t desiredConnections = 3;  // the plan's N=3-4, at the conservative end
  uint8_t maxConnections = 4;      // readpico measured ceiling before the SD path dominates
  // Unmeasured placeholders sized from the 2026-12-03 analysis: a wolfSSL
  // session's handshake working set is 40-70 KB of PSRAM, and the internal cost
  // of one more socket is its lwIP pcb + mailbox plus the WiFiClient/SecureClient
  // objects. CMD:HEAPINFO during a real 4-way download is the measurement that
  // replaces both numbers; until then they gate, they do not describe.
  uint32_t sessionPsramBytes = 96UL * 1024;
  uint32_t sessionInternalBytes = 8UL * 1024;
  // AGENTS: the panel push needs a 45 KB contiguous internal block. Segments
  // must not be able to eat it.
  uint32_t internalReserve = 46UL * 1024;
  // Segment boundaries land on a multiple of this, so every segment's writes are
  // whole sectors and the gaps the writer fills are cluster-sized in practice.
  uint32_t align = 4096;
};

struct Segment {
  uint64_t offset = 0;
  uint64_t length = 0;
};

// Why a transfer is not going to run in parallel. Kept as an enum so the log
// line and the host test can name the same cause.
enum class Stop : uint8_t {
  None = 0,
  SizeUnknown,   // no manifest size and no answer to lean on: cannot split blindly
  TooSmall,      // below minParallelBytes
  NoPsram,       // C3 baseline: no room for a second session's buffers
  MemoryGate,    // the capability flags say a second session would risk internal RAM
  TooFewParts,   // the size cannot be cut into two segments of minSegmentBytes
  WideWindow,    // this build's TCP window is already wide: one connection fills it,
                 // so extra legs only add handshakes (the widened Plus configuration)
  SingleRoute,   // caller forced one connection (a route that failed range)
};

inline const char* stopName(Stop stop) {
  switch (stop) {
    case Stop::None: return "none";
    case Stop::SizeUnknown: return "size-unknown";
    case Stop::TooSmall: return "too-small";
    case Stop::NoPsram: return "no-psram";
    case Stop::MemoryGate: return "memory-gate";
    case Stop::TooFewParts: return "too-few-parts";
    case Stop::WideWindow: return "wide-window";
    case Stop::SingleRoute: return "single-route";
  }
  return "unknown";
}

// How many connections the capability flags can actually afford, ignoring size.
// 0 means "not even one" (the caller must then refuse the transfer outright,
// which is what HttpDownloader::hasMemoryForTls() already does).
inline uint8_t affordableConnections(const Capability& caps, const Limits& limits) {
  if (!caps.memoryOk) return 0;
  uint8_t bySocket = caps.maxSockets == 0 ? 1 : caps.maxSockets;
  if (bySocket > limits.maxConnections) bySocket = limits.maxConnections;
  if (!caps.psram) return bySocket > 1 ? 1 : bySocket;  // no PSRAM: one session only
  uint8_t affordable = 1;
  for (uint8_t candidate = 2; candidate <= bySocket; ++candidate) {
    // The first session is the one hasMemoryForTls() was asked about; each
    // further one has to clear both budgets on its own.
    const uint64_t extra = static_cast<uint64_t>(candidate - 1);
    if (extra * limits.sessionInternalBytes > caps.internalFree ||
        extra * limits.sessionPsramBytes > caps.psramFree) {
      break;
    }
    // internalFree also has to keep the display's contiguous block alive. Using
    // free-minus-reserve against the *largest block* is deliberate: the panel
    // push fails silently (black screen, no error) when it cannot get 45 KB.
    if (caps.internalLargest < static_cast<uint64_t>(limits.internalReserve) + extra * limits.sessionInternalBytes) {
      break;
    }
    affordable = candidate;
  }
  return affordable;
}

// Cuts `size` into `count` contiguous, non-overlapping segments whose boundaries
// are multiples of `align` (except the last, which ends exactly at `size`).
// Returns fewer segments when `count` is more than the size can carry at
// `minSegmentBytes`, and an empty vector for a zero size.
inline std::vector<Segment> splitSegments(uint64_t size, uint8_t count, uint32_t align, uint64_t minSegmentBytes) {
  std::vector<Segment> segments;
  if (size == 0 || count == 0) return segments;
  if (align == 0) align = 1;
  while (count > 1 && size / count < minSegmentBytes) --count;
  if (count == 1) return {Segment{0, size}};
  uint64_t span = (size + count - 1) / count;
  span = (span + align - 1) / align * align;  // round up so whole sectors per cut
  if (span >= size) return {Segment{0, size}};
  uint64_t offset = 0;
  while (offset < size) {
    const uint64_t length = offset + span <= size ? span : size - offset;
    segments.push_back(Segment{offset, length});
    offset += length;
  }
  // A tail shorter than one aligned cut is folded into the previous segment:
  // two connections for 4 KiB is a handshake bought for nothing.
  if (segments.size() > 1) {
    Segment& tail = segments.back();
    if (tail.length < minSegmentBytes) {
      segments[segments.size() - 2].length += tail.length;
      segments.pop_back();
    }
  }
  return segments;
}

struct Plan {
  bool parallel = false;
  Stop reason = Stop::None;
  uint8_t connections = 1;
  std::vector<Segment> segments;  // one entry, [0, size), when !parallel
  uint64_t size = 0;

  // Total bytes the plan covers; equals size when it is usable.
  uint64_t covered() const {
    uint64_t sum = 0;
    for (const auto& segment : segments) sum += segment.length;
    return sum;
  }
  // True when the segments tile [0, size) exactly, with no gap and no overlap.
  // A plan that fails this must never reach the writer: a gap is a hole written
  // as raw card data, and the failure shows up as a sha256 mismatch after the
  // whole transfer.
  bool tiles() const {
    uint64_t expected = 0;
    for (const auto& segment : segments) {
      if (segment.offset != expected || segment.length == 0) return false;
      expected += segment.length;
      if (expected > size) return false;
    }
    return expected == size;
  }
};

// The one decision the engine asks the policy for. `forceSingle` carries the
// runtime facts the static flags cannot know: the manifest gave no size, the
// route answered a Range with a 200, or the port has its window widened in lwIP
// instead (Plus) so a second connection buys little.
inline Plan planTransfer(uint64_t size, const Capability& caps, const Limits& limits, bool forceSingle = false) {
  Plan plan;
  plan.size = size;
  if (forceSingle) {
    plan.reason = Stop::SingleRoute;
  } else if (size == 0) {
    plan.reason = Stop::SizeUnknown;
  } else if (size < limits.minParallelBytes) {
    plan.reason = Stop::TooSmall;
  } else if (!caps.psram) {
    plan.reason = Stop::NoPsram;
  } else if (!caps.narrowWindow) {
    plan.reason = Stop::WideWindow;
  } else if (!caps.memoryOk) {
    plan.reason = Stop::MemoryGate;
  }
  if (plan.reason == Stop::None) {
    const uint8_t affordable = affordableConnections(caps, limits);
    uint8_t wanted = limits.desiredConnections > limits.maxConnections ? limits.maxConnections
                                                                      : limits.desiredConnections;
    if (wanted > affordable) wanted = affordable;
    plan.connections = wanted;
    plan.segments = splitSegments(size, wanted, limits.align, limits.minSegmentBytes);
    plan.connections = static_cast<uint8_t>(plan.segments.size());
    if (plan.connections < 2) {
      plan.reason = Stop::TooFewParts;
      plan.connections = 1;
    } else {
      plan.parallel = true;
    }
  }
  if (!plan.parallel && plan.reason == Stop::None) plan.reason = Stop::TooSmall;
  if (!plan.parallel) {
    plan.connections = 1;
    plan.segments = size == 0 ? std::vector<Segment>{} : std::vector<Segment>{Segment{0, size}};
  }
  return plan;
}

// How many bytes the writer must pad before it can place `target` while the file
// currently ends at `eof`. Never negative, never larger than the target.
// Why padding at all: SdFat's FatFile::write walks the cluster chain from the
// current position and adds clusters without zeroing them
// (FatPartition::allocContiguous has no zero pass), so a write past EOF leaves
// whatever a deleted file left in the skipped sectors. Font packs are verified
// by sha256, so a hole would fail the install -- loudly but uselessly, after
// the whole transfer.
inline uint64_t gapToFill(uint64_t eof, uint64_t target) { return target > eof ? target - eof : 0; }

// True when a segment has finished its own span, so the next one may become the
// writer's head. Kept pure because the "did everything finish" answer is what
// decides whether the file may be renamed into place.
inline bool segmentComplete(const Segment& segment, uint64_t received) { return received >= segment.length; }

// How many bytes of [0, size) no leg filled, given what each leg delivered.
// `received[i]` means "the first n bytes of segments[i]'s span are in the file",
// which is what a contiguous reader of one span produces; the caller checks
// Plan::tiles() first, so the spans are disjoint and the sum is the union.
//
// This is the hole a segmented writer must never leave. Padding keeps the FAT
// chain whole, but a span nobody finished holds whatever the card had there
// before, and the only downstream sign is a sha256 mismatch that reads like a
// corrupt download rather than a short one.
inline uint64_t uncoveredBytes(uint64_t size, const std::vector<Segment>& segments,
                               const std::vector<uint64_t>& received) {
  uint64_t covered = 0;
  for (size_t i = 0; i < segments.size(); ++i) {
    const uint64_t got = i < received.size() ? received[i] : 0;
    covered += got > segments[i].length ? segments[i].length : got;  // clamp to the span
  }
  return covered > size ? 0 : size - covered;
}

}  // namespace netdl
