# Local modifications to freeink-sdk, carried as a patch

`freeink-sdk` is tracked by this repository as a **gitlink** (mode 160000) pinned at
upstream commit `d9a1304c` (2026-11-03), and the submodule is **not initialised**: the
directory holds a working tree with no `.git` of its own. Consequences, in order of how
much trouble they cause:

- Edits inside `freeink-sdk/` are invisible to every git command run in this repository.
  They cannot be staged, committed, reverted or reviewed here.
- `git submodule update --init` checks `d9a1304c` out **over** the working tree and
  destroys whatever was edited. Do not run it on a tree that holds un-saved work; run
  `apply.sh` afterwards if you must.
- Committing *inside* the submodule would produce a commit that exists only on this
  machine, and moving the gitlink to it would make the repository unclonable for anyone
  else. That is a worse trade than carrying a patch. (A fork of `freeink-sdk` would fix
  the root cause; that decision is still open — see AGENTS §40/§41.)

So the local work travels as `d9a1304c-local.patch`, applied with `./apply.sh`
(idempotent: it detects its own marker and refuses to double-apply).
`ui-viewport-touch.patch` is applied after it: it adds the UI viewport's native
size/scale fields to `DeviceContext` and maps panel-native touch back to design
units. Existing trees that already carry the display patch receive only this
second hunk on the next `./apply.sh`.

## What is in the patch

The display work below starts as two ports from the **kiikoread** project (read-pico-reader /
kiikoread, Apache-2.0; local copy under `.scratch/kiikoread/`), default-off or
behaviour-preserving unless asked for, and grew from there — plus two unrelated
storage/network fixes (3 and 12):

1. **TEXTTURN white-to-mid-gray early settle.** `e0470_textturn_soft_settle()`, called
   once at the end of `e0470_waveform_init()`, applies kiikoread's algorithm to the `from=15`
   column of the TEXTTURN table (swap phases only, never drop one; at most two phases).
   Revert on a panel that looks worse: delete that one call.
2. **Water-ripple page turn.** New `libs/display/EpdiyLcd/src/e0470_page_turn/` (engine
   ported from kiikoread, **not** verbatim: two local changes, both about memory),
   `E0470_APPLY_WAVEFORM` in the e0470 waveform module,
   four purely additive hooks in epdiy (`epdiy.h`, `render.c`, `render_context.h`,
   `render_lcd.c` — with no phase pointer attached they are exactly the old behaviour),
   and the pass-through chain `EpdiyLcd.{h,cpp}` / `FreeInkDisplay` / `EpdiyLcdDriver` /
   `PanelDriver.h`. The reader-facing half (settings entry, `EpubReaderActivity`, i18n
   keys) lives in this repository proper and is committed normally.

   The two local deviations from kiikoread, both because internal RAM is the scarce resource on
   this board and kiikoread's tree does not share that constraint:

   - **Internal hot window.** The 40 KiB phase table stays in PSRAM, and each tick copies
     only the band rows it will actually read into an 8 KiB internal window
     (`ensure_hot_window`), so no PSRAM row is touched once the scan is running. It is
     staged *before* `epd_poweron` and refused (returning
     `EPD_DRAW_NO_PHASES_AVAILABLE`, no scan, no baseline damage) if internal RAM cannot
     provide it, which lets the caller fall back to an ordinary push.
   - **Its lifetime is one animation.** `page_turn_run` releases the window when the tick
     loop ends, on success *and* on failure. It is deliberately not cached across turns:
     caching it means one ripple turn costs 8 KiB of internal RAM for the rest of the boot,
     because the only other release point, `epdiyLcdEnd`, runs on the deep-sleep path and
     leaving the reader never reaches it.

kiikoread's own frozen note applies to both: equal drive counts do not guarantee equal optical
gray, so each needs on-panel comparison, not just a host test.

3. **SDMMC bounce buffer aligned to the data cache line.** `SdmmcBlockDevice` kept its one
   4 KiB DMA buffer with `heap_caps_malloc`, which guarantees only word alignment, while a
   comment next to `readSectors` claimed `heap_caps_aligned_alloc` — the comment was simply
   false. `sdmmc_read_sectors()` asks `sdmmc_host_check_buffer_alignment()`, whose required
   alignment comes from `esp_cache_get_alignment()`: 64 B here, since this board's sdkconfig
   sets `CONFIG_ESP32S3_DATA_CACHE_LINE_64B`. A buffer failing that check is *not* rejected;
   `components/sdmmc/sdmmc_cmd.c` quietly allocates its own temporary DMA buffer and memcpys
   every chunk through it. So an unlucky heap could silently cost a 4 KiB alloc+free+copy per
   request, on a board whose largest free internal block is ~30 KiB. Now allocated with
   `heap_caps_aligned_alloc(kDmaBufferAlignment = 64, …)`, which costs nothing and cannot
   fail where the old call would not have. This file is on the **normal SD path**, not just
   USB-MSC, so it affects every SDMMC board including shipping `readpico`.

   Measured context, so nobody re-investigates: this is *not* a throughput fix for USB-MSC.
   The card is on a **1-bit** SDMMC bus at 40 MHz (`BoardConfig.h` read_pico SD entry
   `{38, 42, 44, PIN_UNASSIGNED ×3, 1}` — D1/D2/D3 are not wired), so ~4–4.5 MB/s, while the
   ESP32-S3's USB-OTG is Full-Speed only (64-byte endpoints, ~1 MB/s). USB binds by ~3.6×,
   and the bounce path was worth ~2% of the SD side. Worth doing because it removes a hidden
   allocation from a hot path and un-lying a comment, not because copies get faster.

   The same file now carries the **run-time clock fallback** (docs/07 D6): Read Pico tries
   40 MHz, then 20 MHz (plain default-speed, because `sdmmc_card_init()` skips HS mode at or
   below `SDMMC_FREQ_DEFAULT`), then 10 MHz before failing the mount. A tired card or dirty
   contacts previously turned one marginal high-speed negotiation into the whole "SD card
   error" screen with no recovery; the ladder keeps the device usable at a lower clock.
   Other SDMMC targets keep their single clock (the ladder has one step). A successful mount
   prints `[SD] SDMMC mounted at <kHz> kHz (<n>-bit)` so a degraded card is visible in the log.

4. **Windowed (area) refresh — `epdiyLcdUpdateArea`.** A fourth entry point on the EpdiyLcd
   C API that expands a 1bpp framebuffer into epdiy's front buffer and runs ONE differential
   push scoped to a rect, diffing and copying back nothing outside it. epdiy already had the
   area primitive (`epd_hl_update_area`); EpdiyLcd only exposed the full-screen push, so a
   host that changed a small part of the page had to re-push the whole frame. It refuses
   while the baseline is unknown (an area diff has no full rewrite to fall back on) and
   leaves the HV rails up (area updates usually arrive back to back). Plumbing:
   `EpdiyLcdDriver::displayWindow` overrides the `PanelDriver::displayWindow` default (which
   pushed the whole frame) and uses `EpdiyLcdRefresh::TextTurn` — GL16 with the all-hold
   diagonal — so unchanged pixels are not driven at all. The host-facing half lives in this
   repository proper (GfxRenderer/HalDisplay `displayWindow`, and the reader's per-minute
   status-bar clock tick) and is committed normally.

   Coordinates are epdiy framebuffer-native (1216×684 here; epdiy's rotation is the default
   `EPD_ROT_LANDSCAPE`, so `_inverse_rotated_area` is the identity). `GfxRenderer::displayWindow`
   therefore takes PHYSICAL coords too; the reader computes them by scanning the raw framebuffer
   for the changed-pixel bounding box after repainting only the status strip.

5. **End-of-push pixel-drive release (kiikoread rc95), rails kept.** `EpdiyLcdPowerHooks` gains an
   optional `releaseDrive` hook; `ReadPicoPower.cpp` implements it as clearing XOE on the
   FCI9555 (keeping the SY7636A HV rails and VCOM up), and `epdPowerOn()` now re-asserts XOE
   from its "rails already up" branch so the next push re-enables the drive. `EpdiyLcd`
   calls it at the end of every successful push (full frame, water-ripple, and the area
   update), so a still/unchanged frame is not left driven. The panel image is bistable, so
   dropping the drive is not visible; a null hook keeps the old behaviour (drive held from
   power-on). This is the faithful port of kiikoread's "release pixel drive even after
   unchanged/failed output".
   ★ **Needs an on-panel page-turn check** (kiikoread's frozen note applies): this is a board
   power-sequence change and only a live scan can confirm the panel still drives. Revert =
   drop the `releaseDrive` hook from the config (or set it to nullptr).

6. **Deferred (asynchronous) frame scan — page turns overlap layout.** The panel scan used
   to block the render task for the whole waveform (~415 ms of GL16), so the next page could
   only start after the glass had finished. The scan now runs on its own task and the caller
   returns as soon as the frame is started.
   - **epdiy**: `epd_draw_base` is split into `epd_draw_base_prepare/start/wait`; an
     `epd_scan` task (core 0, 3 KiB internal stack) advances the 37 phases, sleeping on
     `frame_done`. New `epd_hl_update_*_start/wait`, `epd_hl_update_pending()` and
     `EPD_DRAW_SCAN_BUSY` (contract violation / task missing). `render_context` is a
     singleton: at most one scan may be in flight and the caller owns the join.
   - ★ **The `back_fb` copy-back moved from after the scan to after `start` returns but
     before the caller regains control.** It reads `front_fb` while it still holds this
     frame, so the caller may redraw immediately afterwards. Consequence: a scan failure is
     only known at `wait`, by which time `back_fb` has advanced — **the caller must rebuild
     the baseline with a full frame** (EpdiyLcd clears `baselineKnown` and forces Full).
   - **EpdiyLcd**: `epdiyLcdDrawAsync`, `epdiyLcdDrawGrayAsync`, `epdiyLcdWaitScan`,
     `epdiyLcdScanPending`. Async entries return true **only when a scan is in flight**
     (ripple, unchanged frames and failures complete inline and return false). Prefill is
     raised to 64 lines for the duration and restored in `waitScan` (same cushion as the
     ripple: layout on the other core widens ISR jitter). Every panel/framebuffer entry
     joins first — including `end`/`deepSleep` (dropping the rails would abort a scan).
     `epdiyLcdStashBase` deliberately does **not** join: it only writes the host's 1 bpp
     base copy, so the AA base stash and grey-plane rendering overlap the previous scan;
     the composition in `epdiyLcdDrawGrayAsync` joins.
   - **Kept synchronous on purpose**: water-ripple (44-beat engine), Full/clean, any
     `turnOff` frame, the 16-level commit (`turnOff` + no pending semantics), and the
     windowed area refresh (`epdiyLcdUpdateArea`, driven by the once-a-minute clock).
   - **PanelDriver/FreeInkDisplay**: `supportsAsyncGrayDisplay`, `displayGrayStart`,
     `displayGrayFinish`, `grayscaleCleanupIsNoOp` (all default to the old synchronous
     behaviour, so no other board changes), plus `_pendingGray` in the facade's single
     pending state. `cleanupGrayscaleBuffers` skips the join for a no-op-cleanup driver so a
     deferred grey commit keeps overlapping; the next display entry drains it.
   - **Reader**: `EpubReaderActivity` enables `overlapRefresh` on Read Pico for plain page
     turns (non-AA, no images). AA pages get the overlap from the deferred grey commit
     itself. The framebuffer is safe to redraw because the driver copies it into epdiy's
     4 bpp buffer inside `displayStart()`; the scan reads the difference image.
   - **Verification**: `libs/display/EpdiyLcd/test/host/transactions.cpp::checkAsync()`
     covers the return semantics, the double-start join, prefill raise/restore, no-change
     frames, failure → Full rebuild, `turnOff` staying synchronous, and the deferred grey
     commit. The host harness gained a macOS path (ld64 has no `--wrap`; the resource
     harness is skipped there and still runs on Linux).
   - ★ **Live risk to check**: the other core's layout/rasterisation can widen ISR latency
     and starve the line queue (`line buffer underrun occurred!` → `Deferred frame
     failed`). Prefill 64 is the mitigation. Revert the overlap without touching epdiy by
     returning `false` from `EpdiyLcdDriver::supportsAsyncDisplay()` (or dropping the
     Read Pico `overlapRefresh` branch) — both fall back to the previous blocking path.

7. **Refresh-path stabilization after the panel-latch regression (2026-10-19).**
   Long DU/partial-refresh chains could latch this raw panel's source/gate driver state:
   the framebuffer stayed crisp, but the glass showed a horizontal smear that no later
   refresh could clear (only a reboot). The final combination that stayed clean:
   - **FULL stays on the calibrated 36-phase GC16.** `E0470_FULL_WAVEFORM` (the untrimmed
     48-phase reference) is deliberately *not* used: this board's line timing is
     calibrated against the default table, and every-FULL 48-phase over-drove the panel.
     FULL also goes through the standard `epd_hl_update_screen_full`; never fabricate
     `back_fb`, because the waveform is a `(from,to)` transition table.
   - **16-level pages use full-page GL16, not TextTurn.** `epdiyLcdCommitGrayscale16`
     pushes `EpdiyLcdRefresh::Half` with a new `forceAllLines` flag, which calls
     `epd_hl_update_screen_full` with the GL16 table. Every line is processed, so the real
     optical state and `back_fb` stay aligned; TextTurn's held diagonal let them drift.
   - **No DU and no partial-area scans on Read Pico.** The firmware promotes every
     `FAST_REFRESH` to HALF and routes `displayWindow` through a full-page differential
     push. The multi-area API (`epdiyLcdCommitGrayscale16Areas` etc.) is present but
     currently unused; `epdiyLcdUpdateArea` remains available for hosts that can use it,
     but must not be used on this panel.
   - **Blocking scans only.** `EpdiyLcdDriver::supportsAsyncDisplay()` and
     `supportsAsyncGrayDisplay()` return false: the deferred/overlapped scan state was one
     of the paths that could leave the panel latched.
   - **Per-phase line-queue reset.** Before each scanned phase the two feeder queues are
     checked; if `current != last` the log names the queue and both are reset. A single
     disturbed frame can then no longer poison every later frame with out-of-order lines.
   Verification: `test/host/transactions.cpp` carries the waveform stubs and the
   async-prefill expectation now matches the shipped 96-line cushion.

8. **Idle HV-rail drop — kiikoread's `rails_idle_check`.** `EpdiyLcd` now arms an 8 s
   deadline on every successful push/area/gray commit (`boardReleaseDrive` is the
   common tail) and `epdiyLcdIdleTick(nowMs)` drops the SY7636A/VCOM rails when it
   expires. The host calls it from `main.cpp` under the render lock; the next push
   repowers the rails (20 ms settle + PGOOD) and raises XOE. This mirrors kiikoread's
   `display.c` `RAILS_IDLE_TIMEOUT_MS = 8000` / `rails_keepalive()` /
   `rails_idle_check()` exactly; it is what makes the panel stop drawing its
   charge-pump current during long pauses and in clock standby. The image is
   bistable and the existing `releaseDrive` still runs at the end of each frame.
   ★ **Panel-latch risk**: items 7's smear history means this must be soaked on the
   real panel (hundreds of page turns with idle gaps > 8 s, plus standby wake).
   Revert by making `EpdiyLcdDriver::idlePowerTick()` a no-op or removing the
   `renderer.idlePowerTick(millis())` call in `main.cpp`.

9. **PMU short-key wake (`BoardReadPico::pmuTakeKeyWakeup`).** The PMU keeps
   KEY_DOWN / KEY_SHORT / KEY_LONG in its event FIFO until acknowledged. A short
   press releases the FCA9555 INT# before the S3 is awake, so a level-only light
   sleep can miss it and need a long hold. `pmuTakeKeyWakeup()` drains the FIFO,
   acknowledges every event and reports key types (or a currently held key).
   `HalPowerManager::lightSleepReadPico` now sleeps in 2 s slices (matching kiikoread's
   `APP_LOCK_KEY_POLL_US`) and polls that function after each wake; a key event
   returns `PowerButton` before the 60 s clock tick. The caller passes the last
   event id seen before sleeping, so the press that opened standby cannot be
   replayed as a wake; events in the first 4 s of light sleep are also ignored
   and ACKed. A GPIO wake with no key event (AC-in, card detect/PGOOD, or a
   non-key PMU event) is cleared and the loop keeps sleeping: returning either
   made the reader's clock standby pop back to the reader by itself.

10. **2026-10-28: gate-phase latch root cause — one frame must start once.**
    The smear in `docs/engineering/read-pico-refresh-stability.md` is traced to a
    concrete code path, not to the area geometry:
    - A feeder underrun sets `render_context.error = EPD_DRAW_EMPTY_LINE_QUEUE`.
    - `lcd_calculate_frame()`'s error branch runs in **both** feeder tasks and each one
      called `epd_lcd_start_frame()`. The two starts were ~50 µs apart; the second reset
      the 693-cycle RMT CKV loop at the start of the first (`overlap ≈ 11 038 µs`). The
      gate ring lost a frame's worth of clocks and stayed offset: framebuffer crisp, every
      later refresh wrong, only a reboot restored it.
    - Fix: `RenderContext_t.frame_started` (`atomic_bool`, reset in
      `prepare_context_for_next_frame`) plus `claim_frame_start()` in both the error and
      the normal trigger. Only one feeder starts a physical frame; the error path still
      starts one blank frame so the panel completes its lap.
    - Belt-and-suspenders: `ckv_wait_previous_loop()` at the top of
      `epd_lcd_start_frame()` waits out the previous finite CKV loop (task context,
      before the critical section). It logs and blocks only when an invariant is already
      violated, so no other caller can truncate a lap.
    - Underrun: the 32-line prefill (512 µs) was too small for the long 36/37-phase
      16-level scans; the first underrun was exactly at line 32. The Read Pico prefill is
      now **96 lines (1.5 ms)**. The cold Library entry had a second source: the popup
      push (a multi-phase scan) ran with the index rebuild / Library render and stalled
      the feeder at line 233; `LibraryListActivity::onEnter` now rebuilds **before** the
      popup push (that ordering fix is in the application tree, not this SDK patch).
    - Verification: deterministic `EPD_DRAW_EMPTY_LINE_QUEUE` injection gave
      `starts=256 early=0` (before: `early=64`, overlap 11 038 µs); a mixed
      Library/Home/Settings/reader soak with natural underruns gave
      `starts=1280 early=0`; after the Library reorder and prefill 96 a cold Library entry
      produced zero underruns. Host `test_transactions.py` passes.
    - The temporary CKV counters/tags, `CMD:INJECTERR`, `CMD:RM` and the
      `epd_test_error` hook were stripped before regenerating this patch. The atomic
      claim, the CKV wait, and prefill 96 are the permanent parts.
    - Consequence for item 7's wording: the area API was a **trigger** (long multi-phase
      scans + underruns), not the root cause. Keep the conservative full-page routing on
      Read Pico until the fixed build has a long area/partial soak; do not treat
      "partial-area scan" as intrinsically forbidden any more.

11. **Band line-mask extraction (`output_common/line_mask.h`).** The per-pixel mapping in
    `epd_populate_line_mask()` moved into a standalone header so the host can test it
    without the LCD driver. Behaviour is unchanged; the only caller is still
    `epd_populate_line_mask`. `src/line_mask/run_line_mask_test.sh` covers empty masks,
    odd endpoints, all 15 non-zero nibbles, an independent random oracle and a deliberate
    nibble-swap mutation. Two previously undocumented conventions are now pinned: a
    `dirty_columns` byte covers two pixels with the low nibble first, and a mask byte
    covers four pixels with the first pixel in the low two bits.

12. **Abort poll after a failed TCP connect (`SecureClient`).** `connect()` already polls
    the caller's abort hook before and during the TLS handshake, but the failure branch
    returned before the first check. A cancel that arrived during the blocking TCP connect
    was therefore forgotten, and a request that the user had already cancelled still spent
    a second full timeout on the TLS 1.2 retry before the caller moved on. The failure path
    now polls once and returns immediately when the request was aborted.

13. **Bounded TLS handshake, and no retry against a silent peer (`SecureClient`).**
    `connectWithMethod()` used to hand the caller's whole timeout (45 s on chapter reads) to
    the handshake loop, and `connect()` then retried with a TLS 1.2-only ClientHello whenever
    the TCP socket was still open -- so a peer that answered nothing was waited for twice,
    measured 78 s then 130 s of silence on app-cdn. Now: `kHandshakeBudgetMs = 12000` clamps
    only the handshake (a handshake that will complete does so in 6.6-7 s), the caller's
    timeout is restored before the body is read, and the deadline branch records
    `_handshakeTimedOut`, which `connect()` treats like a dead host. The TLS-version retry is
    for protocol failures only. `scripts/tests/test_handshake_budget.py` gates all five
    conditions against this file and carries three mutations.

    ★ This item is the reason the gate exists: 0.8.7's release notes promised a bounded
    handshake while a regenerated patch had dropped these lines, so the doubling shipped.
    Regenerating this patch silently loses a rule; re-run the gate after every regeneration.
## Rebase history

| Base | Patch | Note |
| --- | --- | --- |
| `96de1be` (2026-10-03) | `96de1be-local.patch` | items 1–12, plus sibling `patches/freeink-sdk-cff/cff-otf.patch` |
| **`d9a1304c`** (2026-11-03) | **`d9a1304c-local.patch`** | 2026-11-08 rebase; **CFF sibling patch deleted** (see below) |
| `d9a1304c` | `d9a1304c-local.patch` (4,066 lines) | 2026-12-02: item 13 restored from tag `archive/feat-jjwxc-cache-queue-20261201` (`6e26f08e`), regenerated by reversing the old `SecureClient.cpp` section to the pinned base and re-diffing; verified with `git apply --check` + `patch -p1` against a pristine base checkout |

### 2026-11-08 rebase onto `d9a1304c` (202 commits, 337 files upstream)

27 of the 31 files applied straight from the old patch; everything under
`libs/display/EpdiyLcd/**` (engine, wrapper, e0470, page turn, host tests),
`BoardReadPico/**` and `SecureClient.cpp` was untouched upstream, so it re-applied
mechanically. Four files needed hand work:

- **`FreeInkDisplay.cpp`** — upstream rewrote the facade around `EpdBus`
  (`controllerName`, `powerOffBetweenFrames`, `displayGrayscaleBaseStart`,
  `displayCommitted`, `requestResync`, `supportsDeferredGrayscaleBase`, per-driver
  `displayWindow`) and moved `waitRefreshComplete()` into the header as
  `finishDisplayAsync() + syncPendingAsync()`. Re-threaded here: the `_pendingGray`
  drain moved into `syncPendingAsync()`, and the band diff / `idlePowerTick` /
  `GrayArea` commit / water-turn plumbing now sit beside the new methods.
- **`EpdiyLcdDriver.{h,cpp}`** — rewritten against the new driver contract. Upstream's
  `_displayCommitted` / `_basePending` bookkeeping is kept: every path added here
  (`displayStart`, `displayGrayStart`, the area commits, `displayWindow`) updates
  `_displayCommitted` exactly like the upstream methods do.
- **`SdmmcBlockDevice.cpp`** — the mount loop gained upstream's per-board gate handling
  (`powerCycleOnMount` / `powerActiveHigh`); the 40→20→10 MHz ladder now wraps it, and the
  64-byte DMA-alignment hunk applied unchanged.
- **Test runners** — `PanelDriver.h` now includes `GrayArea.h`, so
  `run_pro.py` / `run_picco.py` / `run_uc8253_power.py` / `run_uc8279.py` /
  `run_uc8279c_a4.py` copy it too, and `run_epdiy_contract.py` stubs the epdiy API this
  patch adds. Every display host test passes on the rebased tree
  (`libs/display/{EpdiyLcd,FreeInkDisplay}/test/host/*.py`, 15 scripts).

**`patches/freeink-sdk-cff/cff-otf.patch` is deleted and must not be re-created.** Upstream
`d9a1304c` ships CFF/OTF itself — `cff` + `psaux` + `pshinter` + `psnames`, gated on the same
`FREEINK_FONT_ENABLE_CFF` (still set in `platformio.ini`) — and fixes the 16 KB
`cf2_interpT2CharString` stack frame better than we did, by heap-allocating `CF2_GlyphPath`
in `psintrp.c`. Re-applying our old patch would prepend a second copy of the module to the
upstream files. Consequence to verify on hardware: the 32 KB PSRAM render stack
(`ActivityManager`) was sized for that stack frame and may now be reducible — keep it until
measured.

**Residual risk of this rebase** is concentrated in the display facade: our async start/finish,
band-diff staging and no-op grayscale cleanup were re-expressed against a facade that changed
its grayscale-base composition (`displayGrayscaleBaseWithContext`) and its cleanup semantics.
The host tests cover the shapes, but only on-panel soak covers the timing (water ripple,
banded refresh, local clean, minute clock, rails idle). Nothing else in the patch is
semantically new relative to `96de1be`.

## Upgrading an older tree

The idempotence marker is `e0470_page_turn` (a directory only this patch creates). A tree at
`96de1be` (or one carrying the older patch) cannot be patched in place: `apply.sh` detects
that state and refuses. Move the gitlink to `d9a1304c` first (`git update-index --cacheinfo`,
then `git submodule update --init freeink-sdk` on a clean worktree — **never** on a tree with
unsaved local work), then run `./apply.sh`.

## Provenance of the patch itself

Generated by checking the patch content out as a commit and diffing it against
`d9a1304c`, then **verified by round trip**: applying `d9a1304c-local.patch` to a second
pristine `d9a1304c` checkout yields a tree byte-identical to the working tree
(`diff -rq` reports zero differences), **and verified with both tools**
(`git apply --check` and `patch -p1 --dry-run`).

Regenerate the same way if the SDK work changes — no exclusions, no header munging, no
`-dirty` file getting in, because the patch is now a plain `git diff` of a scratch clone:

```sh
# scratch clone (SSH; the HTTPS path is unreliable here)
git clone git@github.com:0x1abin/freeink-sdk.git scratch/sdk && cd scratch/sdk
git checkout -b port d9a1304cd234b0536136302f629304b609f62b32
# edit the working tree, then:
git add -A
git diff --cached > ../d9a1304c-local.patch       # -p1 compatible, no timestamps
# verify on a SECOND pristine checkout
git worktree add --detach ../clean d9a1304cd234b0536136302f629304b609f62b32
cd ../clean && git apply --check ../d9a1304c-local.patch \
  && patch -p1 --dry-run < ../d9a1304c-local.patch \
  && patch -p1 < ../d9a1304c-local.patch \
  && diff -rq --exclude=.git . ../sdk
```

★ The old recipe used `diff -ruN` plus `--exclude` flags and a `sed` to strip mtimes. That
is no longer needed (and the old case-insensitive-filesystem trap with
`MetalioEInk4Board.h`/`MetalioEink4Board.h` disappears with it): `d9a1304c` does not carry
the unrelated Metalio change, and `git diff` has neither mtimes nor a `lucide` submodule
problem.

If the pinned commit ever moves, this patch must be rebased or regenerated; it is not
expected to apply cleanly to any other upstream state.
