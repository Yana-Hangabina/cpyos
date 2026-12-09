#pragma once

// Parallel Range download for the board that cannot widen its TCP window.
//
// readpico's lwIP is linked precompiled with rcv_wnd fixed at 5760, so one
// connection is worth about 5760/RTT -- ~20 KB/s at the RTT measured to the
// mirrors on 2026-12-03 -- and nothing in sdkconfig or at runtime changes that.
// Several connections to the same mirror is the only remaining multiplier, which
// is what this file runs. Plus does not need it: its lwIP is built from source,
// so the window itself was widened in ports/metalio_plus/sdkconfig.defaults.
//
// The decisions (whether to parallelize at all, how many connections, where the
// cuts go, what a 200 means) are all in SegmentPlan.h and covered by
// test/dl_engine. What is left here is tasks, sockets and one SD handle.

#include <cstdint>
#include <string>
#include <vector>

#include "DownloadSession.h"
#include "SegmentPlan.h"

namespace netdl {

struct SegmentedOptions {
  Request request;              // identity shared by every segment
  Limits limits;                // the policy tunables, so a test can pin them
  ProgressFn progress;          // aggregate: (bytes in the file, total)
  const bool* cancelFlag = nullptr;  // the UI's flag, honoured per segment
  const char* logTag = "DSEG";
};

struct SegmentedReport {
  Outcome outcome = Outcome::Transport;
  bool parallel = false;      // more than one connection actually carried bytes
  bool sequential = false;    // fell back to one connection over the same file
  bool rangeRejected = false;  // the origin answered a bounded Range with more
  uint8_t legs = 1;           // segments the policy asked for
  uint8_t started = 0;        // segments that actually ran (one is always this task)
  Stop reason = Stop::None;   // why the run is not parallel, when it is not
  uint32_t repaired = 0;      // segments re-fetched one at a time after the run
  uint32_t handshakes = 0;
  uint64_t bytes = 0;         // bytes in the file when it finished
  uint64_t padded = 0;        // zero bytes written to keep the FAT chain whole
};

// True when this build could run more than one TLS session: PSRAM present and a
// PSRAM heap that answers. The C3 baseline reports false and takes the
// sequential path without any further policy work.
bool boardCanParallelize();

// The capability facts for the policy, read now rather than cached: a download
// that starts after the glyph caches were released sees different numbers.
Capability currentCapability();

// Fetches `url` into `destPath` over one caller-owned session. `size` is the
// whole-resource size when known (0 = unknown). Writes exactly to destPath: the
// caller owns staging and removal, as Staging::CallerOwned does.
// `resumeFrom` continues a file this caller already holds: the request becomes
// `Range: bytes=<resumeFrom>-` and the bytes land after what is on the card.
// Ignored (and the file rewritten from 0) when the file's size does not match,
// so a stale partial can never be extended by mistake.
Outcome fetchToFile(Session& session, const std::string& url, const std::string& destPath, uint64_t size,
                    const ProgressFn& progress, uint64_t* bytesWritten = nullptr, uint64_t resumeFrom = 0);

// The entry point a caller uses. Chooses the plan, runs it, falls back when the
// route or the board will not carry it, and reports which path produced the file.
// Does not verify the result: the caller still checks size and sha256.
// Must be called from a worker task, never the UI task (AGENTS: no second-scale
// blocking network work on the UI task).
SegmentedReport downloadSegmented(const std::string& url, const std::string& destPath, uint64_t size,
                                  const SegmentedOptions& options);

}  // namespace netdl
