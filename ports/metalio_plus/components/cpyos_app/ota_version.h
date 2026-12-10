#pragma once

// Pure version policy for the CloudZao update check. The release tag carries a
// device suffix (pack_release::kDeviceTag = "-e4p") that is not a prerelease
// marker; test builds are `X.Y.Z-plus-testN-e4p`. Treating the device suffix as
// a prerelease made `0.8.9-e4p` compare as prerelease "e4p" against
// `0.8.9-plus-test2-e4p`'s "plus-test2-e4p", so a same-core stable never looked
// newer than the test build it replaced. Host-tested in ota_version_host_test.cpp.

#include <cctype>
#include <cstddef>
#include <string>

#include "network/PackRelease.h"

namespace plus_ota {

inline bool parseVersion(std::string text, int parts[4], std::string& prerelease) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.erase(text.begin());
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.pop_back();
  }
  const std::string deviceTag = pack_release::kDeviceTag;
  if (text.size() > deviceTag.size() &&
      text.compare(text.size() - deviceTag.size(), deviceTag.size(), deviceTag) == 0) {
    text.resize(text.size() - deviceTag.size());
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

inline bool versionIsNewer(const std::string& remote, const std::string& local) {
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

}  // namespace plus_ota