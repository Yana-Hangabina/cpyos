#include "HttpDownloader.h"

#include <Arduino.h>
#include <WiFi.h>
#include <HalMemory.h>
#include <HalSystem.h>
#include <Logging.h>
#include <ResumableFetch.h>

#include <functional>
#include <string>

#include "DownloadSession.h"
#include "SegmentedDownload.h"
#include "WifiPowerSaveGuard.h"

extern "C" void wolfSSL_Arduino_Serial_Print(const char* const msg) { LOG_DBG("WOLFSSL", "%s", msg); }

namespace {
// Per-socket-op timeout. Some OPDS download endpoints are slow to send headers
// (>15s) and chunked catalogs stall mid-body, so 15s killed them. 60s gives
// slow servers room.
constexpr int HTTP_TIMEOUT_MS = 60000;

// Written after every request and read by the UI right after a failure, so a
// failed feed can name its cause. One fetch runs at a time, so no locking.
int g_lastStatus = 0;
// Whether the last answer came from another origin than the request started at
// (credentials are withheld across such a hop).
bool g_lastRedirected = false;

// All HTTP(S) fetches go through wolfSSL (the firmware's only TLS stack: it
// speaks TLS 1.3 and reads large bodies reliably). Plain-http URLs still use a
// WiFiClient here, so this is safe for non-TLS targets too. A body cut short
// mid-transfer resumes with a Range request (see ResumableFetch.h).
HttpDownloader::DownloadError runGetSecure(const std::string& url, const std::string& username,
                                           const std::string& password,
                                           const std::vector<HttpDownloader::Header>& headers,
                                           const freeink::FetchSink& sink, const bool* cancelFlag = nullptr,
                                           size_t* bytesOut = nullptr, const bool downgradeRedirectsToHttp = false,
                                           const int timeoutMs = HTTP_TIMEOUT_MS,
                                           const HttpDownloader::FirstByteWatch* watch = nullptr) {
  char userAgent[80];
  const int length =
      snprintf(userAgent, sizeof(userAgent), "CrossMux-%s-" CROSSPOINT_VERSION, HalSystem::getDeviceModel());
  if (length < 0 || static_cast<size_t>(length) >= sizeof(userAgent)) return HttpDownloader::HTTP_ERROR;
  WifiPowerSaveGuard psGuard;
  // Never start DNS/TLS on a dead radio: lwIP asserts udp_new_ip_type when
  // SNTP's pending DNS callback runs without the TCPIP lock, and a connect
  // attempted with the driver down fails 0 ms later anyway. One guard here
  // covers every HttpDownloader caller (OTA, OPDS, plugins, catalog, fonts).
#if !defined(SIMULATOR)
  if (WiFi.status() != WL_CONNECTED) {
    LOG_ERR("HTTP", "no Wi-Fi link; refusing request: %s", url.c_str());
    return HttpDownloader::NO_WIFI;
  }
#endif
  freeink::FetchOptions options;
  options.redirectToHttp = downgradeRedirectsToHttp;
  bool answeredBySameOrigin = true;
  const freeink::FetchResult result = freeink::fetchResumable(
      url, options,
      [&](freeink::SecureHttpClient& http, const bool sameOrigin) {
        answeredBySameOrigin = sameOrigin;
        http.setTimeout(timeoutMs);
        http.setInsecure();
        // setUserAgent replaces SecureHttpClient's built-in UA; addHeader would
        // append a second User-Agent header, which strict servers reject (aiohttp
        // answers 400 "Duplicate 'User-Agent' header found").
        http.setUserAgent(userAgent);
        // Credentials and caller headers stay with the starting origin; a
        // redirect elsewhere (or to plain http) gets neither.
        if (sameOrigin) {
          if (!username.empty() && !password.empty()) http.setBasicAuth(username, password);
          for (const auto& h : headers) http.addHeader(h.first, h.second);
        }
        LOG_DBG("HTTP", "wolfSSL GET: %s (heap %u, max block %u)", url.c_str(), (unsigned)ESP.getFreeHeap(),
                (unsigned)ESP.getMaxAllocHeap());
      },
      sink, [cancelFlag, watch] {
        if (cancelFlag != nullptr && *cancelFlag) return true;
        return watch != nullptr && watch->expired();
      });
  if (bytesOut) *bytesOut = result.bytes;
  // FetchResult::status is -1 when no response arrived (bad URL, DNS, connect, TLS).
  g_lastStatus = result.status < 0 ? 0 : result.status;
  g_lastRedirected = !answeredBySameOrigin;

  if (result.aborted) return HttpDownloader::ABORTED;
  if (result.stopped) return HttpDownloader::FILE_ERROR;
  if (result.status == 401 || result.status == 403) {
    LOG_ERR("HTTP", "wolfSSL request unauthorized: status %d: %s", result.status, url.c_str());
    return HttpDownloader::UNAUTHORIZED;
  }
  if (result.status < 200 || result.status >= 300) {
    LOG_ERR("HTTP", "wolfSSL request failed: status %d: %s", result.status, url.c_str());
    return HttpDownloader::HTTP_ERROR;
  }
  if (!result.complete) {
    LOG_ERR("HTTP", "wolfSSL incomplete: got %zu of %zu bytes", result.bytes, result.total);
    return HttpDownloader::HTTP_ERROR;
  }
  return HttpDownloader::OK;
}

// The tail every download shares: delete a partial, refuse an empty body, and rename
// into place only a whole one. Both the connection-per-fetch path and the
// session-owned path run through here, because the rules that produced the 0.8.2
// "<name>.part.part" report must not exist in two copies.
HttpDownloader::DownloadError finishFileTransfer(const std::string& partPath, const std::string& destPath,
                                                 bool ownsStaging, HttpDownloader::DownloadError result,
                                                 size_t downloaded) {
  if (result != HttpDownloader::OK) {
    if (!ownsStaging) {
      // CallerOwned: the file is the caller's scratch, and keeping it is what
      // lets the next attempt continue with a Range instead of starting over.
      // Measured 2026-12-08: the network dropped at 9,899,685 of 10,418,152
      // bytes, this deletion erased it, and every later candidate restarted at
      // zero into the same dead network.
      LOG_INF("HTTP", "keeping the caller's partial: %s (%zu bytes)", partPath.c_str(), downloaded);
      return result;
    }
    if (!Storage.remove(partPath.c_str())) {
      // A scratch file that will not delete keeps a partial body on the card, and
      // every later attempt to the same path then fails the same way. Say so with
      // the path: this is the state that made the 0.8.2 pack downloads look like
      // a dead card reader.
      LOG_ERR("HTTP", "could not remove %s after a failed download (%zu bytes received)", partPath.c_str(),
              downloaded);
    }
    return result;
  }
  if (downloaded == 0) {
    LOG_ERR("HTTP", "no data received for %s", destPath.c_str());
    Storage.remove(partPath.c_str());
    return HttpDownloader::HTTP_ERROR;
  }
  if (ownsStaging && !Storage.replaceFile(partPath.c_str(), destPath.c_str())) {
    LOG_ERR("HTTP", "Failed to move download into place: %s -> %s", partPath.c_str(), destPath.c_str());
    Storage.remove(partPath.c_str());
    return HttpDownloader::FILE_ERROR;
  }
  LOG_DBG("HTTP", "Downloaded %zu bytes", downloaded);
  return HttpDownloader::OK;
}

}  // namespace

// The one owner of the engine-result -> DownloadError table. A call site that runs
// netdl::downloadSegmented() directly holds the same Outcome as a call site that goes
// through downloadToFile(), and two copies of this mapping is how one path ends up
// reporting a dead route as a storage error. Transport and HTTP failures collapse the
// same way runGetSecure collapses them, so a caller cannot tell the two paths apart.
HttpDownloader::DownloadError HttpDownloader::fromOutcome(const netdl::Outcome outcome) {
  switch (outcome) {
    case netdl::Outcome::Ok: return HttpDownloader::OK;
    case netdl::Outcome::Http: return HttpDownloader::HTTP_ERROR;
    case netdl::Outcome::File: return HttpDownloader::FILE_ERROR;
    case netdl::Outcome::Aborted: return HttpDownloader::ABORTED;
    case netdl::Outcome::Unauthorized: return HttpDownloader::UNAUTHORIZED;
    case netdl::Outcome::NoWifi: return HttpDownloader::NO_WIFI;
    case netdl::Outcome::Transport: return HttpDownloader::HTTP_ERROR;
  }
  return HttpDownloader::HTTP_ERROR;
}

int HttpDownloader::lastStatus() { return g_lastStatus; }

bool HttpDownloader::lastAnswerRedirected() { return g_lastRedirected; }

bool HttpDownloader::hasMemoryForTls() {
  const auto available = HalMemory::getDefaultHeap();
  if (available.freeBytes >= MIN_TLS_FREE_HEAP && available.largestBlockBytes >= MIN_TLS_MAX_ALLOC) return true;

  const auto internal = HalMemory::getInternalHeap();
  const auto psram = HalMemory::getPsramHeap();
  LOG_ERR("HTTP",
          "TLS preflight rejected: default free=%zu largest=%zu, internal free=%zu largest=%zu, "
          "PSRAM free=%zu largest=%zu",
          available.freeBytes, available.largestBlockBytes, internal.freeBytes, internal.largestBlockBytes,
          psram.freeBytes, psram.largestBlockBytes);
  return false;
}

bool HttpDownloader::fetchUrl(const std::string& url, Stream& outContent, const std::string& username,
                              const std::string& password, const std::vector<Header>& headers, const int timeoutMs) {
  return fetchUrl(
      url, [&outContent](const uint8_t* data, size_t len) { return outContent.write(data, len) == len; }, username,
      password, headers, timeoutMs);
}

bool HttpDownloader::fetchUrl(const std::string& url, const DataCallback& onData, const std::string& username,
                              const std::string& password, const std::vector<Header>& headers, const int timeoutMs,
                              const bool* cancelFlag, DownloadError* error) {
  LOG_DBG("HTTP", "Fetching: %s", url.c_str());
  freeink::FetchSink sink;
  sink.write = onData;
  const DownloadError result = runGetSecure(url, username, password, headers, sink, cancelFlag, nullptr, false,
                                            timeoutMs > 0 ? timeoutMs : HTTP_TIMEOUT_MS);
  if (error != nullptr) *error = result;
  return result == OK;
}

HttpDownloader::ProbeResult HttpDownloader::probeUrl(const std::string& url, const size_t maxBytes,
                                                     const int timeoutMs, const bool* cancelFlag) {
  ProbeResult result;
  const uint32_t started = millis();
  freeink::FetchSink sink;
  sink.write = [&result, started, maxBytes](const uint8_t* data, const size_t len) {
    if (result.firstByteMs == 0) result.firstByteMs = millis() - started;
    result.bytes += len;
    // Stop as soon as we have a representative sample. fetchResumable marks the
    // transfer stopped (not failed), so this does not trigger a Range resume.
    return result.bytes < maxBytes;
  };
  LOG_DBG("HTTP", "Probing: %s", url.c_str());
  runGetSecure(url, "", "", {}, sink, cancelFlag, nullptr, false, timeoutMs);
  result.elapsedMs = millis() - started;
  // A sample the caller cancelled is not a measurement: it says only that the user
  // pressed a button. Reporting it as ok would hand the comparator a partial body's
  // bytes-per-second and let a cancelled probe decide the route.
  result.ok = result.bytes > 0 && !(cancelFlag != nullptr && *cancelFlag);
  return result;
}

HttpDownloader::DownloadError HttpDownloader::downloadToFile(const std::string& url, const std::string& destPath,
                                                             ProgressCallback progress, const bool* cancelFlag,
                                                             const std::string& username, const std::string& password,
                                                             const std::vector<Header>& headers,
                                                             bool downgradeRedirectsToHttp, const int timeoutMs,
                                                             const Staging staging, netdl::Session* session,
                                                             uint64_t resumeFrom) {
  LOG_DBG("HTTP", "Downloading: %s -> %s", url.c_str(), destPath.c_str());

  // Staging::InPlace keeps the partial out of the real name: a failed or
  // cancelled download never replaces an existing copy. CallerOwned means the
  // caller picked this path as its own scratch file and will verify it before
  // publishing -- staging it again here is what produced `<name>.part.part`.
  const bool ownsStaging = staging == Staging::InPlace;
  const std::string partPath = ownsStaging ? destPath + ".part" : destPath;

  if (session != nullptr) {
    // The caller owns the connection, so the request identity is the session's:
    // credentials and headers set on a single call would not survive the next
    // transfer anyway, and sending them only sometimes is worse than not at all.
    // Say so, because a call site that grows used to passing them here will
    // otherwise wonder why the server answered 401.
    if (!username.empty() || !password.empty() || !headers.empty() || downgradeRedirectsToHttp) {
      LOG_ERR("HTTP", "session transfer ignores per-call credentials/headers; set them on the session: %s",
              url.c_str());
    }
    session->adoptCancel(cancelFlag, timeoutMs);
    uint64_t written = 0;
    // Resume only where the caller owns the file: the in-place staging name is
    // ours and a partial there means a previous, unrelated attempt.
    const uint64_t resume = ownsStaging ? 0 : resumeFrom;
    const netdl::Outcome outcome =
        netdl::fetchToFile(*session, url, partPath, 0, std::move(progress), &written, resume);
    g_lastStatus = session->lastStatus();
    g_lastRedirected = session->lastAnswerRedirected();
    return finishFileTransfer(partPath, destPath, ownsStaging, HttpDownloader::fromOutcome(outcome), written);
  }

  if (resumeFrom != 0) {
    LOG_ERR("HTTP", "resumeFrom ignored without a session: %s", destPath.c_str());
  }
  Storage.remove(partPath.c_str());
  HalFile file;
  if (!Storage.openFileForWrite("HTTP", partPath.c_str(), file)) {
    LOG_ERR("HTTP", "cannot open %s for writing", partPath.c_str());
    return FILE_ERROR;
  }

  // 20 s covers a slow-but-healthy handshake (measured worst successful 11.1 s) plus
  // the first record; a route that has sent nothing by then is failed fast so the
  // caller can move on instead of paying a body deadline per zero-progress attempt.
  FirstByteWatch watch{};
  watch.startedMs = millis();
  watch.budgetMs = 20000;
  freeink::FetchSink sink;
  // Per-second visibility into the body loop. A 6 KB/s transfer cannot be
  // attributed from the outside: "the peer sends one 2 KB record per RTT", "the
  // card takes 300 ms per 2 KB" and "the worker is not scheduled" all produce the
  // same total, and the log otherwise says nothing until the file is done.
  // waitSum is the time between one chunk landing and the next arriving, minus the
  // write that followed it, i.e. time spent waiting on the peer.
  struct BodyStats {
    uint32_t startMs = 0;
    size_t totalBytes = 0, totalChunks = 0;
    size_t windowBytes = 0;
    uint32_t windowStart = 0;
    uint32_t chunksInWindow = 0, maxChunk = 0;
    uint32_t writeMsSum = 0, waitMsSum = 0, waitMsMax = 0;
    uint32_t lastArrival = 0, lastWriteMs = 0;
    bool haveLast = false;
    void begin(const uint32_t now) {
      if (startMs == 0) startMs = now;
      windowStart = now;
    }
  } stats;
  stats.begin(millis());
  sink.write = [&file, &stats, &watch](const uint8_t* data, size_t len) {
    const uint32_t now = millis();
    if (stats.haveLast) {
      const uint32_t gap = now - stats.lastArrival;
      const uint32_t wait = gap > stats.lastWriteMs ? gap - stats.lastWriteMs : 0;
      stats.waitMsSum += wait;
      if (wait > stats.waitMsMax) stats.waitMsMax = wait;
    }
    const uint32_t writeStarted = millis();
    const bool ok = file.write(data, len) == len;
    const uint32_t writeMs = millis() - writeStarted;
    stats.lastWriteMs = writeMs;
    stats.writeMsSum += writeMs;
    stats.haveLast = true;
    stats.lastArrival = millis();
    if (ok) watch.bytesSeen += len;
    stats.totalBytes += len;
    stats.totalChunks++;
    stats.windowBytes += len;
    stats.chunksInWindow++;
    if (len > stats.maxChunk) stats.maxChunk = len;
    const uint32_t windowMs = now - stats.windowStart;
    if (windowMs >= 2000) {
      const uint32_t kbps = static_cast<uint32_t>(stats.windowBytes / 1024 * 1000 / windowMs);
      LOG_INF("DLSTAT", "%u KB in %u ms (%u KB/s): chunks=%u max=%u writeSum=%u waitSum=%u waitMax=%u",
              static_cast<unsigned>(stats.windowBytes / 1024), static_cast<unsigned>(windowMs),
              static_cast<unsigned>(kbps), static_cast<unsigned>(stats.chunksInWindow),
              static_cast<unsigned>(stats.maxChunk), static_cast<unsigned>(stats.writeMsSum),
              static_cast<unsigned>(stats.waitMsSum), static_cast<unsigned>(stats.waitMsMax));
      stats.windowStart = now;
      stats.windowBytes = 0;
      stats.chunksInWindow = 0;
      stats.writeMsSum = 0;
      stats.waitMsSum = 0;
      stats.waitMsMax = 0;
    }
    return ok;
  };
  // Reopening for write truncates: the server restarted the body from byte 0.
  sink.rewind = [&file, &partPath] {
    file.close();
    return Storage.openFileForWrite("HTTP", partPath.c_str(), file);
  };
  sink.progress = progress;

  size_t downloaded = 0;
  DownloadError result =
      runGetSecure(url, username, password, headers, sink, cancelFlag, &downloaded, downgradeRedirectsToHttp,
                   timeoutMs > 0 ? timeoutMs : HTTP_TIMEOUT_MS, &watch);
  if (result == ABORTED && !(cancelFlag != nullptr && *cancelFlag) && watch.expired()) {
    LOG_ERR("HTTP", "no first byte within %u ms: %s", static_cast<unsigned>(watch.budgetMs), url.c_str());
    result = TIMEOUT;
  }
  // Close before any remove() on the same path; DESTRUCTOR_CLOSES_FILE would
  // otherwise close only after the remove. A failed rewind leaves no open handle.
  if (file.isOpen()) file.close();
  const uint32_t bodyMs = millis() - stats.startMs;
  LOG_INF("HTTP", "body done: %u B in %u ms (%u KB/s), chunks=%u max=%u writeSum=%u waitSum=%u waitMax=%u",
          static_cast<unsigned>(stats.totalBytes), static_cast<unsigned>(bodyMs),
          static_cast<unsigned>(bodyMs ? stats.totalBytes / 1024 * 1000 / bodyMs : 0),
          static_cast<unsigned>(stats.totalChunks), static_cast<unsigned>(stats.maxChunk),
          static_cast<unsigned>(stats.writeMsSum), static_cast<unsigned>(stats.waitMsSum),
          static_cast<unsigned>(stats.waitMsMax));
  return finishFileTransfer(partPath, destPath, ownsStaging, result, downloaded);
}
