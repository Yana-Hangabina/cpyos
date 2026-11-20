#include "plus_resources.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <SecureHttpClient.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <sys/stat.h>

#include "FontInstaller.h"
#include "SdCardFontRegistry.h"
#include "SdCardFontSystem.h"
#include "plus_ota.h"

#ifndef PLUS_RESOURCE_KEY
#define PLUS_RESOURCE_KEY ""
#endif

namespace plus_resources {
namespace {

constexpr const char* kBaseUrl = "https://admin.metalio.world/xiaozhi";
constexpr const char* kBindPath = "/api/firmware-resources/ota";
constexpr const char* kListPath = "/api/firmware-resources/push-resources/next";
constexpr const char* kAckPath = "/api/firmware-resources/push-resources";
constexpr const char* kSdKeyPath = "/.crosspoint/resource_key";
constexpr size_t kMaxListBodyBytes = 32768;
constexpr size_t kMaxResources = 48;
constexpr size_t kMaxFileNameBytes = 180;

std::string g_key;
std::string g_key_source = "none";
bool g_key_loaded = false;

const char* trimmedKey(const char* begin, size_t len) {
  while (len > 0 && (begin[len - 1] == '\n' || begin[len - 1] == '\r' || begin[len - 1] == ' ' ||
                     begin[len - 1] == '\t'))
    --len;
  size_t start = 0;
  while (start < len && (begin[start] == ' ' || begin[start] == '\t' || begin[start] == '\n' ||
                         begin[start] == '\r'))
    ++start;
  if (start >= len) return nullptr;
  static std::string value;
  value.assign(begin + start, len - start);
  return value.c_str();
}

const char* activeKey() {
  if (g_key_loaded) return g_key.c_str();
  g_key_loaded = true;

  const char* compiled = trimmedKey(PLUS_RESOURCE_KEY, std::strlen(PLUS_RESOURCE_KEY));
  if (compiled != nullptr && std::strncmp(compiled, "mpr_", 4) == 0) {
    g_key = compiled;
    g_key_source = "build";
    LOG_INF("RES", "using the compiled developer resource key (%u chars)", static_cast<unsigned>(g_key.size()));
    return g_key.c_str();
  }
  if (std::strlen(PLUS_RESOURCE_KEY) > 0) {
    LOG_ERR("RES", "ignoring PLUS_RESOURCE_KEY: not an mpr_ key");
  }

  if (Storage.exists(kSdKeyPath)) {
    HalFile f = Storage.open(kSdKeyPath, O_RDONLY);
    if (f) {
      char buf[192] = {0};
      const int n = f.read(buf, sizeof(buf) - 1);
      f.close();
      if (n > 0) {
        const char* sd = trimmedKey(buf, static_cast<size_t>(n));
        if (sd != nullptr && std::strncmp(sd, "mpr_", 4) == 0) {
          g_key = sd;
          g_key_source = "sd";
          LOG_INF("RES", "using the developer resource key from %s (%u chars)", kSdKeyPath,
                  static_cast<unsigned>(g_key.size()));
          return g_key.c_str();
        }
      }
    }
    LOG_ERR("RES", "ignoring %s: not an mpr_ key", kSdKeyPath);
  }
  return "";
}

std::string urlFor(const char* path) { return std::string(kBaseUrl) + path; }

void addCommonHeaders(freeink::SecureHttpClient& http) {
  http.addHeader("X-Resource-Key", activeKey());
  http.addHeader("Device-Id", plus_ota::deviceId());
  http.addHeader("Client-Id", plus_ota::deviceId());
  http.addHeader("Accept", "application/json");
  char ua[80];
  std::snprintf(ua, sizeof(ua), "CPYOS-Plus/%s", plus_ota::currentVersion());
  http.addHeader("User-Agent", ua);
}

std::string jsonError(const JsonDocument& doc, const char* fallback) {
  const char* msg = doc["msg"] | "";
  if (msg[0] != '\0') return msg;
  const char* error = doc["error"] | "";
  if (error[0] != '\0') return error;
  return fallback;
}

bool parseU64(const JsonVariantConst& v, uint64_t& out) {
  if (v.is<const char*>()) {
    const char* s = v.as<const char*>();
    if (s == nullptr || s[0] == '\0') return false;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(s, &end, 10);
    if (end == s) return false;
    out = static_cast<uint64_t>(value);
    return true;
  }
  if (v.is<uint64_t>()) {
    out = v.as<uint64_t>();
    return true;
  }
  if (v.is<int64_t>()) {
    const int64_t signed_value = v.as<int64_t>();
    if (signed_value < 0) return false;
    out = static_cast<uint64_t>(signed_value);
    return true;
  }
  return false;
}

std::string lower(std::string value) {
  for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

bool endsWith(const std::string& value, const char* suffix) {
  const size_t n = std::strlen(suffix);
  return value.size() >= n && lower(value.substr(value.size() - n)) == suffix;
}

std::string sanitizeComponent(std::string raw, const char* fallback) {
  const size_t slash = raw.find_last_of("/\\");
  if (slash != std::string::npos) raw.erase(0, slash + 1);
  std::string cleaned;
  cleaned.reserve(raw.size());
  for (unsigned char c : raw) {
    if (c < 0x20 || c == 0x7f) continue;
    if (std::strchr("/\\:*?\"<>|", c) != nullptr) {
      cleaned.push_back('_');
    } else {
      cleaned.push_back(static_cast<char>(c));
    }
  }
  while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '.')) cleaned.pop_back();
  while (!cleaned.empty() && (cleaned.front() == ' ' || cleaned.front() == '.')) cleaned.erase(cleaned.begin());
  if (cleaned.empty() || cleaned == "." || cleaned == "..") cleaned = fallback;
  if (cleaned.size() > kMaxFileNameBytes) {
    size_t cut = kMaxFileNameBytes;
    while (cut > 0 && (static_cast<unsigned char>(cleaned[cut]) & 0xc0) == 0x80) --cut;
    cleaned.resize(cut);
    while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '.')) cleaned.pop_back();
    if (cleaned.empty()) cleaned = fallback;
  }
  return cleaned;
}

std::string sanitizeFamily(const std::string& raw, const std::string& resource_id) {
  std::string family;
  const size_t dot = raw.find_last_of('.');
  const std::string stem = dot == std::string::npos ? raw : raw.substr(0, dot);
  for (unsigned char c : stem) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
      family.push_back(static_cast<char>(c));
    }
    if (family.size() >= 32) break;
  }
  if (family.empty()) {
    family = "Cloud";
    for (unsigned char c : resource_id) {
      if (std::isdigit(c)) family.push_back(static_cast<char>(c));
      if (family.size() >= 32) break;
    }
  }
  if (family.empty()) family = "CloudFont";
  if (!FontInstaller::isValidFamilyName(family.c_str())) family = "CloudFont";
  return family;
}

bool hasBookExtension(const std::string& name) {
  return endsWith(name, ".epub") || endsWith(name, ".txt") || endsWith(name, ".fb2") || endsWith(name, ".cbz") ||
         endsWith(name, ".xtc") || endsWith(name, ".md");
}

std::string appendBookExtension(std::string name, const std::string& format) {
  if (hasBookExtension(name)) return name;
  const std::string fmt = lower(format);
  if (fmt == "epub") return name + ".epub";
  if (fmt == "txt") return name + ".txt";
  return name;
}

std::string ensureDirectory(const char* path) {
  if (!Storage.exists(path)) Storage.ensureDirectoryExists(path);
  return path;
}

bool osPathIsSafe(const std::string& path) {
  return !path.empty() && path.size() < 240 && path[0] == '/' && path.find("..") == std::string::npos;
}

bool prepareBook(Item& item) {
  std::string file = sanitizeComponent(item.name.c_str(), "book");
  file = appendBookExtension(file, item.format.c_str());
  if (!hasBookExtension(file)) {
    item.state = ItemState::Unsupported;
    item.supported = false;
    return false;
  }
  ensureDirectory("/books");
  item.local_path = ("/books/" + file).c_str();
  item.supported = true;
  return osPathIsSafe(item.local_path.c_str());
}

bool prepareBadge(Item& item) {
  std::string file = sanitizeComponent(item.name.c_str(), "badge");
  if (file.find('.') == std::string::npos) file += ".png";
  ensureDirectory("/badges");
  item.local_path = ("/badges/" + file).c_str();
  item.supported = true;
  return osPathIsSafe(item.local_path.c_str());
}

bool prepareFont(Item& item) {
  std::string file = sanitizeComponent(item.name.c_str(), "font.ttf");
  std::string ext = extensionOf(file);
  if (ext.empty()) {
    file += ".ttf";
    ext = ".ttf";
  }
  if (ext != ".ttf" && ext != ".otf" && ext != ".cpfont") {
    item.state = ItemState::Unsupported;
    item.supported = false;
    return false;
  }
  const bool cpfont = ext == ".cpfont";
  const bool valid = cpfont ? FontInstaller::isValidCpfontFilename(file.c_str())
                            : FontInstaller::isValidVectorFontFilename(file.c_str());
  if (!valid) {
    file = cpfont ? "font.cpfont" : "font.ttf";
  }
  const std::string family = sanitizeFamily(item.display_name.empty() ? item.name.c_str() : item.display_name.c_str(),
                                             item.resource_id.c_str());
  FontInstaller installer(sdFontSystem.registry());
  if (!installer.ensureFamilyDir(family.c_str())) {
    item.state = ItemState::Unsupported;
    item.supported = false;
    return false;
  }
  char path[256] = {0};
  FontInstaller::buildFontPath(family.c_str(), file.c_str(), path, sizeof(path));
  if (!osPathIsSafe(path)) {
    item.state = ItemState::Unsupported;
    item.supported = false;
    return false;
  }
  item.local_path = path;
  item.supported = true;
  return true;
}

bool prepareItem(Item& item) {
  item.local_path.clear();
  item.supported = false;
  item.state = ItemState::Pending;
  if (item.task_id.empty() || item.name.empty() || item.download_url.empty()) return false;
  switch (item.type) {
    case Type::Book:
      return prepareBook(item);
    case Type::Badge:
      return prepareBadge(item);
    case Type::Font:
      return prepareFont(item);
    default:
      item.state = ItemState::Unsupported;
      return false;
  }
}

std::string hashFile(const char* path, bool& ok) {
  ok = false;
  HalFile file = Storage.open(path, O_RDONLY);
  if (!file) return {};
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  uint8_t buffer[4096];
  while (true) {
    const int n = file.read(buffer, sizeof(buffer));
    if (n < 0) {
      mbedtls_sha256_free(&ctx);
      file.close();
      return {};
    }
    if (n == 0) break;
    mbedtls_sha256_update(&ctx, buffer, static_cast<size_t>(n));
  }
  file.close();
  uint8_t digest[32];
  mbedtls_sha256_finish(&ctx, digest);
  mbedtls_sha256_free(&ctx);
  char hex[65];
  for (size_t i = 0; i < sizeof(digest); ++i) {
    std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
  }
  hex[64] = '\0';
  ok = true;
  return hex;
}

bool fileMatches(const Item& item) {
  if (item.local_path.empty() || !Storage.exists(item.local_path.c_str())) return false;
  HalFile file = Storage.open(item.local_path.c_str(), O_RDONLY);
  if (!file) return false;
  const uint64_t size = file.fileSize64();
  file.close();
  if (item.file_size != 0 && size != item.file_size) return false;
  if (item.sha256.empty()) return false;
  bool ok = false;
  const std::string actual = hashFile(item.local_path.c_str(), ok);
  return ok && actual == lower(item.sha256.c_str());
}

bool ackItem(const Item& item, std::string& error) {
  if (item.task_id.empty()) {
    error = "missing taskId";
    return false;
  }
  JsonDocument request;
  request["taskId"] = item.task_id.c_str();
  std::string payload;
  serializeJson(request, payload);

  freeink::SecureHttpClient http;
  http.setInsecure();
  http.setTimeout(20000);
  http.setFollowRedirects(2);
  http.setReuse(false);
  if (!http.begin(urlFor(kAckPath))) {
    error = "cannot open the acknowledgement endpoint";
    return false;
  }
  addCommonHeaders(http);
  http.addHeader("Content-Type", "application/json");
  const int status = http.sendRequest("DELETE", payload);
  const std::string body = http.getString();
  http.end();
  if (status < 200 || status >= 300) {
    error = "acknowledgement HTTP " + std::to_string(status);
    return false;
  }
  JsonDocument response;
  if (deserializeJson(response, body) != DeserializationError::Ok) {
    error = "bad acknowledgement response";
    return false;
  }
  const int code = response["code"] | -1;
  if (code != 0) {
    error = jsonError(response, "acknowledgement rejected");
    return false;
  }
  LOG_INF("RES", "acknowledged taskId=%s", item.task_id.c_str());
  return true;
}

std::string listError(const std::string& body, int status) {
  if (body.empty()) return status > 0 ? ("HTTP " + std::to_string(status)) : "no response";
  JsonDocument response;
  if (deserializeJson(response, body) != DeserializationError::Ok) {
    return "HTTP " + std::to_string(status);
  }
  return jsonError(response, "request rejected");
}

}  // namespace

bool configured() { return activeKey()[0] != '\0'; }
const char* keySource() { activeKey(); return g_key_source.c_str(); }
const char* keyValue() { return activeKey(); }
const char* deviceId() { return plus_ota::deviceId(); }
const char* currentVersion() { return plus_ota::currentVersion(); }

BindResult bindDevice() {
  BindResult result;
  if (!configured()) {
    result.error = "no developer resource key";
    return result;
  }

  // The resource and OTA services register this board under different strings.
  // Keep the resource payload here instead of borrowing the OTA display names.
  constexpr const char* kResourceBoard = "metalio-e-ink4-plus";
  constexpr const char* kResourceChip = "esp32s31";
  constexpr const char* kResourceApp = "cpyos";
  JsonDocument request;
  request["application"]["name"] = kResourceApp;
  request["application"]["version"] = plus_ota::currentVersion();
  request["board"]["type"] = kResourceBoard;
  request["board"]["mac"] = plus_ota::deviceId();
  request["chip_model_name"] = kResourceChip;
  std::string payload;
  serializeJson(request, payload);

  freeink::SecureHttpClient http;
  http.setInsecure();
  http.setTimeout(20000);
  http.setFollowRedirects(2);
  http.setReuse(false);
  if (!http.begin(urlFor(kBindPath))) {
    result.error = "cannot open the binding endpoint";
    return result;
  }
  addCommonHeaders(http);
  http.addHeader("Content-Type", "application/json");
  result.http = http.POST(payload);
  const std::string body = http.getString();
  http.end();
  LOG_INF("RES", "binding check: http=%d body=%u B", result.http, static_cast<unsigned>(body.size()));
  if (result.http != 200) {
    result.error = listError(body, result.http);
    return result;
  }

  JsonDocument response;
  if (deserializeJson(response, body) != DeserializationError::Ok) {
    result.error = "bad JSON from the binding service";
    return result;
  }
  const char* error = response["error"] | "";
  if (error[0] != '\0') {
    result.error = error;
    return result;
  }
  const JsonVariantConst activation = response["activation"];
  if (activation.is<JsonObjectConst>()) {
    const char* code = activation["code"] | "";
    const char* message = activation["message"] | "";
    if (code[0] != '\0') {
      result.code = code;
      result.message = message;
      // The documented activation.message is the binding entry (often a URL
      // line followed by the same code). Keep only the URL for the QR, never
      // the code, and never log the value.
      const std::string text(message);
      const size_t http = text.find("http://");
      const size_t https = text.find("https://");
      const size_t start = http == std::string::npos ? https : (https == std::string::npos ? http : std::min(http, https));
      if (start != std::string::npos) {
        size_t end = start;
        while (end < text.size() && text[end] != '\r' && text[end] != '\n' && text[end] != ' ' && text[end] != '\t') ++end;
        result.bind_url = text.substr(start, end - start);
      }
      result.ok = true;
      LOG_INF("RES", "binding code received (%u chars, url=%d)", static_cast<unsigned>(result.code.size()),
              result.bind_url.empty() ? 0 : 1);
      return result;
    }
  }
  result.ok = true;
  result.already_bound = true;
  LOG_INF("RES", "binding check returned no activation code (device may already be bound)");
  return result;
}

FetchResult fetchResources() {
  FetchResult result;
  if (!configured()) {
    result.error = "no developer resource key";
    return result;
  }

  PsramString body;
  freeink::SecureHttpClient http;
  http.setInsecure();
  http.setTimeout(30000);
  http.setFollowRedirects(2);
  http.setReuse(false);
  if (!http.begin(urlFor(kListPath))) {
    result.error = "cannot open the resource endpoint";
    return result;
  }
  addCommonHeaders(http);
  const auto sink = [&body](const uint8_t* data, const size_t len) {
    if (body.size() + len > kMaxListBodyBytes) return false;
    body.append(reinterpret_cast<const char*>(data), len);
    return true;
  };
  result.http = http.sendRequest("POST", nullptr, 0, sink);
  http.end();
  LOG_INF("RES", "resource list: http=%d body=%u B", result.http, static_cast<unsigned>(body.size()));
  if (result.http < 200 || result.http >= 300) {
    result.error = listError(std::string(body.c_str(), body.size()), result.http);
    return result;
  }
  if (body.empty()) {
    result.error = "empty resource response";
    return result;
  }

  JsonDocument response;
  if (deserializeJson(response, body.c_str(), body.size()) != DeserializationError::Ok) {
    result.error = "bad JSON from the resource service";
    return result;
  }
  result.business_code = response["code"] | -1;
  if (result.business_code != 0) {
    result.error = jsonError(response, "resource request rejected");
    return result;
  }
  const JsonVariantConst data = response["data"];
  if (data.isNull()) {
    result.ok = true;
    return result;
  }
  if (!data.is<JsonArrayConst>()) {
    result.error = "resource data is not an array";
    return result;
  }

  Items items;
  for (const JsonVariantConst object : data.as<JsonArrayConst>()) {
    if (!object.is<JsonObjectConst>()) continue;
    if (items.size() >= kMaxResources) break;
    Item item;
    const char* type = object["resourceType"] | "";
    const char* task = object["taskId"] | "";
    const char* name = object["name"] | "";
    const char* url = object["downloadUrl"] | "";
    if (type[0] == '\0' || task[0] == '\0' || name[0] == '\0' || url[0] == '\0') continue;
    if (std::strcmp(type, "BOOK") == 0) {
      item.type = Type::Book;
    } else if (std::strcmp(type, "BADGE") == 0) {
      item.type = Type::Badge;
    } else if (std::strcmp(type, "FONT") == 0) {
      item.type = Type::Font;
    } else {
      continue;
    }
    item.task_id = task;
    item.resource_id = object["resourceId"] | "";
    item.name = name;
    const char* display = object["resourceName"] | "";
    item.display_name = display[0] != '\0' ? display : name;
    item.content_type = object["contentType"] | "";
    item.community_type = object["communityResourceType"] | "";
    item.download_url = url;
    item.format = object["format"] | "";
    item.font_style = object["fontStyle"] | "";
    item.sha256 = object["sha256"] | "";
    parseU64(object["fileSize"], item.file_size);
    const int page_count = object["pageCount"] | 0;
    item.page_count = page_count;
    const int font_weight = object["fontWeight"] | 0;
    item.font_weight = font_weight;
    prepareItem(item);
    items.push_back(std::move(item));
  }
  result.ok = true;
  result.items = std::move(items);
  LOG_INF("RES", "resource list parsed: %u item(s)", static_cast<unsigned>(result.items.size()));
  return result;
}

TransferResult downloadAndAck(Item& item, const ProgressFn progress, void* ctx, const bool* cancel_flag) {
  TransferResult result;
  if (!item.supported || item.local_path.empty()) {
    if (!prepareItem(item)) {
      result.unsupported = true;
      result.error = "unsupported resource format";
      return result;
    }
  }
  if (item.sha256.empty()) {
    result.error = "the service did not provide sha256";
    return result;
  }

  if (!fileMatches(item)) {
    const std::string tmp = std::string(item.local_path.c_str()) + ".part";
    Storage.remove(tmp.c_str());
    HalFile file;
    if (!Storage.openFileForWrite("RES", tmp.c_str(), file)) {
      result.error = "cannot write the SD card";
      return result;
    }

    freeink::SecureHttpClient http;
    http.setInsecure();
    http.setTimeout(30000);
    http.setFollowRedirects(3);
    http.setAllowRedirectDowngrade(false);
    http.setReuse(false);
    http.setReserveFullRecord(true);
    http.setUserAgent("CPYOS-Plus/" + std::string(plus_ota::currentVersion()));
    if (!http.begin(item.download_url.c_str())) {
      file.close();
      Storage.remove(tmp.c_str());
      result.error = "invalid download URL";
      return result;
    }
    bool write_failed = false;
    uint64_t received = 0;
    const auto sink = [&](const uint8_t* data, const size_t len) {
      if (cancel_flag != nullptr && *cancel_flag) return false;
      if (file.write(data, len) != len) {
        write_failed = true;
        return false;
      }
      received += len;
      if (progress != nullptr) progress(static_cast<size_t>(received), static_cast<size_t>(item.file_size), ctx);
      return true;
    };
    const auto abort = [cancel_flag]() { return cancel_flag != nullptr && *cancel_flag; };
    const int status = http.GET(sink, abort);
    const bool complete = http.responseComplete();
    http.end();
    const bool close_ok = file.close();
    if (cancel_flag != nullptr && *cancel_flag) {
      Storage.remove(tmp.c_str());
      result.error = "cancelled";
      return result;
    }
    if (write_failed || !close_ok) {
      Storage.remove(tmp.c_str());
      result.error = "cannot write the SD card";
      return result;
    }
    if (status != 200) {
      Storage.remove(tmp.c_str());
      result.error = "download HTTP " + std::to_string(status);
      return result;
    }
    if (!complete) {
      Storage.remove(tmp.c_str());
      result.error = "incomplete download";
      return result;
    }
    if (item.file_size != 0 && received != item.file_size) {
      Storage.remove(tmp.c_str());
      result.error = "size mismatch";
      return result;
    }
    bool hash_ok = false;
    const std::string actual = hashFile(tmp.c_str(), hash_ok);
    if (!hash_ok || actual != lower(item.sha256.c_str())) {
      Storage.remove(tmp.c_str());
      result.error = "sha256 mismatch";
      return result;
    }
    if (!Storage.replaceFile(tmp.c_str(), item.local_path.c_str())) {
      Storage.remove(tmp.c_str());
      result.error = "cannot install the downloaded file";
      return result;
    }
    LOG_INF("RES", "saved taskId=%s -> %s (%llu B)", item.task_id.c_str(), item.local_path.c_str(),
            static_cast<unsigned long long>(received));
  } else {
    LOG_INF("RES", "reusing verified file for taskId=%s", item.task_id.c_str());
  }

  result.ok = true;
  std::string ack_error;
  if (!ackItem(item, ack_error)) {
    item.state = ItemState::SavedNotAcknowledged;
    result.error = ack_error;
    LOG_ERR("RES", "saved but acknowledgement failed: %s", ack_error.c_str());
    return result;
  }
  item.state = ItemState::Pending;
  result.acked = true;
  return result;
}

std::string formatBytes(const uint64_t bytes) {
  char buf[40];
  if (bytes < 1024) {
    std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
  } else if (bytes < 1024ull * 1024ull) {
    std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  }
  return buf;
}

const char* typeName(const Type type) {
  switch (type) {
    case Type::Book:
      return "BOOK";
    case Type::Badge:
      return "BADGE";
    case Type::Font:
      return "FONT";
    default:
      return "UNKNOWN";
  }
}

std::string extensionOf(const std::string& name) {
  const size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0) return {};
  return lower(name.substr(dot));
}

}  // namespace plus_resources
