#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "booksource/PsramAllocator.h"

// CloudZao third-party firmware resource API for the Metalio E-INK4 Plus.
//
// The four endpoints and their wire contract are documented at
// https://burner.cloudzao.com/zh/ota-docs (protocol 1.0, 2026-11-16):
//   POST   /xiaozhi/api/firmware-resources/ota
//   POST   /xiaozhi/api/firmware-resources/push-resources/next
//   DELETE /xiaozhi/api/firmware-resources/push-resources
// The developer key is sent as X-Resource-Key; it is never logged. The key is
// read from PLUS_RESOURCE_KEY (injected from the gitignored
// plus_resource_key.local) or, when that is absent, from
// /.crosspoint/resource_key on the SD card. The OTA key is a different header
// (X-OTA-Key) and is deliberately not reused here.

namespace plus_resources {

enum class Type : uint8_t { Unknown = 0, Book, Badge, Font };
enum class ItemState : uint8_t { Pending = 0, Unsupported, SavedNotAcknowledged };

using PsramString = jjwxc::PsramString;

struct Item {
  Type type = Type::Unknown;
  ItemState state = ItemState::Pending;
  PsramString task_id;
  PsramString resource_id;
  PsramString name;          // filename from the service
  PsramString display_name;  // resourceName when present
  PsramString content_type;
  PsramString download_url;  // signed URL: never log it
  PsramString format;
  PsramString font_style;
  PsramString sha256;
  PsramString local_path;
  uint64_t file_size = 0;
  int page_count = 0;
  int font_weight = 0;
  bool supported = false;
};

using Items = std::vector<Item, jjwxc::PsramAllocator<Item>>;

struct BindResult {
  bool ok = false;
  bool already_bound = false;
  int http = 0;
  std::string code;     // six digits, string on purpose (leading zero)
  std::string message;  // activation.message, may contain a URL/newlines
  std::string bind_url; // first http(s):// line of message; never logged
  std::string error;    // human readable; never contains the key
};

struct FetchResult {
  bool ok = false;
  int http = 0;
  int business_code = 0;
  std::string error;
  Items items;
};

struct TransferResult {
  bool ok = false;
  bool acked = false;
  bool unsupported = false;
  std::string error;
};

using ProgressFn = void (*)(size_t done, size_t total, void* ctx);

// True when a key with the mpr_ prefix is available. Reading the key never
// prints its value; only the source and length are logged.
bool configured();
const char* keySource();

const char* deviceId();
const char* currentVersion();

// Blocking; call from a worker task. The caller must ensure the STA link.
BindResult bindDevice();
// Blocking; call from a worker task.
FetchResult fetchResources();
// Downloads to the item's validated local path, verifies size + SHA-256,
// atomically installs the file, then acknowledges the task. A file that is
// already present and verified is acked without downloading again.
TransferResult downloadAndAck(Item& item, ProgressFn progress, void* ctx, const bool* cancel_flag);

std::string formatBytes(uint64_t bytes);
const char* typeName(Type type);  // "BOOK" / "BADGE" / "FONT"
std::string extensionOf(const std::string& name);

}  // namespace plus_resources
