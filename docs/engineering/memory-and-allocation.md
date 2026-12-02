# Memory Safety & Heap Allocation

> Deep reference for [AGENTS.md](../../AGENTS.md). On ESP32-C3 with
> `-fno-exceptions`, a failed bare `new` calls `abort()` — allocation discipline
> is a stability requirement, not a style preference.

## Memory Safety and RAII
* Smart Pointers: Prefer std::unique_ptr. Avoid std::shared_ptr (unnecessary atomic overhead for a single-core RISC-V).
* RAII: Use destructors for cleanup. Call `vTaskDelete()` explicitly for deterministic task release. Do NOT call `file.close()` on local `FsFile` variables — `DESTRUCTOR_CLOSES_FILE=1` handles it at scope exit (see [build-system.md](build-system.md) → Critical Build Flags).

> For the general error-handling pattern hierarchy (LOG_ERR + return false,
> fallback, assert, ESP.restart), see
> [coding-standards.md](coding-standards.md) → Error Handling Philosophy.

---

## Heap Buffer Allocation

**Prefer `makeUniqueNoThrow` over `malloc`.** Both are nothrow (return `nullptr` on OOM rather than calling `abort()`), but `malloc` requires a manual `free` on every return path — a common source of leaks. `makeUniqueNoThrow<uint8_t[]>(size)` from `lib/Memory/Memory.h` frees automatically when it goes out of scope.

**Preferred pattern**:
```cpp
#include <Memory.h>

auto buffer = makeUniqueNoThrow<uint8_t[]>(bufferSize);
if (!buffer) {
  LOG_ERR("MODULE", "OOM: %d bytes", bufferSize);
  return false;
}

processData(buffer.get(), bufferSize);
// freed automatically — no manual free needed, no leak on early return
```

**`malloc` or `new (std::nothrow)` are still acceptable** when the buffer must be passed to a C API that takes ownership and frees it itself (e.g., certain SDK callbacks). In that case follow the manual pattern:
```cpp
auto* buffer = static_cast<uint8_t*>(malloc(bufferSize));  // or new (std::nothrow) uint8_t[bufferSize]
if (!buffer) {
  LOG_ERR("MODULE", "OOM: %d bytes", bufferSize);
  return false;
}
sdkApiThatTakesOwnership(buffer, bufferSize);  // SDK calls free() / delete[]
```

**Rules**:
- **Prefer `makeUniqueNoThrow`** — automatic cleanup eliminates leak risk on error paths
- **ALWAYS check for nullptr** after any allocation and `LOG_ERR` before returning false
- **Raw allocation only** when a C API takes ownership; document why in a comment

**Examples in codebase**:
- Memory utilities: [Memory.h](../../lib/Memory/Memory.h) (`makeUniqueNoThrow`)
- Activity transitions: [Activity.h](../../src/activities/Activity.h) and
  [ActivityManager.h](../../src/activities/ActivityManager.h)
- Bitmap rendering scratch: [Bitmap.h](../../lib/GfxRenderer/Bitmap.h)

## Heap Allocation with `new`: Always Use `makeUniqueNoThrow`

**CRITICAL**: With `-fno-exceptions`, bare `new` on OOM calls `abort()` — it does NOT return `nullptr`. Always use `makeUniqueNoThrow` from `lib/Memory/Memory.h`, which wraps `new (std::nothrow)` and returns a `std::unique_ptr` that is null on OOM and automatically frees on scope exit.

**Preferred pattern**:
```cpp
#include <Memory.h>

auto obj = makeUniqueNoThrow<MyClass>(args);
if (!obj) { LOG_ERR("MOD", "OOM: MyClass"); return false; }

auto buf = makeUniqueNoThrow<uint8_t[]>(size);
if (!buf) { LOG_ERR("MOD", "OOM: %d bytes", size); return false; }

// Pass to C APIs via .get(); unique_ptr frees automatically on return
someApi(buf.get(), size);
```

**`new (std::nothrow)` directly is acceptable** when the object must be passed to a C API that takes ownership and calls `delete` itself:
```cpp
auto* obj = new (std::nothrow) MyClass(args);
if (!obj) { LOG_ERR("MOD", "OOM: MyClass"); return false; }
sdkApiThatTakesOwnership(obj);  // SDK calls delete
```

**Rules**:
- **Prefer `makeUniqueNoThrow`** — automatic cleanup eliminates leak risk on error paths
- **NEVER use bare `new`** — always `makeUniqueNoThrow` or `new (std::nothrow)`
- **ALWAYS `LOG_ERR` before returning false** on OOM
- **Use `.get()`** to pass the raw pointer to C-style APIs; ownership stays with the `unique_ptr`
- **`new (std::nothrow)` directly only** when a C API takes ownership; document why in a comment

**Examples in codebase**:
- Memory utilities: [Memory.h](../../lib/Memory/Memory.h) (`makeUniqueNoThrow`)

## Shared Allocation Paths

- Create Activities through `startActivityForResultWith<T>()` or
  `replaceActivityWith<T>()`. Both use the project nothrow allocation path and
  report failure without publishing a partially constructed transition.
- A `Bitmap` owns one draw scratch block. Rendering operations grow that block
  only when necessary and reuse it for source rows, output rows, and alpha
  data; do not add per-draw row allocations in `GfxRenderer`.
- `FrameBufferLoan` temporarily makes the single 48KB framebuffer unavailable
  for drawing and publishes it through `BuildScratch`. Only cold, full-redraw
  paths may hold a loan. `BuildScratch` is exclusive: consumers must tolerate a
  failed `claim()` and release a successful claim before the loan ends.

These mechanisms make large and high-frequency allocations recoverable. They
do not make the firmware globally OOM-safe: ordinary `std::string` and
`std::vector` growth still uses throwing allocation, and exceptions are
disabled. Bound external lengths, reserve before append loops, and avoid
unbounded container growth on device-controlled input.

## Two consequences of disabled exceptions and PSRAM stacks

Because `-fno-exceptions` is in force and the render task's stack lives in
PSRAM, two ordinary C++/IDF constructs are not "risky" but fatal, and each has
exactly one owner:

1. **`memory::guardInternalFlash()`** (`lib/Memory/StackSafety.{h,cpp}`). Any
   operation that erases or programs internal SPI flash runs with the cache
   disabled, which takes away the stack of a PSRAM-stacked caller -- IDF asserts
   in `esp_task_stack_is_sane_cache_disabled()`. Ask the owner before the call
   and treat a refusal as *unknown*, never as *absent*: caching a refusal is how
   a working language pack or font carrier silently becomes English or tofu.
   Enforced site by site by `scripts/tests/test_internal_flash_guard.py`, which
   also checks that file-local predicates delegate to the owner instead of
   re-deriving the rule, and that `Activity::onEnter()`/`onExit()` bodies do no
   flash I/O and no throwing allocation (a hook may run on either task).
2. **`callbacks::call` / `callbacks::callOr`**
   (`lib/Callbacks/InvokeCallback.{h,cpp}`). Calling an empty `std::function`
   *throws* `std::bad_function_call` even here; with no landing pad it reaches
   `std::terminate` and `abort()`. Theme row formatters default to `nullptr`, so
   this is a normal-path crash, not an exotic one. Use the wrappers for every
   possibly-null callback and every popup/navigation handler; the wrapper logs
   one line per site per boot, so a degraded column is never mistaken for
   intended behaviour. Enforced by
   `scripts/tests/test_callback_invocation_guard.py`.

Host regressions: `test/stack_safety/`, `test/invoke_callback/`. Device-side
proof and how to read a crash screen: [testing-and-debugging.md](testing-and-debugging.md),
"Crash self-diagnosis without serial logs".

## Optional PSRAM

### Layout working set (`lib/Memory/LayoutMemory.h`)

The line-layout working set is sized by the paragraph, not by the page: word
handles (8 B), style/boundary/focus arrays (~5 B), measured widths (2 B), the DP
workspace (8 B) and the word-text arena (~3 B per UTF-8 byte). On the ESP32-C3
that state has to stay in internal DRAM, so `ChapterHtmlSlimParser` cuts a text
block at a fixed word window (750 words, 320 when styled) and the line-break
search is truncated at each window boundary.

On a target that declares `BOARD_HAS_PSRAM` that economy buys nothing: the same
state is tens of kilobytes in a pool with megabytes free, and the truncation is
a visible (if quiet) typography compromise. So the pool is a policy:

* `layout_mem::allocate()` tries PSRAM first, then internal DRAM, and returns
  nullptr only when both refuse (the existing readable failure paths handle it).
* The parser disables the soft-flush window when the PSRAM pool exists, so a
  paragraph is laid out exactly. The decision is a **runtime** probe
  (`heap_caps_get_total_size(MALLOC_CAP_SPIRAM)`), not `BOARD_HAS_PSRAM`: the
  metalio_plus port defines that macro per component, and a compile-time test
  would make behaviour depend on which component compiled the caller.
* A resource guard backs the unbounded path: a parser instance snapshots a
  quarter of the free pool at construction (32 B of layout state per word), and a
  block larger than that falls back to the bounded window instead of failing an
  allocation. Normal blocks are orders of magnitude below the guard; it exists so
  a pathological single-paragraph chapter degrades to the old layout rather than
  aborting.
* Containers that hold this state use `layout_mem::Allocator`; render-time
  `TextBlock` arenas and one-line scratch stay internal because they are the hot
  path.

`test/layout_memory/run_layout_memory_test.sh` pins the mechanism on the host:
a short chapter is byte-identical to the bounded build; a 5000-word paragraph
holds > 150 KB through the layout pool only when the pool is available; a build
with **no define and a caps stub that reports PSRAM** (the e4plus shape) matches
the unbounded result exactly; a build whose stub reports a tiny pool falls back
to the bounded result exactly (the resource guard); and a mutant that restores
the 750-word window reproduces the bounded result.

ESP32-C3 remains the no-PSRAM baseline. On targets declaring
`BOARD_HAS_PSRAM`, use `memory::makePsramByteBufferNoThrow()` only for large,
sequential buffers whose main benefit is avoiding storage I/O or preserving an
asynchronous render path. Keep the framebuffer, decoder state, current-page
font mini-cache, small scratch buffers, and other frequently accessed data in
internal DRAM. A bounded cache of immutable font source bytes may use PSRAM as
long as glyphs are copied back into the internal mini-cache before rendering.

Prefer internal DRAM when its free-size and largest-block reserves are healthy,
then try PSRAM, and finally retain the existing low-memory business fallback.
`memory::psramHasHeadroom()` reserves 256 KB of PSRAM and returns false on the
simulator, devices without the capability macro, failed PSRAM initialization,
or insufficient contiguous space. `memory::ByteBuffer` owns both internal and
PSRAM heap-cap allocations through RAII, so every early return releases them.

The Inx recent-books screen applies this policy to complete, validated 1-bit
thumbnail BMP files: it reads each file sequentially into PSRAM once, then the
normal `Bitmap` row scratch copies rows back into internal DRAM for hot pixel
processing. The cache is bounded to 64 KB per file and 512 KB per Activity;
there is no internal-DRAM cache on no-PSRAM devices.

The selected SD reader font may allocate one 1 MiB uninitialized PSRAM block.
It clears only its fixed glyph index and appends verified glyph bitmaps into the
remaining arena. The cache is optional, shared across styles of that one font,
and released on font unload; UI fallback fonts never allocate another block.

## ReadPico network memory checks

The E0470 waveform trimmer now computes sequence lengths in a first pass and
writes the trimmed waveform in a second pass, replacing the 17,408-byte static
workspace with bounded stack scratch. GC16/GL16 output remains byte-identical;
run the SDK's `libs/display/EpdiyLcd/test/host/test_waveform_trim.py` to check it.

Network entry, BLE shutdown, font reclamation, mode initialization, web-service
startup and exit log internal and internal-DMA free bytes/largest blocks plus
PSRAM free bytes through `HalMemory`. DMA memory overlaps internal memory;
these figures must not be added together. Startup failure returns immediately,
and WiFi scanning exposes explicit Retry and Back actions instead of reporting
zero networks or automatically repeating driver initialization.

Keep the ReadPico 32 KiB internal reserve and 4096-byte malloc preference threshold
while measuring the combined waveform and WiFi/LwIP PSRAM changes. Additional
PSRAM settings require independent device validation; a successful build alone
is not evidence that hotspot startup or transfer is reliable.

The combined waveform/network candidate started AP services, but left only
5,639 internal bytes (largest 3,316) and 2,183 internal-DMA bytes (largest 32);
the phone could not join. ReadPico therefore enables SDK network/Bluetooth BSS
relocation with `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`. This must be
paired with `CONFIG_SPIRAM_BOOT_HW_INIT=y` and `CONFIG_SPIRAM_BOOT_INIT=y`: the
Arduino defaults defer PSRAM setup, too late for external BSS. Enabling only BSS
relocation moved 15,088 bytes in the ELF but caused repeated startup panics on
the device; that failed image/log is retained for comparison.

Verify external BSS symbols in the final ELF and require cold boot, AP/STA,
transfer and BLE acceptance. Display buffers and task stacks keep their existing
allocation requirements. The ordinary malloc threshold, mDNS allocation policy
and NVS cache policy remain unchanged while testing this configuration.

### TLS preflight and PSRAM

Font manifest and OPDS download preflight use `HttpDownloader::hasMemoryForTls()`.
Its 40,000-byte free / 20,000-byte largest-block floors are measured through
`HalMemory::getDefaultHeap()`, matching the ordinary allocator used by wolfSSL.
Registered PSRAM counts; `ESP.getFreeHeap()` only reports internal RAM and can
reject a valid ReadPico transfer before it starts. No-PSRAM targets retain the
same floors. This check is a heuristic, not a reservation or a guarantee that
later TLS, driver, or parsing allocations will succeed. Failure logs distinguish
default, internal and PSRAM capacity; font phase logs locate subsequent failures.

### JPEG preflight and recoverable AirPage display failures

JPEG dimension probing, framebuffer decode and JPEG-to-BMP conversion use
`HalMemory::getDefaultHeap()` for ordinary `makeUniqueNoThrow<JPEGDEC>()`
allocations, including registered PSRAM. The unchanged floors are
`sizeof(JPEGDEC) + 16 KiB` free and `sizeof(JPEGDEC)` contiguous. Framebuffer
scratch loans still bypass this heap preflight. Actual allocation remains
fallible; diagnostics distinguish default, internal and PSRAM heaps.

AirPage keeps pending downloads, backups and history images when rendering
fails. JPEG preflight/allocation failures report insufficient memory; other
render failures report a retryable display failure, not proven corruption.
The history list includes a pending current image so it can be selected again
without downloading. Only successful display commits/archives the pending
image during the session; subsequent pushes and startup retain the existing
recovery policy. Header validation retains its existing invalid-file handling.
No decoder or full-screen buffer is retained between attempts, and internal
DMA reserves are unchanged. Verify repeated JPEG/BMP pushes, retries and sleep
wallpaper conversion on Read Pico; host tests cannot establish optical quality.

On the Metalio E-INK4 Plus the hybrid path adds one PSRAM-only cost per decode: the
bitstream copy and the MCU-padded gray plane (`lib/JpegHybrid/JpegHybridPolicy.h`
caps both at 4 MiB and requires `largest free PSRAM >= plane + 2 MiB` before it
commits). Neither touches internal RAM, and the codec engine is created and deleted
inside one call, so no engine or plane survives the decode. The JPEGDEC floors above
are unchanged — the hybrid branch only *adds* an alternative for requests that already
passed them. See `metalio-eink4-plus.md` §2.5b.

### AirPage image storage and paging

New AirPage downloads, current images (`latest.bmp`/`latest.jpg`), timestamp-named
archives and pixel caches share `/AirPage`. Existing `/.crosspoint/airpage`
images are neither migrated nor read; device preferences retain their hidden
paths. `/sleep.bmp` remains the installed wallpaper destination.

History files have no count-based retention limit. The store keeps one 20-entry
page, with current first on the first page and descending archive ID/format order.
Previous/next rows reuse the existing list controls. Page scans use fixed RAM;
latency grows with directory size because each page scans the files. Unknown
files and orphan caches are left untouched. Sequence allocation scans disk rather
than the current page to avoid overwriting older archives. Test more than 20
images, paging in both directions, restart, failed display/retry and full-SD
archive failure; a successful build does not verify touch or optical behavior.

## Allocation ledger, memory contracts and the pairing rule

Four incidents in this fork's history had the same shape: something held internal
RAM or a contiguous block, and no log line could say who. The allocator that
quietly used internal RAM instead of PSRAM, forty font switches that took the
largest PSRAM block from 2.75 MB to 1.18 MB, a TLS handshake that died at
`largest=7156` while 19 KB was free, and a render-memory reclaim that never gave
the fonts back. None of them was a shortage. All of them were missing
attribution and a missing pair.

Three pieces answer that, and none of them decides anything:

**`lib/Memory/MemoryLedger.{h,cpp}` + `MemoryLedgerRules.h`** — a read-only record
of who holds each block at or above `kFloorBytes`. It is wired by linker
`--wrap` on eight allocator entry points, listed in `[readpico_hardware]`; the
macro and the flags must travel together and
`scripts/tests/test_memory_ledger_wiring.py` enforces that, because an unwired
table would read like an idle device. Owner identity is the **caller's return
address**, resolved offline against the ELF that produced the dump:

```
python3 exp/memledger_resolve.py <capture> .pio/build/readpico_pdf_jjwxc/firmware.elf
```

Three properties are load-bearing and easy to lose in a refactor:

* The table lives in **internal RAM behind the same macro**. It cannot move to
  PSRAM: the allocator runs with the cache disabled during internal-flash writes,
  and a PSRAM table would vanish under its own caller. A build that does not
  define the macro must not pay for it either.
* The caller address is captured by a **macro evaluated in each wrapper's own
  frame** (`LEDGER_SITE`). Reading `__builtin_return_address(0)` inside a helper
  records the helper's caller, which after inlining is the wrapper itself: the
  first dump after `note()` was introduced resolved every site to
  `__wrap_heap_caps_malloc + 0x16` -- a full table of numbers attributing nothing.
  Whether the helper is inlined is the optimiser's decision, and attribution must
  not depend on it.
* The index is a **multiplicative hash**, not a shift-and-mask. Heaps hand out
  neighbours at 2/4/64 KiB strides, and `(ptr >> 8) & 255` maps those onto about
  16 rows: the table evicts its own contents while the system sits idle.
  `test/memory_ledger` pins the distribution and carries the shift-mask version as
  a mutation that must fail.
* The verdict is **agreement with the heap**, not the ledger's own total.
  `crossCheck()` compares consumed bytes since `begin()` with attributed bytes and
  answers `not-wired / consistent / gap / contradiction`, plus a cause: a gap the
  recorded sub-floor churn can cover is `below-floor`, one it cannot is
  `unwrapped-path`, and attributing more than the heap lost is `bookkeeping`.
  A row disappearing from the dump is **not** proof of a free: with a bounded
  table it can be an eviction, which is why the steal counter is printed next to
  it and why `exp/memledger_scenario.py` labels such lines "released or evicted".

**`lib/Memory/MemoryContracts.h`** — what each feature is allowed to hold, in one
table: declared limit, largest single ask, whether the radio may take it, who
puts it back, and whether the number is measured or merely asserted. Two rules are
enforced by `test/memory_contracts`: a feature released for the network must name a
restorer (the tofu incident in table form), and a limit of zero must be marked
unmeasured rather than left to read as a verified zero. The known-unpaired list is
explicit and currently empty, so adding a releasable feature without a restorer
turns the suite red.

**The pairing rule** — whoever releases render memory arms the restore
(`NetworkStartup::armRenderMemoryRestore` side of that API), and the main loop
performs it under the render lock when `font_restore::due()` says the network no
longer needs the room: no driver command in flight, no station bring-up claim, no
request or `background_work` hold, quiet floor elapsed. A new call site that
releases font state **for memory pressure** must arm it. A site that releases
because it is about to load something else (the text-settings preview budget, a
reader re-entry) is not under pressure and keeps calling `ensureLoaded()` itself.
Do not fix a pairing problem by making `prepare()` keep the memory: the gate fires
on almost every entry on Read Pico and the reclaim exists because the driver and
TLS need the room.

Cost, stated rather than assumed: the wired build pays 4,152 B of static internal
RAM (the table) and about 10 KB of flash; unwired builds pay nothing. The floor is
8 KiB because at 2 KiB the table was already evicting at 43 live blocks.
