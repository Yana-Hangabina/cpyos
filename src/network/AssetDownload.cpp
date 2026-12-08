#include "network/AssetDownload.h"

// clang-format off
// HalStorage.h pulls the Arduino/SdFat chain; keep it above Logging.h for the
// same macro-ordering reason network/DownloadProbe.cpp documents.
#include <HalStorage.h>
#include <Logging.h>
// clang-format on

#include <algorithm>
#include <cstring>

#include "network/CrossMuxEndpoints.h"
#include "network/DownloadProbe.h"
#include "network/DownloadRoutes.h"
#include "network/DownloadSession.h"
#include "network/RouteMemory.h"

namespace netdl {
namespace {

// Below this a probe costs more than the file it is choosing a route for; the
// font-extras downloader uses the same gate for the same reason.
constexpr uint64_t kProbeMinBytes = 512 * 1024;

uint64_t sizeOnCard(const std::string& path) {
  HalFile file;
  if (!Storage.openFileForRead("ASSET", path.c_str(), file)) return 0;
  const uint64_t size = file.size();
  file.close();
  return size;
}

}  // namespace

AssetResult downloadAsset(const std::string& advertised, const std::string& destPath,
                          const AssetRequest& request) {
  AssetResult result;
  const char* tag = request.logTag != nullptr ? request.logTag : "ASSET";
  const char* const* mirrors = CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS;
  const size_t mirrorCount = CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT;

  char remembered[route_memory::kMaxRouteBytes + 1] = {};
  route_memory::route(remembered, sizeof(remembered));
  bool rememberedAttempted = false;

  // Six slots: three mirrors, then R2, then direct GitHub, then the advertised
  // form. Three, not one, because the 2026-12-07 failure was a ladder whose only
  // ordinary fallback could not carry the file while the second-best mirror was
  // never a candidate.
  auto candidates = download_routes::buildGithubShortlist(advertised, remembered, mirrors, mirrorCount, 6,
                                                          request.timeoutMs);
  if (candidates.empty()) candidates.push_back({"direct", advertised, request.timeoutMs});

  if (request.expectedSize >= kProbeMinBytes && candidates.size() > 1) {
    // R2 is excluded from the ranking (it answers a connect while delivering
    // nothing from this device) and appended as the last resort before direct.
    std::vector<download_routes::Candidate> probeList;
    std::vector<download_routes::Candidate> r2Entries;
    for (const auto& candidate : candidates) {
      (candidate.label == "r2" ? r2Entries : probeList).push_back(candidate);
    }
    if (probeList.size() > 1) {
      const std::string chosen =
          download_probe::selectUrl(probeList, advertised, 32768, 6000, tag, request.cancelFlag);
      for (size_t i = 0; i < probeList.size(); ++i) {
        if (probeList[i].url != chosen || probeList[i].label == "github") continue;
        std::rotate(probeList.begin(), probeList.begin() + static_cast<ptrdiff_t>(i),
                    probeList.begin() + static_cast<ptrdiff_t>(i) + 1);
        break;
      }
    }
    probeList.insert(probeList.end(), r2Entries.begin(), r2Entries.end());
    candidates = std::move(probeList);
  }

  Request runRequest;
  runRequest.userAgent = deviceUserAgent();
  runRequest.timeoutMs = request.timeoutMs;
  runRequest.cancelFlag = request.cancelFlag;
  runRequest.username = request.username;
  runRequest.password = request.password;
  runRequest.headers = request.headers;
  Session session(std::move(runRequest));

  for (const auto& candidate : candidates) {
    if (request.cancelFlag != nullptr && *request.cancelFlag) {
      result.outcome = HttpDownloader::ABORTED;
      return result;
    }
    const std::string candidateRoute =
        download_routes::mirrorPrefixForUrl(candidate.url, mirrors, mirrorCount);
    // Route memory describes the GitHub mirror ladder only. An OPDS/Calibre
    // fetch is a single direct candidate whose prefix is empty, and recording it
    // as "direct won" would point the next *font* download at raw GitHub.
    const bool githubHosted =
        download_routes::isGithubHosted(download_routes::stripMirrorPrefix(candidate.url, mirrors, mirrorCount));
    const bool sameAsRemembered =
        remembered[0] != '\0' &&
        (candidateRoute == remembered ||
         (candidateRoute.empty() && download_routes::isGithubHosted(
                                        download_routes::stripMirrorPrefix(candidate.url, mirrors, mirrorCount)) &&
          std::strcmp(remembered, route_memory::kDirectRoute) == 0));
    if (sameAsRemembered) rememberedAttempted = true;

    // Resume what this run (or a previous one) already has. The engine ignores
    // the offset when the file's size does not match, so this is safe even when
    // the caller hands over a stranger.
    const uint64_t have = sizeOnCard(destPath);
    if (request.expectedSize != 0 && have >= request.expectedSize) {
      LOG_INF(tag, "%s already holds %llu bytes; nothing to fetch", destPath.c_str(),
              static_cast<unsigned long long>(have));
      result.outcome = HttpDownloader::OK;
      result.label = candidate.label;
      result.url = candidate.url;
      return result;
    }
    if (have != 0) {
      LOG_INF(tag, "resuming %s at %llu bytes via %s", destPath.c_str(), static_cast<unsigned long long>(have),
              candidate.label.c_str());
    }
    LOG_INF(tag, "download %s [%s]: %s", destPath.c_str(), candidate.label.c_str(), candidate.url.c_str());
    const HttpDownloader::DownloadError outcome =
        HttpDownloader::downloadToFile(candidate.url, destPath, request.progress, request.cancelFlag, "", "", {},
                                       false, candidate.timeoutMs, HttpDownloader::Staging::CallerOwned, &session,
                                       have);
    result.label = candidate.label;
    result.url = candidate.url;
    if (outcome == HttpDownloader::OK) {
      // R2 has no prefix in the mirror list, so recording it would say "direct
      // GitHub won" -- the one token that puts the origin ahead of every mirror.
      if (candidate.label != "r2" && githubHosted) {
        route_memory::noteSuccess(candidateRoute.c_str());
      }
      result.outcome = HttpDownloader::OK;
      result.handshakes = session.handshakes();
      session.close();
      return result;
    }
    result.handshakes = session.handshakes();
    if (outcome == HttpDownloader::ABORTED) {
      result.outcome = HttpDownloader::ABORTED;
      session.close();
      return result;
    }
    if (outcome == HttpDownloader::NO_WIFI) {
      // Every host timed out; the rest of the ladder would only re-wait. The
      // partial stays on the card for a Range resume on the next attempt.
      LOG_ERR(tag, "network went away mid-download; stopping the route ladder at %s", candidate.label.c_str());
      result.outcome = HttpDownloader::NO_WIFI;
      session.close();
      return result;
    }
    LOG_ERR(tag, "candidate %s failed (%d); keeping the partial and trying the next route", candidate.label.c_str(),
            static_cast<int>(outcome));
    session.close();
  }

  if (rememberedAttempted) route_memory::noteFailure();
  result.outcome = HttpDownloader::HTTP_ERROR;
  return result;
}

}  // namespace netdl