#include "OtaUpdater.h"

// clang-format off
// HttpDownloader.h pulls Arduino/SdFat, whose macros collide with lwip's
// ip4_addr.h unless seen first. Pin this order; clang-format would otherwise sort
// the local header last and break the build.
#include "AssetDownload.h"
#include "HttpDownloader.h"
#include <Arduino.h>
#include <HalStorage.h>
#include <HalSystem.h>
#include <Logging.h>
#include <Memory.h>
#include <StackSafety.h>
#include <ReleaseJsonParser.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_wifi.h>
#include <mbedtls/sha256.h>
// clang-format on

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "CrossMuxEndpoints.h"
#include "DownloadProbe.h"
#include "DownloadRoutes.h"
#include "FirmwareBoardTag.h"
#include "FirmwareFlasher.h"
// The write policy (alignment, limit bound, partition bound, the 12 reserved factory
// bytes) is shared with the Plus pack channel; see the header for why it is one owner.
#include "PartitionPackPlan.h"

namespace {
constexpr std::string_view nightlyTagPrefix = "nightly-";
constexpr size_t nightlyShaLength = 7;

constexpr bool isSameNightlyBuild(const std::string_view currentVersion, const std::string_view latestTag) {
  if (!latestTag.starts_with(nightlyTagPrefix) || latestTag.size() != nightlyTagPrefix.size() + nightlyShaLength) {
    return false;
  }

  const std::string_view latestSha = latestTag.substr(nightlyTagPrefix.size());
  const bool validSha = std::all_of(latestSha.begin(), latestSha.end(), [](const char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
  });
  if (!validSha) return false;

  const size_t separator = currentVersion.rfind('+');
  return separator != std::string_view::npos && currentVersion.substr(separator + 1) == latestSha;
}

static_assert(isSameNightlyBuild("1.5.2-rc+5064d90", "nightly-5064d90"));
static_assert(isSameNightlyBuild("1.5.2-cn-rc+5064d90", "nightly-5064d90"));
static_assert(!isSameNightlyBuild("1.5.2-rc+5064d90", "nightly-1234567"));
static_assert(!isSameNightlyBuild("1.5.2", "nightly-5064d90"));
static_assert(!isSameNightlyBuild("1.5.2-rc+5064d90", "nightly"));

// The language-selected content profile supplies the OTA host and release asset variant.
// The web proxy re-exposes it as a minimal
// GitHub-release-shaped JSON whose single asset is always named "firmware.bin"
// — that's the literal ReleaseJsonParser matches on.
//
// Going through the web instead of api.github.com directly avoids the
// unauthenticated 60 req/hr/IP rate limit and the unstable mainland-China
// path to api.github.com.
constexpr size_t releaseUrlCapacity = 192;
static_assert(releaseUrlCapacity < 256);

#ifdef CPYOS_OTA_MANIFEST_URL
// Shared with FontExtras: the manifest route is preferred, then the canonical
// GitHub asset, then one ordinary mirror. The full list is only used by the
// OTAPROBE diagnostic.
std::string selectFastestDownloadUrl(const std::string& advertised, const int probeTimeoutMs = 6000,
                                     const std::string& preferredMirror = {},
                                     const bool includeAllMirrors = false) {
  const auto candidates = download_routes::buildGithubShortlist(
      advertised, preferredMirror, CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS,
      CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT, includeAllMirrors ? 8 : 3, probeTimeoutMs,
      includeAllMirrors);
  // The measuring loop is shared with the font packs (download_probe). It used
  // to live here, which is why font downloads never measured anything and just
  // walked the list in order -- the slowest route that answered won.
  return download_probe::selectUrl(candidates, advertised, 32768, probeTimeoutMs, "OTA");
}

// Which mirror (if any) served the release manifest. The firmware and pack
// blobs should be fetched through the same route: it is known to work on this
// network, while another mirror may be blocked.
std::string mirrorPrefixForUrl(const std::string& url) {
  return download_routes::mirrorPrefixForUrl(url, CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS,
                                             CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT);
}
#endif

// ---------------------------------------------------------------------------
// Data-pack update support
// ---------------------------------------------------------------------------
// Packs are written through the partition API from a file on SD. The file is
// downloaded and hashed completely before the first erase, so a network failure
// never leaves a half-written language pack; a power loss during the write does,
// and the pack loader rejects it (English fallback) until the user retries.
constexpr uint32_t kPackEraseBlockBytes = 16 * 1024;
constexpr size_t kPackIoBytes = 4096;
constexpr size_t kPackManifestBytes = 4096;

const esp_partition_t* dataPartition() {
  return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
}

std::string siblingAssetUrl(const std::string& url, const char* asset) {
  const size_t slash = url.rfind('/');
  if (slash == std::string::npos || asset == nullptr || asset[0] == '\0') return {};
  return url.substr(0, slash + 1) + asset;
}

int hexNibble(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool parseSha256(const char* text, uint8_t out[32]) {
  if (text == nullptr || std::strlen(text) != 64) return false;
  for (size_t i = 0; i < 32; ++i) {
    const int hi = hexNibble(text[i * 2]);
    const int lo = hexNibble(text[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

OtaUpdater::OtaUpdaterError validateOtaDescriptor(const ReleaseJsonParser& parser, const std::string& tag,
                                                  uint8_t shaOut[32]) {
  if (parser.descriptorInvalid()) {
    LOG_ERR("OTA", "Release descriptor is malformed");
    return OtaUpdater::JSON_PARSE_ERROR;
  }
  if (!parser.foundDescriptor()) {
    LOG_ERR("OTA", "Release manifest has no release descriptor");
    return OtaUpdater::JSON_PARSE_ERROR;
  }
  if (parser.getDescriptorSchemaVersion() != 1) {
    LOG_ERR("OTA", "Unsupported release descriptor schemaVersion %u",
            static_cast<unsigned>(parser.getDescriptorSchemaVersion()));
    return OtaUpdater::JSON_PARSE_ERROR;
  }
  if (std::strcmp(parser.getDescriptorProduct(), "cpyos") != 0) {
    LOG_ERR("OTA", "Release descriptor product mismatch: %s", parser.getDescriptorProduct());
    return OtaUpdater::JSON_PARSE_ERROR;
  }
  const char* boardName = board_tag::boardName();
  const size_t boardLen = board_tag::boardNameLen();
  const std::string_view board(boardName, boardLen);
  const char* expectedBoard = nullptr;
  uint32_t expectedChip = 0;
  if (board == "readpico") {
    expectedBoard = "readpico";
    expectedChip = 9;  // ESP32-S3
  } else if (board == "metalio_eink4") {
    expectedBoard = "plus";
    expectedChip = 32;  // ESP32-S31
  }
  if (expectedBoard == nullptr) {
    LOG_ERR("OTA", "Release descriptor cannot identify board %.*s", static_cast<int>(boardLen), boardName);
    return OtaUpdater::WRONG_DEVICE_ERROR;
  }
  if (std::strcmp(parser.getDescriptorBoardId(), expectedBoard) != 0) {
    LOG_ERR("OTA", "Release descriptor board %s does not match %s", parser.getDescriptorBoardId(), expectedBoard);
    return OtaUpdater::WRONG_DEVICE_ERROR;
  }
  if (parser.getDescriptorChipId() != expectedChip) {
    LOG_ERR("OTA", "Release descriptor chipId %u does not match %u",
            static_cast<unsigned>(parser.getDescriptorChipId()), static_cast<unsigned>(expectedChip));
    return OtaUpdater::WRONG_DEVICE_ERROR;
  }
  if (std::strcmp(parser.getDescriptorArtifactKind(), "ota-app") != 0) {
    LOG_ERR("OTA", "Release descriptor artifactKind %s is not installable over OTA",
            parser.getDescriptorArtifactKind());
    return OtaUpdater::WRONG_DEVICE_ERROR;
  }
  if (std::strcmp(parser.getDescriptorAppVersion(), tag.c_str()) != 0) {
    LOG_ERR("OTA", "Release descriptor appVersion %s does not match tag %s", parser.getDescriptorAppVersion(),
            tag.c_str());
    return OtaUpdater::JSON_PARSE_ERROR;
  }
  if (parser.getDescriptorSize() == 0 || parser.getDescriptorSize() != parser.getFirmwareSize()) {
    LOG_ERR("OTA", "Release descriptor size %u does not match firmware asset %u",
            static_cast<unsigned>(parser.getDescriptorSize()), static_cast<unsigned>(parser.getFirmwareSize()));
    return OtaUpdater::JSON_PARSE_ERROR;
  }
  if (!parseSha256(parser.getDescriptorSha256(), shaOut)) {
    LOG_ERR("OTA", "Release descriptor sha256 is not a valid digest");
    return OtaUpdater::JSON_PARSE_ERROR;
  }
  return OtaUpdater::OK;
}

bool validPackAssetName(const char* name) {
  if (name == nullptr || name[0] == '\0') return false;
  for (const char* p = name; *p != '\0'; ++p) {
    const char c = *p;
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
          c == '_' || c == '-')) {
      return false;
    }
  }
  return true;
}

bool hashPartition(const esp_partition_t* partition, const uint32_t offset, const uint32_t size, uint8_t out[32]) {
  if (partition == nullptr || out == nullptr || offset > partition->size || size > partition->size - offset) {
    return false;
  }
  auto buffer = makeUniqueNoThrow<uint8_t[]>(kPackIoBytes);
  if (!buffer) return false;
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  bool ok = true;
  for (uint32_t at = 0; at < size; at += kPackIoBytes) {
    const uint32_t want = std::min<uint32_t>(kPackIoBytes, size - at);
    if (esp_partition_read(partition, offset + at, buffer.get(), want) != ESP_OK) {
      ok = false;
      break;
    }
    mbedtls_sha256_update(&sha, buffer.get(), want);
  }
  if (ok) mbedtls_sha256_finish(&sha, out);
  mbedtls_sha256_free(&sha);
  return ok;
}

bool hashFile(const char* path, const uint32_t expectedSize, uint8_t out[32]) {
  HalFile file;
  if (!Storage.openFileForRead("OTA", path, file) || !file) return false;
  if (file.fileSize() != expectedSize) {
    file.close();
    return false;
  }
  auto buffer = makeUniqueNoThrow<uint8_t[]>(kPackIoBytes);
  if (!buffer) {
    file.close();
    return false;
  }
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  bool ok = true;
  uint32_t remaining = expectedSize;
  while (remaining > 0) {
    const uint32_t want = std::min<uint32_t>(kPackIoBytes, remaining);
    const int got = file.read(buffer.get(), want);
    if (got <= 0 || static_cast<uint32_t>(got) != want) {
      ok = false;
      break;
    }
    mbedtls_sha256_update(&sha, buffer.get(), want);
    remaining -= want;
  }
  if (ok) mbedtls_sha256_finish(&sha, out);
  mbedtls_sha256_free(&sha);
  file.close();
  return ok;
}

// The four refusals (alignment, limit, partition, the reserved hole) live in
// src/network/PartitionPackPlan.h, which the Plus pack channel calls as well: two copies of
// "how far may I erase" is how one port ends up writing the 12 factory bytes. This wrapper
// adds only what is specific to this writer -- a null partition is not a policy question.
bool packRangeValid(const esp_partition_t* partition, const uint32_t offset, const uint32_t size, const uint32_t limit) {
  if (partition == nullptr) return false;
  const auto verdict = partition_pack::validate(offset, size, limit, partition->size);
  if (!verdict.ok()) {
    // Debug level on purpose: the caller's ERR line is the shipping message, and adding a
    // second line to it would change what a field log looks like for an unchanged refusal.
    LOG_DBG("OTA", "pack range problem: %s (off=0x%x size=%u limit=0x%x)", partition_pack::problemName(verdict.problem),
            static_cast<unsigned>(offset), static_cast<unsigned>(size), static_cast<unsigned>(limit));
    return false;
  }
  return true;
}

// Erasing and writing a data partition from a PSRAM-stack task invalidates that
// task's own stack mid-image: the result is a half-written pack, not a failed
// download. Packs are written from the loop task by contract; this is the backstop.
bool writePackFromFile(const esp_partition_t* partition, const char* path, const uint32_t offset, const uint32_t size,
                       const uint32_t limit, const std::function<void(size_t)>& onProgress) {
  if (!memory::internalFlashAllowed(fault::Code::OtaPackWriteRefused)) {
    LOG_ERR("OTA", "pack write refused: this task stack is in PSRAM");
    return false;
  }
  if (!packRangeValid(partition, offset, size, limit)) {
    LOG_ERR("OTA", "pack range rejected: off=0x%x size=%u limit=0x%x", static_cast<unsigned>(offset),
            static_cast<unsigned>(size), static_cast<unsigned>(limit));
    return false;
  }
  HalFile file;
  if (!Storage.openFileForRead("OTA", path, file) || !file) return false;
  if (file.fileSize() != size) {
    file.close();
    return false;
  }
  auto buffer = makeUniqueNoThrow<uint8_t[]>(kPackIoBytes);
  if (!buffer) {
    file.close();
    return false;
  }

  uint32_t position = 0;
  uint32_t erasedUpTo = 0;
  while (position < size) {
    if (position >= erasedUpTo) {
      const uint32_t eraseLen = partition_pack::eraseLengthAt(size - position, kPackEraseBlockBytes);
      if (!partition_pack::eraseFits(offset, position, eraseLen, limit) ||
          esp_partition_erase_range(partition, offset + position, eraseLen) != ESP_OK) {
        LOG_ERR("OTA", "pack erase failed at +0x%x (len %u)", static_cast<unsigned>(position),
                static_cast<unsigned>(eraseLen));
        file.close();
        return false;
      }
      erasedUpTo = position + eraseLen;
    }
    const uint32_t want = std::min<uint32_t>(kPackIoBytes, size - position);
    const int got = file.read(buffer.get(), want);
    if (got <= 0 || static_cast<uint32_t>(got) != want) {
      file.close();
      return false;
    }
    if (esp_partition_write(partition, offset + position, buffer.get(), want) != ESP_OK) {
      LOG_ERR("OTA", "pack write failed at +0x%x", static_cast<unsigned>(position));
      file.close();
      return false;
    }
    position += want;
    if (onProgress) onProgress(position);
  }
  file.close();
  return true;
}
}  // namespace

OtaUpdater::OtaUpdaterError OtaUpdater::checkForUpdate(const Channel requestedChannel) {
#if defined(CPYOS_OTA_DISABLED)
  // This port has no release channel: the only manifests on the network target
  // Read Pico (ESP32-S3) builds, and installing one on this SoC would brick the
  // device. Report "wrong device" (the UI already has that message) and never
  // open a download.
  (void)requestedChannel;
  LOG_INF("OTA", "OTA is disabled on this port (no release channel before hardware validation)");
  return WRONG_DEVICE_ERROR;
#endif
  channel = requestedChannel;
  packsLoaded = false;
  packCount = 0;
  packUpdates = false;
  phase = Phase::Firmware;
  manifestUrl.clear();
  otaSha256Valid = false;
#ifndef CPYOS_OTA_MANIFEST_URL
  const char* channelQuery = channel == Channel::Nightly ? "&channel=nightly" : "";
  const char* const primaryHost = CrossMuxEndpoints::host();
#endif
  LOG_DBG("OTA", "Checking %s channel (current: %s)", channel == Channel::Nightly ? "nightly" : "stable",
          CROSSPOINT_VERSION);

  // Stream the ~32KB release JSON straight into the parser as it arrives.
  // Buffering the whole body in a std::string would add a growing allocation
  // on top of the TLS session's heap during the fetch; with -fno-exceptions an
  // OOM there aborts. fetchUrl handles the configured secure GET transport,
  // redirects, and User-Agent (see HttpDownloader).
  // The shared SAX token is 2 KiB; keep it off the network task stack.
  auto releaseParser = makeUniqueNoThrow<ReleaseJsonParser>(releaseNotes);
  if (!releaseParser) {
    LOG_ERR("OTA", "OOM: release parser (%zu bytes)", sizeof(ReleaseJsonParser));
    return INTERNAL_UPDATE_ERROR;
  }
  // docs/07 F3: one host is a single point of failure, so a transport failure
  // falls back to the other region's host once. Both serve the same manifest
  // shape and the same firmware asset, and the download URL is taken from
  // whichever manifest answered. Only the fetch is retried: a manifest that
  // arrived but does not parse is a server contract problem the other host
  // would answer identically.
  bool ok = false;
#ifdef CPYOS_OTA_MANIFEST_URL
  // One static manifest, served by the project's GitHub Pages site. Both the
  // stable and nightly selectors point at the same CPYOS release; isUpdateNewer
  // compares its semver tag rather than treating it as a nightly SHA.
  //
  // Try the canonical GitHub release first: it is the source of truth and the
  // fastest route wherever GitHub is reachable. Only then use the bounded
  // mirror/Pages fallbacks. Each attempt has its own short timeout, so a
  // blocked route costs seconds rather than the 45 s socket timeout that
  // blocked 0.6.0.
  constexpr char kGithubManifest[] =
      "https://github.com/Yana-Hangabina/cpyos/releases/latest/download/readpico-ota.json";
  constexpr char kGhfastManifest[] =
      "https://ghfast.top/https://github.com/Yana-Hangabina/cpyos/releases/latest/download/readpico-ota.json";
  struct ManifestCandidate {
    const char* label;
    const char* url;
    int timeoutMs;
  };
  const ManifestCandidate manifestCandidates[] = {
      {"github", kGithubManifest, 6000},
      // gh-proxy.com is the route the 0.2.x line used successfully in mainland
      // China, so it stays the first fallback.
      {"gh-proxy", CrossMuxEndpoints::CPYOS_OTA_URL, 8000},
      {"pages", CrossMuxEndpoints::CPYOS_OTA_PAGES_URL, 6000},
      {"ghfast", kGhfastManifest, 7000},
  };
  for (const ManifestCandidate& candidate : manifestCandidates) {
    if (candidate.url == nullptr || candidate.url[0] == '\0') continue;
    if (std::strlen(candidate.url) >= releaseUrlCapacity) {
      LOG_ERR("OTA", "Release URL exceeds %zu bytes", static_cast<size_t>(releaseUrlCapacity));
      continue;
    }
    releaseParser->reset();
    for (auto& note : releaseNotes) note.fill('\0');
    const uint32_t started = millis();
    ok = HttpDownloader::fetchUrl(candidate.url, [&releaseParser](const uint8_t* data, size_t len) {
      releaseParser->feed(reinterpret_cast<const char*>(data), len);
      return true;
    }, "", "", {}, candidate.timeoutMs);
    if (ok && releaseParser->foundTag() && releaseParser->foundFirmware()) {
      manifestUrl = candidate.url;
      LOG_INF("OTA", "Release manifest via %s in %u ms", candidate.label,
              static_cast<unsigned>(millis() - started));
      break;
    }
    LOG_ERR("OTA", "Release manifest failed via %s after %u ms", candidate.label,
            static_cast<unsigned>(millis() - started));
  }
#else
  for (size_t attempt = 0; attempt < 2 && !ok; attempt++) {
    const char* const host = attempt == 0 ? primaryHost : CrossMuxEndpoints::alternateHost();
    if (host == nullptr || std::strcmp(host, primaryHost) == 0) break;
    char releaseUrl[releaseUrlCapacity];
    const int releaseUrlLength = snprintf(releaseUrl, sizeof(releaseUrl), CrossMuxEndpoints::OTA_MANIFEST_FORMAT, host,
                                          CrossMuxEndpoints::otaVariant(), channelQuery, HalSystem::getDeviceModel());
    if (releaseUrlLength < 0 || static_cast<size_t>(releaseUrlLength) >= sizeof(releaseUrl)) {
      LOG_ERR("OTA", "Release URL exceeds %zu bytes", sizeof(releaseUrl));
      return INTERNAL_UPDATE_ERROR;
    }
    if (attempt > 0) {
      // The first attempt may have streamed half a document before the transport
      // died; start the parser and the note slots over.
      releaseParser->reset();
      for (auto& note : releaseNotes) note.fill('\0');
      LOG_INF("OTA", "Release check via %s failed; retrying via %s", primaryHost, host);
    }
    ok = HttpDownloader::fetchUrl(releaseUrl, [&releaseParser](const uint8_t* data, size_t len) {
      releaseParser->feed(reinterpret_cast<const char*>(data), len);
      return true;
    });
  }
#endif
  if (!ok) {
    LOG_ERR("OTA", "Release check fetch failed");
    return HTTP_ERROR;
  }

  LOG_DBG("OTA", "Parser results: tag=%s firmware=%s", releaseParser->foundTag() ? "yes" : "no",
          releaseParser->foundFirmware() ? "yes" : "no");

  if (releaseParser->foundUnsupportedChannel()) {
    LOG_INF("OTA", "Selected update channel is not supported by this device");
    return UNSUPPORTED_CHANNEL;
  }

  if (!releaseParser->foundTag()) {
    LOG_ERR("OTA", "No tag_name in release JSON");
    return JSON_PARSE_ERROR;
  }

  if (!releaseParser->foundFirmware()) {
    LOG_ERR("OTA", "No firmware.bin asset found");
    return NO_UPDATE;
  }

  uint8_t descriptorSha[32] = {};
  const OtaUpdaterError descriptorResult =
      validateOtaDescriptor(*releaseParser, releaseParser->getTagName(), descriptorSha);
  if (descriptorResult != OK) return descriptorResult;

  latestVersion = releaseParser->getTagName();
  otaUrl = releaseParser->getFirmwareUrl();
  otaSize = releaseParser->getFirmwareSize();
  totalSize = otaSize;
  std::memcpy(otaSha256, descriptorSha, sizeof(otaSha256));
  otaSha256Valid = true;
  updateAvailable = true;
  releaseNoteCount = releaseParser->getReleaseNoteCount();

  LOG_DBG("OTA", "Found update: tag=%s size=%zu notes=%zu", latestVersion.c_str(), otaSize, releaseNoteCount);
  LOG_DBG("OTA", "Firmware URL: %s", otaUrl.c_str());
  return OK;
}

bool OtaUpdater::isUpdateNewer() const {
  if (!updateAvailable || latestVersion.empty()) {
    return false;
  }
  switch (channel) {
    case Channel::Stable:
      break;
    case Channel::Nightly:
#ifdef CPYOS_OTA_MANIFEST_URL
      // CPYOS publishes one semver release manifest for both selectors. Treating
      // its tag as a nightly SHA would make every check look like an update.
      break;
#else
      return !isSameNightlyBuild(CROSSPOINT_VERSION, latestVersion);
#endif
  }
  if (latestVersion == CROSSPOINT_VERSION) return false;

  int currentMajor, currentMinor, currentPatch;
  int latestMajor, latestMinor, latestPatch;

  const auto currentVersion = CROSSPOINT_VERSION;

  // semantic version check (only match on 3 segments)
  sscanf(latestVersion.c_str(), "%d.%d.%d", &latestMajor, &latestMinor, &latestPatch);
  sscanf(currentVersion, "%d.%d.%d", &currentMajor, &currentMinor, &currentPatch);

  /*
   * Compare major versions.
   * If they differ, return true if latest major version greater than current major version
   * otherwise return false.
   */
  if (latestMajor != currentMajor) return latestMajor > currentMajor;

  /*
   * Compare minor versions.
   * If they differ, return true if latest minor version greater than current minor version
   * otherwise return false.
   */
  if (latestMinor != currentMinor) return latestMinor > currentMinor;

  /*
   * Check patch versions.
   */
  if (latestPatch != currentPatch) return latestPatch > currentPatch;

  // If we reach here, it means all segments are equal.
  // One final check, if we're on an RC build (contains "-rc"), we should consider the latest version as newer even if
  // the segments are equal, since RC builds are pre-release versions.
  if (strstr(currentVersion, "-rc") != nullptr) {
    return true;
  }

  return false;
}

const std::string& OtaUpdater::getLatestVersion() const { return latestVersion; }

void OtaUpdater::debugProbeDownloadMirrors() {
#ifdef CPYOS_OTA_MANIFEST_URL
  if (otaUrl.empty()) {
    LOG_ERR("OTA", "probe: no firmware URL; run checkForUpdate first");
    return;
  }
  selectFastestDownloadUrl(otaUrl, 6000, mirrorPrefixForUrl(manifestUrl), /*includeAllMirrors=*/true);
#else
  LOG_INF("OTA", "probe: this build has no CPYOS mirror list");
#endif
}

OtaUpdater::OtaUpdaterError OtaUpdater::loadPackManifest() {
  if (packsLoaded) return OK;
#ifndef CPYOS_OTA_MANIFEST_URL
  // Only the CPYOS Read Pico builds carry the pack channel (and the endpoint
  // constants it uses). Other targets keep the app-only OTA they shipped with.
  LOG_INF("OTA", "pack manifest: this build has no data-pack channel");
  packsLoaded = true;
  return OK;
#else
  packCount = 0;
  dataTotalSize = 0;
  packUpdates = false;
  if (otaUrl.empty()) {
    LOG_ERR("OTA", "pack manifest: no release URL yet");
    return HTTP_ERROR;
  }
  const std::string primaryPacks = siblingAssetUrl(manifestUrl.empty() ? otaUrl : manifestUrl, "readpico-packs.txt");
  const std::string pagesPacks = siblingAssetUrl(CrossMuxEndpoints::CPYOS_OTA_PAGES_URL, "readpico-packs.txt");
  const std::string ghfastPacks =
      "https://ghfast.top/https://github.com/Yana-Hangabina/cpyos/releases/latest/download/readpico-packs.txt";
  const std::string proxyPacks = siblingAssetUrl(CrossMuxEndpoints::CPYOS_OTA_URL, "readpico-packs.txt");
  // The first candidate is the sibling of the manifest that just answered, so
  // it normally succeeds without paying for any fallback.
  struct PackCandidate {
    const std::string& url;
    int timeoutMs;
  };
  const PackCandidate packCandidates[] = {
      {primaryPacks, 8000},
      {pagesPacks, 6000},
      {ghfastPacks, 6000},
      {proxyPacks, 6000},
  };

  auto body = makeUniqueNoThrow<char[]>(kPackManifestBytes);
  if (!body) return OOM_ERROR;
  size_t bodyLen = 0;
  bool fetchOk = false;
  for (const PackCandidate& candidate : packCandidates) {
    if (candidate.url.empty()) continue;
    bodyLen = 0;
    const uint32_t started = millis();
    fetchOk = HttpDownloader::fetchUrl(candidate.url, [&](const uint8_t* data, size_t len) {
      if (bodyLen + len >= kPackManifestBytes) return false;
      std::memcpy(body.get() + bodyLen, data, len);
      bodyLen += len;
      return true;
    }, "", "", {}, candidate.timeoutMs);
    if (fetchOk) {
      LOG_INF("OTA", "pack manifest via %s in %u ms", candidate.url.c_str(),
              static_cast<unsigned>(millis() - started));
      break;
    }
    LOG_ERR("OTA", "pack manifest failed via %s after %u ms", candidate.url.c_str(),
            static_cast<unsigned>(millis() - started));
  }
  if (!fetchOk) return HTTP_ERROR;
  body[bodyLen] = '\0';

  const esp_partition_t* partition = dataPartition();
  if (partition == nullptr) {
    LOG_ERR("OTA", "no spiffs partition for data packs");
    return INTERNAL_UPDATE_ERROR;
  }

  size_t cursor = 0;
  while (cursor < bodyLen && packCount < kMaxPacks) {
    const char* line = body.get() + cursor;
    const char* newline = std::strchr(line, '\n');
    const size_t lineLen = newline ? static_cast<size_t>(newline - line) : std::strlen(line);
    cursor += lineLen + (newline ? 1 : 0);
    if (lineLen == 0 || line[0] == '#') continue;

    char asset[32] = {};
    unsigned int offset = 0;
    unsigned int size = 0;
    unsigned int limit = 0;
    char shaText[65] = {};
    if (std::sscanf(line, "%31s %x %u %64s %x", asset, &offset, &size, shaText, &limit) != 5) {
      LOG_ERR("OTA", "malformed pack manifest line: %.*s", static_cast<int>(lineLen), line);
      return INTERNAL_UPDATE_ERROR;
    }
    if (!validPackAssetName(asset)) {
      LOG_ERR("OTA", "pack manifest has an unsafe asset name");
      return INTERNAL_UPDATE_ERROR;
    }
    PackSpec& spec = packs[packCount];
    std::strncpy(spec.asset, asset, sizeof(spec.asset) - 1);
    spec.offset = offset;
    spec.size = size;
    spec.limit = limit;
    if (!parseSha256(shaText, spec.sha256)) {
      LOG_ERR("OTA", "pack %s has an invalid sha256", spec.asset);
      return INTERNAL_UPDATE_ERROR;
    }
    if (!packRangeValid(partition, spec.offset, spec.size, spec.limit)) {
      LOG_ERR("OTA", "pack %s has an invalid range", spec.asset);
      return INTERNAL_UPDATE_ERROR;
    }
    std::snprintf(spec.tempPath, sizeof(spec.tempPath), "/.crosspoint/ota_%s", spec.asset);
    uint8_t current[32] = {};
    if (!hashPartition(partition, spec.offset, spec.size, current)) {
      LOG_ERR("OTA", "cannot read current %s pack", spec.asset);
      return INTERNAL_UPDATE_ERROR;
    }
    spec.changed = std::memcmp(current, spec.sha256, sizeof(current)) != 0;
    if (spec.changed) {
      dataTotalSize += static_cast<size_t>(spec.size) * 2;  // download + write
      packUpdates = true;
    }
    LOG_INF("OTA", "pack %-16s @0x%06x %6u B %s", spec.asset, static_cast<unsigned>(spec.offset),
            static_cast<unsigned>(spec.size), spec.changed ? "update" : "current");
    ++packCount;
  }
  packsLoaded = true;
  LOG_INF("OTA", "pack manifest: %u pack(s), %s", static_cast<unsigned>(packCount),
          packUpdates ? "changes pending" : "all current");
  return OK;
#endif
}

bool OtaUpdater::checkPackUpdates() {
  const auto result = loadPackManifest();
  if (result != OK) {
    LOG_ERR("OTA", "pack check failed: %d", static_cast<int>(result));
    return false;
  }
  return packUpdates;
}

OtaUpdater::OtaUpdaterError OtaUpdater::installDataPacks(ProgressCallback onProgress, void* ctx, const bool required) {
#if defined(CPYOS_OTA_DISABLED)
  (void)onProgress;
  (void)ctx;
  (void)required;
  LOG_ERR("OTA", "refusing to install data packs: OTA is disabled on this port");
  return WRONG_DEVICE_ERROR;
#endif
  if (!packsLoaded) {
    const auto result = loadPackManifest();
    if (result != OK) {
      if (required) return result;
      // App update remains useful even when a release predates packs (or the
      // manifest is unreachable). The new app can retry from its update page.
      LOG_ERR("OTA", "data packs skipped: manifest unavailable");
      return OK;
    }
  }
  if (packCount == 0 || !packUpdates) return OK;

  phase = Phase::Packs;
  dataProcessedSize = 0;
  if (onProgress) onProgress(ctx);

  // Download and verify every changed pack before erasing anything. A failed
  // network transfer therefore leaves the working packs untouched.
  size_t downloadDone = 0;
  for (size_t i = 0; i < packCount; ++i) {
    PackSpec& spec = packs[i];
    if (!spec.changed) continue;
    const std::string url = siblingAssetUrl(otaUrl, spec.asset);
    if (url.empty()) {
      LOG_ERR("OTA", "pack %s: cannot derive URL", spec.asset);
      return HTTP_ERROR;
    }
    Storage.remove(spec.tempPath);
    const size_t base = downloadDone;
    // Shared asset policy: the data packs are the same GitHub release assets as
    // the font packs, so they get the mirror ladder, the measured route pick, one
    // session and Range resume instead of a single bare URL per pack.
    netdl::AssetRequest assetRequest;
    assetRequest.logTag = "OTA";
    assetRequest.expectedSize = spec.size;
    assetRequest.progress = [this, base, onProgress, ctx](const size_t got, const size_t) {
      dataProcessedSize = base + got;
      if (onProgress) onProgress(ctx);
    };
    const auto res = netdl::downloadAsset(url, spec.tempPath, assetRequest).outcome;
    if (res != HttpDownloader::OK) {
      LOG_ERR("OTA", "pack %s download failed (%d)", spec.asset, static_cast<int>(res));
      Storage.remove(spec.tempPath);
      if (!required) {
        // An app update is still useful without its data packs: the new app
        // accepts the old pack as a prefix and can retry from Check updates.
        LOG_ERR("OTA", "data packs skipped for this app update");
        return OK;
      }
      return HTTP_ERROR;
    }
    uint8_t actual[32] = {};
    if (!hashFile(spec.tempPath, spec.size, actual) || std::memcmp(actual, spec.sha256, sizeof(actual)) != 0) {
      LOG_ERR("OTA", "pack %s failed size/sha256 verification", spec.asset);
      Storage.remove(spec.tempPath);
      if (!required) {
        LOG_ERR("OTA", "data packs skipped for this app update");
        return OK;
      }
      return INTERNAL_UPDATE_ERROR;
    }
    downloadDone += spec.size;
    dataProcessedSize = downloadDone;
    if (onProgress) onProgress(ctx);
  }

  const esp_partition_t* partition = dataPartition();
  if (partition == nullptr) return INTERNAL_UPDATE_ERROR;
  size_t writeDone = 0;
  for (size_t i = 0; i < packCount; ++i) {
    PackSpec& spec = packs[i];
    if (!spec.changed) continue;
    const size_t base = downloadDone + writeDone;
    if (!writePackFromFile(partition, spec.tempPath, spec.offset, spec.size, spec.limit,
                           [this, base, onProgress, ctx](const size_t wrote) {
                             dataProcessedSize = base + wrote;
                             if (onProgress) onProgress(ctx);
                           })) {
      LOG_ERR("OTA", "pack %s write failed", spec.asset);
      return INTERNAL_UPDATE_ERROR;
    }
    uint8_t actual[32] = {};
    if (!hashPartition(partition, spec.offset, spec.size, actual) ||
        std::memcmp(actual, spec.sha256, sizeof(actual)) != 0) {
      LOG_ERR("OTA", "pack %s read-back verification failed", spec.asset);
      return INTERNAL_UPDATE_ERROR;
    }
    writeDone += spec.size;
    dataProcessedSize = downloadDone + writeDone;
    if (onProgress) onProgress(ctx);
  }

  for (size_t i = 0; i < packCount; ++i) {
    if (packs[i].changed) Storage.remove(packs[i].tempPath);
  }
  LOG_INF("OTA", "data packs updated: %u blob(s), %u B", static_cast<unsigned>(packCount),
          static_cast<unsigned>(writeDone));
  packUpdates = false;
  packsLoaded = false;
  phase = Phase::Firmware;
  return OK;
}

OtaUpdater::OtaUpdaterError OtaUpdater::installDataPacksOnly(ProgressCallback onProgress, void* ctx) {
  const auto result = loadPackManifest();
  if (result != OK) return result;
  if (!packUpdates) {
    phase = Phase::Firmware;
    return NO_UPDATE;
  }
  return installDataPacks(onProgress, ctx, true);
}

OtaUpdater::OtaUpdaterError OtaUpdater::installUpdate(ProgressCallback onProgress, void* ctx) {
#if defined(CPYOS_OTA_DISABLED)
  (void)onProgress;
  (void)ctx;
  LOG_ERR("OTA", "refusing to install: OTA is disabled on this port");
  return WRONG_DEVICE_ERROR;
#endif
  // esp_ota_begin/write/end and esp_ota_set_boot_partition all erase or program
  // internal flash, which disables the cache while they run. On a PSRAM-stacked
  // task that removes the caller's own stack from under it (IDF asserts), and a
  // half-written slot is worse than no update at all. The install is driven by
  // an Activity on the loop task by contract; this is the backstop, and it
  // refuses before the partition is opened so the running image stays intact.
  if (!memory::internalFlashAllowed(fault::Code::OtaInstallRefused)) {
    LOG_ERR("OTA", "install refused: this task stack is in PSRAM");
    return INTERNAL_UPDATE_ERROR;
  }
  if (!isUpdateNewer()) {
    return UPDATE_OLDER_ERROR;
  }

#ifdef CPYOS_OTA_MANIFEST_URL
  // Reuse the route that served the manifest; only the canonical GitHub and
  // advertised routes are probed. Probing seven mirrors made an update take
  // minutes on networks where most of them are blocked.
  otaUrl = selectFastestDownloadUrl(otaUrl, 4000, mirrorPrefixForUrl(manifestUrl));
#endif

  // esp_https_ota is hardwired to esp-tls/mbedTLS, whose precompiled build on this
  // package can't negotiate TLS 1.3 (see SecureClient.h). Drive the OTA partition
  // ourselves and stream the firmware through HttpDownloader, which runs over
  // wolfSSL when FREEINK_NET_WOLFSSL is set, reusing its redirect handling for the
  // GitHub -> CDN hop.
  const esp_partition_t* updatePartition = esp_ota_get_next_update_partition(nullptr);
  if (!updatePartition) {
    LOG_ERR("OTA", "No OTA partition available");
    return INTERNAL_UPDATE_ERROR;
  }

  esp_ota_handle_t otaHandle = 0;
  esp_err_t esp_err = esp_ota_begin(updatePartition, OTA_SIZE_UNKNOWN, &otaHandle);
  if (esp_err != ESP_OK) {
    LOG_ERR("OTA", "esp_ota_begin failed: %s", esp_err_to_name(esp_err));
    return INTERNAL_UPDATE_ERROR;
  }

  processedSize = 0;
  int lastReportedPct = -1;
  bool flashOk = true;
  mbedtls_sha256_context shaCtx;
  mbedtls_sha256_init(&shaCtx);
  mbedtls_sha256_starts(&shaCtx, 0);
  bool hashOk = true;
  // The image streams in chunks; only the first bytes carry the header. Buffer
  // the first 14 bytes so we can read chip_id (esp_image_header_t offset 12)
  // and reject a wrong-MCU image before it overwrites the OTA partition.
  uint8_t hdr[14];
  size_t hdrLen = 0;
  bool wrongChip = false;
  board_tag::Scanner boardScanner;
  bool wrongBoard = false;
  const bool fetchOk = HttpDownloader::fetchUrl(otaUrl, [&](const uint8_t* data, size_t len) {
    if (hdrLen < sizeof(hdr)) {
      const size_t take = std::min(len, sizeof(hdr) - hdrLen);
      std::memcpy(hdr + hdrLen, data, take);
      hdrLen += take;
      if (hdrLen == sizeof(hdr)) {
        uint16_t imageChip;
        std::memcpy(&imageChip, hdr + 12, sizeof(imageChip));
        const uint16_t deviceChip = firmware_flash::runningPartitionChipId();
        if (deviceChip != 0xFFFF && imageChip != deviceChip) {
          LOG_ERR("OTA", "wrong chip: image=0x%04X device=0x%04X", imageChip, deviceChip);
          wrongChip = true;
          return false;  // abort the transfer
        }
      }
    }
    boardScanner.feed(data, len);
    if (boardScanner.mismatch()) {
      LOG_ERR("OTA", "wrong board: image=%s device=%.*s", boardScanner.foundName(),
              static_cast<int>(board_tag::boardNameLen()), board_tag::boardName());
      wrongBoard = true;
      return false;  // abort before selecting the incomplete image as bootable
    }
    if (hashOk && mbedtls_sha256_update(&shaCtx, data, len) != 0) {
      hashOk = false;
      return false;
    }
    if (esp_ota_write(otaHandle, data, len) != ESP_OK) {
      flashOk = false;
      return false;  // abort the transfer
    }
    processedSize += len;
    // Fire the callback only on whole-percent change. Per-chunk updates wake the
    // render task, whose framebuffer work contends with TLS on the internal arena,
    // and e-ink can't repaint faster than a percent tick anyway.
    if (onProgress && totalSize > 0) {
      const int pct = static_cast<int>(static_cast<uint64_t>(processedSize) * 100 / totalSize);
      if (pct != lastReportedPct) {
        lastReportedPct = pct;
        onProgress(ctx);
      }
    }
    return true;
  });

  uint8_t digest[32] = {};
  const bool digestReady = fetchOk && flashOk && hashOk && mbedtls_sha256_finish(&shaCtx, digest) == 0;
  mbedtls_sha256_free(&shaCtx);

  /* Modem sleep stays off: it is a boot-long policy, not a per-transfer setting,
   * because the power manager chooses the moment the PHY PLL timer is created and
   * aborts the machine there when the internal heap cannot pay for it
   * (phy_common.c:118, ESP_ERR_NO_MEM -- measured on device). Writing MIN_MODEM
   * back on this failure path re-armed exactly that code path, and the idle policy
   * turned it off again within a second. */

  if (wrongChip || wrongBoard) {
    LOG_ERR("OTA", "Firmware install aborted: wrong device");
    esp_ota_abort(otaHandle);
    return WRONG_DEVICE_ERROR;
  }

  if (!fetchOk || !flashOk) {
    LOG_ERR("OTA", "Firmware install failed (%s)", flashOk ? "download" : "flash write");
    esp_ota_abort(otaHandle);
    return flashOk ? HTTP_ERROR : INTERNAL_UPDATE_ERROR;
  }

  // esp_ota_end() only verifies the image against its own embedded hash. A
  // complete image of a different build (swapped server, different release)
  // would pass that. The manifest's size is the one external fact we have:
  // refuse a transfer that did not deliver exactly that many bytes.
  if (otaSize > 0 && processedSize != otaSize) {
    LOG_ERR("OTA", "Firmware size mismatch: got %zu, manifest %zu", processedSize, otaSize);
    esp_ota_abort(otaHandle);
    return INTERNAL_UPDATE_ERROR;
  }

  if (!otaSha256Valid || !digestReady || std::memcmp(digest, otaSha256, sizeof(otaSha256)) != 0) {
    LOG_ERR("OTA", "Firmware digest is missing or does not match the release descriptor");
    esp_ota_abort(otaHandle);
    return INTERNAL_UPDATE_ERROR;
  }

  esp_err = esp_ota_end(otaHandle);  // verifies the written image
  if (esp_err != ESP_OK) {
    LOG_ERR("OTA", "esp_ota_end failed: %s", esp_err_to_name(esp_err));
    return INTERNAL_UPDATE_ERROR;
  }

  // Data packs are written while the old app is still running, before the new
  // image is selected. A pack failure therefore leaves the old app bootable;
  // the new app's tolerant loader would also fall back per key if the write was
  // interrupted. Pack manifests are optional for releases predating this path.
  const auto packResult = installDataPacks(onProgress, ctx, /*required=*/false);
  if (packResult != OK) {
    LOG_ERR("OTA", "data pack update failed (%d); new app not selected", static_cast<int>(packResult));
    return packResult;
  }

  esp_err = esp_ota_set_boot_partition(updatePartition);
  if (esp_err != ESP_OK) {
    LOG_ERR("OTA", "esp_ota_set_boot_partition failed: %s", esp_err_to_name(esp_err));
    return INTERNAL_UPDATE_ERROR;
  }

  LOG_INF("OTA", "Update completed");
  return OK;
}
