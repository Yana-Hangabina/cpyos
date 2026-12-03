#include "DownloadRoutes.h"

#include <algorithm>
#include <cstring>

namespace download_routes {
namespace {

bool startsWith(const std::string& text, const char* prefix) {
  return prefix != nullptr && std::strncmp(text.c_str(), prefix, std::strlen(prefix)) == 0;
}

void addUnique(std::vector<Candidate>& candidates, const char* label, std::string url, const int timeoutMs,
               const size_t maxCandidates) {
  if (url.empty()) return;
  if (maxCandidates != 0 && candidates.size() >= maxCandidates) return;
  for (const auto& existing : candidates) {
    if (existing.url == url) return;
  }
  candidates.push_back({label != nullptr ? label : "", std::move(url), timeoutMs});
}

std::string mirrorUrl(const char* mirror, const std::string& origin) {
  if (mirror == nullptr || *mirror == '\0') return {};
  std::string url(mirror);
  if (url.back() != '/') url.push_back('/');
  url += origin;
  return url;
}

}  // namespace

bool isGithubHosted(const std::string& url) {
  return startsWith(url, "https://github.com/") || startsWith(url, "https://raw.githubusercontent.com/") ||
         startsWith(url, "https://objects.githubusercontent.com/");
}

std::string stripMirrorPrefix(const std::string& url, const char* const* mirrors, const size_t mirrorCount) {
  if (mirrors == nullptr) return url;
  for (size_t i = 0; i < mirrorCount; ++i) {
    if (startsWith(url, mirrors[i])) return url.substr(std::strlen(mirrors[i]));
  }
  return url;
}

std::string mirrorPrefixForUrl(const std::string& url, const char* const* mirrors, const size_t mirrorCount) {
  if (mirrors == nullptr) return {};
  for (size_t i = 0; i < mirrorCount; ++i) {
    if (startsWith(url, mirrors[i])) return mirrors[i];
  }
  return {};
}

std::vector<Candidate> buildGithubShortlist(const std::string& advertised, const std::string& preferredMirror,
                                            const char* const* mirrors, const size_t mirrorCount,
                                            const size_t maxCandidates, const int timeoutMs,
                                            const bool includeAllMirrors) {
  std::vector<Candidate> out;
  if (advertised.empty()) return out;
  const std::string origin = stripMirrorPrefix(advertised, mirrors, mirrorCount);
  if (!isGithubHosted(origin)) {
    addUnique(out, "direct", advertised, timeoutMs, maxCandidates);
    return out;
  }

  // The remembered route comes first, whichever shape it took. "-" is route_memory's
  // stored spelling of "direct GitHub was the fastest of them" and has to mean that here
  // too, or the memory that says "skip the mirrors" gets read as "no memory" -- the
  // single place that interprets it is this function, so no caller has to know the token.
  const bool preferDirect = preferredMirror == "-";
  if (!preferredMirror.empty() && !preferDirect) {
    addUnique(out, "preferred", mirrorUrl(preferredMirror.c_str(), origin), timeoutMs, maxCandidates);
  }
  if (preferDirect) addUnique(out, "github", origin, timeoutMs, maxCandidates);
  // Mirrors *before* GitHub direct, in list order. Until 2026-12-03 this function put
  // `github` at index 1, ahead of every untried mirror, on the assumption that the
  // canonical host is the safe default. Measured on the devices' own AP it is the
  // opposite: raw.githubusercontent.com delivers 1.3-7.7 KB/s where gh-proxy.org gives
  // 160-266 KB/s, and because the probe walks the shortlist and picks a winner, the
  // ordering only decides what a caller does when it does not probe -- which after the
  // font pack's kProbeMinBytes skip is most packs, and what any caller falls back to
  // when every probe fails. Direct GitHub as a default was the bug, not the safety net.
  if (includeAllMirrors && mirrors != nullptr) {
    for (size_t i = 0; i < mirrorCount; ++i) {
      addUnique(out, "mirror", mirrorUrl(mirrors[i], origin), timeoutMs, maxCandidates);
    }
  } else if (mirrors != nullptr) {
    // One ordinary fallback is enough for a normal download; the full list is
    // reserved for the explicit OTA diagnostic. List order is measured-quality order,
    // so this picks the best mirror that is not the one already tried as `preferred`.
    for (size_t i = 0; i < mirrorCount; ++i) {
      if (mirrors[i] == nullptr) continue;
      if (preferredMirror == mirrors[i]) continue;
      addUnique(out, "mirror", mirrorUrl(mirrors[i], origin), timeoutMs, maxCandidates);
      break;
    }
  }
  if (!preferDirect) addUnique(out, "github", origin, timeoutMs, maxCandidates);

  addUnique(out, "advertised", advertised, timeoutMs, maxCandidates);
  return out;
}

std::vector<Candidate> buildManifestShortlist(const std::string& primary, const std::string& githubRaw,
                                              const char* const* mirrors, const size_t mirrorCount,
                                              const int timeoutMs, const size_t maxCandidates) {
  std::vector<Candidate> out;
  addUnique(out, "pages", primary, timeoutMs, maxCandidates);
  addUnique(out, "raw", githubRaw, timeoutMs, maxCandidates);
  if (!githubRaw.empty() && isGithubHosted(githubRaw) && mirrors != nullptr) {
    // Two mirrors are enough; a dead Pages/raw path is already two attempts.
    for (size_t i = 0; i < mirrorCount && i < 2; ++i) {
      addUnique(out, "mirror", mirrorUrl(mirrors[i], githubRaw), timeoutMs, maxCandidates);
    }
  }
  return out;
}

}  // namespace download_routes
