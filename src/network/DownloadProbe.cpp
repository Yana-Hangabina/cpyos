#include "DownloadProbe.h"

// clang-format off
// HttpDownloader.h pulls Arduino/SdFat, whose macros collide with the lwip
// headers other includes reach first -- the same ordering hazard OtaUpdater.cpp
// pins with a comment. Keep these two above any other project header.
#include "network/HttpDownloader.h"
#include <Logging.h>
// clang-format on

// The connect probe speaks plain BSD sockets, which is what lwIP exposes on both
// device targets; the pattern (`socket` + `fcntl(O_NONBLOCK)` + `close`) is already
// in use on readpico in network/CrossPointWebServer.cpp:openDiscoverySocket, so the
// header set below is copied from there rather than invented. The simulator gets the
// host's own sockets so this file compiles -- and its ordering can be exercised --
// without lwIP.
#ifdef SIMULATOR
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <netinet/in.h>
#else
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#endif

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace download_probe {
namespace {

// One probed route. Deliberately a fixed array on the caller's stack: ESP32-C3 compiles
// this shared file with ~380KB of RAM and no PSRAM, and a heap allocation here would be
// a malloc per download for 4 x 24 bytes. The whole measurement layer allocates
// kMaxProbedRoutes slots plus a 64-byte host buffer and nothing else.
struct Slot {
  int fd = -1;
  bool pending = false;       // connect() returned EINPROGRESS, waiting on select()
  uint32_t startMs = 0;       // connect() issued, so DNS cost does not enter the RTT
};

// Resolve to one IPv4 address. lwIP's IPv4-only builds are the baseline here, and
// every host in CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS answers on A.
bool resolveV4(const char* host, const uint16_t port, sockaddr_in* out) {
  if (host == nullptr || out == nullptr) return false;
  addrinfo hints = {};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* result = nullptr;
  const int rc = getaddrinfo(host, nullptr, &hints, &result);
  if (rc != 0 || result == nullptr) {
    if (result != nullptr) freeaddrinfo(result);
    return false;
  }
  bool found = false;
  for (addrinfo* item = result; item != nullptr; item = item->ai_next) {
    if (item->ai_addr == nullptr || item->ai_family != AF_INET ||
        item->ai_addrlen < sizeof(sockaddr_in)) {
      continue;
    }
    // memcpy, not a reinterpret_cast assignment: RISC-V faults on unaligned wider
    // reads, and ai_addr is only guaranteed to be sockaddr-aligned.
    std::memcpy(out, item->ai_addr, sizeof(sockaddr_in));
    found = true;
    break;
  }
  freeaddrinfo(result);
  if (!found) return false;
  out->sin_family = AF_INET;
  out->sin_port = htons(port);
  return true;
}

int connectNow(Slot& slot, const sockaddr_in& addr) {
  slot.startMs = static_cast<uint32_t>(millis());
  const int rc = ::connect(slot.fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
  if (rc == 0) return 0;
  if (errno == EINPROGRESS || errno == EALREADY || errno == EWOULDBLOCK) return 1;
  return -1;
}

}  // namespace

bool measureConnects(const std::vector<download_routes::Candidate>& candidates, Timing* timings, size_t count,
                     const uint32_t budgetMs, const char* logTag, const bool* cancelFlag) {
  if (timings == nullptr || count == 0) return false;
  if (count > kMaxProbedRoutes) count = kMaxProbedRoutes;
  for (size_t i = 0; i < count; ++i) timings[i] = Timing{};

  Slot slots[kMaxProbedRoutes];
  int maxFd = -1;
  size_t opened = 0;

  for (size_t i = 0; i < count; ++i) {
    char host[kMaxProbeHostBytes + 1] = {};
    uint16_t port = kProbePort;
    if (!probeTarget(candidates[i].url, host, sizeof(host), port)) {
      LOG_INF(logTag, "probe [%s]: no https authority to connect to", candidates[i].label.c_str());
      continue;
    }
    sockaddr_in addr = {};
    if (!resolveV4(host, port, &addr)) {
      LOG_INF(logTag, "probe [%s] %s: name did not resolve", candidates[i].label.c_str(), host);
      continue;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
      LOG_INF(logTag, "probe [%s]: no socket (errno %d)", candidates[i].label.c_str(), errno);
      continue;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    slots[i].fd = fd;
    if (fd > maxFd) maxFd = fd;
    ++opened;
    const int state = connectNow(slots[i], addr);
    if (state == 0) {
      timings[i].reachable = true;
      timings[i].connectMs = static_cast<uint32_t>(millis()) - slots[i].startMs;
    } else if (state < 0) {
      close(slots[i].fd);
      slots[i].fd = -1;
    } else {
      slots[i].pending = true;
    }
  }

  if (opened == 0) {
    // No socket at all: not "every route is dead" but "this build could not ask".
    // The caller must fall back rather than conclude anything from these timings.
    LOG_ERR(logTag, "route probe could not open any socket; falling back to transfer sampling");
    return false;
  }

  // One wait for the whole set -- that is the point of doing this with sockets instead
  // of HttpDownloader::probeUrl: N handshakes in series becomes one select() window.
  while (maxFd >= 0) {
    fd_set writable;
    FD_ZERO(&writable);
    size_t pending = 0;
    for (size_t i = 0; i < count; ++i) {
      if (!slots[i].pending) continue;
      FD_SET(slots[i].fd, &writable);
      ++pending;
    }
    if (pending == 0) break;
    if (cancelFlag != nullptr && *cancelFlag) break;
    // The budget is per route, measured from that route's own connect(), so one slow
    // DNS lookup cannot spend the window the others still need.
    uint32_t longestPending = 0;
    const uint32_t now = static_cast<uint32_t>(millis());
    for (size_t i = 0; i < count; ++i) {
      if (!slots[i].pending) continue;
      const uint32_t spent = now - slots[i].startMs;
      if (spent > longestPending) longestPending = spent;
    }
    if (longestPending >= budgetMs) break;
    const uint32_t remainingMs = budgetMs - longestPending;
    timeval tv = {};
    tv.tv_sec = static_cast<decltype(tv.tv_sec)>(remainingMs / 1000u);
    tv.tv_usec = static_cast<decltype(tv.tv_usec)>((remainingMs % 1000u) * 1000u);
    const int ready = select(maxFd + 1, nullptr, &writable, nullptr, &tv);
    if (ready < 0) {
      LOG_INF(logTag, "route probe select failed (errno %d)", errno);
      break;
    }
    if (ready == 0) break;  // budget spent; whatever has not answered is unreachable
    for (size_t i = 0; i < count; ++i) {
      if (!slots[i].pending || !FD_ISSET(slots[i].fd, &writable)) continue;
      slots[i].pending = false;
      int soError = 0;
      socklen_t len = sizeof(soError);
      getsockopt(slots[i].fd, SOL_SOCKET, SO_ERROR, &soError, &len);
      timings[i].connectMs = static_cast<uint32_t>(millis()) - slots[i].startMs;
      timings[i].reachable = (soError == 0);
      if (soError != 0) timings[i].connectMs = 0;
    }
  }

  for (size_t i = 0; i < count; ++i) {
    if (slots[i].fd >= 0) {
      close(slots[i].fd);
      slots[i].fd = -1;
    }
    if (timings[i].reachable) {
      LOG_INF(logTag, "probe %s: tcp connect in %u ms", candidates[i].label.c_str(),
              static_cast<unsigned>(timings[i].connectMs));
    } else {
      LOG_INF(logTag, "probe %s: no tcp connection inside %u ms", candidates[i].label.c_str(),
              static_cast<unsigned>(budgetMs));
    }
  }
  return true;
}

std::string selectUrl(const std::vector<download_routes::Candidate>& candidates, const std::string& advertised,
                      const size_t sampleBytes, const int probeTimeoutMs, const char* logTag,
                      const bool* cancelFlag) {
  if (candidates.empty()) return advertised;
  if (candidates.size() == 1) return candidates.front().url;

  // How many of the best-connecting candidates get a byte sample. A TCP connect
  // is not a byte: measured 2026-12-07 on e4p, gh-proxy.org completed the
  // handshake in 214 ms and then delivered 2-10 KB/s with 13-45 s pauses, while
  // github.tbap.top (slower to connect, never sampled by the old ranking)
  // sustained 20-55 KB/s on the same file. Two samples cover the usual
  // preferred+best-other shape and bound the probe at two handshakes.
  constexpr size_t kMaxSampledRoutes = 2;

  // ---- 1. reachability for all of them at once, then bytes for the best few ----
  if (candidates.size() <= kMaxProbedRoutes) {
    Timing timings[kMaxProbedRoutes];
    if (measureConnects(candidates, timings, candidates.size(), kRouteProbeBudgetMs, logTag, cancelFlag)) {
      // Reachable candidates, fastest connect first (<= kMaxProbedRoutes entries).
      size_t order[kMaxProbedRoutes];
      size_t reachable = 0;
      for (size_t i = 0; i < candidates.size(); ++i) {
        if (timings[i].reachable) order[reachable++] = i;
      }
      for (size_t i = 1; i < reachable; ++i) {
        const size_t value = order[i];
        size_t j = i;
        while (j > 0 && timings[order[j - 1]].connectMs > timings[value].connectMs) {
          order[j] = order[j - 1];
          --j;
        }
        order[j] = value;
      }
      if (reachable == 1) {
        LOG_INF(logTag, "download route: %s (%u ms to connect, the only reachable candidate)",
                candidates[order[0]].label.c_str(), static_cast<unsigned>(timings[order[0]].connectMs));
        return candidates[order[0]].url;
      }
      if (reachable > 1) {
        const size_t sampled = reachable < kMaxSampledRoutes ? reachable : kMaxSampledRoutes;
        size_t best = SIZE_MAX;
        uint32_t bestBps = 0;
        for (size_t s = 0; s < sampled; ++s) {
          if (cancelFlag != nullptr && *cancelFlag) break;
          const size_t index = order[s];
          const auto probe = HttpDownloader::probeUrl(candidates[index].url, sampleBytes, probeTimeoutMs, cancelFlag);
          // Rate after the first byte, not including it: measured 2026-12-08, a
          // mirror whose first byte took 2.4 s still streamed at 47 KB/s, while
          // counting the wait scored it 9 KB/s and would have handed a 10 MB
          // file to whichever route happened to answer sooner.
          const uint32_t spanMs = probe.elapsedMs > probe.firstByteMs ? probe.elapsedMs - probe.firstByteMs
                                                                    : probe.elapsedMs;
          const uint32_t bps = spanMs != 0
                                   ? static_cast<uint32_t>(static_cast<uint64_t>(probe.bytes) * 1000 / spanMs)
                                   : 0;
          LOG_INF(logTag, "probe %s: %u KB in %u ms (first byte %u ms, %u KB/s after it)",
                  candidates[index].label.c_str(), static_cast<unsigned>(probe.bytes / 1024),
                  static_cast<unsigned>(probe.elapsedMs), static_cast<unsigned>(probe.firstByteMs),
                  static_cast<unsigned>(bps / 1024));
          if (probe.ok && bps > bestBps) {
            best = index;
            bestBps = bps;
          }
        }
        if (best != SIZE_MAX) {
          LOG_INF(logTag, "download route: %s (%u KB/s sampled, %zu reachable, %zu sampled)",
                  candidates[best].label.c_str(), static_cast<unsigned>(bestBps / 1024), reachable, sampled);
          return candidates[best].url;
        }
        // Reachable but not one delivered a measurable sample (timeouts, empty
        // bodies). Keep the best connect rather than declaring the list dead:
        // the transfer that follows may still work, and its failure is then
        // reported as a transfer failure with a route name.
        LOG_ERR(logTag, "no route delivered a sample; using %s (%u ms to connect)",
                candidates[order[0]].label.c_str(), static_cast<unsigned>(timings[order[0]].connectMs));
        return candidates[order[0]].url;
      }
      LOG_ERR(logTag, "no route answered a tcp connect inside %u ms; falling back to transfer sampling",
              static_cast<unsigned>(kRouteProbeBudgetMs));
    }
  } else {
    // The OTA diagnostic hands 8 candidates over; 4 sockets is the budget the Plus
    // port's two httpd instances leave room for. Do not quietly probe half of them.
    LOG_INF(logTag, "%zu candidates exceed the %u-socket probe budget; using transfer sampling",
            candidates.size(), static_cast<unsigned>(kMaxProbedRoutes));
  }

  // ---- 2. today's behaviour, kept as the fallback rather than the design ----
  std::vector<Measurement> measurements;
  measurements.reserve(candidates.size());
  for (const auto& candidate : candidates) {
    // One sample is a TLS handshake plus up to probeTimeoutMs, so a cancel has to end
    // the loop here instead of after every remaining candidate has been sampled
    // (AGENTS networking rule 5: checking only between requests is not a cancel).
    if (cancelFlag != nullptr && *cancelFlag) break;
    const auto probe = HttpDownloader::probeUrl(candidate.url, sampleBytes, probeTimeoutMs, cancelFlag);
    Measurement measurement;
    measurement.ok = probe.ok;
    measurement.bytesPerSecond = probe.bytesPerSecond();
    measurement.firstByteMs = probe.firstByteMs;
    if (!probe.ok) {
      LOG_INF(logTag, "probe %s: failed after %u ms", candidate.label.c_str(), static_cast<unsigned>(probe.elapsedMs));
    } else {
      LOG_INF(logTag, "probe %s: %u KB in %u ms (%u KB/s, first byte %u ms)", candidate.label.c_str(),
              static_cast<unsigned>(probe.bytes / 1024), static_cast<unsigned>(probe.elapsedMs),
              static_cast<unsigned>(measurement.bytesPerSecond / 1024), static_cast<unsigned>(probe.firstByteMs));
    }
    measurements.push_back(measurement);
  }

  const size_t best = bestIndex(measurements);
  if (best == SIZE_MAX) {
    LOG_ERR(logTag, "all download routes failed to probe; falling back to %s", advertised.c_str());
    return advertised;
  }
  // A route that delivered bytes but no measurable throughput is not a winner, it is
  // the least-bad survivor: on the 2026-11-27 bench every candidate to
  // raw.githubusercontent broke mid-transfer (5 KB, then status -1) while the same URL
  // streamed 144 KB/s from the Mac on the same AP. Saying "download route: github
  // (0 KB/s)" would read like a decision; the download that follows is expected to fail
  // and must be reported as a transfer failure, not as a storage one.
  if (measurements[best].bytesPerSecond == 0) {
    LOG_ERR(logTag, "no route measured any throughput; using %s (first byte %u ms, transfer broke)",
            candidates[best].label.c_str(), static_cast<unsigned>(measurements[best].firstByteMs));
  } else {
    LOG_INF(logTag, "download route: %s (%u KB/s)", candidates[best].label.c_str(),
            static_cast<unsigned>(measurements[best].bytesPerSecond / 1024));
  }
  return candidates[best].url;
}

}  // namespace download_probe
