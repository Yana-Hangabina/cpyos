# 上游 58 提交吸纳 + e4plus 支持对齐（2026-11-23 方案，待审）

> 状态：**调研完成，未实施**。本文是给你审阅的推进计划；你点头后再按 §6 的分批顺序落地。
> 工作位置：`repos/crossmux`，分支 `dev`（HEAD `3d1da1c6`）。上游已 fetch：`upstream/main = 27d54817`。

## 0. 结论先行（TL;DR）

1. **落后 58 个提交**（54 非 merge + 4 merge），分叉点 `a6fd569f`。这 58 个提交**一条都不在**
   `docs/plans/2026-11-08-upstream-*` 的审计范围内（那是更早的 254 提交），条目清单必须重做；
   但旧计划里"clippings 拒绝、2.0.0 排版分阶段、上游 BLE/品牌发布拒绝"等**判断**仍成立。
2. **不整包 merge**（S1）。三方合并实测 **170 个冲突路径**，其中 5 处是架构二选一
   （clippings/BLE、proportional UI、e4plus BSP、SDK pin、发布体系）。推荐 **S2：按主题分批移植**
   （16 吸收 / 15 参考 / 23 跳过），最后用一次**声明 ancestry 的合成 merge** 把 GitHub "behind" 提示清零。
3. **e4plus：保留我们自己的 ESP-IDF 端口，不迁移构建体系**。上游现在能用 PlatformIO
   （pioarduino `61.04.00-RC1` + `esp32-s31-coreboard-1`）构建 e4plus，我们 README 里
   "Arduino core 没有 esp32s31"已过时；但迁移会丢掉 `ports/metalio_plus` 约 58k 行 / 12 个组件
   （PDF XIP-SD、ELF 插件运行时、浏览器、晋江、Web/WebDAV/Calibre、音频/相机/4G、CloudZao OTA）。
   **正确做法：只吸收上游的板级事实（Wi-Fi 策略、触摸队列、关机兜底、SD 1-bit 结论等）与测试范式。**
4. **上游 proportional UI（`57aeb7e5`）不整包合**：它把 2/3 缩放做进每个绘制基元，会改变我们按
   物理像素实现的列带差分、4bpp 覆盖度、scrim 擦墨、圆角楔形恢复；而 CPY 主题
   `hasMainTabs()=true` ⇒ 缩放路径对我们是死代码。只摘 `getAsciiTextInkY` 等小件。
5. **一个硬前置**：EN i18n blob 只剩约 **4 B**（1868 键 / 32,763 B，上限 32,767）。
   任何"新增英文文案"的动作（About SD 容量、生词本、文件扩展名开关、设置分组标题）**必须先解决键预算**，
   否则 `gen_i18n.py` 直接失败。

## 1. 现状与口径（先纠正常见误读）

| 项 | 事实 |
|---|---|
| 我们 | `git log` 846 提交（810 非 merge），2026-10-12 → 11-23 |
| 上游新增 | 54 非 merge + 4 merge，**285 文件，+9,272/−1,703** |
| `a6fd569f..HEAD` 的 2235 文件 diff | **不能当"本地独有工作量"**：上游改的 285 个文件里 **219 个我们也改过**，只有 66 个是上游独有 |
| "清零"定义 | 旧 `2026-11-08-upstream-zeroing-plan.md` 写明：**让 GitHub 的 `behind_by` 归零**；需要把 `upstream/main` 记成祖先 |
| 上一轮"合成 merge" | `237fc040` 就是这种"只记 ancestry、不搬内容"的收口，本次可沿用同一做法并写清口径 |
| 三方合并实测 | `git merge-tree --write-tree HEAD upstream/main` ⇒ **170 冲突路径**；54 个非 merge 提交里仅 8 个完全不碰冲突文件 |

**冲突最重的文件**（双方都改、按上游改动量）：`lib/GfxRenderer/GfxRenderer.{h,cpp}`、
`src/SettingsList.h`、`SettingsActivity.cpp`、`MappedInputManager.cpp`、`BaseTheme.cpp`、
`TtfEpdFont.{h,cpp}`、`PluginCatalogActivity.cpp`、`AboutActivity`、`ChapterHtmlSlimParser.cpp`、
`src/main.cpp`、`lib/I18n/translations/*.yaml`（35 个）。

**我们删除、上游仍在开发的三处**：`src/clippings/**`、`ClipSelectionActivity`、`lib/BlePageTurner/**`（25 文件）。
合并时 `--ours` 丢上游新功能、`--theirs` 复活已废弃子系统 —— 这正是不能整包 merge 的核心原因。

**另一条并列工作线**：`.worktrees/upstream-sync`（`work/upstream-sync` @ `18a5a244`）**不是废弃工作**，
它比公共祖先 `509979ce` 多做了 M2–M6 排版（块级字号、分页/孤行、边框表格、逐词字体/small caps、drop caps）
共 66 提交 / 104 文件，但已落后 dev 572 提交。它不在本次 58 提交范围内，**建议本次先不碰**，
但要在 e4plus/UI 决策里记住"排版还有一条待合线"。

## 2. 三种策略对比与推荐

| | S1 整包 merge | **S2 分批移植（推荐）** | S3 新基线重建 |
|---|---|---|---|
| 清 behind | 直接归 0 | 需末尾一次合成 ancestry merge | 天然 0 |
| 冲突规模 | 170 路径（~60 真代码） | 每批 ≤10 文件 | 重放 20+ 子系统 |
| 被推翻的东西 | clippings/BLE 复活、proportional UI 压我们的列带/AA、Plus BSP 二选一 | 逐项决策 | 同 S2，一次性暴露 |
| 构建风险 | 极高（SDK pin + 新平台包 + env 表） | 中（逐批） | 高 |
| 真机风险 | 高（一次刷全部） | 低（逐批 soak） | 中 |
| 回滚 | 差（单 merge commit） | 好（每批可 revert） | 中 |

**推荐 S2**，理由：本项目纪律是"每批构建 + 宿主 + 真机门禁"；S1 会把 5 个架构二选一压到一次构建上。
"S2 清不掉 behind"的问题用**一次显式记录的合成 ancestry merge** 解决（与 `237fc040` 同法），
并在文档里写明"这表示已逐项处置，而不是全部内容已合入"。

## 3. 逐提交分诊（54 条）

图例：**吸收** = 无冲突且有用；**参考** = 思路/局部实现值得借鉴但需适配；**跳过** = 有明确理由。

### 3.1 §1–18（clipping / 字典 / 旋转 / About / TTF）

| # | 提交 | 主题 | 结论 | 理由 / 适配点 |
|---|---|---|---|---|
| 1 | `5b991713` | clipping 选区到页尾 | 跳过 | `ClipSelectionActivity` 已删（roadmap §3.4） |
| 2 | `aaf50e44` | 查词返回恢复选区 | 参考 | 思路可用于我们的内联选区；需改"子页面前丢弃覆盖层"契约 |
| 3 | `ec17c4ed` | bidi 括号先镜像（UAX#9 L4） | **吸收** | `lib/MiniBidi/minibidi.c` 仅 license 头有差；8 行搬移 |
| 4 | `ecfb2482` | 字典定义缓冲复用 | **吸收** | 改 `htmlToPlainText(std::move(...))`；顺带取 `prepareFont()` 的 RTL 分块 |
| 5 | `308cd522` | 目录"可更新"排前 | 参考 | 依赖我们已移除的兼容字段，需在我们的 `listRequirementsMet` 上重建 |
| 6 | `8503b7fb` | eego A4 截图失败 | 参考 | 改成按实际行宽堆缓冲；与 #43 同一 hunk 一起做 |
| 7 | `45986f29` | "Orient Side Buttons" 设置 | **吸收** | **必须与 #9 成对**，单合会把横屏 CCW 导航翻转 |
| 8 | `5a90f7a0` | 横屏旋转预览 | 跳过 | 被 #9 覆盖；我们的前光面板已重写（文字行） |
| 9 | `5c37b123` | 恢复旋转导航与预览 | **吸收** | 仅取 `MappedInputManager` 半边，与 #7 合并后净效果=现状+侧键独立开关 |
| 10 | `5936f485` | HalDisplay 暴露 controllerName | 参考 | 2 行 accessor；Read Pico 恒 nullptr，只有探板收益 |
| 11 | `bb93a462` | 按键重映射在释放后收尾 | **吸收** | `ButtonRemapActivity` 我们未改，独立干净修复（Golden Rule 13） |
| 12 | `5d731041` | About 显示 SD 容量/已用/空闲 | 参考 | SDK 已有 `getSpace/sdUsedBytes`；**需 3 个新键 → 受 EN blob 限制** |
| 13 | `11767d51` | 持久化一次性目录通告 | 跳过 | 我们已移除 notice 机制 |
| 14 | `e70e3f1a` | 同字重多字号共享 FtFont | 参考 | 思路有价值；我们必须连带 §49.6 预览/阅读预算，需读原文定 |
| 15 | `1646c178` | 生词本历史 | 参考 | 自包含、价值高；需键预算 + 适配短语查询 ctor 与 `HtmlToPlainText`（**先 4 后 15**） |
| 16 | `7050511d` | 字典定义页滑动翻页 | **吸收** | 只加 `reserveReaderMenuTap` 默认参数，legacy/custom 两条分支都传 |
| 17 | `44f78b5e` | touchControllerName 未覆盖分支 | **吸收** | 1 行；补 `Tma525c` 与 `"?"` 兜底 |
| 18 | `ee9449e1` | latin-ext 加组合附加符号 | **吸收** | 1 行；只影响用户自生成的 `.cpfont` |

### 3.2 §19–36（封面 / OPDS / WebDAV / TLS / 断词 / 缓存）

| # | 提交 | 主题 | 结论 | 理由 / 适配点 |
|---|---|---|---|---|
| 19 | `31e4bc57` | classic 空封面文案 | 跳过 | classic Home 在本树不可路由（`usesModernLayout()` 恒 true） |
| 20 | `1d3536f0` | 首页封面极性 | 跳过 | 同上死路径 |
| 21 | `818a1540` | Library 跳过特殊根目录 | 参考 | 我们的 `LibraryBuilder::walk()` 已重写；在 depth==0 跳过 `fonts/dictionaries/sleep`（**保留 `/JJWXC`、`/WeRead`**） |
| 22 | `86bde44f` | 链接复用字典选区 | 跳过 | `ClipSelectionActivity` 已删；`PreserveInk` 无消费者 |
| 23 | `7a67cddb` | SDK 更新（EEGO A4） | 跳过 | gitlink：会覆盖我们 30 文件补丁 |
| 24 | `f8db833f` | 字体下载加日文 | 跳过 | 我们走 FEXT1（`font-extras/`），且 CJK 包已覆盖日语 |
| 25 | `ddd3b1d8` | SDK 更新（字体下载） | 跳过 | 同上 gitlink |
| 26 | `6c18b7a1` | 重新请求 2KB TLS record | 跳过 | `[base]` 已有 `-DHAVE_MAX_FRAGMENT`；wolfSSL 缓冲已在 PSRAM |
| 27 | `8276d518` | 封面网格一次刷新 | 跳过 | 本树无该首页形态 |
| 28 | `9d76fc7b` | WebDAV 拦截凭据文件 | **吸收** | **真实漏洞**：`/CROSSP~1/…`、`/%20.crosspoint/…` 可读 `wifi.json`；同时把 `jjwxc/{cookies,paykey,cachekey}` 纳入白名单 |
| 29 | `36bd50d0` | PageLink href 清零 | **吸收** | 一行 `href{}`；修 section 文件里的未初始化堆字节，无版本号 |
| 30 | `7f04359f` | 去 Niqqud/Harakat 再查词 | 参考 | 需 `CLIX_FOLD_VERSION` 4→5（一次性全库 refold）；收益仅希伯来/阿拉伯 |
| 31 | `4085981b` | EEGO A4 进度条厚度 | 参考 | 需 EEGO 实屏才能定几何 |
| 32 | `b32f907e` | 插件 token 短写保护 | **吸收** | 改用 SDK tmp+`replaceFile`，失败保留旧 token；加 overflow/measureJson 校验 |
| 33 | `d836ed4c` | TTF advance 双重取整 | **吸收** | 先取整再像素 snap 会多舍一次；改分页 ⇒ **必须 bump Section 版本**（与 #40 合并成一次） |
| 34 | `4da7bb90` | 删缓存后首页仍显示封面 | 跳过 | 本树无 `loadRecentCovers` 路径 |
| 35 | `bd37da65` | OPDS 长按 Back 回主菜单 | **吸收** | 一个常量 + 一个条件；与"Back 逐层退"不冲突 |
| 36 | `fd4dbe41` | clipping 同步 Basic auth | 跳过 | 本树无 `src/clippings/`；KOReader 同步已自带 Basic |

### 3.3 §37–54（设置 / 截图 / 弹窗 / 2.0.0 / proportional UI / e4plus）

| # | 提交 | 主题 | 结论 | 理由 / 适配点 |
|---|---|---|---|---|
| 37 | `22c86200` | Controls 设置重排 | 参考 | 分组机制我们已有（`SettingsGroup`+header），只缺 Controls 子组；`PowerButtonInput` 与 Read Pico PMU 状态机冲突，不搬；新组标签受 EN blob 限制 |
| 38 | `e97d992c` | 工具栏末页页码 | 跳过 | 我们无该页码控件；面板窗口由 SDK `ListNav` 驱动 |
| 39 | `0333cbbe` | OPDS 移入 File Transfer | 跳过 | 我们 OPDS 已是 App tile，搬回是产品倒退 |
| 40 | `4b6fdece` | 标题不断词 | **吸收** | 真 bug；需适配我们更长的 `ParsedText` 构造，新增 `headingDepth`，**与 #33 共用一次 Section bump** |
| 41 | `ba04ca5c` | 阅读器底边距 | 跳过 | 边距算法已被我们单行头+波浪页脚重写 |
| 42 | `3a5bfac3` | 文件浏览器显示扩展名开关 | 参考 | 需 **1 个新 EN 键**；还要处理 value 列/`withPreservedExtension` 重命名语义 |
| 43 | `fa17b9ca` | 截图按朝向旋转 | **吸收** | API 齐备、低风险；与 #6 的行缓冲改造一起，覆盖 EPUB/PDF/main 三处截屏 |
| 44 | `1f60c80d` | Web UI Controls 分卡 | 参考 | 在 Controls 卡片内细分；其 JS 依赖我们没有的 `doublePwrBtn` |
| 45 | `20c08611` | optionPopup 滚动 | 参考 | 开窗我们早有；可借 swipe/scroll-by-rows、选中项原子读、safe-area 宽度 |
| 46 | `622e5de9` | CI libpcre3 回退 | **吸收** | 10 行防御，ubuntu-latest 移除包后 cppcheck job 会碎 |
| 47 | `d3e38a89` | 高 DPI 电池样式 | 参考 | CPY 已自绘胶囊；仅"Read Pico 选 Lyra"受益；`BatteryIcon` 整数缩放画法可参考 |
| 48 | `9e53543b` | 2.0.0 release notes | 跳过 | 纯文档，与 CPYOS 版本体系无关 |
| 49 | `410b53a3` | 上游同步 CI 夹具 | 跳过 | 为它们的 proportional UI 服务 |
| 50 | `f52016ea` | Metalio Plus BSP | 跳过整包 | 见 §4；只摘 `HalSha256` 等小件 |
| 51 | `57aeb7e5` | proportional layout / native presentation | 跳过整包 | 见 §4.4；可摘 `getAsciiTextInkY`/`ClipScope`/`scaledUiHit` |
| 52 | `a440f043` | proportional 夹具 | 跳过 | 纯测试适配 |
| 53 | `4ac84e3d` | S31 bring-up 文档 | 跳过 | 文档可作参考 |
| 54 | `27d54817` | Plus 进 Nightly | 跳过 | 发布体系独立（`cpyos-plus-*` + CloudZao） |

**统计**：吸收 16 / 参考 15 / 跳过 23。

## 4. e4plus：上游 BSP vs 我们的 `ports/metalio_plus`

### 4.1 事实校正

- **上游路线技术上已成立**：`platformio.ini` 新增 `[metalio_eink4_plus_hardware]`，
  platform = pioarduino **61.04.00-RC1**（Arduino-ESP32 4 + IDF 6.1），board = `esp32-s31-coreboard-1`，
  `mcu=esp32s31`，`-flto=auto`，extra_scripts（`configure_s31_c.py` / `patch_nimble_s31.py` / `trim_tinyusb.py`），
  且 `.github/workflows/hardware-ci.yml` 的 `build_s31` job 真的构建 + 打包 + `sha256sum --check`。
  ⇒ 我们 `ports/metalio_plus/README.md` 与 `CMakeLists.txt` 里"Arduino core 没有 esp32s31"**已过时**。
- **但迁移不划算**：我们的 Plus 有约 58k 行 / 12 个 IDF 组件是上游没有的
  （PDF XIP-SD、ELF 插件运行时、浏览器、晋江、Web/WebDAV/Calibre、音频/相机/4G、CloudZao OTA），
  迁移＝重写它们，收益只是"构建体系统一"。
- **三处需要自查的风险**：① 我们用 **4-bit SDMMC 40 MHz**，上游明确写"同型号 4-bit 写测试失败，
  保持 1-bit/20 MHz"；② 我们在共享树里**假扮 ReadPico**（`FREEINK_DEVICE_READPICO=1` + 37 处
  `CROSSPOINT_PORT_*`）；③ 上游合并后的最终树**未重新做硬件验收**（文档称验收在"integration refactor 之前"）。

### 4.2 对比摘要（详见调研记录；此处只列结论）

| 维度 | 上游 | 我们 | 建议 |
|---|---|---|---|
| 构建/工具链 | PIO + pioarduino 61.04-RC1 + symlink SDK | 独立 IDF 6.1 工程 | **保留我们**，上游作参考 |
| 板级宏 | 一等公民 `FREEINK_DEVICE_METALIO_EINK4_PLUS` | 冒充 ReadPico + 37 处逃生口 | 中期引入 `CPYOS_PLUS_BOARD`，先集中定义与注释 |
| 分区/打包 | 6.25 MiB 槽、bootloader@0x2000、chip-id 校验 | 6.375 MiB 槽、与数据包一致 | 保留我们；**吸收其分段校验思想** |
| 发布/CI | Plus 进 Nightly + hardware-ci push 级构建 | 自有 tag 触发 CloudZao+Release | **参考**：加 push 级构建 job |
| 显示/刷新 | epdiy 新 pin：4bpp 前后帧 + 8bpp 差分；Fast=reinforced GC16 | vendor epdiy 后端 + 区段刷新/看门狗 | 保留我们；参考"波形失败即失效基准" |
| 触摸 | FT6336U 队列 + 采集时间戳；`discardBufferedTouch()` | 同步轮询，无队列/时间戳 | **吸收**（快赢：切屏丢弃本次接触；队列需 SDK 升级） |
| 电源/关机 | 320 MHz；`powerOff()`→arm expander→GPIO2 深睡兜底 | 固定 320；浅睡已验证；深睡刻意不做 | 参考关机兜底；保留浅睡 |
| 无线电 | nimble `_mem_*` wrap→PSRAM；`PS_NONE`+11b/g/n+15 dBm | 自写 NimBLE HID host；lean init，未关 PS/限协议/功率 | **吸收** Wi-Fi 策略；评估 controller PSRAM |
| USB | `trim_tinyusb.py` 裁 18 对象省 ~49 KB | IDF esp_tinyusb 只编 MSC | 保留我们 |
| UI | proportional + PixelScope + BatteryIcon | CPY 原生高 DPI，版式更成熟 | 只摘机制小件（§4.4） |
| 测试/文档 | 单篇文档 + 可执行契约测试 | 多篇深文档 + 自有脚本 | **参考**其契约测试写法 |

### 4.3 建议动作（按优先级）

**P0（安全/稳定，各 1–2 天）**
1. Wi-Fi 策略：`esp_wifi_set_ps(WIFI_PS_NONE)` + 只开 11b/g/n + `set_max_tx_power(15 dBm)`，
   放在 STA 启动回调（`ports/metalio_plus/compat/WiFi.cpp`）。S31 上这是稳定性/功放的直接风险。
2. 4-bit SD 写压力测试（大文件 + MSC），与上游 1-bit/20 MHz 结论对齐或写下反证；
   文档标注"按单元/批次差异"。
3. 触摸：至少实现"切屏后丢弃本次接触"（不依赖 SDK 升级的等价物），并记录慢帧丢边沿风险。

**P1（体验/内存，参考实现）**
4. `SdCardFontSystem::loadVariantOf()` 共享 FT face（**通用**内存收益，dev 与 Plus 同步）。
5. `HalSha256` 双后端头 + `Logging` 启动守卫。
6. 关机时序兜底（expander 唤醒 → GPIO2 深睡），需一次电池真机。

**P2（工程化）**
7. `cpyos-plus-release.yml` 之外加 push 级 Plus 构建 job；把上游
   `test_metalio_eink4_plus.py` 的三类断言（板标签分段扫描、槽位/镜像尺寸、隔离）移植到我们的校验脚本。
8. 打包/刷写补：bootloader @0x2000、`boot_app0` 覆盖两扇区、bootloader chip-id 校验。
9. 引入 `CPYOS_PLUS_BOARD` 正式宏，逐步减少 `FREEINK_DEVICE_READPICO=1` 的假扮（先只做集中定义）。

**P3（UI，谨慎）**
10. 只吸收 `PixelScope`/`ClipScope`/`scaledUi*`/`BatteryIcon`/`getAsciiTextInkY` 到渲染层，
    **CPY 主题显式 native**；不合 `UiHighDpiProfile::active()` 的主题语义，
    不合 `ReaderToolbarUi` 的常量→函数改造（与我们的单行状态栏冲突）。

**不做**：迁移到 PlatformIO/Arduino；升级 freeink-sdk pin（除非先完成补丁拆分）；
采用上游 6.25 MiB 分区表（会移动我们全部数据包偏移与插件 core 位置）。

### 4.4 为什么 proportional UI 不能"局部合并"

它在 `GfxRenderer::drawPixel/fillRect/drawText` 等**每个绘制基元**里插入 `scaleUiRect`。而我们三层资产
都与"物理像素"绑定：① 列带/局部刷新按**字节差分**算物理包围盒；② 16 级 AA 通过 `plotCoverage`
逐像素合成；③ `fillRectScrim` 是"每 4 像素擦 3 个"的逐像素规则；④ `RoundedClipScope` 保存**角楔形原始位**。
任一层在缩放坐标系下重入都会静默错位（尤其 scrim 与楔形恢复）。且 CPY 主题 `hasMainTabs()=true`
⇒ 缩放路径对我们**永不启用**，收益为零。结论：整包跳过，只摘与缩放无关的小件。

## 5. 前置条件与风险

### 5.1 硬前置（必须在第一批之前解决）

1. **i18n 键预算**：EN blob 32,763/32,767（4 B 余量）。方案二选一（§7 决策 D2）：
   (a) 改 EN 内嵌格式放宽偏移（如 32-bit 偏移或分段表，需改 `gen_i18n.py` + `I18n` 读端）；
   (b) 先清理未用键/合并同义键，腾出 ~200–400 B。
2. **Section 版本协调**：#33 与 #40 都改分页 ⇒ 合并成**一次** bump（按实施时的最新常量＋1，勿手写派生值）。
3. **干净 core 基线**：按 §83 配方确认 core 配置真的进镜像，并用 `SCANSTATS`（<1 s/帧）而不是
   日志安静作为显示链路判据。
4. **构建环境**：每会话独立 `PLATFORMIO_BUILD_CACHE_DIR`；构建前 `pgrep` 查并发（§38）。

### 5.2 风险清单

| # | 风险 | 缓解 |
|---|---|---|
| R1 | base 是合成的，2235 文件 ≠ 本地工作量 | 计划里统一用"258 提交 / 170 冲突路径"口径，不用 2235 估工 |
| R2 | freeink-sdk pin：我们 `d9a1304c` + 37 文件补丁，上游 `c77ef90` | **本次不升级 SDK**；要升先拆分巨补丁（CKV/区段/水波纹/轨道/SD/SecureClient 六块） |
| R3 | 两套 Plus 实现互斥 | 明确保留 `ports/metalio_plus`；上游 env 不启用、不共用 `.pio`/`sdkconfig` |
| R4 | i18n 双轨（35 个 yaml 冲突 + EN blob 上限） | 键预算前置；i18n 只追加；改内容必须重刷数据分区 |
| R5 | 三处"我们删除、上游在开发"（clippings/BLE/ClipSelection） | 逐项跳过并在文档登记，不碰 |
| R6 | 排版 M2–M6 只在 `upstream-sync` worktree | 本次不碰；若先落 proportional UI 再合 M2–M6 会二次改写 Section —— 已决定不落 proportional UI |
| R7 | 发布/分区语义不同 | Plus 发布走 `cpyos-plus-*`；不改 `partitions_readpico.csv` 与 five-pack 流程 |
| R8 | 共享 PlatformIO 包污染（`libesp_app_format.a` 曾致白屏） | 构建只用独立缓存；显示类改动以 `SCANSTATS` 收口 |

## 6. 分批推进计划（你审阅后再执行）

> 每批都独立可回滚；批内按目录合并，避免批量 `git add`。所有批次**不 commit public 树**。

### B0 前置（0.5–1 天）
- 决定并落地 i18n 键预算方案（D2）。
- 记录当前 Section/CLIX/CSS 版本常量的真实值，制定一次 bump 计划。
- 建立"干净 core"构建基线 + `SCANSTATS` 基线数字。

### B1 安全与小修复（2–3 天，几乎零冲突）
`#28` WebDAV 凭据拦截（并纳入 `jjwxc/{cookies,paykey,cachekey}`）、`#29` PageLink 清零、
`#32` 插件 token 短写、`#35` OPDS 长按 Back、`#46` CI libpcre3、`#3` bidi 括号、
`#18` latin-ext 附加符号、`#17` touchControllerName、`#11` 按键重映射释放收尾、
`#43`+`#6` 截图旋转与行缓冲。
- 门禁：`readpico` + `readpico_nosource` SUCCESS；相关宿主测试；若动显示/截屏则跑一次截图回归。

### B2 阅读 / 字典 / 排版（3–5 天）
`#4` 字典缓冲复用（含 `prepareFont` RTL 分块）、`#16` 字典滑动翻页、`#40` 标题不断词、
`#33` TTF advance 取整（**与 #40 共用一次 Section bump**）、`#7`+`#9` 侧键朝向（成对）、
`#21` 库根目录跳过、`#2` 查词返回恢复选区（参考实现）。
- 门禁：全矢量字体抽样（行宽/PDF reflow）、分页缓存一次性重建、`refresh_soak` 36/36。

### B3 功能参考（3–6 天，按价值取舍）
`#15` 生词本历史（高价值，需键预算）、`#14` FtFont 跨字号共享（先读原文再定）、
`#12` About SD 容量、`#10` HalDisplay controllerName、`#5` 目录排序、
`#30` Niqqud/Harakat（fold 4→5）、`#42` 文件扩展名开关（需 1 键）、
`#37`/`#44`/`#45` 设置分组/web 分组/弹窗滚动（参考）、`#31` EEGO 进度条（需实屏）。
- 门禁：i18n pack 重新生成 + **完整刷数据分区**；设置页逐分组目视。

### B4 e4plus 板级对齐（2–4 天）
§4.3 的 P0 三条 + P1 的 `loadVariantOf`/`HalSha256`/关机兜底（关机兜底需电池实机）。
- 门禁：Plus shell 构建 SUCCESS、`plugin_back_smoke.py` PASS、真机一次 Wi-Fi/触摸/关机验收。

### B5 清账（0.5 天）
- 一次**合成 ancestry merge**（`git merge -s ours upstream/main` 或等价，记录说明），
  使 `behind_by` 归零；在本文与 AGENTS.md 登记"已逐项处置、非整包合入"。
- 复核 `git rev-list --count HEAD..upstream/main` = 0（或与上游新的差距）。

### 估算

| 批次 | 内容 | 开发日 |
|---|---|---|
| B0 | 键预算/版本/基线 | 0.5–1 |
| B1 | 安全与小修复 | 2–3 |
| B2 | 阅读/字典/排版 | 3–5 |
| B3 | 功能参考 | 3–6 |
| B4 | e4plus 板级 | 2–4 |
| B5 | 清账 | 0.5 |
| 合计 | | **11–19.5 天**（不含每条真机验收排队） |

## 7. 待你拍板（请逐项打勾/修改）

- **D1 策略**：S2 分批移植 + 末尾合成 ancestry merge ✔/改用 S1/S3？
- **D2 i18n 键预算**：(a) 放宽 EN 内嵌偏移格式（改 `gen_i18n.py`+读端，一次到位）；
  (b) 先清理/合并未用键腾 ~200–400 B（快，但后续还会再紧）。选哪个？
- **D3 e4plus**：确认"保留 IDF 端口 + 吸收 P0/P1 板级细节"，还是希望评估迁移 PlatformIO？
- **D4 proportional UI**：确认整包跳过、只摘小件？
- **D5 排版 M2–M6**：本次不碰 `upstream-sync` 的第二条线（推荐），还是希望并入 B2 之后一起做？
- **D6 清账方式**：接受"合成 ancestry merge（仅归零显示）"，还是要求真实 merge（接受 170 冲突）？
- **D7 真机授权**：哪些批次允许刷 Read Pico / Plus 验证？（设备当前是已发布版本）

## 8. 需要实施前再核对的原文（调研时标为"需读上游 diff"）

1. `e70e3f1a`（FtFont 共享）的 `loadVariantOf/FaceLock` 完整实现，是否兼容我们的流式 SD source 与双预算。
2. `308cd522`（目录排序）三趟流式解析，在我们简化后的过滤器上重建成本。
3. `1646c178`（生词本）`VocabularyStore.cpp` 340 行与 `HtmlToPlainText` 34 行差异，整体移植还是取子集。
4. `20c08611`（弹窗滚动）触摸分支与我们 `OptionPopup::handleInput` 的语义差异。
5. `57aeb7e5` 的 `getAsciiTextInkY` 是否与我们 §19.1 的 `ascender` 对齐重复。
6. 上游合并后最终树是否**重新**做过硬件验收（决定 e4plus 细节可信度）。
7. 我们 4-bit SD 与上游 1-bit/20 MHz 的差异是单元/批次不同还是我们漏测写路径。

---

**附：不做什么（避免后续误读）**
- 不整包 merge `upstream/main`；
- 不升级 `freeink-sdk` pin（本次）；
- 不启用上游 `[metalio_eink4_plus]` PlatformIO env；
- 不合 proportional UI 整包；
- 不照搬上游版本号/README/CHANGELOG/发布 workflow；
- 不把任何隐私/会话/SSID 写入提交或日志。

## 9. 执行记录（2026-11-23）

### 9.1 已拍板的决定

- **D1**：逐项分析后按 S2 分批推进（本文件即执行清单）。
- **D2**：先精简/合并英文词条（保留用户可读性），实测 EN blob 从 4 B 余量提升到 **421 B**；
  新增 2 个键（侧键朝向、SD 卡）后仍有余量，**未启用选项 A（放宽偏移格式）**。
- **D3**：保留现有构建方式；"统一构建（PlatformIO vs IDF）"列为远期目标，同时用于收敛
  `ports/metalio_plus` 与共享代码的重复增量。
- **D4**：proportional scaling **不落实**，仅作为后续参考（`getAsciiTextInkY` 等小件待评估）。
- **D5**：`work/upstream-sync` 的排版增强（M2–M6）已合入 dev，分支与 worktree 已关闭
  （保留归档 tag `archive/upstream-sync-18a5a244`）。
- **D6**：先推进、后记录；本段即记录。
- **D7**：低风险项已累积；**首次刷机前需向用户确认其他 agent 已推进完毕**。

### 9.2 已落地（dev 提交）

| 提交 | 内容 |
|---|---|
| `699e071a` | 低风险批：WebDAV 凭据/Alias、插件 token 原子写、PageLink 清零、OPDS 长按 Back、按键重映射释放收尾、截图按朝向、字典滑动翻页、侧键朝向设置、bidi 括号、库根目录跳过、标题不断词、TTF advance 取整、封面源回退、Pop/Replace 触摸丢弃、EN 文案精简、安装分段上限 |
| `57c550c6` | 排版 M2–M6 合并（块级字号、分页/孤寡行、边框/表格、逐词字体/small caps、drop caps），Section 98/97；修复两处合并造成的重复 `push_back`/`setBlockStyle` |
| `5fe76c58` | 定义文本原位转换（去掉第二份缓冲与堆闸门） |
| `6c1eca29` | 关于页显示存储卡占用；Plus Wi-Fi 采用 S31 profile（`PS_NONE`、11b/g/n、15 dBm） |

构建：`readpico` SUCCESS。宿主回归：M2–M6、reader_line_spacing、token_boundary、
page_bottom_align、section_lut、css_cascade、css_inherit、book_cache_prune、selection_geometry、
selection_hold、quote_anchor、annotation_store(×2)、settings row mapping/icons、serial shadowing 全绿。

### 9.3 仍待办（参考项，按价值排期）

1. ~~脚注选择高亮保墨~~ → 改成**描边高亮**（不新增 renderer 原语，参考文字保持可读），已构建。
2. ~~生词本历史~~ → 已移植 `VocabularyStore`（`/Vocabulary.txt` JSONL），阅读器查词成功后按设置写盘；
   设置 → 阅读 →「保存查词记录」（默认关）。
3. **目录"可更新"排序**、**EEGO 进度条几何**、**Niqqud/Harakat**：参考项，需实屏/语种判断。
4. **e4plus P0/P1 剩余**：SD 4-bit 写压力测试（需真机硬件）、`loadVariantOf` 共享 face、
   关机兜底复测（电池）、打包断言已加。
5. **真机验证**：以上全部只有宿主/构建证据；首次刷机前需用户确认其他 agent 已收尾。

### 9.4 收尾核对（2026-11-23/24）

- **构建**：`readpico` SUCCESS，RAM **90,040 B (27.5%)**、Flash **5,515,070 / 6,684,672 (82.5%)**
  （dev 的 6.375 MiB 表）；`readpico_nosource` SUCCESS；`default`(C3) SUCCESS——C3 先踩到
  §6 的 ROM-libc 守卫，按配方 `cp sdkconfig.default ~/.platformio/packages/…/esp32c3/sdkconfig`
  后通过。
- **宿主回归 17/17 绿**：M2–M6、line spacing、token boundary、bottom align、section LUT、
  CSS cascade/inherit、book cache prune、selection geometry/hold、quote anchor、
  annotation store×2、glyph null base。
- **高风险项**：`loadVariantOf`（FreeType 面共享）已在代码中并修掉"reader 字号变化时
  UI 变体仍指向已 deinit 面"的时序；**必须单独上机验证**（UI 各字号 + 阅读字号切换 +
  设置页预览进出）。回退 = `git revert 9e2fadde 6f66dfb6 ba95c886`。
- **并发提醒**：另一 agent 正在 dev 上修改 `src/activities/reader/ReaderToolbarUi.cpp`（未提交），
  本文件的提交未包含它。另：`c6378339` 因 `git add -A` 误带入该 agent 的
  `ports/metalio_plus/components/arduino_websockets/**` 与 `cpyos_app/CMakeLists.txt`
  （内容保留、归因有误，未做历史改写）。
- **刷机阻塞**：当前只有 `/dev/cu.usbmodem101`，`esptool chip-id` 报 **ESP32-S31**（e4plus，
  归其他 agent），Read Pico 未枚举。**未刷任何设备**；Read Pico 重新接入后再按 §D7 刷
  app0+app1+数据分区并跑 soak。

### 9.5 刷机前最后一次核对（设备仍未接入）

- 数据包已重新生成并与 manifest 一致：pinyin `0xcd0000`、web `0xd26000`、hyphen `0xd60000`、
  i18n `0xdd0000`（354,379 B）、emoji `0xe30000`、core `0xe50000`；spiffs 余 63,630 B；
  `generate_data_manifest.py --check` 通过；`exp/flash_device.sh --dry-run` 的计划与 manifest 一致。
- 构建环境全绿：`readpico`、`readpico_nightly`（RAM 89,096 / 27.2%，Flash 88.6%）、
  `readpico_nosource`、`default`(C3)、`readpico_plugins`、`readpico_pdf`。
- ★ **版本串仍是 `archive/upstream-sync-18a5a244-`**：它被烘进共享的
  `libesp_app_format.a`（历史构建时该 tag 存在）。tag 已改为普通分支
  `archive/upstream-sync-18a5a244`，但共享库只在 core/libs 重建时刷新，本机最后一次
  core 复用未刷新它。**仅影响 About/OTA 版本显示，不影响功能**；CI 干净构建会是正确串。
  共享包已备份到 `artifacts/platformio-recovery/`（lib 与 sdkconfig.crosspoint）。
- 设备：仍只有 `/dev/cu.usbmodem101`（ESP32-S31/e4plus），Read Pico 未枚举；dev 上另一
  agent 的 `ReaderToolbarUi.cpp` 仍未提交。**未刷写。**

### 9.6 模拟器目标的既有缺口（与本轮无关）

`pio run -e simulator_readpico` 的 native 桩还缺多个 dev 专用接口：`HalDisplay` 的
`idlePowerTick/takePanelPushStats/waitForScanIdle`（已在本树用 `#if defined(SIMULATOR)` no-op
修掉，commit `68537a26`），`HalGPIO::wasMultiTouchPinch`、`NetworkStartup` 的 `esp_cpu_get_sp`/`MALLOC_CAP_*`
（已在本树加 SIMULATOR 守卫），还有 `PowerOffActivity` 直接 include `BoardReadPico.h`、
`HalPowerManager::Lock` 的构造签名、`ActivityManager` 的任务转储 API 等。后者是 dev 长期
累积的 native 桩缺口，**不是本轮改动**，要修需要为该外部 simulator 包做一次系统性升级/补丁。
**真机目标不受影响**；本轮到此为止。

### 9.7 查词返回恢复选区（参考项 #2，已构建，已真机验证）

从选区点“查词”进入字典后返回时，若页码未变，阅读器会恢复原来的高亮与动作条
（`selectionRestore_`）；从字典里继续递归查词不受影响；若返回时打开了“整词未命中→
词选择器”分支，则不恢复，避免两个覆盖层同时存在。**真机已验**（见 9.8）：查词未命中后
两次 Back 回到同一页，动作条与原来的词仍高亮；查看词成功定义同理。

### 9.8 真机验收第一轮（2026-11-24，clean HEAD 构建，已刷一槽 + 已验）

用干净 worktree（`.worktrees/flash-head2`，只读 HEAD + 软链 SDK + 拷贝 `src/jjwxc`）构建
`readpico`，`exp/flash_device.sh --skip-data` 写 app0；otadata 未初始化，app0 生效。镜像
`5,521,632 B`，sha256 `1e00d6b3…60ab2`；每次刷写后启动 0 个 `[ERR]`，`refresh_soak.py` 36/36。

**真机抓到并修掉的三处回归/缺陷（都已构建、刷入并复验）：**

1. **设置表行数失配**（`74dc6fe5`）：`entryCount` 仍写 107 之前的值（Read Pico 预留 111，实际 115），
   启动日志 `[SETTINGS] base settings has 115 rows but entryCount reserves 111`；同时两个 append 批次
   涨到 5/6 行，超过 C3 栈上限。把两个批次拆回 ≤4 行（表格顺序不变）、基线上调到 107、删掉合并留下的
   一行重复注释；`test_settings_api_keys.py` 现在 4096 种能力组合全过。复刷后该行日志消失。
2. **CSS 64 KB 门槛让本轮排版增强在真机上全部失效**（`11bf5950`）：书从书库打开时内部堆 ~57 KB，
   原 64 KB 硬门槛直接跳过 CSS 解析，于是边框/底纹、`page-break-before`、`::first-letter` 首字下沉、
   small-caps 这些**纯 CSS 驱动**的效果全部静默消失（不是解析器错）。改成
   `16 KB + 4 B/源字节`、上限仍 64 KB；未知大小时沿用旧门槛。真机日志从
   `Insufficient heap … need 65536` 变成 `Parsed 6 rules from 296 bytes`。
3. **底纹是竖条纹**（`6d4cb119`）：`fillRectShade` 原来画整列高度 1 px 竖线，“浅灰底纹”在 300 PPI
   下像条形码，还切断字形笔画。16 级画布改为直接填目标灰阶；1-bit 页改为点阵（4/3/2/1 周期），
   25% 与别处的 LightGray 抖动一致。真机对比截图：竖条纹 → 细点阵，文字清晰。

**真机验收结果（截图在 `artifacts/verify-20261124/`）：**
- 首页/设置四 tab/阅读器目录照常；新行「侧按键随方向翻转」「保存查词记录/查看生词本」可见可读。
- 版式样例书（串口 `PUTFILE` 推入，验完已删）：M2 标题层级正常；**M4 `page-break-before`
  在第 2 页顶端生效**；**M6 首字下沉跨 3 行且文字绕排**；**small-caps 生效**；M3 边框 + 点阵底纹正常。
- 词典：`PHRASELOOKUP hello` → 定义页；Back 回同一页且动作条恢复（9.7）。
- 关于页、WebDAV、插件排序、侧键朝向、截图横屏方向仍需人工（见 §10 更新）。

**工具侧两个真机事故（都已修，`e496443`，防止再打错设备/进错模式）：**
- `exp/verify_device_packs.py` 在两次读之间重新 glob 端口，把 hyphen 头的 `read-flash` 发给了
  另一台 **ESP32-S31**（e4plus）。现在统一用 `serial_port.find_s3_port()`（esptool 退出码 + 排除
  `ESP32-S31`），显式端口也先验证。
- 串口脚本 open 时 pyserial 默认拉 DTR/RTS；在闪写后的复位窗口打开会把设备顶进 ROM 下载模式
  （`waiting for download`）。新增 `serial_port.open_serial()`，打开后立刻清 DTR/RTS，四个客户端
  （monitor/qcmd/shot/shot_raw）统一使用；另支持 `CPYOS_SERIAL_PORT` 固定已验过的 S3 节点，
  避免每次探测都复位设备。
- 顺带：`CMD:BACK` 在词典两个页面上是空实现，已补 `debugBack`（短 Back 语义），否则主机无法
  走完查词返回链（`7a77ea11`）。

## 10. 交付前人工验收清单（Read Pico）

> 9.8 已完成 1–3 与 4 的 M2/M3/M4/M6 部分、6 的“返回恢复动作条”部分；下面标 ✅ 的已在真机过目，
> 其余需要你的眼睛/手指（或需要电脑/插件素材）。

1. ✅ **刷写/回归**：app0 + `--skip-data` 预检通过，`Hash of data verified.`，启动 0 `[ERR]`，
   `refresh_soak.py` 36/36（2026-11-24，clean HEAD）。
2. ✅ **面板预算**：soak 记录 0 欠载 / 0 Frame failed / 0 未对齐 band。
3. ✅ **截图自查**：首页、设置四 tab、阅读器、词典、版式样例见 `artifacts/verify-20261124/`。
4. ✅/⚠️ **排版 M2–M6**：标题层级、`page-break-before`、首字下沉、small-caps、边框+点阵底纹已过目；
   **仍需你翻一本真实中文书 20 页**，确认没有孤行感、字号跳变与残影观感。
5. **字体共享（高风险）**：设置页进出、切换阅读字号 12→18→12 后，UI 字（标题/列表/状态栏）
   大小与基线一致；阅读正文无跳字号或方框。异常 → `git revert 9e2fadde 6f66dfb6 ba95c886`。
6. ✅/⚠️ **字典**：查词返回后原高亮与动作条恢复（已验）。**仍需你手动**：打开「保存查词记录」
   （当前已恢复为关）→ 选一个 testdict 收录的英文词查一次 → 「查看查词记录」能看到；
   卡根 `Vocabulary.txt` 不出现在书库。
7. **脚注**：带脚注的书，选择脚注时是**描边**而非黑块，参考文字保持可读。
8. **关于页**：出现「存储卡 已用/总量」；显示控制器名来自运行时探测。
9. **WebDAV**（需电脑）：`PROPFIND /` 正常；`PROPFIND /CROSSP~1`、`/%20.crosspoint` 返回 403；
   文件传输页仍可正常上传（`/.crosspoint` 仅挡敏感文件，不是整目录禁止）。
10. **截图方向**：旋转到横屏后截图，BMP 方向与屏幕一致。
11. **侧键朝向**：设置 → 控制 →「侧按键随方向翻转」，横屏翻页方向符合预期。
12. **封面回退**：删除某本书的缓存后回首页，封面应从 EPUB 源重建而非空白。
13. **插件目录**（若已安装）：有更新的插件排在列表最前。
