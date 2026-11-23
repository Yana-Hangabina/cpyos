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
- **修复死瓦片（`0c8ede02`）**：晋江瓦片只按 `ENABLE_CHINESE_VERSION` + PSRAM 编入目录，
  而打开器需要私有组件；没有 `src/jjwxc` 的构建里它点了**毫无反应**。`AppCatalog` 现在在
  构建条目表时剔除「没有实现」的条目（`booksource::active()==nullptr` 的 JJWXC），
  工具页、隐藏应用页与索引映射共用这份表。重刷后工具页已无晋江瓦片，插件瓦片不受影响。
- **PDF 在 e4plus 尚未适配（有证据，不是遗漏）**：`CROSSPOINT_MUPDF` 未定义，
  `PdfReaderActivity.cpp` 整体被 `#if` 掉（空 TU，ELF 中 PDF 符号为 **0**），
  `LibraryBuilder`/`FileBrowserActivity`/`ReaderActivity` 同样按该宏隐藏并拒绝 `.pdf`。
  没有 RISC-V 版 pdfmod，16 MB flash 也已分满；app 槽余量 **663 KB**，而 MuPDF（PDF-only、
  `NO_CJK`、CMaps 走 SD）链接后 **1,697,503 B** ⇒ **放不进镜像**。可行路线只有
  「SD 载入 + PSRAM 执行模块」：IDF 6.1 对 S31 提供 `mmu_hal_map_region`/`esp_mmu_map`
  （含 `MMU_TARGET_PSRAM0`），插件运行器已在 PSRAM 中执行 RISC-V ELF；仍缺 MuPDF 的
  RISC-V 交叉编译、模块固定 vaddr/ABI 移植与 SD 载入器。本轮**未开工**，不要在发布文案里
  宣称 e4plus 支持 PDF。
