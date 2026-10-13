#pragma once

#include <JjwxcTransport.h>
#include <WeReadHttpClient.h>

#include <cstddef>
#include <cstdint>

// Adapts jjwxc::Transport onto CrossMux's existing HTTP stack.
//
// WeReadHttpClient is deliberately reused rather than duplicated: it already
// implements the subset of HTTP/1.1 the firmware needs over wolfSSL, does
// connection reuse per Session (one TLS handshake for a batch of requests), and
// exposes both a body callback and a header callback -- the latter is what lets
// JjwxcApi see the `accesskey`/`keystring` envelope headers. Reusing it costs
// zero extra Flash, which matters because the readpico build has only ~495 KB
// of headroom.
class JjwxcHttpTransport final : public jjwxc::Transport {
 public:
  bool networkReady() override;

  int request(const char* method, const char* url, const jjwxc::RequestHeader* headers, size_t headerCount,
              const char* body, size_t bodyLen, jjwxc::BodySink onBody, void* bodyCtx, jjwxc::HeaderSink onHeader,
              void* headerCtx) override;

  // Called before a burst of requests so the Session can be reused, and before
  // any long local write (SD I/O while holding a TLS session fragments the heap).
  void resetSession() { session_.reset(); }
  uint32_t reusedRequests() const { return session_.reusedRequests(); }

 private:
  static constexpr size_t kIoBufferSize = 4096;

  WeReadHttpClient::Session session_;
  uint8_t ioBuffer_[kIoBufferSize] = {};
};
