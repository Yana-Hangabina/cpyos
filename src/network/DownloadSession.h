#pragma once

// A caller-owned TLS/TCP connection for a run of downloads.
//
// The problem this solves is measured, not theoretical: a TLS handshake on these
// devices costs 4-11 s, and installing three font packs used to pay three of them
// because every fetch built its own SecureHttpClient (src/network/HttpDownloader.cpp
// -> freeink::fetchResumable, which constructs a client per attempt). A session is
// the missing holder: one client, kept across a run of transfers, so N packs cost
// one handshake.
//
// It does not replace HttpDownloader and it does not touch the SDK. The reuse rules
// stay SecureHttpClient's own -- a socket is only kept when the body provably
// completed (SecureHttpClient.h: "Reuse only a provably clean connection") -- so a
// session never hands a half-read socket to the next request.
//
// Policy lives in SegmentPlan.h and is host-tested; everything here is the thin
// socket half.

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <ResumableFetch.h>  // freeink::SecureHttpClient (header-only)

namespace netdl {

// Mirrors HttpDownloader::DownloadError so a caller can pass the result straight
// back through an API that already speaks that enum.
enum class Outcome : uint8_t {
  Ok = 0,
  Http,        // non-2xx that is not an auth answer
  File,        // the sink refused the body (SD write, or a rewind it could not do)
  Aborted,     // the caller's cancel flag
  Unauthorized,  // 401/403 on the same origin as the request
  NoWifi,      // no station link: refused before TLS, as HttpDownloader does
  Transport,   // DNS/TCP/TLS/bad URL, or a body that never completed
};

inline const char* outcomeName(Outcome outcome) {
  switch (outcome) {
    case Outcome::Ok: return "ok";
    case Outcome::Http: return "http";
    case Outcome::File: return "file";
    case Outcome::Aborted: return "aborted";
    case Outcome::Unauthorized: return "unauthorized";
    case Outcome::NoWifi: return "no-wifi";
    case Outcome::Transport: return "transport";
  }
  return "unknown";
}

// Everything a request needs that is not its URL. One Request can drive many
// sessions (a segment per connection) or many transfers (one session per pack).
struct Request {
  std::string userAgent;  // empty keeps SecureHttpClient's built-in UA
  std::string username;   // basic auth; only sent while still same-origin
  std::string password;
  std::vector<std::pair<std::string, std::string>> headers;
  int timeoutMs = 30000;  // per read attempt, refreshed by every chunk
  bool insecure = true;   // the firmware has no CA bundle wired up
  // Follow https -> http redirects. Off by default: it silently drops transport
  // security, so a caller opts in only for content it verifies another way.
  bool downgradeRedirectsToHttp = false;
  // Polled during DNS/TCP/TLS and between body chunks. Not owned.
  const bool* cancelFlag = nullptr;
  // A second, per-instance cancel, checked exactly like cancelFlag. A parallel
  // run needs it: each segment is cancellable on its own (because one segment
  // going bad must not stop the others, and because a caller may want to drop one
  // leg), and std::atomic<bool> cannot be handed out as a `const bool*`.
  std::function<bool()> abort;
};

// Receives one body. `write` gets the bytes in order; `reset` is called when the
// server restarted the body from byte 0 -- which is what an origin that ignores
// Range does to a resume request -- and must leave the sink empty or return false.
// A sink with no reset cannot survive that answer, so it is reported as File.
struct Sink {
  std::function<bool(const uint8_t* data, size_t len)> write;
  std::function<bool()> reset;
};

using ProgressFn = std::function<void(uint64_t done, uint64_t total)>;

// Sentinel for fetch()'s `lastByte`: ask for everything from startOffset on.
constexpr uint64_t kToTheEnd = UINT64_MAX;

// One connection, reused across a run of transfers to the same origin.
class Session {
 public:
  explicit Session(Request request);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  // Fetches `url`, asking the server for the interval [startOffset, lastByte]
  // (`kToTheEnd` leaves the interval open, which is what a sequential download
  // wants). A non-zero startOffset sends a Range request; a server that answers
  // it with a 200 resets the sink and restarts, and the session remembers that
  // the origin will not honour Range.
  // Returns once the asked-for interval is whole (Ok) or the transfer is given up
  // on. `total` receives the whole-resource size when the server reported one.
  Outcome fetch(const std::string& url, uint64_t startOffset, uint64_t lastByte, const Sink& sink,
                const ProgressFn& progress, uint64_t* total = nullptr);

  // Drops the held socket. Called when the caller abandons an origin (a route
  // that failed, or the end of an install run) so nothing is left half-open.
  void close();

  // Adopts a call site's cancel flag and per-read timeout for the rest of this
  // session's transfers. HttpDownloader::downloadToFile() uses it so an existing
  // caller keeps the semantics it already passes when it starts passing a session,
  // instead of silently transferring on the flag the session was built with.
  // Passing nullptr / 0 leaves the current value alone.
  void adoptCancel(const bool* cancelFlag, int timeoutMs) {
    if (cancelFlag != nullptr) request_.cancelFlag = cancelFlag;
    if (timeoutMs > 0) request_.timeoutMs = timeoutMs;
  }

  // Counters for the device log, which is the only place the saving this class
  // exists for can be seen. handshakes() is inferred from the time connect()
  // took: a reused connection returns in microseconds because
  // SecureHttpClient::connectionMatches() short-circuits before any DNS, TCP or
  // TLS work, while a real handshake measures hundreds of milliseconds to
  // seconds. The threshold below is far between the two, and connectMs() keeps
  // the raw number so a field report can check the inference rather than trust it.
  static constexpr uint32_t kReuseInferMaxMs = 50;
  uint32_t handshakes() const { return handshakes_; }
  uint32_t fetches() const { return fetches_; }
  uint32_t attempts() const { return attempts_; }
  uint32_t lastConnectMs() const { return connectMs_; }
  uint64_t bytes() const { return bytes_; }
  int lastStatus() const { return lastStatus_; }
  // True when the last answer came from a different origin than the URL asked for,
  // after a redirect. Credentials are withheld from such a hop, so a 401 there is
  // not a wrong password -- the same fact HttpDownloader exposes for its own path.
  bool lastAnswerRedirected() const { return redirected_; }
  // True once an answer proved this origin will not honour Range. Segmented
  // download uses it to fall back without re-deciding on its own.
  bool rangeIgnored() const { return rangeIgnored_; }
  const std::string& origin() const { return origin_; }

 private:
  bool cancelled() const;
  void applyIdentity(bool sameOrigin);

  Request request_;
  freeink::SecureHttpClient client_;
  std::string origin_;
  uint32_t handshakes_ = 0;
  uint32_t fetches_ = 0;
  uint32_t attempts_ = 0;
  uint32_t connectMs_ = 0;
  uint64_t bytes_ = 0;
  int lastStatus_ = 0;
  bool rangeIgnored_ = false;
  bool redirected_ = false;
};

// Builds the User-Agent the firmware has always sent. Kept here so a session and
// a hand-rolled fetch cannot drift apart.
std::string deviceUserAgent();

}  // namespace netdl
