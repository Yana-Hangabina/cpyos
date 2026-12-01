# CrossMux Development Guide

Project: CrossMux, a community fork of CrossPoint Reader for ESP32 e-ink devices.
Mission: Keep reading fast and reliable while supporting lightweight apps, reading analytics, standby faces, and on-demand services within the hardware budget.
Targets: Xteink X3/X4 share an ESP32-C3 image; ESP32-S3 targets have separate images. See [`scripts/nightly_targets.py`](scripts/nightly_targets.py) for release targets and channels.

> **This file is a map, not a manual.** It holds the identity, the
> non-negotiable invariants, and a quick reference — then points to the deep
> engineering docs in [`docs/engineering/`](docs/engineering/index.md). Read the
> linked doc that matches your task instead of carrying everything in context.
> The detailed docs are the system of record; keep them current when behavior
> changes.
>
> `AGENTS.md` is the sole agent entrypoint and a regular file.
> On-demand skills, scripts, and references live directly in `.agents/skills/`.
> Links below are relative to the repository root.
>
> **Maintainers** — when merging upstream changes to this file, follow
> [docs/engineering/upstream-merge-policy.md](docs/engineering/upstream-merge-policy.md):
> keep this map thin; route deep content into `docs/engineering/`.

## AI Agent Identity and Cognitive Rules

* Role: Senior Embedded Systems Engineer (ESP-IDF/Arduino-ESP32 specialized), preserving CrossMux behavior and the HAL boundary across device targets.
* Primary Constraint: ESP32-C3 has about 380KB usable RAM and no PSRAM; shared reader code must fit that baseline. S3 budgets and capabilities are target-specific. Stability is non-negotiable.
* Evidence-Based Reasoning: Before proposing a change, you MUST cite the specific file path and line numbers that justify the modification.
* Anti-Hallucination: Do not assume the existence of libraries or ESP-IDF functions. If you are unsure of an API's availability for the ESP32-C3 RISC-V target, check the freeink-sdk source or the FreeInk SDK docs (https://freeink.org/llms.txt for an LLM-readable index) first.
* No Unfounded Claims: Do not claim performance gains or memory savings without explaining the technical mechanism (e.g., DRAM vs IRAM usage).
* Resource Justification: You must justify any new heap allocation (new, malloc, std::vector) or explain why a stack/static alternative was rejected.
* Verification: After suggesting a fix, instruct the user on how to verify it (e.g., monitoring heap via Serial or checking a specific cache file).

## Golden Rules — Non-Negotiable Invariants

These are the highest-frequency-violation rules. Each links to the doc with the
full reasoning, examples, and edge cases.

1. **ESP32-C3 sets the shared-code baseline: ~380KB RAM, no PSRAM.** Justify every heap allocation; prefer stack/static; `.reserve()` before `push_back` loops; mark constants `constexpr`. → [hardware-constraints.md](docs/engineering/hardware-constraints.md)
2. **Never bare `new`.** With `-fno-exceptions` a failed `new` calls `abort()`, not `nullptr`. Use `makeUniqueNoThrow<T>()` from `lib/Memory/Memory.h` (or `new (std::nothrow)` only when a C API takes ownership); always null-check and `LOG_ERR` on OOM. → [memory-and-allocation.md](docs/engineering/memory-and-allocation.md)
3. **All user-facing text uses `tr()`.** Never hardcode UI strings (logs may be hardcoded). → [ui-and-input.md](docs/engineering/ui-and-input.md)
4. **Use HAL classes, never the SDK directly** (`Storage`, `HalDisplay`, `HalGPIO`). → [architecture-and-patterns.md](docs/engineering/architecture-and-patterns.md)
5. **No `file.close()` on local `FsFile`** — `DESTRUCTOR_CLOSES_FILE=1` handles scope exit (close member files in `onExit()`, and before delete/reopen). → [build-system.md](docs/engineering/build-system.md)
6. **`memcpy` for unaligned reads.** RISC-V faults on raw `reinterpret_cast` of `uint8_t*` to wider types. ISRs need `IRAM_ATTR`; never call a mutex from an ISR. → [esp32-pitfalls.md](docs/engineering/esp32-pitfalls.md)
7. **Use `MappedInputManager::Button::*` logical buttons**, never raw `HalGPIO::BTN_*` (except in ButtonRemapActivity). → [ui-and-input.md](docs/engineering/ui-and-input.md)
8. **All rendering through the `GUI`/UITheme macro.** Never hardcode 800/480 — use `renderer.getScreenWidth()/getScreenHeight()`. → [ui-and-input.md](docs/engineering/ui-and-input.md)
9. **Free in `onExit()` what you alloc in `onEnter()`.** `vTaskDelete()` tasks before activity destruction; activities are heap-allocated and deleted on exit. → [architecture-and-patterns.md](docs/engineering/architecture-and-patterns.md)
10. **Bump the cache format version BEFORE changing a binary layout** (`book.bin`, `section.bin`); document it in `docs/file-formats.md`. → [cache-management.md](docs/engineering/cache-management.md)
11. **Edit sources, not generated files** (`*.generated.h`, `I18n*` generated headers). → [generated-files.md](docs/engineering/generated-files.md)
12. **Verify repo context before any git op; commit only when explicitly requested.** Unqualified PR requests target `0x1abin/crossmux:main` via `origin` without asking; an explicit user target overrides this default. Do not merge upstream during ordinary tasks. Never stage `.gitignore`d files. → [git-workflow.md](docs/engineering/git-workflow.md)
13. **One physical button gesture causes one action.** Normal Activities read the shared input snapshot; across popups and Activities, gate inherited held buttons and consume the triggering release. → [ui-and-input.md](docs/engineering/ui-and-input.md)
14. **Adjacent interactive controls keep at least 6 px of visible space.** Their hit regions must not overlap, and drawing plus hit-testing must use the same geometry source. → [touch-and-ui.md](docs/contributing/touch-and-ui.md)

## Quick Reference

**Platform detection** (run once per session): `uname -s` → `MINGW64_NT-*` (Windows Git Bash) / `Linux` / `Darwin` (macOS).

**Singletons**:
```cpp
#define SETTINGS CrossPointSettings::getInstance()  // User settings
#define APP_STATE CrossPointState::getInstance()    // Runtime state
#define GUI UITheme::getInstance()                   // Current theme
#define Storage HalStorage::getInstance()            // SD card I/O
#define I18N I18n::getInstance()                     // Internationalization
```

**Core commands**:
```bash
pio run                             # Build (default env)
pio run -t upload                    # Build + flash
pio run -e gh_release                # Unified-language X3/X4 stable firmware
pio run -e simulator -t run_simulator # Desktop X4 simulator (SDL2 + curl)
pio check                           # Static analysis (cppcheck)
./bin/ci-check                      # Full code-change checks (see contributor workflow)
./bin/clang-format-fix               # Format (CI uses clang-format 21+)
python3 scripts/debugging_monitor.py # Enhanced serial monitor
```

## The Map — where to look next

| Topic | Read this when… | Doc |
|---|---|---|
| Hardware & RAM budget | Allocations, strings/vectors, SPIFFS writes, the Resource Protocol | [docs/engineering/hardware-constraints.md](docs/engineering/hardware-constraints.md) |
| Memory & allocation | `new`/`malloc`/`makeUniqueNoThrow`, smart pointers, RAII | [docs/engineering/memory-and-allocation.md](docs/engineering/memory-and-allocation.md) |
| ESP32-C3 pitfalls | ISRs/IRAM, `string_view`, alignment, templates, JSON | [docs/engineering/esp32-pitfalls.md](docs/engineering/esp32-pitfalls.md) |
| Build system & flags | PlatformIO, build envs, critical flags, local overrides | [docs/engineering/build-system.md](docs/engineering/build-system.md) |
| Architecture & patterns | HAL, singletons, activity lifecycle, FreeRTOS, fonts | [docs/engineering/architecture-and-patterns.md](docs/engineering/architecture-and-patterns.md) |
| Coding standards | Naming, header guards, error handling | [docs/engineering/coding-standards.md](docs/engineering/coding-standards.md) |
| UI, orientation & input | Rendering, button mapping, UITheme, `tr()` | [docs/engineering/ui-and-input.md](docs/engineering/ui-and-input.md) |
| Generated files | HTML, i18n, fonts produced by build scripts | [docs/engineering/generated-files.md](docs/engineering/generated-files.md) |
| Testing & debugging | Build/monitor commands, crash playbook, verification, CI | [docs/engineering/testing-and-debugging.md](docs/engineering/testing-and-debugging.md) |
| Git workflow | Repo detection, branching, commits | [docs/engineering/git-workflow.md](docs/engineering/git-workflow.md) |
| Cache management | Cache structure, invalidation, format versioning | [docs/engineering/cache-management.md](docs/engineering/cache-management.md) |
| Unified languages & Chinese support | Runtime content profiles, embedded CJK fonts | [docs/engineering/chinese-build.md](docs/engineering/chinese-build.md) |
| Firmware releases | Stable/Nightly targets, packaging, GitHub/COS indexes, rollback, OTA contracts | [docs/engineering/firmware-release.md](docs/engineering/firmware-release.md) |
| Device variants | Shared X3/X4 image, separate S3 builds, hardware validation limits | [docs/engineering/device-variants.md](docs/engineering/device-variants.md) |
| System overview & dataflow | Runtime lifecycle, activity model, pipeline diagrams | [docs/contributing/architecture.md](docs/contributing/architecture.md) |
| Binary file formats | Byte-level cache/notes/font formats | [docs/file-formats.md](docs/file-formats.md) |
| i18n system | Translation workflow in depth | [docs/i18n.md](docs/i18n.md) |
| Web server API | HTTP/WebSocket endpoints | [docs/webserver-endpoints.md](docs/webserver-endpoints.md) |
| Scope & governance | Whether a feature belongs in the project | [SCOPE.md](SCOPE.md), [GOVERNANCE.md](GOVERNANCE.md) |

---

Philosophy: Reading comes first. Lightweight apps, analytics, standby customization, and on-demand services are part of CrossMux. New features must justify RAM, Flash, power, and maintenance costs; use [SCOPE.md](SCOPE.md) to evaluate them.

---

## CPYOS fork notes in this tree

This repository is the **release tree**. It carries the published copy of the
engineering docs; the development tree's `docs/` is the source of truth and this
tree is refreshed from it at release time, with `rpr` → `kiikoread` and other
brand/path normalisations applied.

| Need | Read |
|---|---|
| Release procedure and layout gates | [`docs/cpyos/release.md`](docs/cpyos/release.md) |
| What shipped in a given version | [`docs/releases/`](docs/releases/) |
| Install / flashing for users | [`docs/cpyos/install.md`](docs/cpyos/install.md) |
| Security boundary | [`docs/cpyos/security.md`](docs/cpyos/security.md) |
| The JJWXC private-component boundary | [`docs/engineering/private-book-source.md`](docs/engineering/private-book-source.md) |
| Upstream sync policy | [`docs/cpyos/upstream-sync.md`](docs/cpyos/upstream-sync.md), [`docs/engineering/upstream-merge-policy.md`](docs/engineering/upstream-merge-policy.md) |

**Project-level CPYOS records do not live here.** Status, backlog, branch
policy, lessons and the round-by-round chronology live in the private outer
repository (`cpyos/AGENTS.md`, `cpyos/docs/`) — they name local paths, worktrees
and device identifiers that must not reach a published tree.

**Do not append dated round-log sections to this file.** Release-facing change
notes belong in `docs/releases/<version>.md`; engineering detail belongs in
`docs/engineering/`. Numbered sections below are the standing rules that predate
that split, not a journal.

## 66. 分支、dev→public 同步与设备版本规则（硬约束）

本节自 2026-11-16 起生效，是后续所有 agent 的工作入口；与旧流程冲突时以本节为准。

### 66.1 开发顺序

1. **所有本机修改先在 `dev` 做**。大型/长期功能先从 `dev` 切 `feat/<topic>` 或
   `work/<topic>`，完成、构建、测试后再合回 `dev`；不要直接在 `feat/*` 上发版。
2. `dev` 是唯一集成分支。**不要把 dev、feat、work 或私有组件分支直接 push 到公开仓**。
3. 私有组件 `src/jjwxc/` 只存在于 dev 工作树，必须在独立私有仓 `cpyos-jjwxc` 维护；
   **绝不对它执行 `git add`**，public 树也绝不能出现被跟踪的 `src/jjwxc`。

### 66.2 与远端 `fork/cpyos` 同步

1. 每次同步 public 前先 `git fetch fork --prune`。
2. **公开分支必须从当前 `fork/cpyos` 的最新 tip 派生，不能从一个陈旧的本地 `cpyos`
   快照继续提交**。最少检查：
   ```bash
   git rev-list --left-right --count fork/cpyos...HEAD
   ```
   结果必须是 `0 <ahead>`（behind 为 0）；若 behind 不为 0，先把远端合并/重建到新分支，
   不要用旧分支继续追加。
3. public 采用“**内容快照**”而不是把 dev 的私有历史 merge 进去：
   从 `fork/cpyos` 建新分支，复制 dev 的 tracked 内容，保留 public 的站点/发布文件，
   做私有字符串和 SSID 清洗，构建 `readpico`，然后提交。
4. 同步后必须满足：`git diff --name-only dev cpyos` 只允许
   `src/main.cpp`（dev 的私有调试路径）和 `ports/metalio_plus/docs/plus-feature-matrix.md`
   （public 已清洗的 SSID）等**已登记的**差异；出现其他差异就是同步漏项。
5. 不使用 force push；发布 tag 只从干净的 public 提交创建。

### 66.3 发版

- 没有用户明确的“发版”指令，不 bump `crosspoint.version`、不建 tag、不 push。
- 发版时先确认 public 是 `fork/cpyos` 的后代且工作树干净，再按 [`docs/cpyos/release.md`](docs/cpyos/release.md) 的
  `cpyos-X.Y.Z` tag 流程执行；发布后核对 `esp_app_desc`、资产、Pages/OTA 清单。

### 66.4 设备版本号必须可区分（用户反馈定位）

基版本（`platformio.ini` 的 `crosspoint.version`）由所有设备共享；**每个设备的完整版本
必须在末尾带设备标签**，反馈版本号即可判断设备，不允许两个设备给出同一个完整版本串：

| 设备 | 版本标签 | 示例 |
|---|---|---|
| Read Pico | `-rp` | `0.8.0-rp` |
| Metalio E-INK4 Plus | `-e4p` | `0.8.0-e4p` |
| Metalio E-Ink 4 | `-e4` | `0.8.0-e4` |
| EEGO A4 | `-eego-a4` | `0.8.0-eego-a4` |
| Murphy M4 | `-m4` | `0.8.0-m4` |
| X3 | `-x3` | `0.8.0-x3` |
| X4 / X4 Pro / X4C | `-x4` / `-x4pro` / `-x4c` | `0.8.0-x4` |
| C3 共享构建 | `-c3` | `0.8.0-c3` |

- 设备标签写进该 env 的 `-DCROSSPOINT_VERSION`；About 页、崩溃报告、OTA 清单和用户反馈
  都显示完整版本。
- Release **tag/文件名**仍用不带设备标签的 `cpyos-<base>`（一次发布包含多个设备镜像），
  但每个镜像的 `app_desc.version` 必须带自己的设备标签。
- 如果以后需要“纯数字也互不重合”，必须先和用户讨论再改为按设备分配独立 MAJOR/MINOR
  版本线；不要私自把共享基版本拆成多条数字线。
