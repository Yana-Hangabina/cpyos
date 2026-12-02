# CPYOS feature matrix — Metalio E-INK4 Plus

Objective: every CPYOS feature that works on Read Pico must be usable on the
Plus and **verified on the device**, not just compiled.

Status legend: **V** verified on hardware (log/screenshot evidence),
**U** untested (needs a device pass), **B** blocked by an external condition,
**N/A** not applicable to this build.

Evidence paths are relative to this repository; screenshots/logs from the
2026-11-11 sessions live under `/tmp/soak6`, `/tmp/plus_*.log` on the bring-up
machine and are summarized here by their key lines.

| Area | Feature | Status | Evidence / notes |
|---|---|---|---|
| Boot | cold boot to home, storage-error page when the card is missing | V | boot banner + `route returned`; storage page verified earlier |
| Boot | Real Metalio Plus board profile | V | `METALIO_PLUS` selected via `CPYOS_PLUS_BOARD_PROFILE`; boot/home/gates clean, runtime ACTIVE mutation removed (2026-11-12). Frontlight duties now use the vendor 10 % cap (`80 40` -> 81/64; the 245/163 measured under the profile switch was the old half-scale mapping, 5× vendor current, removed 2026-11-13) |
| Boot | settings + language persistence across reboot | V | `lang en` -> `reboot` -> `info` `language=0`, sleep=31 |
| Language | 33 UI languages from the data-partition pack | V | `CROSSPOINT_I18N_PACK=1`; EN/ZH stay in the image, the other 33 come from `i18n_pack.dat` (JILP v2, 345,504 B) flashed at spiffs+0x100000. `lang 9` (de) -> `[I18N] 'DE' loaded from the pack: 9497 B blob + 3636 B offsets`, German Home ("Keine Bücher", "Bibliothek") and Settings ("Einstellungen / Lesen / Anzeige / Bedienung / System") render; `lang 34` returns to Chinese (2026-11-13). Long German labels are ellipsized instead of running under the row value. **Layout moved after this row was verified**: as of 0.8.x the pack is `i18n_pack.dat` 354,380 B at spiffs+**0xE6000** (1,886 keys), and the reading core is `cjk_core_3500.dat` at +0x15C000 -- see the 2026-11-28 parity audit below before reusing the numbers in this row |
| Boot | OTA-slot fallback when boot stalls | V | `boothang` (bench) stalls the next boot before init; after the 60 s watchdog the unit rebooted from the other slot: `running=app0@0x00010000` -> `running=app1@0x00740000` (2026-11-12). Limit: a panic **loop** ends in a reset before the 60 s timer, so this covers silent stalls, not crash loops |
| Input | touch (FT6336), cover keys, power key | V | taps navigate the whole UI; `key back/right/power` drive the reader and standby |
| Display | 1-bit UI, 16-level text, standby clock | V | `/tmp/soak6` screenshots; standby clock + duck page |
| Display | GL16 16-level page turns (no GC16 flash) | V | `gray GL16 ~869ms`, 0 underruns over 3 turns |
| Display | Transient UI refresh | V (DU20, ghost bound by periodic FULL) | transient frames (keyboard/panels/sliders) now use the 20-phase DU table: keystroke push 739 -> 399 ms (GL36 605, DU14 326). `wave 0..3` switches at run time; the every-8th GL16 and the shared periodic FULL bound DU residue. Frontlight-slider experiments and the vendor 10 % cap: `ports/metalio_plus/docs/BRINGUP.md` (frontlight sections) |
| Display | Area/window refresh + column-band push | V (mechanism; needs eyes) | `displayWindow` now performs a real `epd_hl_update_area` push on this port (the Read Pico quarantine is bypassed only when `CPYOS_PLUS_BOARD_PROFILE` is defined), guarded by a 3 s scan watchdog that restarts a scan which never returns (no reset key on this board). `CMD:areatest 20`: 20 windowed scans, `err=0`, no watchdog trip, ~690 ms each. `CROSSPOINT_PORT_NO_BAND_DIFF` removed, so lists/keyboards push only the changed band (`band: no change, push skipped` on touch lists whose cursor is invisible). Windowed scans still sweep all 693 rows, so the saving is driven pixels/ghosting, not time (2026-11-14) |
| Display | Frontlight (cool/warm, vendor 10 % cap) | V | user confirmed light + brightness/warmth; duties now follow the vendor mapping (`light 80 40` -> 81/64, `light 100 50` -> 102/102; the earlier 255/255 was 5× vendor current and is gone). `plus_hw_check` asserts 81/64 |
| Library | index 9 books, sources (local/JJWXC), thumbnails | V | `/tmp/soak6/01_library.bmp`, source counts log |
| Library | file browser (folders + files, image/text icons) | V | `/tmp/fbrowser.png` (AirPage/JJWXC/metalio + files) |
| Reader | EPUB (plain) | V | task #5 + end-of-book screen verified 2026-11-11 |
| Reader | PDF (MuPDF engine, opt-in `CPYOS_PDF=1`) | V | Engine loads from `/.crosspoint/pdf/pdfmod.bin` and pairs by the app ELF SHA (installed twice, `pdfengineinstall: 0`). Verified on hardware (2026-11-24): 300-page document renders (pages 48/49, ~1 s each, PSRAM 10.5 MB free), CJK page reflows through the CMap/font fallback, encrypted PDF shows the `KeyboardEntry` password page, accepts the password by touch keypad and opens (`reflow page 1 rejected: only 173 bytes` -> bitmap path). Toolbar: Contents (outline), one-row Typesetting page (`文字设置 16pt` opens `TextSettings`), Bookmarks list shows the persisted highlight from `annotations.bin` with its full CJK label (`高亮本屏`) plus the per-row delete button, and the fixed `添加书签` action row. Engine update via `pdfengineupdate` over a local HTTPS server was verified earlier. Bench: `readerpanel 0..3` opens a toolbar panel deterministically (injected Left/Right raced the render) |
| Reader | EPUB (JJWXC protected, AES) | V | `/tmp/plus_jj.png`, 157 chapters, decrypted text |
| Reader | TXT + FB2 | V | 30 KB Chinese TXT: page 16/37 renders, 15 page turns -> 23 GL16 commits, 0 underruns, memory stable (75-78 KB internal free) |
| Reader | CBZ comic (JPEG pages, PNG pages) | V | `/tmp/plus_cbz_shot.png`, `/tmp/pngcbz.png` |
| Reader | ImageViewer (single JPEG/PNG) | V | file browser -> `Entering activity: ImageViewer`, 240x320 JPEG scaled to 684x912 and rendered (`/tmp/iv.png`) |
| Reader | Vertical text (竖排) | V | `vtext 1` + reopen: characters flow top-to-bottom in right-to-left columns, title/pager rotate with the column axis (screenshot 2026-11-13); restored to 横排 after the pass |
| Reader | Reading orientation (portrait / landscape CW) | V | More panel 阅读方向 -> 横屏(顺时针): the reader re-paginates (`[SCT] Deserialization failed: Parameters do not match` invalidates the section, then a 16-level page render) and stays stable; restored to portrait, persisted (`orient 0` bench) (2026-11-13) |
| Reader | Auto page turn (1/min) | V | More panel rate picker 关/1/3/6/12; with 1/min the spine advanced 128 -> 130 -> 133 and the footer showed 自动翻页已启用: 1; turned back to 关 afterwards (2026-11-13) |
| Reader | Jump to percent | V | More panel 跳转到 % opens `EpubReaderPercentSelection`; tapping the slider at mid-track set 50 %, 确认 applied it: `Progress saved: spine=0 offset=10775 page=16` and reopening the book restored 17/17 with the footer at **50%** (2026-11-13). Keyboard Right presses in the dialog did not step the value in this pass (touch slider was used instead) |
| Reader | Page screenshot (reader menu 截屏) | V | `Screenshot saved to /screenshots/Hyphen-Probe/Hyphen-Probe_ch1_p2_3pct_28460.bmp` (107,070 B, 684×1216 1-bit); the downloaded BMP opens upright with the page chrome and text. Two shared-code bugs were fixed on the way: FatFs mkdir has no parent creation (`/screenshots/<title>/` failed on a card that never took a shot) and the BMP row buffer was hard-coded to 68 B for the 528-px X3 — the Plus row is 88 B, so every screenshot was rejected (2026-11-13) |
| Reader | Page as QR (以二维码显示页面) | V | Menu row opens `QrDisplay`; the on-glass frame decodes (zxing-cpp) as a valid 674-character QR whose payload is exactly the visible page text ("indispensable characteristics throughout …") (2026-11-13) |
| Reader | Fast page turn | V | Text sheet switch: page push 890 ms (GL16) -> **400 ms** (DU20; same clean cadence); `fastPageTurn`/`pageTurnEffect` now persist (they were never serialized on non-ReadPico boards -- fixed in CrossPointSettings) (2026-11-13) |
| Reader | Bookmarks | V | menu "切换书签" -> `Saving 1 bookmarks`, corner ribbon on the page, menu gains a "书签" entry, survives a reboot |
| Reader | Annotations | V | long-press selects a word and opens 高亮 / 批注内容; highlight applied and the 16-level shading was confirmed **on the glass by the user** (2026-11-12) |
| Reader | Dictionary (StarDict) | V | fixture `/dictionaries/test/test.{idx,dict,ifo}`: index built from 4 entries (qidx sidecar written), `hello` -> 24 B, `你好` -> 17 B, miss reported as NotFound (`CMD:dict <word>`) |
| Reader | EPUB embedded fonts (A5) | V (glyf + CFF) | embedded **TrueType** used: `Embedded EPUB font: SHSansSC @18pt id=-1407635844 (18184 bytes)`, clean layout. Embedded **CFF** faces were skipped while a FreeType double-scale was open; the driver now loads unhinted when no `pshinter` is linked, the host regression pins hinted==unhinted (ink CFF/TTF ratio 1.00), and both skips are removed. On hardware (2026-11-15) a CFF-subset EPUB rendered page 0 in 518 ms; see the Fonts row below |
| Reader | SD font families (`/fonts`) | V (TTF) / host-fixed CFF | Uploaded `/fonts/TestTTF/test-ttf-cn.ttf` over WebDAV: `Found family: TestTTF`, `Resident TTF … (1563 KB) in PSRAM`, `Reader TTF face loaded: 1024 KB cache / 4096 glyphs (reading budget)`, `Loaded TTF font: TestTTF @ 16pt`, page renders in the SD face. CFF `.otf` families were hidden at discovery for the same double-scale bug; the discovery skip is gone and the host test covers the fix. Device selection of an `.otf` family still needs one pass (2026-11-15) |
| Reader | XTC comic | V | `exp/make_test_xtc.py` generates a two-page 480x800 1-bit XTC (96,132 B); on the card it opens as `XtcReader`, renders page 1 and page 2/2 (`Rendered page 2/2 (1-bit)`) with the frame/diagonal fixture (2026-11-12) |
| Reader | Footnotes | V | crafted EPUB (`epub:type="noteref"` → `notes.xhtml#fn1`): the More panel shows 脚注, activating it opens the note; on this probe the inline card found no body (`footnote card: no body for notes.xhtml`) and took its designed fallback to jump to the notes page ("1. The footnote body text.", 100%) (2026-11-12) |
| Reader | JJWXC placeholder page + "缓存本章" button | V | `/tmp/menu.png` (uncached chapter 6 placeholder) |
| Reader | Reader menu (toolbar default; list style still selectable) | V | OK opens `EpubReaderMenu`: 章节/选择章节/书签/切换书签/深色模式/前光/查词/阅读方向/自动翻页/跳转/截屏 (`/tmp/rmenu.png`) |
| Settings | four categories, pickers, toggles | V | `/tmp/soak6/02..04`; persistence above; Reader category page clean and complete (阅读辅助/翻页与方向/图像/字体与词典) |
| Settings | Text settings page (preview, font/size/layout/style tabs) | V | `/tmp/ts2.png`; enter/exit without the old RLCK deadlock |
| Settings | KOReader sync page | V (page) | opens `KOReaderSettings` (credentials / server URL / behaviour) |
| Network | KOReader progress sync (bidirectional) | V | Against a local kosync server over http: `GET /syncs/progress/<hash>` 204 → upload flow `PUT` body `{"document":"d8ab…","progress":"/body/DocFragment[2]/…", "percentage":0.5625,"device":"CrossPoint"}` → 200; with a seeded 20 % remote the compare page shows "远端 One 20.00% / 本地 Two 56.25%" and "应用远端进度" jumps the reader to Chapter One (1/17) (2026-11-13) |
| Settings | OPDS catalog | V | End to end over a LAN HTTP/1.1 feed: `Feed parsed as OPDS 1.x Atom` → entry row "Mini Probe Book / CPYOS" → tap downloads `Downloading: .../book.epub -> /CPYOS - Mini Probe Book.epub` / `Downloaded 2218 bytes` → the EPUB opens in EpubReader (2026-11-13). Required the plain-HTTP `available()` fix below |
| Settings | Screen repair (white -> black -> white) | V | `[SCREEN] Screen repair: white -> black -> white`, three `full clean drive (GC16, whole panel)` + the return-page clean, back to Settings (2026-11-12) |
| Settings | SD firmware update page | V | opens `FileBrowser` to pick the image; flashing itself is covered by the `flash` bench hook and the device-side OTA flash row |
| Settings | Plugin catalog | V | opens `PluginCatalog`; no plugin directory on the card (`/plugins`, `/.plugins`, `/.crosspoint/plugins` all absent) is handled as an empty catalog |
| Settings | Display category page layout | V | user photo 2026-11-12 shows the page correctly; the earlier "overlap" was the screenshot path (both BMP captures read intermediate buffers for fui/gray pages) |
| Apps | Tools drawer — every tile opens its page | V | `exp/plus_ui_sweep.py`: 17 tiles driven with `my 1` + `sel`/`confirm`; reached FileTransfer, OPDS, WeRead, JJWXC, WebBrowser, AirPage, ReadingStats, Sudoku, Gomoku, Sokoban, Minesweeper, 2048, Calculator, Woodfish, Standby, FileBrowser (screenshots `20_tool_*.bmp`) (2026-11-13) |
| Apps | Reading statistics suite (hub + stats + heatmap + profile + achievements) | V | `my 0` → `confirm` → `ReadingStatsMenu`; `sel 0..3` opens `ReadingStats`, `ReadingHeatmap`, `ReadingProfile`, `Achievements` (58-achievement list renders, screenshot `ach.png`). This pass found and fixed a real defect: the pages ask `NOTOSERIF_18_FONT_ID`, which the system font pack only registered for the reader's 18 pt size, so the large numbers drew nothing (`[GFX] Font 840051567 not found`). `Typography::apply()` now aliases the serif ids onto the display/body roles (2026-11-13) |
| Settings | Every action row opens its page | V | `exp/plus_ui_sweep.py` (settings segment): System tab 15/15 (`应用`/`隐藏应用`/`日期与时间`/`WiFi 网络`/`KOReader 同步`/`OPDS 服务器`/`清除阅读缓存`/`恢复系统设置`/`检查更新`/`SD 卡固件更新`/`屏幕修复`/`插件`/`键盘布局`/`关于`/`语言`), Controls tab 2/2 (`点击区域`/`蓝牙`), Reader tab 2+ (`文字设置`/`管理字体`); `restore` and `screen repair` stay on the page by design (popup / full sweep). `Date/time` is `ClockSettings` (which embeds timezone/DST), not a separate page (2026-11-13) |
| Input | Bluetooth page-turner | V (scan) / B (physical peer) | Enabling the toggle starts the host (`BLE HID host started`, `ready: 0 bonded device(s)`) and reveals scan / paired / map rows; `sel 1` opens the live scan list (real peers: `yyyy`, `BH1098_BLE_YZ`, `midea`); `bt scan 4` returned `bt: 0 device(s)` with the full start/stop memory log. Pairing and page-turn key decoding need an actual pager. The sweep also exposed that `confirm` was a no-op on plain `UiListActivity` pages — `debugConfirm()` added to the base (2026-11-13) |
| Display | Page-turn effect (water ripple) | V (mechanism; needs eyes) | Mapped onto the vendor's own `MODE_SPATIAL_WIPE_GL` (ten GL16 bands, each one phase later — the same staggered-phase idea as Read Pico's engine) on both push paths, with `MODE_SPATIAL_WIPE_REVERSE` (vendor bit 17) for the back direction; `CROSSPOINT_PORT_NO_WATER_TURN` removed so the setting is visible again. In the reader: `gray wipe dir=1`, 1005 ms vs 875 ms plain GL16 (+10 frames), 11 consecutive `wave WIPE` pushes with no rejection. The animation itself needs the user's eyes; `CMD:WIPE <dir>` and `CMD:PAGETURN 0|1` A/B it (2026-11-13) |
| Apps | Tools grid (16 tiles with the default visibility + plugins) | V | `/tmp/soak6/05_tools.bmp`; the grid grows with `hiddenAppsMask` (18 tiles / 6 rows with two apps unhidden, `/tmp/tools_b1.bmp`) |
| Apps | 2048 | V | `Entering activity: Game2048`; user confirmed display |
| Apps | Sudoku / calculator | V | `Entering activity: SudokuMenu` (difficulty menu renders) and `Entering activity: Calculator`; soak taps corrected to (555,480)/(330,716) |
| Apps | Sokoban, Minesweeper, Gomoku | V | `act` reports `Sokoban`, `MinesweeperMenu`, `GomokuMenu` after tapping the grid tiles at (190/340/490, 675) |
| Apps | Chinese chess | V | unhidden via `hiddenAppsMask`: `ChineseChessMenu` (新游戏·双人 / 对战 AI / 统计) -> `ChineseChess` renders the 10x9 board, pieces, "River", both clocks and 选择棋子 (2026-11-13) |
| Apps | Ugly avatar | V | `UglyAvatar` renders the face and 随机 / 保存 buttons |
| Apps | Buddy | V | `Buddy` shows the egg ("点击蛋领取"); tapping hatches "Mallowmate · 史诗" with the duck art and stat bars (专注 56 / 耐心 37 / 幸运 29 / 智慧 44 / 勇气 …) |
| Apps | Pixel switch | V (page) | `PixelSwitch` enters and paints its first frame; it draws on a grey canvas, so the 1-bit screenshot proxy stays stale (same capture limitation as the library grid) |
| Apps | Wooden fish | V | `Woodfish` renders the fish/mallet; a tap on the fish advanced 累计功德 0 -> 2 |
| Apps | AirPage | V (page) | tile opens `AirPage` and renders its first frame; it reads `/AirPage/latest.pxc`, absent on this card (expected empty state) |
| Apps | BLE keyboard / page-turner | B (external device) | `bt` brings the BTDM controller + NimBLE host up (`bt: ready`); pairing a real BLE pager needs the device |
| Apps | Reading statistics | V | with the clock set: 本周/今日 1m, 阅读天数 1, 开始书籍 1 after a short read; before `rtcset` everything stayed 0m (PCF8563 VL) |
| Clock | PCF8563 RTC + status/standby clock | V | `rtcset <epoch>` -> `rtcset: ok 2026-11-11 14:17:46 UTC`, VL cleared; reading-time accounting starts working. The board has no backup cell, so a full power loss returns it to VL |
| Network | Wi-Fi driver init | V (re-fixed 2026-11-15) | The full shell image stopped fitting the driver: audio warming at boot held the I2S DMA pool (esp_wifi_init NO_MEM). `NetworkStartup::prepare` now calls `plus_audio_release_i2s()` (the next cue re-creates I2S), Wi-Fi/LWIP buffers are forced to internal RAM (`SPIRAM_TRY_ALLOCATE_WIFI_LWIP=n`), and the driver uses 2 static RX / 4 static TX / 4 cache TX / 6 mgmt short buffers with aggregation off. Verified on hardware: init + connection attempts (`reason=201` for a fake SSID) + a 20-network scan, then audio tone/mic and `sdpark` still pass in the same session. SoftAP remains refused (see the 2026-11-15 batch). |
| Network | Wi-Fi auto-connect from a saved AP | V (fixed) | first attempt rejected with reason 202; LOST_IP no longer counts as failure and one 250 ms retry connects (assoc 2.6 s, IP 3.6 s), sheet exits itself. **2026-11-17:** a fresh `sdkconfig` can select dynamic TX 32 buffers; `leanInitConfig()` now forces static TX (`tx_buf_type=0`, 4 static + 4 cache, dynamic 0). The same rebuild also lost the port's PSRAM memory profile (`SPIRAM_MALLOC_ALWAYSINTERNAL=16`, `SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`); restoring it moved 22,120 B of `.bss` to PSRAM (DIRAM 290,636 -> 268,612 B) and is required for Wi-Fi init and USB MSC on the full shell. |
| Network | TLS + browser | V | `plus_network_check.py` PASS on the 2026-11-12 AP (driver, association, TLS+GET, browser activity, JJWXC app). **Plain HTTP fixed 2026-11-13**: the compat `WiFiClient::available()` answered 0 for queued data (FIONREAD), so header reads timed out; with the peek fallback the browser renders `http://` pages (`status=200 body=589`) and OPDS/Calibre-style LAN catalogs work |
| Network | JJWXC shelf + detail | V | 5 pages / 143 books parsed; `novelbasicinfo`, cover 390 KB, thumbnail, cloud progress |
| Network | JJWXC chapter list | V | `chapter list: 79 chapters, first vip 14` -> ChapterList state |
| Network | JJWXC reading-progress sync | V | opening a book posts `getReadingProgress` then `readingProgressAndroid/readingProgress`; `spine.bin` (1852 B) and `synced_progress` (10 B) exist on the card (2026-11-12) |
| Network | JJWXC chapter comments (章评) | V | reader menu `章评` -> `comment list: chapter=0 20 shown / 28 total`, like/reply rows render (2026-11-12) |
| Network | JJWXC chapter cache | V | free chapters 1 and 6 cached (xhtml 10.4 KB / 10.4 KB), paragraph-comment bodies prefetched, `10982409-10982409.epub` packaged with `.key`; no `0x107` (2026-11-12) |
| Network | JJWXC update chapter list from the reader | V | Reader menu row → `Jjwxc` deep link → Wi-Fi → `chapter list fetch: status=0 entries=231` → `packaged 231 chapters` + `repackaged chapter list placeholders: 231 chapters` → back to `EpubReader` → `EpubReaderChapterSelection` opens (2026-11-13) |
| Network | JJWXC idle keep-alive reuse | V (fixed) | sessions idle >5 s are reset before reuse; a stale socket otherwise stalled the next request |
| Network | WeRead online | V | logged-in session: shelf loads (5 books + cover over CDN), book detail (rating 8.7/10, intro), online chapter list, range cache 1–3 -> packaged 3-spine EPUB -> reader shows page 5/17 at 12% (2026-11-12) |
| Network | Font extras manifest + download | V | manifest served by pages (3 packs), `完整 Emoji` 825 KB downloaded, SHA verified, row shows 已安装 (2026-11-12) |
| Network | CloudZao partner resources (pairing, BOOK/BADGE/FONT deliveries, ack) | U (code/build) | Settings → System → Device resources. No secret is embedded: `integrationId`/`firmwareId` are public, pairing issues per-device tokens stored obfuscated at `/.crosspoint/cloudzao.json`. **Identity must be the Wi-Fi STA MAC** (`esp_read_mac(ESP_MAC_WIFI_STA)`). Delivery list, size+SHA download, atomic install, ack. Books → `/books`, badges/wallpapers → `/badges`, fonts → `/.fonts`/`/fonts`. `.ebook` and `.ef` are shown unsupported and not acked. Build is verified; the live pairing/token/delivery path still needs one on-device tap-through with an internet-connected Plus. See `docs/plus-developer-resources.md` |
| Network | JJWXC chapter purchase | B (account risk) | purchase path is private-code parity; not exercised on this account (risk-controlled; the maintainer asked not to spend) |
| Network | OTA update check | V | page and Wi-Fi path work; the port answers `OTA is disabled on this port (no release channel before hardware validation)` by design. A worker that outlives the page now forces a reset instead of freeing its owner (use-after-free) or tearing lwIP down under its socket (2026-11-16) |
| Network | Web transfer (HTTP upload/download/delete, settings/frontlight/screenshot APIs) | V | 17 B / 4 KiB / 128 KiB uploads 201, download sha256 equal, delete 200 (LAN session 2026-11-12). The transfer page draws the shared `http://<ip>/` scan QR in STA mode. Live 2026-11-16: the device joined a test AP (192.168.101.18), the QR decoded with OpenCV to exactly `http://192.168.101.18/`, and the host on the same subnet got HTTP 200; `/`, `/files`, `/settings`, `/api/status`, `/api/files`, `/api/fonts`, `/files/en`, `/files/zh`, `/js/jszip.min.js` and `/api/screenshot.bmp` all returned 200 with expected types/sizes (screenshot 104,030 B). Hotspot path cannot run on this image (SoftAP row) |
| Network | Calibre wireless (WebSocket :81) | V | The port's `web_transfer` starts the esp_http_server WebSocket listener (`upload websocket ready on port 81`). A standards-compliant client (`websocket-client`) uploaded 200,000 B: `READY` → `PROGRESS:65536/131072/196608/200000` → `DONE`, device log `uploaded /sdcard/calibre_probe2.bin (200000 bytes)`, and an HTTP download matched the payload byte-for-byte (2026-11-13). Two real fixes made it work: the main server's control socket was stealing port 81 and both httpd instances exceeded `CONFIG_LWIP_MAX_SOCKETS` (see BRINGUP) |
| Network | WebDAV mount | V | `OPTIONS /` advertises `DAV: 1, 2` (RFC form; class 2 for LOCK/UNLOCK) and `Allow: OPTIONS, GET, HEAD, PUT, DELETE, PROPFIND, PROPPATCH, MKCOL, COPY, MOVE, LOCK, UNLOCK`; `PROPFIND` 207, `PUT` 201, `GET` 200 (body echoed), `DELETE` 204 on the LAN server (2026-11-13). `scripts/webdav_smoke.py` against `10.13.12.128` (2026-11-24): **11/11 PASS**, including the private-path aliases (`/CROSSP~1`, `/.CROSSPOINT`) answering **403** in every verb (they used to be 400) and the WS listener answering on :81 |
| Power | Battery percentage (hysteresis + critical warning) | V | `battery: 4379 mV 5 mA 100% valid=1 charging=0`; the bar uses the gauge SOC through `plus_battery_filter` (2-point dead band, end snaps; host test 14 cases) and logs `battery critical … connect power` once below 4 % (2026-11-12) |
| Power | Standby overlay + power-key exit | V | `Entering/Exiting activity: Standby`, clock page |
| Power | Light/deep sleep | V (light) / deep = PMU handoff | Vendor park sequence verified: a clean USB-less session writes `usb=0`, then `previous-wake reason=1 stage=14` (power key) and `reason=0 stage=14` (timer); the clock disappearing is the `DUCK_STATIC` light face. A stale `boot.log` handle used to fail the SD park with EBADF and refuse every sleep (`light sleep refused at 2`); `parkOpenHandles()` now drops already-closed entries. Light sleep also works over an open book (handles parked with offset/cursor). The `slptest` USB-attached path can still panic *after* wake (`panic stage=14`, not in the park); the product path (USB absent) is clean. Badge is a setting, default ON; the unit's persisted value had been turned off and is now `badge=1` |
| Storage | SD mount policy (2026-12-02) | U | 4-bit **20 MHz** default (official parity), then 10/5/1 MHz 4-bit and 5/1 MHz 1-bit; every profile is verified with CMD13 + sector read + FAT root + a 4 KiB create/write/fsync/read-back/delete; the verified profile is remembered in RTC and demoted one step after a write fault. 40 MHz only with `-DCPYOS_SD_ALLOW_40MHZ`. Built and linked; device pass pending |
| Storage | SD write-wedge recovery (2026-12-02) | U | the SDMMC `do_transaction` hook flags failed data blocks; the 5 s health pass consumes the flag, demotes the profile and park/remounts on the first confirmed data-block error; no periodic write probe, no `esp_restart`; a filesystem-refused write (lock/full) mounts read-only instead of looping. The reader also retries the failed open/build once after the same recovery. Built and linked; device pass pending |
| Storage | device-side OTA flash (`flash /path`) | V | wrote app1, switched otadata, booted the new image |
| Storage | USB MSC | V (with caveat) | card mounted on the Mac and took a 7 MB file; the eject path once left USB dead, so it is not used for routine updates |
| Diagnostics | heartbeat, SD log mirror, `CMD:` bench (`cat` reads the mirror back) | V | `[hb]` every 10 s; `boot.log` captures ESP_LOG and `LOG_*`, rotates above 192 KiB, and **masks credentials before writing** (`logtest` proves `sid=************ … keep=this`); `httpprobe <host> [port] [path]` drives the compat Client and prints connect/write/read plus the `available()` count (2026-11-12/13) |
| Diagnostics | one-command gate (`exp/plus_verify_all.sh`) | V | 2026-11-13 (wipe build, bin 7,476,016 B, sha256 `0bd27446…3eae`): hw / soak / network / formats PASS, JJWXC failed once on `HTTP_CONNECT` to app-cdn and passed on the immediate re-run (`PASS: shelf 30 books, chapter list 158 chapters`) — a network flake, not a regression. `--ui-sweep` adds the page-coverage walk. runs **hw** (`plus_hw_check.py`, incl. exact frontlight duties) + soak + network (TLS browser **and a plain-HTTP `httpprobe`**) + **formats** (`plus_formats_recheck.py`: plain/notes EPUB, XTC, packaged JJWXC EPUB each reopen and page once with no parse error) + JJWXC; latest run **ALL PASS** (2026-11-13, logs `/tmp/plus_verify_final7`; earlier full runs `final3`–`final6` cover the language-pack, Calibre and plain-HTTP builds. `final4`'s JJWXC stage needed a re-run after a CDC re-enumeration, now handled by a port-wait in `plus_session`) |
| Diagnostics | automated regression (`exp/plus_soak.py`) | V | PASS: 11 screenshots, 21 heartbeats, SD, 0 fatal; clears the parked `open` target at the end |
| Diagnostics | scripted in-app navigation | V | `CMD:ring <n>` / `CMD:confirm` drive each activity's debug hooks; JJWXC logs `state -> N` on every page change |
| Diagnostics | SD bench hooks | V | `CMD:sdwrite`, `CMD:sdstress <n>` (write + full scan), `CMD:sdremount` |

## 2026-11-15 batch (implemented, build-verified, device pending)

| Area | Feature | Status | Notes |
|---|---|---|---|
| Network | WeRead reading-time sync | U | Ported from the dev tree: `WeReadReadingClock`, per-book `WSTB` ledger, `Kind::TimeSync`, `Phase::VerifyTimeSync`, consent row in Manage. Readpico + Plus build clean; device pass pending. EN i18n headroom is now **10 B**. |
| Network | WeRead paid/locked chapter placeholders | U | `skipChapter` + preview heuristics + `<!--wr-unavailable-->` pages; a 1701-chapter paid book now caches the free chapters and skips the rest instead of aborting. Build-verified only. |
| Network | 4G as the connection for every app | U | `WifiSelectionActivity` treats an active modem link as connected (worker bring-up, no scan/`setMode`), `releaseRadio()` no longer stops 4G, `cellprobe` persists the verdict and `cellularforget` re-probes. Needs a 4G unit. |
| Network | 4G status UI | U | My page shows `4G <ip>`; Settings → Controls adds a `4G` row (only when a module was detected) that shows IP + CSQ/dBm through the safe try-lock probe. Needs a module. |
| Web | `POST /api/settings` | V (live 2026-11-16) | Two-pass validation, credential keys refused, values never logged, `saveToFile` + live frontlight. Live: `{"koPassword":"x"}` -> 403 `not writable`, `{"nope":1}` -> 400 `unknown key`, `{"sleepStateBadge":1}` -> 200 `{"ok":true,"applied":1}`, and GET returned the expected subset. 37 exact HTTP routes (incl. the 12 plugin + 6 OPDS/Wi-Fi routes) + WebDAV of a 64-handler table; the credential POST/DELETE paths were not exercised. |
| Web | SoftAP hotspot from the transfer page | B | **Not usable on this image**: the precompiled S31 Wi-Fi library allocates a 752-byte beacon event buffer for SoftAP, fails (`alloc eb len=752 type=4 fail`) and then faults (`Load access fault`) instead of returning an error. STA transfers, WebDAV/Calibre and the USB-drive path still work. The port refuses the hotspot before touching the driver; kiikoread’s AP helper runs on a much smaller firmware with more internal RAM. |
| Web | Browser plugin runner (12 routes) | V (catalogue) / U (jobs) | Ported from the shared web server: `/api/plugins`, `/plugin`, `/plugins-run` (inline PluginHost), 4 job routes (6 slots, 24/192 B, 10-min lease, id+claim echo), `/api/plugin-fs` (256 KB multipart, temp + replace), `/api/fetch` (resumable to SD, 4 MB segment, Range restart), `/api/relay` (TLS, 32 KB), `/api/crypto` (PSA random/sha1/sha256/AES; RSA/PKCS#12 refused — this port has no wolfSSL), `/api/book-key`. Paths use the shared canonicalising `ProtectedPaths.h` rule. 64-handler table, 16 KiB httpd stack. Live 2026-11-16: `/api/plugins` returned 200 `[]` (no plugins installed); `/manifest.json` and `/api/plugin-jobs` are 404 without a plugin context. The job lease/claim/complete and fetch/relay paths still need a test plugin with LAN access. `/api/opds` and `/api/wifi` GETs also returned 200 on the same live session (empty OPDS list, one saved-network summary); the POST/delete credential writes were not exercised. |
| Power | Standby light sleep | V (power + timer) | Vendor sequence (TPS sleep, bus hold, EPD off, expander mask, P1.7 wake pin, EXT1 GPIO2 ANY_LOW + timer, rail cut, bus latch). Second cable-out run (2026-11-16): 48.7 min on battery, `previous-wake reason=power stage=14`, no panic; the 浅睡 badge was captured with `CMD:SLEEPBADGE 1` (`artifacts/plus_light_sleep_badge_20261116.png`). Open HalFile/DIR handles are parked and reopened at their saved offset; `sdpark` proves that path on hardware. Bench `slptest 5` runs the real park/sleep with the console attached: the USB-Serial/JTAG console does not come back until an esptool reset (the PHY is parked), and the timer-wake lines could not be captured because `cat` prints the head of `boot.log`. Clean USB-less session (2026-11-16): `usb=0` then `previous-wake reason=1 stage=14` (power key) and `reason=0 stage=14` (timer). A longer battery-only current curve is still useful. |
| Audio | I2S warm-up retry | V (capture/tone) | A Wi-Fi scan can hold the internal DMA pool; the shell retries a failed handshake up to 3× with a 15 s backoff once the radio is idle. Verified after a full scan + release cycle (2026-11-16): `audio tone 300` wrote 4800 frames at state=2, `audio mic 20` -> `rms=243`. Speaker loudness/PA polarity still need ears. |
| Fonts | Embedded/SD CFF fonts | V | FreeType double-scale fixed; both Plus skips removed; host parity 1.00. On hardware (2026-11-15): a 5.6 KB CFF-subset EPUB uploaded to `/cff-test.epub` logged `embedded face metrics`, `Embedded EPUB font: font @16pt id=176020811 (5612 bytes)` and rendered page 0 in 518 ms with no parse/assert failures. |
| Audio | BH1098 Bluetooth audio (modes 2/3, inquiry, pair) | V (scan) / headset pending | Settings → Controls → BT audio: vendor `AT+INQUIRING` / `AT+BT:` / `AT+CONNECT` flow, mode 2 while the page is open, mode 1 restored on exit, `AT+BTSCO=0` to disconnect; a second action row enters mode 3 (phone -> board music sink). With Wi-Fi resident the page logs `job 1 started`/`inquiry started` and exits cleanly; pairing a headset/phone is pending. |
| Audio | Local voice memo | U | Tools → Voice memo: 16 kHz mono WAV under `/recordings`, internal-stack worker captures (stereo averaged), list/play/long-press delete; PA muted on every exit and the device stays awake while recording. Needs a mic pass. |
| Audio | Asynchronous output engine (media ring + cue mix + PA owner) | V (device; ears pending) | `plus_audio.c` now owns one worker: 1 s PSRAM media ring, one overlaid UI cue, PA on while data / off after 800 ms, volume ramp. Voice, memo, cues and the file player enqueue instead of writing the DMA from different tasks. Wi-Fi `prepare`, sleep and BT mode changes stop it first. Device: `audio tone 300` 4800 frames at state=2; WAV/MP3/OGG all played. Speaker ears pending |
| Audio | Local file player (`/music`: WAV / MP3 / Ogg-Opus) | V (device; BT/ears pending) | Tools -> Music; Files -> tap an audio file. WAV 8/16/24/32-bit 1-2 ch 8-48 kHz (seekable), MP3 via vendored minimp3, Ogg-Opus via libopus; all resampled to 16 kHz mono (SILK for 8/12/24/48 kHz, linear otherwise). PSRAM-stack worker + PSRAM decoders. Shell image 6,357,760 B (326,912 B spare). Bench: `music play /music/x.mp3`, `music status`, `music stop`. Device: `/test16.wav`, `/test44.mp3`, `/test48.ogg` played to state=4; file browser badges + click -> `PlusAudioPlayer` -> Back to `FileBrowser` verified; MP3/OGG cover extraction is implemented but the page uses the music-note placeholder until the 1-bit cover draw is fixed. BT/ears pending |
| Audio | Side volume keys during playback | U (device key pass pending) | The mapping now uses the **current page**, not the whole activity stack: a player/file browser opened over a reader no longer turns pages with the volume keys. The click step and HUD are applied on press; NVS save is deferred to release. `volume 70` on the player page shows the 7/10 HUD; the e-ink fast refresh itself is ~0.4 s. Needs a physical-key press pass |
| Audio | Bluetooth music sink (mode 3) | U (phone pairing pending) | BT audio page -> Music mode: `AT+RX=1` + `AT+MODE=3`, then vendor `AT+BTSCO=0` / `AT+PP=1` and PA on; the phone streams to the board and the ESP does not drive I2S. Back restores mode 1. Needs a phone pairing pass |
| Audio | AI voice (xiaozhi PTT) | U | Tools → AI Voice: official headers/hello/framing (v1/v2/v3) over `esp_websocket_client`, Opus 16 kHz via `78/esp-opus-encoder`, config `/.crosspoint/voice.json` (URL + obfuscated token), hold-to-talk, no wake word/AEC/MCP. Managed deps fetched at configure. Needs a real server + headset; image 6,246,032 B (~428 KB spare). |
| Diagnostics | Host gate (2026-11-15) | V | `bash scripts/run_host_tests.sh` **93 tests, all pass**: license/rc110 (uart_uhci + iot_eth attributed), packaging/flash/transfer/WebDAV/WS, feature presence on the current build (watchdog + writable-settings markers, `--allow-private` for the dev shell), display modes, gzip web pages, console help, **GC2145 table** (586 rows, pinned SHA-256, identical to the vendor header). WeRead 46+38+6 host tests; CFF parity 1.00; voice-frame, BT-parser, WAV-header and **plugin job table (37 checks: lease, stale claim, recycling, result bounds, ms wrap)** suites. The device gate now also covers `sdpark` (park/reopen an open file) and `exp/plus_audio_check.py` (tone frames, READY state, mic RMS). |
| Diagnostics | 2026-11-15 device pass | V | `sdpark` park/restore keeps a read stream contiguous; `audio tone 300` writes 4800 frames, state=2, mic RMS 29–88; `wificonnect` init + retries (`reason=201`) + a 19–20 network scan; CFF-subset EPUB renders; `plus_formats_recheck` PASS; `plus_soak` PASS (26 beats, 11 screenshots, 0 non-noise ERR); `plus_hw_check` PASS. SoftAP and the camera module are absent/blocked as noted below. |
| Camera | GC2145 still capture | B | Code and the 586-entry table are in the image; the `camera` bench page runs the LCD_CAM hand-off and reports `no ACK at 0x3c` on this unit. An I2C scan lists 0x19/0x20/0x38/0x51/0x55/0x6B and **no 0x3c**, so this unit has no camera module populated. The activity degrades to its `Unavailable` card and re-initializes the panel; no capture or exposure pass is possible without the module. |
| Audio/4G | P14 rail sharing during a BT reset | U | `plus_audio` no longer refuses while 4G is active: a weak `plus_audio_prepare_rail_cycle()` stops the modem, the reset cuts P14, and `plus_audio_rail_cycle_done()` starts the vendor's `cell-recover` re-init after 1 s (Nt26Board order). Needs a 4G unit to confirm re-attach while the BT handshake finishes. |
| Haptics | Vendor pulse widths | V (host/build) | Weak/medium/strong are now the vendor's 35/50/70 ms on TCA P0.3 (was 20/35/60). The vendor's 70 % soft-PWM is not ported yet; steady-on is kept until motor polarity/feel is checked on hardware. |

## 2026-11-17 batch (implemented, build-verified, device pending)

| Area | Feature | Status | Notes |
|---|---|---|---|
| Network | CloudZao developer resources + OTA query | U | Settings → System → Device resources + `resources` console hook. Protocol 1.1 OTA query uses the same `X-Resource-Key` at `/api/firmware-ota/check` (board `Metalio E-Ink4 Plus`, chip `esp32s3`, app `脆皮鸭CPYOS`; test channel adds `X-OTA-Channel: test`). `has_update` is treated as “firmware exists”; the client compares versions. `X-OTA-Key` / `plus_ota_key.local` is retired. Live test-channel query returned `0.3.1-plus-test1`, `version_status=test`, 7,490,960 B. Publishing uses the authenticated community-firmware multipart endpoints (release CI). Build: shell image `0x5ce790` B (6,088,592), 9% free in the 0x660000 slot; the 2026-11-17 app0/app1 flash was verified, and the 2026-11-18 OTA-query build is compiled but not flashed. |

## 2026-11-16 batch (implemented, build-verified, device pending)

| Area | Feature | Status | Notes |
|---|---|---|---|
| Input | Physical AI/BOOT key (GPIO61) | V (routing) / physical press pending | `plus_ai_key` samples the vendor's 25 ms / 500 ms short-long split; short opens the AI-voice page (`aikey short` -> `Entering activity: PlusVoice`), long opens it with `auto=1`. On that page the key toggles hands-free talk; Back pops to the page the key was pressed on (reader state preserved, and the SD reader face is reloaded because the connect path hands render memory back), while the tools-drawer entry still returns to the app grid. Modal pages (keyboard, Wi-Fi, OTA, MSC, standby, boot) ignore it. Bench: `aikey short|long`. See `docs/plus-ai-key.md` |
| Audio/4G | Voice over 4G after the audio rail reset | U (hardware pending) | The BH1098 mode-1 handshake can cut P14 and stop the modem. If 4G was active before the handshake, the voice worker now waits up to 20 s for `plus_cellular_active()` before opening the WebSocket instead of racing the recovery; with no 4G link before the handshake it does not wait |
| Audio | AI voice PTT ownership | U (host/build) | Fixed: the touch branch stopped any turn that did not own a finger contact, so an AI-key/Confirm turn died one frame after it started; touch now owns only the capsule-started turn. The AI key ignores `PlusVoiceMemo`/`PlusBtAudio` pages, `prepareForSleep()` stops the socket before the rails are parked, and the worker proves the Opus encoder allocated before reporting Connected. Stack is 16K words = 64 KiB (measured ~52 KiB used), not 16 KiB |
| Audio | AI voice memory | V (worker) | The voice worker stack moved from internal to **PSRAM** (16K words = 64 KiB; measured ~52 KiB used, stack free 13752 B) and the page refuses to start below 16 KiB of contiguous internal RAM with a localized message. Measured with Wi-Fi resident: `internal largest=27648`, `worker up: stack in PSRAM` (`voiceprobe`). TLS/Opus stay on the heap (mbedTLS external alloc). **Requires an active link**: the radio release deinitializes lwIP, so the worker now checks `WiFi.status()` before any socket/audio work and fails with `err=1005` (page: 未找到网络); without that guard a no-network start aborted in `tcpip_send_msg_wait_sem` and rebooted the unit (reproduced 2026-11-16) |
| Audio | BT audio worker OOM | V (scan) / headset pending | The BH1098 worker also uses a PSRAM stack (4K words = 16 KiB) and `vTaskDeleteWithCaps`. With Wi-Fi associated the page logs `job 1 started` -> `inquiry started (mode 2)` -> `inquiry complete: 0 device(s)` and exits cleanly; no low-memory card. `STR_BT_LOW_MEMORY` is now generic wording and also used by the voice page |
| BLE | Page-turner RAM profile | V (host/scan) | Adopted kiikoread's `metalio47` host profile: CCCDs 8->2, ATT MTU 256->23, external host allocations, 8 KiB host stack, prep entries 4, `ESP_COEX_SW_COEXIST_ENABLE=y`; MSYS/ACL were raised back to 12 and adv-report slots to 100 after the first active scan returned `BLE_ERR_MEM_CAPACITY`. With the host running: `mode=psram`, `bt scan 5` -> 8 peers, internal 34.7 KB free / 27.6 KB largest, 73 KB after stop |
| Network | DNS override bench | V | ISP/router resolvers here answer `app-cdn.jjwxc.net` with a dead CDN edge (`222.211.66.24`); public resolvers return a live one (`43.174.199.137`). Added `WiFi.setDNS()/useDhcpDns()/hostByName()` plus `dns <ip|dhcp>` and `resolve <host>`. With `dns 1.1.1.1` the JJWXC app fetches `novelbasicinfo` and `chapterList` from `app-cdn` again, so the earlier `ESP_ERR_HTTP_CONNECT` was the network, not the firmware |
| BLE | Host allocations in PSRAM | V (host/scan) | Adopted kiikoread's `esp32s4`/metalio47 profile: `CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y` + 8 KiB host task stack, `CROSSPOINT_BLE_HOST_PSRAM=1`, and lowered internal start floors (reader 48/16 KB, explicit 40/12 KB) so a Plus idling at ~69 KB free can start the page-turner. The runtime probe in `BleInput` rejects a host whose allocator is still internal; `bt` logs `mode=psram`; with MSYS/ACL raised to 12 after the first scan returned `BLE_ERR_MEM_CAPACITY`, `bt scan 5` listed 3 devices. Internal free before stop 34,739 B, after 73,003 B; PSRAM 10.4 MB free. Pairing a pager is still pending |
| Input | BLE map migration / raw codes | V (unit) | Existing settings files used to keep an empty map because older builds always wrote the array; `bleMapVersion` now distinguishes "never configured" (seed Left/Right/PageUp/PageDown) from an explicit empty choice. Unit: `btmap: default-left-back=1 default-right-forward=1`. One-byte vendor reports (1..0x7F) reach the capture page as raw keycodes; unknown keyboard usages are no longer dropped before mapping |
| Input | BLE reconnect after a link drop | U (pager pending) | The last selected peer is reconnected automatically after a disconnect: 4 s delay, at most 5 attempts, cleared by an explicit disconnect/forget/end so a pager left off cannot spin. `poll()` drives it from the UI task; no extra task or stack |
| Input | BLE page-turner defaults and decode | U (host; pager pending) | Fixed against kiikoread: a fresh map now has Left/Right/PageUp/PageDown -> page back/forward (an explicit saved empty map stays empty), keyboard reports compare the usage **set** instead of slots, bonds store addr/name under separate NVS keys (old 48-byte records are dropped), consumer reports are debounced to one page per 500 ms with no fake 0x80 repeat, and the scan is active so names appear. Host: `test/ble_hid_decode` + default-map checks |
| Display | Local ghost clean | V (mechanism) / eyes pending | `cleanWindow()` was falling back to a whole-screen GC16 although the vendor port carries `epd_hl_update_area_full()`; a UI clean now force-drives only the dirty rectangle (same-colour conditioning kept) and falls back to full only on an area error. `CMD:cleanrect x y w h` returns ok=1 for two rects; the panel photo is still needed to confirm only that area was driven |
| Display | VCOM compare | U (needs eyes) | `CMD:vcom <900..4000>` writes the TPS65185 VCOM for the next power-on (reboot restores the 1200 mV default). The vendor default is 1200; kiikoread measured 3000 as its unit's optimum, so this is the bench to compare 1200/1600/2000/3000 on the glass before changing anything permanent. `measure_vcom` is still unimplemented (no readback) |
| Power | Charging status row | V (dialog) | Settings → Controls → Charging opens a persistent modal (not a one-frame status card) with the BQ27220 mV/mA/SOC and the CX25601N VBUS/CHG names. Screenshot shows `4374 mV 0 mA 100% | VBUS: none CHG: CV`; VBUS=none with CHG=CV is what the charger reports on this debug-powered unit and needs a wall-charger check. Read-only by design: VREG/ICHG are undocumented |
| Power | USB-less evidence | U | `battlog <min>` samples the BQ27220 once a minute to `/.crosspoint/power.log`; the remaining minutes persist in `/.crosspoint/battlog` and resume after a reboot (verified `battlog 2` -> reboot -> `battlog: resumed 2 min`); every light-sleep attempt appends a `wake reason=<timer|power|failed>` line and every boot a `boot reset=...` line, so a cable replug can be read back automatically. `scripts/analyze_power_log.py --last-session --strict --require-battery` gates the window (panic/refused park fail it), and `CMD:SLEEPBADGE 1` screenshots the badge without sleeping. Steps in `docs/plus-usb-less-test.md` |

## Remaining hardware decisions (2026-11-16 audit vs vendor/kiikoread)

| Item | Current state | Reference | Why it is not changed yet |
|---|---|---|---|
| VCOM / black level | 1200 mV (`EPD_VCOM_MV`); `CMD:vcom <mV>` compares live, reboot restores | Vendor 1200 with 1600/2000 presets; kiikoread measured 3000 on its unit | Needs the user's eyes on this glass; a blind default change would trade contrast for lifetime |
| CX25601N charge control | Read-only monitor in Settings → Controls → Charging (persistent dialog: `mV mA SOC | VBUS CHG`, screenshot-verified 2026-11-16); software 3.1 V guard + P1.3 pulse; no fast-charge UI | Vendor 0.5/1/1.5 A page; kiikoread 500↔1000 mA with IINDPM | Cell VREG is undocumented; writing it is a guess. The monitor is the safe half; current-limit writes still need the pack datasheet |
| BATFET cutoff | Not written; software guard is the safety net | Vendor/kiikoread 3.1 V register | Needs a supervised battery-only session |
| Touch deep sleep | Not configured | kiikoread `0xA5=3`, reset + `0xA4=0` on wake | Touch is not a wake source; a wrong sequence can leave the panel without touch until reboot |
| USB MSC eject | Every exit reboots (`restartToHomeAfterStorageHandoff`) | Vendor `ReclaimSdAfterUsbDown` reuses the volume | One known eject wedge; no-reboot reclaim is a separate storage-lifecycle task |
| 4G SIM/status UI | IP + CSQ/dBm row; no SIM switch or signal bars | Vendor network tab has both | No modem unit; CSQ/CEREG probes already use try-lock so the UI never waits on a busy modem |
| Haptics | 35/50/70 ms steady-on | Vendor 50 Hz soft PWM at 14/18/20 ms | Motor polarity/feel must be checked on hardware before changing the waveform |
| Camera / 4G / BLE pager | Code present; no module/pager on this unit | Vendor/kiikoread | Hardware-blocked (B), listed in the batches above |
| Light-sleep pickup wake | Not armed; light sleep wakes on the power key (EXT1 GPIO2) and the timer | kiikoread `main/sleep.h`; vendor `power_policy_standby_lp.cc:132-148` | The vendor Plus shares SC7A20H INT1 with the TCA INT on GPIO2 and its policy **stays standby unless POWER evidence is present**, so pickup wake is a kiikoread-only enhancement. Enabling it needs the AOI1/HPIS1 sequence and a measured false-wake/drain run; not enabled blind (2026-11-16 audit) |
| Idle auto power-off | Only the explicit power card exists | Vendor power tab | Needs the supervised battery session (BATFET/UV holds) |


## Reference-only kiikoread features (not CPYOS requirements)

The e4plus reference (`kiikoread rc110`) has three product features the shared
CPYOS activity layer never adopted. They are not vendor-Plus hardware paths and
were not part of this port's scope; each is listed here so the gap is explicit:

| Feature | Reference | Why not in this port |
|---|---|---|
| PIN screen lock + idle auto-lock | `main/lock_pin.c`, `lock_pin_flow.c`, `auto_lock.h` | Product decision: CPYOS uses the power-key standby overlay; a PIN would add a second unlock state machine and a new settings surface |
| Settings/reading-history backup to SD | `main/settings.h`, `book_history_backup.c` | CPYOS has `RestoreSystemSettings`; a full backup/restore of settings, progress and stats is a separate product feature |
| File-browser search | `main/apps/file_search.c` | The shared `FileBrowserActivity` has open/delete/rename/move; adding a keyboard-backed search is a shared-UI feature, not a Plus-specific gap |

## Deliberately not ported (with reasons)

These are the remaining vendor/CPYOS features that are **not** in this port. Each
has a concrete blocker; none is silently missing.

| Feature | Why not | What would unblock it |
|---|---|---|
| PDF (MuPDF) | **Implemented as an opt-in build** (`CPYOS_PDF=1`): the shared reader plus a module loader; the RISC-V MuPDF engine is loaded from `/.crosspoint/pdf/pdfmod.bin` into PSRAM and executed through the PSRAM MMU table, so app0 keeps its size. Assets (font pack + CMaps) are one PFPK bundle on the card. Pairing uses the ELF SHA at image 0xb0 (esptool writes it automatically). The update flow uses a per-tag manifest; the release workflow now builds and uploads the engine, the asset bundle and the manifest with the firmware | Real-network manifest fetch with a user Wi-Fi (local HTTPS update already verified) |
| Plugin `/api/crypto` RSA/PKCS#12 ops | The shared server serves them from wolfSSL; this port links PSA instead and has no import path for caller-supplied PKCS#8/PKCS#12. `random`/`sha1`/`sha256`/AES are implemented; the rest answer an explicit error | Link wolfSSL (flash/RAM cost) or add a PSA key-import path |
| Touch firmware upgrade (FT6336U v03) | The unit runs v03; vendor **v2.0.79 now targets V04** and adds retry/logging. A wrong image can brick touch, and the upgrade binary is not in this repository | A unit with older FW, the V04 signed image and a recovery path; see `docs/engineering/metalio-eink4-plus-v2079-delta.md` |
| Vendor-layout data packs | The stock `model`/`resources`/`font_data` partitions are vendor-owned; CPYOS loaders use offsets relative to the CPYOS spiffs base | A partition-aware pack layout for the stock table |
| CPU DVFS (160/240/320) | This S31 build accepts `esp_pm_configure` but the clock never leaves 320 MHz (measured); no supported equivalent | A working PM transition on the SoC (not a code change we can make) |
| CX25601N BATFET cutoff / charge parameters | Needs measured cell parameters; the software 3.1 V pulse is the current guard | A supervised battery session and the pack datasheet |
| WeChat mini-program bind/push | **Developer resource subset implemented** (binding code + BOOK/BADGE/FONT push + download ack) through the documented `X-Resource-Key` API; the vendor cloud screen/WorkBuddy/assistant services remain out of scope | Device test with a real account and a mini-program push; `.ebook`/`.ef` remain unsupported |
| Real-time translation / cloud voice beyond PTT | Needs the vendor cloud ASR/translation service; the local path is push-to-talk only | A user-supplied compatible server |
| Vendor wallpapers / sys-mon / factory test / MCP server | CPYOS standby images already cover wallpapers; the others have no consumer in this UI and the MCP surface depends on the AI voice channel | Product decision + the corresponding server |

## Next verification order

1. The physical BLE page-turner (pairing + key mapping) — the only input path
   that still needs hardware; pairing also needs a peer that is not the phone
   used for the scan.
2. Water-ripple look on the glass: enable 设置 → 阅读 → 翻页效果 → 水波纹 and
   turn a few pages; `CMD:WIPE 1|-1` is the no-settings A/B.
3. `sdpark` is verified (`read1=40 … match=1 contiguous=1`, 2026-11-16); next is
   standby light sleep over an open book (power key + timer wake), then a BT
   reset / AI voice start while 4G is attached (the `cell-recover` re-attach),
   then haptic feel at weak/medium/strong.
4. LAN browser pass: `/plugins-run` executes a test plugin job; Settings shows a
   `mount:"settings"` plugin; `/api/opds` and `/api/wifi` add/edit/delete, and
   the credential files stay unchanged when a request omits the password.
5. OTA: the Plus uses its own CloudZao protocol 1.1 path (`plus_ota`), not the
   shared Read Pico `OtaUpdater`. Test-channel query is live-verified; the
   stable 404 is expected until a stable version is published. Release CI is
   `cpyos-plus-*`; see `docs/plus-developer-resources.md`. Power-off is a PMU
   handoff; see `docs/engineering/metalio-eink4-plus-gaps.md` §2/§2a.
6. Battery-only operation stays gated on the UV-cutoff/power-off port (§2a).

## Memory budget (measured 2026-11-16, shell image)

| Point | Internal free / largest | Note |
|---|---:|---|
| Boot, after emoji/font setup | 110,843 / 63,488 B | before the activity stack takes its share |
| Home (InxRecent), idle | 73,263 / 27,648 B | `[hb]` heartbeat and `slpdiag` |
| Settings / My / BT-audio page | ≈69–70 KB free / 27,648 B | page open, no network (Settings 69,383; BT audio 69,967) |
| Wi-Fi scan / after `radiooff` | 49,111 → 73,023 B | `NetworkStartup::prepare()` reclaims font caches; no leak across a second cycle |
| BLE host running / after stop | 34,739 / 27,648 B → 73,003 B | PSRAM host profile |
| Voice worker | largest 27,648 B at start | 64 KiB PSRAM stack (~52 KiB high-water); refuses below 16 KiB largest |
| After a transfer/network session | 56.6 KB free / 19.4 KB largest | one-time server/lwIP retention, not cumulative; reboot restores 73 KB / 27.6 KB |
| After BLE start + stop | 56.5 KB free / **15.4 KB largest** | NimBLE teardown returns the bytes but leaves the heap fragmented; the voice page's 16 KiB guard then shows its low-memory message instead of starting (no crash). A reboot restores the block |
| WeRead time-sync worker | 48 KiB PSRAM stack | `Operation` ~8 KB on that stack; no internal-flash writes |
| Voice-memo worker | 8 KiB internal stack | It writes SD, so it must not run from PSRAM |

No page needs a contiguous internal block for TLS: `src/main.cpp:1110` points the
wolfSSL allocators at PSRAM, so the handshake no longer depends on the ~27 KB
largest block the panel/audio queues leave behind. Large containers (JJWXC,
WeRead, browser) live in PSRAM. The two remaining hard floors are the voice
worker (16 KiB largest) and BLE (48/16 KB reader, 40/12 KB explicit start).

## Bench console hooks (for scripted device tests)

`act` prints the current activity name, `ring <n>` moves an activity's selection,
`sel <n>` sets it absolutely, `confirm` activates it, `key <name>` sends a key,
`tap <x> <y>` taps logical coordinates. Storage: `sdwrite`, `sdstress <n>`
(write + full scan per round), `sdremount`, `sdpark` (opens a file, parks all
handles, restores, and verifies the stream continues at the same offset — the
light-sleep path without sleeping). JJWXC logs `state -> N` on every page
change.

## Parity gaps vs Read Pico — 2026-11-28 four-domain audit

Four read-only audits (network/radio, power/sleep/input, display/refresh,
fonts+packs+i18n+PDF+diagnostics) each reported `path:line` evidence, and every
finding below was re-checked in code before being written here. The question was
never "does Plus compile" but "does the shared rule actually reach the Plus
binary". Paths are relative to this repository root.

Classification used throughout: **defect** = accidental divergence, fix it;
**silent** = it produces a wrong answer the user cannot see; **gap** = a
readpico capability the port never took; **deliberate** = documented choice or
hardware/toolchain limit, do not "align" it.

### A. Silent-wrong (fix before any other Plus work)

1. **The cellular guard lives on one of four teardown levels.**
   `releaseRadio()` keeps the modem up (`src/NetworkStartup.cpp:599-608`), but
   `shutdownStation()` (:555) and `powerDownRadio()` (:572) call
   `WiFi.mode(WIFI_OFF)` → `plus_cellular_stop()`
   (`ports/metalio_plus/components/cpyos_ui/compat/WiFi.cpp:297-301`). Callers
   Plus compiles: `WeReadActivity.cpp:563`, PixelSwitch `:304`, AirPage `:300`.
   On a 4G unit, leaving WeRead silently kills the transport the user configured
   as always-on, and bringing it back pays the 45 s cold attach inside the
   command gate. Fix shape: one owner entry with a `Level` enum doing the
   cellular test once — not another `#ifdef` at the reported call site. (This is
   the same failure class the 0.8.0 Wi-Fi closure had to reach every teardown
   site for.) *defect, med-high confidence; needs a 4G unit to observe.*
   **Done 2026-11-28:** `runTeardown()`/`teardownRadio()` own all five levels and
   make the cellular decision once (`CROSSPOINT_PLUS_PORT` only); the four public
   entry points are thin wrappers with unchanged sequences; host gate
   `scripts/tests/test_radio_teardown_owner.py` (7 checks, 3 self-mutations).
2. **Data packs: a version-pinned channel from the GitHub release.** CloudZao
   carries one app image and no data partition, so a market update left
   i18n/emoji/core/pinyin/hyphen at the previous build (33 languages silently
   falling back to English, or missing glyphs, with nothing on screen saying
   why). `plus_ota.cpp` fetches `cpyos-<base>/plus-packs.txt` and falls back to
   `cpyos-plus-<base>/plus-packs.txt` (`src/network/PackRelease.h` strips `-e4p`
   and the `-plus` test infix and orders the two), validates it through
   `partition_pack::validate()` — the
   same four refusals Read Pico's `OtaUpdater` shares, including the 12 factory
   bytes at spiffs+`0x80000` — and writes only what differs, size+SHA-256
   verified before the first erase and each range re-hashed after. The update
   page shows the state (language pack vs image, core tier from
   `cjk_core_<tier>.dat`) and repairs in place, then restarts. The app update
   stays on CloudZao (`CPYOS_OTA_DISABLED=1` unchanged).
   *Done in dev (compile/syntax verified); one device round needed.*
3. **`flash_dev.sh` can flash a pack the boot will reject.** CI deliberately
   copies the port-generated pack first ("a pack built from the source tree's
   all-language header is rejected at boot",
   `.github/workflows/cpyos-plus-release.yml:187-192`), while
   `ports/metalio_plus/scripts/flash_dev.sh:18-20` regenerates the manifest from
   repo `build/i18n_pack.dat` with no such step → `KeySignature`/
   `ContentSignature` refusal (`lib/I18n/I18nPackFormat.h:77-78`) → English
   fallback on a bench unit that "flashed fine". *defect (missing gate), med.*
   **Done 2026-11-28:** `scripts/stage_port_packs.py` copies the port-built pack
   when present and refuses without an explicit `--allow-repo-packs`; test
   `test_stage_port_packs.py` (5 checks, mutation).
4. **Two scan watchdogs with opposite remedies.** The shared
   `armScanWatchdog` extern resolves to an empty stub
   (`ports/metalio_plus/components/cpyos_ui/stubs.cpp:5-6`) while the port's own
   windowed-scan watchdog calls `esp_restart()`
   (`components/cpyos_ui/HalDisplay.cpp:98-118`). Read Pico records `PNL-*` and
   degrades to a full push; Plus reboots with no fault code left behind. *silent,
   med.*
   **Done 2026-11-28:** the port raises `PNC-08` (and `ScanWatchdogAbsent` if the
   task cannot start) before restarting, and the shared `arm/disarm` stubs now
   forward to the port's own arm/disarm.

### B. Evidence surface the port never took (this blocks fixing A and C)

Read Pico's self-proving machinery lives in `src/main.cpp` / `lib/hal`, both
replaced on this port (`components/cpyos_app/CMakeLists.txt:41-42` excludes
`src/main.cpp`; the port ships a 185-line `components/cpyos_ui/HalSystem.cpp`):

| Evidence | Read Pico | Plus |
|---|---|---|
| `crash_report.txt` writer | `lib/hal/HalSystem.cpp:309` | absent |
| crash history / `crash#N` streak | `getCrashHistory()` | `components/cpyos_ui/HalSystem.cpp:115` returns `{}` |
| failed `new` size on the crash screen | new_handler records bytes+heap | `portNewHandler()` (:31) names `bad_alloc`, no size |
| coredump | `platformio.ini:1176` `ENABLE_TO_FLASH=y` | `sdkconfig.shell:3456/3460` `ENABLE_TO_NONE` |
| STUCK loop-heartbeat forensics task | `src/main.cpp:212/1757` | absent (file excluded) |
| memory ledger / `--wrap` malloc set | `platformio.ini:1284-1293` | not compiled, no `CROSSPOINT_MEMORY_LEDGER` |
| refresh statistics console (`PUSHSTATS/GRAYSTATS/REFRESHMAP/PHOTODEMO/DU/BAND`) | `CMD:` in `src/main.cpp` | absent; port console (`shell_demo.cpp:963-980`) has no refresh counters |

Consequence: `exp/refresh_soak.py`'s 38 assertions — the harness that certified
every refresh change since 0.8.x — cannot run on Plus at all, so every display
claim below is code-evidence only. Closing B is the precondition for verifying
C, and it is the same argument as "a field report must be decidable from a
photo": the counters have to exist on the screen or in the port console, not only
in the excluded file. *gap, high.*

**Status 2026-11-28 (compile/syntax verified, no device yet).** The evidence
surface above now exists in the port: `getCrashHistory()` reads the shared
`fault::` ring (with a new `abnormalBootStreak()`), `/crash_report.txt` is written
at boot from the RTC record, `portNewHandler()` records the requested size
(`new=<bytes>B heap=<free>K/<largest>K` on the crash screen) and the exception
type, a STUCK heartbeat task dumps activity/heap/mutex holders and records
`TSK-08` without rebooting, the windowed-scan watchdog raises `PNC-08` before its
`esp_restart()`, the shared `arm/disarmScanWatchdog` now forwards to the port
implementation instead of doing nothing, coredump-to-flash is enabled in
`sdkconfig.defaults` (takes effect on the next `idf.py reconfigure`), and
`power.log`/`wake.log` are written side by side. Refresh-statistics console
commands remain absent; the read-only Settings page ("Status") is the shared
replacement on both boards. One build-level fact learned here: the shared task
dump needs FreeRTOS' trace facility, which the Plus sdkconfig had off (the
function had never been referenced on this port before), so the shared dump now
degrades to lock holders with a named reason when the facility is absent, and
Plus enables `CONFIG_FREERTOS_USE_TRACE_FACILITY` (measured cost 976 B of app).
Device evidence (a real abort, a wedged scan, a coredump decode) is still
required.

### C. User-visible divergence (measurable once B exists)

1. **Wi-Fi failure causes collapse to one sentence.** `tracksRadioEvents()` and
   `lastDisconnectReason()` return `false`/`0` under
   `CROSSPOINT_PLUS_PORT` (`src/NetworkStartup.cpp:355-361`, `:379-383`) even
   though the port receives the real code and throws it away after logging
   (`compat/WiFi.cpp:119-122`), and compat `begin()` returns `WL_CONNECT_FAILED`
   for every failure, never `WL_NO_SSID_AVAIL` (:281-295). So
   `wifi_attempt::classifyFailure(status, 0, false)`
   (`src/activities/network/WifiAttempt.h:84-91`) can only ever say
   timeout/generic — wrong password is indistinguishable from a missing AP, for
   the sheet and for every consumer (JJWXC re-cache, browser, font extras, OTA).
   Cheap: latch `d->reason` in the compat layer and let the shared owner read it
   instead of hard-coding 0. *defect (fix not reachable), high.*
   **Done 2026-11-28:** the compat layer latches the 802.11 reason and the
   disconnect count, `begin()` maps "AP not found" to `WL_NO_SSID_AVAIL`, and
   `NetworkStartup` returns the latched values on Plus (readpico's event-clock
   path untouched). `test/wifi_attempt` pins the IDF constants against the real
   IDF 6.1 header. Honest limit: reason 15 (4-way handshake timeout) still reads
   as a timeout — 802.11 cannot separate a wrong passphrase from a marginal
   signal, and readpico's existing classifier makes the same choice.
2. **Reader page turns lose two optimizations through one capability bit.**
   `supportsAsyncRefresh()` (`components/cpyos_ui/HalDisplay.cpp:476`) and
   `supportsTextOnlyCombinedBase()` (:662) both return false; the second is a
   hard input to `EpubReaderActivity::pageCacheEligible()`
   (`src/activities/reader/EpubReaderActivity.cpp:4275`), so idle pre-rendered
   page cache is off as well. The synchronous GL16 cost is already recorded in
   this file (`gray GL16 ~869ms`), against Read Pico's ~300 ms DU page, so
   "Plus feels slower to turn" is structural, not imagined — but the exact
   multiplier is unmeasured here. `pageCacheEligible()` names all ten inputs in
   its log (:4329-4345), so once B lands this is one line to confirm. *gap,
   high; needs vendor-stack work for the async/combined-base halves.*
3. **16-level area commits ignore the rect** (`components/cpyos_ui/HalDisplay.cpp:717-725`)
   → every grayscale partial update re-drives the whole sheet. Documented as a
   fallback ("the vendor area scan drives whole lines anyway"), so the cost is
   driven pixels/ghosting rather than time, but the UI path still pays a full
   scan. *deliberate-with-cost, high on code, user impact unknown.*
4. **Autohinter is off on this port, on by default on Read Pico.**
   `platformio.ini:83` `-DFREEINK_FONT_ENABLE_AUTOHINT=1` (comment: the 2-bit
   quantizer needs it) vs `components/freeink_font/CMakeLists.txt:29`
   `FREEINK_FONT_ENABLE_AUTOHINT=0` citing an unhinted A/B. Thin strokes and
   small text can therefore differ between the two boards with no hardware
   cause. Changing it is a photo-gated decision, not a flag flip. *divergent
   default, med-high.*
5. **Scan policy stubs.** The sheet asks for all-channel + RSSI-sorted scans
   (`src/activities/network/WifiSelectionActivity.cpp:956-957`),
   `setScanMethod`/`setSortMethod` are empty (`compat/WiFi.h:75-76`). Plus scans
   all channels anyway (`compat/WiFi.cpp:445-449`) but keeps driver order, so
   saved-network auto-connect can pick a different BSSID than Read Pico.
   *defect-minor, high on code.*
6. **No idle high-voltage rail release.** `idlePowerTick()` returns false
   (`components/cpyos_ui/HalDisplay.cpp:631`) and the port main never calls it,
   while Read Pico drops the rails 8 s after the last push
   (`src/main.cpp:3768`). Partly compensated: this port powers the rails down
   after each scan (:267-268) and each push holds a power lock, at the price of a
   PMIC ramp per frame. `waitForScanIdle()` → true (:629) means the
   present-barrier before SD writes is vacuously satisfied; that is safe only
   because pushes here are synchronous. *mixed deliberate/gap, med.*

### D. Deliberate or hardware — keep, do not "align"

Fixed 320 MHz and the no-op `HalPowerManager::Lock` (DFS unavailable on this
SoC build, `components/cpyos_ui/HalPowerManager.cpp:207-212`); power-off via the
TPS65185 P1.3 pulse instead of deep sleep (`powerOff()` :202-205), with
`startDeepSleep()` a deliberate refusing stub
(`components/cpyos_ui/HalGPIO.cpp:519-525`); CloudZao/partner-API OTA instead of
the GitHub manifest/mirror machinery (both compiled, only the vendor path taken);
a second web server/WebDAV/upload implementation
(`main/webdav.cpp`, `ws_upload.cpp`, `web_transfer.cpp` replace the excluded
shared ones — a standing "fix must be ported twice" risk, not a current gap);
PDF engine in SD→PSRAM with its own layoutKey `0xEE4B634F`
(`src/pdf/PdfModuleApi.h:134-138`); `lendFrameBufferStorage()` nullptr (the FB
already lives in PSRAM); empty overlay-plane grayscale API surface (documented
caps; no product path calls it); `power.log` here vs `wake.log` on Read Pico for
sleep evidence — one name, or both names documented, before tooling assumes.

### E. Premises the audit disproved (write these down so nobody re-investigates)

- **Font tiers are at parity, not divergent.** Both boards ship the 3,500-tier
  core (`scripts/generate_data_manifest.py:121` `CORE_TIER_POLICY="3500"`,
  `plus-cjk_core_3500.dat` 642,887 B at +0x15C000) and embed the same UI subset
  + `cpyos_ui_ext.def`; 8,105 is a font-extras download on **both**. Note the
  table split: the product table is `partitions_plus_ota.csv` (deliberately
  byte-for-byte the Read Pico table — app0/app1 `0x660000`, spiffs `0xCD0000`),
  while `partitions.csv` is the legacy single-slot layout whose header comment
  still described an 8,105 core at +0x180000; that comment is corrected here so
  it cannot be mistaken for the current layout.
- **Plus does have a real light sleep** with a hardware park sequence
  (`components/cpyos_ui/HalPowerManager.cpp:317-490`); only
  `shell_demo.cpp:4044`'s comment still says otherwise.
- **The shared `esp_wifi_deinit()` in `releaseRadio()` is not a hazard here**:
  `compat/WiFi.cpp:175-199` probes with `esp_wifi_get_mode()` and re-inits, by
  design, precisely for that call.
- **The band/partial-refresh chain, 16-level canvas, GrayCoverage AA, box-average
  downscale, `_g8` thumbnails, clock-tick banding, water-ripple row and the
  0.8.4/0.8.6 hardening are live on this port** because
  `FREEINK_DEVICE_READPICO=1` is defined here too
  (`components/cpyos_app/CMakeLists.txt:206`) — do not assume a readpico-guarded
  branch is dead on Plus.
