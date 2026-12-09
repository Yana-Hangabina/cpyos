#include "DownloadRoutes.h"

#include "CrossMuxEndpoints.h"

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

std::string r2AssetUrl(const std::string& advertised, const char* const* mirrors, const size_t mirrorCount,
                       const char* r2Base) {
  if (r2Base == nullptr || *r2Base == '\0') return {};
  const std::string origin = stripMirrorPrefix(advertised, mirrors, mirrorCount);
  // Pack assets only: .../site/fonts/<name>. Anything else (firmware, pdf, plugins)
  // is not mirrored to R2 and must keep the GitHub/mirror route.
  const size_t fonts = origin.find("/fonts/");
  if (fonts == std::string::npos) return {};
  std::string name = origin.substr(fonts + 7);
  if (name.empty() || name.find('/') != std::string::npos || name.find('?') != std::string::npos) return {};
  std::string base(r2Base);
  while (!base.empty() && base.back() == '/') base.pop_back();
  return base + "/fonts/" + name;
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
    // Two ordinary fallbacks, not one. Measured 2026-12-07 on e4p: with the
    // remembered route evicted, the shortlist was [gh-proxy.org, r2, github]
    // and all three failed (gh-proxy.org trickled, the r2.dev URL delivered
    // nothing, raw.githubusercontent answers no bytes in mainland China),
    // while mirror #2 (github.tbap.top) sustained 20-55 KB/s on the same file
    // and was never tried -- the slot budget had been spent on R2 and direct
    // before the list got that far. The full list stays reserved for the OTA
    // diagnostic; the ordinary ladder walks the measured-quality list.
    constexpr size_t kOrdinaryMirrorCount = 3;
    size_t mirrorSlots = (!preferredMirror.empty() && !preferDirect) ? 1 : 0;
    for (size_t i = 0; i < mirrorCount && mirrorSlots < kOrdinaryMirrorCount; ++i) {
      if (mirrors[i] == nullptr) continue;
      if (preferredMirror == mirrors[i]) continue;
      addUnique(out, "mirror", mirrorUrl(mirrors[i], origin), timeoutMs, maxCandidates);
      ++mirrorSlots;
    }
  }
  // The self-owned R2 origin sits just before GitHub direct, not first: measured on
  // e4p 2026-12-04 the r2.dev dev URL delivered 0-2 KB per 13-15 s while the same
  // object streamed at 138-474 KB/s to a Mac, and a chunk every few seconds resets
  // the stalled counter, so "first" would pin the device to a crawling route. R2
  // moves back to first once it is served from a custom domain (or behind a health
  // probe that proves it).
  addUnique(out, "r2", r2AssetUrl(origin, mirrors, mirrorCount, CrossMuxEndpoints::CPYOS_ASSET_R2_BASE),
            timeoutMs, maxCandidates);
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
