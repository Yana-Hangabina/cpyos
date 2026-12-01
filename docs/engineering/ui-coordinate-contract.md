# UI coordinate contract

Status: implemented on `work/ui-contract` from dev `6b474133`.

## Goal

UI code is authored in a theme's logical design space; the renderer is the only
place that converts it to panel pixels. Reader content, selections, images and
sleep screens keep native-pixel semantics. A board/theme/DPI/user-scale change
must not require editing individual draw sites.

## Spaces

| Space | Owner | Used by |
|---|---|---|
| Physical | HalDisplay / epdiy | panel scan, rotation |
| Native | `GfxRenderer::CoordSpace::Native` | reader text/pagination, selections, images, sleep/splash, framebuffer regions, window pushes |
| Design | `GfxRenderer::CoordSpace::Ui` | every activity UI by default (lists, settings, home, apps, chrome, popups, games) |

`Activity::uiLayoutMode()` defaults to `Canvas` (design). Reader activities,
`SleepActivity`, `BootActivity` and `ImageViewerActivity` override it to
`Native`; mixed surfaces (reader chrome/toolbars) install nested
`GfxRenderer::ScopedCoordSpace` scopes.

## Viewport

`lib/GfxRenderer/UiViewport.h` is pure integer math:

- `DesignSpec{width,height}` is the portrait design size the theme's artwork was
  authored against. Empty means "design == the device's own logical size", which
  is the correct default for every panel whose screens lay out from
  `getScreenWidth()/getScreenHeight()`.
  `CpyTheme` names `684x1216` **only** on Read Pico; other panels must not
  inherit that portrait spec merely because they share the high-DPI metrics —
  on a different logical shape `resolve()` would letterbox the whole UI. The
  Metalio Plus reports 684x1216 at runtime (its E0470 panel is the same
  1216x684 scan frame), so it renders identically today; the split keeps a
  future panel from inheriting the wrong spec. UI scale still applies with an
  empty spec: the viewport shrinks exactly by the user percent.
- `resolve()` composes the panel's oriented native size with the user percent
  (`SETTINGS.uiScalePercent`) into a rational permille. The setting is 100..125:
  a 75% downscale produced mixed-size glyphs after a runtime 125->75 change on
  the Plus (fresh boot at 75 was clean), which points at face reconfiguration,
  so the option is parked until that path is fixed.
- `Viewport::toNative()` / `toDesign()` map points; rectangles must map **both
  edges** so adjacent controls share a boundary.
- Length mapping keeps a non-zero source at least one native pixel, so a 1px
  hairline or gap cannot disappear.
- A portrait design spec swaps axes in landscape; one theme table serves both.

At 100% on 1216x684 the viewport is exactly native and every mapped draw is
byte-identical to the pre-contract path.

## Renderer rules

- `getScreenWidth()/getScreenHeight()` return the active space; use
  `getNativeWidth()/getNativeHeight()` for physical work.
- Every public drawing primitive maps geometry when the active space is `Ui`
  and then enters a `Native` scope for rasterisation. Glyphs are rendered at
  native point sizes; bitmap glyphs are never scaled by the viewport.
- `getTextWidth`, `getLineHeight`, ascender, space and kerning metrics return
  active-space units. Measure native once per run, convert once.
- `ClipScope` and `RoundedClipScope` save raw native clip edges and restore
  them directly; never round-trip them through `setClipRect`.
- `displayWindow` / `displayPanelWindow` take physical-panel rectangles and are
  **not** mapped. `readFramebufferRegion`, `writeFramebufferRegion`,
  `getRegionByteSize` and the copy helpers take logical rectangles and do map.

## Themes, fonts and assets

- Themes report their authored `DesignSpec`; they do not scale metrics.
  `UiHighDpiProfile` remains the CPY metric table, not a layout policy.
- `Typography::apply()` reads the renderer viewport and loads the native point
  size for each role (`designPt * scale`). The system pack registers a reader
  id for every 10..34pt face, so scaled UI never resamples glyph bitmaps.
- `Typography::pointsForCurrent()` is the role table Font Extras and SD UI
  tables must follow; `pointsFor()` remains the design-unit table.
- Icons are selected at native size where possible; `drawMaskAA` may area-average
  a mask when the destination size differs. Avoid fractional 1-bit upscaling.

## Input

- `GfxRenderer::tapToLogical()` / `logicalToTap()` use the active space.
- `ActivityManager` installs the activity's space around `onEnter`, `loop`,
  `render`, `renderIdle` and `onExit`.
- FreeInkUI's `DeviceContext` carries native size and scale; `touchToLogical()`
  maps panel-native touch to design units before hit testing.
- Reader overlays that use FreeInkUI (toolbar) run in `Ui`; reader content runs
  in `Native`.

## Reader

- Reader content viewport is native. `readerChromeMetricsUi()` computes the
  header/footer in design units; `renderContents` converts those bands to native
  before pagination.
- `Section`/page caches key on the native content viewport, so a UI scale or
  chrome change that alters the content rect invalidates them naturally.

## Fixed-height screens

Scaling shrinks the logical viewport (125% on Read Pico is 547x973), so a stack
of absolute offsets tuned for 1216 px can run under the tab bar. Screens must
derive vertical anchors from `bodyRect()` / `getScreenHeight()`:

- `MyActivity` records tab: `recordsLayout()` keeps the original absolute stack
  (bars 96, 24 px heat cells, three book rows, achievements row) whenever the
  body is at least 932 px tall — byte-identical at 100% — and otherwise shrinks
  the bar height and heat cells and drops book rows/achievements until they fit.
  Drawing and hit zones both read it.
- `MyActivity` settings tab: the 2x2 cards stay 296 px when they fit, otherwise
  the tile height (and its row height) shrinks; the about row follows the tile's
  real height instead of `kCardH`.
- `src/activities/home/FindBooksPlan.h` (Find books): the arrival row plus four
  source cards is a fixed stack whose card floor grows with the type scale
  (header block + insets + capsule). At 125% that floor no longer fits the
  759 px body, so `planFor()` keeps the authored plan whenever it fits and
  otherwise compresses margins, the arrival row, the gaps, the card insets and
  the capsule until `stackHeight() <= body`. The plan is the single source for
  the drawing and the hit rects; `test/find_books_plan` pins both branches.
- The Wi-Fi sheet (`WifiSelectionActivity::sheetGeom`) sizes its network list
  from the rows it actually shows (capped at five) instead of always reserving
  five, so a short list has no phantom row and the sheet never extends past the
  body.
- A new screen with a fixed stack should follow the same pattern: one layout
  struct used by drawing and hit testing, base branch that reproduces the
  authored geometry, compressed branch that only shrinks flexible blocks.

## Debug

- `CMD:UISCALE <100..125>` changes the percent, applies geometry/type changes and
  repaints. A viewport change marks a full-redraw request; the render loop clears
  the retained frame (and gray pages white-fill their canvas) before the first
  frame at the new scale, so no previous-layout pixels survive.
- `CMD:UIVIEWPORT` prints activity, active space, native/design size and scale.
- Host test: `src/UiViewportTest.cpp` (see `src/ui_viewport/run_ui_viewport_test.sh`).
- Device sweep: `exp/ui_scale_shots.py` (raw frames per scale), `exp/ui_scale_shots_png.py`
  (PNG for review) and `exp/ui_scale_report.py` (ink bbox / edge ink, to spot content
  clipped at a viewport edge or a letterboxed screen).

## Verification status (2026-11-25)

- `readpico_pdf_jjwxc` (the target the device runs: `partitions_readpico_xip.csv`,
  6.0 MiB app slots, 2.0 MiB spiffs): SUCCESS, RAM 94,144 B (28.7%), linked Flash
  5,929,547 B of 6,291,456 (94.2%), `firmware.bin` 5,934,816 B (sha256
  `941665e761760e1d9f1fa8b33972af4c38cac98fafe3dcd6dc8e7c772bdc8694`, archived as
  `artifacts/ui-contract/readpico-ui-contract.bin`), leaving ~357 KiB in app0. The
  image is flashed to app0 (0x10000) and app1 (0x610000), boots with the JJWXC app
  and data partition intact, and `exp/refresh_soak.py --no-photo` passes 36/36.
  New symbols (`MyActivity::recordsLayout`, `CpyTheme::uiDesignSpec`) are linked.
  `UiViewport` host test ALL PASS (incl. empty-spec zoom cases); settings row/icon
  tests pass. The earlier "XIP does not fit" note came from this worktree's stale
  5.5 MiB table; dev had already grown both slots to 6.0 MiB on 2026-11-24.
- `ports/metalio_plus` (ESP32-S31, JJWXC, UI/activity probe, no PDF): SUCCESS,
  `cpyos_metalio_plus.bin` 6,461,040 B (slot 6,684,672 B). Shared renderer/theme/touch
  code compiles on both targets.
- 100% device sweep completed before the later 125% run: home, library, four settings
  tabs, text settings, keyboard, 2048, Sokoban, tools, browser, Wi-Fi, standby all
  rendered without overflow/regression.
- **Read Pico 125%**: rebuilt, flashed to both slots + data, and swept 23
  screens (`artifacts/ui-scale/125`): Home, My (tools/records/settings),
  four settings categories, text settings, keyboard, 2048, Sokoban,
  apps, browser fixture, Wi-Fi, JJWXC, standby, stats, plugins, app visibility.
  Fixed after that first sweep: the records header now stacks by real line
  heights (the serif total printed through the delta line and the month title
  sat on the weekday labels), the lower sections follow that push, the keyboard
  drops its horizontal gap above 100% because ten columns overflowed the right
  edge, and the reading-stats cards derive their height from the space above the
  hint band. Their titles keep the full localized text and drop the chevron when
  reserving it would force an ellipsis; only the longest five-character label
  ("阅读热力图") still ellipsizes, and the card shows the full name again as its
  subtitle. The re-captured 125% keyboard fills the width without clipping and
  the 125% stats cards all fit above the hint band (device frames, 2026-11-26).
  A second pass with `exp/extended_ui_shots.py` pushed into the pages behind
  CONFIRM and captured them at 125% too: the JJWXC cache queue, the dictionary
  lookup surface, the browser page menu and bookmark list, the per-book reading
  stats detail (78h 15m / ring / counts) and the plugin/visibility lists. All
  keep their content inside the card or sheet; the one observed nit is a long
  body line in the missing-glyph prompt ending in an ellipsis. Settings value
  pickers were captured too (`33`–`41`): the option popup draws its 12.5 %
  style scrim, the white card with the 2 px outline, and outlines the value in
  force (`39_sys_wifi.png` shows 提示音音调 with 柔和 outlined). Navigation in
  that batch is row-relative (the settings ring starts on the first row), so a
  few frames show a neighbouring picker rather than the page named in the file
  name; the surface class being verified is the popup itself. The network and
  transfer surface (`42_transfer`) also renders at 125 % in its unconnected
  state: the "current network" and "web page upload" cards plus the 网络模式 /
  WiFi / 蓝牙 rows stay inside the content column. The web-server page behind it
  still needs a reachable AP to exercise.
- The image's `esp_app_desc` reports `project_name=cpyos-public` and a
  `cpyos-0.8.0-…` version: the shared `libesp_app_format.a` in
  `~/.platformio/packages` is written by whichever tree built last, and this
  worktree reused it. The linked code, macros and core are this branch's; only
  the descriptor strings come from that shared archive (same caveat as
  §23.6g/§6 in AGENTS.md).
- The XIP PDF table in this worktree was stale (5.5/5.375 MiB slots) when the
  first estimate said the UI build did not fit; the dev table is 6.0 MiB app
  slots with a 2.0 MiB spiffs, and dev's own XIP image is 5,928,928 B, leaving
  ~362 KiB. The UI build is therefore tested on `readpico_pdf_jjwxc` too.
- `Metalio Plus` (S31, shell + JJWXC, 684x1216): 100% and 125% sweeps captured
  from the board (`artifacts/plus-ui-scale/{100,125}`, console `uiscale`).
  At 125% the 21-tile tools drawer (seven rows) used to slide under the tab
  bar; it now derives its row pitch from the body height, the records session
  line lifts clear of the tab-bar art, and the about-row ripples only paint
  when the note row leaves room. Camera, device resources, standby (native),
  settings categories, stats and the library/My surfaces all rendered without
  clipped content. Plus-only screens captured at both scales: home dashboard,
  camera, device resources, voice memo, AI voice, OTA. The OTA page had two
  pre-existing 100% bugs (the model row ran through the card border and both
  action labels were centred across the whole screen, printing on top of each
  other); the value column now truncates and each capsule centres its own
  label. At 75% (before the option was parked) a runtime 125->75 change left
  mixed-size glyph fragments in the cards while a fresh boot at 75 rendered
  cleanly; the range is now 100..125. File transfer needs a reachable AP, so it returned to home in both
  sweeps and its own layout is still unverified. A plain EPUB uploaded to
  `/books` opened at 100% and 125%: reader chrome keeps its design metrics while
  the text viewport stays native, and the Contents panel scales with the UI.
  The JJWXC app (menu + downloaded list) also renders inside its card at 125%.
  Touch at 125% is only covered by the Viewport round-trip test and FreeInkUI
  mapping: the bench injects logical coordinates, so it does not exercise the
  native->design inverse from a real finger.
- `simulator_readpico`: **builds and runs headless** (`artifacts/sim-ui-scale`).
  Closing it took the shim patch script (power/motion/scan/HalSystem/reader
  faces), a force-included ESP-IDF prelude, sim link stubs for OTA/FontExtras/
  font faces, and BLE guards in My/Settings/WebServer. `-<UiViewportTest.cpp>`
  is excluded because its host `main()` used to take the simulator entry.
  `scripts/patch_simulator_shim.py` also adds a `CPYOS_SIM_HEADLESS` bypass so a
  headless run keeps looping without an SDL window. `CPYOS_SIM_START_AT`
  (`my`+`CPYOS_SIM_MY_TAB`, `settings`, `library`, `stats`, `keyboard`) jumps to
  a screen, and `CROSSPOINT_SIM_SCREENSHOTS='ms:/path.bmp'` saves frames.
  `python3 exp/sim_ui_shots.py --scales 100,125` reproduces the whole matrix:
  Home, My records/tools/settings, Settings, Library, reading stats and the
  keyboard at both scales. The stats cards' English titles were clipped by the card edge
  and now truncate to the space left of the chevron.
- The native build still needs the simulator's own wolfSSL user_settings; the
  current run uses the flags added to `[env:simulator]` (TLS13, SP maths,
  curve25519, FF-DHE, SNI).
- 125% device capture also depends on the unit: the first `CMD:UISCALE 125` run
  saved 125 into `settings.json`, and the pre-fix firmware can hang before the
  console comes up on that setting. Flash the RenderLock build before raising the
  scale; if the unit is silent at boot with 125 saved, clear
  `/.crosspoint/settings.json` on the card (or reflash and lower the scale from
  the UI).

## Intentional exceptions

- Reader content, image viewer, boot and sleep screens are native by design;
  they are content, not chrome.
- The standby clock face is full-bleed art sized for the panel, so it is native
  too: UI scale must not shrink it into a letterbox.
- Bench/measurement pages (`PhotoDemoActivity`, `FontCompareActivity`) are
  native: their pixel counts and font samples are compared against the glass.
- `displayWindow`/`displayPanelWindow` remain physical because epdiy's changed
  band is computed from framebuffer rows.
- Games are canvas UI: their pixel-art geometry scales with the UI viewport;
  artwork inside a book/image page does not.
