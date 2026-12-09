#pragma once

#include <cstddef>
#include <string>
#include <vector>

// Shared route planning for GitHub-hosted downloads (OTA releases, font packs).
// The mirror list is passed in so this module stays pure and host-testable;
// device callers pass CrossMuxEndpoints::CPYOS_DOWNLOAD_MIRRORS.
namespace download_routes {

struct Candidate {
  std::string label;
  std::string url;
  int timeoutMs = 0;
};

bool isGithubHosted(const std::string& url);
std::string stripMirrorPrefix(const std::string& url, const char* const* mirrors, size_t mirrorCount);
std::string mirrorPrefixForUrl(const std::string& url, const char* const* mirrors, size_t mirrorCount);

// Ordered, deduplicated shortlist for a single GitHub asset:
//   preferred route (the mirror that served the manifest)
//   -> up to two more mirrors in list order -- measured-quality order, see the .cpp
//   -> R2 (font packs only)
//   -> GitHub direct
//   -> the advertised URL
// With `includeAllMirrors` every mirror is listed (the OTA diagnostic path).
// GitHub direct sorts *after* the mirrors: on the 2026-12-03 bench it was the slowest
// host that still answered (1.3-7.7 KB/s vs 160-266 KB/s through gh-proxy.org), so
// treating it as the conservative default cost every unmeasured download a slow route.
//
// `preferredMirror` is a mirror prefix, the empty string (nothing remembered: use the
// order above), or "-" -- route_memory's stored spelling of "direct GitHub won", which
// puts the origin first and the mirrors behind it. Interpreting that token is this
// function's job alone; a caller that had to translate it would be a second owner.
// At most `maxCandidates` entries (0 = unlimited).
// R2 mirror of a font-pack asset: <base>/fonts/<basename>, derived only for URLs
// whose path contains /fonts/ (the packs), never for OTA/PDF assets. Empty when
// the asset name cannot be derived, so the caller simply keeps its old order.
std::string r2AssetUrl(const std::string& advertised, const char* const* mirrors, size_t mirrorCount,
                       const char* r2Base);

std::vector<Candidate> buildGithubShortlist(const std::string& advertised, const std::string& preferredMirror,
                                            const char* const* mirrors, size_t mirrorCount, size_t maxCandidates,
                                            int timeoutMs, bool includeAllMirrors = false);

// Ordered shortlist for the FEXT1 manifest: the configured URL (Pages), the
// raw GitHub copy, then one or two pass-through mirrors of the raw copy.
// Deliberately NOT reordered with buildGithubShortlist: the manifest is ~1 KB, so what
// decides it is first-byte latency (Pages 1.18 s, gh-proxy.org 0.96 s: a wash) and it is
// the one request in this flow whose answer is a list of URLs to fetch, which is a worse
// thing to take from a third-party mirror than the font file the mirror already serves.
std::vector<Candidate> buildManifestShortlist(const std::string& primary, const std::string& githubRaw,
                                              const char* const* mirrors, size_t mirrorCount, int timeoutMs,
                                              size_t maxCandidates = 4);

}  // namespace download_routes
