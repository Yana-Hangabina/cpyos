# OTA data-pack updates

The app image and the data partition used to drift apart: app-only OTA left the
language/web/emoji/pinyin/hyphen packs at the previous release, and a language
pack built for a different key set was rejected wholesale, so every packed
language fell back to English until the user did a full flash.

This change makes app-only OTA safe and lets the device update the data packs
itself.

## 1. Language packs are prefix-compatible

`gen_i18n.py` bakes `I18N_KEY_PREFIX_SIGNATURES[]` into `I18nKeys.h`:

```
I18N_KEY_PREFIX_SIGNATURES[n] = FNV-1a over the first n key names
```

The loader accepts a pack when:

- its key count is **greater** than the image → rejected (the pack is newer than
  the app and positional offsets would be wrong);
- its key count equals the image → the full key signature must match;
- its key count is smaller → its signature must equal the prefix signature for
  that count.

When an older pack is accepted, keys the pack does not contain resolve to the
English table at the same index. Existing translations keep working; only the
newly added strings show English until a pack update arrives. `contentSignature`
is logged but no longer rejects a pack: translation text is content, not schema.

**Rule for future development: append new keys at the end of the YAML files.**
Do not delete, rename or reorder existing keys; a reorder changes the prefix and
will fall back to English until a full pack update. (The pack updater below can
also repair that.)

Tests: `src/i18n_pack/run_i18n_pack_test.sh` (host) covers prefix-compatible
headers and edited text with an unchanged key set.

## 2. OTA updates the data packs

`OtaUpdater` now reads a flat manifest next to the release manifest:

```
readpico-packs.txt
# asset offset size sha256 limit
pinyin.dat 0x000000 349500 <sha256> 0x056000
web_pack.dat 0x056000 157876 <sha256> 0x090000
hyphen.dat 0x090000 351756 <sha256> 0x100000
i18n_pack.dat 0x100000 334398 <sha256> 0x160000
emoji.dat 0x160000 126544 <sha256> 0x180000
```

Offsets are relative to the spiffs partition; `limit` is the next pack’s offset
or the partition end. The device rejects a range that is unaligned, overlaps the
factory bytes at `+0x80000`, or whose erase would cross `limit`.

For every changed pack the updater:

1. hashes the current partition bytes and skips unchanged blobs;
2. downloads the new blob to `/.crosspoint/ota_<asset>`;
3. verifies size and SHA-256 before erasing anything;
4. erases/writes in 4 KiB chunks, never past `limit`;
5. reads the range back and compares SHA-256 again.

App OTA writes the app image first, then the packs, and only selects the new app
slot after both succeed. If a pack download fails but the app image is complete,
the app update proceeds (the new app tolerates the old pack); if a pack write
fails, the new app is not selected. A power loss during a pack write leaves a
rejected pack and English fallback, recoverable by running Check updates again.

`OtaUpdateActivity` also offers a **packs-only** update: when the app version is
current but `readpico-packs.txt` has different blobs, Check updates shows
"语言与资源包" and updates only the partition. This is the transition path from
0.5.0, and the retry path after a failed pack write.

## 3. Release pipeline

`scripts/generate_pack_manifest.py` turns `build/data_manifest.txt` into
`build/readpico-packs.txt`. The release bundle must:

1. run it after `generate_data_manifest.py`;
2. copy `readpico-packs.txt` to the release output (so sibling URLs work on
   GitHub and on Pages);
3. copy it to `_site/ota/readpico-packs.txt` in `build_cpyos_site.py` (for the
   Pages-hosted OTA manifest);
4. include it in `SHA256SUMS`.

The device derives the pack manifest URL from the selected firmware URL by
replacing the last path segment with `readpico-packs.txt`, so it uses the same
mirror that served the app image. If the pack manifest is missing (a release
from before this change), app OTA proceeds without touching the data partition.

Route preference (0.6.2): the release manifest tries GitHub direct first, then
gh-proxy, Pages and ghfast, each with its own 6–8 s timeout. Firmware download
probes only GitHub direct, the mirror that served the manifest, and the
advertised URL (three probes, 4 s each); the seven-mirror sweep remains only in
the `OTAPROBE` diagnostic. The pack manifest starts on the manifest's route and
falls back to Pages/ghfast/gh-proxy only if that request fails. Routine "already
up to date" checks therefore spend seconds, not a minute, on a network where
most mirrors are blocked.


Update (0.8.3, 2026-11-27) -- one mirror list, one probe, and the pack
installer joined both:

* `CrossMuxEndpoints.h`'s `CPYOS_DOWNLOAD_MIRRORS` is now **the** list (eight
  entries after `ghproxy.homeboyc.cn` was added) and is no longer
  `#ifdef CPYOS_OTA_MANIFEST_URL`-scoped. `src/FontExtras.cpp` previously kept a
  private seven-entry copy, which is exactly the drift this file warns about;
  `mirrorList()` reads the shared array.
* The sampling loop that used to be inlined in `OtaUpdater::selectFastestDownloadUrl`
  moved to `src/network/DownloadProbe.{h,cpp}`. `download_probe::selectUrl()` is
  the only speed probe in the tree: it fetches the first 32 KiB of each candidate
  through `HttpDownloader::probeUrl`, ranks by measured bytes/second with
  first-byte latency as the tie-break, and returns the winner. Both OTA firmware
  and font packs call it.
* `FontExtras` probes only for packs of 512 KiB or more with more than one route
  available, then rotates the winner to the front and installs through the normal
  single-attempt path. Under that size, three TLS handshakes cost more than the
  transfer saves.

Why not `ping`: these are HTTP proxies, and an ICMP round trip does not measure
what the device pays for. RTT ignores TCP setup, TLS handshake, the mirror's own
origin fetch, and its bandwidth cap -- several of these mirrors deliberately
throttle or drop ICMP, and a low-RTT mirror that is capped at 40 KB/s loses to a
200 ms mirror streaming at 400 KB/s. `probeUrl` measures the actual goodput on
the actual endpoint, is bounded (32 KiB, per-candidate timeout, and the caller
already stops on cancel), and reuses the TLS path the download will use.

**This paragraph is superseded by the 2026-12-04 update below, and it was wrong in
one specific way.** It correctly rejects *ICMP*, and it correctly warns that RTT alone
cannot rank mirrors -- but it then concluded that only a goodput sample can decide, and
that conclusion is what made route discovery cost four to eleven seconds per candidate.
The device's own ceiling is what breaks the argument: `CONFIG_LWIP_TCP_WND_DEFAULT=5760`
with lwIP precompiled on readpico, so throughput is `5760 / RTT` no matter what a mirror
could send. A TCP connect measures that directly and costs no handshake.


Update (0.8.8+, 2026-12-04) -- route selection measured, not sampled:

* Re-benched from the user's Mac on the devices' own AP with `curl --noproxy '*'`,
  Range GETs of `CPYOSCJKCore.ttf`, in the **prefixed** form the device actually uses.
  Connect / TLS / first-byte / rate: `raw.githubusercontent.com` 0.31-0.92 / 0.70-1.57 /
  1.0-2.2 s / **1.3-7.7 KB/s**; Pages 0.12 / 0.24 / 1.18 / 8.8; `github.com` release
  direct 0.31 / 4.23 / 5.79 / 6.0; `gh-proxy.org` 0.26-0.27 / 0.51-0.62 / 0.96 /
  **160-266**; `github.tbap.top` 0.29 / 0.57 / 1.34 / 154; `ghfast.top` 0.29 / 0.85 /
  1.83 / 99-124; `gh-proxy.com` 0.26 / 0.83 / 1.65 / 67-88; `gh.dpik.top` 0.29 / 0.71 /
  2.18 / 49; `ghproxy.net` 0.49 / 0.72 / 18.4 / 5. `git.yylx.win` never answered;
  `ghproxy.homeboyc.cn` answered 403.
* ★ Both drops were re-derived. An earlier round judged mirrors by fetching a **bare**
  URL through them, which is not a route any caller takes -- a pass-through mirror serves
  `<prefix><origin-url>` and nothing else. That is how working mirrors got labelled 403
  and dead ones got kept. 403 observed only on a bare URL is not evidence.
* `CPYOS_DOWNLOAD_MIRRORS` is now six entries in measured-quality order and carries
  `static_assert(mirrorsWellFormed())` plus a count assertion, so a missing trailing slash
  (which silently yields `https://hosthttps://…`) stops being a field bug.
* `buildGithubShortlist` puts GitHub **direct behind every mirror**. It used to sit at
  index 1, ahead of all untried routes, on the assumption that the canonical host is the
  safe default; it is the slowest host that still answers. `"-"` (route_memory's token for
  "direct won") is interpreted in that one function, so no caller has to know it.
* `download_probe::selectUrl()` keeps its signature -- so `OtaUpdater` and `FontExtras`
  got this without either call site changing -- and now measures first: parallel
  non-blocking TCP connects to at most `kMaxProbedRoutes`=4 candidates inside a
  `kRouteProbeBudgetMs`=2500 ms window, one `select()`, zero handshakes, ranked by
  `bestTimingIndex` (reachable, then connectMs, then firstByteMs, then bytes/s, then list
  order). Only the winner is handshaked. The 32 KiB sampling loop is retained strictly as
  the fallback: a shortlist longer than the socket budget (the `OTAPROBE` sweep), or a
  round in which no socket could be opened and no route answered.
* ★ What connect time cannot decide: among the five working mirrors the connect times span
  0.26-0.29 s while throughput spans 49-266 KB/s. A bandwidth cap inside a mirror is
  invisible to a handshake. The probe therefore eliminates the two classes that cost
  seconds (direct GitHub, and a dead or stalling mirror) and does not rank the good ones;
  that ranking comes from `src/network/RouteMemory.{h,cpp}`, which remembers the route that
  actually delivered a whole pack, keeps it across boots under a 7-day TTL, and drops it
  after 2 consecutive failures. Cheap probe picks the field, evidence over sessions picks
  the winner.
* `scripts/build_font_extras_manifest.py --url-prefix https://mirror/` now prefixes the
  pack URLs in the published FEXT1 manifest. No column is added, so firmware already in
  the field parses it unchanged -- which is the entire point: it is the only speed fix that
  reaches devices that will never be updated. `site/fonts/manifest-v1.txt` is regenerated
  with `https://gh-proxy.org/`; `size` and `sha256` still describe the unmodified file.
  This makes the font manifest agree with the OTA manifest, which `build_cpyos_site.py`
  has been pointing at a mirror-prefixed release asset for that reason all along.
* Gates: `test/network_routes/run_download_routes_test.sh` (205 + 64 checks, 17 mutations),
  `test/network_routes/run_download_probe_compile_test.sh` (per-TU compile for host x2 plus
  xtensa/riscv32), `test/font_manifest_prefix/run_url_prefix_test.sh` (7 mutations over the
  generator and the published file).

Concrete release-side changes (in the public tree, at release time):

```python
# scripts/build_cpyos_release.py, after data_rows is populated
import subprocess
subprocess.run([sys.executable, str(root / 'scripts' / 'generate_pack_manifest.py'), '--repo', str(root)], check=True)
copy(root / 'build' / 'readpico-packs.txt', output / 'readpico-packs.txt')
```

```python
# scripts/build_cpyos_site.py, next to the ota/readpico.json copy
shutil.copy2(release_dir / 'readpico-packs.txt', output / 'ota' / 'readpico-packs.txt')
```

`generate_pack_manifest.py` is kept in the dev tree and is copied by the normal
dev → public sync. It validates each blob against `build/data_manifest.txt`.


## 4. Failure and compatibility matrix

| situation | result |
|---|---|
| app OTA, pack manifest absent | app updates; old packs retained; new app accepts prefix |
| app OTA, pack download fails | app updates; packs skipped and retried later |
| app OTA, pack write fails | app not selected; old app remains bootable |
| power loss during pack write | pack rejected; English fallback; Check updates repairs |
| pack has more keys than app | rejected; English fallback (pack newer than app) |
| older pack, append-only keys | accepted; new keys English |
| keys removed/reordered | pack rejected; full pack update or full install |

## 5. Capacity

`i18n_pack.dat` currently ends well before `emoji.dat` (`0x160000`), leaving
~58 KiB for about 250 more keys. The emoji pack ends ~4.5 KiB before the
partition end. Moving emoji/web to SD, or changing the partition table (a
full-install operation), is the next step if i18n outgrows that reserve.
