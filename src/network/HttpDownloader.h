#pragma once
#include <HalStorage.h>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// Forward-declared: fetchUrl() takes a Stream& by reference. On-device this name
// arrives transitively via the SdFat/Arduino chain in <HalStorage.h>; declaring
// it here keeps the header self-sufficient (the host build's SdFat shim doesn't
// pull Arduino's Stream in transitively).
class Stream;

namespace netdl {
class Session;
// Declared, not included: `Outcome` is defined in src/network/DownloadSession.h, which
// pulls <ResumableFetch.h> (the whole wolfSSL/WiFiClient surface) and would reach every
// file that includes this header, including ones that pin HalStorage.h before
// Logging.h to keep that chain's macros from colliding. A scoped enum with a fixed
// underlying type is legal to declare without its enumerators; the definition lives in
// HttpDownloader.cpp, which includes DownloadSession.h. If DownloadSession.h ever changes
// the underlying type, this declaration stops matching and the compiler says so here.
enum class Outcome : uint8_t;
}  // namespace netdl

/**
 * HTTP client utility for fetching content and downloading files.
 */
class HttpDownloader {
 public:
  using ProgressCallback = std::function<void(size_t downloaded, size_t total)>;
  // Called with each body chunk as it arrives; return false to abort. Lets a
  // streaming parser consume the response without buffering the whole body.
  using DataCallback = std::function<bool(const uint8_t* data, size_t len)>;
  enum DownloadError {
    OK = 0,
    HTTP_ERROR,
    FILE_ERROR,
    ABORTED,
    UNAUTHORIZED,  // 401/403: callers holding a refreshable credential can retry
    NO_WIFI,       // no station link: refused before TLS (see the lwIP assert)
    TIMEOUT,       // the peer accepted the request and then sent no body byte inside
                   // the first-byte budget: a mirror that connects and stalls
  };

  // A route can complete TCP and TLS and then send nothing, which the connect-time
  // route probe cannot see (measured on e4p 2026-12-04: github.tbap.top answered a
  // TCP connect in 82 ms and then delivered zero bytes). Without this, one silent
  // mirror costs the body deadline per attempt -- ~30 s, and fetchResumable retries
  // a zero-progress attempt up to three times -- before the caller reaches the next
  // candidate. The watch turns "no first byte" into a fast, named failure.
  struct FirstByteWatch {
    uint32_t startedMs = 0;
    uint32_t budgetMs = 0;
    size_t bytesSeen = 0;
    bool expired() const {
      return budgetMs != 0 && bytesSeen == 0 &&
             static_cast<uint32_t>(millis()) - startedMs >= budgetMs;
    }
  };

  // Pre-flight floor for the ordinary allocator used by TLS (including
  // registered PSRAM). This is a heuristic, not a reservation or OOM guarantee.
  static constexpr uint32_t MIN_TLS_FREE_HEAP = 40000;
  static constexpr uint32_t MIN_TLS_MAX_ALLOC = 20000;
  static bool hasMemoryForTls();

  // HTTP status of the last request, or 0 when it never got a response (DNS,
  // connect, TLS, timeout). fetchUrl() says only success or failure; this lets a
  // caller tell a dead server from a catalog that wants a password.
  // Not thread-safe by design: one fetch runs at a time.
  static int lastStatus();

  // True when the last answer came from a different origin (scheme, host or
  // port) than the URL asked for, after a redirect. Credentials are withheld
  // from such a hop, so a 401 there is not a wrong password.
  static bool lastAnswerRedirected();

  // Measures how fast a URL delivers the first `maxBytes`. Used to pick an OTA
  // mirror: the body is aborted as soon as the sample is complete, so the
  // probe costs a few dozen KB rather than the whole file.
  // `cancelFlag` is polled exactly as fetchUrl() polls it -- during DNS/TCP/TLS and on
  // every chunk -- because a sampling loop that ignores Cancel is not cancellable
  // (AGENTS networking rule 5). When it fires the sample is reported as not-ok: a
  // half-read body says nothing about the route's speed, and pretending otherwise would
  // let a cancelled probe hand its partial timing to the comparator as a measurement.
  // Defaulted so no existing caller changes.
  struct ProbeResult {
    bool ok = false;
    size_t bytes = 0;
    uint32_t elapsedMs = 0;
    uint32_t firstByteMs = 0;
    uint32_t bytesPerSecond() const {
      return elapsedMs == 0 ? 0 : static_cast<uint32_t>((static_cast<uint64_t>(bytes) * 1000) / elapsedMs);
    }
  };
  static ProbeResult probeUrl(const std::string& url, size_t maxBytes = 32768, int timeoutMs = 8000,
                              const bool* cancelFlag = nullptr);

  // Maps one engine transfer's result onto the enum every caller already switches on,
  // so a call site that runs netdl::downloadSegmented() directly (font packs) and one
  // that goes through downloadToFile() over a session cannot drift into two different
  // vocabularies for the same failure. This is the only owner of that mapping.
  static DownloadError fromOutcome(netdl::Outcome outcome);

  using Header = std::pair<std::string, std::string>;

  /**
   * Fetch text content from a URL with optional credentials. `headers` are
   * added to the request, as for downloadToFile().
   */
  static bool fetchUrl(const std::string& url, Stream& stream, const std::string& username = "",
                       const std::string& password = "", const std::vector<Header>& headers = {},
                       int timeoutMs = 0);

  /**
   * Stream the response body to onData as it arrives, without buffering it.
   * `cancelFlag` is polled during DNS/TCP/TLS and every body chunk, so a
   * caller that shows a Cancel affordance can honour it before the connect
   * timeout expires.
   */
  static bool fetchUrl(const std::string& url, const DataCallback& onData, const std::string& username = "",
                       const std::string& password = "", const std::vector<Header>& headers = {},
                       int timeoutMs = 0, const bool* cancelFlag = nullptr, DownloadError* error = nullptr);

  /**
   * Download a file to the SD card with optional credentials. `headers` are
   * added to the request (e.g. a Bearer Authorization), alongside any Basic
   * auth derived from username/password.
   *
   * `staging` says who owns atomicity:
   *   - Staging::InPlace (default) writes the body to `<destPath>.part` and
   *     renames it into place once the transfer is whole, so a caller that names
   *     its real destination can never observe a partial file.
   *   - Staging::CallerOwned writes exactly to `destPath`. Use it when the
   *     caller already downloaded into its own temp name and intends to verify
   *     before publishing. Passing a temp path with the default staging stages
   *     the file twice: the inner rename becomes a second, avoidable FAT
   *     failure, and its error is indistinguishable from a real storage
   *     problem at the far end (0.8.2 font packs: "无法写入存储卡" after a full
   *     download, with a `<name>.part.part` left on the card).
   */
  enum class Staging : uint8_t { InPlace, CallerOwned };

  // `session` makes this transfer run over a connection the caller already owns
  // (src/network/DownloadSession.h), so a run of same-origin files pays one TLS
  // handshake instead of one per file. Null keeps today's behaviour exactly: a
  // fresh client per fetch through freeink::fetchResumable.
  //
  // With a session, the request identity -- user agent, credentials, headers,
  // timeout, cancel flag -- is the session's, because that is what makes the
  // connection reusable; `username`, `password` and `headers` below are then not
  // applied and the session's own cancel flag and timeout are adopted from here so
  // an existing call site keeps its semantics when it starts passing a session.
  // `resumeFrom` continues what is already at destPath (CallerOwned only, and
  // only over a session): the request becomes a Range and the new bytes are
  // appended. Use it when a caller keeps its scratch file across route attempts,
  // so a network blip costs a reconnect instead of the whole body. Ignored by
  // the connection-per-fetch path, which always stages from zero.
  static DownloadError downloadToFile(const std::string& url, const std::string& destPath,
                                      ProgressCallback progress = nullptr, const bool* cancelFlag = nullptr,
                                      const std::string& username = "", const std::string& password = "",
                                      const std::vector<Header>& headers = {}, bool downgradeRedirectsToHttp = false,
                                      int timeoutMs = 0, Staging staging = Staging::InPlace,
                                      netdl::Session* session = nullptr, uint64_t resumeFrom = 0);
};
