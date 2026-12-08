#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "network/DownloadRoutes.h"

namespace download_probe {

// ---------------------------------------------------------------------------
// Legacy shape: what a completed *transfer* sample says about a route.
// ---------------------------------------------------------------------------

// One measured route. `ok` is false when the sample never completed, in which
// case the timings describe the attempt that failed.
struct Measurement {
  bool ok = false;
  uint32_t bytesPerSecond = 0;
  uint32_t firstByteMs = 0;
};

// Pure half of the selection: given a measurement per candidate, which index
// wins? Failed routes lose to any working one; between two working routes the
// higher goodput wins, and an equal goodput is broken by the faster first byte
// (a route that starts sooner is the one a small file should use). Returns
// SIZE_MAX when nothing worked.
//
// Ties resolve to the earlier candidate, so an all-failed or all-equal set keeps
// the shortlist's own order rather than picking an arbitrary mirror.
//
// Defined inline (rather than in the .cpp, which pulls in HttpDownloader and therefore
// Arduino) so the host test compiles the shipped comparator instead of a transcription
// of it. The rule it encodes is now the *fallback* path's rule; bestTimingIndex below is
// what decides first. Both live in this one header because they are the two halves of
// one answer to one question, and the day they disagree is the day a route choice stops
// being explainable.
inline size_t bestIndex(const std::vector<Measurement>& measurements) {
  size_t best = SIZE_MAX;
  uint32_t bestBps = 0;
  uint32_t bestFirstByte = UINT32_MAX;
  for (size_t i = 0; i < measurements.size(); ++i) {
    const Measurement& m = measurements[i];
    if (!m.ok) continue;
    if (best == SIZE_MAX || m.bytesPerSecond > bestBps ||
        (m.bytesPerSecond == bestBps && m.firstByteMs < bestFirstByte)) {
      best = i;
      bestBps = m.bytesPerSecond;
      bestFirstByte = m.firstByteMs;
    }
  }
  return best;
}

// ---------------------------------------------------------------------------
// What the probe actually measures now: reachability and latency, not goodput.
//
// Why the change. A transfer sample costs one TLS handshake, which on these
// boards measured 4-11 s per candidate, and the device then throws the bytes
// away. Meanwhile the thing that decides device throughput is already known
// before a single byte moves: lwIP's receive window is CONFIG_LWIP_TCP_WND_DEFAULT
// = 5760 and on readpico lwIP is a *precompiled* archive, so the window cannot be
// raised and goodput ~= 5760 / RTT. The 2026-11 history proves the model -- 383 KB/s
// observed from gh-proxy.org (RTT ~= 15 ms at the time) against 4 KB/s from
// gh-proxy.com today. So RTT is the measurement, and a TCP connect is the cheapest
// honest way to get it. Only the winner pays for a handshake.
//
// ★ What connect time does NOT settle, stated because the 2026-12-03 table says so:
// among the working mirrors the connect times were 0.26-0.29 s -- a 30 ms spread --
// while their throughput was 160, 154, 99-124, 67-88 and 49 KB/s. A bandwidth cap
// inside a mirror is invisible to a three-way handshake. So this probe reliably
// separates the two classes that actually cost seconds (direct GitHub at 0.31-0.92 s
// connect / 1.3-7.7 KB/s, and a dead or stalling mirror such as ghproxy.net's 18.4 s
// to first byte), and it does NOT rank the good ones against each other. That ranking
// comes from route_memory: the chosen route is the one that demonstrably delivered a
// whole pack, remembered across boots, and dropped after kForgetAfterFailures. Cheap
// probe picks the field, evidence over sessions picks the winner. Do not "fix" the
// probe by making it download samples again -- that is the 4-11 s per candidate this
// replaced.
// ---------------------------------------------------------------------------
struct Timing {
  bool reachable = false;      // the TCP connection completed inside the budget
  uint32_t connectMs = 0;      // RTT proxy; only meaningful when reachable
  uint32_t firstByteMs = 0;    // 0 = not measured (the connect probe never reads)
  uint32_t bytesPerSecond = 0; // 0 = not measured; reserved for a caller that sampled
};

// How many candidates one probe round may hold open at once. Kept small on
// purpose: the Plus port runs two httpd instances against CONFIG_LWIP_MAX_SOCKETS
// = 10 (ports/metalio_plus/docs/BRINGUP.md), and ESP32-C3 -- which compiles this
// shared file too -- has the smallest socket and memory pool of the set. Probing
// more routes than this is what the throughput fallback is for.
inline constexpr size_t kMaxProbedRoutes = 4;
// Whole-probe wall clock. Measured host-side connect times were 0.12-0.49 s, so this
// is ~5x the slowest successful connect and still less than one old handshake.
inline constexpr uint32_t kRouteProbeBudgetMs = 2500;
// Two connect times this far apart are not evidence of a different route: they are
// evidence of a different millisecond. 80 ms comes straight out of the 2026-12-03 bench,
// where the five working mirrors spanned 0.26-0.29 s -- a 30 ms spread -- while their
// throughput spanned 49-266 KB/s. Ranking on a strict connectMs would therefore have put
// gh-proxy.com (0.26 s, 67-88 KB/s) *ahead* of gh-proxy.org (0.26-0.27 s, 160-266 KB/s),
// which is the old bug with a new measurement behind it. Inside this band the shortlist
// order decides, and the shortlist is in measured-quality order. A route that is
// materially slower to connect still loses: raw.githubusercontent.com at 0.31-0.92 s and
// ghproxy.net at 0.49 s + 18.4 s to first byte both fall outside it.
inline constexpr uint32_t kRttTieMs = 80;
// Every candidate URL is https, and the probe only ever asks "can I open a TCP
// connection", so the port is not parsed from the URL except when it is written.
inline constexpr uint16_t kProbePort = 443;
// Longest host this module will probe. GitHub + every mirror in
// CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS fits with room to spare.
inline constexpr size_t kMaxProbeHostBytes = 63;

// The ordering rule, one owner, inline so the host test compiles the shipped code
// rather than a copy of it (see test/partition_pack_plan for the same technique).
//
//   reachable beats unreachable
//   -> connectMs better by more than kRttTieMs wins; worse by more than that loses
//   -> within kRttTieMs the routes are equally fast to reach, so connect time stops
//      being information: firstByteMs decides (0 = unmeasured, and it loses to any
//      measurement)
//   -> then bytesPerSecond, for a caller that sampled
//   -> then the earlier candidate, which is the shortlist's own order and therefore
//      CrossMuxEndpoints' measured-quality order
// Returns SIZE_MAX when nothing is reachable.
inline size_t bestTimingIndex(const Timing* timings, const size_t count) {
  if (timings == nullptr) return SIZE_MAX;
  size_t best = SIZE_MAX;
  for (size_t i = 0; i < count; ++i) {
    const Timing& t = timings[i];
    if (!t.reachable) continue;
    if (best == SIZE_MAX) {
      best = i;
      continue;
    }
    const Timing& b = timings[best];
    // Saturation-free by construction: connectMs is a millis() difference bounded by
    // kRouteProbeBudgetMs, so t.connectMs + kRttTieMs cannot wrap.
    const bool tClearlyFaster = t.connectMs + kRttTieMs < b.connectMs;
    const bool bClearlyFaster = b.connectMs + kRttTieMs < t.connectMs;
    if (bClearlyFaster) continue;  // the incumbent wins outright, no tie-breaker applies
    if (!tClearlyFaster) {
      // Inside the band the two routes are equally fast to reach, so connect time is
      // not information and must not be allowed to pick. A route that never measured a
      // first byte (0) loses to one that did; equal first byte falls through to goodput;
      // equal goodput keeps the earlier candidate, i.e. the shortlist's quality order.
      const uint32_t tFirst = (t.firstByteMs == 0) ? UINT32_MAX : t.firstByteMs;
      const uint32_t bFirst = (b.firstByteMs == 0) ? UINT32_MAX : b.firstByteMs;
      if (tFirst > bFirst) continue;
      if (tFirst == bFirst && t.bytesPerSecond <= b.bytesPerSecond) continue;
    }
    best = i;
  }
  return best;
}

// Same rule over a vector. Kept so callers and tests do not hand out raw pointers.
inline size_t bestTimingIndex(const std::vector<Timing>& timings) {
  return bestTimingIndex(timings.data(), timings.size());
}

// Extract the authority of an https URL into `host` (NUL-terminated) and `port`.
// Pure, and it earns its keep: probing the wrong host is indistinguishable from
// probing a dead one, so the parse is tested instead of assumed. Returns false
// when the URL is not https, has no authority, or needs more than
// kMaxProbeHostBytes. Only IPv4-literal or name; the caller resolves.
inline bool probeTarget(const std::string& url, char* host, const size_t cap, uint16_t& port) {
  if (host == nullptr || cap == 0) return false;
  host[0] = '\0';
  port = kProbePort;
  static const char kScheme[] = "https://";
  if (url.size() < sizeof(kScheme) - 1 || std::memcmp(url.data(), kScheme, sizeof(kScheme) - 1) != 0) return false;
  size_t start = sizeof(kScheme) - 1;
  // Strip a userinfo section if one is ever present; the device never writes one,
  // but silently probing "user@host" as a hostname would look like a dead route.
  const size_t at = url.find('@', start);
  const size_t slash = url.find('/', start);
  if (at != std::string::npos && (slash == std::string::npos || at < slash)) start = at + 1;
  const size_t end = (slash == std::string::npos) ? url.size() : slash;
  if (end <= start) return false;
  size_t hostEnd = end;
  uint32_t parsedPort = 0;
  bool hasPort = false;
  const size_t colon = url.rfind(':', end - 1);
  if (colon != std::string::npos && colon >= start && colon < end) {
    for (size_t i = colon + 1; i < end; ++i) {
      if (url[i] < '0' || url[i] > '9') return false;
      parsedPort = parsedPort * 10u + static_cast<uint32_t>(url[i] - '0');
    }
    if (parsedPort == 0u || parsedPort > 65535u) return false;
    hasPort = true;
    hostEnd = colon;
  }
  const size_t length = hostEnd - start;
  if (length == 0 || length > kMaxProbeHostBytes || length >= cap) return false;
  for (size_t i = 0; i < length; ++i) {
    const char c = url[start + i];
    if (c <= 0x20 || c == 0x7F) return false;
    host[i] = c;
  }
  host[length] = '\0';
  port = hasPort ? static_cast<uint16_t>(parsedPort) : kProbePort;
  return true;
}

// Impure half: sample each candidate with `sampleBytes` and return the URL of
// the winner, or `advertised` when nothing answered. `logTag` names the feature
// in the log so a field report can say which route it chose and why.
//
// This is the only place that measures route speed. OTA, font packs and any
// later bulk download must call it instead of writing the loop again: the two
// copies this replaced had already drifted (OTA probed, font packs tried routes
// in order and gave up on the first slow one).
//
// Order of operations (2026-12-07):
//   1. parallel TCP connect to every candidate, bounded by kRouteProbeBudgetMs and
//      kMaxProbedRoutes sockets, then a `sampleBytes` transfer sample of the two
//      fastest-connecting *reachable* ones, and pick by bytes/s. The connect only
//      filters dead hosts: measured on e4p, the fastest connect delivered 2-10 KB/s
//      while the second-fastest sustained 20-55 KB/s, so connect latency decided
//      the route and decided it wrong.
//   2. if no route is reachable that way, or the shortlist is longer than the socket
//      budget, fall back to the old sequential transfer probe. A dead mirror list or an
//      exhausted socket pool must not turn into "no route at all".
// The signature did not change, so OtaUpdater and FontExtras got step 1 without either
// call site being edited (both are owned by another agent right now).
// The fallback sampling loop costs a TLS handshake per candidate, so it takes the
// caller's cancel flag too. Trailing default: every existing caller compiles as-is.
std::string selectUrl(const std::vector<download_routes::Candidate>& candidates, const std::string& advertised,
                      size_t sampleBytes, int probeTimeoutMs, const char* logTag,
                      const bool* cancelFlag = nullptr);

// Device-side measurement only: fills `timings[0..count]` (count <= kMaxProbedRoutes)
// and returns false when not even one socket could be created, i.e. when the caller
// should not trust the timings at all and must fall back. Exposed for logging and
// tests; `selectUrl` is what production callers use.
// `cancelFlag` is polled inside the wait loop: a caller that showed a cancel
// affordance must not have to wait out the whole probe window.
bool measureConnects(const std::vector<download_routes::Candidate>& candidates, Timing* timings, size_t count,
                     uint32_t budgetMs, const char* logTag, const bool* cancelFlag = nullptr);

}  // namespace download_probe
