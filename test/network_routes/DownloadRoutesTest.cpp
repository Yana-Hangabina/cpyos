// Host regression for the route-selection half of the download-speed fix.
//
// Everything here compiles the SHIPPED files, not copies: src/network/DownloadRoutes.cpp
// and the pure headers DownloadProbe.h / RouteMemory.h / CrossMuxEndpoints.h. The reason is
// the hazard this project has been bitten by repeatedly -- a harness that re-declares the
// thing under test can stay green while the shipped code is wrong.
//
// Three rules are pinned, and each is the only owner of its decision:
//   1. GitHub direct sorts after every mirror (it measured the slowest host that answered).
//   2. The probe picks by RTT, because device goodput is TCP_WND/RTT with a precompiled
//      lwIP window -- so a bytes/s measurement must never outvote a connect time.
//   3. A remembered route is kept across boots and dropped after kForgetAfterFailures.
#include "network/CrossMuxEndpoints.h"
#include "network/DownloadProbe.h"
#include "network/DownloadRoutes.h"
#include "network/RouteMemory.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace dr = download_routes;
namespace dp = download_probe;
namespace rm = route_memory;

static int checks = 0;
static int failures = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++checks;                                                           \
    if (!(cond)) {                                                      \
      std::printf("FAIL line %d: %s\n", __LINE__, #cond);               \
      ++failures;                                                       \
    }                                                                   \
  } while (0)

namespace {
const char* const kMirrors[] = {"https://gh-proxy.org/", "https://ghfast.top/", "https://gh-proxy.com/"};
constexpr size_t kMirrorCount = sizeof(kMirrors) / sizeof(kMirrors[0]);
const char* const kRaw = "https://raw.githubusercontent.com/Yana-Hangabina/cpyos/cpyos/site/fonts/NotoEmoji-Full.ttf";
const char* const kPages = "https://yana-hangabina.github.io/cpyos/fonts/manifest-v1.txt";

// Index of the first candidate carrying this label, or -1.
int firstWith(const std::vector<dr::Candidate>& list, const char* label) {
  for (size_t i = 0; i < list.size(); ++i) {
    if (list[i].label == label) return static_cast<int>(i);
  }
  return -1;
}
int lastWith(const std::vector<dr::Candidate>& list, const char* label) {
  int found = -1;
  for (size_t i = 0; i < list.size(); ++i) {
    if (list[i].label == label) found = static_cast<int>(i);
  }
  return found;
}
std::vector<dp::Timing> timings(std::vector<dp::Timing> in) { return in; }
}  // namespace

int main() {
  // ---------------------------------------------------------------- helpers
  CHECK(dr::isGithubHosted(kRaw));
  CHECK(dr::isGithubHosted("https://github.com/o/r/f.ttf"));
  CHECK(dr::isGithubHosted("https://objects.githubusercontent.com/x"));
  CHECK(!dr::isGithubHosted(kPages));

  {
    const std::string mirrored = std::string(kMirrors[0]) + kRaw;
    CHECK(dr::mirrorPrefixForUrl(mirrored, kMirrors, kMirrorCount) == kMirrors[0]);
    CHECK(dr::stripMirrorPrefix(mirrored, kMirrors, kMirrorCount) == kRaw);
    CHECK(dr::mirrorPrefixForUrl(kRaw, kMirrors, kMirrorCount).empty());
    CHECK(dr::stripMirrorPrefix(kRaw, kMirrors, kMirrorCount) == kRaw);
  }

  // ------------------------------------------------- shipped mirror list (2026-12-03)
  {
    using namespace CrossMuxEndpoints;
    CHECK(CPYOS_DOWNLOAD_MIRROR_COUNT == 6);
    // Order is fallback preference: it is what an unmeasured download uses, so the
    // measured-best host has to be first.
    CHECK(std::strcmp(CPYOS_DOWNLOAD_MIRRORS[0], "https://gh-proxy.org/") == 0);
    CHECK(mirrorsWellFormed());
    int dead = 0;
    int denied = 0;
    int origin = 0;
    for (size_t i = 0; i < CPYOS_DOWNLOAD_MIRROR_COUNT; ++i) {
      const std::string m = CPYOS_DOWNLOAD_MIRRORS[i];
      if (m.find("git.yylx.win") != std::string::npos) ++dead;
      if (m.find("ghproxy.homeboyc.cn") != std::string::npos) ++denied;
      if (m.find("github.com") != std::string::npos) ++origin;
      // A bare https://host/ only -- no path, no doubled slash, no scheme-less entry.
      CHECK(m.rfind("https://", 0) == 0);
      CHECK(m.size() > 8 && m[8] != '/');
      CHECK(m.find('/', 8) == m.size() - 1);
    }
    CHECK(dead == 0);    // no response to a prefixed GET
    CHECK(denied == 0);  // 403 on the prefixed form, so the drop is evidence-based
    CHECK(origin == 0);  // the canonical host is reached by the shortlist, not as a mirror
  }

  // ------------------------------------------------------- shortlist ordering
  // R2 is the self-owned origin but sits just before GitHub direct, not first:
  // measured on e4p the r2.dev dev URL crawls (0-2 KB per 13-15 s) and a trickle
  // resets the stalled counter, so leading with it pins the device to a dead route.
  const std::string kR2 = dr::r2AssetUrl(kRaw, kMirrors, kMirrorCount, CrossMuxEndpoints::CPYOS_ASSET_R2_BASE);
  CHECK(!kR2.empty());
  CHECK(kR2.rfind("/fonts/NotoEmoji-Full.ttf") != std::string::npos);
  // A firmware asset is not mirrored to R2, so it must not grow an R2 candidate.
  CHECK(dr::r2AssetUrl("https://github.com/o/r/releases/download/v/readpico-firmware.bin", kMirrors, kMirrorCount,
                       CrossMuxEndpoints::CPYOS_ASSET_R2_BASE).empty());

  {
    // preferred -> the two other mirrors -> r2 -> github.
    auto list = dr::buildGithubShortlist(kRaw, kMirrors[2], kMirrors, kMirrorCount, 5, 20000);
    CHECK(list.size() == 5);
    CHECK(list[0].label == "preferred");
    CHECK(list[0].url == std::string(kMirrors[2]) + kRaw);
    CHECK(list[1].label == "mirror");
    CHECK(list[1].url == std::string(kMirrors[0]) + kRaw);  // best mirror that isn't preferred
    CHECK(list[2].label == "mirror");
    CHECK(list[2].url == std::string(kMirrors[1]) + kRaw);
    CHECK(list[3].label == "r2");
    CHECK(list[3].url == kR2);
    CHECK(list[4].label == "github");                        // direct is LAST
    CHECK(list[4].url == kRaw);
    CHECK(list[0].timeoutMs == 20000);
  }

  {
    // The 2026-12-07 failure: with nothing remembered and the slot budget at 3,
    // the list was [mirror#1, r2, github] and the second-best mirror -- the only
    // one that delivered bytes from the device -- was never a candidate.
    auto list = dr::buildGithubShortlist(kRaw, "", kMirrors, kMirrorCount, 6, 8000);
    CHECK(list.size() == 5);
    CHECK(list[0].label == "mirror");
    CHECK(list[0].url == std::string(kMirrors[0]) + kRaw);
    CHECK(list[1].label == "mirror");
    CHECK(list[1].url == std::string(kMirrors[1]) + kRaw);
    CHECK(list[2].label == "mirror");
    CHECK(list[2].url == std::string(kMirrors[2]) + kRaw);
    CHECK(list[3].label == "r2");
    CHECK(list[4].label == "github");
  }

  {
    // A tight budget still prefers a mirror over r2/github, and stops at 3.
    auto list = dr::buildGithubShortlist(kRaw, "", kMirrors, kMirrorCount, 3, 8000);
    CHECK(list.size() == 3);
    CHECK(list[0].label == "mirror");
    CHECK(list[0].url == std::string(kMirrors[0]) + kRaw);
    CHECK(list[1].label == "mirror");
    CHECK(list[1].url == std::string(kMirrors[1]) + kRaw);
    CHECK(list[2].label == "mirror");
    CHECK(list[2].url == std::string(kMirrors[2]) + kRaw);
  }

  {
    auto list = dr::buildGithubShortlist(kRaw, "", kMirrors, kMirrorCount, 8, 6000, true);
    CHECK(list.size() == 5);  // 3 mirrors + r2 + github; advertised duplicates github
    CHECK(list[0].url == std::string(kMirrors[0]) + kRaw);
    CHECK(list[1].url == std::string(kMirrors[1]) + kRaw);
    CHECK(list[2].url == std::string(kMirrors[2]) + kRaw);
    CHECK(list[3].label == "r2");
    CHECK(list[4].url == kRaw);
  }

  {
    // THE ordering rule: no mirror may sit behind github direct, and R2 follows the
    // mirrors so a dead self-owned origin cannot shadow a healthy one.
    auto list = dr::buildGithubShortlist(kRaw, "", kMirrors, kMirrorCount, 0, 6000, true);
    const int github = firstWith(list, "github");
    const int r2 = firstWith(list, "r2");
    CHECK(github == lastWith(list, "mirror") + 2);
    CHECK(r2 == github - 1);
    for (size_t i = 0; i < list.size(); ++i) {
      if (list[i].label != "mirror") continue;
      CHECK(static_cast<int>(i) < github);
    }
  }

  {
    // With a preferred route the same rule holds for the *other* mirrors.
    auto list = dr::buildGithubShortlist(kRaw, kMirrors[0], kMirrors, kMirrorCount, 0, 6000, true);
    CHECK(list[0].label == "preferred");
    CHECK(firstWith(list, "github") == static_cast<int>(list.size()) - 1);
    CHECK(list.size() == 5);
  }

  {
    // maxCandidates=1: the one allowed route is the best mirror (never direct).
    auto list = dr::buildGithubShortlist(kRaw, "", kMirrors, kMirrorCount, 1, 8000);
    CHECK(list.size() == 1);
    CHECK(list[0].label == "mirror");
    CHECK(list[0].url == std::string(kMirrors[0]) + kRaw);
  }

  {
    // route_memory stores "direct GitHub won" as "-". buildGithubShortlist is the only
    // place that reads that token, so a caller never has to translate -- and never can
    // lose it, which is what would happen if "-" reached mirrorUrl() as a prefix.
    auto list = dr::buildGithubShortlist(kRaw, "-", kMirrors, kMirrorCount, 0, 8000, true);
    CHECK(list.size() == 5);
    CHECK(list[0].label == "github");
    CHECK(list[0].url == kRaw);
    CHECK(list[1].url == std::string(kMirrors[0]) + kRaw);
    CHECK(list[4].label == "r2");
    CHECK(firstWith(list, "github") == 0);
    for (const auto& candidate : list) {
      CHECK(candidate.url.rfind("https://", 0) == 0);
      CHECK(candidate.url.find("https://https://") == std::string::npos);
    }
    auto few = dr::buildGithubShortlist(kRaw, "-", kMirrors, kMirrorCount, 2, 8000);
    CHECK(few.size() == 2);
    CHECK(few[0].label == "github");
    CHECK(few[1].label == "mirror");
    auto fresh = dr::buildGithubShortlist(kRaw, "", kMirrors, kMirrorCount, 0, 8000, true);
    CHECK(fresh[0].label == "mirror");
    CHECK(fresh[3].label == "r2");
    CHECK(fresh[fresh.size() - 1].label == "github");
  }

  {
    // A non-GitHub URL is never mirror-prefixed or R2-mapped: there is nothing to strip.
    auto list = dr::buildGithubShortlist(kPages, "", kMirrors, kMirrorCount, 3, 8000);
    CHECK(list.size() == 1);
    CHECK(list[0].url == kPages);
  }

  {
    // An already-prefixed advertised URL collapses onto its origin, so the advertised
    // entry cannot re-add a second copy of the same route behind the mirrors.
    const std::string advertised = std::string(kMirrors[1]) + kRaw;
    auto list = dr::buildGithubShortlist(advertised, "", kMirrors, kMirrorCount, 8, 6000, true);
    int duplicates = 0;
    for (size_t i = 0; i < list.size(); ++i) {
      for (size_t j = i + 1; j < list.size(); ++j) {
        if (list[i].url == list[j].url) ++duplicates;
      }
    }
    CHECK(duplicates == 0);
    CHECK(list.size() == 5);  // 3 mirrors + r2 + github, advertised == mirror[1]
  }

  // ------------------------------------------- manifest shortlist: deliberately unchanged
  {
    auto list = dr::buildManifestShortlist(kPages, kRaw, kMirrors, kMirrorCount, 8000, 4);
    CHECK(list.size() == 4);
    CHECK(list[0].url == kPages);
    CHECK(list[0].label == "pages");
    CHECK(list[1].url == kRaw);
    CHECK(list[2].url == std::string(kMirrors[0]) + kRaw);
    CHECK(list[3].url == std::string(kMirrors[1]) + kRaw);
    CHECK(list[0].timeoutMs == 8000);
  }
  {
    auto list = dr::buildManifestShortlist(kPages, "", kMirrors, kMirrorCount, 8000, 4);
    CHECK(list.size() == 1);
    CHECK(list[0].url == kPages);
  }

  // ------------------------------------------------- legacy throughput comparator
  {
    // Kept green because it is now the *fallback* ordering, not dead code.
    std::vector<dp::Measurement> m(3);
    m[0] = {true, 1000, 500};
    m[1] = {false, 0, 0};
    m[2] = {true, 2000, 900};
    CHECK(dp::bestIndex(m) == 2);
    m[1] = {true, 2000, 100};
    CHECK(dp::bestIndex(m) == 1);  // equal goodput, faster first byte
    std::vector<dp::Measurement> none(2);
    CHECK(dp::bestIndex(none) == SIZE_MAX);
    std::vector<dp::Measurement> single = {{true, 0, 700}};
    CHECK(dp::bestIndex(single) == 0);
    CHECK(dp::bestIndex({}) == SIZE_MAX);
  }

  // ------------------------------------------------------- RTT-first selection
  {
    // The whole point of the rework: a route that streamed more bytes but connects
    // slower must LOSE. Under TCP_WND=5760 the bytes/s figure is a consequence of RTT,
    // so ranking on it re-ranks the symptom.
    auto set = timings({{true, 300, 0, 900000}, {true, 60, 0, 500000}});
    CHECK(dp::bestTimingIndex(set) == 1);
    // ... and the converse must be impossible: equal RTT falls through to first byte.
    set = timings({{true, 60, 900, 500000}, {true, 60, 100, 100}});
    CHECK(dp::bestTimingIndex(set) == 1);
    // Equal RTT and equal first byte: only then does goodput decide.
    set = timings({{true, 60, 100, 100}, {true, 60, 100, 4000}});
    CHECK(dp::bestTimingIndex(set) == 1);
    // An unmeasured first byte (0) loses to any measured one, never wins by being lowest.
    set = timings({{true, 60, 0, 0}, {true, 60, 4000, 0}});
    CHECK(dp::bestTimingIndex(set) == 1);
    // Unreachable routes lose to any reachable one, however fast they once looked.
    set = timings({{false, 5, 5, 900000}, {true, 900, 900, 10}});
    CHECK(dp::bestTimingIndex(set) == 1);
    // Nothing reachable -> no winner -> the caller falls back rather than picking a corpse.
    set = timings({{false, 0, 0, 0}, {false, 0, 0, 0}});
    CHECK(dp::bestTimingIndex(set) == SIZE_MAX);
    // Full tie keeps the shortlist's own order (measured-quality order), not the last one.
    set = timings({{true, 250, 0, 0}, {true, 250, 0, 0}});
    CHECK(dp::bestTimingIndex(set) == 0);
    set = timings({{true, 250, 0, 0}, {true, 250, 0, 0}, {true, 250, 0, 0}});
    CHECK(dp::bestTimingIndex(set) == 0);

    // ★ The band. Straight from the 2026-12-03 numbers: the working mirrors spanned
    // 0.26-0.29 s of connect time while their throughput spanned 49-266 KB/s. With a
    // strict connectMs this picks gh-proxy.com (67-88 KB/s) over gh-proxy.org
    // (160-266 KB/s) on a 5 ms difference -- the original bug, re-derived, and it would
    // have shipped green because every assertion above still holds.
    CHECK(dp::kRttTieMs == 80);
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 265u, 0u, 0u}, {true, 260u, 0u, 0u}}) == 0);
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 290u, 0u, 0u}, {true, 265u, 0u, 0u},
                                                      {true, 260u, 0u, 0u}}) == 0);
    // A route that is materially slower to connect still loses, band or no band: this is
    // the case the probe exists for.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 920u, 0u, 0u}, {true, 265u, 0u, 0u}}) == 1);
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 490u, 0u, 0u}, {true, 265u, 0u, 0u}}) == 1);
    // Band edges: exactly kRttTieMs apart is still a tie, one ms past it is not.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 340u, 0u, 0u}, {true, 260u, 0u, 0u}}) == 0);
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 341u, 0u, 0u}, {true, 260u, 0u, 0u}}) == 1);
    // Inside the band the next signal is first byte, then goodput -- both of which a
    // caller that sampled can supply, and neither of which a 5 ms connect difference may
    // override.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 265u, 1500u, 0u}, {true, 260u, 900u, 0u}}) == 1);
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 265u, 0u, 60000u}, {true, 260u, 0u, 200000u}}) == 1);
    // ... and a band-internal first-byte tie still falls back to list order.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 265u, 0u, 200000u}, {true, 260u, 0u, 200000u}}) == 0);

    CHECK(dp::bestTimingIndex(nullptr, 0) == SIZE_MAX);
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{}) == SIZE_MAX);
    // Budget constants are part of the contract with the Plus port's socket pool.
    CHECK(dp::kMaxProbedRoutes == 4);
    CHECK(dp::kRouteProbeBudgetMs > 0 && dp::kRouteProbeBudgetMs <= 3000);
    CHECK(dp::kProbePort == 443);
  }

  // --------------------------------------- the RTT band: 30 ms is not a faster route
  {
    // Straight out of the 2026-12-03 bench: the working mirrors spanned 0.26-0.29 s of
    // connect time while their throughput spanned 49-266 KB/s. So a connect time inside
    // kRttTieMs must NOT promote a later candidate -- the shortlist order, which is
    // quality order, decides. This is the assertion that keeps the fix from becoming a
    // regression that ranks gh-proxy.com (67-88 KB/s) above gh-proxy.org (160-266 KB/s)
    // because it happened to answer one frame sooner.
    CHECK(dp::kRttTieMs == 80);
    const dp::Timing org{true, 265u, 0u, 0u};    // shortlist index 0: best measured rate
    const dp::Timing com{true, 260u, 0u, 0u};    // 5 ms sooner, 3x slower
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{org, com}) == 0);
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{com, org}) == 0);
    // Exactly the band apart is still a tie; one ms past it is not.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 200u, 0u, 0u}, {true, 120u, 0u, 0u}}) == 0);
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 201u, 0u, 0u}, {true, 120u, 0u, 0u}}) == 1);
    // A materially slower preferred route does lose, which is what the band is for.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 400u, 0u, 0u}, {true, 260u, 0u, 0u}}) == 1);
    // raw.githubusercontent.com at 0.31-0.92 s against a 0.26 s mirror: the mirror wins.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 920u, 0u, 0u}, {true, 265u, 0u, 0u}}) == 1);
    // Inside the band, a caller that also sampled gets its goodput used -- the latency
    // measurement has explicitly run out of things to say.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 260u, 0u, 10u}, {true, 265u, 0u, 200u}}) == 1);
    // Three-way: the best route stays best even when a worse one connects marginally first.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{org, com, {true, 262u, 0u, 0u}}) == 0);
    // ghproxy.net: 0.49 s to connect and 18.4 s to first byte. Loses on both counts.
    CHECK(dp::bestTimingIndex(std::vector<dp::Timing>{{true, 490u, 18400u, 5000}, org}) == 1);
  }

  // --------------------------------------------------- probe target parsing
  {
    char host[dp::kMaxProbeHostBytes + 1] = {};
    uint16_t port = 0;
    CHECK(dp::probeTarget(kRaw, host, sizeof(host), port));
    CHECK(std::strcmp(host, "raw.githubusercontent.com") == 0);
    CHECK(port == 443);

    CHECK(dp::probeTarget("https://gh-proxy.org/https://raw.githubusercontent.com/o/r/x.ttf", host, sizeof(host),
                          port));
    CHECK(std::strcmp(host, "gh-proxy.org") == 0);

    CHECK(dp::probeTarget("https://example.com:8443/a/b", host, sizeof(host), port));
    CHECK(std::strcmp(host, "example.com") == 0 && port == 8443);

    CHECK(dp::probeTarget("https://user@example.com/a", host, sizeof(host), port));
    CHECK(std::strcmp(host, "example.com") == 0);

    CHECK(dp::probeTarget("https://example.com", host, sizeof(host), port));  // no path at all
    CHECK(std::strcmp(host, "example.com") == 0);

    CHECK(!dp::probeTarget("http://example.com/a", host, sizeof(host), port));
    CHECK(!dp::probeTarget("ftp://example.com/a", host, sizeof(host), port));
    CHECK(!dp::probeTarget("https://", host, sizeof(host), port));
    CHECK(!dp::probeTarget("https:///a", host, sizeof(host), port));
    CHECK(!dp::probeTarget("https://example.com:0/a", host, sizeof(host), port));
    CHECK(!dp::probeTarget("https://example.com:99999/a", host, sizeof(host), port));
    CHECK(!dp::probeTarget("https://example.com:notaport/a", host, sizeof(host), port));
    CHECK(!dp::probeTarget("", host, sizeof(host), port));
    // Over-long authority: refused, not truncated into probing a different host.
    const std::string longHost = "https://" + std::string(dp::kMaxProbeHostBytes + 1, 'a') + "/x";
    CHECK(!dp::probeTarget(longHost, host, sizeof(host), port));
    const std::string fitsHost = "https://" + std::string(dp::kMaxProbeHostBytes, 'a') + "/x";
    CHECK(dp::probeTarget(fitsHost, host, sizeof(host), port));
    // A caller's too-small buffer must not be written past.
    char tiny[4] = {'x', 'x', 'x', 'x'};
    CHECK(!dp::probeTarget(kRaw, tiny, sizeof(tiny), port));
    CHECK(tiny[3] == 'x');
    CHECK(!dp::probeTarget(kRaw, nullptr, sizeof(host), port));
  }

  // ------------------------------------------------------ route memory policy
  {
    CHECK(rm::kForgetAfterFailures == 2);
    CHECK(rm::kTtlSeconds == 7u * 24u * 3600u);

    rm::Memory empty;
    CHECK(!empty.known);
    CHECK(!rm::usable(empty, 1700000100u, true));

    bool changed = false;
    const rm::Memory first = rm::onSuccess(empty, "https://gh-proxy.org/", 1700000100u, changed);
    CHECK(changed);
    CHECK(first.known);
    CHECK(first.failures == 0);
    CHECK(first.savedAt == 1700000100u);
    CHECK(std::strcmp(first.route, "https://gh-proxy.org/") == 0);
    CHECK(rm::usable(first, 1700000200u, true));

    // Same route, clock unset: nothing changed, so no SD write.
    const rm::Memory again = rm::onSuccess(first, "https://gh-proxy.org/", 0u, changed);
    CHECK(!changed);
    CHECK(again.savedAt == first.savedAt);  // an unmeasurable clock must not erase a real one

    // A different route is a change even though the count was already clean.
    rm::Memory keep = first;
    keep.savedAt = 0;
    keep.failures = 0;
    keep.route[0] = '-';
    keep.route[1] = '\0';
    (void)rm::onSuccess(keep, "-", 0u, changed);
    CHECK(!changed);  // direct remembered as direct is not news

    // kForgetAfterFailures is consecutive and exact: 1 keeps, 2 drops.
    const rm::Memory once = rm::onFailure(first);
    CHECK(once.failures == 1);
    CHECK(rm::usable(once, 1700000200u, true));
    const rm::Memory twice = rm::onFailure(once);
    CHECK(twice.failures == rm::kForgetAfterFailures);
    CHECK(!rm::usable(twice, 1700000200u, true));
    // Saturating: a third failure cannot wrap the counter back into "usable".
    const rm::Memory thrice = rm::onFailure(twice);
    CHECK(thrice.failures == rm::kForgetAfterFailures);
    // A success clears the streak -- that is what "consecutive" has to mean here.
    const rm::Memory revived = rm::onSuccess(once, "https://gh-proxy.org/", 1700000300u, changed);
    CHECK(revived.failures == 0);
    CHECK(rm::usable(revived, 1700000400u, true));
    // A success on a *different* route resets the count and the timestamp together.
    const rm::Memory moved = rm::onSuccess(once, "https://ghfast.top/", 1700000400u, changed);
    CHECK(moved.failures == 0 && changed);
    CHECK(std::strcmp(moved.route, "https://ghfast.top/") == 0);

    // TTL: expired with a clock, never expired without one.
    const rm::Memory old = rm::onSuccess(empty, "https://gh-proxy.org/", 1700000100u, changed);
    CHECK(rm::usable(old, 1700000100u + rm::kTtlSeconds, true));
    CHECK(!rm::usable(old, 1700000100u + rm::kTtlSeconds + 1u, true));
    CHECK(rm::usable(old, 1700000100u + rm::kTtlSeconds + 1u, false));
    // Clock stepped backwards is not the route's fault.
    CHECK(rm::usable(old, 1600000000u, true));
    CHECK(!rm::clockLooksSet(100u));
    CHECK(rm::clockLooksSet(rm::kEpochSanity));
  }

  // --------------------------------------------- route memory record round trip
  {
    char buf[rm::kMaxRecordBytes + 1] = {};
    rm::Memory memory;
    memory.known = true;
    memory.savedAt = 1700000100u;
    memory.failures = 1;
    std::strncpy(memory.route, "https://gh-proxy.org/", sizeof(memory.route) - 1);
    CHECK(rm::serialize(memory, buf, sizeof(buf)));
    rm::Memory back;
    CHECK(rm::parse(buf, std::strlen(buf), back));
    CHECK(back.known && back.savedAt == memory.savedAt && back.failures == memory.failures);
    CHECK(std::strcmp(back.route, memory.route) == 0);

    // Direct is representable and survives the round trip.
    rm::Memory direct;
    direct.known = true;
    std::strncpy(direct.route, "-", sizeof(direct.route) - 1);
    CHECK(rm::serialize(direct, buf, sizeof(buf)));
    CHECK(rm::parse(buf, std::strlen(buf), back));
    CHECK(std::strcmp(back.route, "-") == 0);

    // Fail-closed rejections: a record we did not write must read as "no memory".
    const char* bad[] = {
        "",
        "route-v1\thttps://a/\t1700000100",                    // one column short
        "route-v1\thttps://a/\t1700000100\t0\textra",           // one column too many
        "route-v2\thttps://a/\t1700000100\t0",                  // wrong magic
        "route-v1\thttp://a/\t1700000100\t0",                   // not https
        "route-v1\thttps://a\t1700000100\t0",                   // no trailing slash
        "route-v1\thttps://a/b/\t1700000100\t0",                // a path is not a prefix
        "route-v1\thttps://a:b/\t1700000100\t0",                // a port is not a prefix
        "route-v1\thttps://u@a/\t1700000100\t0",                // userinfo
        "route-v1\t\t1700000100\t0",                            // empty route field
        "route-v1\thttps://a/\tnotanint\t0",                    // non-decimal timestamp
        "route-v1\thttps://a/\t1700000100\tx",                  // non-decimal failure count
        "route-v1\thttps://a/\t1700000100\t99",                 // failure count out of range
        "route-v1\thttps://a/\t1700000100\t0\nmore",            // trailing garbage
        "route-v1\thttps://a \t1700000100\t0",                  // space inside the route
    };
    for (const char* text : bad) {
      rm::Memory rejected;
      rejected.known = true;
      const bool ok = rm::parse(text, std::strlen(text), rejected);
      if (ok) std::printf("FAIL: accepted a bad record: %s\n", text);
      CHECK(!ok);
      CHECK(!rejected.known);
    }

    // A pre-SNTP timestamp reads as "no timestamp", not as an ancient route.
    const char* epochless = "route-v1\thttps://a/\t100\t0\n";
    CHECK(rm::parse(epochless, std::strlen(epochless), back));
    CHECK(back.savedAt == 0u);
    CHECK(back.known);
    CHECK(rm::usable(back, 1700000100u + rm::kTtlSeconds * 3u, true));
    // serialize refuses an unknown memory and a too-small buffer.
    rm::Memory unknown;
    CHECK(!rm::serialize(unknown, buf, sizeof(buf)));
    CHECK(!rm::serialize(memory, buf, 10));
    CHECK(rm::serialize(memory, buf, sizeof(buf)));
  }

  if (failures == 0) {
    std::printf("download routes: %d checks passed\n", checks);
    return 0;
  }
  std::printf("download routes: %d checks, %d failures\n", checks, failures);
  return 1;
}
