#include "SegmentedDownload.h"

#include <Arduino.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

#include "BackgroundWork.h"
#include "HttpDownloader.h"

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR)
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#endif

namespace netdl {
namespace {

// A segment worker's stack carries the SDK's 2 KiB body buffer, this file's call
// chain, and the TLS handshake's working stack. 12 KiB is taken from PSRAM and
// never from internal RAM: readpico boots with 96-106 KB free internally and the
// panel push needs a contiguous 45 KB block of it, which is the same reason the
// install worker's own 16 KiB stack lives in PSRAM. If the caps allocation is
// refused the leg is not started at all -- its span is re-fetched after the run
// rather than bought with internal RAM.
constexpr uint32_t kSegmentStackBytes = 12 * 1024;

// Zero padding goes out in 4 KiB pieces. SdFat's FatFile::write walks the cluster
// chain adding clusters, and FatPartition::allocContiguous has no zero pass, so a
// bare write past EOF would leave the card's previous occupant in the hole and the
// pack would fail its sha256 after the whole transfer. Padding first means every
// byte the finished file holds was produced by this transfer.
constexpr uint32_t kZeroChunkBytes = 4096;

// Progress is summed from the legs rather than counted by each one, and this is how
// far it has to move before the UI hears: four legs delivering 2 KiB chunks would
// otherwise quadruple the callback rate for no visible difference.
constexpr uint64_t kProgressStrideBytes = 16 * 1024;

// How often the join loop wakes to look at the flags. Only cancel response depends
// on this, and 20 ms is well inside a repaint.
constexpr uint32_t kJoinPollMs = 20;

struct Writer {
  HalFile file;
  // HalFile serialises each individual call on the storage lock, which is the
  // wrong granularity here: seek-then-write is two calls and two tasks may
  // interleave them. This mutex covers the whole placement. Null means the writer
  // has exactly one user, which is the sequential case.
  void* mutex = nullptr;
  const uint8_t* zeros = nullptr;  // PSRAM scratch, owned by the caller
  uint64_t eof = 0;                // guarded by mutex
  uint64_t padded = 0;             // guarded by mutex
  bool failed = false;             // guarded by mutex

  bool open(const char* path, const char* tag) {
    Storage.remove(path);
    if (!Storage.openFileForWrite(tag, path, file)) return false;
    return file.isOpen();
  }
  // Continue a file that already holds exactly `offset` bytes. Anything else
  // (missing, short, longer) starts clean instead of appending to a stranger:
  // the one thing worse than restarting a transfer is a file whose prefix
  // belongs to another version of it, and the size is the only cheap proof.
  //
  // O_RDWR|O_CREAT, never openFileForWrite(): that one passes O_TRUNC, so the
  // partial was truncated to zero at open, the size check failed, and every
  // "resume" restarted the transfer. Measured 2026-12-08 on e4p: 3,850,240
  // bytes were kept and then re-downloaded from zero.
  bool openAt(const char* path, const char* tag, uint64_t offset, uint64_t* resumedTo) {
    *resumedTo = 0;
    if (offset == 0) return open(path, tag);
    file = Storage.open(path, O_RDWR | O_CREAT);
    if (!file.isOpen()) return false;
    if (file.size() == offset) {
      eof = offset;
      *resumedTo = offset;
      return true;
    }
    if (!file.truncate(0) || !file.seek64(0)) {
      file.close();
      return false;
    }
    return true;
  }
  void close() {
    if (file.isOpen()) file.close();
  }
  bool place(uint64_t offset, const uint8_t* data, size_t len);
  // The sequential sink needs this when a server restarts a body it was asked to
  // resume: the file belongs to that transfer alone, so it can be emptied.
  bool restart() {
    if (!file.seek64(0)) return false;
    file.truncate(0);
    eof = 0;
    return true;
  }
};

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR)
class LockGuard {
 public:
  explicit LockGuard(void* mutex) : mutex_(static_cast<SemaphoreHandle_t>(mutex)) {
    if (mutex_) xSemaphoreTake(mutex_, portMAX_DELAY);
  }
  ~LockGuard() {
    if (mutex_) xSemaphoreGive(mutex_);
  }
  LockGuard(const LockGuard&) = delete;
  LockGuard& operator=(const LockGuard&) = delete;

 private:
  SemaphoreHandle_t mutex_;
};
#else
class LockGuard {
 public:
  explicit LockGuard(void*) {}
};
#endif

bool Writer::place(uint64_t offset, const uint8_t* data, size_t len) {
  if (len == 0) return true;
  LockGuard guard(mutex);
  if (failed || !file.isOpen()) return false;
  if (offset > eof) {
    if (zeros == nullptr) {
      // Without a zero source the gap would keep whatever the card held there.
      // Failing the transfer is correct; writing plausible-looking garbage is not.
      failed = true;
      return false;
    }
    if (!file.seek64(eof)) {
      failed = true;
      return false;
    }
    const uint64_t gap = offset - eof;
    uint64_t remaining = gap;
    while (remaining > 0) {
      const size_t chunk = remaining > kZeroChunkBytes ? kZeroChunkBytes : static_cast<size_t>(remaining);
      if (file.write(zeros, chunk) != chunk) {
        failed = true;
        return false;
      }
      eof += chunk;
      remaining -= chunk;
    }
    padded += gap;
  }
  if (!file.seek64(offset)) {
    failed = true;
    return false;
  }
  if (file.write(data, len) != len) {
    failed = true;
    return false;
  }
  if (offset + len > eof) eof = offset + len;
  return true;
}

struct Leg {
  Segment range{0, 0};
  Writer* writer = nullptr;
  std::unique_ptr<Session> session;
  std::atomic<bool> stop{false};  // per-leg cancel, read by this leg's Session
  std::atomic<uint64_t> received{0};
  std::atomic<bool> finished{false};
  Outcome outcome = Outcome::Transport;
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR)
  TaskHandle_t task = nullptr;
  bool spawned = false;
#endif

  bool done() const { return received.load(std::memory_order_relaxed) >= range.length; }
};

// Everything a leg needs to run itself, in one heap cell so a task argument
// outlives the spawn. `legs` is shared so progress is the honest sum of all of them
// rather than one leg's own count, which would run backwards when a leg restarts.
struct LegRun {
  Leg* leg = nullptr;
  const std::string* url = nullptr;
  const std::vector<std::unique_ptr<Leg>>* legs = nullptr;
  ProgressFn progress;
  uint64_t total = 0;
  std::atomic<uint64_t> reported{0};
  std::atomic<bool>* rangeRejected = nullptr;
};

uint64_t receivedTotal(const std::vector<std::unique_ptr<Leg>>& legs) {
  uint64_t sum = 0;
  for (const auto& leg : legs) sum += leg->received.load(std::memory_order_relaxed);
  return sum;
}

void stopAll(const std::vector<std::unique_ptr<Leg>>& legs) {
  for (const auto& leg : legs) leg->stop.store(true, std::memory_order_release);
}

// Runs one leg's interval into the shared file. Resume is per leg: the byte count
// this leg holds is its own, so a drop costs this span and not the transfer, and a
// retry continues from it instead of restarting the file.
void runLeg(LegRun& run) {
  Leg& leg = *run.leg;
  leg.finished.store(false, std::memory_order_release);
  const uint64_t held = leg.received.load(std::memory_order_relaxed);
  Sink sink;
  sink.write = [&leg, &run](const uint8_t* data, size_t len) {
    if (leg.stop.load(std::memory_order_acquire)) return false;
    const uint64_t received = leg.received.load(std::memory_order_relaxed);
    if (received > leg.range.length || len > leg.range.length - received) {
      // More body than the interval asked for. Over a bounded Range that can only
      // mean the origin ignored it, so segmentation is off for this route. Say so to
      // the whole run rather than writing a neighbour's bytes into this span.
      if (run.rangeRejected != nullptr) run.rangeRejected->store(true, std::memory_order_release);
      leg.stop.store(true, std::memory_order_release);
      return false;
    }
    if (!leg.writer->place(leg.range.offset + received, data, len)) {
      leg.stop.store(true, std::memory_order_release);
      return false;
    }
    leg.received.store(received + len, std::memory_order_relaxed);
    if (run.progress && run.legs != nullptr) {
      const uint64_t done = receivedTotal(*run.legs);
      const uint64_t last = run.reported.load(std::memory_order_relaxed);
      if (done >= run.total || done + kProgressStrideBytes >= last) {
        run.reported.store(done, std::memory_order_relaxed);
        run.progress(done > run.total ? run.total : done, run.total);
      }
    }
    return true;
  };
  // The server restarted the body at byte 0. That is only usable by a transfer that
  // owns the whole file, so the run gives up on parallelism and the sequential pass
  // redoes it -- this leg cannot place those bytes and must not truncate under the
  // others.
  sink.reset = [&leg, &run]() {
    if (run.rangeRejected != nullptr) run.rangeRejected->store(true, std::memory_order_release);
    if (run.legs != nullptr) stopAll(*run.legs);
    return false;
  };
  if (held < leg.range.length) {
    const uint64_t lastByte = leg.range.offset + leg.range.length - 1;
    uint64_t whole = 0;
    leg.outcome = leg.session->fetch(*run.url, leg.range.offset + held, lastByte, sink, nullptr, &whole);
    // A resume the server answered from byte 0 delivers nothing, so the
    // over-delivery check above never fires for it. The session saw the ignored
    // Range in its headers, and without reading that back this leg would be
    // retried forever on a route that cannot be segmented.
    if (leg.session->rangeIgnored() && run.rangeRejected != nullptr) {
      run.rangeRejected->store(true, std::memory_order_release);
    }
  }
  leg.finished.store(true, std::memory_order_release);
}

#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR)
void legTrampoline(void* param) {
  auto& run = *static_cast<LegRun*>(param);
  // Reference-counted, so nesting inside the install worker's own guard is correct,
  // and a stand-alone caller still keeps standby off a running transfer.
  background_work::Guard guard;
  runLeg(run);
  vTaskSuspend(nullptr);  // reaped by downloadSegmented, which knows the stack kind
}

void reapLeg(Leg& leg) {
  if (leg.task == nullptr) return;
  // Created with caps, so it must be deleted with them: vTaskDelete would leak the
  // whole PSRAM stack (AGENTS networking rule 4). Never reaped while in flight --
  // the join loop above waits for finished first.
  vTaskDeleteWithCaps(leg.task);
  leg.task = nullptr;
}
#endif

// One sequential fetch over a caller-owned session, into a file that caller owns.
// Also the fallback leg of a parallel run the route refused to segment.
Outcome fetchSequential(Session& session, const std::string& url, const std::string& destPath, uint64_t size,
                       const ProgressFn& progress, const char* tag, uint64_t* bytesWritten,
                       uint64_t resumeFrom = 0) {
  Writer writer;
  writer.zeros = nullptr;  // everything lands at eof, so nothing is ever padded
  writer.mutex = nullptr;  // one task, and the storage lock covers each call
  // Stage lines. On e4p 2026-12-04 a font transfer showed no body byte for
  // minutes with no timeout firing; the only way to tell "blocked opening the
  // file" from "blocked waiting on the peer" is to name each step. The session
  // path used to bypass HttpDownloader's probes entirely.
  const uint32_t stageStart = millis();
  uint64_t resumed = 0;
  if (!writer.openAt(destPath.c_str(), tag, resumeFrom, &resumed)) {
    LOG_ERR(tag, "cannot open %s for writing", destPath.c_str());
    return Outcome::File;
  }
  LOG_INF(tag, "stage: opened %s (%u ms)%s%s", destPath.c_str(), static_cast<unsigned>(millis() - stageStart),
          resumed != 0 ? " resuming at " : "", resumed != 0 ? std::to_string(resumed).c_str() : "");
  uint64_t written = resumed;
  struct SeqStats {
    uint32_t windowStart = 0;
    uint64_t windowBytes = 0;
    uint32_t chunks = 0, maxChunk = 0, writeMsSum = 0, waitMsSum = 0, waitMsMax = 0;
    uint32_t lastArrival = 0, lastWriteMs = 0;
    bool haveLast = false;
  } stats;
  stats.windowStart = millis();
  Sink sink;
  sink.write = [&](const uint8_t* data, size_t len) {
    const uint32_t now = millis();
    if (stats.haveLast) {
      const uint32_t gap = now - stats.lastArrival;
      const uint32_t wait = gap > stats.lastWriteMs ? gap - stats.lastWriteMs : 0;
      stats.waitMsSum += wait;
      if (wait > stats.waitMsMax) stats.waitMsMax = wait;
    }
    const uint32_t w0 = millis();
    const bool okWrite = writer.place(written, data, len);
    const uint32_t wms = millis() - w0;
    if (!okWrite) return false;
    stats.lastWriteMs = wms;
    stats.writeMsSum += wms;
    stats.haveLast = true;
    stats.lastArrival = millis();
    written += len;
    stats.windowBytes += len;
    stats.chunks++;
    if (len > stats.maxChunk) stats.maxChunk = len;
    const uint32_t winMs = now - stats.windowStart;
    if (winMs >= 2000) {
      LOG_INF(tag, "stat %u KB in %u ms (%u KB/s): chunks=%u max=%u writeSum=%u waitSum=%u waitMax=%u",
              static_cast<unsigned>(stats.windowBytes / 1024), static_cast<unsigned>(winMs),
              static_cast<unsigned>(stats.windowBytes / 1024 * 1000 / winMs), static_cast<unsigned>(stats.chunks),
              static_cast<unsigned>(stats.maxChunk), static_cast<unsigned>(stats.writeMsSum),
              static_cast<unsigned>(stats.waitMsSum), static_cast<unsigned>(stats.waitMsMax));
      stats.windowStart = now;
      stats.windowBytes = 0;
      stats.chunks = 0;
      stats.writeMsSum = 0;
      stats.waitMsSum = 0;
      stats.waitMsMax = 0;
    }
    return true;
  };
  sink.reset = [&]() {
    if (!writer.restart()) return false;
    written = 0;
    return true;
  };
  // Progress comes from the session's own (absolute byte, whole-resource size) pair
  // rather than from the sink, so a caller that passed no size still gets a real
  // total once the response headers say what the resource is.
  ProgressFn reporting;
  if (progress) {
    reporting = [&progress, size](uint64_t have, uint64_t whole) { progress(have, whole != 0 ? whole : size); };
  }
  LOG_INF(tag, "stage: fetch begin (%u ms)", static_cast<unsigned>(millis() - stageStart));
  const Outcome outcome = session.fetch(url, resumed, kToTheEnd, sink, reporting, nullptr);
  LOG_INF(tag, "stage: fetch returned %s after %u ms", outcomeName(outcome),
          static_cast<unsigned>(millis() - stageStart));
  const uint64_t eof = writer.eof;
  writer.close();
  if (bytesWritten != nullptr) *bytesWritten = written;
  if (writer.padded != 0) {
    // A sequential writer that had to pad is a bug, not a fallback: it writes only
    // at eof. Say so loudly because the symptom otherwise is a sha256 mismatch.
    LOG_ERR(tag, "sequential writer padded %llu bytes (unexpected)", static_cast<unsigned long long>(writer.padded));
  }
  LOG_INF(tag, "single: %s %llu bytes, connect %u ms, handshakes %u", outcomeName(outcome),
          static_cast<unsigned long long>(eof), static_cast<unsigned>(session.lastConnectMs()),
          static_cast<unsigned>(session.handshakes()));
  return outcome;
}

// The identity every leg sends. Credentials are per-Request, so a caller that has
// any must want every segment to carry them.
Request legRequest(const SegmentedOptions& options, Leg& leg) {
  Request request = options.request;
  request.cancelFlag = options.cancelFlag;
  // Per-leg cancel. std::atomic<bool> cannot be handed out as a const bool*, and one
  // leg going bad must not stop its neighbours.
  request.abort = [&leg] { return leg.stop.load(std::memory_order_acquire); };
  return request;
}

Request singleRequest(const SegmentedOptions& options) {
  Request request = options.request;
  request.cancelFlag = options.cancelFlag;
  return request;
}

}  // namespace

bool boardCanParallelize() {
#if defined(SIMULATOR)
  return false;
#elif defined(BOARD_HAS_PSRAM)
  return HalMemory::getPsramHeap().freeBytes > 0;
#else
  // The C3 baseline: about 380 KB of RAM and no PSRAM, so a second TLS session has
  // nowhere to put its record buffers.
  return false;
#endif
}

Capability currentCapability() {
  Capability caps;
  const auto internal = HalMemory::getInternalHeap();
  const auto psram = HalMemory::getPsramHeap();
  caps.internalFree = static_cast<uint32_t>(std::min<size_t>(internal.freeBytes, UINT32_MAX));
  caps.internalLargest = static_cast<uint32_t>(std::min<size_t>(internal.largestBlockBytes, UINT32_MAX));
  caps.psramFree = static_cast<uint32_t>(std::min<size_t>(psram.freeBytes, UINT32_MAX));
  caps.psram = boardCanParallelize();
  // Read the window from the same sdkconfig.h that produced the lwIP archive this
  // image links: readpico's prebuilt liblwip.a was compiled at 5760 B
  // (framework-arduinoespressif32-libs/esp32s3/*/include/sdkconfig.h), so it is
  // narrow by construction, while the Plus port rebuilds lwIP from source and its
  // widened CONFIG_LWIP_TCP_WND_DEFAULT flips this without any per-board constant
  // here. A build that does not expose the symbol stays narrow, which is readpico.
  // Measured on e4p 2026-12-04: with a 32 KiB window and RSSI -41 dBm, one
  // connection still delivered 1-54 KB/s because the *peer* paces each record
  // (waitSum 95%+ of the transfer, writeSum <2%). The limiter is per-connection,
  // so width is not the question: keep segmentation available on every PSRAM
  // board and let the size/memory gates decide.
  caps.narrowWindow = true;
#if defined(CONFIG_LWIP_MAX_SOCKETS)
  caps.maxSockets = CONFIG_LWIP_MAX_SOCKETS > 255 ? 255 : static_cast<uint8_t>(CONFIG_LWIP_MAX_SOCKETS);
#endif
  return caps;
}

Outcome fetchToFile(Session& session, const std::string& url, const std::string& destPath, uint64_t size,
                    const ProgressFn& progress, uint64_t* bytesWritten, uint64_t resumeFrom) {
  return fetchSequential(session, url, destPath, size, progress, "DLD", bytesWritten, resumeFrom);
}

SegmentedReport downloadSegmented(const std::string& url, const std::string& destPath, uint64_t size,
                                  const SegmentedOptions& options) {
  SegmentedReport report;
  const char* tag = options.logTag != nullptr ? options.logTag : "DSEG";
  // Read at the moment of the decision: NetworkStartup::prepare() and the glyph
  // cache release both move these numbers, and a cached copy would justify a plan
  // the heap cannot honour.
  Capability caps = currentCapability();
  caps.memoryOk = HttpDownloader::hasMemoryForTls();
  const Plan plan = planTransfer(size, caps, options.limits);
  report.reason = plan.reason;
  report.legs = plan.connections;
  LOG_INF(tag, "plan: %s, size %llu, legs %u", stopName(plan.reason), static_cast<unsigned long long>(size),
          static_cast<unsigned>(plan.connections));

  auto sequentialFallback = [&](Stop reason) {
    report.parallel = false;
    report.sequential = true;
    report.legs = 1;
    report.started = 1;
    report.reason = reason;
    Session session(singleRequest(options));
    uint64_t written = 0;
    report.outcome = fetchSequential(session, url, destPath, size, options.progress, tag, &written);
    report.bytes = written;
    report.handshakes = session.handshakes();
  };

#if !defined(BOARD_HAS_PSRAM) || defined(SIMULATOR)
  // The policy refuses parallelism without PSRAM, so a plan that asks for it here is
  // a caller that overrode the limits -- run one connection and say so rather than
  // compile a path that would need task APIs this target does not have.
  sequentialFallback(plan.parallel ? Stop::NoPsram : plan.reason);
  return report;
#else
  if (!plan.parallel) {
    sequentialFallback(plan.reason);
    return report;
  }
  if (!plan.tiles()) {
    // Belt and braces: the policy builds the plan from the same size it is asked
    // to cover, so a plan that does not tile is a code bug. Writing such a plan
    // would leave holes behind and look like a bad mirror.
    LOG_ERR(tag, "segment plan does not tile %llu bytes; running one connection",
            static_cast<unsigned long long>(size));
    sequentialFallback(Stop::TooFewParts);
    return report;
  }

  Writer writer;
  void* mutex = xSemaphoreCreateMutex();
  memory::ByteBuffer zeros = memory::makePsramByteBufferNoThrow(kZeroChunkBytes);
  auto release = [&writer, &mutex]() {
    writer.close();
    if (mutex != nullptr) vSemaphoreDelete(static_cast<SemaphoreHandle_t>(mutex));
  };
  writer.mutex = mutex;
  writer.zeros = zeros.get();
  if (mutex == nullptr || zeros == nullptr) {
    // No 4 KiB of PSRAM means no safe way to place a segment out of order.
    if (mutex != nullptr) vSemaphoreDelete(static_cast<SemaphoreHandle_t>(mutex));
    LOG_ERR(tag, "no scratch for a segmented run; running one connection");
    sequentialFallback(Stop::MemoryGate);
    return report;
  }
  if (!writer.open(destPath.c_str(), tag)) {
    LOG_ERR(tag, "cannot open %s for writing", destPath.c_str());
    vSemaphoreDelete(static_cast<SemaphoreHandle_t>(mutex));
    report.outcome = Outcome::File;
    return report;
  }

  std::vector<std::unique_ptr<Leg>> legs;
  legs.reserve(plan.segments.size());
  std::vector<std::unique_ptr<LegRun>> runs;
  runs.reserve(plan.segments.size());
  std::atomic<bool> rangeRejected{false};
  bool allocationFailed = false;
  for (const Segment& range : plan.segments) {
    auto leg = makeUniqueNoThrow<Leg>();
    auto run = makeUniqueNoThrow<LegRun>();
    if (leg == nullptr || run == nullptr) {
      allocationFailed = true;
      break;
    }
    leg->range = range;
    leg->writer = &writer;
    // The Session holds a pointer into this Leg (its abort predicate), so Legs are
    // heap cells in a vector of unique_ptr and never move.
    leg->session = makeUniqueNoThrow<Session>(legRequest(options, *leg));
    if (leg->session == nullptr) {
      allocationFailed = true;
      break;
    }
    run->leg = leg.get();
    run->url = &url;
    run->legs = &legs;
    run->progress = options.progress;
    run->total = size;
    run->rangeRejected = &rangeRejected;
    legs.push_back(std::move(leg));
    runs.push_back(std::move(run));
  }
  if (legs.size() < 2 || allocationFailed) {
    legs.clear();
    runs.clear();
    release();
    sequentialFallback(allocationFailed ? Stop::MemoryGate : Stop::TooFewParts);
    return report;
  }

  const uint32_t startedAt = millis();
  // Legs 1..n-1 get their own task; leg 0 runs on this one, so a four-way download
  // costs three extra stacks instead of four and the head of the file starts at once.
  report.started = 1;
  for (size_t i = 1; i < legs.size(); ++i) {
    Leg& leg = *legs[i];
    const BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        legTrampoline, "segdl", kSegmentStackBytes / sizeof(StackType_t), runs[i].get(), tskIDLE_PRIORITY, &leg.task, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
      // Not fatal: this span is re-fetched after the others finish.
      leg.task = nullptr;
      LOG_ERR(tag, "segment %zu stack refused; it will be fetched after the run", i);
      continue;
    }
    leg.spawned = true;
    ++report.started;
  }
  LOG_INF(tag, "start: %u legs, %u running, size %llu, internal %u/%u, psram %u",
          static_cast<unsigned>(legs.size()), static_cast<unsigned>(report.started),
          static_cast<unsigned long long>(size), static_cast<unsigned>(caps.internalFree),
          static_cast<unsigned>(caps.internalLargest), static_cast<unsigned>(caps.psramFree));

  runLeg(*runs[0]);

  // No task is killed from here: deleting one mid-write or mid-handshake leaves
  // SdFat and wolfSSL holding state nobody owns. The loop relies on each Session's
  // bounded attempts and per-read timeout to end, and on the flags to make it end
  // soon.
  uint32_t waited = 0;
  for (;;) {
    bool pending = false;
    for (auto& leg : legs) {
      if (leg->spawned && !leg->finished.load(std::memory_order_acquire)) pending = true;
    }
    if (!pending) break;
    if ((options.cancelFlag != nullptr && *options.cancelFlag) || rangeRejected.load(std::memory_order_acquire)) {
      stopAll(legs);
    }
    vTaskDelay(pdMS_TO_TICKS(kJoinPollMs));
    waited += kJoinPollMs;
    if (waited >= 10000) {
      waited = 0;
      LOG_INF(tag, "waiting: %llu of %llu bytes in", static_cast<unsigned long long>(receivedTotal(legs)),
              static_cast<unsigned long long>(size));
    }
  }

  // A leg whose task was refused, and any leg that fell short, is re-run on this
  // task. Each pass resumes from the bytes that leg already holds, so per-segment
  // failure costs its own span and not the transfer.
  for (size_t i = 0; i < legs.size() && !rangeRejected.load(std::memory_order_acquire); ++i) {
    if (options.cancelFlag != nullptr && *options.cancelFlag) break;
    if (legs[i]->done()) continue;
    ++report.repaired;
    runLeg(*runs[i]);
  }
  for (auto& leg : legs) reapLeg(*leg);

  if (rangeRejected.load(std::memory_order_acquire)) {
    // The route will not answer a bounded Range. Start over on one connection;
    // fetchSequential opens the file itself, so no partial segment survives.
    report.rangeRejected = true;
    for (auto& leg : legs) {
      if (leg->session != nullptr) report.handshakes += leg->session->handshakes();
      leg->session.reset();
    }
    legs.clear();
    runs.clear();
    release();
    sequentialFallback(Stop::SingleRoute);
    return report;
  }

  uint64_t bytesInFile = 0;
  bool writerFailed = false;
  {
    LockGuard guard(mutex);  // every leg is joined, so this is uncontended
    bytesInFile = writer.eof;
    report.padded = writer.padded;
    writerFailed = writer.failed;
  }
  bool allDone = !writerFailed;
  Outcome worst = Outcome::Ok;
  std::vector<uint64_t> held;
  held.reserve(legs.size());
  for (const auto& leg : legs) {
    held.push_back(leg->received.load(std::memory_order_relaxed));
    if (leg->outcome != Outcome::Ok && worst == Outcome::Ok) worst = leg->outcome;
    if (leg->session != nullptr) report.handshakes += leg->session->handshakes();
  }
  // The plan tiles the resource (planTransfer guarantees it), so the only way a
  // byte goes unwritten is a leg that stopped early. Asking the policy for the
  // count rather than trusting each leg's own flag is the point: a leg that
  // reported success and delivered 4 KiB short would otherwise publish a file
  // whose middle is old card data, and the install would fail at the sha256 with
  // the log saying the download was fine.
  const uint64_t missing = uncoveredBytes(size, plan.segments, held);
  if (missing != 0) {
    LOG_ERR(tag, "%llu of %llu bytes never arrived", static_cast<unsigned long long>(missing),
            static_cast<unsigned long long>(size));
    allDone = false;
  }
  const bool cancelled = options.cancelFlag != nullptr && *options.cancelFlag;
  const size_t legCount = legs.size();
  for (auto& leg : legs) leg->session.reset();
  legs.clear();
  runs.clear();
  release();

  const uint32_t elapsed = millis() - startedAt;
  const uint32_t perSecond = elapsed == 0 ? 0 : static_cast<uint32_t>((bytesInFile * 1000ULL) / elapsed);
  report.bytes = bytesInFile;
  report.parallel = report.started > 1;
  if (cancelled) {
    report.outcome = Outcome::Aborted;
  } else if (allDone) {
    report.outcome = Outcome::Ok;
  } else {
    report.outcome = worst == Outcome::Ok ? Outcome::Transport : worst;
  }
  LOG_INF(tag, "done: %s %llu bytes in %u ms (%u KB/s), %u/%u legs, %u handshakes, %llu padded, %u repaired",
          outcomeName(report.outcome), static_cast<unsigned long long>(bytesInFile), static_cast<unsigned>(elapsed),
          static_cast<unsigned>(perSecond / 1024), static_cast<unsigned>(report.started),
          static_cast<unsigned>(legCount), static_cast<unsigned>(report.handshakes),
          static_cast<unsigned long long>(report.padded), static_cast<unsigned>(report.repaired));
  return report;
#endif
}

}  // namespace netdl
