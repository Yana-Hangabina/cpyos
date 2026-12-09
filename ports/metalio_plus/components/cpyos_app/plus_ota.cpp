#include "plus_ota.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HalStorage.h>
#include <I18nPack.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureHttpClient.h>
#include <StackSafety.h>
#include <SystemCoreFont.h>
#include <esp_app_desc.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>

#include <cctype>
#include <cstdio>
#include <cstring>

#include "network/CrossMuxEndpoints.h"
#include "network/DownloadRoutes.h"
#include "network/FirmwareFlasher.h"
#include "network/HttpDownloader.h"
#include "network/PackRelease.h"
#include "network/PartitionPackPlan.h"
#include "ota_image_layout.h"
#include "plus_cloudzao_ids.h"
#include "util/FilePublish.h"

namespace plus_ota {
namespace {

constexpr const char* kCheckPath = "/updates/check";
// The OTA service registers the Plus under the vendor board name and the
// esp32s3 chip model (the platform's hardware-model row), even though the
// silicon is ESP32-S31. The resource/binding service uses different strings;
// do not share these constants with plus_resources.cpp.
constexpr const char* kBoard = "Metalio E-Ink4 Plus";
constexpr const char* kChip = "esp32s3";
constexpr const char* kApp = "脆皮鸭CPYOS";

std::string g_deviceId;

const char* deviceIdCached() {
  if (g_deviceId.empty()) {
    uint8_t mac[6] = {0};
    // The vendor firmware and the activation mini-program identify a device by
    // its Wi-Fi station MAC, not by the eFuse base MAC. On ESP32-S31 those
    // differ (the STA MAC is base + 4 here), so reading eFuse directly makes
    // the resource service believe the bound device is a different one.
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
      char buf[18];
      std::snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4],
                    mac[5]);
      g_deviceId = buf;
    } else {
      g_deviceId = "00:00:00:00:00:00";
    }
  }
  return g_deviceId.c_str();
}

// Vendor error strings are stable per the OTA docs; map the ones a user can act
// on. Anything else is shown verbatim (never the key).
std::string describeHttp(int http, const std::string& body) {
  switch (http) {
    case 200:
      return {};
    case 400:
      return "请求无效（400）：" + body;
    case 401:
      return "开发者资源密钥缺失或已失效（401）";
    case 404:
      return "没有可用的固件版本（404）：" + body;
    case 409:
      return "OTA 已关闭或下载地址不可用（409）：" + body;
    default:
      return (http > 0 ? ("HTTP " + std::to_string(http) + ": ") : std::string("no response: ")) + body;
  }
}

// The endpoint's has_update is "this firmware exists", not "this is newer".
// Compare the advertised version against the running app version instead.
bool parseVersion(std::string text, int parts[4], std::string& prerelease) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.erase(text.begin());
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.pop_back();
  }
  if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.erase(text.begin());
  const size_t cut = text.find_first_of("-+");
  prerelease = cut == std::string::npos ? std::string() : text.substr(cut + 1);
  if (cut != std::string::npos) text.resize(cut);
  for (int i = 0; i < 4; ++i) parts[i] = 0;
  int count = 0;
  size_t pos = 0;
  while (pos < text.size() && count < 4) {
    if (!std::isdigit(static_cast<unsigned char>(text[pos]))) return false;
    int value = 0;
    while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos])) && value < 1000000) {
      value = value * 10 + (text[pos] - '0');
      ++pos;
    }
    parts[count++] = value;
    if (pos < text.size() && text[pos] == '.') {
      ++pos;
      continue;
    }
    break;
  }
  return count > 0 && (pos == text.size() || text[pos] == '.');
}

bool versionIsNewer(const std::string& remote, const std::string& local) {
  int rp[4], lp[4];
  std::string rpre, lpre;
  if (!parseVersion(remote, rp, rpre) || !parseVersion(local, lp, lpre)) {
    return false;  // never advertise an update from an unparseable version
  }
  for (int i = 0; i < 4; ++i) {
    if (rp[i] != lp[i]) return rp[i] > lp[i];
  }
  if (rpre == lpre) return false;
  if (rpre.empty()) return true;   // release beats a prerelease
  if (lpre.empty()) return false;
  return rpre > lpre;
}

}  // namespace

bool configured() { return plus_cloudzao::kIntegrationId[0] != '\0' && plus_cloudzao::kFirmwareId[0] != '\0'; }
const char* currentVersion() {
  const esp_app_desc_t* app = esp_app_get_description();
  return app ? app->version : "?";
}
const char* deviceId() { return deviceIdCached(); }
const char* boardName() { return kBoard; }
const char* chipName() { return kChip; }
const char* appName() { return kApp; }

Info check(const Channel channel) {
  Info info;
  (void)channel;  // the partner API only serves reviewed stable versions
  if (!configured()) {
    info.error = "this build has no CloudZao integration id";
    return info;
  }
  JsonDocument request;
  request["integrationId"] = plus_cloudzao::kIntegrationId;
  request["firmwareId"] = plus_cloudzao::kFirmwareId;
  request["currentVersion"] = currentVersion();
  std::string payload;
  serializeJson(request, payload);

  freeink::SecureHttpClient http;
  http.setInsecure();
  http.setTimeout(20000);
  const std::string url = std::string(plus_cloudzao::kBaseUrl) + kCheckPath;
  if (!http.begin(url.c_str())) {
    info.error = "cannot open the OTA endpoint";
    return info;
  }
  http.addHeader("Accept", "application/json");
  http.addHeader("Content-Type", "application/json");
  const int code = http.POST(payload);
  const std::string body = http.getString();
  http.end();
  info.http = code;
  LOG_INF("OTA", "partner check: http=%d body=%u B", code, static_cast<unsigned>(body.size()));
  if (code != 200) {
    info.error = describeHttp(code, body);
    return info;
  }

  JsonDocument resp;
  const DeserializationError err = deserializeJson(resp, body);
  if (err) {
    info.error = std::string("bad JSON from the OTA service: ") + err.c_str();
    return info;
  }
  const bool advertised = resp["updateAvailable"] | false;
  const JsonVariantConst release = resp["release"];
  if (release.is<JsonObjectConst>()) {
    info.version = release["version"] | "";
    info.url = release["downloadUrl"] | "";
    info.size = release["sizeBytes"] | 0;
  }
  info.versionStatus = "latest";
  info.firmwareName = kApp;
  info.productName = kApp;
  info.firmwareId = plus_cloudzao::kFirmwareId;
  info.ok = true;
  info.hasUpdate = advertised && !info.version.empty() && versionIsNewer(info.version, currentVersion());
  if (info.hasUpdate) {
    const esp_partition_t* target = esp_ota_get_next_update_partition(nullptr);
    if (target == nullptr) {
      info.ok = false;
      info.hasUpdate = false;
      info.error = "此分区表没有可用的非活动 OTA 槽";
      return info;
    }
    // The market publishes the factory image (see ota_image_layout.h), so the
    // download is kFactoryAppOffset bytes larger than the app that lands in the
    // inactive slot. install() strips the prefix; allow it here so a future app
    // that grows towards the slot limit is not refused before it is downloaded.
    if (info.size != 0 && info.size > target->size + kFactoryAppOffset) {
      info.ok = false;
      info.hasUpdate = false;
      info.error = "固件包大于非活动 OTA 槽（" + std::to_string(info.size) + " > " +
                   std::to_string(target->size) + "），已拒绝安装";
      LOG_ERR("OTA", "firmware does not fit the inactive slot: %u > %u",
              static_cast<unsigned>(info.size), static_cast<unsigned>(target->size));
      return info;
    }
  }
  if (!info.hasUpdate) {
    LOG_INF("OTA", "no update: remote=%s local=%s advertised=%d", info.version.c_str(), currentVersion(),
            advertised ? 1 : 0);
  } else {
    LOG_INF("OTA", "update available: %s -> %s (%u B)", currentVersion(), info.version.c_str(),
            static_cast<unsigned>(info.size));
  }
  if (info.hasUpdate && info.url.empty()) {
    info.hasUpdate = false;
    info.error = "the service reported an update without a download URL";
  }
  return info;
}

bool download(const Info& info, const char* destPath, void (*progress)(size_t, size_t, void*), void* ctx,
              const bool* cancelFlag, std::string& error) {
  if (!info.ok || info.url.empty()) {
    error = "no download URL";
    return false;
  }
  const std::string dir = "/.crosspoint/ota";
  Storage.ensureDirectoryExists(dir.c_str());
  // A previous interrupted run (or a crash mid-write) can leave a file whose
  // FAT chain no longer truncates; remove it before opening for write.
  Storage.remove(destPath);
  HttpDownloader::ProgressCallback cb;
  if (progress) {
    cb = [progress, ctx](size_t done, size_t total) { progress(done, total, ctx); };
  }
  const auto derr = HttpDownloader::downloadToFile(info.url, destPath, cb, cancelFlag, "", "", {}, false, 30000);
  if (derr != HttpDownloader::OK) {
    error = derr == HttpDownloader::NO_WIFI      ? "Wi-Fi is not connected"
            : derr == HttpDownloader::FILE_ERROR ? "cannot write the card"
            : derr == HttpDownloader::ABORTED    ? "cancelled"
                                                 : "download failed";
    return false;
  }
  HalFile f = Storage.open(destPath, O_RDONLY);
  if (!f) {
    error = "downloaded file cannot be reopened";
    return false;
  }
  const long got = static_cast<long>(f.fileSize());
  f.close();
  if (info.size && static_cast<size_t>(got) != info.size) {
    error = "size mismatch: got " + std::to_string(got) + " of " + std::to_string(info.size);
    return false;
  }
  LOG_INF("OTA", "downloaded %ld B to %s", got, destPath);
  return true;
}

// ---------------------------------------------------------------------------
// Factory image (browser burn + device OTA share one uploaded file)
// ---------------------------------------------------------------------------
namespace {

constexpr const char* kFactoryAppTempPath = "/.crosspoint/ota/app-only.bin";
constexpr size_t kFactoryCopyChunk = 4096;
constexpr uint64_t kFactoryCopyMargin = 1u << 20;

// True when `path` is the market's factory image rather than a flat app image.
// Reads only the three header positions ota_image_layout.h needs.
bool probeFactoryImage(const char* path, uint64_t& fileSize) {
  HalFile file;
  if (!Storage.openFileForRead("OTA", path, file) || !file) return false;
  fileSize = file.fileSize64();
  uint8_t first = 0xFF;
  uint8_t table[2] = {0, 0};
  uint8_t appFirst = 0;
  uint32_t appDesc = 0;
  const bool read = file.read(&first, 1) == 1 && file.seekSet(kFactoryPartitionTableOffset) &&
                    file.read(table, sizeof(table)) == static_cast<int>(sizeof(table)) &&
                    file.seekSet(kFactoryAppOffset) && file.read(&appFirst, 1) == 1 &&
                    file.seekSet(kFactoryAppOffset + kEspAppDescOffset) &&
                    file.read(&appDesc, sizeof(appDesc)) == static_cast<int>(sizeof(appDesc));
  file.close();
  return read && isFactoryImage(first, table[0], table[1], appFirst, appDesc, fileSize);
}

// Copy [kFactoryAppOffset:] to `dst`. firmware_flash validates that slice as a
// normal app image; keeping the copy on the card (instead of touching the shared
// SDK) means Read Pico's flasher cannot regress from a Plus-only need.
bool extractFactoryApp(const char* src, const char* dst, std::string& error) {
  HalFile in;
  if (!Storage.openFileForRead("OTA", src, in) || !in) {
    error = "cannot reopen the downloaded image";
    return false;
  }
  const uint64_t fileSize = in.fileSize64();
  if (fileSize <= kFactoryAppOffset) {
    in.close();
    error = "factory image is shorter than its app offset";
    return false;
  }
  const uint64_t appBytes = fileSize - kFactoryAppOffset;
  uint64_t totalBytes = 0;
  uint64_t freeBytes = 0;
  if (Storage.getSpace(totalBytes, freeBytes) && freeBytes < appBytes + kFactoryCopyMargin) {
    in.close();
    error = "not enough free space to unpack the app image";
    return false;
  }
  Storage.remove(dst);
  Storage.ensureDirectoryExists("/.crosspoint/ota");
  HalFile out;
  if (!Storage.openFileForWrite("OTA", dst, out) || !out) {
    in.close();
    error = "cannot create the app-only image";
    return false;
  }
  if (!in.seekSet(kFactoryAppOffset)) {
    in.close();
    out.close();
    Storage.remove(dst);
    error = "cannot seek to the app inside the factory image";
    return false;
  }
  auto buffer = makeUniqueNoThrow<uint8_t[]>(kFactoryCopyChunk);
  if (!buffer) {
    in.close();
    out.close();
    Storage.remove(dst);
    error = "not enough memory to unpack the app image";
    return false;
  }
  uint64_t remaining = appBytes;
  while (remaining > 0) {
    const size_t want =
        remaining < kFactoryCopyChunk ? static_cast<size_t>(remaining) : kFactoryCopyChunk;
    const int got = in.read(buffer.get(), want);
    if (got <= 0 || static_cast<size_t>(got) != want) {
      in.close();
      out.close();
      Storage.remove(dst);
      error = "failed to read the factory image";
      return false;
    }
    if (out.write(buffer.get(), want) != want) {
      in.close();
      out.close();
      Storage.remove(dst);
      error = "failed to write the app-only image";
      return false;
    }
    remaining -= want;
  }
  out.flush();
  out.close();
  in.close();
  return true;
}

}  // namespace

bool install(const char* path, std::string& error) {
  std::string factoryApp;
  const char* flashPath = path;
  uint64_t fileSize = 0;
  if (probeFactoryImage(path, fileSize)) {
    LOG_INF("OTA", "factory image %u B: stripping 0x%X prefix before flashing",
            static_cast<unsigned>(fileSize), static_cast<unsigned>(kFactoryAppOffset));
    factoryApp = kFactoryAppTempPath;
    if (!extractFactoryApp(path, factoryApp.c_str(), error)) {
      Storage.remove(factoryApp.c_str());
      return false;
    }
    flashPath = factoryApp.c_str();
  }
  const auto result = firmware_flash::flashFromSdPath(flashPath, nullptr, nullptr);
  if (!factoryApp.empty()) Storage.remove(factoryApp.c_str());
  if (result != firmware_flash::Result::OK) {
    error = "flash failed (result " + std::to_string(static_cast<int>(result)) + ")";
    LOG_ERR("OTA", "install failed: %s", error.c_str());
    return false;
  }
  LOG_INF("OTA", "installed %s; inactive slot written, otadata switched", path);
  return true;
}

// ---------------------------------------------------------------------------
// Data packs (plus-packs.txt)
// ---------------------------------------------------------------------------
namespace {

// The tag a build's packs travel under is derived in src/network/PackRelease.h, which the
// host test compiles: the device and the release workflow each had their own idea of it once.
constexpr const char* kPackManifestName = "plus-packs.txt";

constexpr const char* kPackRecordPath = "/.crosspoint/packs_installed.txt";
constexpr const char* kPackRecordMagic = "CPYOS-PACKS-INSTALLED v1";
constexpr const char* kPackTempPrefix = "/.crosspoint/pk_";
constexpr size_t kMaxPackEntries = 8;
constexpr size_t kPackManifestBytes = 4096;
constexpr size_t kPackIoBytes = 4096;
constexpr uint32_t kPackEraseBlockBytes = 16 * 1024;
constexpr int kManifestTimeoutMs = 8000;
constexpr int kPackTimeoutMs = 30000;
constexpr size_t kMaxCandidates = 3;

struct PackTable {
  PackEntry entries[kMaxPackEntries];
  size_t count = 0;
  bool loaded = false;
  std::string coreTier;  // the tier the manifest's core asset names ("" = no core row)
};

PackTable g_packs;
PackStatus g_packStatus;
// Which mirror served the last successful fetch, so the blobs take the route that is known
// to work on this network (same reasoning as OtaUpdater's mirrorPrefixForUrl).
std::string g_preferredMirror;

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

// A pack this device can place. The release publishes target-scoped names (`plus-<build
// file>`) because the two targets' i18n and web packs differ byte for byte under the same
// size (0.8.3 published both under one name, and the last upload won). An unknown name is
// refused rather than written: a pack nothing reads would be an invisible no-op, which is
// the failure mode data packs already had.
bool knownAssetName(const std::string& name) {
  if (name.size() < 12 || name.compare(0, 5, "plus-") != 0) return false;
  const std::string base = name.substr(5);
  if (base == "pinyin.dat" || base == "web_pack.dat" || base == "hyphen.dat" || base == "i18n_pack.dat" ||
      base == "emoji.dat") {
    return true;
  }
  // The reading core carries its tier in the file name (cjk_core_3500.dat), which is how
  // CORE_TIER_POLICY reaches the device without a second copy of the constant in C++.
  return base.compare(0, 9, "cjk_core_") == 0 && base.size() > 13 &&
         base.compare(base.size() - 4, 4, ".dat") == 0;
}

std::string tierFromAssetName(const std::string& name) {
  const std::string base = name.compare(0, 5, "plus-") == 0 ? name.substr(5) : name;
  if (base.compare(0, 9, "cjk_core_") != 0) return {};
  const size_t dot = base.rfind('.');
  if (dot == std::string::npos || dot <= 9) return {};
  return base.substr(9, dot - 9);
}

const esp_partition_t* dataPartition() {
  return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
}

bool hashRange(const esp_partition_t* partition, const uint32_t offset, const uint32_t size, uint8_t out[32]) {
  if (partition == nullptr || offset > partition->size || size > partition->size - offset) return false;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(kPackIoBytes);
  if (!buffer) return false;
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  bool ok = true;
  for (uint32_t at = 0; at < size; at += kPackIoBytes) {
    const uint32_t want = size - at < kPackIoBytes ? size - at : static_cast<uint32_t>(kPackIoBytes);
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
    const uint32_t want = remaining < kPackIoBytes ? remaining : static_cast<uint32_t>(kPackIoBytes);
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

bool readWholeFile(const char* path, std::string& out) {
  out.clear();
  HalFile file;
  if (!Storage.openFileForRead("OTA", path, file) || !file) return false;
  char chunk[128];
  int got = 0;
  while ((got = file.read(chunk, sizeof(chunk))) > 0) {
    if (out.size() + static_cast<size_t>(got) > 4096) break;  // bounded: 8 packs × ~120 B
    out.append(chunk, static_cast<size_t>(got));
  }
  file.close();
  return !out.empty();
}

std::string recordLineFor(const PackEntry& entry) {
  char detail[32];
  std::snprintf(detail, sizeof(detail), "0x%06x %u", static_cast<unsigned>(entry.offset),
                static_cast<unsigned>(entry.size));
  return entry.name + " " + detail + " " + entry.sha256;
}

bool recordHas(const std::string& text, const PackEntry& entry) {
  const std::string want = recordLineFor(entry);
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    if (text.compare(at, end - at, want) == 0) return true;
    at = end + 1;
  }
  return false;
}

// Remember one pack. The record is evidence and a hint, never the decision: installPacks()
// re-hashes the partition before skipping a pack, so a record left behind by a power loss
// (or copied from another device) cannot hide a pack that still needs writing.
bool recordStore(const PackEntry& entry) {
  std::string text;
  readWholeFile(kPackRecordPath, text);
  std::string next = std::string(kPackRecordMagic) + "\n";
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    const std::string current = text.substr(at, end - at);
    const bool drop = current.empty() || current.compare(0, std::strlen(kPackRecordMagic), kPackRecordMagic) == 0 ||
                      current.compare(0, entry.name.size(), entry.name) == 0;
    if (!drop) next += current + "\n";
    at = end + 1;
  }
  next += recordLineFor(entry) + "\n";

  const std::string tmp = std::string(kPackRecordPath) + ".tmp";
  Storage.remove(tmp.c_str());
  HalFile file;
  if (!Storage.openFileForWrite("OTA", tmp.c_str(), file)) return false;
  const size_t wrote = file.write(next.data(), next.size());
  file.flush();
  file.close();
  if (wrote != next.size()) {
    Storage.remove(tmp.c_str());
    LOG_ERR("OTA", "pack record write short: %u of %u", static_cast<unsigned>(wrote),
            static_cast<unsigned>(next.size()));
    return false;
  }
  // Same publisher the font/engine/plugin installs use: FAT refuses the remove+rename pair
  // on this card, and that failure must not be reported as "the packs failed".
  const auto outcome = file_publish::replace("OTA", tmp, kPackRecordPath);
  if (outcome != file_publish::Outcome::Renamed && outcome != file_publish::Outcome::Replaced &&
      outcome != file_publish::Outcome::CopiedOver) {
    LOG_ERR("OTA", "cannot publish the pack record (outcome %d)", static_cast<int>(outcome));
    return false;
  }
  return true;
}

bool packUpToDate(const esp_partition_t* partition, const PackEntry& entry) {
  std::string text;
  if (!readWholeFile(kPackRecordPath, text) || !recordHas(text, entry)) return false;
  uint8_t want[32] = {};
  uint8_t have[32] = {};
  if (!parseSha256(entry.sha256.c_str(), want)) return false;
  if (!hashRange(partition, entry.offset, entry.size, have)) return false;
  return std::memcmp(have, want, sizeof(have)) == 0;
}

// Erase + write one pack, block by block, through the shared policy. The caller has already
// verified the file; this only refuses ranges the policy rejects.
bool writePackAt(const esp_partition_t* partition, const char* path, const PackEntry& entry) {
  const auto verdict = partition_pack::validate(entry.offset, entry.size, entry.limit, partition->size);
  if (!verdict.ok()) {
    LOG_ERR("OTA", "pack %s refused: %s", entry.name.c_str(), partition_pack::problemName(verdict.problem));
    return false;
  }
  HalFile file;
  if (!Storage.openFileForRead("OTA", path, file) || !file) return false;
  if (file.fileSize() != entry.size) {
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
  while (position < entry.size) {
    if (position >= erasedUpTo) {
      const uint32_t eraseLen = partition_pack::eraseLengthAt(entry.size - position, kPackEraseBlockBytes);
      if (!partition_pack::eraseFits(entry.offset, position, eraseLen, entry.limit) ||
          esp_partition_erase_range(partition, entry.offset + position, eraseLen) != ESP_OK) {
        LOG_ERR("OTA", "pack %s erase failed at +0x%x", entry.name.c_str(), static_cast<unsigned>(position));
        file.close();
        return false;
      }
      erasedUpTo = position + eraseLen;
    }
    const uint32_t want = entry.size - position < kPackIoBytes ? entry.size - position
                                                               : static_cast<uint32_t>(kPackIoBytes);
    const int got = file.read(buffer.get(), want);
    if (got <= 0 || static_cast<uint32_t>(got) != want) {
      file.close();
      return false;
    }
    if (esp_partition_write(partition, entry.offset + position, buffer.get(), want) != ESP_OK) {
      LOG_ERR("OTA", "pack %s write failed at +0x%x", entry.name.c_str(), static_cast<unsigned>(position));
      file.close();
      return false;
    }
    position += want;
  }
  file.close();
  return true;
}

// One fetch that walks its own bounded shortlist and remembers the route that worked.
// Two tags, in the order the version implies: a shared `cpyos-X.Y.Z` release and a Plus-only
// `cpyos-plus-X.Y.Z` (see network/PackRelease.h). A 404 for the first is expected on one of
// the two shapes, so it is logged and the other tag is tried before giving up.
bool fetchSmall(const pack_release::Tags& tags, const char* asset, std::string& body, std::string& error) {
  const std::string advertised[2] = {pack_release::urlFor(tags.primary, asset),
                                     pack_release::urlFor(tags.fallback, asset)};
  body.clear();
  for (const std::string& url : advertised) {
    if (url.empty()) continue;
    const auto candidates = download_routes::buildGithubShortlist(
        url, g_preferredMirror, CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS,
        CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT, kMaxCandidates, kManifestTimeoutMs);
    for (const auto& candidate : candidates) {
      std::string probe;
      const uint32_t started = millis();
      const bool ok = HttpDownloader::fetchUrl(
          candidate.url,
          [&probe](const uint8_t* data, const size_t len) {
            if (probe.size() + len > kPackManifestBytes) return false;
            probe.append(reinterpret_cast<const char*>(data), len);
            return true;
          },
          "", "", {}, candidate.timeoutMs);
      if (ok && !probe.empty()) {
        g_preferredMirror = download_routes::mirrorPrefixForUrl(candidate.url, CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS,
                                                               CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT);
        LOG_INF("OTA", "pack manifest via %s in %u ms", candidate.url.c_str(), static_cast<unsigned>(millis() - started));
        body = probe;
        return true;
      }
      LOG_ERR("OTA", "pack manifest failed via %s after %u ms", candidate.url.c_str(),
              static_cast<unsigned>(millis() - started));
    }
  }
  error = "pack manifest unreachable";
  return false;
}

}  // namespace

std::string releaseTagBase(const char* version) { return pack_release::baseFromVersion(version); }

std::string packManifestUrl() {
  const pack_release::Tags tags = pack_release::tagsFor(currentVersion());
  if (tags.empty()) return {};
  return pack_release::urlFor(tags.primary, kPackManifestName);
}

bool fetchPackManifest(std::string& error) {
  // Both public entry points ask the guard first, so no path reaches the partition from a
  // PSRAM-stack task. `OtaPackWriteRefused` is reused rather than adding a code to the
  // shared fault table for one read site: the label ("OTA data pack … refused") already
  // names the subsystem, and it is the same rule being enforced.
  if (!memory::internalFlashAllowed(fault::Code::OtaPackWriteRefused)) {
    error = "packs: flash access refused (psram stack)";
    LOG_ERR("OTA", "pack manifest refused: this task stack is in PSRAM");
    return false;
  }
  g_packs.loaded = false;
  g_packs.count = 0;
  g_packs.coreTier.clear();
  const esp_partition_t* partition = dataPartition();
  if (partition == nullptr) {
    error = "no data partition";
    return false;
  }
  const pack_release::Tags tags = pack_release::tagsFor(currentVersion());
  if (tags.empty()) {
    error = "no release tag for this version";
    return false;
  }
  LOG_INF("OTA", "pack manifest: %s (fallback %s)", tags.primary.c_str(), tags.fallback.c_str());
  std::string body;
  if (!fetchSmall(tags, kPackManifestName, body, error)) return false;

  size_t cursor = 0;
  uint32_t previousEnd = 0;
  while (cursor < body.size()) {
    size_t newline = body.find('\n', cursor);
    if (newline == std::string::npos) newline = body.size();
    const std::string line = body.substr(cursor, newline - cursor);
    cursor = newline + 1;
    if (line.empty() || line[0] == '#') continue;
    if (g_packs.count >= kMaxPackEntries) {
      error = "too many packs";
      g_packs.count = 0;
      return false;
    }
    char asset[40] = {};
    unsigned offset = 0;
    unsigned size = 0;
    char shaText[72] = {};
    unsigned limit = 0;
    const int fields = std::sscanf(line.c_str(), "%39s %x %u %71s %x", asset, &offset, &size, shaText, &limit);
    const std::string name = asset;
    if (fields != 5 || !knownAssetName(name)) {
      error = "bad pack line: " + line.substr(0, 40);
      LOG_ERR("OTA", "pack manifest line refused: %s", error.c_str());
      g_packs.count = 0;
      return false;
    }
    for (size_t i = 0; i < g_packs.count; ++i) {
      if (g_packs.entries[i].name == name) {
        error = "duplicate pack " + name;
        g_packs.count = 0;
        return false;
      }
    }
    PackEntry& entry = g_packs.entries[g_packs.count];
    entry.name = name;
    entry.offset = offset;
    entry.size = size;
    entry.limit = limit;
    uint8_t digest[32] = {};
    if (!parseSha256(shaText, digest)) {
      error = "bad sha256 for " + name;
      g_packs.count = 0;
      return false;
    }
    entry.sha256 = shaText;
    // The same four refusals as Read Pico's writer, from the same owner: an unaligned
    // offset, a range past `limit` (the next pack), one outside the partition, or one that
    // covers the 12 factory bytes at +0x80000.
    const auto verdict = partition_pack::validate(entry.offset, entry.size, entry.limit, partition->size);
    if (!verdict.ok()) {
      error = name + ": " + partition_pack::problemName(verdict.problem);
      LOG_ERR("OTA", "pack manifest range refused: %s", error.c_str());
      g_packs.count = 0;
      return false;
    }
    if (!partition_pack::orderedAfter(previousEnd, entry.offset)) {
      error = name + ": out of order";
      g_packs.count = 0;
      return false;
    }
    previousEnd = verdict.eraseEnd;
    const std::string tier = tierFromAssetName(name);
    if (!tier.empty()) g_packs.coreTier = tier;
    ++g_packs.count;
  }
  if (g_packs.count == 0) {
    error = "empty pack manifest";
    return false;
  }
  g_packs.loaded = true;
  LOG_INF("OTA", "pack manifest: %u pack(s), core tier %s", static_cast<unsigned>(g_packs.count),
          g_packs.coreTier.empty() ? "-" : g_packs.coreTier.c_str());
  inspectPacks();
  return true;
}

const PackEntry* packEntries(size_t& count) {
  count = g_packs.count;
  return g_packs.entries;
}

PackStatus inspectPacks() {
  // A finished install stays "done" until the device restarts: the language-pack loader
  // caches the header it validated at boot, so re-reading would report the old pack and
  // flip a successful write back to "mismatch".
  if (g_packStatus.state == PackState::Done) return g_packStatus;

  PackStatus status;
  status.manifestChecked = g_packs.loaded;
  status.packCount = static_cast<uint32_t>(g_packs.count);
  status.expectedTier = g_packs.coreTier;

  // needsUpdate() runs init(), which refuses (and caches nothing) on a PSRAM-stack task.
  // A refusal is "unknown", never "stale": reporting stale would send the user to rewrite
  // a perfectly good pack because a render-task probe could not look.
  status.languagePackStale = i18n_pack::needsUpdate();
  status.languagePackKnown = i18n_pack::status() != i18n_pack::Validity::PsramStack;

  const system_core_font::Status core = system_core_font::status();
  const bool coreRefused = core.problem == system_core_font::Status::Problem::WrongTaskStack;
  status.installedTier = system_core_font::tierLabel();
  status.coreTierKnown = !coreRefused && std::strcmp(status.installedTier.c_str(), "unknown") != 0;

  if (!status.languagePackKnown || coreRefused) {
    status.state = PackState::NotChecked;
    status.error = "flash read refused (psram stack)";
  } else if (status.languagePackStale) {
    status.state = PackState::Mismatch;
    status.error = "language pack is not this image's";
  } else if (g_packs.loaded && !g_packs.coreTier.empty()) {
    // The manifest names the core this build publishes; the carrier tells what is installed.
    // An absent carrier is the app-only-OTA case and is exactly what must be fixed. An
    // untagged carrier cannot be compared by label -- its bytes are still checked at install.
    if (!core.carrierPresent) {
      status.state = PackState::Mismatch;
      status.error = "reading core is missing";
    } else if (status.coreTierKnown) {
      status.coreTierMatches = status.installedTier == status.expectedTier;
      status.state = status.coreTierMatches ? PackState::InSync : PackState::Mismatch;
      if (!status.coreTierMatches) status.error = "reading core tier differs";
    } else {
      status.state = PackState::InSync;
    }
  } else {
    status.state = PackState::InSync;
  }
  LOG_INF("OTA", "packs: state=%d i18n_stale=%d core=%s/%s manifest=%d", static_cast<int>(status.state),
          status.languagePackStale ? 1 : 0, status.installedTier.c_str(),
          status.expectedTier.empty() ? "-" : status.expectedTier.c_str(), status.manifestChecked ? 1 : 0);
  g_packStatus = status;
  return g_packStatus;
}

PackStatus packStatus() { return g_packStatus; }

bool installPacks(void (*progress)(size_t done, size_t total, void*), void* ctx, const bool* cancelFlag,
                  std::string& error) {
  // Erasing the data partition disables the cache for the duration of the call; on a task
  // whose stack lives in PSRAM that removes the caller's own stack mid-image and IDF
  // asserts. Hard rule: this runs on the UI/main task (or a worker created with an internal
  // stack, as PlusOtaActivity does). Refuse *before* touching anything.
  if (!memory::internalFlashAllowed(fault::Code::OtaPackWriteRefused)) {
    error = "packs: flash write refused (psram stack)";
    LOG_ERR("OTA", "pack write refused: this task stack is in PSRAM");
    return false;
  }
  const esp_partition_t* partition = dataPartition();
  if (partition == nullptr) {
    error = "no data partition";
    return false;
  }
  if (!g_packs.loaded) {
    if (!fetchPackManifest(error)) return false;
  }

  // Decide what has to be written before erasing anything: a download failure must leave
  // every working pack untouched. `total` counts download + write so the bar is monotonic.
  bool changed[kMaxPackEntries] = {};
  size_t pendingCount = 0;
  size_t pendingBytes = 0;
  for (size_t i = 0; i < g_packs.count; ++i) {
    changed[i] = !packUpToDate(partition, g_packs.entries[i]);
    if (changed[i]) {
      ++pendingCount;
      pendingBytes += g_packs.entries[i].size;
    }
  }
  LOG_INF("OTA", "packs: %u of %u need writing (%u B)", static_cast<unsigned>(pendingCount),
          static_cast<unsigned>(g_packs.count), static_cast<unsigned>(pendingBytes));
  if (pendingCount == 0) {
    g_packStatus = inspectPacks();
    g_packStatus.state = PackState::InSync;
    if (progress) progress(1, 1, ctx);
    return true;
  }

  g_packStatus.state = PackState::Applying;
  g_packStatus.error.clear();
  const size_t total = pendingBytes * 2;  // download + write
  size_t done = 0;
  size_t written = 0;

  for (size_t i = 0; i < g_packs.count; ++i) {
    if (!changed[i]) continue;
    const PackEntry& entry = g_packs.entries[i];
    if (cancelFlag != nullptr && *cancelFlag) {
      error = "cancelled";
      g_packStatus.state = PackState::Mismatch;
      g_packStatus.error = error;
      return false;
    }
    const std::string temp = std::string(kPackTempPrefix) + entry.name;
    Storage.ensureDirectoryExists("/.crosspoint");
    Storage.remove(temp.c_str());
    // Same two tags, same order as the manifest: whichever one carried the list carries the
    // blobs, and a device must not depend on the publisher having chosen its preferred shape.
    const pack_release::Tags tags = pack_release::tagsFor(currentVersion());
    const std::string advertised[2] = {pack_release::urlFor(tags.primary, entry.name.c_str()),
                                       pack_release::urlFor(tags.fallback, entry.name.c_str())};
    bool downloaded = false;
    for (const std::string& url : advertised) {
      if (downloaded || url.empty()) continue;
      const auto candidates = download_routes::buildGithubShortlist(
          url, g_preferredMirror, CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS,
          CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT, kMaxCandidates, kPackTimeoutMs);
      for (const auto& candidate : candidates) {
        const size_t base = done;
        // CallerOwned: this path already is a temp name, so the default would stage twice
        // (`<name>.part.part`) and report a FAT failure as a storage error (AGENTS §72).
        const auto res = HttpDownloader::downloadToFile(
            candidate.url, temp,
            [progress, ctx, base, total](const size_t got, const size_t) {
              if (progress) progress(base + got, total, ctx);
            },
            cancelFlag, "", "", {}, false, kPackTimeoutMs, HttpDownloader::Staging::CallerOwned);
        if (res == HttpDownloader::OK) {
          downloaded = true;
          g_preferredMirror = download_routes::mirrorPrefixForUrl(
              candidate.url, CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS, CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRROR_COUNT);
          break;
        }
        if (res == HttpDownloader::ABORTED) {
          Storage.remove(temp.c_str());
          error = "cancelled";
          g_packStatus.state = PackState::Mismatch;
          g_packStatus.error = error;
          return false;
        }
        LOG_ERR("OTA", "pack %s download failed via %s (%d)", entry.name.c_str(), candidate.url.c_str(),
                static_cast<int>(res));
      }
    }
    if (!downloaded) {
      Storage.remove(temp.c_str());
      error = "download failed: " + entry.name;
      g_packStatus.state = PackState::Failed;
      g_packStatus.error = error;
      return false;
    }
    done += entry.size;

    // Size + SHA-256 of the bytes on the card, before the first erase.
    uint8_t want[32] = {};
    uint8_t have[32] = {};
    parseSha256(entry.sha256.c_str(), want);
    if (!hashFile(temp.c_str(), entry.size, have) || std::memcmp(have, want, sizeof(have)) != 0) {
      Storage.remove(temp.c_str());
      error = "verification failed: " + entry.name;
      g_packStatus.state = PackState::Failed;
      g_packStatus.error = error;
      return false;
    }

    if (!writePackAt(partition, temp.c_str(), entry)) {
      Storage.remove(temp.c_str());
      error = "write failed: " + entry.name;
      g_packStatus.state = PackState::Failed;
      g_packStatus.error = error;
      return false;
    }
    written += entry.size;
    // Read back and re-hash: a write that "returned OK" but landed wrong is a failure,
    // not a warning -- the pack loader would reject it later, out of context.
    if (!hashRange(partition, entry.offset, entry.size, have) || std::memcmp(have, want, sizeof(have)) != 0) {
      Storage.remove(temp.c_str());
      error = "read-back mismatch: " + entry.name;
      g_packStatus.state = PackState::Failed;
      g_packStatus.error = error;
      LOG_ERR("OTA", "pack %s read-back mismatch at 0x%x", entry.name.c_str(), static_cast<unsigned>(entry.offset));
      return false;
    }
    recordStore(entry);  // best effort: installPacks re-hashes anyway
    Storage.remove(temp.c_str());
    if (progress) progress(done + written, total, ctx);
  }

  LOG_INF("OTA", "packs written: %u blob(s), %u B", static_cast<unsigned>(pendingCount),
          static_cast<unsigned>(written));
  g_packStatus = inspectPacks();
  g_packStatus.state = PackState::Done;
  g_packStatus.error.clear();
  if (progress) progress(total, total, ctx);
  return true;
}

}  // namespace plus_ota
