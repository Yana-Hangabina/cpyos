#include "JjwxcHttpTransport.h"

#include <Logging.h>

#include <cstring>

namespace {

constexpr const char* kTag = "JJWXC";
constexpr int kTimeoutMs = 45000;
// Eight: the three fixed API headers, or the WAP set (User-Agent, Accept,
// Accept-Language, Cookie, Referer, Content-Type). Sized above what either path
// sends today, because the loop below drops what does not fit -- and a silently
// dropped Cookie header looks exactly like an expired session.
constexpr size_t kMaxHeaders = 8;

struct HeaderBridge {
  jjwxc::HeaderSink sink;
  void* ctx;
};

}  // namespace

bool JjwxcHttpTransport::networkReady() { return WeReadHttpClient::networkReady(); }

int JjwxcHttpTransport::request(const char* method, const char* url, const jjwxc::RequestHeader* headers,
                                size_t headerCount, const char* body, size_t bodyLen, jjwxc::BodySink onBody,
                                void* bodyCtx, jjwxc::HeaderSink onHeader, void* headerCtx) {
  if (!url || !url[0]) return jjwxc::kTransportNetwork;
  if (!WeReadHttpClient::networkReady()) return jjwxc::kTransportNoNetwork;

  WeReadHttpClient::Header mapped[kMaxHeaders];
  size_t mappedCount = 0;
  size_t usable = 0;
  for (size_t i = 0; i < headerCount; ++i) {
    if (!headers[i].name || !headers[i].value) continue;
    ++usable;
    if (mappedCount < kMaxHeaders) mapped[mappedCount++] = {headers[i].name, headers[i].value};
  }
  if (mappedCount < usable) {
    // Never silent: whichever header got dropped is unknowable from the response.
    LOG_ERR(kTag, "dropping %u request header(s), kMaxHeaders=%u", static_cast<unsigned>(usable - mappedCount),
            static_cast<unsigned>(kMaxHeaders));
  }

  WeReadHttpClient::RequestOptions options;
  options.method = method ? method : "GET";
  options.body = reinterpret_cast<const uint8_t*>(body);
  options.bodySize = body ? bodyLen : 0;
  options.headers = mapped;
  options.headerCount = mappedCount;
  options.timeoutMs = kTimeoutMs;
  options.readBuffer = ioBuffer_;
  options.readBufferSize = sizeof(ioBuffer_);

  // Body bridge: WeReadHttpClient hands over std::function, JjwxcApi uses a
  // plain function pointer + context so the library stays free of <functional>.
  bool aborted = false;
  size_t delivered = 0;
  const auto onData = [onBody, bodyCtx, &aborted, &delivered](const uint8_t* data, size_t len) {
    delivered += len;
    if (!onBody) return true;
    const bool keepGoing = onBody(bodyCtx, data, len);
    if (!keepGoing) aborted = true;
    return keepGoing;
  };

  HeaderBridge bridge{onHeader, headerCtx};
  const auto onHdr = [&bridge](const char* name, const char* value) {
    if (!bridge.sink || !name || !value) return;
    bridge.sink(bridge.ctx, name, strlen(name), value, strlen(value));
  };

  // One retry over a fresh connection, for a failure mode measured on the device:
  //
  //   [135039] wolfSSL TLS reused: host=m.jjwxc.net
  //   [135104] [ERR] wolfSSL status read failed
  //   [135108] [ERR] request failed status=-1 url=.../my/fav?p=1
  //   ...user retries by hand...
  //   [143597] wolfSSL TLS new: host=m.jjwxc.net
  //   [146332] shelf page 1: 30 books
  //
  // The session had been idle 67 seconds, the server had closed it, and `connected()`
  // still said yes -- so the write went into a dead socket and the status-line read
  // failed. Surfacing that as "网络错误" makes a keep-alive timeout look like a broken
  // network and costs the user a manual retry.
  //
  // Guarded three ways. Only when nothing has been delivered to the body sink, because a
  // retry replays the whole response: after a partial body the caller would see the first
  // chunk twice, which in a chapter download means duplicated prose in the book. Only for
  // GET, because a POST is not idempotent -- the one POST this app makes that matters is
  // the login, and silently repeating it would spend a second attempt against a
  // risk-controlled account for a request the server may well have already processed. And
  // only once.
  //
  // A reused session is not the only transient worth retrying. The device can sit idle for
  // hours with the radio off (one captured log has two hours of nothing but heap
  // heartbeats), and the first request after Wi-Fi re-associates is a prime candidate to
  // time out -- on a connection that is NEW, so gating the retry on reuse would skip
  // exactly the case the user hits when they walk up to the device and tap download. The
  // cost is that a genuinely dead network now takes two timeouts to report instead of one,
  // which is the right trade: a progress bar that eventually moves beats a fast error the
  // user has to retry by hand.
  const bool retryable = method != nullptr && strcmp(method, "GET") == 0;
  const uint32_t reusedBefore = session_.reusedRequests();
  int status = 0;
  auto result = WeReadHttpClient::request(session_, url, options, onData, onHdr, status);

  if (retryable && result == WeReadHttpClient::Result::NetworkError && delivered == 0) {
    const bool wasReused = session_.reusedRequests() != reusedBefore;
    LOG_INF(kTag, "GET failed with nothing delivered (%s session); reconnecting once: %.70s",
            wasReused ? "reused" : "fresh", url);
    session_.reset();
    status = 0;
    result = WeReadHttpClient::request(session_, url, options, onData, onHdr, status);
  }

  switch (result) {
    case WeReadHttpClient::Result::Ok:
      return status;
    case WeReadHttpClient::Result::Aborted:
      return aborted ? jjwxc::kTransportAborted : jjwxc::kTransportNetwork;
    case WeReadHttpClient::Result::NetworkError:
    default:
      LOG_ERR(kTag, "request failed status=%d url=%.60s", status, url);
      return jjwxc::kTransportNetwork;
  }
}
