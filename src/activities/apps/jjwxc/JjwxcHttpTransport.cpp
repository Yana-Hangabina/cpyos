#include "JjwxcHttpTransport.h"

#include <Logging.h>

#include <cstring>

namespace {

constexpr const char* kTag = "JJWXC";
constexpr int kTimeoutMs = 45000;
// Six is enough for the three fixed API headers plus Cookie/Content-Type room.
constexpr size_t kMaxHeaders = 6;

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
  for (size_t i = 0; i < headerCount && mappedCount < kMaxHeaders; ++i) {
    if (!headers[i].name || !headers[i].value) continue;
    mapped[mappedCount++] = {headers[i].name, headers[i].value};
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
