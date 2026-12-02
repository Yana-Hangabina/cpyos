#pragma once

#include <cstddef>
#include <cstring>
#include <string>

// Which release tag carries this build's data packs, and in what order to try.
//
// One owner because the two halves are written in different repositories: the device derives
// a tag from its own version string, and the release workflow decides the tag it publishes
// under. When they disagree, the device gets a 404, keeps the packs it already had, and says
// nothing useful -- which is how 0.8.8 shipped a Plus whose "update data packs" button could
// never succeed: it asked for `cpyos-plus-0.8.8/plus-packs.txt` while the assets lived in the
// shared `cpyos-0.8.8` release.
//
// Both publishing shapes are real, so both are tried:
//   * a shared two-device release, `cpyos-<base>` (every release since 0.8.1);
//   * a Plus-only tag, `cpyos-plus-<base>[-testN]`, still used for test builds.
// The device cannot know which shape published it, so it asks for the shape its own version
// implies first and the other second: a release published under the "wrong" tag is then
// reachable after one extra 404 instead of never.
//
// Pure (no Arduino, no ESP-IDF) so test/partition_pack_plan/ can compile the shipped rule.
namespace pack_release {

// The fork's release host. Spelled out here for the same reason the port's CMake spells it
// out for the PDF engine manifest: it is a property of this fork, not of the vendor API.
inline constexpr const char* kRepo = "https://github.com/Yana-Hangabina/cpyos";

// Every device-specific build appends its own tag; the release tag never carries one.
inline constexpr const char* kDeviceTag = "-e4p";

// Test builds publish `cpyos-plus-X.Y.Z-testN` while the app calls itself
// `X.Y.Z-plus-testN-e4p`, so the infix is rewritten before the version becomes a tag.
inline constexpr const char* kTestInfix = "-plus-test";
inline constexpr const char* kTestPrefix = "-test";

// Version minus device tag, with the test infix rewritten: `0.8.8-e4p` -> `0.8.8`,
// `0.4.0-plus-test1-e4p` -> `0.4.0-test1`. Empty when there is no version to speak of.
inline std::string baseFromVersion(const char* version) {
  std::string base = version != nullptr ? version : "";
  const size_t device = base.rfind(kDeviceTag);
  if (device != std::string::npos && device + std::strlen(kDeviceTag) == base.size()) {
    base.resize(device);
  }
  const size_t infix = base.find(kTestInfix);
  if (infix != std::string::npos) {
    base.replace(infix, std::strlen(kTestInfix), kTestPrefix);
  }
  return base;
}

// A test build is the one whose version carries the test infix; its base then reads
// `X.Y.Z-testN` and it publishes under a Plus-only tag.
inline bool isTestVersion(const char* version) {
  if (version == nullptr) return false;
  return std::string(version).find(kTestInfix) != std::string::npos;
}

// Tag names, without the repository or a trailing slash, so logs can name them directly.
struct Tags {
  std::string primary;
  std::string fallback;
  bool empty() const { return primary.empty(); }
};

inline Tags tagsFor(const char* version) {
  const std::string base = baseFromVersion(version);
  if (base.empty()) return {};
  const std::string shared = std::string("cpyos-") + base;
  const std::string plusOnly = std::string("cpyos-plus-") + base;
  if (isTestVersion(version)) return {plusOnly, shared};
  return {shared, plusOnly};
}

// `https://github.com/<fork>/cpyos/releases/download/<tag>/<asset>`
inline std::string urlFor(const std::string& tag, const char* asset) {
  return std::string(kRepo) + "/releases/download/" + tag + "/" + (asset != nullptr ? asset : "");
}

}  // namespace pack_release