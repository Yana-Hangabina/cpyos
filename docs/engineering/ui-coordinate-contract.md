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

- `DesignSpec{width,height}` is the portrait design size reported by the theme.
  Empty means native. `CpyTheme` reports `684x1216` on high-DPI builds.
- `resolve()` composes the panel's oriented native size with the user percent
  (`SETTINGS.uiScalePercent`, 75..125) into a rational permille.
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

## Debug

- `CMD:UISCALE <75..125>` changes the percent, applies geometry/type changes and
  repaints.
- `CMD:UIVIEWPORT` prints activity, active space, native/design size and scale.
- Host test: `src/UiViewportTest.cpp` (see `src/ui_viewport/run_ui_viewport_test.sh`).

## Verification status (2026-11-25)

- `readpico`: SUCCESS, RAM 90,048 B (27.5%), linked Flash 5,528,782 B, bin 5,534,048 B
  (XIP app0 5,767,168 B). `UiViewport` host test ALL PASS; settings row/icon tests pass.
- `ports/metalio_plus` (ESP32-S31, JJWXC, UI/activity probe, no PDF): SUCCESS,
  `cpyos_metalio_plus.bin` 6,461,040 B (slot 6,684,672 B). Shared renderer/theme/touch
  code compiles on both targets.
- 100% device sweep completed before the later 125% run: home, library, four settings
  tabs, text settings, keyboard, 2048, Sokoban, tools, browser, Wi-Fi, standby all
  rendered without overflow/regression.
- **125% device sweep is blocked**: the unit stopped answering USB-Serial/JTAG after the
  first `CMD:UISCALE 125` on a build that did not yet hold `RenderLock` during the face
  reload. The final image adds that lock; the unit needs a physical USB replug / PMU power
  cycle before the 125% screenshots can be captured. This is an evidence gap, not a
  conclusion that the path works.
- `simulator_readpico` is blocked by pre-existing dev HEAD port stub gaps
  (`BoardReadPico.h`, `HalPowerManager::Lock` etc.), unrelated to this change.

## Intentional exceptions

- Reader content, image viewer, boot and sleep screens are native by design;
  they are content, not chrome.
- `displayWindow`/`displayPanelWindow` remain physical because epdiy's changed
  band is computed from framebuffer rows.
- Games are canvas UI: their pixel-art geometry scales with the UI viewport;
  artwork inside a book/image page does not.
