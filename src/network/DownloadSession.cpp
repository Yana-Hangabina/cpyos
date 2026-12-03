#include "DownloadSession.h"

#include <Arduino.h>
#include <HalSystem.h>
#include <Logging.h>
#include <WiFi.h>

#include <cstdio>

#include "SegmentPlan.h"

namespace netdl {
namespace {

// The ceilings freeink::fetchResumable applies, so a session-backed transfer is
// never more patient than the path it replaces. A route that stops making
// progress gets three tries and is then handed back to the caller's fallback.
constexpr int kMaxAttempts = 20;
constexpr int kMaxStalled = 3;
constexpr int kMaxRedirects = 5;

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
  bool invalid = false;

  for (int attempt = 0; attempt < kMaxAttempts && stalled < kMaxStalled && !invalid; ++attempt) {
    if (cancelled()) return Outcome::Aborted;
    if (!client_.begin(active)) {
      lastStatus_ = 0;
      LOG_ERR("SESS", "malformed url: %s", active.c_str());
      return Outcome::Transport;
    }
    const bool sameOrigin = freeink::fetchOrigin(active) == startOrigin;
    applyIdentity(sameOrigin);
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
      return Outcome::Transport;
    }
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
    stalled = have > attemptStart ? 0 : stalled + 1;
    LOG_DBG("SESS", "attempt %d: %llu of %llu bytes (%d stalled)", attempt,
            static_cast<unsigned long long>(have), static_cast<unsigned long long>(responseEnd), stalled);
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
