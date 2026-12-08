#pragma once

#include "CrossPointSettings.h"

namespace CrossMuxEndpoints {

inline constexpr char GLOBAL_HOST[] = "crossmux.com";
inline constexpr char CHINA_HOST[] = "crossmux.cn";
inline constexpr char OTA_MANIFEST_FORMAT[] = "https://%s/api/ota/manifest?variant=%s%s&model=%s";
// CPYOS ships its own Read Pico releases. The release workflow writes this
// static GitHub-Pages manifest on every tag, so no server-side routing or
// query parsing is needed; it uses the same GitHub-release-shaped JSON that
// OtaUpdater already understands. Defined only for Read Pico environments
// (platformio.ini); other upstream targets keep the CrossMux endpoints.
// Mainland-China GitHub mirrors. The release manifest points at a mirror-prefixed
// release asset so older firmware (which cannot probe) also gets a fast path;
// 0.1.2+ strips the prefix and measures every candidate before downloading.
//
// This is the only mirror list. It is deliberately outside the CPYOS_OTA_MANIFEST_URL
// guard because the font-extension downloader needs it in development builds too;
// FontExtras used to keep a second copy there, and the two drifted the moment one
// of them gained an entry.
//
// Order = fallback preference, fastest-verified first. It matters whenever nothing
// was measured (first run, or a route list handed to a caller that does not probe),
// which is the case that was silently the common one until the font manifest
// started advertising a prefixed URL.
//
// Measured 2026-12-03 from the user's Mac on the same AP as the devices, `curl
// --noproxy '*'`, Range GET of CPYOSCJKCore.ttf, i.e. the *prefixed* form the device
// actually uses. Rates are host-side and therefore a floor for the device, whose
// throughput is set by RTT (lwIP TCP_WND 5760, precompiled on readpico, so
// goodput ~= 5760/RTT): gh-proxy.org 160-266 KB/s, github.tbap.top 154, ghfast.top
// 99-124, gh-proxy.com 67-88, gh.dpik.top 49, ghproxy.net 5.
//
// ★ Two entries were dropped, and the reason matters more than the list. An earlier
// round judged mirrors by fetching a **bare** URL through them, which is not a route
// any caller takes: a pass-through mirror only serves `<prefix><origin-url>`. That
// measurement mistake is exactly how working mirrors got labelled 403 and dead ones
// got kept. Everything below was checked in prefixed form.
//   - https://git.yylx.win/        no response at all to a prefixed Range GET: dead.
//   - https://ghproxy.homeboyc.cn/ 403 on the prefixed form too, so this time the
//     verdict is real rather than an artefact of asking the wrong question.
inline constexpr const char* CPYOS_DOWNLOAD_MIRRORS[] = {
    "https://gh-proxy.org/",    // 160-266 KB/s, and the lowest connect RTT of the set
    "https://github.tbap.top/", // 154 KB/s
    "https://ghfast.top/",      // 99-124 KB/s
    "https://gh-proxy.com/",    // 67-88 KB/s
    "https://gh.dpik.top/",     // 49 KB/s
    "https://ghproxy.net/",     // alive but 5 KB/s and 18 s to first byte: last, never preferred
};
inline constexpr size_t CPYOS_DOWNLOAD_MIRROR_COUNT =
    sizeof(CPYOS_DOWNLOAD_MIRRORS) / sizeof(CPYOS_DOWNLOAD_MIRRORS[0]);
#ifdef CPYOS_OTA_MANIFEST_URL
inline constexpr char CPYOS_OTA_URL[] = CPYOS_OTA_MANIFEST_URL;
// Same release manifest served by GitHub Pages. Used as a bounded fallback when
// the mirror-prefixed release URL is unreachable (the 0.6.0 failure mode was a
// hung gh-proxy connection that blocked the OTA check past its socket timeout).
inline constexpr char CPYOS_OTA_PAGES_URL[] = "https://yana-hangabina.github.io/cpyos/ota/readpico.json";
#endif
// Self-owned asset origin. R2 serves real Range (206) and is byte-identical to
// the GitHub copy (sha256 checked 2026-12-04); the device tries it first for font
// packs and falls back to the mirror ladder when it is unreachable or empty. Only
// /fonts/ paths are mapped: OTA and PDF assets do not live here.
inline constexpr char CPYOS_ASSET_R2_BASE[] = "https://pub-b063af9cf64d4c27af5402f9801af851.r2.dev";

inline constexpr char FONT_MANIFEST_FORMAT[] = "https://%s/api/assets/fonts/m%s-b%s/fonts.json";
inline constexpr char DICTIONARY_MANIFEST_FORMAT[] = "https://%s/api/assets/dictionaries/manifest?version=1&lang=%s";
inline constexpr char AIRPAGE_SUBDOMAIN[] = "airpage.";

constexpr const char* hostFor(const CrossPointSettings::ContentProfile profile) {
  switch (profile) {
    case CrossPointSettings::ContentProfile::Global:
      return GLOBAL_HOST;
    case CrossPointSettings::ContentProfile::China:
      return CHINA_HOST;
  }
  return GLOBAL_HOST;
}

// The other region's host, for the OTA retry in OtaUpdater (docs/07 F3). A
// single host is a single point of failure, and both serve the same manifest
// shape and the same firmware asset, so trying the other one costs one request
// and only happens after the first has failed.
constexpr const char* alternateHostFor(const CrossPointSettings::ContentProfile profile) {
  switch (profile) {
    case CrossPointSettings::ContentProfile::Global:
      return CHINA_HOST;
    case CrossPointSettings::ContentProfile::China:
      return GLOBAL_HOST;
  }
  return nullptr;
}

constexpr const char* otaVariantFor(const CrossPointSettings::ContentProfile profile) {
  switch (profile) {
    case CrossPointSettings::ContentProfile::Global:
      return "global";
    case CrossPointSettings::ContentProfile::China:
      return "cn";
  }
  return "global";
}

inline const char* host() { return hostFor(SETTINGS.contentProfile); }
inline const char* alternateHost() { return alternateHostFor(SETTINGS.contentProfile); }
inline const char* otaVariant() { return otaVariantFor(SETTINGS.contentProfile); }

// A mirror entry is a *prefix*, not a URL: DownloadRoutes::mirrorUrl and the site's
// manifest generator both concatenate it straight onto the origin URL. One missing
// trailing slash silently produces `https://gh-proxy.orghttps://...`, which fails at
// connect time and reads as "that mirror is dead". Say so at compile time instead.
constexpr bool mirrorsWellFormed() {
  for (size_t i = 0; i < CPYOS_DOWNLOAD_MIRROR_COUNT; ++i) {
    const char* m = CPYOS_DOWNLOAD_MIRRORS[i];
    if (m == nullptr) return false;
    const char* p = m;
    for (const char* want = "https://"; *want; ++want, ++p) {
      if (*p != *want) return false;
    }
    if (*p == '/' || *p == '\0') return false;  // empty authority
    while (*p != '\0' && *p != '/') ++p;
    if (*p != '/' || *(p + 1) != '\0') return false;  // must end at exactly one slash
  }
  return true;
}

static_assert(mirrorsWellFormed(), "every CPYOS_DOWNLOAD_MIRRORS entry must be https://host/");
static_assert(CPYOS_DOWNLOAD_MIRROR_COUNT == 6, "mirror set changed; re-measure the 2026-12-03 table above");

static_assert(hostFor(CrossPointSettings::ContentProfile::China) == CHINA_HOST);
static_assert(alternateHostFor(CrossPointSettings::ContentProfile::China) == GLOBAL_HOST);
static_assert(alternateHostFor(CrossPointSettings::ContentProfile::Global) == CHINA_HOST);
static_assert(hostFor(CrossPointSettings::ContentProfile::Global) == GLOBAL_HOST);

}  // namespace CrossMuxEndpoints
