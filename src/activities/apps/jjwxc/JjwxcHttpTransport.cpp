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
  const auto onData = [onBody, bodyCtx, &aborted](const uint8_t* data, size_t len) {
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

  int status = 0;
  const auto result = WeReadHttpClient::request(session_, url, options, onData, onHdr, status);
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
