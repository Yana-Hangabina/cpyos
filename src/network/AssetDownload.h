#pragma once

#include <cstdint>
#include <string>

#include "network/HttpDownloader.h"

namespace netdl {

// One asset fetch, with the policy the font packs proved on hardware
// (2026-12-08: 10.4 MB at 87 KB/s over one connection, zero reconnects).
//
// This exists because the same measurement applies to every GitHub-hosted asset
// this firmware fetches -- font files, dictionary packs, plugin bundles, OTA
// data packs -- and each call site used to re-implement (or skip) the parts that
// matter: the mirror ladder, a route picked by delivered bytes rather than by
// connect time, one TLS session for the run, and Range resume across candidates.
struct AssetRequest {
  const char* logTag = "ASSET";
  uint64_t expectedSize = 0;  // 0 = unknown; skips the resume-complete shortcut
  HttpDownloader::ProgressCallback progress;
  const bool* cancelFlag = nullptr;
  int timeoutMs = 30000;
  // For the callers that fetch from an OPDS/Calibre server rather than GitHub:
  // the ladder collapses to a single "direct" candidate for those URLs, and the
  // session still gives them the resume, the caller-owned partial and the same
  // timeout policy as the packs.
  std::string username;
  std::string password;
  std::vector<HttpDownloader::Header> headers;
};

struct AssetResult {
  HttpDownloader::DownloadError outcome = HttpDownloader::HTTP_ERROR;
  std::string label;  // the candidate that carried (or last tried) the bytes
  std::string url;    // its URL, so an owner of a remembered route can record it
  uint32_t handshakes = 0;
};

// Downloads `advertised` into `destPath` as a caller-owned file (the caller
// verifies and publishes). A partial already on the card is continued with a
// Range request, and a network-level failure keeps it, so a dropped link costs
// waiting time instead of bytes.
AssetResult downloadAsset(const std::string& advertised, const std::string& destPath,
                          const AssetRequest& request);

}  // namespace netdl