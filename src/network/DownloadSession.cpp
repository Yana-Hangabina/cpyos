#include "DownloadSession.h"

#include <Arduino.h>
#include <HalSystem.h>
#include <Logging.h>
#include <WiFi.h>

#include <cstdio>

#include "SegmentPlan.h"

#if !defined(SIMULATOR)
// Read-only counters. LWIP_STATS is 0 on readpico (precompiled lwIP) and on
// every build until CONFIG_LWIP_STATS is set, and the block below compiles out.
#include <lwip/stats.h>
#endif

namespace netdl {
namespace {

// The ceilings freeink::fetchResumable applies, so a session-backed transfer is
// never more patient than the path it replaces. A route that stops making
// progress gets three tries and is then handed back to the caller's fallback.
constexpr int kMaxAttempts = 20;
constexpr int kMaxStalled = 3;
constexpr int kMaxRedirects = 5;
// A route is abandoned for *not progressing*, not for taking time. The first
// shape of this rule was a 150 s wall clock, and on 2026-12-08 it cut tbap off
// mid-transfer after it had delivered 1.2 MB at 44-66 KB/s, purely because a
// 30 s pause sat inside those 150 s. Two facts decide instead:
//   * no meaningful progress for 90 s, or
//   * after 180 s, an average below 8 KB/s.
// Both are about the route, and both stay bounded: a mirror that trickles is
// still gone in ~3 minutes.
constexpr uint32_t kRouteIdleBudgetMs = 90000;
constexpr uint32_t kRouteRateCheckMs = 180000;
constexpr uint64_t kRouteMinBytesPerSec = 8 * 1024;
constexpr uint64_t kProgressStepBytes = 32 * 1024;
// How long one attempt waits for the next byte once it has seen one. The
// upstream pauses measured on this link are 13-45 s, so 30 s ended attempts in
// the middle of a live stream and each restart re-fetched the proxy's upstream.
constexpr int kBodyDeadlineMs = 45000;
// Less than this in one attempt is not progress worth keeping: counting only
// *zero* progress lets a mirror that yields 1-2 KB per attempt reset the stall
// counter forever.
constexpr uint64_t kMinAttemptBytes = 8 * 1024;
constexpr int kFirstAttemptBodyMs = 15000;
// A failed connect describes the network moment, not the mirror: measured
// 2026-12-08 on e4p, every candidate (including a Cloudflare edge) failed to
// connect for ~50 s while the STA stayed associated. Three spaced tries ride
// out a short outage; kRouteBudgetMs still bounds what one route can cost.
constexpr int kMaxConnectFailures = 3;
constexpr uint32_t kConnectRetryDelayMs = 3000;
// A connect that dies *instantly* is a mirror that is not there; a connect that
// times out is usually the network itself. Measured 2026-12-08: every candidate
// (including a Cloudflare edge) timed out at 7 s for ~60 s while the STA stayed
// associated, and three quick retries per candidate walked the whole ladder into
// the outage. Above this, the connect is treated as a network event and retried
// until the route's idle budget runs out.
constexpr uint32_t kSlowConnectMs = 4000;

bool isRedirect(int status) {
  return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

}  // namespace

std::string deviceUserAgent() {
  char userAgent[80];
  const int length =
      snprintf(userAgent, sizeof(userAgent), "CrossMux-%s-" CROSSPOINT_VERSION, HalSystem::getDeviceModel());
  if (length < 0 || static_cast<size_t>(length) >= sizeof(userAgent)) return {};
  return std::string(userAgent, static_cast<size_t>(length));
}

Session::Session(Request request) : request_(std::move(request)) {}

Session::~Session() { client_.end(); }

void Session::close() {
  client_.end();
  origin_.clear();
}

bool Session::cancelled() const {
  if (request_.cancelFlag != nullptr && *request_.cancelFlag) return true;
  return request_.abort && request_.abort();
}

// Applies the per-request identity. Credentials and caller headers stay with the
// origin the caller started at: SecureHttpClient keeps _authUser across begin(),
// so the explicit clear is what stops a token following a hop to another server
// (the same rule fetchResumable enforces by handing configure() a sameOrigin flag).
void Session::applyIdentity(bool sameOrigin) {
  const std::string userAgent = request_.userAgent.empty() ? deviceUserAgent() : request_.userAgent;
  if (!userAgent.empty()) client_.setUserAgent(userAgent);
  client_.setTimeout(request_.timeoutMs);
  if (request_.insecure) client_.setInsecure();
  // Bulk body: lend wolfSSL one full-record buffer for the whole transfer. Inert
  // on builds where the SDK's retain-input-buffer path is not compiled in, so this
  // is not a throughput claim -- see docs/plans/2026-12-03-download-speed.md §5 for
  // why the record size is not the limit at these speeds.
  client_.setReserveFullRecord(true);
  // Segments are addressed by absolute byte offset, so the body must arrive
  // exactly as stored. A server that gzip-encoded the response would make every
  // offset -- and every sha256 -- wrong, and Range over an encoded body is not
  // defined anyway. Identity is the request, not an assumption.
  client_.addHeader("Accept-Encoding", "identity");
  if (sameOrigin) {
    if (!request_.username.empty() && !request_.password.empty()) {
      client_.setBasicAuth(request_.username, request_.password);
    }
    for (const auto& header : request_.headers) client_.addHeader(header.first, header.second);
  } else {
    client_.clearBasicAuth();
  }
}

Outcome Session::fetch(const std::string& url, uint64_t startOffset, uint64_t lastByte, const Sink& sink,
                       const ProgressFn& progress, uint64_t* total) {
  ++fetches_;
#if !defined(SIMULATOR)
  // Never start DNS/TLS on a dead radio: lwIP asserts in udp_new_ip_type when a
  // pending DNS callback runs without the TCPIP lock, and the connect fails 0 ms
  // later anyway. Same guard HttpDownloader applies.
  if (WiFi.status() != WL_CONNECTED) {
    LOG_ERR("SESS", "no Wi-Fi link; refusing request: %s", url.c_str());
    return Outcome::NoWifi;
  }
#endif
  if (!sink.write) return Outcome::File;
  if (lastByte != kToTheEnd && lastByte < startOffset) return Outcome::File;

  std::string active = url;
  const std::string startOrigin = freeink::fetchOrigin(url);
  redirected_ = false;
  uint64_t have = startOffset;  // absolute byte the sink is filled up to
  uint64_t size = 0;            // whole-resource size once the server says so
  uint64_t responseEnd = 0;     // exclusive end of the interval being delivered
  int stalled = 0;
  int redirects = 0;
  int connectFailures = 0;
  bool invalid = false;
  const uint32_t routeStarted = millis();
  uint32_t lastProgressMs = routeStarted;
  uint64_t lastProgressBytes = have;
#if !defined(SIMULATOR) && defined(LWIP_STATS) && LWIP_STATS
  // Delta since this route started, so the counters answer "did this route lose
  // packets" rather than "how many since boot". link.drop is the driver->lwIP
  // hand-off losing frames (the RX buffer pool), which is the one a bursty
  // sender overruns first.
  const u32_t linkDrop0 = lwip_stats.link.drop;
  const u32_t ipDrop0 = lwip_stats.ip.drop;
  const u32_t tcpDrop0 = lwip_stats.tcp.drop;
  const u32_t tcpMemErr0 = lwip_stats.tcp.memerr;
  const u32_t tcpErr0 = lwip_stats.tcp.err;
  const auto logLwip = [&](const char* what) {
    LOG_INF("SESS", "lwip(%s) since route: link.drop=%u ip.drop=%u tcp.drop=%u tcp.memerr=%u tcp.err=%u", what,
            static_cast<unsigned>(lwip_stats.link.drop - linkDrop0),
            static_cast<unsigned>(lwip_stats.ip.drop - ipDrop0),
            static_cast<unsigned>(lwip_stats.tcp.drop - tcpDrop0),
            static_cast<unsigned>(lwip_stats.tcp.memerr - tcpMemErr0),
            static_cast<unsigned>(lwip_stats.tcp.err - tcpErr0));
  };
#else
  const auto logLwip = [](const char*) {};
#endif
  bool networkDown = false;
  const auto retryConnect = [&](int& failures, const std::string& target, const uint32_t connectMs) {
    if (connectMs >= kSlowConnectMs) {
      // Timeout: the peer never answered, which on this link is the network, not
      // the mirror. Wait while the route is still inside its idle budget; every
      // candidate would fail identically, so walking the ladder only multiplies
      // the wait and then reports "download failed" for an outage.
      if (millis() - lastProgressMs >= kRouteIdleBudgetMs) {
        networkDown = true;
        LOG_ERR("SESS", "network still down after %u ms; giving up on this route: %s",
                static_cast<unsigned>(millis() - lastProgressMs), target.c_str());
        return false;
      }
      LOG_ERR("SESS", "connect timed out (%u ms), network looks down; retrying in %u ms: %s",
              static_cast<unsigned>(connectMs), static_cast<unsigned>(kConnectRetryDelayMs), target.c_str());
      vTaskDelay(pdMS_TO_TICKS(kConnectRetryDelayMs));
      return !cancelled();
    }
    if (++failures >= kMaxConnectFailures) {
      LOG_ERR("SESS", "connect failed %d times in a row; giving up on this route: %s", failures, target.c_str());
      return false;
    }
    LOG_ERR("SESS", "connect failed, retrying in %u ms: %s", static_cast<unsigned>(kConnectRetryDelayMs),
            target.c_str());
    vTaskDelay(pdMS_TO_TICKS(kConnectRetryDelayMs));
    return true;
  };

  for (int attempt = 0; attempt < kMaxAttempts && stalled < kMaxStalled && !invalid; ++attempt) {
    if (cancelled()) return Outcome::Aborted;
    const uint32_t nowMs = millis();
    if (have >= lastProgressBytes + kProgressStepBytes) {
      lastProgressBytes = have;
      lastProgressMs = nowMs;
    } else if (nowMs - lastProgressMs >= kRouteIdleBudgetMs) {
      LOG_ERR("SESS", "route idle %u ms: %llu of %llu bytes: %s", static_cast<unsigned>(nowMs - lastProgressMs),
              static_cast<unsigned long long>(have), static_cast<unsigned long long>(responseEnd), active.c_str());
      break;
    }
    if (nowMs - routeStarted >= kRouteRateCheckMs) {
      const uint64_t elapsed = nowMs - routeStarted;
      if (have - startOffset < kRouteMinBytesPerSec * elapsed / 1000) {
        LOG_ERR("SESS", "route too slow: %llu of %llu bytes in %u ms: %s",
                static_cast<unsigned long long>(have), static_cast<unsigned long long>(responseEnd),
                static_cast<unsigned>(elapsed), active.c_str());
        break;
      }
    }
    if (!client_.begin(active)) {
      lastStatus_ = 0;
      LOG_ERR("SESS", "malformed url: %s", active.c_str());
      return Outcome::Transport;
    }
    const bool sameOrigin = freeink::fetchOrigin(active) == startOrigin;
    applyIdentity(sameOrigin);
    // The first attempt uses a shorter body deadline than the rest: the
    // self-owned R2 dev URL measured 0-2 KB in 13-15 s from e4p (2026-12-04)
    // while the same object streams to a Mac at 138-474 KB/s, and a stalled
    // mirror is the same shape. Fifteen seconds of no new bytes clears the
    // first pause a merely slow mirror takes (measured 13.4 s on gh-proxy.org
    // 2026-12-07) without holding the mirror ladder hostage. The short budget
    // is for the BODY of a first attempt (a route that tricks or stops must
    // fail over quickly), never for the handshake: TLS on this link takes
    // 2.5-11 s, and shortening the handshake made every route fail with "TLS
    // connect failed" at exactly the budget (measured 2026-12-04 on e4p).
    if (attempt == 0) {
      client_.setTimeout(12000);
      const uint32_t firstStarted = millis();
      if (!client_.connect([this] { return cancelled(); })) {
        lastStatus_ = 0;
        if (cancelled()) return Outcome::Aborted;
        if (!retryConnect(connectFailures, active, millis() - firstStarted)) {
          return networkDown ? Outcome::NoWifi : Outcome::Transport;
        }
        --attempt;  // a failed connect is not a transfer attempt
        continue;
      }
      client_.setTimeout(request_.timeoutMs > kFirstAttemptBodyMs ? kFirstAttemptBodyMs : request_.timeoutMs);
    } else {
      // Later attempts were created with the request timeout (30 s), which is a
      // connect/handshake budget. The body is allowed to wait out a 13-45 s
      // upstream pause on the same connection instead of paying another
      // handshake and another upstream fetch.
      client_.setTimeout(request_.timeoutMs > kBodyDeadlineMs ? request_.timeoutMs : kBodyDeadlineMs);
    }
    const bool bounded = lastByte != kToTheEnd;
    const bool resuming = have > 0;
    if (resuming || bounded) {
      std::string range = "bytes=" + std::to_string(have) + "-";
      if (bounded) range += std::to_string(lastByte);
      client_.addHeader("Range", range);
    }

    const std::string targetOrigin = freeink::fetchOrigin(active);
    const bool leavingOrigin = !origin_.empty() && origin_ != targetOrigin;
    if (leavingOrigin) client_.end();
    // connect() before the request so the reuse decision is measured rather than
    // guessed: a matching keep-alive socket returns in microseconds, a new one
    // pays DNS + TCP + TLS. Connecting here also keeps the request headers out of
    // the heap while the handshake needs its working set (the SDK's own advice).
    const uint32_t connectStarted = millis();
    const bool connected = client_.connect([this] { return cancelled(); });
    connectMs_ = millis() - connectStarted;
    if (!connected) {
      lastStatus_ = 0;
      if (cancelled()) return Outcome::Aborted;
      LOG_ERR("SESS", "connect failed after %u ms: %s", static_cast<unsigned>(connectMs_), active.c_str());
      origin_.clear();
      if (!retryConnect(connectFailures, active, connectMs_)) {
        return networkDown ? Outcome::NoWifi : Outcome::Transport;
      }
      --attempt;
      continue;
    }
    connectFailures = 0;
    if (connectMs_ > kReuseInferMaxMs) ++handshakes_;
    origin_ = targetOrigin;
    ++attempts_;
    const uint64_t attemptStart = have;

    bool firstChunk = true;
    const auto beginResponse = [&]() {
      const int status = client_.getStatus();
      if (status == 206) {
        const std::string contentRange = client_.getHeader("content-range");
        uint64_t first = 0, last = 0, whole = 0;
        const Answer answer = classifyResponse(status, attemptStart, contentRange.data(), contentRange.size(),
                                               client_.hasContentLength(),
                                               client_.hasContentLength() ? client_.getContentLength() : 0);
        if (answer != Answer::Partial || !parseContentRange(contentRange.data(), contentRange.size(), first, last, whole)) {
          LOG_ERR("SESS", "unusable 206: %s", contentRange.c_str());
          return false;
        }
        if (bounded && last > lastByte) {
          // It honoured Range but not the interval: the extra bytes would land
          // outside this segment and corrupt the neighbour's.
          LOG_ERR("SESS", "206 interval %llu past the asked %llu", static_cast<unsigned long long>(last),
                  static_cast<unsigned long long>(lastByte));
          return false;
        }
        responseEnd = last + 1;
        size = whole;
        return true;
      }
      if (status != 200) return false;
      if (resuming || bounded) rangeIgnored_ = true;
      if (resuming) {
        // The body restarts at byte 0. A sink that cannot forget what it already
        // holds cannot be resumed at all, and writing a whole file into a segment
        // is never right.
        if (!sink.reset || !sink.reset()) {
          LOG_ERR("SESS", "range ignored and the sink cannot reset");
          return false;
        }
        have = 0;
        responseEnd = 0;
      }
      size = client_.hasContentLength() ? client_.getContentLength() : 0;
      responseEnd = size;
      return true;
    };

    const int status = client_.GET(
        [&](const uint8_t* data, size_t len) {
          const int inner = client_.getStatus();
          if (inner < 200 || inner >= 300) return true;  // error or redirect body: drain, never deliver
          if (firstChunk) {
            firstChunk = false;
            if (!beginResponse()) {
              invalid = true;
              return false;
            }
          }
          if (len > UINT64_MAX - have || have > UINT64_MAX - len) {
            invalid = true;
            return false;
          }
          if (responseEnd != 0 && (have > responseEnd || len > responseEnd - have)) {
            invalid = true;  // more body than the headers promised
            return false;
          }
          if (!sink.write(data, len)) return false;
          have += len;
          bytes_ += len;
          if (progress) progress(have, size);
          return true;
        },
        [this] { return cancelled(); });

    if (status >= 0) lastStatus_ = status;

    if (cancelled()) {
      client_.end();
      origin_.clear();
      return Outcome::Aborted;
    }
    if (client_.aborted()) return Outcome::Aborted;
    if (invalid) break;

    if (isRedirect(status)) {
      const std::string location = client_.getHeader("location");
      std::string next;
      if (redirects >= kMaxRedirects || location.empty() ||
          !freeink::SecureHttpClient::resolveUrl(active, location, next)) {
        LOG_ERR("SESS", "unusable redirect (%d) from %s", status, active.c_str());
        return Outcome::Http;
      }
      const bool downgrades = next.rfind("http://", 0) == 0 && active.rfind("https://", 0) == 0;
      if (downgrades && !request_.downgradeRedirectsToHttp) {
        LOG_ERR("SESS", "refusing an https->http redirect from %s", active.c_str());
        return Outcome::Http;
      }
      ++redirects;
      if (freeink::fetchOrigin(next) != startOrigin) redirected_ = true;
      active = next;
      if (freeink::fetchOrigin(active) != origin_) {
        client_.end();
        origin_.clear();
      }
      ++redirects;
      --attempt;  // a hop is not a transfer attempt
      continue;
    }

    if (status == 401 || status == 403) {
      LOG_ERR("SESS", "unauthorized (%d): %s", status, active.c_str());
      return Outcome::Unauthorized;
    }
    if (status < 200 || status >= 300) {
      LOG_ERR("SESS", "request failed: status %d: %s", status, active.c_str());
      return Outcome::Http;
    }
    // An empty body never reaches the write callback, but its headers still have
    // to be validated: a Range that was ignored has to reset the sink.
    if (firstChunk && !beginResponse()) {
      invalid = true;
      break;
    }
    if (client_.responseComplete() && (responseEnd == 0 || have >= responseEnd)) {
      // The interval asked for is the interval delivered. For an open-ended
      // request responseEnd is the whole resource, so this is the same test.
      if (total) *total = size;
      return Outcome::Ok;
    }
    if (client_.callbackAborted()) {
      LOG_ERR("SESS", "sink refused the body at %llu of %llu", static_cast<unsigned long long>(have),
              static_cast<unsigned long long>(responseEnd));
      return Outcome::File;
    }
    const uint64_t moved = have - attemptStart;
    stalled = moved >= kMinAttemptBytes ? 0 : stalled + 1;
    LOG_DBG("SESS", "attempt %d: %llu of %llu bytes (%llu this attempt, %d stalled, %u ms)", attempt,
            static_cast<unsigned long long>(have), static_cast<unsigned long long>(responseEnd),
            static_cast<unsigned long long>(moved), stalled, static_cast<unsigned>(millis() - routeStarted));
    logLwip("attempt end");
  }

  client_.end();
  origin_.clear();
  if (invalid) {
    LOG_ERR("SESS", "body did not match the response headers: %s", active.c_str());
    return Outcome::File;
  }
  LOG_ERR("SESS", "incomplete: %llu of %llu bytes after %u attempts", static_cast<unsigned long long>(have),
          static_cast<unsigned long long>(responseEnd), attempts_);
  return Outcome::Transport;
}

}  // namespace netdl
