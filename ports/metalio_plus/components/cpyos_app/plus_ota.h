#pragma once

// Vendor OTA (CloudZao Burner) for the Metalio E-Ink4 Plus.
//
// Protocol (CloudZao protocol 1.1): POST
//   https://claw.cloudzao.cn/xiaozhi/api/partner/v1/updates/check
//   X-Resource-Key: <developer resource key>
//   Device-Id: <Wi-Fi station MAC>
//   X-OTA-Channel: test                  (only for the test channel)
//   {"chip_model_name":"esp32s3","board":{"type":"Metalio E-Ink4 Plus"},
//    "application":{"name":"脆皮鸭CPYOS"}}
//
// The partner API needs no secret: the request carries the public
// integrationId/firmwareId. The response's has_update means "a firmware
// exists", so the client compares firmware.version with the running app version
// itself.
//
// The firmware is downloaded to the card and then written by the same
// firmware_flash path the SD update page uses (validated image, inactive OTA
// slot, otadata switch), so OTA and SD update cannot drift apart.
//
// Data packs (`plus-packs.txt`) are a *separate* channel on purpose:
// CloudZao publishes one app image and no data partition, so a market update
// leaves the language pack, the emoji set, pinyin, hyphenation and the reading
// core from the previous build. The app then runs with stale packs, which
// shows up as silent English fallback, missing glyphs and tofu -- with nothing
// on screen saying why. Read Pico's OtaUpdater solves the same problem from a
// release manifest, but its manifests target ESP32-S3; this is the same idea
// against the Plus release assets, version-pinned to the running app.

#include <cstddef>
#include <cstdint>
#include <string>

namespace plus_ota {

enum class Channel : uint8_t { Stable = 0, Test = 1 };

// One row of plus-packs.txt, in partition order.
struct PackEntry {
  std::string name;    // release asset name, already target-scoped (`plus-…`)
  uint32_t offset = 0; // partition-relative
  uint32_t size = 0;
  std::string sha256;  // 64 lowercase hex characters
  uint32_t limit = 0;  // next pack's offset, or the partition end
};

// What the data-pack row shows. One enum, so the page cannot invent a state the
// writer does not have.
enum class PackState : uint8_t {
  NotChecked = 0,  // nothing decided yet: no manifest, or a flash read was refused
  InSync,          // the language pack matches this image (and any fetched manifest agrees)
  Mismatch,        // the language pack and/or a manifest entry is not what this build ships
  Applying,        // download + verify + write is running
  Done,            // packs written and verified; a restart picks them up
  Failed,          // last attempt failed; `error` names why
};

struct PackStatus {
  PackState state = PackState::NotChecked;
  bool languagePackStale = false;   // i18n_pack::needsUpdate()
  bool languagePackKnown = false;   // false when the read was refused (PSRAM stack)
  bool manifestChecked = false;     // plus-packs.txt was fetched and validated this session
  bool coreTierKnown = false;       // the installed carrier declares a tier
  bool coreTierMatches = false;     // ... and it is the tier this build publishes
  std::string installedTier;        // system_core_font::tierLabel(), "unknown" if untagged
  std::string expectedTier;         // from the manifest's cjk_core_<tier>.dat name
  uint32_t packCount = 0;           // entries in the last good manifest
  std::string error;                // ASCII technical text; never a credential
};

struct Info {
  bool ok = false;            // request + parse succeeded
  int http = 0;               // HTTP status (0 = transport failure)
  bool hasUpdate = false;     // remote version differs from the running one
  std::string version;
  std::string url;
  std::string firmwareName;
  std::string productName;
  std::string versionStatus;  // latest / test
  std::string remark;
  std::string firmwareId;
  std::string versionId;
  std::string error;          // human readable; NEVER contains the key
  size_t size = 0;
};

// False when this build has no developer resource key (OTA page stays explanatory).
bool configured();
// Running app version (esp_app_desc).
const char* currentVersion();
// "AA:BB:CC:DD:EE:FF" (cached).
const char* deviceId();
const char* boardName();   // "Metalio E-Ink4 Plus"
const char* chipName();    // "esp32s31"
const char* appName();     // "脆皮鸭CPYOS" (must match the firmware title)

// Blocking; call from a worker task (TLS + heap).
Info check(Channel channel);

// Stream `info.url` to `destPath` with progress (bytes so far, total).
bool download(const Info& info, const char* destPath,
              void (*progress)(size_t, size_t, void*), void* ctx, const bool* cancelFlag, std::string& error);

// Validate + write to the inactive OTA slot + switch otadata. Does NOT reboot.
bool install(const char* path, std::string& error);

// ---------------------------------------------------------------------------
// Data packs (plus-packs.txt)
// ---------------------------------------------------------------------------

// The manifest for *this* app version, not `latest`: packs are tied to the image's
// i18n key set and core tier, so another version's list would describe bytes this
// image rejects. Shape:
//   https://github.com/Yana-Hangabina/cpyos/releases/download/cpyos-plus-<base>/plus-packs.txt
// with <base> = the running version minus its device tag (0.8.6-e4p -> 0.8.6).
std::string packManifestUrl();
// The same derivation, visible for logs and tests (no network).
std::string releaseTagBase(const char* version);

// Fetch + validate the manifest. Blocking (TLS, heap): worker task only.
// Rejects a duplicate or unknown asset, an out-of-order or unaligned offset, a
// range that leaves the partition or its limit, and one that covers the 12
// reserved factory bytes -- all through partition_pack::validate().
bool fetchPackManifest(std::string& error);
// The entries from the last successful fetch (empty until then).
const PackEntry* packEntries(size_t& count);

// Local state only (no network): does the language pack match this image, and does
// the installed reading core carry the tier this build publishes?
//
// Reads internal flash, so it must run on the UI/main task; when it cannot (a
// PSRAM-stack caller) it reports NotChecked instead of a false "mismatch" -- a
// refused read is "unknown", never "absent".
PackStatus inspectPacks();
// The state most recently computed by inspectPacks()/installPacks().
PackStatus packStatus();

// Download, verify (size + SHA-256), write through esp_partition and read the range
// back. Packs already installed are skipped (record + re-hash of the partition).
//
// MUST run on the UI/main task: erasing the data partition disables the cache, and a
// PSRAM-stack caller would lose its own stack mid-image (the half-written pack is
// worse than no update). Refuses up front, with a fault code, instead of panicking.
// Does not touch NVS; the only file it writes is /.crosspoint/packs_installed.txt.
bool installPacks(void (*progress)(size_t done, size_t total, void*), void* ctx, const bool* cancelFlag,
                  std::string& error);

}  // namespace plus_ota
