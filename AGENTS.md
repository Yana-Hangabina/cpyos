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

## 52. 晋江客户端私有化（Tier 3B）：边界、构建与 dev/public 同步

晋江（JJWXC）的具体实现已从公共源码树移出到 `src/jjwxc/`（私有），核心只保留
`src/booksource/` 的接口与空桩。完整契约、构建参数与验证命令见
[`docs/engineering/private-book-source.md`](docs/engineering/private-book-source.md)。

要点：

- **公共侧**：`src/booksource/BookSource.{h,cpp}`（类型 + 注册表）、`RowTail.h`（纯映射，有宿主测试）、
  `PsramAllocator.h`；阅读器保留源相关方法的**声明**与无组件时的空桩；`JjwxcCommentSidecar.h` 是
  离线计数格式，仍属公共。i18n 键、图标、AppId 按用户要求保留公开。
- **私有侧**：`src/jjwxc/{app,protocol,test}`，其中 `JjwxcSource.cpp` 是唯一的注册符号
  `booksource::privateSource()`。`JjwxcReaderMethods.cpp` 承载原 `EpubReaderActivity` 的晋江方法与
  三个调试入口；`contentsFilterable`/`rebuildContentsRows`/`contentsTocOfRow` 等**通用**目录工具留在公共。
- **开关**：dev 树 `[s3_ble_psram]` 定义 `-DCROSSPOINT_BOOKSOURCE_JJWXC=1` 并加
  `-Isrc/jjwxc/app -Isrc/jjwxc/protocol/src`；public 树**不定义**该宏，`[base]` 的
  `build_src_filter` 里 `-<jjwxc/>`，目录在 `.gitignore` 中。
- **私有仓**：<https://github.com/Yana-Hangabina/cpyos-jjwxc>（private，`main`，内容即 `src/jjwxc/`）。
  发布流水线用只读 deploy key（`secrets.JJWXC_DEPLOY_KEY`）把它 clone 到 `src/jjwxc`，
  再 `pio run -e readpico_jjwxc`；缺 secret 或 clone 失败会让发布**故意失败**。
  普通 `pio run -e readpico` 是公共/无源目标，CI 与普通 clone 都走它。
- **构建判据**：两种目标都必须 SUCCESS——
  `readpico`（dev，带私有组件）与 `readpico_nosource`（dev，验证公共回退）；
  public 树只有 `readpico`（等于 nosource）。public 镜像里
  `nm firmware.elf | grep -c JjwxcActivity` 必须为 **0**。
- **回归**：`src/BookSourceContractTest.cpp`（37 项：状态编号、图标枚举编号、无组件时全部
  helper 惰性、`rowTailFor` 全状态映射）必须绿；15 套协议/存储宿主测试（crypto/protocol/
  unpurchased/cookies/discover/favorites/progress/purchase/comments/devauth/bookcrypto/
  saybody/client/login/cachequeue）在 `src/jjwxc/protocol` 新路径下全部通过。
- **同步纪律**：dev 是唯一开发源；public 只提交公共侧，**绝不提交 `src/jjwxc`**。
  跨树改动拆成"公共接口/核心"与"私有实现"两半，公共侧必须能单独构建并通过契约测试。
  发布带晋江 App 的固件由 public 发布流水线（`readpico_jjwxc`）产出。
- **历史清理（2026-11-04）**：public 的 `cpyos` 历史已重写，从每个提交中剔除
  `lib/JjwxcApi`、`src/activities/apps/jjwxc`、`src/TlsProbe.*`、`src/JjwxcCacheQueueTest.cpp`；
  0.1.0–0.2.3 的 tag 与 release 已删除，旧资产备份在 `artifacts/legacy-releases/`。
  不可达对象可能仍留在 GitHub 存储与 fork network 中，直到 GitHub GC 或 Support 清理。

## 53. 0.4.0：网页阅读、单一工具抽屉与褪色遮罩

本地 dev 树（`feat/jjwxc`，`cacdf678`）在 0.3.0 之后新增了浏览器合并提交与两次弹窗表面修正。
本次把它们同步进 public 并发布 **0.4.0**（tag `cpyos-0.4.0`，commit `43f519b4`）。

### 同步范围

- **网页阅读 App**：新增 `lib/WebBrowser/`（URL、HTML 扫描、正文提取、分页、编码、书签/历史）、
  `src/activities/apps/webbrowser/`、`src/AppCatalog.{h,cpp}`、`test/webbrowser/`（176 项宿主检查 +
  2 个变异步骤）、`docs/engineering/web-browser.md` 与产品设计文档。
- **单一工具抽屉**：删除 `AppsMenuActivity`，`MyActivity` 改为 4 列应用网格，入口统一到
  `AppCatalog`；`AppVisibility` 追加 `WebBrowser = 18`（持久化位不复用），
  `AppVisibilitySettingsActivity` 改读目录。
- **弹窗表面**：`GfxRenderer::fillRectScrim` 由加黑点改为**褪色**（保留四分之一墨迹），
  `BaseTheme::drawModalCardFrame` + `CpyTheme` 的 2 px 实线描边；等待卡/消息卡/选项弹窗共用。
- **`src/main.cpp` 手工合并**：加入浏览器串口钩子与 `APPS → MyActivity(...,1)`；
  保留 public 独有的 `OTAPROBE`/`OTAINSTALL`、`STANDBY → goToReaderStandby`、`/BOOKS/test.*` 路径。
- **i18n**：新增浏览器文案，pack **1672 键 / 334,397 B**；数据分区布局不变
  （pinyin `0xe70000` / web `0xec6000` / hyphen `0xf00000` / i18n `0xf70000` / emoji `0xfd0000`）。
  非中英界面必须完整安装或重刷数据分区。

### 构建与发布

- 本地 `readpico`：RAM **91,072 B (27.8%)**、Flash **7,051,026 / 7,536,640 (93.6%)**。
- 本地 `readpico_jjwxc`：RAM **94,632 B (28.9%)**、Flash **7,342,778 / 7,536,640 (97.4%)**；
  本地镜像的 `app_desc` 版本仍是共享 `libesp_app_format.a` 的旧串，以 CI 为准。
- CI Release `41833061263` 成功：`app_desc project=crossmux version=cpyos-0.4.0`（无 `-dirty`），
  `readpico-firmware.bin` = `readpico-app1.bin` = **7,348,416 B**，
  sha256 `c4b920f2a8cacd9989320c39429dea0558c18f08539aa93fbf5fe8e97a666acb`，
  app0 余量 188,224 B；18 个资产。
- `manifest-upgrade.json` / `manifest-app.json` 同时写 app0 `0x10000` 与 app1 `0x740000`，
  并写五个数据包；`manifest-install.json` 仍是完整安装语义（bootloader/partition/boot_app0/app0）。
- **Pages 同 commit 去重**再次出现：release 的 deploy 与 branch Pages 都指向 `43f519b4`，
  live `latest.json` 停在 0.3.0。按既有做法推送 site-only `a484c042`
  （静态版本占位改为 0.4.0），Pages run `41838208992` 成功后 live `latest.json` /
  `ota/readpico.json` 均为 0.4.0，下载清单与站点功能卡同步。
- 用户明确要求**推送后不再做本地/真机验证**，因此本轮没有刷机；设备仍停留在用户手上的版本。

## 54. 0.5.0：章评、单行阅读器标题栏与界面细节

### 同步范围（dev → public）

- **私有组件**：`src/jjwxc` 已更新并推到 `Yana-Hangabina/cpyos-jjwxc`（commit `aef2b17`，
  章评与购买抽屉细节）。发布流水线从该仓 clone；公开树仍不包含 `src/jjwxc`。
- **章评**：阅读器 More / 经典菜单 →「章评」；`paragraphId == 0` 复用 `JjwxcCommentActivity`
  与 JJD1，缓存 `comments/<chapterId>-0.bin`，不提供写章评。
- **阅读器**：单行标题栏，进度百分比移到页脚波浪条右端。
- **工具抽屉**：三列，5 个汉字的「晋江文学城」不再截断。
- **休眠**：超时休眠即使选了 Quick Resume 也显示正常睡眠画面；`goToSleep()` 会等待 Sleep
  Activity 真正成为当前页，并在失败时直接画默认睡眠面，避免把旧页面留在屏上。
- **其他界面**：Wi-Fi 信号格/锁图标在右边距内对齐；等待卡按内容收缩；emoji 子集扩到 250 个
  码位且字号切换失败时保留旧面；设置选择器箭头、弹窗文字轴与底部留白、购买抽屉禁用按钮和
  摘要字号修正。
- **字体资源**：系统 TTF/def 增加 U+2039/U+203A 等箭头别名；emoji TTF 126,512 B；
  `scripts/build_emoji_subset.py` 与 `scripts/tests/test_emoji_pack.py` 随仓库提交。
- **README / 官网重写**：只说相对 CrossMux 上游的新增与改进，去掉许可证与设计理念段落；
  官网只保留功能、界面、设备、刷机与致谢。
- **i18n**：pack **1675 键 / 334,398 B**，数据分区尾部剩 4,528 B，布局不变；
  非中英界面必须完整安装或重刷数据分区。

### 构建与发布

- 本地 `readpico`：RAM **91,072 B (27.8%)**、Flash **7,053,898 / 7,536,640**；
  `readpico_jjwxc`：RAM **94,632 B (28.9%)**、Flash **7,347,550 / 7,536,640**。
- CI Release `41975232407` 成功，18 个资产；`app_desc project=crossmux version=cpyos-0.5.0`
  （无 `-dirty`），`readpico-firmware.bin` = `readpico-app1.bin` = **7,353,200 B**，
  sha256 `d2aa38a5120bdc6e33978d810f21b3fa962653c328a9b70d0c8c0a1fb757eaef`，
  app0 余 **183,440 B**。
- `manifest-upgrade.json` / `manifest-app.json` 同时写 app0 `0x10000` 与 app1 `0x740000`，
  并写五个数据包；`manifest-install.json` 仍是完整安装语义。
- 分支 Pages 在同一 commit 先部署了 0.4.0，release 的 deploy 被去重；推送 site-only 提交
  触发 Pages 后，live `latest.json` / `ota/readpico.json` 更新为 0.5.0。
- 按既有要求，推送后不做本地/真机验证。

## 66. 分支、dev→public 同步与设备版本规则（2026-11-16，硬约束）

本节是后续所有 agent 的工作入口；与旧流程冲突时以本节为准。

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
- 发版时先确认 public 是 `fork/cpyos` 的后代且工作树干净，再按 §31 的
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

## 67. 原生 ELF 插件运行时 Phase 1（2026-11-17，e4plus 已上机）

目标：把游戏/浏览器等可执行内容做成 SD 卡外置 ELF，缓解 app0 压力。Phase 0（readpico 内嵌 /
e4plus 从 SD 加载 POC）已提交；本节是 **e4plus（ESP32-S31）Phase 1 产品化**，工作在独立
worktree `work/plugin-runtime-e4p`（基于 Phase 0 `5014a32b`），**不要与 readpico 构建混用**。

### 67.1 已完成

- **包格式**：`/.crosspoint/plugins/<id>/manifest.json + plugin.elf`；扫描时校验
  id/目录一致、`api==1`、`arch`（Plus=`riscv32`，ReadPico=`xtensa`）、`entry==app_main`、
  ELF32/LE/可执行/e_machine/≤2 MiB。坏包保留在列表里并显示原因，不静默消失。
- **ABI v1**：`src/plugins/cpyos_plugin_api.h`，纯 C、append-only。`argv[0]` 传
  `CpyosPluginApi*`；提供宽高、draw（clear/fill/text/measure/present）、输入事件队列、
  时间/延时、日志、退出请求、PSRAM alloc/free。**插件不得 import libc/PLT**；2048 参考包
  无 `UND`、无 relocation。
- **宿主**：`PluginManager`（扫描/校验）、`PluginHost`（单任务、24 KiB 内部栈、ELF 在 PSRAM、
  RenderLock、`.running` 崩溃标记、最长 4 s 协作退出后强删）、`PluginActivity`（输入转发、
  Back 退出；退出前推进一次输入快照，避免父列表被同一次 Back 连带弹出）、`PluginsActivity`
  （Retry 重扫 + 每包一行）。
- **入口**：`AppId::NativePlugins=22`、`goToNativePlugins()`、AppCatalog tile（现有
  `STR_PLUGINS` + `UIIcon::Apps`，避免新增英文 i18n 键撞 15-bit blob 上限）。全部由
  `CROSSPOINT_PLUGIN_RUNTIME` 门控（e4plus `cpyos_app`/`main` 定义；readpico_plugins 环境已定义）。
- **e4plus 构建**：`cpyos_app` 增加 `src/plugins/*.cpp`、`elf_loader` REQUIRES 和宏；
  `main` 增加 `plugins` 串口命令。`ports/metalio_plus/CMakeLists.txt` 在 configure 期断言
  `IDF_TARGET==esp32s31`。
- **参考插件**：`plugins/native/2048/`（C + API，4×4 2048，d-pad/滑动、游戏结束、Back 退出），
  `build.sh` 用 ESP-IDF 6.1 `project_elf` 产出 ~2.8 KB ELF；`manifest.json` 为 riscv32。

### 67.2 真机验证（e4plus，2026-11-17）

- shell 镜像 `0.3.1-plus-test1-e4p`，两 app 槽均写入并 `Hash of data verified.`。
- 串口 `plugins` 打开列表，`ring 1` + `confirm` 打开 2048；日志
  `ELF loader version: 2.1.0`、`elf->entry=0x...`、`plugin[2048]: 2048 starting`。
- 屏幕：4×4 棋盘、两个 2、分数 0；两次 Down 后分数 4（合并成功）。
- Back 回到「插件」列表且列表保持（单次回退）；再按 Back 才回首页。
- 首次实现用 `fopen` 失败（`/.crosspoint` 不是 FatFS VFS 根）→ 改为 `Storage.open` + HalFile
  `seek/read` 的 `elf_source_t`；这是 Plus SD 路径的硬约束。

### 67.3 构建 / 安装

```bash
cd ports/metalio_plus
. /Users/hongbin/Documents/projects/cpyos/.scratch/esp-idf-6.1/export.sh
CPYOS_SHELL_DEMO=1 CPYOS_ACTIVITY_PROBE=1 CPYOS_UI_PROBE=1 idf.py --preview -B build_shell reconfigure build
python3 scripts/flash_metalio_plus.py --layout port-ota --firmware build_shell/cpyos_metalio_plus.bin \
  --no-data --slot both --allow-versioned \
  --reuse-backup /Users/hongbin/Documents/projects/cpyos/device/plus_full_backup_20261117_pre_plugin_p0.bin
bash plugins/native/2048/build.sh
```

上传（一次会话、64 B ACK、无重启）：
`exp/plus_session.py <log> --plan <plan>`，plan 里 `c:mkdir ...` 三次 + 两行
`u:<local>:/.crosspoint/plugins/2048/<file>`。

### 67.4 隔离规则

`docs/engineering/target-isolation.md` + `scripts/check_target_isolation.py`：
e4plus 必须 `esp32s31` + `partitions_plus_ota.csv`（两 6.375 MiB 槽），readpico 必须
`partitions_readpico.csv`（同尺寸槽），设备探测按芯片族拒绝错刷；Plus CMake 在 configure 期
直接拒绝非 `esp32s31`。**readpico 与 e4plus 永远使用各自 worktree/build 目录/缓存，不共享
`.pio`、`build*`、`sdkconfig`。**

### 67.5 未做

真实安装/更新 UI（现在靠文件传输/串口拷贝）、包签名/权限、MMU 级隔离（插件崩溃仍会重启
设备，但 `.running` 会标记）、readpico 真机与 `xtensa` 包、插件目录自动下载。

### 67.6 Read Pico Phase 1（2026-11-17）

- **代码同步**：把 e4plus Phase 1 的共享部分（`src/plugins/`、插件活动、
  AppCatalog/AppVisibility/ActivityManager、2048 源、隔离脚本/文档）应用到 readpico
  worktree `work/plugin-runtime`；**不复制 `ports/metalio_plus` 的构建改动**。readpico
  `readpico_plugins` env 已有 `CROSSPOINT_PLUGIN_RUNTIME=1`，Phase 1 宿主直接编译。
- **Xtensa 插件**：`plugins/native/2048/build_xtensa.sh` → 2,668 B；
  `-ffreestanding -fno-builtin` 是必须的（否则编译器引入 `memset` UND）。只保留
  `R_XTENSA_RELATIVE`，无 libc/PLT。manifest 用 `manifest-xtensa.json`（arch=xtensa）。
- **栈**：Xtensa 用 **20 KiB** 内部栈（32 KiB 在 Phase 0 分配失败）；e4plus 仍 24 KiB。
- **6.375 MiB 对齐**：`readpico_plugins` 按 `partitions_readpico.csv` 构建
  Flash **5,417,243 / 6,684,672 B (81.0%)**、RAM **89,980 B (27.5%)**、bin
  **5,422,720 B**，app_desc `crossmux` / `0.7.0-rp`（共享
  `libesp_app_format.a` 的元数据已用 `artifacts/platformio-recovery/` 恢复并把
  project/version 字段改为正确值；CI 干净构建不需要这一步）。
- **已写设备**：新分区表、app0(0x10000)、app1(0x670000)、pinyin@0xCD0000、
  web@0xD26000、hyphen@0xD60000、i18n@0xDD0000、emoji@0xE30000、core@0xE50000；
  每段 `Hash of data verified.`。**写完后设备 USB-Serial/JTAG 不再应答，需要物理
  拔插 USB/断电重启**后才能继续；不要在这之前反复 esptool 重试。
- **调试入口**：`CMD:PLUGINS` 打开插件列表，`CMD:MKDIR <path>` 建包目录；
  2.7 KB 的插件可用 `exp/putfile.py`（64 B 节流）上传到
  `/.crosspoint/plugins/2048/`。
- **未完成**：readpico 上的插件列表/启动/输入/Back 与截图；恢复 USB 后先确认
  启动版本 `0.7.0-rp`、I18N/数据分区正常，再传包测试。

#### 67.6a Read Pico 复测结果（2026-11-17）

- 新 6.375 MiB 表 + app0/app1 + 数据分区已刷入；设备启动 `0.7.0-rp`，SD 数据分区正常，
  `CMD:PLUGINS` 列表出现 `2048`。
- 首次启动插件崩溃：`GfxRenderer::drawText` LoadStoreError，插件 `.text` alias 被当字符串读。
  根因是 **`.text` 大小 0x536 被 loader 向上对齐到 0x538，吞掉了 `.rodata` 起始 0x6f2 的前两字节**；
  `l32r` 的 rodata 指针因此被 `elf_remap_text` 映射到 I-bus alias。
  修法：`sec[TEXT].size` 保留真实未对齐大小，分配时仍单独对齐（`text_alloc_span`）；
  改动在 `native_plugins/ElfLoader/src/esp_elf.c`。
- 修复后 2048 正常渲染；`CMD:ROWDOWN`（bench 映射 Down）移动合并；`CMD:HOME` 退出时
  `2048 exiting`/`finished`，任务干净结束，无 panic。最终镜像 **5,502,880 B**、`crossmux/0.7.0-rp`。
- 插件扫描改用 `HalFile` 目录迭代：readpico 的 `SDCardManager::listFiles` **跳过目录**，
  旧实现只看到 Retry 行；e4plus 的 listFiles 恰好返回目录，所以此前没暴露。
- 串口安装用 raw termios（不碰 DTR/RTS）的 `RawPort`；pyserial 打开/关闭会把 readpico
  USB-Serial/JTAG 弄死，只能拔插恢复。

### 67.7 Phase 2：跨目标合并 + 插件管理 UIUX（2026-11-17）

- **跨目标合并**：`work/plugin-runtime` 合入 `work/plugin-runtime-e4p`，合并提交
  `131f1a67`；共享运行时采用 readpico 的 loader/扫描/调试修复，e4plus 保留
  `ports/metalio_plus` 构建与串口命令。随后 readpico 分支 fast-forward 到同一提交。
- **Plus loader 同步**：`ports/metalio_plus/components/elf_loader/src/esp_elf.c`
  也采用“`.text` 保留真实未对齐 size、分配单独对齐”的修法，两个 target 对非字对齐
  `.text` 的插件行为一致。
- **插件管理页**：CPYOS 列表语法（图标 + 名称 + 版本/大小/架构 + 已安装/错误），
  重试行（刷新图标、路径、包数），触屏左滑/长按进入标准内联删除确认；删除后重扫。
  空包时重试行副标题复用 `STR_NO_PLUGINS_INSTALLED`。没有单独的“打开目录”行：
  FileBrowser 的 Back 会先上溯目录，单层插件选择器不该保持这个语义。
- **错误面**：`PluginActivity` 启动/重定位失败改用 `status_card::paintMessage`，
  与全系统等待/消息卡统一。
- **Back 自动化**：`Activity::debugBack()` + readpico `CMD:BACK` 走
  `PluginActivity::beginExit()`；e4plus 用 shell `key back` 验证 Back 回到管理页。
- **构建/真机**：Plus shell `build_shell` SUCCESS，镜像 6,125,568 B；两槽刷入并
  `Hash of data verified.`；插件页/2048/Back 截图在
  `artifacts/phase1_plugin_runtime/e4plus/`。
- **仍待**：在线插件目录/下载、签名与权限、单插件资源限额、插件 SDK 包。

- **合并后构建**：readpico_plugins 也通过：RAM 27.5%、Flash 5,511,291 / 6,684,672
  (82.4%)、bin 5,516,560 B、`crossmux/0.7.0-rp`。Plus 镜像 6,125,568 B，两槽已刷；
  readpico 设备本轮未再刷（上一轮 Phase1 镜像仍可运行，Phase2 共享代码已编译验证）。

### 67.8 Phase 2 收口：目录/安装、完整性、限额、SDK（2026-11-17）

- **目录**：`src/plugins/PluginCatalog.{h,cpp}` 解析 `PEXT1` TSV；设备优先读
  `/.crosspoint/plugins/catalog.txt`（可 `file://`，离线可用），否则走
  `CPYOS_PLUGIN_CATALOG_URL`（默认 Pages）。`PluginsActivity` 合并已装/目录条目：
  同版本“已安装”、旧版本“更新”、仅目录“未安装”并可点装。
- **安装**：`plugin.part` → 校验 size + SHA-256 + ELF 架构 → 替换 `plugin.elf` 并写含
  sha256 的 manifest；失败保留旧包。旧的 `replaceFile` 在已有文件上失败，已加
  remove+rename 回退（实测 1.0.0→1.0.1 更新成功）。本地 file:// 安装不联网。
- **网络**：16 KiB PSRAM worker（8 KiB 内部回退），只用最后保存的 Wi-Fi；共享
  `status_card` 等待卡 + 进度/取消。远端 HTTPS 路径已编译，本轮无可用 Wi-Fi，未实测。
- **完整性/限额**：SHA-256 仅校验完整性，不是签名/沙箱；`PluginHost` 给单插件
  **2 MiB PSRAM / 32 个活跃分配**上限，插件返回时统一回收；输入队列有界，绘制由
  renderer 裁剪。两个 loader 都使用 `.text` 真实未对齐 size。
- **SDK**：`plugins/sdk/`（模板、双架构 manifest、`build_xtensa.sh` / `build_e4p.sh`），
  两个模板均无 UND；`scripts/build_plugin_catalog.py` + `plugins/catalog/README.md`。
- **真机（Plus）**：本地目录安装 Demo 2,808 B，更新 1.0.0→1.0.1，启动日志
  `plugin[demo]: 2048 starting`；测试包已删除，2048 保留。

### 67.9 Phase 3：插件持久化、Read Pico 验收（2026-11-17）

- **ABI 追加**：`cpyos_plugin_api.h` 末尾新增 `data_read/data_write`，作用域
  `/.crosspoint/plugin_data/<id>/`，文件名 `[A-Za-z0-9._-]{1,48}`，单次写入 ≤64 KiB；
  旧插件按 `struct_size` 忽略。无跨插件/任意文件访问。
- **2048 存档**：棋盘/分数/RNG/结束标志写 `save.bin`（退出时），下次启动恢复；
  Read Pico 实测“移动→Back→重开”帧缓冲逐字节相同（cmp 0）。
- **Read Pico 栈修复**：Xtensa 插件任务栈改 **32 KiB PSRAM**（`xTaskCreatePinnedToCoreWithCaps`，
  删除用 `vTaskDeleteWithCaps`）。Wi-Fi + 目录 UI 下有 20 KiB 内部栈时 `cannot create the plugin task`；
  PSRAM 后启动正常，运行期内部 Free 约 57 KiB。
- **站点资产**：`site/plugins/manifest-v1.txt` + `2048-riscv32.elf`/`2048-xtensa.elf`
  由 `scripts/build_plugin_catalog.py` 生成；Pages 发布后默认远程目录才可用。
- **验收**：`scripts/plugin_back_smoke.py --target readpico` **PASS**；本地目录安装
  `Demo 2048`（Xtensa 2,668 B）并显示已安装；最终 readpico RAM 27.5%、
  Flash 5,513,163 / 6,684,672 (82.5%)、bin 5,518,432 B、`crossmux/0.7.0-rp`。
- **远端目录未实测**：设备连到的 AP 是 10.229.51.21，Mac 在 30.128.92.189，不同子网，
  `status -1`；本地 `file://` 目录、安装、更新、持久化均已实测。

- **卸载**：删除插件包时同时删除 `/.crosspoint/plugin_data/<id>`；更新保留数据。
  `site/plugins` 中的 2048 资源已更新为 1.1.0（持久化版本）。最终 readpico 镜像
  **5,518,432 B**、Flash 5,513,163 / 6,684,672 (82.5%)；e4plus 构建并已刷入
  **6,125,568 B**；2048 1.1.0 已上传，Back smoke PASS，存档前后帧逐字节相同。

### 67.10 Phase 4：全部小游戏插件化（2026-11-17）

- `plugins/native/build_games.sh` 一次构建 6 个游戏 × 2 架构：`2048`、`sokoban`、
  `gomoku`、`minesweeper`、`sudoku`、`chinese-chess`。全部 freestanding，无 libc/PLT/UND；
  `game_common.h` 只使用 host API 和整数绘制。
- 包尺寸（RISC-V / Xtensa）：2048 2708/2956、Sokoban 3236/3392、Gomoku 2400/2712、
  Minesweeper 2460/2676、Sudoku 2308/2564、Chinese Chess 3324/3752 B。
- `site/plugins` 目录已包含 12 个 ELF + `manifest-v1.txt`，可随 Pages 发布成远程目录。
- e4plus 实测：6 个包全部安装、`pluginlaunch` 启动/Back 退出无 panic；每个游戏做了一次
  输入动作（Sokoban 移动、Gomoku 落子、Minesweeper 挖格、Sudoku 填数、Chinese Chess 走子）。
  截图在 `artifacts/phase1_plugin_runtime/e4plus/games/`。
- 这批是**可玩外置版**，不是内置版的完整功能对齐：Gomoku/Chinese Chess 为双人本地，
  Sudoku 固定题目、Minesweeper 无插旗、Sokoban 3 关；内置游戏保留作为回退，待后续补齐
  难度/AI/存档/菜单后再移除。
- `pluginlaunch <id>` 是 bench 命令，用 replace 而非 push，避免前一局插件仍留在栈上。
- e4plus 最终镜像 **6,126,144 B**，两槽已刷；readpico 的 Xtensa 包已构建但本轮未切换设备安装。

### 67.11 完整迁移：插件构型移除内置游戏（2026-11-17）

- `CROSSPOINT_PLUGIN_RUNTIME` 构型（`readpico_plugins`、Plus `CPYOS_SHELL_DEMO=1`）现在
  **不再编译内置游戏**：`ActivityManager` 的 include/`goTo*` 与 `AppCatalog` 的入口全部按该宏
  门控；Plus 的 `cpyos_app/CMakeLists.txt` 用 `list(FILTER ... EXCLUDE)` 去掉六个游戏目录，
  `readpico_plugins` 用 `build_src_filter` 做同样排除；readpico 的 `MINES`/`SOKOBAN`/`2048`
  bench 钩子也在该构型下关掉（`src/main.cpp`）。
- **`GameUi.cpp` 不能排除**：`reading-stats` 与 `avatar` 仍共用 `gameTouchActionRect` 等辅助函数。
- e4plus：镜像 **6,015,328 B**（较迁移前 6,126,144 B **−110,816 B**），6 个内置 Activity
  符号均为 0；重刷后 `pluginlaunch` 六个包全部启动、Back 退出、`plugin_back_smoke.py` PASS。
- readpico：`readpico_plugins` bin **5,419,456 B**、Flash **5,414,195 / 6,684,672 (81.0%)**、
  RAM **90,164 / 327,680 (27.5%)**，Flash 较迁移前 5,513,163 **−98,968 B**；六个内置 Activity
  符号均为 0。Xtensa 包仍需在设备连上后安装并逐项验收。
- 非插件构型（普通 `readpico`、Plus 非 shell 构型）**仍保留内置游戏**作为回滚路径；等插件版
  功能对齐、插件运行时成为默认后再删除源码。远端目录仍等待 `site/plugins` 的 Pages 部署。

### 67.12 插件进入工具页/隐藏应用与插件 i18n（2026-11-17）

- **工具页直接启动已安装插件**：`AppCatalog` 在插件构型下把 `native_plugins::scan()` 的
  可加载包追加到内置应用之后，每个包一枚瓦片（内置六个游戏复用原游戏图标与本地化标题）；
  “插件目录”瓦片仍保留，用于安装/更新/卸载。工具页点击直接 `goToNativePlugin(id)`，
  不再必须先进入插件列表。
- **接入“隐藏应用”**：`AppVisibilitySettingsActivity` 同样列出已安装插件；插件可见性按
  **插件 id** 持久化到 `/.crosspoint/plugins/.visibility`（`PXHV1` + 每行 id），而不是挤占
  `hiddenAppsMask` 的固定位。切换时立即写盘，进入工具页时重读文件；卸载/重装同名插件会保留
  隐藏选择。`PluginsActivity::rescan()` 会 `invalidatePlugins()`，返回工具页后自动刷新。
- **插件 i18n ABI**：`CpyosPluginApi` 追加只读 `const char* (*text)(int32_t id)`；
  `CpyosPluginText` 的 id 稳定且只增不改，旧插件通过 `struct_size` 忽略该字段，
  `cpyos_plugin_text()` 对旧宿主/未知 id 返回空串。宿主把 id 映射到**既有游戏翻译键**
  （`STR_*_TITLE`、`STR_2048_SCORE`、`STR_GOMOKU_*`、`STR_MINESWEEPER_*`、
  `STR_SOKOBAN_*`、`STR_SUDOKU_*`、`STR_PIXEL_SWITCH_INTRO_MOVE` 等），
  **没有新增 i18n 键，因此不需要重刷语言包**。
- 六个游戏已改用该服务显示标题、分数、胜负、重开和操作提示；棋盘符号、棋子名和数字不走翻译。
  插件管理列表的已安装/可安装行也显示本地化游戏名。插件包与 `site/plugins` 12 个 ELF + manifest 已重新生成。
- readpico 真机验证：工具页出现六个插件瓦片并可启动；隐藏应用页可把 2048 设为关，
  返回工具页后瓦片消失；重新开启后恢复。2048 显示「得分 0 / 方向键：移动」，数独显示
  「数独 / 方向键：移动 · 落子」。
- readpico 最终镜像 **5,425,616 B**、Flash **5,420,355 / 6,684,672 (81.1%)**、
  RAM **90,204 / 327,680 (27.5%)**，sha256
  `4373d57d91b5a2d8ad8a207a85f313f3566f884f37313e074046227d445e7643`。
  e4plus 构建通过（**6,021,504 B**），但本轮设备是 readpico，**未刷 e4plus**；
  其 SD 上的 RISC-V 六包仍是旧文案，连接后需重新安装 `plugins/native/*/dist` 或在插件页安装更新。

### 67.13 e4plus 回归：六包重装实测、死瓦片修复与 PDF 现状（2026-11-23）

- **设备与刷写**：ESP32-S31（`/dev/cu.usbmodem101`），CPYOS dual-OTA 表。先整片 16 MiB 备份
  （`flash_metalio_plus.py --backup .scratch/plus_full_16m_20261123.bin`，只在本地不入库），
  再把**同一镜像写入 app0/app1**（`--layout port-ota --slot both --no-data --allow-versioned`），
  两槽 `verify_flash` 与分区表预检均通过。镜像 **6,021,616 B**（槽 6,684,672 B，余 ≈663 KB）。
- **六个游戏包按当前源码重建**：`plugins/native/build_games.sh`（RISC-V 2,352–3,308 B、
  Xtensa 2,704–3,788 B）。经 `mkdir` + 64 B ACK-paced `putfile` 写入
  `/.crosspoint/plugins/<id>/{manifest.json,plugin.elf}`（共 12 个文件，全部 `putfile: ok`）。
  插件页显示 6 行「已安装」且**名字本地化**（2048 / 中国象棋 / 五子棋 / 扫雷 / 推箱子 / 数独，
  `riscv32`），第三行是远程目录地址。
- **逐个启动 + 一次输入**：`pluginlaunch <id>` 启动 Sokoban/Gomoku/Minesweeper/Sudoku/
  Chinese-Chess/2048，分别做上移、落子、挖格、落子、走子、方向键；六个都打印
  `plugin: <id> finished`，无 panic、无重启；`scripts/plugin_back_smoke.py --target e4plus`
  **PASS**。截帧确认棋盘、光标与本地化提示（如 2048「得分 0 / 方向键：移动」、
  五子棋「落子 · 白方」、中国象棋「红方 · 走子」）。
- **工具页与隐藏应用**：工具页出现六个插件瓦片 +「插件」+「插件目录」；把
  `PXHV1\n2048\n` 写入 `/.crosspoint/plugins/.visibility` 后 2048 瓦片消失
  （日志 `[APPS] catalog: 6 plugins, 1 hidden`），删除文件后恢复。
- **死瓦片修复的演进**：晋江瓦片原先只按 `ENABLE_CHINESE_VERSION` + PSRAM 编入目录，没有
  私有组件时点了毫无反应。本树先用运行时过滤修过（`0c8ede02`），随后合并 `work/plugin-runtime`
  时采用了上游的**编译期**门控（`#if defined(CROSSPOINT_BOOKSOURCE_JJWXC)`），后者更彻底，
  运行时过滤已随之移除。
- **PDF 在 e4plus**：本轮已完成适配（SD 载入 + PSRAM 执行），实现与验证见 §67.14。

### 67.18 双板一致性验收（2026-11-23 晚，Plus 已刷入并实测）

- **数据分区终于齐了**：`flash_plus_data.py` 写入六个 blob 后，启动日志
  `[I18N] pack: 34 languages, 1868 keys ... ready`、`[CORE] carrier present: 1640274 -> 2555704 bytes`、
  `[SDFS] Resident TTF /fonts/CPYOSCJKCore/... (2495 KB)`、`[SDFS] core font is the reader face at 16pt`、
  `PDF font/CMap assets ready`（启动时自动装 assets）。此前“重排缺字/33 语言失效”都是**没刷数据分区**。
  ★ **语言包必须用 app 构建写出的那份**（`ports/metalio_plus/build_shell/i18n_pack.dat`；
  CMake 用 `--builtin-langs en,zh_cn` 生成 port_i18n 头），源码树那份 all-language pack 的
  key/content 签名不同，启动会报 “different key set”。CI 的数据步骤已改为 拷贝构建产物。
- **核心字体覆盖旧 SD 副本**：`SystemCoreFont::writeFile` 在 `replaceFile` 失败时先显式 remove 再 rename、
  最后原地覆盖（Plus FAT 与引擎安装同一毛病）。修复后新载体被释放、reader face 切到 16pt 核心面。
- **CJK 重排真机通过**：`open /cjk.pdf` 截图（`artifacts/plus_parity_resume_20261123/cjk_reflow_core.png`）
  正文“你好，世界…山重水复疑无路…”完整无缺字；唯一方框是 PDF 里的西文弯引号 U+201C/201D
  （核心字族没有这两码位，Read Pico 同样如此，属已知限制）。
- **加密 PDF**：新生成的 RC4-40/user=1234 `/locked2.pdf` 真机弹键盘、输入 1234 后 `opened: pages=1`；
  旧 `/locked.pdf` 的密码并不是 1234（不是代码问题）。键盘布局：数字 1/2/3/4 位于 (35,103,171,239)@y772，
  OK (606,1144)，回退 (655,1010)。
- **300 页长文档**：`/long-300.pdf` 正常识别并渲染（`render 6/300 … step`，每页约 3 s，无错误）。
- **引擎安装**：同一 app 下 `pdfengineinstall` 连续两次返回 0（第二次走原地覆盖）。
  换 app 后必须先重建引擎（appTag=ELF SHA），否则返回 3。
- **待办**：①拔掉 USB 后验证“PDF 引擎已映射时 Standby 拒绝 light sleep”
  （新增守卫 `StandbyActivity`，插线时 `shouldLightSleep` 本来就不睡，无法观察）；
  ②网络引擎更新仍被 AP 的 TLS 掐断（`wolfSSL request failed status -1`），需可用网络复测；
  ③PDF 书签/批注 UI 与晋江 App 入口在 Plus 上的点验（代码为共享实现）。

## 68. 清缓存不再销毁读者数据（2026-11-19，本树已构建 / 引擎已重新配对 / **未刷机**）

推进 D1 的 EPUB 对齐审计时发现一个**六格式共存的数据丢失缺陷**：每本书的缓存目录
（`/.crosspoint/<fmt>_<hash>/`）里同时放着可再生产物与读者自己的数据，而所有清缓存路径
都对整个目录 `Storage.removeDir()`：

- 设置 → **清除阅读缓存**（`ClearCacheActivity`）一次抹掉卡上**每一本书**的高亮、批注、
  书签与阅读进度；弹窗文案只警告「所有阅读进度都会丢失」，从未说批注会没。
- 阅读器菜单的**清除分页缓存**（`Epub/Xtc/Cbz/Txt/Fb2::clearCache()`）同样。
- PDF 更隐蔽：`ensureCacheValid()` 在文件 size/mtime 变化时**静默**整目录删除。

修法是一处共享规则 + 六处落点全部改走它：`lib/BookCache/BookCachePrune.h`（纯规则：
`annotations.bin` / `annotations.txt` / `bookmarks.bin` / `progress.bin` 及其
`.tmp`/`.bak`/`.part` 兄弟保留，其余删除，目录本身保留）+
`BookCachePrune.cpp`（执行）。规则写成**用户数据的白名单**而不是缓存名黑名单：新增缓存
产物默认「可删」只损失一次重建，新增用户文件默认「可删」则是没人会发现的丢数据 bug。
保留 `.tmp`/`.bak` 是因为 `replaceFile()` 先写临时名再改名，掉电后那份可能是**唯一副本**。

★★ **本轮踩到并修掉的实现陷阱：边枚举边删会在“索引式目录游标”上跳过一半条目。**
第一版单次遍历就收敛，宿主的内存文件系统当场抓到 `page_11.bmp` / `txt-cache-version` /
`sections/` 全部残留。SdFat 的游标是按目录项位置走的（被删项当作空洞跳过），所以真机大概
不会犯，但**没人验证过这一点**，而两种模型下都正确的写法是：一遍统计实际删除数，
删过就再来一遍，直到某遍删除 0 项（32 遍上限防止“谎报删除成功”的文件系统空转）。
教训：**宿主替身不是装饰**——它抓到的是我实现里的真 bug，而这一条只有它能抓。

★ **测试自身的两个假绿，都被自己的护栏抓出来**（`run_book_cache_prune_test.sh` 现在强制要求）：
1. 变异补丁改动了文件却**打在错误的函数**上（`if (!name` 同时出现在 `isUserDataName()` 与
   `shouldDelete()`）⇒ 每个补丁必须在自己的位置留下 `/* XM-* */` 标记，runner 校验标记存在；
2. 内存文件系统的 `reset()` 漏掉一个开关（`stickyRemoveFailure`）⇒ 前一个用例的粘滞失败
   泄进后一个用例，瞬态失败断言静默变成卡死项断言。替身的 `reset()` 必须清**全部**旋钮。

★ 替身还同时模拟两种游标（`IndexPositioned` / `EntryPositioned`），断言两条路径都收敛；
`fakefs::reset()` 会重置该开关，所以每个用例都要重新施加被测模型（漏掉过一次，
第二半程其实又跑了一遍第一模型，而断言全绿）。

**文案与打包后果**：`STR_CLEAR_CACHE_WARNING_2` 从「所有阅读进度都会丢失!」改为
「划线、书签与阅读进度都会保留。」（EN 同步）。只改文案也会改
`I18N_CONTENT_SIGNATURE`（FNV 覆盖**所有语言**的完整串序列，含内嵌的 EN/ZH），
所以带此改动的固件**必须与配套 `i18n_pack.dat` 一起发布**，否则设备整包拒绝、
34 种打包语言回退英文。键数没变，因此不会触发「built for a different number of keys」。

**刷机判据（真机）**：`CMD:PRUNE <书的绝对路径>` 直接调用产品路径
（`clearBookCache()`），期望
`[ERR] CACHE: serial CMD:PRUNE ok=1 annotations 1->1 progress 1->1 meta 1->0 book 1->0`
——两个方向就是整条规则。

**数字（最终镜像，含批注导出）**：`readpico_pdf` SUCCESS，RAM **89,548 B (27.3%)**、Flash
**5,514,179 / 5,767,168 (95.6%)**、`firmware.bin` **5,519,440 B**（sha256
`089677f26834bd28d530dffa1da385bfad3c384209aa14ddb0664c883dfd8fa3`）；
`project_name=plugin-runtime`（共享 `libesp_app_format.a` 的元数据现象，**不是** vendor core）。
引擎按 appTag 规则随之重链并重新 staging：`pdfmod.bin` 1,863,304 B sha256
`b9d5f25cfe57a516a795b816a77546b3cfd10e5a375b20eed68703359001d0e7`，
appTag `8f084a72d4e910e76703a14d2e5f2a2b4b821394df3a78e3d5d6f51328ece8d7`；
`check_pdf_engine()` 与 `build_pdf_engine_manifest.py --check` 均通过；三件套 + `SHA256SUMS`
归档在 `artifacts/pdf-xip/verified-20261119-prune/`。
宿主：`test/book_cache_prune`（规则 55 + 执行 80 项，12 个变异全部变红）、
`test/quote_anchor`、`test/annotation_store` 全绿。

### 68.1 PDF 批注导出（同一轮，D1 的最后一处 EPUB 不对等）

`grep export src/activities/reader/PdfReaderActivity.cpp` 之前是**零命中**：EPUB 有
「导出批注」（写 `<cache>/annotations.txt` 并 toast 路径），PDF 完全没有 —— 读者的
高亮/页笔记进了 PDF 就出不来。新增共享实现
`src/activities/reader/AnnotationExport.{h,cpp}`：
`annotation_export::write(logModule, cachePath, title, list, outPath)` 负责日期戳、
`annotations::formatExport`、文件名与写入，返回 Written / NoBook / CannotOpen / ShortWrite；
EPUB 与 PDF 各自的 `exportAnnotations()` 只剩一行调用 + 提示，
镜像里 `annotations exported: %u bytes -> %s` 只出现**一份**（这就是没有分叉的证据）。
入口：PDF 工具栏 更多 → 「导出批注」（第 8 行）；没有新增 i18n 键（复用
`STR_EXPORT_ANNOTATIONS`），所以语言包不再受影响。
导出文件名与 68 主体的保留名单是**同一个常量**
（`book_cache::kAnnotationsExportFile`），并在宿主用字面量钉死
（`testOnDiskNamesArePinned`）：改这些名字会让已写在卡上的批注/书签/进度**静默变成孤儿**
并且重新变成可删项，所以它必须是一次带迁移的刻意改动，而不是顺手改名。

★ 有意保留的差异：EPUB 的导出按钮在 书签/批注 双 chip 面板的动作条上
（`ReaderToolbarUi` 那一格只能放 `bookmarkAction` **或** `annotationExportAction`），
PDF 的书签面板把书签与批注混在同一列表里、动作条要留给「添加书签」，
所以 PDF 的入口放在 更多。要做成完全一致的 chip 版式需要改面板布局，
**必须上屏核对**，不在无屏轮次里动。

★ **本树仍未刷机，且不能顺手刷**：设备现在的分区表是 app0/app1 **0x730000** +
spiffs `0xE70000`（dev/public 布局），本树是 app0/app1 `0x660000` + spiffs `0xCD0000`
（`read_flash 0x8000` 实测）。从本树刷机必然连带改表 = 移动设备数据分区，
和 PDF XIP 布局一样是**需要用户明确批准**的完整重装；而且本树 app_desc 版本串是
`backup/dev-pre-reconcile-202611`，直接刷等于给设备降级。所以 D1/D2 的上屏验收、
`CMD:PRUNE` 的真机判据、D3 的联网更新，全部挂在这同一个决定上。

## 69. §68 修复移植到 dev 树 + 引擎更新入口（2026-11-19，两树已构建、**均未刷机**）

### 69.1 清缓存保数据（§68）移植到 `repos/crossmux`

实测设备跑的是 **`cpyos-0.7.0`（project=cpyos，public 发布镜像）**，所以本工作树的镜像
不能往上刷（会同时降级 + 移位数据分区）。但 §68 的缺陷**在产品树里同样存在且是活跃代码**
（`lib/{Epub,Xtc,Cbz,Txt,Fb2}::clearCache()` 与 `ClearCacheActivity` 逐字相同），因此把修复
移植到 dev：新增 `lib/BookCache/**` + `test/book_cache_prune/**`，改写五个 `clearCache()`、
`BookCacheUtils`（FB2 生成 EPUB 缓存分支 + PDF 分支）、`ClearCacheActivity`、
`PdfReaderActivity` 的缓存重建立即改走 `pruneRegenerable()`，同步 EN/ZH 文案并重跑
`gen_i18n.py`（1859 键）。dev 侧新增串口判据 `CMD:PRUNE <书路径>`。

- dev `readpico` SUCCESS：RAM **89,112 B (27.2%)**、Flash **5,469,635 / 6,684,672 (81.8%)**、
  bin **5,474,896 B**；`project_name=plugin-runtime`（共享 `libesp_app_format.a`），
  `book_cache::pruneRegenerable` 两个重载都在 ELF 里，旧文案 `All reading progress will be lost`
  在镜像里计数为 **0**。
- 宿主套件在 dev 里**同样全绿**（135 项 + 12 变异），证明规则不依赖工作树的其它改动。
- ★ **移植判据**：`Storage.removeDir(cachePath…)` 在 dev 与本工作树逐字相同才搬；
  PDF 的 XIP 相关改动（引擎 UI、appTag 配对、`readpico_pdf`）**没有**搬，dev 里没有那套代码。
- ★★ **dev 的两处 PDF 补丁是"源码正确但未被编译"**（自查构建结果时抓到，差点当成已生效）：
  dev 的 `src/activities/reader/PdfReaderActivity.cpp` 整个文件包在
  `#if defined(CROSSPOINT_MUPDF)` 里，而 dev 的 `readpico` 镜像里
  `nm | grep -c PdfReaderActivity` = **0**（本工作树 `readpico_pdf` 是 **145**），
  对应的 `.o` 只有 1,344 B。两次 dev 构建 Flash 数字**逐字节相同**正是这个原因，
  不是巧合。⇒ **dev 侧真正生效的清缓存修复是五处 `clearCache()` +
  `BookCacheUtils` + `ClearCacheActivity`**；PDF 侧的两处（缓存重建改走 prune、
  空白段不再画成空行）只在 `readpico_pdf` 里生效，且 dev 也没有 MuPDF 环境可编。
  → 教训（§11.10 的又一次命中）：**改了源码不等于进了镜像**；数字没动的时候，
  第一反应应该是"这段代码被编译了吗"，而不是"改动大概被优化掉了"。

### 69.2 引擎被 app 升级孤立后，阅读器现在就地给出路（目标 3）

`appTag = sha256(firmware.elf)` 是刻意的绑定，所以**任何 app-only 更新都会让已装引擎变成
`Refusal::WrongApp`** —— 这是升级后的常态，不是异常。原先阅读器只显示一句
「引擎与本机固件不符」，**点一下就退出**，出路只有自己去 设置 → PDF 引擎 → 检查更新；
而注释里写的「name the row that fixes it」其实并没有实现。

现在按 EPUB 已有的同类先例（`EpubReaderActivity::handleLoadFailure()` 对无法验证借阅日期的
处理：就地给「同步时间」并在成功后重开书）改成：

- 卡片文案追加 `STR_TAP_TO_RETRY`，点按 → 以**子 Activity** 打开 `PdfEngineUpdateActivity`；
  返回后清 `engineProblem_`、重试 `loadBook()`，仍失败就带着**新理由**重新出卡片；Back 离开。
- 「哪些失败是下载能修的」抽成 `pdf_module::refusalIsDownloadable()`（纯 constexpr，
  `src/pdf/PdfModuleRuntime.h`）：`WrongApp/NoPartition/BadHeader` → 下载；
  `MapFailed/NoPsram` → **不**给下载（那是本次开机的内存状态，真正出路是断电重启，
  让用户拉 1.9 MB 反而更糟）。同时把卡片字节的 `Refusal+1` 编码收进
  `encodeRefusal()/decodeRefusal()`，消掉三处手写 ±1。
- 新宿主套件 `test/pdf_engine_remedy`（19 项 + 4 变异，全部要求 marker 落在指定位置）：
  去掉 `WrongApp` 会变红（升级后的设备无路可走），把 `NoPsram/MapFailed` 算成可下载也会变红，
  ±1 编码改错同样变红（否则卡片为前一个理由说话、并给出处方）。

工作树最终镜像：`readpico_pdf` SUCCESS，RAM 89,548 B (27.3%)、Flash **5,514,767 / 5,767,168**、
bin **5,520,032 B**（sha256 见 `artifacts/pdf-xip/verified-20261119-prune/SHA256SUMS`）；
引擎重链并重新 staging，`pdfmod.bin` sha256 `ea36fd3d…35e47`、
appTag `1b11dc1b5c2de64eb59d2b051fff2c42efd10e495ed1410c68aba93a57b45176`，
`check_pdf_engine()` 通过。

★ **仍未上机**：设备是 `cpyos-0.7.0` 发布镜像，刷 dev 或本树镜像都需要用户点头
（app-only 刷机虽然不动分区表，但会把发布版换成开发树 WIP 并使语言包内容签名不符 ⇒
34 种打包语言回退英文）。所以 §68/§69 的真机判据（`CMD:PRUNE`、清缓存后批注仍在、
升级后就地更新引擎）目前只有宿主证据。

## 70. 隐形空白段不再画成空行（目标 2 的第二症状，2026-11-19）

`多段连续空行` 与 `非预期换行` 是**两个**成因：前者不是行被硬折，而是 MuPDF 把
**只含不可见字符的块**当成了正文段落。字节判空（`para.empty()`）看不见它们，
于是每个这样的块都变成一行空白 + 一个段间距，连着几块就是用户报的"多段连续空行"。
OCR 后的中文书里最常见的是全角空格 U+3000（缩进残留）、NBSP、以及水印用的 ZWSP。

- 新增共享判据 `lib/Utf8/Utf8.h` 的 `utf8IsBlankCodepoint()` / `utf8IsBlankText()`：
  覆盖 ASCII 空白与控制符、U+00A0/U+00AD、U+2000–U+200F、U+202F/U+205F/U+2060/U+FEFF、
  U+3000/U+3164；**畸形字节算内容**，坏块不会被静默丢掉。
- 用在两处，共用同一份定义所以不会漂移：`pdf_merge::merge()` 判定空行（一段空白折叠成
  **一个**段落分隔，而不是留一个空条目），以及 reflow 排版循环跳过空白段
  （`智能合并断行` 关掉时也跳过 —— 用户看到该症状时正是在关闭状态下）。
- 宿主覆盖：`test/pdf_line_merge` 新增 `testInvisibleFillCountsAsBlank`
  （U+3000 / NBSP / ZWSP / 混合 / 含一个真字 / 畸形字节 + 连续空白塌缩成一个分隔），
  并加了一条变异 —— 把 `utf8IsBlankText(para)` 换回 `para.empty()` **必须变红**，
  否则这个改进可以被无声改回去。
- 工作树 `readpico_pdf`：Flash 5,514,767 → **5,514,955**（+188 B），RAM 89,548 B 不变，
  bin 5,520,224 B；引擎重新配对（appTag `00b6f8034c9a4c6b3d6218eec5437385c53cffda9abba6013649cc7d9ef1cbe1`），
  `check_pdf_engine` 通过，归档同步到 `artifacts/pdf-xip/verified-20261119-prune/`。
- dev 侧同样搬入 `Utf8` 判据与 reflow 跳过，但见 §69：**dev 的 PDF 文件根本没被编译**，
  该修复在 dev 的 `readpico` 镜像里不可见。

## 71. 重复引文锚到读者真正选中的那一句（目标 1，2026-11-19）

D1 审计里最后一个**静默**错位：PDF 批注存的是引文 + 当时的行号，而重锚定时只用
`findWholeWord` 取**第一个**整词匹配。对白、副歌、「他笑了」这类短句在页内出现两次以上极常见，
于是读者标记的是第二处、下划线却画到第一处 —— 这正是当初存引文要避免的错误换了个形式回来，
而且它不会报错、不会掉线，只是画错地方（比缺字更难发现）。

- `QuoteAnchor.h` 新增 `nextWholeWord()` 与 `bestOccurrence()`：同一趟匹配里按
  **与记录行号的距离**排序，距离相同取更早的一处（稳定，且单匹配情形行为不变）；
  没有提示（`-1`）就是原来的第一个匹配。两趟顺序律保持不变 ——
  精确趟只要找到就不看宽松趟，提示只在同一趟内部排序。
- `findSpan/findLineRange/spanForLine` 都接 `hintLine`（默认 -1，调用点不必全改）；
  PDF 的 `annotationSpanOnLine()` 传 `a.startOffset`，但**只有它落在当前行数范围内才用**：
  旧记录/坏记录里的数字不能拿来猜，越界就退回“第一个匹配”。
- 宿主：`test/quote_anchor` 涨到 **66 项 / 10 变异**（新增“丢掉排序”“排序反了”两条，
  另把原有两条变异补丁改成匹配新的 `bestOccurrence(...)` 调用点 —— 补丁没落在指定位置时
  脚本会直接判失败，而不是绿着跑完）。
- ★ **写测试时自己踩的坑，值得记**：把 `CHECK(startByte==0 && endByte==9)` 写在**下一次**
  `spanForLine()` 调用之后，读到的是 -1/-1 —— 因为该函数入口处会清空输出（这是有意的契约，
  防止调用方拿旧列号去画新行）。断言必须在调用之后**立刻**读，这条契约本身现在也被钉住了。
- 构建：`readpico_pdf` RAM 89,548 B (27.3%)、Flash **5,515,051 / 5,767,168**、
  bin **5,520,320 B**；引擎重新配对（appTag `a5471786bb0876946396f73d58c719c1d8c737bfcea59918b80bf516014a6822`），
  `check_pdf_engine` 通过，`artifacts/pdf-xip/verified-20261119-prune/` 三件套 + `SHA256SUMS` 已更新。
- 该修复只在 `readpico_pdf` 里有意义（dev 树既没有 `QuoteAnchor.h` 也不编译 PDF），**未移植 dev**。

## 72. 长按手势本身才是第二份实现（目标 1 的真正收尾，2026-11-19，本树已构建 / 引擎已重新配对 / **未刷机**）

§71 之后我回头核对「选区拖拽 + 查词与 EPUB 一致」这句结论，做的是**逐行 diff 两个
reader 的 `handleSelectionTouch()`**，而不是再读一遍我自己写的注释（那两份注释都写着
"matching the EPUB reader"，而其中一条正是不成立的）。差异不是风格，是缺陷：

| 分支 | EPUB | PDF（修复前） |
|---|---|---|
| 某一帧没有触摸采样 | 短于 `kHoldGapMs`(150 ms) 视为丢帧，继续等 | **立刻取消这次长按** |
| 面板完全不回报静止手指 | 用**最后已知点**触发长按 | 永不触发 |

Read Pico 的触摸面板这两件事都会发生 —— EPUB 那两个分支当初就是因为真机上长按静默失效
才写进去的。于是同一个手势在 EPUB 里能开选区、在 PDF 里什么都不做，而且**任何地方都没有
报错**：手指只是从没被看成"按住"。四个数字（650 / 64 / 320 / 350）也各自存在两份。

**改法**：新增纯逻辑 `src/activities/reader/SelectionHold.h`（`selection_hold::Tracker`
+ `Contact`/`Verdict` + 五个常量 + `repaintDue()`），把 EPUB 那套判定（含两个丢帧分支）
原样搬进去，两个 reader 都只调它。这就是 §「Selection parity」那节一直声称的"共享"在
**手势**维度的补全 —— `SelectionGeometry.h` 共享的是算术，这个共享的是时序。

- 唯一保留的、有意的差异：EPUB 另用 `dragLastX/dragLastY` 做拖拽重绘去重（原来它借用的是
  长按状态的 `pressLastX/Y`，两个问题共用一份数据）。"手指动了没有"≠"这算不算长按"，
  所以不共用。
- PDF 侧顺带补齐 `selection: hold fired / press ended by release / press cancelled (travel)`
  三条 DBG（没手指时只能靠串口看这个手势），并在长按触发时清掉 `selectionDragHandle_`
  （纯卫生：拖拽路径只在 dragging 时读它）。
- 两处返回语义统一成"触发即消费该帧"：接触已被 `suppressScreenTouch()` 掐掉，再往下路由
  没有任何意义（PDF 一直这么做，EPUB 过去返回 `selectionActive`）。
- 主机回归 `test/selection_hold/run_selection_hold_test.sh`：**31 项 / 7 个变异全部变红**。
  变异 1 就是把旧的 PDF 规则装回去（一帧无采样即取消）；变异 4 把容差圆改成方框 ——
  能区分这两者的用例是 `(50, 50)`：在 64 px 方框内、在 64 px 圆外。这个用例是第一次跑
  变异时**没变红**才补的（我原先写的斜例 `(44,44)` 在两种规则下都一样，等于白测）。
- 全套相关套件复跑：`selection_hold / selection_geometry / quote_anchor / pdf_line_merge /
  book_cache_prune / pdf_engine_remedy / annotation_store` **7 套全绿**。

**构建 / 配对**：`readpico_pdf` `[SUCCESS]`（独立缓存 `/tmp/cpyos_pr_hold_1795120762`）：
RAM **89,548 B (27.3%)**、Flash **5,515,183 / 5,767,168 (95.6%)**、bin **5,520,448 B**
（相对 §71：Flash +132 B）。`esp_app_desc` = `project=backup/dev-pre-reconcile-202611`、
`version=plugin-runtime` —— 共享 `libesp_app_format.a` 由别的树最后生成（§23.6g 的元数据
现象），**不是** §6 的 vendor core（那个是 `arduino-lib-builder`，且 RAM 会虚高 ~15 KB）。
镜像里 `selection: hold fired` / `selection: press cancelled (travel)` 各命中 1 次，
证明两个 reader 都真的链上了（§11.10）。
ELF 变了 ⇒ 引擎必须重配：`build_pdf_module.py` → `pdfmod` 1,863,304 B（槽 0x1E0000，
余 102,776 B），appTag **`58fb53dc93b604d3f3b727972824ffe073e381b49f67f70ccd6c8e1beb85e669`**
== ELF SHA-256 == `site/pdf-engine/` 清单第 4 字段；生产门禁 `check_pdf_engine()`
对**已落位的这一对**报 `1 asset(s) verified … and paired with firmware.bin`，
`test_pdf_engine_site_gate` 17/17。三件套归档 `artifacts/pdf-xip/verified-20261119-holdtracker/`
（`firmware.bin` sha256 `dece53a1…686b`）。**未刷机**：设备仍跑已发布的 `cpyos-0.7.0`，
`site/pdf-engine/` 的改动也没推（推 = 线上可下载的引擎，需你点头）。

**同一轮里我否掉/改掉的两处自己写错的结论**（`docs/engineering/pdf-xip.md`）：
1. 我曾写「基于几何的分段被引擎 **ABI** 挡住（`extract_text` 不传行框）」。看过头文件：
   `fz_stext_line` 本身就带 `wmode/dir/bbox`（`structured-text.h:386-393`），
   而 `extractText()` 本来就在模块内逐行走这些结构 —— 几何版合段是**模块侧改动**，
   不需要 `pdfmod_api` 新入口也不需要 `abi` 递增。真正的代价是：改引擎就要重配对重刷，
   而合段质量只能靠纸面看（本环境看不到）。
2. 我曾把 `FZ_STEXT_PARAGRAPH_BREAK` 当作"MuPDF 自己会分组"的证据。选项原文是
   *"we will **break** blocks of text at what appear to be paragraph boundaries…
   works best on a segmented page"* —— 它**拆**块，不**并**硬换行；`SEGMENT` 也只是分区域。
   两者都治不了这个症状（而且 `PdfDocument.cpp:790/820` 现在传的是 `nullptr` 参数，
   根本没启用任何 stext 选项）。calibre 的 0.4 默认值这次是按手册原文重新核对过的
   （"The default is 0.4, just below the median line length"）。

**当时判为"有意不做"的按键扩展选区，下一轮做了**：见 §73。那条判断的错处在
"本环境无法验收"——动作本身是纯几何，可以宿主测；不可验收的只是按键手感，而
`CMD:PDFSELACTION 100..103` 已经把范围增长变成串口可读的证据。


## 73. 选区还能用按键加宽 + 动作条吞掉 Back（目标 1 补齐，2026-11-19，本树已构建 / 引擎已重新配对 / **未刷机**）

§72 之后继续读两边**每一个按键分支**（而不是再读注释），发现"共享手势"仍不是全部：
EPUB 的选区模型有三个状态，PDF 只实现了两个半。

| 状态 | EPUB | PDF（修前） |
|---|---|---|
| 动作条弹起 + Back | 结束选区 | **被吞**：只能用胶囊或点空白离开，纯按键用户出不去 |
| 查词返回后 | 收条、选区留着 | 条不收，"可加宽"状态根本不存在 |
| 条收起 + 选区还在 | 左右换词、上下换行并**记住列** | 任意键落到 `clearSelection()`（旧代码每帧都清） |

**做法**：把移动本身抽成共享纯函数 —— `selection_geom::indexOf()` /
`selection_geom::stepWord(words, from, KeyStep, anchorX)`。它们必须是**模板**：
两个 reader 各留自己的词矩形（EPUB `AnnoWordRect` 带 text/paragraph/gapBefore，
PDF `ReflowWord` 带字节 offset），把辅助函数钉死在 `WordRect` 上就等于再抄一份规则 ——
第一次编译失败（`cannot convert ReflowWord to WordRect`）正是这条约束在替我把关，
于是 `widenSelectionTo()` 改成只收 `line/word/centerX` 三个字段。
`widenSelectionTo()` 逐行对齐 EPUB 的 `extendSelectionTo()`（锚端不动、锚点搬到另一头、
记住列），并补上**拖拽路径也维护这对锚点** —— 否则"先拖后按"会从上次的旧列宽起。

顺带修掉一个 EPUB 侧的真隐患：`indexOf` 在页面重排后找不到聚焦词时返回 -1；
EPUB 原来那段内联循环此时会让 `focus = 0`，于是**按一下右键就把选区拽到整页第一个词**。
现在一律"不动"。

**验证**
- 主机：`test/selection_geometry` 现在 **75 项 / 5 个变异全部变红**，新增三个变异各造一种
  会静默出错的写法（缺词回落到 index 0、竖向忘记列、末尾右移绕回开头）；宽结构体
  `Wide{...text}` 也走同一组断言，证明模板没被某一边"测不到"。
  `test/selection_hold` 31 项仍全绿。
- 免手指入口：**`CMD:PDFSELACTION 100..103`**（left/right/up/down）走生产路径调
  `indexOf`+`stepWord`+`widenSelectionTo`，并打
  `sel widen: step=N focus=I next=J range=[l:w..l:w] words=K`；`next=-1` 就是"页边/聚焦词已失效"
  的可见证据，随后 `selection: widen to line L word W` 证明范围真的长了。
  原有的 0..chipCount 语义不变（条未收起时才接受胶囊码）。
- 构建：`readpico_pdf` `[SUCCESS]`，RAM **89,548 B (27.3%)** 不变、Flash **5,516,107 / 5,767,168**
  （+924 B）、bin **5,521,376 B**；我改的四个文件 **0 warning**。
  中途一次 `[FAILED]` 是模板/签名问题（见上），一次 `[FAILED]` 是我把注释拼接成了
  裸文本行 `twice.`（`'twice' does not name a type`）—— 都是构建器抓到而不是我看出来的，
  所以**改完就编**这条纪律在本树仍然有效。
- 引擎重配对（ELF 变了）：appTag **`ae47d048a4509ed95ebb115db7080f5bf6ed74f3f32c5b3918363b2b4f0c8591`**
  == ELF SHA-256 == 清单第 4 字段；`check_pdf_engine()` 对落位的一对报 OK。
  归档 `artifacts/pdf-xip/verified-20261119-widen/`（firmware.bin `1a21b108…168f`）。
- **未刷机**；`site/pdf-engine/` 的新配对也没推（推送 = 线上可下载引擎，等你决定）。
- `exp/pdf_verify_matrix.py` 随之扩到 **37 条断言**（新增 2e 键宽化一节），并加了
  `--sweep N`：逐页打 `N blocks -> M paragraphs (比例)`。这条把 D2 从"要眼睛看照片"
  变成可量化 —— `blocks` 正是关掉开关时的段落数，所以比例≈1.0 的页本来就规整，
  ≈0.1 的页就是"一整页一行一段"。断言只依赖 INFO 级 `sel widen` 行（不依赖 DBG），
  并且用"再按一次左键回读 range"来证明下键确实移动了一行。
  核对过固件的日志条件：`pdfSmartLineMerge` 开时**无条件**打这行（包括 `N -> N`），
  所以"这页没有 merge 行"只可能是位图页/翻到书末，而不是"没变化"。

**仍缺的 parity 项（必须看屏，不是遗漏）**：PDF 页上的段评/批注气泡标记
（EPUB 有 `drawCommentBubbles` 一族），以及"按键加宽"的上屏观感（高亮范围是否随
每一下按键正确增长）。这两项在 `CMD:PDFSELACTION` + `CMD:SCREENSHOT` 下可以半自动核对，
但仍需要你眼睛判断。


## 74. ★ 智能合并把目录页吃成一段（默认开启的功能自己造的 bug，2026-11-19，本树已构建 / 引擎已重配对 / **未刷机**）

§73 之后我拿真实形状的输入去**打**这条规则（而不是再读它的注释），结果当场翻车：

```
TOC:   6 行目录 -> 1 段   |第一章  废土地铁站 .................... 1 第二章  午夜便…
VERSE: 4 行诗   -> 1 段   |床前明月光疑是地上霜举头望明月低头思故乡
```

机制很干净：中位数相对规则在"整页行等长"的页面上**失效方向相反** —— 中位数就等于行长，
于是没有一行看起来"短"，全部看起来像硬换行的正文。而 `pdfSmartLineMerge` **默认是开的**，
所以这是那个功能在反方向上制造同一个"非预期"症状。原来文档里还写着
"绝对下限 `kAbsoluteShortCp = 3` 会照顾目录页和诗页" —— 那句是没测就写的，
真实目录行有 15–25 个码位，下限根本不会触发（已在文档里点名更正）。

**加的三条纯文本护栏**（各自钉住一条"被硬换行的句子不会做"的事）：

| 护栏 | 信号 | 为什么正文不可能产生它 |
|---|---|---|
| `hasLeaderRun` | ≥3 个连续 `.`/`·`，或 2 个 `…` | 点线是为了把标题连到页码，正文不吐填充点 |
| `endsWithDigit` | 行末码位是数字（半/全角） | 换行若切进 `1234` 只会留下碎块，不会刚好停在完整数字后 |
| `startsEnumerated` | `第X章/节/回/卷/篇/部`、`12.`/`3、`/`4)`、项目符 | 条目会自报身份，散文不会 |

`measurePage()` 顺带统计 `entryRows`，`pageIsAnEntryList()` 在**过半行**像条目时整页放弃合并
（至少 3 行才允许判定）。阈值方向是有意的不对称：把本可合并的散文留着 = 回到"选项关"的已知状态；
把目录粘起来 = 凭空造文本。逐行上，条目行**既不被并进、也不并走下一行** —— 后一半必需：
没有点线的目录（只有 `第二章 …`）在只有前一半时是 3 -> 2（成对粘住），现在 3 -> 3。
`dropBlanks` 与其余规则在表格页照常生效（折叠隐形填充不是分段判断）。

**仍会合并的（写清原因的边界，不是漏）**：无点线、无编号、无标记的诗行 / 表格列。
等长且无标点的行在**纯文本**里与"CJK 硬换行满行"不可区分（中文可在任意字断行，
满行本就等长）。这正是模块侧几何规则（`fz_stext_line.bbox`）该解决的唯一场景，
`testLeaderRowStopsOnlyItsOwnMerge` 现在**断言它确实合并了**，把这个边界挂在墙上而不是藏起来。

**两条关于测试工装自身的教训（都真实发生，值得单独记）**
1. **假绿：新加的 6 个测试函数调用被插到 `main()` 的 `return` 之后**，于是从未执行。
   症状就是"变异没被检出" —— 我先怀疑规则弱，实际是测试没跑。修好后 `99 checks`
   （原先自称 68）并且两条新断言立刻变红，暴露**我自己对期望值写错**两处：
   点线页其余三行会合并（→2），无编号的枚举行会被后一行并进来（→需要 forward 护栏）。
   → 规矩：**新测试必须先看到它在旧代码上变红**，否则"通过"什么都不证明。
2. **变异工装把源码正本改了**：一条 `perl -0pi -e 's/.../...'` 的**文件参数被拼丢**，
   `perl -0pi` 就把后面那些 shell 词当文件，其中包含 `$REPO_ROOT/src/pdf/PdfLineMerge.h`
   —— 正本里因此留下了 `/* ROW-GUARD */`。已还原并用
   `grep -rn 'TOC-GUARD\|ROW-GUARD\|ENUM-GUARD\|BLANKREG\|XM-\|XX-' src lib`
   证明只剩字体二进制里的巧合字节。三个 runner 现在都在开头记 sha256、
   结尾比对后才准打 PASS（**变异工装永远不许有能力碰到正本**）。

**验证 / 数字**
- `test/pdf_line_merge` **99 项 / 10 个变异全红**（新增 4 个：整页表格护栏、条目行被并走、
  枚举行起段、枚举行被并走）；`selection_geometry` 75/5、`selection_hold` 31/7、
  `quote_anchor` 10、`book_cache_prune` 12 —— **五套共 44 个变异全部被检出**。
- `readpico_pdf` `[SUCCESS]`：RAM **89,548 B (27.3%)**、Flash **5,516,847 / 5,767,168 (95.7%)**、
  bin **5,522,112 B**（相对 §73 +740 B：三条谓词 + 每页一次统计，静态 RAM 0）。
  改动文件 0 warning。
- 引擎重配对：appTag **`fee322c6c13cf633d6b3e864b12b529e8c74ab9a740411df30b4b460bafde0fb`**
  == ELF SHA == 清单；`check_pdf_engine()` 对落位一对报 OK。
  归档 `artifacts/pdf-xip/verified-20261119-tocguards/`（firmware `1012d530…7369`）。
- 刷机后 D2 的量化入口：`python3 exp/pdf_verify_matrix.py --sweep 20`（逐页
  `blocks -> paragraphs (比例)`）。目录页现在应显示比例 ≈1.0（不动），OCR 正文页 <1（合并）。
- **仍未刷机、未推送** `site/pdf-engine/`。


## 75. 用真实 PDF 抽取文本打自己的规则（D2 证据升级，2026-11-19，本树已构建 / 引擎已重配对 / **未刷机**）

§74 的目录缺陷是用我手写的字符串发现并修好的 —— 那只能覆盖我想得到的形状。这一轮换成
**树内真实 PDF 的抽取文本**（`thirdparty/lcms2/doc/LittleCMS2.16 API.pdf`，177 页；
第 2 页是真目录、第 20 页是正文），把固件用的**同一条 C++ 规则**编成命令行小驱动器跑：

| 真实页 | 形状 | 护栏移除 | 护栏在位 |
|---|---|---|---|
| 目录 page 2 | 34 行 | **34 → 2**（整页塌成两段） | **34 → 34** |
| 正文 page 20 | 24 行 | 24 → 14 | 24 → 15 |
| 正文 page 20 | 10 块 | 10 → 5 | 10 → 6 |

三张形状已作为 `kRealTocRows` / `kRealProseLines` / 局部 blocks 数组**入仓**，并有
`test/pdf_line_merge/make_real_fixture.py` 可重生成（实测逐字节可复现）。套件因此从 99 涨到
**140 项 / 12 个变异全红**（新加两条：单独关掉 `hasLeaderRun`、单独关掉 `endsWithDigit`，
把两条护栏各自钉住 —— 之前只有"整条规则一起拆"的变异，两条冗余护栏互相打掩护）。

**真实文本立刻抓到两条我自己的错：**
1. **`*` 被当成项目符号是错的。** 加完护栏后正文块从旧 5 段变成 8 段，追下去是
   `*None*` 这类行首 `*` —— 真实文本里行首星号绝大多数是强调/占位，不是列表项，
   一个字符就吃掉 3 次合法合并。项目符集合因此收窄为 `• ‧ · ● ○ ▪ – —` 加上"减号后必须跟空格"
   （裸 `-` 更像断词碎片），正文块回到 6 段。剩下的那 1 处拒绝是 `2.6  void …`
   编号标题不并入下一段 —— 那是规则在做事，不是付代价。
2. **我在测试注释和文档里写了"用 MuPDF 1.26.3 抽取，与 pdfmod 同版本"。** 假的：
   本机是 PyMuPDF 1.28.0 / MuPDF 1.29.0，模块建的是 1.26.3。两处都已改写为明说版本差异，
   并说清这份夹具是"真实文本形状"的代理，不是设备 `extractText()` 的字节级输出
   （设备侧 `extractText()` 会把同一块内的行在模块内先并起来，所以逐行数组是 OCR 最坏情形）；
   设备侧的度量入口是 `exp/pdf_verify_matrix.py --sweep N`。生成脚本会打印它用的版本。
   → 教训（本项目第 N 次）：**版本号/来源这类具体断言必须当场核对**，否则它会以
     "看起来更权威的措辞"活下来并被下一个人引用。

**构建 / 数字**：`readpico_pdf` `[SUCCESS]`，RAM **89,548 B (27.3%)**、Flash
**5,516,907 / 5,767,168 (95.7%)**、bin **5,522,176 B**；引擎 appTag
**`ccf77dc4fd7d3eb2f4b9e3b85da4762fe4faa926e26aba151a28a4032abd34fe`** == ELF SHA，
`check_pdf_engine()` 对落位一对报 OK；归档 `artifacts/pdf-xip/verified-20261119-realtextguards/`。
此后只动过测试与文档，所以归档镜像仍等于当前源码构建。
**未刷机、未推送。**


## 76. ★ 反方向的缺陷：MuPDF 把两段并成一个 block，旧提取器无条件粘连（D2 的另一半，2026-11-19，模块已重建 / 已重配对 / **未刷机**）

§74/§75 都在修"行被切得太碎"。这轮去查**相反方向**，结果发现了一个 App 侧规则
**永远救不回来**的缺陷：`pdf_merge` 只能合并它看得见的行，而 MuPDF 会把等距硬换行的
中文行**并成一个 block**，模块侧 `PdfDocument::extractText()` 过去对一个 block 内的行
**无条件粘连**（注释里我自己写过 "they carry no judgement" —— 那是事实，也是问题）。

实测（`test/pdf_line_join/make_cjk_block_probe.py`，本机 PyMuPDF 1.28.0 / MuPDF 1.29.0）：
两段中文、各 16 字硬换行、统一 16 pt 行距、无空行无缩进 ——
**MuPDF 返回 1 个 block / 6 行**，于是旧代码输出一段
`…然后再逐步深入更复杂的技巧与结构。第二章…`，换行符在模块里就已经没了。

**改法**：新增纯函数 `src/pdf/PdfLineJoin.h`（`pdf_join::between`），用 MuPDF 自己的
`fz_stext_line.bbox` 逐对行判定：

| 信号 | 阈值 | 含义 |
|---|---|---|
| 右端缺口 | ≥ 该 block 列宽的 25% | 这一行是本段最后一行 |
| 竖直间隙 | ≥ 该 block 平均行高的 3 倍 | 两端顶满的**对齐文本**只能靠间隙判断 |
| 退化输入 | 盒子不可用 / 列宽 ≤1pt / 平均行高 ≤0.5pt | **粘连**（即旧行为） |

方向性纪律和别处一致：**只拆自己有把握的合并**，没把握就照旧粘 —— 多一个分段看起来就是
"这页原本的样子"，少一个分段是把两句话静默焊成一句。探针页上规则给出 **2 段**
（在"比 222pt 列宽短 144pt"的那一行切开）。

**顺带确认的两件事**
- 影响 reflow 行号 ⇒ 批注仍能对上：批注存的是行号 + 引文，`quote_anchor` 会重锚，
  行号越界时 hint 夹到 -1（§71 的同一机制，也正是它覆盖 `pdfSmartLineMerge` 切换的机制）。
- **模块侧改动不动 App ELF**：`PdfDocument.cpp` 不编进 `readpico_pdf`（App 用
  `PdfDocumentXip`），重建 App 后 `firmware.bin` sha256 与 §75 **逐字节相同**
  （`72dc12ed…52d7`），所以 appTag 仍是 `ccf77dc4…34fe`；只需重出 `pdfmod.bin`
  （`20f1d00b…94b5`）与清单，`check_pdf_engine()` 对这一对报 OK。
  归档 `artifacts/pdf-xip/verified-20261119-joinrule/`。
  → 记下这条，因为它是"每次改完都得重配对"的**反例**：判据永远是 ELF 的 sha，不是"我改了代码"。

**验证**：`test/pdf_line_join` **15 项 / 6 个变异全红**（每个变异拆掉一条保守决定或把
短缺口量到错的边上），另加"正本 header 的 sha256 未变"这道闸（§74 那次真事故）。
probe 脚本自己断言单 block 情形必须恢复成 2 段，所以前提若随 MuPDF 版本改变会直接报错，
而不是留下一个没人再核对的数字。
**仍未刷机**（模块行为只能上屏判断）。

## 77. 模块切分规则的第一版过度切分：加"这是文本栏吗"闸门（2026-11-20，已重建模块，未刷机）

§76 那条模块侧几何规则**第一版是错的**，我按真书页量出来才发现：短行 = 段尾这件事
对代码清单同样成立。这一节记的就是把它改对的过程，以及两处"数字看起来合理但其实没人再能核对"
的具体形态。

**改对后的规则**（`src/pdf/PdfLineJoin.h`）：

| 判据 | 阈值 | 抓什么 |
|---|---|---|
| 行尾比本 block 最宽行短 ≥ 列宽 25% | `kRaggedPercentOfColumn` | 中文这种没有空格可断的硬换行 |
| 与下一行的垂直空白 ≥ 平均行高 3 倍 | `kGapMultiple` | 两端对齐的拉丁正文（每行都到边，第一条判据看不见） |
| 该行没有任何有墨字符 | 空白行 | PDF 自己的分段符；它同时也是"极短缺口"的假信号源 |

★ **空白行既是分段符也是最大的假缺口**：旧实现把它当文字（往段落里塞一个空格），
第一版几何规则把它当"短到极点的行"。现在它**不产字符、只产分段**。

**闸门（本轮真正的修复）**：短行判据只在"这个 block 像一栏正文"时启用 —— 至少 60% 的行
到达它自己的右边缘（`kMinFullLinePercent`，容差 `kFullTolerancePercent`=5%）。
真书 4 页同一份测量的两个数字：

| 规则 | 结果 |
|---|---|
| 无闸门（§76 那版） | 62 个正文 block → **90 段（28 处切分）** |
| 有闸门（现在这版） | 62 → **69 段（7 处切分）** |

7 处全部是 block 内部的空白行（`'make check'` 之后接正文、原型之后接说明、`Returns:` 之前），
逐个打印上下文确认；28 处里多出来的 21 处是清单/缩进块的逐级台阶。

**两个数字都不是 Python 复述规则得到的**：`test/pdf_line_join/PdfLineJoinProbe.cpp`
包含正本 header 并调用模块用的同一个 `paragraphStarts()`，
`join_real_pages.py` 只负责喂几何、读回行索引；"无闸门"那一档是把 header 复制一份、
sed 掉闸门后**重建同一个探针**测的（`PDF_JOIN_PROBE=<path>` 可跳过重建）。
→ 必须这样做的直接原因：`make_cjk_block_probe.py` 原先自带一份 `between()` 的 Python 镜像
（注释写着"keep in step with the header"），闸门一加它就地失效，**却仍然打印出像样的数字**。
现已删掉镜像，改为驱动同一个 C++ 实现。这是本项目第三次被"第二份实现"咬到（前两次：
两个阅读器各写一遍按住手势、两套脱敏规则）。

**顺带删掉一个假护栏**：`kMinColumnLines`（"两行的 block 说不出栏的形状"）写得很合理，
但**没有任何输入能走到它**：两行里有一行不到边 → 比例已经拒绝；两行都到边 → 短行判据本来就
找不到缺口。变异测试第一次报"mutation not detected"就是它——那不是测试太弱，是代码里有一条
不存在的防线。删。同一次还把我写重复的宽度检查从三处收敛到两处（`measureBlock` 计数处 +
`between` 决策处）。

**已知漏切留成测试，不写进"以后再说"**：两段各只有两行的正文被 MuPDF 焊成一个 block 时，
full 比例只有 50% < 60%，闸门拒绝 → 仍然粘连（`testShortFusedParagraphsAreTheKnownMiss`
把 4 个数字钉住）。放宽闸门可以救它，代价是上面那 21 处假切分；两害相权选漏切不误切，
并且这条取舍写在测试名里而不是只写在注释里。

**基线口径修正**（否则数字自相矛盾）：段落基线**不是**"一个 block 一段"——整块都是空白字的
block 在提取器里根本不产出段落（`para` 为空就不 push）。用错口径时同一页的
"+splits" 与它下面打印的切分条数不一致（+4 vs 6），我因此才发现自己在拿一个不可核对的数字
写文档。现在的口径是"含墨 block 数"，并在脚本注释里写清为什么。

**验证与产物**
- `test/pdf_line_join`：**45 项 / 8 个变异全部检出**（阈值归零、闸门摘掉、full 容差放到
  100%、间隙倍数降到 1、空白行当文字、空白行不分段、退化盒子可用、hairline 闸门摘掉——
  最后这个必须同时摘掉 `measureBlock` 与 `between` 两处才会变红，说明它们确实是一条防线的两半）。
- `pdf_line_merge` 140 项 / 12 变异、`selection_geometry`、`selection_hold`、`quote_anchor`、
  `book_cache_prune` 全绿；`git diff --check` 干净。
- 模块重建：`build/pdfmod.bin` **1,863,304 B**，sha256 `8aced963e77ade9021dba0e2031388523be3cea6e5c4f89fb2a0352cd2b1b66e`
  （code 1,133,248 = +876 B）；App 侧 `firmware.elf` sha256 未变 ⇒
  **appTag 仍是 `ccf77dc4…34fe`**，`firmware.bin` 仍 `72dc12ed…52d7`，清单
  `build/pdf-engine-manifest.txt` 已重出并核对（size/sha/appTag 三项同源）。
  归档 `artifacts/pdf-xip/verified-20261120-joinrefined/`（含 `SHA256SUMS`）。
- ★ **仍未刷机**：这条规则的效果只能上屏判断。设备侧复测入口是
  `exp/pdf_verify_matrix.py --sweep N`（逐页 block→段落数）与 `join_real_pages.py`（真书几何 +
  正本规则）。刷机需要用户点头（§38：设备现在跑已发布的 cpyos-0.7.0）。

**补充（同日）：中文侧的地面真值普查**（`test/pdf_line_join/make_cjk_corpus.py`，已接进
`run_pdf_line_join_test.sh`，缺 PyMuPDF 时明确 SKIP 而不是假过）

闸门与空白行规则此前只在**拉丁**真书上量过。这一版用 MuPDF 真排 7 种中文形状，
段数是我自己写死的**期望值**，因此"多切"和"漏切"都会变成退出码而不是又一个看着合理的数字：

| 形状（硬换行中文） | 行数 | 到边行 | 规则 | 真值 |
|---|---|---|---|---|
| 两段各 3 行 | 6 | 4 | **2** | 2 |
| 两段各 4 行 | 8 | 6 | **2** | 2 |
| 两段之间有空白行 | 5 | 2 | **2** | 2 |
| 清单（每行宽度都不同） | 7 | 1 | **1** | 1 |
| 两段各 2 行 | 4 | 2 | 1 | *1（已知漏切）* |
| 两段 3 行两端对齐、无空白 | 6 | 6 | 1 | *1（几何盲区）* |
| 两段 4 行两端对齐、无空白 | 8 | 8 | 1 | *1（几何盲区）* |

★ **这份普查自己也翻过一次车**：第一版把每行都填满到栏宽，于是"短行=段尾"这条中文主信号
根本不存在，`wrapped3/wrapped4` 双双报 FAIL。真实排版的段落最后一行是**半行**，
生成器必须写出这个事实（`tail`），否则测的是夹具的形状而不是书的形状。
最后一行的宽度分布，正是这条规则能成立的前提，不是细节。

★ 后三行是**能力边界**，写在这里而不是 TODO 里：两行×两段的合并 full 只有 50%，低于 60% 闸门
→ 粘连；而每行都恰好到边的两端对齐中文**没有任何几何信号**（短行看不见、又没有空白行可退），
只有段距或词/字频统计才能救，而那超出"逐页 extract_text"的接口能力。
要救它得先做整本一遍的统计，属下一阶段决策，不当作本轮已解决。

## 78. 一个开关管两侧：智能合并断行进入模块（ABI 3），并抓到"必须一致"的假约束（2026-11-20，已重建配对，未刷机）

§77 的收尾遗留是语义问题：`智能合并断行` 只管**应用侧合并**，模块侧拆分是无条件的。
用户要的是"PDF 阅读器特有的排版选项"，那就得一个开关同时管两个方向。

**做法**：`pdf_join::paragraphStarts(lines, enabled)`（纯函数，先测再传）→
`PdfDocument::setParagraphSplit(bool)` → 模块 ops **末尾追加** `set_paragraph_split`，
`kPdfModuleAbiVersion` 2→3。调用点：`loadBook()` 在 `load()` 前设置，
`load()` 每次打开后重发（密码重试会新建引擎侧文档），菜单第 6 行切换时推给已打开的文档。
关掉时模块行为逐字回到本功能之前（一段一 block）；**空白行仍不当字符输出**——
把空格粘进正文是缺陷，不是用户要求保留的行为。

★★ **真正的收获是抓到一个"看起来有约束、其实没人执行"的地方**：
`scripts/build_pdf_module.py` 里写着
`ABI = 2  # must match kPdfModuleAbiVersion` —— 注释说必须一致，**代码不检查一致性**。
我把头文件的常量升到 3 之后，构建出的镜像头里仍是 2；也就是说**配对完好、体积一致、
清单 appTag 逐字节正确**，只有设备上加载时才被应用自己的检查拒绝。
两个方向的处置：
1. builder 改为从 `PdfModuleApi.h` 解析 `MAGIC/VERSION/ABI`（`_parse_header_int`，
   这本来就是这个脚本对 `kPdfModuleCodeVaddr` 已有的做法，只有 ABI 漏了）；
2. `flash_pdf_xip.py:check_pairing()` 补上 abi 比对（原先只比 appTag），并做了**双向验证**：
   当前这一对照过；手工把头里 abi 改回 2 → 立即拒；把 appTag 抹零 → 仍然拒（老检查没被写坏）。
3. `scripts/tests/test_pdf_module_abi.py`（5 项）钉住：builder 里不得再出现这三个字面量、
   新 op 必须是结构体最后一个字段（追加而非插入）、**两侧真的在比较 abi**
   （loader 比 `h.abi` 与 `g_ops.abi`，entry 回填 `ops->abi` 并校验 `structSize`）、
   以及 `g_ops{}` 零初始化（可选尾字段的安全前提）。

**两处自己的错，都记下来因为它们会重犯**
- 只改了 `src/pdf/PdfDocument.h`（模块侧那份类声明），没改 `PdfDocumentXip.h`（应用侧同名类）
  —— 同一个类名两份声明，编译在应用侧报 `has no member named`。**这次是响亮失败**，
  但同一个形状如果只影响一个不被调用的方法就会静默。已在两处注释里写明这条纪律。
- 新加的 `test_pdf_module_abi` 有两处自测错：`name.lower()` 拼不出 `kPdfModuleMagic` 的大小写；
  字段名正则对 `void (*name)(...)` 抓到返回类型 `void`（于是断言变成比较 `'void'`）。
  两个都是"测试通过与否取决于它到底在测什么"的老问题——修完才是 5/5。

**验证**
- `test/pdf_line_join`：**55 项 / 9 个变异全检出**（新增第 9 个：开关被忽略），
  CJK 地面真值普查同时跑（缺 PyMuPDF 则显式 SKIP）。
- `pdf_line_merge` 140/12、`selection_hold` 31/7、`selection_geometry` 75/5、`quote_anchor` 10、
  `book_cache_prune` 12 全绿；`scripts/tests/test_pdf_module_abi` 5/5。
- `readpico_pdf` SUCCESS：RAM **89,548 B (27.3%)**、Flash **5,517,023 / 5,767,168 (95.7%)**。
- 新配对：ELF sha256 `d273a6160278c36cbe7e0904e2d49c2d34c10c2c120a74795912d8118dd88cf2`
  = 镜像 appTag（读回比对通过）；`pdfmod.bin` 1,863,304 B、**abi=3**、code 1,133,372；
  清单 `build/pdf-engine-manifest.txt` 已重出。
  符号自证：模块侧 `modSetParagraphSplit` / `PdfModuleDocument::setParagraphSplit` /
  `pdf_join::paragraphStarts(...,bool)`，应用侧 `PdfDocument::setParagraphSplit`。
  归档 `artifacts/pdf-xip/verified-20261120-abioption/`。
- ★ **刷机与开关的两侧效果仍需上屏**：关掉选项后那一页必须回到"整块一段"的样子，
  打开时才是 §77 的 62→69。设备侧入口 `exp/pdf_verify_matrix.py --sweep N`（逐页
  block→段落数），配合 More 面板第 6 行来回切一次即可判定。

## 79. 引擎镜像的校验必须发生在擦除之前（2026-11-20，已重建配对，未刷机）

需求 3 的失败代价比另两条高：引擎分区被擦坏 = PDF 能力没了，而这台机器**没有 BOOT/RESET 键**，
恢复只能回网页整片刷。所以本轮去查了"到底在什么时机拒绝一个坏镜像"。

**查出来的事实**：`inspectSdHeader()`（SD 安装与下载安装共用的前置检查）只比
`magic / version / abi / codeOffset / codeSize!=0`。一个**头部完好、正文被截断**的文件
（拷贝中断、下载拼接错）会**通过**这里的检查，随后 `installFromSdFile()` 就
`esp_partition_erase_range()` 把好引擎擦掉，再由 loader 的 CRC 判死 —— 于是得到
"检查过了却还是装不上"的最坏时序。

**修法**：新增纯函数头 `src/pdf/PdfModuleHeaderCheck.h`（`pdf_header::check(header, fileBytes,
partitionBytes, expectAbi)` + `reason()`），把能在擦除前判出来的一律判出来：
段落顺序（rodata 不得早于 code 末、data 不得早于 rodata 末）、
`dataOffset+dataSize` 同时不超过**文件长度**与**分区长度**、
`entryOffset < codeSize`、`.bss` 荒谬值（>4 MiB）。
`inspectSdHeader()` 改用它，日志打具体理由（`engine image refused before erase: file is truncated`）。
loader 的 CRC 检查照旧保留 —— 那是第二道，不是唯一一道。

**测试怎么才算不是自high**（`test/pdf_header_check/`，34 项 / 5 个变异全检出）：
- 合法形状按 `scripts/build_pdf_module.py` **实际产出**的布局写，不靠我想象中的格式；
- ★ **并且直接读真的 `build/pdfmod.bin`** 断言通过（abi=3、code=1,133,372、total=1,863,304），
  再把它**截一字节**断言被拒 —— 同一份真实数据同时证明"不会误杀"和"不是空规则"；
- 五个变异各自拆掉一条规则（文件包含、分区包含、abi 比对、段落重叠、entry 越界）必须变红。
- 顺手删掉我自己刚写的一条**恒真断言**（`a || b || true`）：它会绿，但什么都不测。

**配对与产物**：`readpico_pdf` SUCCESS（RAM 89,548 B / 27.3%，Flash 5,517,595 / 5,767,168 = 95.7%）；
新 ELF `7a2b4ac6…efd9b` → 重出 `pdfmod.bin`（abi=3）与清单；`check_pairing()` 现同时验
appTag 与 abi（§78 加的），双向都试过。归档 `artifacts/pdf-xip/verified-20261120-preerase/`。
`pdf_line_join` 55/9、`pdf_line_merge` 140/12、`selection_*`、`quote_anchor`、`book_cache_prune`、
`pdf_engine_manifest`、`pdf_engine_remedy`、`pdf_flash_gates`、`pdf_text_split`、`test_pdf_module_abi`
全部通过；`git diff --check` 干净。

★ **仍未刷机**：本轮改的都是**装得上装不上**的判定，只能上机验证一次真实安装/一次故意截断。

## 80. 引擎发布闸门：staged 引擎与固件配对必须在提交前验（2026-11-20，未推送、未发布）

需求 3 的最后一公里是"发出去的那份引擎，用户的固件装得上吗"。查的时候发现
**worktree 里 `site/pdf-engine/` 已经躺着一份旧引擎**：appTag `ccf77dc4…`（§76 的 joinrule 构建、ABI 2），
而树里当前验证过的一对是 appTag `7a2b4ac6…`、ABI 3。**两份大小完全一样（1,863,304 B）** ——
这就是它危险的地方：diff 里、Content-Length 里、下载页上都看不出问题，
只有用户下完 2 MB 之后被 loader 拒绝。

**新增闸门**：`verify_release_artifacts.check_pdf_engine(root, pdf_firmware, staged_required)`，
从**固件镜像自己**（esptool 存在 0xB0 的 ELF SHA-256）反推应有的 appTag，逐条核：
清单四字段、blob 存在、size/sha 与 staged blob 一致、appTag 与镜像 0xB0 一致、
magic 是 CPM1、**blob 头里的 ABI == 头文件常量**（同一个 `_header_constant` 读法，不写第二份数字）、
清单里的 url 目录必须就是 `platformio.ini` 里 `CPYOS_PDF_ENGINE_MANIFEST_URL` 的目录。
★ **staged 了却没给 `--pdf-firmware` ⇒ 直接拒**：宁可挡住提交，也不放行一份没核对过的引擎。

**测试**（`scripts/tests/test_pdf_engine_publish_gate.py`，9 项全过）：正例 + 每条负例，
并且我特意修了自己写的两个**假绿**：
- 夹具原来把 ABI 写成 9，而闸门比的是真实常量 3 ⇒ 正例报错、而两条负例"通过"其实是**先撞在 ABI 上**，
  根本没走到被测规则。改成 `good_abi()` 与闸门同源。
- platformio 定义行的正则在层层转义后少了一个反斜杠（文件里是 `\"` 两个字符），
  解析恒为 None ⇒ url 目录那条规则被 skipTest 静默跳过。修好后 9/9 无跳过。
→ 通用教训：**skip 的测试等于没测；夹具的常量必须与被检对象同源**，否则绿灯只说明我在测自己的笔误。

**处置**：`site/pdf-engine/` 已用验证过的一对重投（`cmp` 与 `build/pdfmod.bin` 逐字节相同），
闸门对真实 staged 内容报 `pairs with this firmware (ABI 3, appTag matches the image's 0xB0 field)`；
手工把 blob 的 abi 字节改成 2 ⇒ 立刻拒。
文档的发布配方补了"重投后必须跑闸门"这一步，并保留原判断：**CI 版本要等 `readpico_pdf` 进发布流水线**
（今天的 release 构建的是 `readpico_jjwxc`，7.19 MiB 布局，那个 app 里没有 XIP 引擎），
所以现阶段闸门跑在 staged 时刻，且 staged 而不调用即拒。

**本轮无固件改动**，因此不重刷镜像、不改清单：`pdfmod.bin` sha256 仍是
`05e58d8d…6173`、固件 `8a3389df…cc68`（配对与 `artifacts/pdf-xip/verified-20261120-preerase/` 一致）。
`test_pdf_engine_publish_gate` + `test_pdf_module_abi` + `test_release_artifacts` 共 29 项通过，
`pdf_engine_manifest` / `pdf_header_check` / `pdf_flash_gates` 三套宿主回归通过，`git diff --check` 干净。

## 81. 「选项关掉」这件事以前在设备上不可观测：引擎自报形状 + 三个 bench 钩子（2026-11-20，已重建配对，未刷机）

给验收脚本补断言时发现一个真缺陷，而且它同时说明**我前面写在文档里的一句解释是假的**。

**缺陷**：`CMD:PDFMERGE <0|1>` 这个既有 bench 钩子只写 `SETTINGS` + `saveToFile()`，
既不告诉引擎（`setParagraphSplit`），也不 `resetReflow()`。
于是"关掉智能合并"的串行 A/B 实际测到的是**一个用户永远不可能处在的半应用状态**：
应用侧不再合并，但引擎仍在拆段（§78 之后拆段受开关控制，可开关根本没送到引擎）。
连带地，`--sweep` 的文档注释"blocks 就是关掉选项时读者看到的段数"**在拆段无条件时根本不成立**。

**修法（一条路径，不留第三份实现）**：
- 菜单第 6 行与钩子都走 `PdfReaderActivity::applySmartLineMerge(bool)`：写设置 → 通知已打开的文档
  → 落盘 → `resetReflow()` → 重绘。钩子只调它，不再自己抄一遍。
- `readpico_pdf` 固件侧新增 `reflow engine: N blocks -> M paragraphs split=on|off`
  （模块自己打，逐次提取都打）。应用侧那条 `reflow merge:` 只在开关打开时出现，
  **没有它就永远没有可观测的"关"状态**。
- `CMD:PDFENGINE` 打一行 `loaded/abi/runningTag/open`，把 §78 的配对规则变成设备上可读的三个字符串。
- `pdf_module::loadedAbi()` 从已加载的 ops 表取（不新增全局状态）。

**验收脚本 `exp/pdf_verify_matrix.py` 新增（并把"证明"从注释升级成断言）**：
- 关掉时 `split=off` **且** `blocks == paragraphs` —— 这才是"设置真的到了引擎"的设备证据；
- 打开时 `split=on`；
- 设备 `abi` == 本地 `PdfModuleApi.h` 常量；设备 `runningTag` 前 12 位 ==
  `site/pdf-engine/manifest-v1.txt` 的 appTag。三者同源读取，脚本里不写第二份数字。
- 解析器用**固件真实日志格式**在主机上跑过（`reflow engine: 6 blocks -> 2 paragraphs split=on`、
  `engine status: loaded=1 abi=3 runningTag=d273a6160278 open=1` → 解析出 `(6,2,'on')` / 同结构 dict），
  以免上机才发现正则对不上。

**过程中自己犯的两类错，都修了**（记下来因为它们极易重犯）：
1. `blocksEmitted` 先声明在 `if (ok && text)` 块内、汇总行却在块外 → 编译报错；
   补函数级声明时**没删掉块内那份**，变成遮蔽：汇总会永远打印 0，而且**编译通过**。
   是靠 `grep -n "size_t blocksEmitted"` 数出两条才发现。→ 加"变量只声明一次"这种检查时，
   **grep 计数比编译器可靠**。
2. 第一版 `main.cpp` 补丁试图新增 `CMD:PDFMERGE`，grep 才发现**钩子早已存在**——
   差点写出两个同名分支。改前先看现有表面（这次是 grep 救了手）。

**配对与产物**：`readpico_pdf` SUCCESS（RAM 89,548 B / 27.3%，Flash 5,518,011 / 5,767,168 = 95.7%）；
新 ELF `4a949b97…` → 重出 `pdfmod.bin`（`e70e11e9…c20c0`，code 1,133,480，仍 1,863,304 B）与清单，
`check_pdf_engine()` 报 `pairs with this firmware (ABI 3, appTag matches the image's 0xB0 field)`，
`site/pdf-engine/` 已同步重投；`pdf_header_check` 34/5、`pdf_line_join` 55/9 全绿，
发布类 unittest 29/29，`git diff --check` 干净。
归档 `artifacts/pdf-xip/verified-20261120-abhooks/`。
★ **刷机后一条命令即可跑完整验收**：`python3 exp/pdf_verify_matrix.py /BOOKS/<book>.pdf --sweep 12`。

## 82. ★ D1 真缺陷：PDF 的动作条会在"打开它的那一下"就触发第一个 chip（2026-11-20，已重建配对，未刷机）

前面几轮我一直在 PDF 阅读器里写 "like the EPUB reader" 的注释。**这一条注释是假的**，
而且后果是误操作：EPUB 在动作条弹开后 250 ms 内吞掉触摸与 chip 按键
（`EpubReaderActivity.cpp:1753`），PDF **完全没有这个闸门** ——
长按产生选中、同一根手指的释放被输入层报成一次屏幕 tap，于是 `selection_bar::hitTest`
当场命中 chip 0：新建选区时**自动查词**，编辑批注时**自动删除高亮**。
（PDF 里有紧邻的 `kClosedGuardMs` 注释说"和 EPUB 一样"，唯独缺了开启这一侧的窗口。）

**修法按本项目的既有纪律：把规则收进唯一一处**，不在两个文件里各写一遍 250：
- `SelectionHold.h` 新增 `kBarOpenSwallowMs = 250` 与 `barAcceptsInput(now, openedMs)`
  （有符号差，跨 2^32 安全；`openedMs == 0` 表示"没记录过"，必须放行而不是永久吞掉）；
- PDF：`showSelectionMenu()` 记 `selectionMenuOpenedMs_`，在 **Back 分支之后**插入吞按
  （Back 必须永远可用，否则第一次按下就退不出条）；
- EPUB：把就地字面量 `250` 换成同一个函数 —— 字面量只活在一个文件里，
  正是 PDF 一开始就没抄到这条规则的原因。

**测试**：`test/selection_hold` 从 31 项长到 **38 项 / 8 个变异全检出**，
新增变异"把开启窗口去掉（return true ||）"必须变红；
边界与回绕都单独钉（249/250 ms、同一帧、`openedMs=0`、跨过 2^32 的两种）。
写夹具时我自己算错过一次回绕向量（0xFFFFFFF6→100 只有 110 ms），被断言当场抓住 ——
这正是这类测试的价值，不是噪声。

**构建/配对**：`readpico_pdf` SUCCESS（RAM 89,548 B / 27.3%、Flash 5,518,079 / 5,767,168 = 95.7%），
`readpico`（无源公共目标）也 SUCCESS（RAM 89,056 B、Flash 81.7%）—— 后者会编 EPUB 侧，
顺带证明替换字面量没有破坏无 PDF 的配置。
新 ELF `1a696ba8…` → 重出 `pdfmod.bin`（`8faf61ce…`）与清单并同步 `site/pdf-engine/`，
发布闸门通过；`exp/pdf_verify_matrix.py` 的 `local_expectations()` 自动读到
`(abi=3, tag=1a696ba89164)`，说明同源核对真的跟着构建走。归档
`artifacts/pdf-xip/verified-20261120-barguard/`。
★ 刷机后的判据（不用看图也能判）：长按选中后**立刻**抬手，日志不应出现
`sel action: chip=0`；等到条稳定后再点才应有该行。
**D1 注释审计（同日）**：把 PDF 阅读器里 11 处"与 EPUB 一致"的说法逐条对着 EPUB 代码核实
（`docs/engineering/pdf-xip.md` 新增审计表）。结果 **10 条为真、1 条为假**，
假的那条正是 §82 的 250 ms 开条吞按（已修）。核实方式举例：EPUB 的 drag 在 1420-1429 维护
"未移动那端 + 该字中心 X"，PDF 在 `updateSelectionDragTo` 里做同一件事；EPUB
`handleLoadFailure` 确实提供 `STR_CLOCK_SYNC_NOW → beginLoanTimeSync` 的就地补救，
所以 §D3 那句"和 EPUB 一样的就地修复"类比成立。**结论写进文档，别让人下次再靠注释猜。**

## 83. ★★ 白屏的真根因：core 配置没进镜像，而 `project_name` 是假判据（2026-11-20，已修复并刷机验证）

用户报「设备白屏、按什么都没反应」。实际**不是面板损坏、不是分区、不是 VCOM**：
刷机后**从开机第一帧（splash）起每一帧都推不完**，玻璃因此一直停在全白。

```
E epdiy: line buffer underrun! first_line=287 count=25169 mode=0x305 wf=2 frame=37/37
[E][EpdiyLcd.cpp:742] pushFrame(): [EpdiyLcd] Frame failed (1024); clean retry required
SCANSTATS frames=10 us=19060348      ← 1.9 s/帧（健康值 639 ms）
```

**有效证据是三件套，缺一不可**：

| 信号 | 坏镜像 | 用本树重编 core 之后 |
|---|---|---|
| 链接期静态内部 RAM | 94,736 B | **89,872 B**（§6「vendor 口径虚高」同方向） |
| `SCANSTATS` 每帧 | 1.9 s 且末相饿死 | **639 ms，0 欠载** |
| 开机 `[BOOT] … panel Nms` | 4352 | 27xx |

喂给速度实测 ≈75 µs/行（需求 16 µs/行）。§45.4 那张表已经证明这条路径是
**cache/带宽受限**（data cache 64 KB/line-64B 时 86 µs/line，32 KB 档 163 µs/line），
所以「core 的 `custom_sdkconfig`（64 KB data cache / MEMFIX / 32 KB 内部保留）没进镜像」
就是唯一自洽的解释；按 §6 配方重编 core 后三项同时恢复。

### ★★ 必须更正的一条文档：`esp_app_desc.project_name` **不能**当 core 判据

我一开始用 §6 那条判据读到 `project_name=backup/dev-pre-reconcile-202611`、
`version=plugin-runtime`，据此宣布"链接了别人的 core"。**删掉 `sdkconfig.crosspoint`、
`Archiving …libframework-arduinoespressif32.a` 重编成功之后，这两个字段一个字都没变**——
因为 app_desc 由**共享的** `libesp_app_format.a` 提供，最后构建的那棵树说了算
（§23.6g/§37 早就记过这件事，我自己没把它和 §6 对上）。
⇒ **§6 里"判据只看 project_name"这句话在多树共享包的环境下是错的**：
它仍能抓 `arduino-lib-builder`（真 vendor core），但抓不到"另一棵本项目树配置不同"。
`flash_pdf_xip.py --allow-vendor-core` 这个旗标的名字同样是误导。

### 修复配方（本次实际执行）

```bash
pgrep -fl "pio run|scons.py"                       # 必须先确认树空闲（§38.2）
P=~/.platformio/packages/framework-arduinoespressif32-libs/esp32s3
cp -p "$P/sdkconfig.crosspoint" "$P/sdkconfig" artifacts/platformio-recovery/   # 共享文件先留底
rm -f "$P/sdkconfig.crosspoint"                    # 删掉"这份配置已烘进 core"的记录
rm -rf .dummy CMakeLists.txt sdkconfig.default sdkconfig.defaults .pio/build/readpico
PLATFORMIO_BUILD_CACHE_DIR=/tmp/cpyos_pr_core_rebuild pio run -e readpico_pdf   # 约 7 分钟
```

★ ELF 变了 ⇒ **必须**重编引擎并重配对（`build_pdf_module.py --firmware-elf …`），
`appTag` 不一致会让阅读器打不开 PDF； Pages 上已发布的测试引擎也要同步覆盖。

### 顺带抓到的两个真缺陷

1. `src/main.cpp:1662` 我写的 `pdfForeground()` 放在 `#if defined(CROSSPOINT_MUPDF)`
   **外面**（该类型只在 MuPDF 构建里存在）→ 非 PDF 环境编译不过。core 重装逼 main.cpp
   重新编译，才把这个一直存在的缺陷暴露出来——**增量构建会掩盖"某个文件其实没被重编过"，
   所以"上次构建 SUCCESS"不等于"这份源码在别的 env 也能构建"**。
2. 我此前把一次开机快照的「0 个 [ERR]」当成恢复证据。白屏现场证明：错误可能发生在
   快照之后、或发生在**不打日志**的地方（帧推不完但 UI 一切正常）。
   **显示类修复的判据只能是 `SCANSTATS` 的 ms/帧 + 一次强制重绘后 0 欠载**，不是日志安静。

### 已落地的机器闸门

`scripts/flash_pdf_xip.py` 现在做两件此前完全没人做的事（`project_name` 的字符串比对降级为纯信息行）：

1. `declared_core_config(platformio.ini)` **从仓库自己推导**必需项（当前三项：
   `ESP32S3_DATA_CACHE_64KB=y`、`DATA_CACHE_LINE_64B=y`、`SPIRAM_MALLOC_RESERVE_INTERNAL=32768`），
   与 pioarduino 的**已应用配置记录**
   `framework-arduinoespressif32-libs/esp32s3/sdkconfig.crosspoint` 比对，缺项或值不同一律拒绝刷写。
   ★ 反面教训已写进代码注释：**不要**读同目录的 `sdkconfig`——那是 Espressif 的原样参考配置
   （健康机器上它也写着 `RESERVE_INTERNAL=0`），第一版读错文件造成一次假报警。
2. `scripts/tests/test_core_config_guard.py` 6 项，含"本机记录必须真的通过"这条端到端断言，
   以及"记录为空 ≠ 通过"（缺项必须点名，绝不静默放行）。

★ **诚实写明这个闸门挡不住什么**：本次故障的形态是"记录在、libs 却被另一棵树重置过，
pioarduino 因此跳过重编"——只读记录**抓不到**它。真正的端到端探测器只能在设备上：
`SCANSTATS` 里一整帧（684 行）必须远小于 1 s。所以下面的启动期帧预算断言不是可选装饰，
而是这条链路的收口。

### 待办（下一次镜像变更时一起做，避免多刷一轮）

启动期做一次帧预算断言：首帧 `> 900 ms` 或出现 `Frame failed` 时打
`[ERR] DISPLAY BUDGET …`，把这条失败从"要靠人看日志"变成设备自己喊出来。

### 83.1 新 core 镜像上的真机复核（2026-11-20，已刷入 app0/app1/pdfmod）

| 验证项 | 设备实测 |
|---|---|
| 首页恢复 | 用户确认显示首页；`CMD:HOME` 强制整屏重绘 **0 欠载 / 0 Frame failed**，`SCANSTATS 639 ms/帧`（故障时 1.9 s 且每帧失败），render 2286→**873 ms** |
| D2 引擎侧分段（A/B 不变量） | `split=off` → `reflow engine: 16 blocks -> 16 paragraphs`（绝不增段，不变量成立）；`split=on` → `16 -> 19`，随后 app 侧 `reflow merge: 19 -> 6` |
| 选项真的进引擎 | `smart line merge -> 0 (engine notified=1)` / `-> 1 (engine notified=1)` |
| XIP 模块在新 core 下可用 | 重开文档 `reflow engine: 16 -> 19`；`PDFMODTEST ok=1 ops=0x3fcb2290` |
| §79 擦除前闸门 | 两份敌意镜像（无 magic / 真头 + `codeSize=0x0FFF0000`）都 `PDFMODINSTALL ... status=2 badheader`，**且装好的引擎之后仍能 `ok=1`**（没被擦坏） |
| §82 类型守卫 | 真机自发命中：`serial PDFENGINE ignored: foreground activity is PdfEngineUpdate, not the PDF reader` |
| 引擎与发布物配对 | Pages 上 `pdf-engine-test/manifest-v1.txt` 的 sha/appTag 与设备内建逐字节一致（`7eb06b8b…` / `0c2daddf3f51`） |

★ **擦除前检查的顺序（读代码确认，别再猜）**：`geometry → appTag → openDocuments → erase`。
用坏头文件测"文档占用"永远只会拿到 `badheader`（最便宜的检查先跑），**这是正确优先级**，
不是漏检；`status=5 busy` 分支目前是**代码可证、真机未证**——要证它得把真 `pdfmod.bin`
（1.86 MB）经 `PUTFILE` 64 B 分块写进卡（§61.6 那种 CDC 丢包风险不值当），留待下次有读卡器时补。

★ **仍未真机验证（被环境挡住，不是代码问题）**：`PDFENGUPDATE` 的"下载→SHA 校验→落盘"这一
网络半段。设备当前**关联不上已保存 AP**（`saved network connect failed`，与 §48/§50.4 同一环境
问题；用户也确认电脑与设备不在同一网络）。已经验到的是失败有名字、不卡死、URL 覆盖生效。

★ **顺手量到的真实风险**：开着 PDF 时 `PSRAM Min Free 503,820 / MaxAlloc 622,580`、内部
`Min Free 9,964`。这是因为卡上还有我字体实验留下的 **`/fonts/CPYOSCJKCore`（2,495 KB 常驻
PSRAM）+ 完整 emoji（844 KB）**。引擎工作集 + 阅读字体 + TLS 会话挤在同一块 PSRAM 上，
余量已经偏薄；发版前要么把这两个测试字体卸掉再量一遍，要么给常驻判定加一条"PSRAM 低于水位就
改流式"的规则（§49.6 的水位现在只看连续块大小）。

## 84. ★★「联网后打开 PDF 必崩」的真根因：模块拿到了 app 的链接器布局符号（2026-11-20/21，已修复并验证）

**症状**：同一会话里只要先做过任何 Wi-Fi（`WIFICONNECT` 或任一联网功能），随后打开 PDF 就崩；
纯离线路径怎么测都正常。崩溃签名两轮不同，最终都是同一个根因：

```
1) assert failed: xQueueSemaphoreTake queue.c:1709 (( pxQueue ))     ← tcpip_thread
2) ESP_ERROR_CHECK failed: ESP_ERR_NO_MEM at phy_common.c:118
   func: phy_track_pll_init, expression: esp_timer_create(...)      ← 随后一次重启
```

**定位过程（每一步都是实测，不是推断）**
1. 用未过滤串口抓 `Backtrace`，`nm` 落在 `sys_mutex_lock ← tcpip_thread`；
2. 先怀疑 `releaseRadio()` 拆栈，把 `esp_wifi_deinit`、`WiFi.mode(WIFI_OFF)`、`disconnect(true)`
   三种拆法逐一试完 —— **全部仍崩**，于是排除"拆栈时序"；
3. 对照实验：不联网做同样两轮开书/翻页 → 0 崩溃 ⇒ 与 PDF 路径共享的**只有内存**；
4. 静态审计模块 ELF 段表：`.data@0x3d800000+0x6e88`、`.bss@0x3d820000+0x6304` 都在装载器
   映射窗口 `[0x3d800000, +0x27000)` 内 ⇒ "模块越界写"排除；
5. 决定性一发：`nm build/pdfmod.elf` 与 `nm firmware.elf` 里
   `_ext_ram_bss_start/_end` 的**值完全相同**（`0x3c530000..0x3c5339b0`，恰为日志里的 14768 B）——
   那是 **app 的 `EXT_RAM_BSS_ATTR` 区**。原因在 `scripts/build_pdf_module.py: host_provides()`：
   它把 app 全部全局符号 `PROVIDE` 给模块，其中包含链接器**布局符号**。

**真因**：`PdfDocument::load()` 里那句 `memset(_ext_ram_bss_start, 0, end-start)` 本意是清 MuPDF
自己的表，实际每次开书都把 **app 的外部 RAM bss 清零 14768 字节**。没联网时那片本来就接近零，
所以这个 bug 在历次 PDF 测试里完全隐身；Wi-Fi 一旦用过，lwIP/PHY 的活状态就在那里，被抹掉后
表现为 tcpip_thread 取空互斥量、以及 PHY 定时器创建失败。

**顺带纠正两条我自己的错判**（都留下证据，避免下次再犯）
- 「`esp_app_desc.project_name` 能证明 core 是否重编」不成立：它是共享 `libesp_app_format.a`
  的元数据（§23.6g），重编 core 后仍显示别的树的名字。有效判据是**静态内部 RAM + 每帧耗时 + 欠载计数**。
- 「开着 PDF 就不能联网是内存阈值问题，需要 16 KB 门控」也不成立：修好本 bug 后，同一路径
  连续三次 `WiFi.mode()` 都成功（事后 `largest` 仅 8180/5620 B）。门控已降到"近乎无望"的下限
  （free<8 KB 或 largest<2 KB），不再拒绝本来能成的连接。

**治本与防复发（三层，均已落地）**
1. 删掉模块侧那次 memset；模块 bss（含 `.ext_ram.bss`）由**装载器**在映射后经别名清零并回读校验
   （`PdfModuleRuntime.cpp` 早就是正确实现，多余那份纯属历史遗留）。
2. `host_provides()` 只交**真宿主服务**： withhold 形如 `^_[a-z0-9_]+_(start|end|begin|limit)$`
   的布局符号，同时**保留** `__divsf3`/`__stack_chk_fail` 这类编译器运行时（第一版误用 `__` 前缀
   过滤，导致模块链接失败——这个反例也写进注释）。
3. `scripts/tests/test_module_symbol_binding.py` 4 项：布局符号必须被拦、运行时符号必须放行、
   真实构建器输出干净、**已链接的模块 ELF 里不得出现 `_ext_ram_bss`**。

**验证（真机，修复后）**
- 原崩溃序列 `WIFICONNECT → PDF → 翻页×2` 跑 3 轮：**0 断言 / 0 重启**，`opens` 全部成功；
- 三本图片/文字混合书（`/testcomplex`、`/testimg`、`/jpeg_color`）打开+翻页：**0 欠载 / 0 Frame failed**，
  即原 0xCD 图像解码问题（当初那句 memset 想解决的）没有复发——因为正确的清零在装载器里；
- 引擎更新端到端：`manifest ok → tag check have=1 match=1 → 下载 → 安装 → 重载`；
- ★ 当时写的「开着 PDF 时更新会如实拒绝（`engine update needs 12288 B`）」**后来证明那条拒绝放错了位置**，
  它挡住了本来能工作的"复用已连接会话"路径 —— 见 §85.3。`busy` 分支仍只有代码证据。

**顺带补的一处体验上界**：下载滴流停滞时，UI 现在有 45 s 无进度即取消并给出失败原因
（`download stalled at N / M bytes`），不再无限转圈；45 s 大于单次传输读超时，慢而活的线路不会被误杀。

★ **通用教训（值得写进 §60 那种规则里）**：给 native 模块暴露宿主符号时，
**"能解析"不等于"该解析"**。链接器布局符号、静态区边界、`_start/_end` 一类名字必须显式拒绝，
否则模块会把"清理自己的内存"写成"清理固件的内存"，而这种 bug 只在别的子系统活着的时候才发作。

## 85. ★★ 第二崩溃类不是 §84 的副作用：modem sleep 的 PHY 定时器 + 内存归因（2026-11-20/21，已修复并真机证明）

§84 把两条崩溃都归给 ext-`_ext_ram_bss` 清零。**第一条对，第二条错**：修完 §84 后
原序列仍然重启，签名一模一样：

```
ESP_ERROR_CHECK failed: esp_err_t 0x101 (ESP_ERR_NO_MEM) at 0x4227aa7d
file: "/IDF/components/esp_phy/src/phy_common.c" line 118
func: phy_track_pll_init   expression: esp_timer_create(&phy_track_pll_timer_args, &phy_track_pll_timer)
abort() was called at PC 0x40385587 on core 0
```

### 85.1 机制（读 IDF 源码，不是猜）

`phy_track_pll_init()/deinit()` 由 **modem sleep 的 PHY 电源门控**成对调用：
每次射频进出轻睡就创建一个 PLL 跟踪定时器，而它用的是 `ESP_ERROR_CHECK` ——
分配失败不是返回错误，是 **abort**。触发时刻由电源管理器选，**任何调用点都防不住**。
崩溃那次 `largest` 只剩 820 B，所以定时器几百字节的分配都能失败。

⇒ 与 §84 是**两个独立缺陷**，只是症状都叫"联网后开 PDF 崩"。

### 85.2 「问一下」不等于「关掉了」：把策略变成可证的事实

第一版修法是在 `NetworkStartup::setMode()` 里 `WiFi.setSleep(false)`。
我给它加了一行回读，设备当场回答：**没生效**。

```
[ERR] [NET] modem sleep is still 1; phy_track_pll_init can still abort   ← WIFI_PS_MIN_MODEM
```

原因是两处，都不是"我调用得不对"：
1. `WiFi.mode()` 之后驱动尚未 `esp_wifi_start()`，`esp_wifi_set_ps()` 在这时被拒；
2. 之后 Arduino 自己的连接路径与 `WifiPowerSaveGuard` 析构（恢复 `previous`）
   都会把 MIN_MODEM **写回来**。

治本写法（已落地）：**modem sleep 是策略，不是一次性请求**。它由已经在管射频策略的
空闲路径 `NetworkStartup::pollIdle()` 每秒重申一次（驱动调用只有 `get_ps`+必要时 `set_ps`），
每个射频会话**成功转成 NONE 时打一行 INFO**（"没有错误行"不是缓解生效的证据），
真的在已连接状态下申不到才打 ERR。`CMD:WIFIPS` 让任何人随时能读回 `ps/none/status`。

真机判据（修复镜像）：`WIFIPS get=0 ps=0 none=0 status=3`（=NONE），
`exp/pdf_wifi_repro.py --rounds 2` **2/2 clean**，`SCANSTATS frames=11 us=6094214`
（**554 ms/帧**，§83 的显示链路没被这次改动弄坏）。

★ 这个 bug 的价值不在修复，而在**它证明了"我加了缓解"和"缓解在生效"是两件事**。
凡是"关掉某样东西"的修复，都必须有一个能读回来的接口 + 一条会因缺它而失败的判据，
否则它可以在设备上完全无效而日志一片安静。

### 85.3 门控放错位置：拒绝了一个本来能成的路径

`PdfEngineUpdateActivity::connectAndStart()` 原来**无条件**要求
`largest >= 12 KB`。但 12 KB 是 `esp_wifi_init()` 的需要，不是"更新"的需要：
设备实测在**已经连着 Wi-Fi**、`largest=3,828 B` 的状态下，
更新在读清单之前就被自己拒掉 —— 而这条路本来什么都不缺。
现在这道检查挪进"确实要把射频拉起来"的分支里。日志文案同步改成 `connecting needs …`，
因为拒绝的理由现在是"起不了射频"，不是"跑不动更新"。

### 85.4 内部 RAM 到底被谁吃掉（`CMD:HEAPINFO` 逐阶段实测）

同一台机器、同一本书（`/testcomplex.pdf`）：

| 阶段 | internal free | largest | PSRAM free |
|---|---:|---:|---:|
| A 冷启动、离线、未开书 | 62,039 | **31,732** | 1,749,996 |
| B 打开 PDF | 69,711 | 31,732 | 3,756,380（字体被释放） |
| C 翻两页 | 50,187 | 31,732 | 1,898,816 |
| D 回首页（书已关） | 48,435 | 31,732 | 1,901,036 |
| E 连上 Wi-Fi | 22,847 | **11,252** | 4,298,332 |
| F 连着 Wi-Fi 再开书 | 21,543 | **8,180** | 3,738,500 |

离线连做 4 轮开书/翻页/关书：

| 轮 | 开书时 | 关书后 |
|---|---|---|
| 1 | 64,715 / 31,732 | 48,255 / 31,732 |
| 2 | 61,019 / 25,588 | 44,715 / 25,588 |
| 3 | 60,955 / 25,588 | 44,615 / 25,588 |
| 4 | 60,987 / 25,588 | 44,599 / 25,588 |

**四条结论**
1. **PDF 路径没有无界泄漏**：第 2 轮之后完全稳定（44.6 KB ± 0.1），
   §83.1 那句"看着像只还回 4,584 B"是**采样口径**问题（B 那行是释放字体后的 PSRAM），不是泄漏。
2. **PDF 会让 `largest` 永久下降一档**（31,732 → 25,588，第二次开书时发生，之后不再降）——
   是碎片化而不是占用，可接受，但必须写在这里，因为"largest 变小"以后会被误当成泄漏。
3. **真正把内部 RAM 打穿的是 Wi-Fi**：关联一次就 −39 KB free、`largest` 31.7 KB → 11.3 KB，
   再叠一本书就只剩 8.2 KB。820 B 那次崩溃就落在这条曲线的延长线上。
4. 因此**当前不可消除的风险来自"射频永不释放"**：`g_idleReleaseEnabled` 仍然关着，
   因为所有拆栈变体都会在 `tcpip_thread` 里 panic（§84 步骤 2）。
   这不是遗漏而是有记录的取舍：`esp_wifi_deinit` 会**重新分配**自己的内部缓冲，
   反复装/拆可能比保持关联更碎；要做的是**先让断开变得可证明安全**，再打开 idle release。

### 85.5 本轮判据与产物

- `exp/pdf_wifi_repro.py`：崩溃序列变成退出码。轮次判失败的条件是
  crash / **开书之后**出现的重启 / 无法证明 PS 已关 / 书没打开。
  ★ 开机横幅不能算重启：第一轮里 `[BOOT] boot 6036ms` 是刷机后的上电，
  我第一版把它算成失败，于是把规则改成"只有已经开过书以后的 BOOT 才算重启"。
- `scripts/check_staged_engine.py`：staged 通道与固件的配对检查（size/sha/appTag/
  镜像 `0xB0`/magic/ABI），故意把 blob 的一个 ABI 字节改坏 → 立即拒。
- 提交：`64e088a6 wifi: enforce modem-sleep-off as a policy, and make it provable`。
- 设备当前运行含 §85.3 门控修复的镜像；`pdf-engine-test/` 已重新配对并推送
  （site-only `93c2803d`），Pages 部署后 `PDFENGUPDATE` 走的就是这条链。

### 85.6 第二次把门控放错地方：`largest` 根本不是预测量（已改为 `setMode` 内的 free 判据）

同一道 12 KB 连续块的闸门，第二次证明自己不该存在。两个实测点互相矛盾：

| 观测 | internal free | internal largest | 结果 |
|---|---:|---:|---|
| 拒绝（旧门控，未联网就先看 largest） | 56,939 | **23,540** | 门控跑在 `prepare()` 之前，此时字体还没回收 |
| 成功关联 | 22,511 | **7,156** | DMA largest 5,620，`WiFi mode ready` 后 free=23,539 / largest=10,740 |
| 曾报 `esp_wifi_init ESP_ERR_NO_MEM` | （未记） | 7,668 | 比上面那次**成功**的 largest 还大 |

⇒ **`largest_free_block` 不预测 Wi-Fi 起不起得来**（驱动要的是很多小块 internal/DMA，
不是一个大块），任何建在它上面的阈值都会既误拒又漏拒。而活动页那道闸门跑在
`NetworkStartup::prepare()` **之前**，等于在回收发生前判断回收后的事。

改法（治本，不是调数字）：
- **归一处只有一个**：`NetworkStartup::canAffiliate(verbose)` 在 `setMode()` 里
  **`prepare()` 之后**执行，所有走 setMode 的联网入口共享同一条判据；
  活动页不再自己猜，只在失败后用 `canAffiliate(false)` 区分「内存不够」与「网络不通」，
  两者给不同文案（`STR_DICT_LOW_MEMORY` / `STR_WIFI_CONN_FAILED`）。
- 判据换成 **总 free ≥ 12 KiB**，注释里明说这是**插值不是边界**：
  它低于每一次观测到的成功、高于驱动完全拿不到内存的状态；
  真正的权威仍是驱动自己的 `ESP_ERR_NO_MEM`，而拒绝一次是可恢复的，
  误拒一次的代价只是"多点一次更新没反应"。
- 每次真的因内存拒绝，日志打 free/largest/DMA largest 三个数，
  下一次再要调阈值就有依据，而不是再猜一轮。

★ 这条通用规则值得进 §60：**内存门控必须(a)归拥有该资源生命周期的那一个模块所有，
(b)在它自己做的回收之后评估，(c)用真的预测量（总量 vs 最大块是两回事）。**
本项目已经在 Wi-Fi（§60 规则 2）和 TLS（§59.10 分配器改 PSRAM）上各踩过一次同形错误。

### 85.7 需求 3 的网络路径已在真机闭环（2026-11-20）

同一台机器、连着手机热点、且**先做过两轮 PDF 会话**（也就是最容易内存不足的状态）：

```
[NET] after font reclaim: internal free=66423 ... PSRAM free=4316416
[NET] WiFi mode ready: internal free=23539 largest=10740
[PDFENG] saved network connect ok
[NET] modem sleep is off (verified on the idle path)          ← §85.2 的策略被证明生效
[PDFENG] manifest candidate 1/1 (…) -> ok, 204 bytes, err=0
[PDFENG] tag check: have=1 match=1 manifest=ee04.. running=ee04..
[HTTP]  Downloaded 1863304 bytes                               ← 61.5 s，无一次误判停滞
[PDFM]  module installed: 1863304 bytes
[PDFENG] engine installed from the network image
```

之后 `engine status: loaded=1 abi=3 runningTag=ee04d8393a27`、
`engine loaded: code=1133504`、`reflow engine: 16 blocks -> 16 paragraphs split=off`、
`SCANSTATS frames=7 us=3415882`（**488 ms/帧**）——
即"网上下载 → 校验 → 落盘 → 重载 → 出图"整条链在真机成立，
**用户不需要再碰 SD 卡或网页刷机**。

崩溃序列回归同机同热点：`exp/pdf_wifi_repro.py --rounds 3 --pages 3` →
**3/3 clean**，每轮都报 `modem sleep off (get=0 ps=0 status=3)`。

另一条同样重要的负例（同一晚早些时候）：设备跑新固件、而 **production 通道还是旧配对**时，
更新器读到的是 `tag check: have=1 match=0 manifest=bf27.. running=9a08..` →
`failure=6 engine build does not match this firmware`，
**在下载之前**就拒，用户不会白等 1.9 MB。这正是 appTag 绑定想买错引擎时也拦得住的证据。

### 85.8 ★ 那 21 条 FAIL 全是验收脚本自己的错（不是 D1 回归）

矩阵跑出 16 passed / 21 failed，看起来像选区整条链崩了。固件新加的自述行一句话就定了性：

```
sel probe: no reflow words (mode=paged screen=0/0 lines=0)
```

`mode=paged` 是**产品规则**而不是故障：`buildReflow()` 里
`if (hasImages && !allowMixed) return;` —— 含图/表的页保留位图路径（reflow 会把图丢掉），
这是既定的"文字页重排，其它保持图片"。读者从**上一位置**续读，脚本落在了一页带图的页上，
而我那版"找文字页"的走查逻辑**一见 paged 就 break**，于是后面每一条断言都拿到 None，
21 条 FAIL 全部是这一处的级联。

三条脚本错误，各自都已修：
1. **`anchorBytes > 0` 这条断言本来就是错的。** 它是"*被按下的那个词*在拼接引文里的字节偏移"，
   所以**向前拖**时 0 才是正确的（锚词就是引文开头）；旧断言会在**正确**的固件上失败、
   在**错误**的固件上通过。现在钉的是真语义：向前拖 `anchorBytes==0` 且 range 变长，
   向后拖 `anchorBytes>0`（锚词成了引文后缀，查词仍查点中的那个词）。
2. **走查方向错了**：paged 页要继续翻页找文字页（14 步），而不是停住；
   失败信息带上最后一次的 `{mode,screen,screens,lines}`，好让"这本书全是图"和"脚本不会开页"可分。
3. **写死的 bench 坐标**：固件现在在无命中时回报文字实际包围盒
   （`no word at x,y (words=N text spans x=a..b y=c..d)`），脚本据此把探针**自我对准**文本。
   排版一变就要手调魔数的验收脚本，最后就是没人跑。

★ 顺带量到一个**真实性能问题**（与崩溃无关，但值得记，且已拿到单次成本）：
打开 `/testcomplex.pdf` 的 `PdfReader first frame: render≈25.7 s`，
串口时间戳把它分成 提取 ~5.9 s + **重排构建 ~12 s** + 上屏 ~6.8 s 三段。
新增的计数日志给出了单次成本：

```
reflow measure: 63 codepoints in 1097 ms (chars=389)   ← 17 ms / 次
reflow measure: 47 codepoints in 1687 ms (chars=669)   ← 36 ms / 次
reflow measure: 29 codepoints in  300 ms (chars= 72)
```

当时写的结论是"`buildReflow()` 里每个非 ASCII 码位一次 `getTextWidth(font, 单字)`
（ASCII 有 128 槽记忆表，非 ASCII 没有），而一次单字测量在 SD 向量字面上要 20–36 ms"。

★ **后半句是错的，而且错法值得记：计时器把不计入 `measureCalls` 的整段测量也算进了同一段时间，
于是"时间 ÷ 次数"根本不是单字成本。** 真正修好它的只有一件事 —— 把记忆表从 ASCII 专用
换成"码位 → advance"的通用表（`reflow_metrics::AdvanceMemo`，512 槽、3 KiB 栈）：
同样这段日志变成 `38 calls in 4 ms (chars=686)` / `40 calls in 20 ms (chars=873)`，
`PdfReader first frame` 从 25,700 ms 到 8,155 ms，而**整段测量本身只要十几毫秒**。
我曾被这个错误归因带去做了一套"首尾采样代替整段测量"的规则；它不但没必要，
还因为多要一张"码位序号 → 字节偏移"的每字符数组把内部 RAM 打到 `Free 10155 / MaxAlloc 2932`
（翻一页后不再恢复）。规则、数字与教训见 `docs/engineering/pdf-xip.md`
§"Reflow 的单字测量"；测试在 `test/reflow_scale/`（22 项 + 3 个变异）。
下面两个待办里的第 1 条已落地，第 2 条（为何单字测量仍要 0.x–几 ms）**尚未查**：
1. **可立即做的线性优化**：给非 ASCII advance 做与 ASCII 同形的记忆表
   （CJK 文本重复率高，2,000 字符 ≈ 600 唯一码位）。
   ★ 但必须先验证 §63.4 记过的反例：**单字量与整串量可能解析到不同 fallback 面**，
   现有代码已经用 `widthScale = 整段宽 / 单字和` 校正过这个不一致，
   加缓存不能把这条校正绕过去。
2. **真正该查的**：一次字形 advance 查询为什么要 20 ms 以上 —— 这是字体路径的问题，
   不只影响 PDF（UI、EPUB 用同一条路）。上面 12 s 里仍有一部分未归因，
   **不要**把"缓存能省多少"当成已知数写进任何总结。

### 85.9 ★★ `CMD:PDFSELACTION` 从来没被执行过：一条 if-chain 里的前缀遮蔽（已修 + 结构化防复发）

矩阵里 `the widen hook reaches the reader (no 'sel widen' line)` 与随后一串
`no persist line` 的**真因不是固件功能**，而是串口派发：

```cpp
} else if (cmd.startsWith("PDFSEL")) {        // ← 也匹配 "PDFSELACTION 101"
  ... debugSelectionAt(...)
} else if (cmd.startsWith("PDFSELACTION ")) { // ← 永远不可达
```

于是每一条 chip/键宽化命令都变成一次**默认坐标的选区探针**：既不报错、也不打日志，
只是让断言拿不到它等的行。这和 §53 记过的 `BOPENPLACE 必须排在 BOPEN 之前` 是同一形状，
只是这次是**同一条链里的隐性回归**（浏览器那两条各自带了尾部空格，所以恰好没事）。

修法与防复发：
1. 把那条裸前缀改成 `startsWith("PDFSEL ")` —— **一个尾空格**就让"更具体的命令必须先匹配"
   这件事由字面量自己表达，不需要靠记住分支顺序（顺序对了也仍然要有空格，否则
   `CMD:PDFSEL` 与 `CMD:PDFSELACTION` 谁先谁后变成隐性契约）。
2. `scripts/tests/test_serial_command_shadowing.py`（6 项）不再只盯这一对：它**解析
   `src/main.cpp` 整条命令链**，按 C++ 的匹配语义模拟派发，要求
   每个分支用它自己的参数形状都能被命中（一次报出全部违规，避免"修一个再跑一遍"），
   并且断言"更早出现的裸前缀分支不得遮蔽更长的后续分支"。
3. ★ **防"绿得空洞"**：解析器如果哪天匹配不到任何东西，整套断言会全部通过。
   因此测试里内置两份合成夹具 —— 一份就是上面这个 bug 的形状（必须被判为遮蔽），
   一份是修好的形状（必须放行），另加"真实文件必须解析出 >50 个分支"的下界。
   这是本项目第 N 次被"测试通过与否取决于它到底解析到了什么"咬到后立的规矩。

★ 顺带的教训，和 §85.8 同源：**验收脚本的失败要先归因再报缺陷**。这一轮 21 条 FAIL 里
只有 1 条是真固件缺陷（就是这条派发遮蔽），其余全是脚本自己的假设
（固定等待、写死坐标、方向单一、断言语义搞反、把位图页当成失效）。

### 85.10 ★ 验收脚本的三个"看起来在测其实没测"（2026-11-21，一次跑完才看清）

同一份 `exp/pdf_verify_matrix.py`，四个 FAIL 里**只有一个是产品的**，其余三个是脚本自己的假设。
逐条记下来，因为这类失败会把人引去改产品：

1. **"没看到 ack" ≠ "applier 没跑"**。`CMD:PDFMERGE 0` 在没有打开阅读器时打的是
   `pdfSmartLineMerge=0 (no open PDF reader; applies on next open)`，
   而不是 `smart line merge -> 0 (engine notified=1)`。脚本只认后者，就在**正确**的固件上报红。
   → 现在 `set_merge()` 返回 `live/deferred/None`，开卷之后**必须**要求 `live`
   （`engine notified=1` 才是模块真的听到的一致性证明），开卷前接受 `deferred`。

2. **"90 秒没有 reflow 行" 的第一解释应该是"这一轮会话没有内存"**。
   那一轮脚本是从一个已经跑了 9 分钟、内部 RAM 只剩
   `Free 13103 / MaxAlloc 2804 / Min Free 2112` 的会话中间接上去的（它没有重置设备）。
   在这种状态下重排构建确实会长时间不动 —— 这是**产品问题**（见下条），
   但把它写成"harness 超时"就把证据丢了。
   → FAIL 的 detail 现在带 `mem_tail()`（最后一次 `[MEM]` 行），
   一眼能分"构建没跑"和"构建跑不动"。★ 复现产品级结论必须从干净开机开始（本机没有复位键：
   `~/.platformio/penv/bin/python -m esptool --chip esp32s3 --port $PORT run` 是唯一无副作用的重启手段）。

3. **"anchorBytes>0" 这类用偏移量猜语义的断言，两边都能错**。
   anchorBytes 是*被按下那个词*在拼接引文里的字节偏移，向前拖时锚点就是引文开头 ⇒ 0 才对。
   上一版把断言方向改了，但仍然是"从字节偏移反推锚点在哪"。
   → 固件现在直接打 `anchor=<line>:<word>`，脚本用两条独立断言：
   单点按下得到的 `anchorCell` 必须在两点拖动后**不变**（这才是"查的是点中的词"），
   并且 `anchorBytes==0 ⇔ anchorCell==range.start`（字节偏移与坐标必须自洽）。
   ★ 顺带得到一个新断言强度：向后拖时 `range.end == anchorCell`，
   即"被按下的那个端点不动、另一个端点越过它"——旧写法完全看不到这一点。

4. 一次测量同时暴露的**产品问题**（不是脚本问题）：用过网络之后（`CMD:NET` 报 `mode=1`），
   阅读器翻页会**没有反应**：`Free ~7–13 KB / MaxAlloc ~2.9 KB`，第 1–5 次 `CMD:PDFNEXT`
   一行 reflow 日志都不产生，第 6 次才构建出 `reflow page 2`。
   这和 §33/§85 的崩溃家族同源（射频占住内部 RAM 后 MuPDF 路径付不起），
   但表现是**卡住而不是崩**。下一步要做的是"进入阅读器时安全地请求释放射频"
   （只能在安全点做，飞行中拆射频会死在 `tcpip_thread`，见 §35/§42 的教训）。

### 85.11 ★ 刷写过程中开串口 = 设备失联到断电（2026-11-21，自己踩的）

现象：链条在 `write_flash` 阶段时，我为截图另开了一个串口读帧；随即 esptool 被挤掉/打断，
之后 **USB 仍枚举**（`USB JTAG/serial debug unit`，序列号正常），但 **esptool 连不上
（`Failed to connect: No serial data received`）、固件也不再输出**。本机没有 BOOT/RESET 键，
唯一恢复是**断电**（拔插 USB 或长按电源关机再开）。

两条判据错误叠在一起，都值得记：

1. **用 `pgrep` 判断“刷写结束”是错的。** 链条 shell 退出 ≠ esptool 退出（当时它还在写）。
   判据只有一个：日志里的 **`Hash of data verified.` 条数**（app0 + app1 + pdfmod = 3）。
   `exp/pdf_chain.sh` 现在 `set +e` 跑刷写、数标记、少于 3 就**拒绝**继续 staging 与验收。
2. **任何会开串口的工具都必须先看有没有 esptool 在跑。** `exp/pdf_shot.py --raw` 现在
   `pgrep -f esptool` 有输出就直接拒绝；链条启动时也会拒绝与任何串口使用者并发
   （`esptool|pdf_shot|pdf_verify_matrix|pdf_wifi_repro|mon_device|flash_pdf_xip`）。

★ 顺带一个同源的教训：**“进程没了”与“操作完成”是两件事**，本文件 §11.13 记过一次
（`nm` 在漂移目录上输出一排 0）。这里换了个形态：`pgrep` 消失的只是父 shell。

### 85.12 重排的宽度系数：不是"校准不了"，而是 kern + 连字 + 每对一次取整（2026-11-21 定案）

`widthScale = 整串宽 / 单字宽之和` 过去被当作一个只能实测、无法解释的系数（1.09–1.20）。
读 `lib/EpdFont/EpdFont.cpp:46` 后可以确定机制：

```cpp
const auto kernFP = missing || prevMissing ? 0 : getKerning(prevCp, cp);
lastBaseX += fp4::toPixel(prevAdvanceFP + kernFP);   // 12.4 定点，一次取整
```

advance 与"到下一个字的 kern"在 **12.4 定点**相加后**只取整一次**，且测量前会 `applyLigatures()`
（字形数可能少于码位数）。所以整串宽 ≠ Σ 单字像素宽 + Σ 每对像素 kern，差值随字形组合变化。

推论（已写进 `ReflowScale.h`）：**整串测量是唯一忠实模型**；wrapper 里自己累加 kern 会每对差
半个像素，直接改变行断点——属于"看似优化、实则改版式"。代价可接受：有码位记忆表后，
873 码位段落整段测量 **~20 ms**，首帧 8.1 s（改前 25.7 s）。

配套：阻塞点已全部有测试/夹具 ——
`test/pdf_job_slot`（作业槽所有权，4 状态 + 3 变异）、`test/pdf_job_wait`（等待截止/播报，15 项 + 4 变异）、
`test/reflow_scale`（记忆表，22 项 + 3 变异）、`exp/make_hard_scan_pdf.py`（必然失败页 / 慢页两份夹具）。

### 85.13 ★ `Activity::onEnter()` 可能跑在**渲染任务（PSRAM 栈）**上——内部 flash 写会 panic

本轮审计发现的真机级隐患：`PdfReaderActivity::onEnter()` 里加了 `WiFi.mode(WIFI_OFF)` 做射频深度释放，
而 Arduino 的 `WiFi.mode()` 在 `WIFI_STORAGE_FLASH` 下会**写 NVS**；一旦 `onEnter` 由渲染任务执行
（其栈在 PSRAM，§18），IDF 会在写 flash 时断言 `esp_task_stack_is_sane_cache_disabled` 并复位。

**证据（代码级，不是推断）**：`ActivityManager::renderTaskLoop()`（207 行起）在 450 行
`lock.unlock(); currentActivity->onEnter();` —— 即 **pushActivity 路径的 onEnter 跑在渲染任务上**；
而 `replaceActivity()` 在没有 currentActivity 时（655 行）在**调用者任务**上调用 onEnter。
⇒ **onEnter 必须在两种栈上都安全**。

修法（`NetworkStartup::releaseRadioDeep`）：拆除前先 `esp_wifi_set_storage(WIFI_STORAGE_RAM)`，
于是 `disconnect/mode(WIFI_OFF)/deinit` 全程不碰内部 flash；并在检测到 PSRAM 栈时打一行日志自证
（`deep radio release ran on a PSRAM stack; storage was RAM, no flash write`）。

★ **规矩（以后写 onEnter 的人必须遵守）**：
1. onEnter 里**不要写 NVS / Preferences / esp_partition / esp_ota**；
2. 若确实需要（例如保存设置），用 `esp_ptr_external_ram(esp_cpu_get_sp())` 判断并**推迟到 UI 任务**
   （`loop()` 或 ActivityManager 的 loop 路径），或先切 WiFi/其余组件的存储到 RAM；
3. 同理，`Activity` 析构/`onExit` 也一样：`onExit` 由 `exitActivity(lock)` 在渲染任务上持锁调用（§49.7）。

### 85.14 ★ 状态清除必须与"状态真的改变"绑定（PDF 失败卡两例）

两处都发生在**失败卡离开**的路径上，且都不是"卡片画错"，而是**清空标志的时机**：
1. `pageTurn()` 原来**先**清 `renderFailed_`、**再**判断能不能翻页；于是单页文件/最后一页上
   按「下一页」＝ 静默重试刚刚失败的那一页（又付一次 75 s 预算）。现在只在**真翻页成功的
   分支**里清（`leftCard()` 注入每个成功返回点），并把"跳过结果"抽成
   `pdf_reader_ui::afterSkip(moved)`。
2. 失败卡上"点空白处"原来等价于重试；现在 `TapOther → Swallow`，避免误触重跑昂贵页面。
规则都在 `src/activities/reader/PdfReaderUi.h`，`test/pdf_reader_ui` 用 **5 个变异**钉住
（含"跳过忽略是否移动""误触即重试"两条）。

★ 通用教训：**任何"离开某状态的副作用"都要写在"进入下一状态"的那条路径上**，
不要写在"尝试进入"的入口。检查列表里凡是 `flag_ = false; if (…) return;` 的形状，
都问一句"失败时这个 flag 该不该还留着"。

### 85.15 ★ 检验脚本自己会撒谎：`strings | grep -q` 在 `set -o pipefail` 下必然随机失败

`pdf_chain.sh` 的镜像自证用的是
`strings -a fw | grep -qF "<s>"`。`grep -q` 在**首个匹配**就退出并关闭管道，`strings` 随即
死于 SIGPIPE(141)，而 `pipefail` 把整条管道判成失败 ⇒ 明明文件里**每个字符串都在**，检查仍报
"module is missing …"。它还是**竞态**的（早先几次构建碰巧通过），这类"会骗人的检查"比没有检查更糟。

- 修法：**直接搜文件**——`grep -a -qF -- "<s>" file`（无管道，无 SIGPIPE，也省一次 fork）。
- 同一形状的隐患：任何 `producer | consumer -q/-l/head -1` 配 `pipefail`。要么去掉 pipefail 的
  那一段，要么把生产者输出落文件再查。
- 判据：写完断言后**故意构造一个"内容齐全"的输入**跑一次；若它红，先怀疑管道而不是内容。

### 85.16 PDF 阅读器加固轮（2026-11-21）：状态入口

- **结论文档**：`docs/engineering/pdf-reader-round-report.md`（一页纸：根因、本轮修的 7 个缺陷、
  用户可见行为、仍未验证项、提交索引）。
- **证据表**：`docs/engineering/pdf-reader-hardening-status.md`（14+2 行需求→实现→证据；
  设备列靠 `exp/pdf_fill_evidence.py` 从日志生成）。
- **仍未验证**：全部设备列。设备在中断的刷写后串口无响应——**USB 枚举不等于 CPU 活着**、
  DTR/RTS 复位组合也无效（`docs/engineering/device-recovery.md`），只能**物理断电**。
- **恢复后的收口**：`bash exp/pdf_accept_all.sh --wait=3300` → 上传夹具 → 刷写（3 个
  `Hash of data verified.`）→ 卡截图 → 矩阵 1e → 三个 UX 场景；
  然后 `~/.platformio/penv/bin/python exp/pdf_fill_evidence.py /tmp/matrix_full.log /tmp/accept_ux.log`。
- **镜像配对**：`appTag` 必须与 `site/pdf-engine-test/manifest-v1.txt` 一致；`check_staged_engine.py`
  在每次 chain/round 前都会查；当前 `495a605b`。

### 85.17 结果（2026-11-23）：PDF 加固轮设备验证通过

最终构建 `fc320116`：矩阵 **28/28 通过、0 失败、4 跳过**（跳过均带理由），UX 场景 **8/8**；
失败卡/慢页/射频/一次性提示/跳过/退出内存/键盘路由/240 MHz/非 PDF 全部在真机成立。
设备上另外揪出并修掉三个真缺陷：`hasStackedActivity` 的 `const char*` 指针比较（恒 false）、
`CMD:LOCK` 台架栈 4 KiB 溢出、退出卸载引擎导致的 `Cache error`（卸载已关闭；深度射频释放改为
阅读器调度、主循环在内部栈执行）。详见 `docs/engineering/pdf-reader-round-report.md`。

### 85.18 电源键：Pico 上的“关机确认卡”（2026-11-23，已上机）

官方 `read_pico_firmware` 的默认关机是 **PMU 协作断电**（`PMU_CMD_HOST_REQUEST_OFF 0x0311` → `SHUTDOWN_REQUESTED` →
`SHUTDOWN_READY`，PMU 拉低 EN），不是 ESP 深睡；本仓 SDK 早已实现 `BoardReadPico::pmuPowerOff()`。
共享 `src/main.cpp` 之前没接线：长按 400 ms 直接软睡（`pmuSoftSleep`）。现按用户要求与 e4plus 对齐：

- **2.5 s 按住 → `PowerOffActivity` 确认卡**（标题/两行/取消·关机，样式与 Plus 相同）；确认 → 画「已关机」鸭子屏 →
  `pmuPowerOff()`（失败回退重启）；取消/Back 回原页。**短按仍进待机；超时休眠仍走软睡**。
- ★ **PMU 的电源键边沿会抖**：松手瞬间可能报一个 ~110 ms 的幽灵按压，以及按住中偶发“未按住”。
  所以电源手势必须是**带连续性的状态机**：300 ms 内的“松开-再按下”算同一次按住；弹卡后 1.2 s 抑制窗；
  短按要求 ≥50 ms；关机卡在场时绝不开待机。**不要退回 `wasReleased(Power)` 的裸判断。**
- 台架：`CMD:PWROFFDEMO`（弹卡）、`CMD:CONFIRM`（确认关机）、`CMD:CANCEL`（取消）。
- 设备验证：取消回原页且无 `Power tap` 行；确认后 USB 掉线（EN 拉低），长按约 1 秒开机。

### 67.14 e4plus：JJWXC 私有组件 + SD 载入的 PDF 引擎（2026-11-23）

**分支**：`work/e4p-pdf`（本树新增），基线为 e4plus 分支，先 `merge work/plugin-runtime`
（Read Pico 的 PDF 栈 + 后续 dev 修复；冲突只有 5 个文件，AppCatalog 取上游编译期门控，
分页探针取上游版本，`platformio.ini` 保留 PDF env，AGENTS 保留 67.13）。

**JJWXC（已真机验证）**
- 私有组件从 dev 树复制到 `src/jjwxc`（未跟踪、已 gitignore）；`cpyos_app` 的 CMake 在目录存在时
  自动启用（`CPYOS_PLUS_JJWXC=1` 可显式要求）。
- 镜像 6,377,568 B（含私有组件，5% 槽余量）；两槽刷入并校验。设备上工具页出现「晋江文学城」，
  点击进入 App，`WAP session restored: 6 cookies, readerId=17289484`（SD 上原有会话可直接用）。
- 合并后该 App 的打开路径与 Read Pico 相同（`booksource::active()` 注册的私有源）。

**PDF：同一套读者，引擎从 SD 载入 PSRAM 执行**
- 架构：`CROSSPOINT_MUPDF=1` + `CROSSPOINT_PDF_XIP=1` + 新增 `CROSSPOINT_PDF_XIP_SD=1`。
  `PdfReaderActivity`/`PdfDocumentXip`/`PdfAssets`/`PdfFontCache`/`PdfEngineUpdate` 与 Read Pico
  完全共用一个源码；只有 `PdfModuleRuntimeSd.cpp` 代替了闪存分区版加载器。
- 模块地址（S31 EXTRAM 窗口 `0x50000000..0x54000000`）：`.text 0x53800000`、
  `.rodata 0x53A00000`、`.data 0x53B00000`、`.bss 0x53B20000`。`PdfModuleApi.h` 在
  `CROSSPOINT_PDF_XIP_SD` 下选用这组常量，`build_pdf_module.py` 从同一头文件解析全部四个地址。
- **S31 必须用 PSRAM 的 MMU 表（id=1）**；用 flash 的 id=0 映射 PSRAM 物理页会让访问走线性
  PSRAM 路径，MSPI 报 `psram read address invalid` 后 abort（实测）。
- **代码写入顺序**：经映射别名 memcpy → `msync(C2M|DATA)`（回写 D-cache）→
  `msync(C2M|INST)` → `cache_hal_invalidate_addr`。只做 C2M|INST 时部分代码行没回写，
  第一次跳进未取指的函数（`floorf`）就是非法指令（实测）。
- **模块里禁止 TLS**：app 的 TP 只覆盖 app 自己的 TLS 块。MuPDF 用 picolibc 头编译时必须
  `-D__PICOLIBC_ERRNO_FUNCTION=__errno`，`__errno`/`localtime`/`gmtime`/`strtok`/`rand`
  由模块 stub 提供（模块静态变量）；`build_pdf_module.py` 会在 `.tbss/.tdata` 非空时报错。
- **模块链接**：RISC-V 工具链 + IDF 的 `picolibc.specs`（`-nostartfiles`、`-T module.ld`
  直接传给 driver 以免 specs 再插入 picolibc.ld）。宿主符号改为**无条件定义**（不是 PROVIDE）：
  从 libmupdf.a 归档成员发起的引用不会让 PROVIDE 生效，会把 picolibc 的 nano-malloc/sbrk
  拉进来（缺 `__heap_start`）。必须给 link 也传 `-march/-mabi` 以匹配 multilib 的 e_flags，
  否则报 “failed to merge target specific data”。
- **配对（2026-11-23 更正）**：Plus 镜像**同样带** 0xb0 处的 ELF-SHA —— esptool 的 elf2image
  在 ELF 含 `.flash.appdesc` 段时自动写入（实测 `img@0xb0 == sha256(elf)`）。因此配对规则与
  Read Pico 完全一致：引擎用默认的 `elf_sha256` 作为 appTag，SD 运行时的 `runningAppTag()` 读
  运行分区 0xb0。**app 每次重建后必须重新生成引擎**（否则 ELF-SHA 变了会被拒绝，这正是想要的）。
- **资产**：`/.crosspoint/font_pack.dat`（`tools/generate_font_pack.cpp` 生成，1,317,348 B）、
  `/.crosspoint/cmaps/`（MuPDF `resources/cmaps`，71 个）、`/.crosspoint/pdf_assets_v2` 标记；
  引擎 `/.crosspoint/pdf/pdfmod.bin`（1,928,840 B）。缺 CMaps 时纯拉丁/内嵌字体 PDF 仍可渲染，
  CJK 文本提取会退化。
- **构建命令**（app）：
  `CPYOS_PDF=1 CPYOS_PLUS_JJWXC=1 CPYOS_SHELL_DEMO=1 CPYOS_ACTIVITY_PROBE=1 CPYOS_UI_PROBE=1 idf.py -B build_shell --preview reconfigure build`
  → 镜像 **6,480,080 B（槽 6,684,672，余 3%）**。
- **模块构建**（在仓库根）：
  ```
  SPECS=$PWD/ports/metalio_plus/build_shell/specs/picolibc.specs
  ARCH="-mabi=ilp32f -march=rv32imafc_zicsr_zifencei_zaamo_zalrsc_xesploop_xespv -mtune=esp-base"
  CPYOS_PDF_APP_TAG=<version> PDF_MODULE_LINK_FLAGS="$ARCH" PDF_MODULE_LINK_SPECS=$SPECS \
    PDF_MODULE_TOOLCHAIN=~/.espressif/tools/riscv32-esp-elf/esp-15.2.0_20251204/riscv32-esp-elf/bin \
    PDF_MODULE_TOOL_PREFIX=riscv32-esp-elf- PDF_MODULE_STUB_CFLAGS="$ARCH" \
    python3 scripts/build_pdf_module.py --firmware-elf ports/metalio_plus/build_shell/cpyos_metalio_plus.elf \
      --compile-db ports/metalio_plus/build_shell/compile_commands.json \
      --mupdf-libs <mupdf>/build/rv32_nocjk --app-tag <version> --out build/pdfmod-rv.bin
  ```
  MuPDF 1.26.3 官方源码（含 thirdparty）+ `patches/mupdf/source` 两个覆盖文件，`-DNO_CJK`、
  `-msmall-data-limit=0`、`-specs=<picolibc.specs>`、`-D__PICOLIBC_ERRNO_FUNCTION=__errno`。
- **SD 写入**：`usbmsc on` 暴露 SD；`cp -R` 大目录可能中途触发宿主释放（设备会按 APP-mount
  事件重启），逐文件循环 71 个 CMap 成功；拷完 `sync` + `diskutil eject`，设备自动重启。
  校验：本地与卡上的 `pdfmod.bin` sha256 必须一致（本轮一致）。
- **真机结果**：文件浏览器可见 `probe.pdf` → 进入 `PdfReader`；日志
  `PDFM code/rodata mapped` → `engine loaded from SD` → `opened: pages=2` →
  `renderPage ok page=1`（16 级灰阶显示，截图见会话记录）→ 文本重排 `reflow build 5171ms
  (132 lines, 6 screens)` → `key right` 翻页正常 → `key back` 回到 `InxRecent`，无崩溃、
  PSRAM 从 12.9 MB 回落到 11.0 MB。
- **尚未做**：e4plus 的引擎更新页下载源/清单（`PdfEngineUpdate` 走共享路径，但站点还没有
  riscv 引擎条目）；CMaps 缺失时的 CJK 降级验证；PDF 的快速翻页/水波纹在 Plus 上的观感验收。

### 67.15 旧 PDF 本地配置的收尾（2026-11-23）

新 XIP 引擎落地后，**`[env:readpico_pdf]` 只认仓库 `platformio.ini` 的定义**
（`extends = readpico_hardware`；`build_flags` 含 `CROSSPOINT_SYSTEM_FONT_PACK=1`、
`CROSSPOINT_MUPDF=1`、`CROSSPOINT_PDF_XIP=1`；分区表 `partitions_readpico_xip.csv`）。

- 本机 `platformio.local.ini`（gitignored）里旧的同名 env 已移除：它
  `extends = env:readpico` 并 `build_unflags` 掉 `CROSSPOINT_SYSTEM_FONT_PACK` /
  `CROSSPOINT_FONT_PACK_EMBEDDED` / `CROSSPOINT_WEB_ASSETS_FROM_PARTITION`，通过
  `extra_configs` 遮蔽仓库定义。矢量字体落地后 `SdCardFontSystem.cpp` 只有在
  `CROSSPOINT_SYSTEM_FONT_PACK` 下才引用 `system_core_font`，于是本地构建报
  `'system_core_font' has not been declared`——这是配置遮蔽，不是合并丢内容。
- 旧的 in-app MuPDF “full-link” 实验（`readpico_pdf_mupdf`，预编译 libmupdf、外置字体、
  内嵌 web 资产）也一并移出活动配置；其**原文**保存在
  `artifacts/legacy-config-20261123/`（README 说明用途与复活步骤，artifacts 不入库），
  引擎侧配方仍在 `patches/mupdf/README.md`。复活时必须**改 env 名**，不能再叫
  `readpico_pdf`，否则又会遮蔽仓库定义。
- `[env:readpico_fontpack]` 与 `[env:c3_vector_probe]` 保留：前者引用的
  `CROSSPOINT_EXTERNAL_FONTS` 仍被 `src/main.cpp`/`builtinFonts/all.h` 编译，且不遮蔽
  任何仓库 section。
- 验收：移除遮蔽后在本地 `platformio.local.ini` 生效的情况下
  `pio run -e readpico_pdf` **SUCCESS**（180 s）；`pio project config` 显示
  `env:readpico_pdf extends = readpico_hardware`。

## 86. 上游 58 提交吸纳 + 排版线合并（2026-11-23，dev 已构建、**未刷机**）

计划与逐项分诊见 `docs/plans/2026-11-23-upstream-58-sync-and-e4plus.md`（含执行记录）。
`upstream/main` 的 58 个提交（`a6fd569f..27d54817`）已逐项处置，并用一次 `-s ours` 的
ancestry merge（`af94a86c`）把 GitHub 的 "behind" 归零；**没有**整包合入其内容。

- **低风险批**（`699e071a`）：WebDAV 拒绝 PROPFIND 敏感路径并识别 8.3 别名（白名单加入
  `jjwxc/{cookies,device,account,credentials,signin,paykey,cachekey}` 与字体安装状态）、
  插件 token 原子写、PageLink 全量清零、OPDS 长按 Back 回主页、按键重映射在释放后收尾、
  截图按实时朝向、字典定义页滑动翻页、新增「侧按键随方向翻转」、bidi 括号先镜像、
  文库跳过 fonts/dictionaries/plugins/sleep 根目录、标题不断词、TTF advance 单次取整、
  封面缺失时从 EPUB 源重建、Pop/Replace 丢弃同一次触摸、CI libpcre3 归档回退、
  安装分段上限校验。
- **排版线**（`57c550c6`）：`work/upstream-sync` 的 M2–M6（块级字号、分页/孤寡行、
  边框/表格、逐词字体/small caps、drop caps）已合入；`SECTION_FILE_VERSION` 98/97。
  分支与 worktree 已删除，归档 tag `archive/upstream-sync-18a5a244`。
- **阅读**（`5fe76c58` + `2c723e1e`）：字典定义原位转纯文本（去掉第二份缓冲与堆闸门）；
  脚注选择改为描边高亮，参考文字不再被黑块盖住。
- **功能**（`6c1eca29` + `abdf1c29`）：关于页显示存储卡占用；Plus Wi-Fi 采用 S31 profile
  （`WIFI_PS_NONE`、11b/g/n、15 dBm）；可选「保存查词记录」把成功查词写入 `/Vocabulary.txt`
  （JSONL，默认关）。
- **i18n**：英文词条先做可读性精简（EN blob 余量 4 B → 421 B），再加 3 个键后仍有余量；
  **未**启用放宽偏移格式的方案 A。数据分区需随该固件重刷。
- **参考项后续也已落地**（`c6378339`、`9e2fadde`）：插件目录把"可更新"排前；EEGO A4 进度条
  采用上游贴边/避圆角几何（运行时检测，照搬无实机）；查词前剥离希伯来 niqqud 与阿拉伯 harakat
  （`CLIX_FOLD_VERSION` 4→5，首启全库重建一次）；设置 → 阅读新增「查看查词记录」
  （最多 200 条，最新在前；`/Vocabulary.txt` 不再被书库当书收录）；SD 矢量字族的 UI 字号共享
  reader 的 FreeType 面（`loadVariantOf`），不再每字号解析一次字体。
- **仍未做**：proportional scaling（仅参考）、clippings/BLE 子系统、SDK pin 升级、上游 Plus 的
  PlatformIO env（继续用 `ports/metalio_plus`）、SystemFontPack 的跨字号共享（每个字号仍需自带面）、
  e4plus 的 SD 4-bit 写压力测试（需真机，且当前 S31 由其他 agent 使用）。
- **验证**：`readpico`、`readpico_nosource`、`default`(C3，先按 §6 补
  `esp32c3/sdkconfig`)、`readpico_plugins`、`readpico_pdf` **全部 SUCCESS**；M2–M6、
  line spacing、token boundary、bottom align、section LUT、CSS cascade/inherit、
  book cache prune、selection geometry/hold、quote anchor、annotation store×2、
  settings rows/icons、serial shadowing、glyph null base **17/17 全绿**。
  **全部只有宿主/构建证据，尚未上屏。**
- **刷机工具**：`exp/flash_device.sh` 现在按 `esptool chip-id` 只选 **ESP32-S3**，
  不会把 S3 镜像写到同一 `/dev/cu.usbmodem*` 上的 ESP32-S31（e4plus）。
### 86.1 上游 behind 计数跟的是 `cpyos`（2026-11-26）

GitHub 的 “59 commits behind 0x1abin/crossmux:main” 针对**被推送的** `fork/cpyos`；§86 的
`-s ours` 只做在 dev。dev 已在 `cd618864` 再次归零（上游新增 `86ef6dcc`，Moku Yui，eego-a4
BLE 翻页；本树 `[eego_a4_hardware]` 已用 `s3_ble_psram` 等价实现，无内容可采纳）。
`cpyos` 已于 2026-11-26 用同一方式归零（`c2ed6df8`，推送后 GitHub 比较 `behind_by=0`），
镜像分支 `main` 也 fast-forward 到 `86ef6dcc`（与上游 identical）；归属表与 credit 见
`docs/plans/2026-11-26-readpico-unified-pdf-channel-and-fonts.md` §19。

### 67.16 e4plus PDF 适配第二轮：配对、CRC、卸载、更新与资产（2026-11-23，分支 `work/e4p-parity`）

这一轮把 §67.13 列出的缺口逐项落实（设备验证有一部分被 USB 传输卡住，见末尾）。

- **配对统一到 ELF-SHA**：见 §67.14 的更正。`PdfModuleRuntimeSd` 用与闪存版相同的
  `readRunningDigest()`（运行分区 `0xb0`）比较；`runningAppTag()` 现在真的返回摘要，
  `PdfEngineUpdate` 的清单 tag 检查在 Plus 上生效。
- **模块完整性**：SD 加载器现在**校验** header 里的 `code/rodata/data CRC32`（之前只验几何），
  并拒绝写入已被占用的固定虚址（逐页 `mmu_hal_vaddr_to_paddr` 检查）。
- **生命周期**：`shell_demo.cpp` 主循环调用 `pdf_module::flushScheduledUnload()`，★ **根因之一是
  main 组件没有 PDF 宏**：`ports/metalio_plus/main/CMakeLists.txt` 原来不定义
  `CROSSPOINT_PDF_XIP`，shell 里的 flush 与 bench 命令被整段编译掉（已修：`CPYOS_PDF=1` 时给
  main 定义 `CROSSPOINT_MUPDF/PDF_XIP/PDF_XIP_SD` 并加 `src/pdf` include）。
  ★ **卸载实验在 S31 上失败，与 Read Pico 同因**：临时把 `kUnmapEngineOnExit` 在 SD 目标打开后，
  unmap 本身成功（PSRAM free 13,826,160），紧接着一次 open 触发 `Load address misaligned` abort，
  说明 unmap 使缓存失效时仍有活动 PSRAM 状态（framebuffer/页缓存）在被使用。因此
  **两个目标的阅读器都保持引擎常驻本会话**（`kUnmapEngineOnExit=false`，README/注释已写明），
  “只在阅读时驻留”暂未达成；flush 管线保留，等安全实现。
- **资产引导（Plus）**：`PdfAssets` 增加 **卡上 PFPK 包安装** `/.crosspoint/pdf_assets.bin`
  （`build/pdf_full_assets.bin`，字体+71 CMaps，1,485,684 B），首次打开 PDF 自动展开；
  app1 carrier 在 Plus 上禁用（那是固件槽）。两者都支持根目录回退
  （`/pdf_assets.bin`、`/pdfmod.bin`），因为文件传输页不能写点目录。
- **引擎更新**：Plus 构建定义 `CPYOS_PDF_ENGINE_MANIFEST_URL`（Pages 的 plus manifest），
  清单格式与工具不变（appTag 就是 ELF-SHA）。新增串口台架：
  `pdfengineurl <https-url>`（本地 HTTPS 测试覆盖）、`pdfengineupdate`（清单→下载→安装，
  打印 state/failure/install）、`pdfassets`（手动展开资产包）。
- **构建/打包工具**：
  - `ports/metalio_plus/scripts/build_pdf_artifacts.sh`：MuPDF（首次下载/编译）→ 模块链接 →
    可选生成 manifest，全部参数化（`--build/--mupdf-src/--manifest-url/--jobs`）。
  - `ports/metalio_plus/scripts/stage_pdf_sd.py`：把引擎与资产包写到已挂载卡并校验 sha256。
  - 主机回归 `ports/metalio_plus/test/test_pdf_port.py`（5 项：staging、manifest=ELF-SHA、
    模块头 appTag/CRC、资产包头），已接入 `run_host_tests.sh`。
  - 文档：README 新增 “PDF reader (opt-in)”，特性矩阵里的 PDF 行改为已实现（opt-in）。
- **设备已验证**：新构建包含台架命令（`pdfassets: ok`、`pdfengineupdate: state=3 failure=2`
  = 无 Wi-Fi）；旧版本字符串引擎被 **WrongApp** 拒绝（`reason=3`），证明 ELF-SHA 配对生效。
- **设备验证（2026-11-23，MSC 不可用时改走串口）**：USB MSC 在多次刷写后不再枚举，且无可用
  Wi-Fi；为此新增 **`putfilefast` + `ports/metalio_plus/scripts/putfile_fast.py`**：
  2 KiB 块、每块一次 ACK（设备先把整块读满再写/回 ACK，否则 USB CDC 的 64 B 包会把一块拆成
  16 个往返）、CRC32 校验。实测 1.49 MB 资产包 ~30 s、1.93 MB 引擎 ~40 s 写入卡根。
  - `rm /.crosspoint/pdf_assets_v2` + `rm /.crosspoint/pdf/pdfmod.bin` 后 `pdfassets` →
    `installing PDF assets from /pdf_assets.bin (1485684 bytes)`；引擎从根回退加载
    （`using bootstrap engine at /pdfmod.bin`），CRC/ELF-SHA 校验通过，
    `opened: pages=2`，重排/首帧正常；退出→重开正常（`engine module kept mapped`，无崩溃）。
  - 串口台架 `pdfassets: ok`、`pdfengineupdate: state=3 failure=2`（已配置、无 Wi-Fi）可用。
  - **上传偶发丢块**：2048 B 块在一次刷写后的首轮上传于 149,504 B 停住（设备 20 s 超时），
    重试即成功；`putfile_fast.py` 目前靠调用方重试，尚未内建断点续传。
- **未完成（发布）**：Plus release workflow 仍未传 `CPYOS_PDF=1`、也未构建/发布引擎与资产包；
  清单托管（`site/pdf-engine/plus-manifest-v1.txt`）与场景验收矩阵（CJK/加密/批注/长文/待机/并发）待做。

- **发布链路（2026-11-23）**：`cpyos-plus-release.yml` 现在以 `CPYOS_PDF=1` 构建 shell，并在同一
  job 里下载 MuPDF、运行 `build_pdf_artifacts.sh --with-assets`，把 `plus-pdfmod.bin`、
  `plus-pdf-assets.bin`、`plus-pdf-engine-manifest.txt` 与固件一起放进 GitHub Release；
  manifest URL 编译期钉在该 tag（`CPYOS_PDF_ENGINE_MANIFEST_URL` 环境变量，CMake 可覆盖），
  所以 test 构建从自己的 release 更新而不是 latest。CloudZao 仍只发布固件；卡上资产由用户
  从 release 取用（`stage_pdf_sd.py`，手工拷贝时把资产文件改名为 `pdf_assets.bin`）。

### 67.17 场景验收与 AP 联调结果（2026-11-23）

- **CJK PDF（已通过）**：用 `cupsfilter` 生成 Type0/CID（PingFangSC、Identity-H）中文 PDF，
  `open /cjk.pdf` 走启动深链 → `opened: pages=1` → 页面渲染完整（截图
  `artifacts/plus_pdf_parity_20261123/cjk_device.png`）。中文正文无缺字；重排引擎启动。
- **加密 PDF（已修复并真机验证）**：Ghostscript 生成 RC4-40/R2、user 密码 `1234`
  （主机 `gs` 验证：空/错密码打不开，`1234` 可开）。原缺陷是 `PdfDocument::load()` 从不调用
  `fz_needs_password`/`fz_authenticate_password`，于是空白页直接打开。现在 `load()` 在打开后
  检查加密：无密码或密码错误时置 `passwordRequired_`（并区分 `passwordWrong_`）后抛错，
  阅读器据此弹键盘；输入 `1234` 后 `opened: pages=2` 且页面出正文。修复在共享阅读器里，
  Read Pico 同一代码路径受益。日志/截图在 `artifacts/plus_pdf_parity_20261123/locked_*`。
- **引擎安装覆盖已有文件（已修复）**：`pdfengineinstall` 第一次返回 0，第二次返回 4（IoError）。
  两个独立原因：
  ① **换 app 构建后引擎必然返回 3（Mismatch）** —— 引擎 appTag 是 app ELF 的 SHA-256
     （运行时从 otadata 指向的 app 槽 `+0xb0` 读），每次重刷 app 都会变。**刷完 app 必须重建
     引擎再上传**（`scripts/build_pdf_artifacts.sh` 直接从当前 ELF 取 tag；发布流程按 tag 出
     manifest 正为此）。
  ② 原子 `replaceFile`（remove+rename）在 Plus 的 FAT 上对已存在的大文件偶发失败；现在
     `installFromSdFile` 失败时回退为**原地覆盖**（loader 仍校验 size/CRC/tag）。
  真机：重建引擎后连续两次 `pdfengineinstall /pdfmod.bin` 均返回 **0**（第二次日志
  `atomic engine replace failed; overwriting in place`），`/.crosspoint/pdf/pdfmod.bin`
  保持 1,928,840 B。
- **一次启动期 SHA 校验失败/引导崩溃（未复现）**：某次 `open /locked.pdf` 重启时 ROM 打印
  `SHA-256 comparison failed ... Attempting to boot anyway`，随后 2nd-stage bootloader 非法指令；
  之后自动恢复进阅读器。事后 `esptool verify-flash` 对 **app0(0x10000) 与 app1(0x670000)
  都与当前 bin 逐字节一致**，连续干净重启正常。按一次性事件记录；若再现，先读出 otadata
  与两槽头再判断（不要盲目重刷）。
- **AP/更新联调**：设备已连上 AP（10.13.12.128）。Mac 不在该子网（30.128.x），用临时
  `cloudflared` 隧道把本地 manifest/engine 暴露成 HTTPS：设备 **DNS 解析成功、TLS 连接成功、
  请求确实到达本地 HTTP 服务（GET /m.txt 200）**，随后 `esp-tls: Software caused connection
  abort`，更新器按失败归类（state=3 failure=4）。同一 AP 上 `tlsprobe example.com/github.com`
  也 `connect=0`（15 s）⇒ **是 AP 的互联网/TLS 质量，不是更新器代码**。真实成功路径仍需在能
  访问 GitHub/Pages 的网络复测；`pdfengineinstall`（下载后的安装步骤）已真机验证为 0。
- **串口快传**：`putfilefast` 首轮偶发丢块（149,504 B 处 20 s 超时），重试即成功；
  目前需调用方重试，未内建断点续传。上传后必须 `pdfengineinstall`；直接替换
  `/.crosspoint/pdf/pdfmod.bin` 也不会出错，但下次 load 才会生效。
- ★★ **重排缺字 = 数据分区没刷，不是重排 bug**（2026-11-23 晚定位）：启动深链 `open /cjk.pdf`
  那次重排报 `FCM missing glyph U+597D/U+4E16/U+5C71/U+7591`。根因是**阅读字体只用了 app0 的 UI 子集**
  （`cpyos_han_sans.def` → 1,512 个码位，`好/世/山/疑` 不在其中），而真正的中文阅读面是
  **数据分区里的 8,105 字核心载体**（`SystemCoreFont`，spiffs +`0x180000` → 首启释放到
  `/fonts/CPYOSCJKCore/`）。Plus 之前只刷过 app 槽，spiffs 里没有这份载体，
  `[CORE] carrier missing or invalid (run a full install)`，`ready()` 为假 ⇒ `getReaderFontId()`
  落回 `CJK_READER_SIZE_FONT_ID`（日志 `font=0x43E03B10` = 16pt pack 面），常用字缺字。
  **修法（已就绪）**：`scripts/generate_data_manifest.py --partitions ports/metalio_plus/partitions_plus_ota.csv
  --out build/data_manifest_plus.txt` + `ports/metalio_plus/scripts/flash_plus_data.py`
  （六个 blob：pinyin/web/hyphen/i18n/emoji/**core**，只写 data 段、逐文件 sha256 校验）。
  Plus 发布工作流现在也生成并随包上传这些 blob，并在构建前用
  `secrets.JJWXC_DEPLOY_KEY` 克隆私有组件、以 `CPYOS_PLUS_JJWXC=1` 强制要求它
  （缺 secret/目录时构建失败，不再可能发一个没有晋江 App 的 Plus 固件）。
  ★ CloudZao OTA 只写 app 槽，**不写数据分区**；CJK 阅读面/33 语言/拼音需要用户
  另行运行 `flash_plus_data.py`（GitHub release 资产里带同样的六个 blob + manifest）。
  **一键收尾**：`bash ports/metalio_plus/scripts/flash_plus_parity.sh`（app0+app1 → 六个 blob →
  引擎上传 `/pdfmod.bin` → `pdfengineinstall`，要求返回 0）。★ 每次重刷 app 后**必须**先跑
  `scripts/build_pdf_artifacts.sh` 重建引擎（appTag = app ELF 的 SHA-256）。
  Plus 启动时现在也会自动 `ensurePdfAssets()`（从 `/pdf_assets.bin` 装 MuPDF 字体/CMap 包），
  与 Read Pico 在字体初始化里做的是同一件事。
  ★ 顺带修了 **UI 子集缺字**：`scripts/build_ui_font_subset.py` 重新生成后
  `擎/构/染/槽/活/渲/闲` 七个界面用字补齐，`test_system_font_pack` 由 4 项失败回到 **9/9**；
  `CPYOSHanSansSC-UI.ttf` 298,692 B、`cpyos_han_sans.def` 195,089 B（**app 必须重编**才会嵌入）。

## 87. e4plus 适配并入 dev 与构建修复（2026-11-23 晚）

`work/e4p-parity` 的 22 个提交已并入 `dev`（merge `be4aa51c`，唯一文本冲突是 AGENTS.md，
两边小节都保留）。并入后 dev 自身暴露出三处**先前就存在**的断点（不是合并引入的），已修：

1. **Plus/私有组件的点击 API**：dev 的 `MappedInputManager::wasTapInRect` 已改为 `const Rect&`，
   而 `plus_transfer_activity` / `plus_voice_memo_activity` / `plus_camera_activity` 与
   私有 `src/jjwxc/app/JjwxcActivity.cpp` 仍在用四参数旧签名。Plus 侧改为传 `Rect` 或
   `wasScreenTapped`；JJWXC 的免责声明/搜索 chip/详情胶囊同样改用 `Rect`。
   **`src/jjwxc` 未跟踪，这些修复只存在于本地 dev 树，需同步回私有仓。**
2. **About 页**：`Tma525c` 只在**更新版** freeink-sdk 里，而本树子模块仍是旧检出
   （`git submodule status` 显示未初始化，目录是复制来的旧树）。已去掉该 case（回退到 "?"），
   待子模块按 §38 正式更新后可恢复。
3. **词库记录**：dev 新增 `src/vocabulary/VocabularyStore.cpp`，PlatformIO 的递归源码过滤能编到，
   但 Plus 的 CMake 用的是 `src/*.cpp` 非递归 glob → 链接期 `undefined reference`。
   已加 `VOCAB_SRCS` glob 与 include。

**构建**：dev 四个目标现在都 SUCCESS——`readpico`（RAM 27.5%、Flash 82.4%）、
`readpico_pdf`（27.7%、96.6%）、`readpico_jjwxc`（28.6%、87.5%，验证私有组件迁到 `Rect` API 后
在 S3 上同样可编）、`default` C3（21.4%、91.1%；先按 §6 把 `sdkconfig.default` 拷回
`framework-arduinoespressif32-libs/esp32c3/sdkconfig`，旧文件留 `sdkconfig.bak-20261123`），
以及 Plus（`CPYOS_PDF=1 CPYOS_PLUS_JJWXC=1 … idf.py -B build_shell`，镜像约 6.39 MB，2% 余量）。

**串口工具坑（重要）**：macOS 上 pyserial 的 open/close 会拨 DTR/RTS，**会把 S31 打进 ROM
download 模式**（日志止于 `boot:0x48 (DOWNLOAD(USB/UART0/SPI))`，心跳消失、命令无响应）。
所以“控制台死了”经常只是芯片停在 download，不是固件。恢复=用 esptool 做一次 hard reset
（`read_mac` 即可）后**不要再开串口**；确需交互请用 `idf.py monitor`。
另外并入后的 UI 让内部堆更碎，20 KB 控制台栈可能创建失败（旧代码静默）：现在优先用
**PSRAM 栈**建 `plus-console`，失败的写入 flash 的命令（`flash/ota/sdformat`）在 PSRAM 栈上
明确拒绝，内部栈作回退。

**dev 镜像上的真机复验（2026-11-23 深夜）**：
- **控制台不响应的真正原因**是 dev 的 `ports/metalio_plus/sdkconfig` 被生成成
  `CONFIG_ESP_CONSOLE_UART_DEFAULT=y`（UART 主控制台），USB-Serial/JTAG 只是 secondary（只出不吃）；
  worktree 那份是 USB 主控制台，所以同一份 `shell_demo.cpp` 一边能收命令一边不能。已把 dev 的
  `sdkconfig`/`sdkconfig.shell` 改回 USB 主控制台（`sdkconfig.defaults` 本来就是对的一个）。
  ★ 判断方法：`info` 无回复但心跳不断 ⇒ 先看项目 `sdkconfig` 的 CONSOLE 段，不要怀疑串口线。
- 控制台任务在并入后的碎片化内部堆上可能创建失败：现在优先 **PSRAM 栈**建 `plus-console`，
  内部栈兜底；`pdfengineinstall` 在 PSRAM 栈上会**另起一个内部栈任务**执行（它要读内部 flash 的
  appTag，PSRAM 栈会触发 cache-disable 断言并重启），`flash/ota/sdformat` 则直接拒绝。
- **真机通过**：`/cjk.pdf` 重排完整中文（截图 `artifacts/plus_parity_resume_20261123/dev_cjk.png`）；
  `/locked2.pdf` 弹键盘、输入 1234 后 `opened: pages=1`（截图 `dev_menu.png`）；
  书签页可添加/移除，行尾 `100%  [×]` 不再截断（截图 `dev_bm5.png`；宽度常量
  `kBookmarkValueW` 64→80/44→56）；`jjwxc` 控制台命令打开晋江主菜单（截图 `dev_jjwxc.png`，
  在线书架/发现/搜索/收藏夹/已下载/缓存队列/每日签到/账号）。
  `pdfengineinstall` 连续安装返回 0（含原地覆盖回退）；300 页长文档与后台整本页缓存此前已验证。
- **PDF 「文字设置」面板修正**：工具栏的 Text 页在 EPUB 是固定 2x4 网格，而 PDF 只提供一行
  “文字设置”（点开进 `TextSettingsActivity`），于是网格把同一标签画了 8 遍、两列控件互相压住。
  新增 `Model::textGrid`（默认 true），PDF 置 false 后按普通列表渲染；PDF 的重排实际跟随
  字号/行距压缩/首行缩进/段距/页边距/智能断行这些共享设置，点该行进入完整文字设置页。
  （`PdfReaderActivity` 的 `focusedTool==1` 原本就调 `openTextSettings()`，缺的只是渲染形态。）
- 仍未验证：**拔线**后的 light-sleep 守卫（插 USB 时本就不睡）、可用网络下的引擎**下载**更新
  （该 AP 掐 GitHub TLS）、PDF 选区/批注的保存回放（选区只在重排文本上成立，当前样本是图片页）。
- **清理**：`work/e4p-parity` 工作树已删除、分支已合并后删除；更早的 `work/e4p-pdf` /
  `work/plugin-runtime-e4p` 也已确认并入 dev 并删除。MuPDF 源码缓存从工作树救回
  `repos/crossmux/.scratch/mupdf-rv`（261 MB，引擎重建要用）。

**关于 `scripts/tests` 的失败**：约 30 个 C++ seam 用例（`test_gfx_fill_clip`、`test_reading_ui_regressions` 等）
在**并入前的 dev 干净检出（`d13f67bd`）上同样失败**（用 `git worktree add /tmp/devbase d13f67bd` 对拍过），
所以与本次合并无关；`test_settings_translations` 的 `STR_THEME_CPY` 是已知漂移。别拿这批用例当回归判据，
构建与 `ports/metalio_plus` 的 110 项宿主用例才是本线的门禁。

**功能边界的如实记录（完成审计用）**：
- 已在 Plus 真机验证：i18n 1871 键、CORE 核心字族、PDF 字体/CMap 资产、PDF 打开与 CJK 重排、
  加密 PDF（1234 → `opened: pages=1`）、书签增删、选区→高亮（`annotations persisted: total=1`）、
  排版页单行入口→完整文字设置、晋江主菜单、引擎安装（覆盖已有，返回 0）、
  **网络引擎更新（本地 HTTPS 清单→tag 校验→下载→安装；SD 上引擎的 FNV 与本地构建一致）**、
  拼音表加载（425 音节）、300 页长文档渲染、300 页后台整本页缓存。
- **代码已就绪但未上屏确认**：书签行“高亮”标签加宽（96/76 px）后的外观、开机 `HYPH preload` 日志
  行（同一构建里已编译）、光睡守卫（Standby 与 `slptest` 都会拒绝；插 USB 时系统本就不睡）。
- **明确的功能边界（非硬件原因，但按上游设计保留）**：
  ① 内置小游戏在 Plus 上被 `CROSSPOINT_PLUGIN_RUNTIME` 取代（上游目录设计，插件可提供同类）；
  ② Plus 用自有 web_transfer：文件、**自己的 `/settings`、浏览器插件运行页与作业 API**、
     **WebDAV（11 个方法，`main/webdav.cpp`）**、**Calibre 的 WebSocket 上传（端口 81，`ws_upload.cpp`）**
     和 USB MSC。与 Read Pico 是同一功能面、不同页面名/交互；★ 此前“WebDAV/Calibre/插件运行页未实现”
     的记录是错的，曾据此尝试移植共享 CrossPointWebServer（需要仓内没有的 WebSocketsServer 与流式
     WebServer API），已整体回退（`71ed68db`），不要再走那条路。

**设备状态**：当前 Plus 跑的是 dev 构建镜像（CORE/I18N 均正常），PDF 引擎与 UI 的端到端验证
仍以先前 `work/e4p-parity` 镜像为准（同一份 PDF 代码）。待办不变：可用网络下的引擎更新、
拔线后的光睡守卫、书签/批注与晋江入口的 UI 点验。

## 71. UI 坐标契约（2026-11-25，分支 `work/ui-contract`）

所有自绘界面（Home/书架/设置/我的/应用/晋江/微信读书/游戏/弹窗与卡片）现在画在**逻辑设计空间**里，
由渲染器统一映射到面板像素；阅读器正文、图片查看、开机/睡眠/待机画面保持**原生像素**。

- **设计空间**：`lib/GfxRenderer/UiViewport.h`。`DesignSpec` 为空 = 设计尺寸等于本机逻辑尺寸
  （即 100% 时逐像素不变的默认），CPY 主题只在 Read Pico 上显式声明 `684x1216`。
  `SETTINGS.uiScalePercent` 现为 **100..125**；75% 因运行期字面重建会混排字号而暂缓。
- **活动空间**：`Activity::uiLayoutMode()`（默认 `Canvas`），`ActivityManager` 在
  onEnter/loop/render/renderIdle/onExit 安装作用域；`ReaderActivity`、`ImageViewer`、
  `Sleep`、`Standby`、`Boot` 及 `PhotoDemo`/`FontCompare` 返回 `Native`。
- **绘制规则**：所有绘制/度量走 `renderer.getScreenWidth/Height`（当前空间）；物理操作
  (`displayWindow/displayPanelWindow`) 用 `getNativeWidth/Height`；`RoundedClipScope` 保存/恢复原生边。
- **文字**：字号按原生 pt 加载（`Typography::pointsForCurrent`，下限 10pt），不做位图缩放。
- **触摸**：`tapToLogical` 与 FreeInkUI `DeviceContext` 都回映射到当前空间；125% 真手指尚未实测。
- **换缩放必须整帧重画**：渲染器在 viewport 变化时置 full-redraw 请求，渲染循环清屏后再画；
  灰阶页（My/Home/书架）每帧白填 4bpp 画布并清 1-bit 代理，避免上一布局的残影。
- **布局要跟视口走**：记录页头部按真实行高堆叠（`RecordsLayout`），工具抽屉行高按 body 高度压缩，
  统计卡片标题按 chevron 左侧宽度截断；新增固定高度堆叠时照此模式，绘制与命中读同一份布局。
- **验证**：`bash src/ui_viewport/run_ui_viewport_test.sh`；
  模拟器 `pio run -e simulator_readpico` 后 `python3 exp/sim_ui_shots.py --scales 100,125`
  （产物 `artifacts/sim-ui-scale`，需 `CPYOS_SIM_HEADLESS`/`CPYOS_SIM_START_AT`，SD 用
  `CROSSPOINT_SIM_SD`）；实机 `exp/ui_scale_shots.py` + `exp/ui_scale_shots_png.py`；
  滚动说明见 `docs/engineering/ui-coordinate-contract.md`。
- **已知边界**：75% 暂停；125% 真手指触摸未验；`readpico_nightly`/C3 仍走原来的位图/单面路径；
  文件传输入口需要可用 AP 才能截到 125% 页面。
## 88. PDF 引擎兼容模型 v2：只在不兼容时更新（2026-11-24，e4plus 真机已验）

目标：取消“每次重编 app 都让引擎失效”，改为**只有契约变化才要求更新**；旧固件用户也能从滚动
索引拿到“自己兼容类里最新的引擎”；用户看到的是自动续跑的更新流程，而不是“不匹配”报错。

### 88.1 契约（取代 appTag=ELF-SHA 的运行时比较）

`src/pdf/PdfModuleApi.h`（镜像 v2）与 `src/pdf/PdfModuleHost.h`（host 表）是唯一真源：

| 字段 | 值 | 变化条件 |
|---|---|---|
| `version` | 2 | 镜像/头部布局 |
| `abi` | 4 | `PdfModuleOps` 布局或 `pdfmod_entry` 签名（append-only） |
| `hostApi` | 1.0（`(major<<16)|minor`） | host 表新增（minor）或签名改变（major） |
| `layoutKey` | flash `0x7D84634F` / SD `0xEE4B634F` | 固定 VADDR / bss gap 改变 |
| `buildId[32]` | sha256(firmware.elf) | 每次构建；**仅溯源，不参与加载判定** |

`pdf_header::check()` 比较前四项；`layoutKey` 是字面量 + `static_assert` 校验公式，构建脚本
只读字面量。手工刷写（`flash_pdf_xip.py`）仍要求 app/引擎同一 ELF（buildId），设备不要求。

### 88.2 模块不再链接任何 app 符号

`scripts/build_pdf_module.py` 不再生成 20,790 条 `symbol = 0x…`；模块经
`pdfmod_entry(const PdfModuleHost*, PdfModuleOps*)` 拿到宿主服务表，自带运行时胶水
（`src/pdf/PdfModuleGlue.cpp`：operator new/delete、malloc→host heap、nothrow/__throw_*、
CMap/字体缓存 hook；Xtensa 另加 `newlib_glue.c` 提供 `__getreent` 与失败 syscall）。
`PdfDocument.cpp` 在 `CROSSPOINT_PDF_MODULE` 下包含 `PdfModuleHostGlue.h`（heap/日志/文件
shim），不包含 `HalStorage.h/Logging.h/esp_heap_caps.h`。宿主表实现只有一处：
`src/pdf/PdfModuleHostServices.cpp`（flash 与 SD 两个 loader 共用）。

构建：`--layout flash`（Read Pico，`patches/mupdf/prebuilt`）或 `--layout sd`（Plus，RISC-V
MuPDF + picolibc specs）。当前产物：readpico **1,929,200 B**（分区 1,966,080，余 36,880）、
Plus **1,994,384 B**；两者 `nm` 均 **0 个 A/ABS、0 个 UND、无 .tbss**。

★ **XIP 的残余约束（本轮实测）**：flash 引擎仍链接在固定代码段虚拟地址，而
`esp_mmu_map()` 给出的是“当前 app 布局下的第一个空闲指令窗口”。本轮 app 变大后该窗口从
`0x42D30000` 移到 **`0x42D50000`**，旧引擎因此被判 `MapFailed`（屏幕显示“内存错误”）。
已把 `kPdfModuleCodeVaddr` 对齐到 `0x42D50000` 并重编两侧；之后**只改 rodata/版本串重编 app
（buildId 变、契约不变）**，引擎无需重装仍能打开 `/cjk.pdf`。但**app 的 IROM 大幅增长仍可能再
移动该窗口**——这是 flash XIP 的固有约束，不是 v2 契约能消除的；彻底解耦需要把 Read Pico 也改成
PSRAM 载入/可重定位模块（未做）。Plus 的 SD/PSRAM 引擎没有这个约束。

### 88.3 清单 PDFENG2 与滚动发布（旧固件也能取到最新兼容引擎）

`src/pdf/PdfEngineManifest.h` 解析多行索引：

```
PDFENG2
url  size  sha256  engineAbi  hostMajor  hostMinor  layoutKey  engineRev  buildId
```

设备只选 `engineAbi/hostMajor 相等、hostMinor ≤ 本机、layoutKey 相等` 的条目里 `engineRev`
最大的那条；其它兼容类留在索引里不动。`scripts/build_pdf_engine_manifest.py` 生成单条
并用 `--merge-into` 合并（同兼容类替换，其它保留）。默认 URL 指向**滚动索引 release**
（tag `pdf-engine`）：
`…/releases/download/pdf-engine/readpico-manifest-v2.txt` 与 `plus-manifest-v2.txt`；
blob 放各自版本 release（不可变）。Plus 发布流水线在同一 job 构建引擎/资产/清单，并把新条目
合并上传到滚动索引。`site/pdf-engine*` 的 v1 目录已删除（不再用 Pages 托管引擎）。

### 88.4 UX：依赖续跑，不是报错

`PdfReaderActivity::handleLoadFailure()`：对 `Incompatible/NoPartition/BadHeader` 立刻以
子 Activity 打开 `PdfEngineUpdateActivity(returnOnSuccess=true)`；该页静默连上次网络→取索引→
下载→校验→安装，成功后直接 pop，阅读器重开原书原位置。失败/无网才落回卡片
（`STR_PDF_ENGINE_MISMATCH` 已改写为「PDF 引擎需要更新 / PDF engine needs an update」，
`STR_PDF_ENGINE_NOT_FOUND` 改为「PDF 引擎未安装」）；`MapFailed/NoPsram` 仍显示内存错误并
**不**触发下载。未新增 i18n 键（EN blob 仍在 15-bit 上限内）。

### 88.5 验证

- 宿主（全绿）：`test/pdf_engine_manifest`（27 项+变异）、`test/pdf_header_check`（36 项+7 变异，
  新增 hostApi/layoutKey 两条）、`test/pdf_engine_remedy`、`scripts.tests.test_pdf_module`、
  `test_module_symbol_binding`（0 ABS/0 UND）、`test_pdf_engine_publish_gate`（12）、
  `test_pdf_engine_site_gate`（18）、`ports.metalio_plus.test.test_pdf_port`（5）、
  `scripts.tests.test_pdf_module_abi`（7）。
- 构建：`readpico_pdf` Flash 5,579,395 / 5,767,168（96.7%）、RAM 90,640；Plus app
  6,529,760 B（槽 6,684,672）；两台引擎 v2 头部字段与 buildId 已读回核对。
- e4plus 真机（`/dev/cu.usbmodem101`，S31；app0+app1 直写，`Hash of data verified.` ×2）：
  1) 旧 v1 引擎 → `module header rejected` → **自动进入 PdfEngineUpdate**（日志
     `Entering activity: PdfEngineUpdate` + 新滚动 URL），无“不匹配”错误卡；
  2) `putfilefast` 上传新引擎 + `pdfengineinstall /pdfmod.bin` 返回 **0**（`atomic replace`
     回退到原地覆盖）；
  3) 打开 `/cjk.pdf`：`engine loaded from SD` → `opened: pages=1`；
  4) **只重编 app（改 PROJECT_VER，buildId 变、契约不变）并只刷 app0/app1**：引擎不重装，
     再次打开仍 `engine loaded` + `opened: pages=1` —— “只有不兼容才更新”的真机证据。
- readpico 真机（`/dev/cu.usbmodem1101`）：为 `readpico_pdf` 换成分区表 `partitions_readpico_xip.csv`
  （app0 `0x580000` / app1 `0x590000+0x560000` / pdfmod `0xAF0000` / spiffs `0xCD0000`），写入 app0+app1、
  pdfmod、六个数据 blob，全部 `Hash of data verified.`；屏幕确认打开 PDF 正常。
  只重编 app（改一句日志字符串，buildId 变）后引擎未重装，仍能打开 PDF。
- 网络更新：本机 HTTPS 隧道上，设备完成 **清单获取 → 选定 rev=3425/build=3855 → 下载 1,994,384 B**
  （服务器日志 200）；安装半段用更新器同一路径验证：
  `putfilefast` 到 `/.crosspoint/pdf_engine/download.bin` + `pdfengineinstall <该路径>` 返回 **0**，
  打开 PDF `engine loaded from SD` + `opened: pages=1`。**单次 `pdfengineupdate` 从下载直接装完
  未取得一条完整日志**：现场开放 AP 多次开关（设备在 AP 关闭时 `failure=2 NoWifi`），且安装瞬间
  S31 USB-Serial/JTAG 会短暂失联；这一步需要 AP 持续可用时复测。
- ★ **readpico_pdf 的分区表与其它 readpico 环境不同**：XIP 表里 app1 在 **`0x590000`**、pdfmod 在
  `0xAF0000`、spiffs 在 `0xCD0000`。手工刷 app1 时若沿用 7.19 MiB 表的 `0x740000`，5.6 MB 镜像会
  一直写到 `0xC95C10`，**当场覆盖整个 pdfmod 分区**（表现为开机 `image: no header at 00af0000`，
  打开 PDF 走更新）。用 `scripts/flash_pdf_xip.py`，或写 `0x590000`。
- `readpico_pdf` 启动时会读一次 pdfmod 头部并打印
  `[PDFM] image: v2 abi=4 host=1.0 layout=… -> ok` / `compatible=1`（只读，不映射）。
  这是“引擎与固件兼容”的最便宜判据，不必先打开 PDF；若 layout 不符会显示 `LayoutMismatch`。
  另有一条一次性探针曾打印 `mmu free window 0x42d50000`，与 `kPdfModuleCodeVaddr` 一致；
  探针会占用一个 64 KiB 槽且无法 unmap，**已删除**，不要加回启动路径。

## 89. 本地书籍格式标识、CloudZao 已下载资源管理、PDF 引擎入口迁入插件页（2026-11-25，dev 已构建，**未刷机**）

三件 UI 改动的实现位置与判据。共同点是都只动展示层/入口，不动阅读与下载协议。

### 89.1 本地书籍格式标识（书架 + 本地文件管理）

- **唯一格式表**：`src/util/BookFormat.h`（纯头文件）。`badgeFor(name)` 返回
  `EPUB/PDF/FB2/XTC/CBZ/MD/TXT`（大写缩写，不经过 `tr()`，与 `1-bit`/`riscv32` 同类）；
  `isStorePath()` 认 `/WeRead/` 与 `/JJWXC/`，`badgeForLocalPath()` 在两者上返回 nullptr。
  **不要**在两个页面里各写一份扩展名判断——这正是 §77/§34 反复记过的"第二份实现"。
- **书架网格**：`LibraryListActivity::gridSlotFormat[]`（与 `gridSlotSource/Progress` 同寿命，
  只在 entry/epoch 变化时重算），`drawGridBadges()` 在封面左上角画白底+1px 环的胶囊。
  右下进度、左下来源印章、右上 "+N 章" 不动；**来源是 WeRead/JJWXC 的槽位没有格式标**。
- **书架列表**：`buildRows()` 把格式标写进 `ListItem::value`（右对齐，此前该槽空着）。
  只有 `rowFile` 是书格式且 `slotBookPath()` 不是 store 路径时才写。
- **本地文件管理**（`FileBrowserActivity`）：列表右值改为格式标（书格式用大写缩写，
  其余文件用去掉点的大写扩展名），图标网格在单元格右上角画同一标签；
  `formatRowBadge()` 取代旧的 `formatFileExtension()`，一次目录加载算一遍，不在重绘里算。
- **最近阅读**（`RecentBooksActivity`）：同样的 `item.value`，store 路径除外。
- 宿主回归：`scripts/tests/test_book_format.py`（编译真实 FsHelpers 扩展名判断 + 头文件映射，
  钉住 7 种格式、图片/目录/未知扩展名不出标、store 路径被排除）。

### 89.2 CloudZao 资源：已下载状态与删除（Plus）

- `Item::downloaded`（廉价：存在 + 大小，SHA 仍在下载路径里校验）由 `prepareItem()` 在 fetch
  worker 里算好，**渲染时不碰 SD**。值列显示 `STR_DOWNLOADED`（新键 "Downloaded"/"已下载"）。
- **本地记录** `/.crosspoint/cloudzao_resources.txt`（`CZR1` 文本，原子写）：服务端 ack 后会
  把 delivery 从 pending 列表移除，没有这份记录的话，重开页面就再也看不到已下载条目、
  也就无法删除。格式解析/序列化抽在 `plus_resources_record.h`（无 Arduino 依赖），
  宿主测试 `ports/metalio_plus/test/run_plus_resources_record_test.sh`（9 组断言：精确格式、
  往返、坏 magic 整体拒绝、未知类型/不安全路径跳过、条目与字节上限）。
- 页面把记录里不在本次 delivery 中的条目合并进列表（`mergeInstalledIntoItems()`），
  同路径的 delivery 以服务端条目为准；文件已消失的条目在读取时被剪掉并重写记录。
- 删除：点已下载行、长按、左滑共用一个 `InlineConfirm`（默认焦点 Cancel）。删文件后
  book → `library::markLibraryIndexDirty()`；font → `FontInstaller::deleteFamily()`（顺带清
  活动字体设置）+ registry dirty；badge 只删文件。随后 `forgetInstalled()` 抹掉记录。
- 新增 i18n 键 `STR_DOWNLOADED`（EN blob 余量当时 118 B，**加长英文键前先跑 gen_i18n.py**）。
- 文档：`docs/file-formats.md` 新增该记录格式；`ports/metalio_plus/docs/plus-developer-resources.md`
  的"Row 2"段落改为已下载/删除语义。

### 89.3 PDF 引擎入口：插件页置顶行

- `PluginsActivity`（`CROSSPOINT_PLUGIN_RUNTIME`）在 `CROSSPOINT_PDF_XIP` 下把
  「PDF 引擎」作为**第 0 行**（`RowKind::PdfEngine`，`icon_file_32` 文档图标，
  副标题 `MuPDF · XIP` / `MuPDF · SD`），点击 push `PdfEngineUpdateActivity`。
  后面的行顺移一位：rescan=1、check=2、第一个插件=3；`scripts/plugin_back_smoke.py`
  的 e4plus 脚本已从 `ring 2` 改为 `ring 3`（readpico 插件镜像没有 PDF 行，仍为 2）。
- 设置里的那一行**只在没有插件页的镜像上保留**：
  `#if defined(CROSSPOINT_PDF_XIP) && !defined(CROSSPOINT_PLUGIN_RUNTIME)`。
  Plus 永远有插件页；`readpico_pdf`/`readpico_pdf_jjwxc` 没有 `CROSSPOINT_PLUGIN_RUNTIME`，
  所以仍从设置进入（否则就没有入口）。不要为了统一而给 readpico_pdf 打开插件运行时。
- 文档：`docs/engineering/pdf-xip.md`、`ports/metalio_plus/README.md` 的入口说明已改。

### 89.4 构建（本树含其它 agent 未提交的 PDF WIP，数字仅代表当前工作树）

| 目标 | 结果 | RAM | Flash | 产物 |
|---|---|---:|---:|---|
| `readpico_pdf_jjwxc` | SUCCESS | 94,216 B (28.8%) | 5,923,663 / 6,291,456 (94.2%) | `firmware.bin` 5,928,928 B，sha256 `631d5723…6ef2` |
| Plus shell (`CPYOS_PDF=1 CPYOS_SHELL_DEMO=1 …`) | SUCCESS，0 error | — | — | `cpyos_metalio_plus.bin` **6,541,712 B**，sha256 `bbf5af55…df3d` |

- 镜像自证：Plus 里 `MuPDF` / `cloudzao_resources.txt` / `CZR1` / `Downloaded` 各命中；
  readpico_pdf_jjwxc 里 `CZR1`=0（Plus-only 代码没有漏进去）。
- 宿主：`run_plus_resources_record_test.sh`、`scripts/tests/test_book_format.py`、
  `test_settings_icons`、`test_settings_row_mapping`、`test_system_font_pack` 全绿。
- **未刷机**：Read Pico 与 Plus 的真机验收仍需（书架网格/列表看格式标、文件管理器看标签、
  Plus 资源页下载→已下载→删除→重启后仍可删、插件页第一行打开引擎更新）。设备当前由其它
  会话占用于 e4plus 适配，本轮没有写任何槽。
