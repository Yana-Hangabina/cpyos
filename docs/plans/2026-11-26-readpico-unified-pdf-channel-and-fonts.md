# Read Pico 单一 PDF/XIP 渠道收敛 + 字体分层修复（权威方案）

- 起草：2026-11-25（渠道差异与分区初判）
- 修订：**2026-11-26**（合并 dev 树逐符号实测、core 激活链故障模型、语言字体门、衬线/象棋结论）
- 实施范围：**只在 dev 树 `repos/crossmux`（分支 `dev`）**；完成并验证后同步 public 发 **0.8.1**
- 明确不在本方案内：**ui-contract worktree 的合并**（未完成，留到 0.9.0，见 §9）

本文件是这条线的唯一真源。任何后续执行以本文为准；与本文冲突的旧对话结论一律作废，
冲突点集中记在 §1 的变更记录里，防止再次漂移。

---

## 0. 决策摘要

| 议题 | 结论 |
|---|---|
| Read Pico 正式渠道 | 只保留 `readpico_pdf_jjwxc`；`readpico_jjwxc` 降级为无 PDF 的开发目标，不再出现在发布路径 |
| 0.8.1 是否阻塞 OTA | **不阻塞**。分区表与 pack 偏移不变，app-only 与 app+packs 两种 OTA 都安全 |
| 何时必须网页全刷 | **0.9.0**（换分区表 + ui-contract 合并），以及任何 pack 偏移变化的版本 |
| core 字体 | 继续 spiffs 外置，但**注册不得依赖 SD 释放成功**；缺字必须可见、可修、可验证；命名与下载包分层 |
| 位图字体 | 不是「551 KiB 一把删」。实测 594,458 B 中约 **124.7 KB 完全不可达**、**216.3 KB 仅剩 pack 失败兜底**；serif 与象棋是 live 资产 |
| 衬线标题 | 保留，做编译期精确子集（当前带整段 kana/半角），预计 203 KB → 约 150 KB |
| 象棋棋子字体 | 来源疑似中易黑体、仓库内不可复现；**从 OFL 源重生成 + 补脚本**，不插件化（1.8 KB，且插件 ABI 不能带字体） |
| 超范围语言 | 新增**阻塞式字体门**：字体未就位前不切换语言，系统界面留在上一个确实可读的语言 |
| e4plus | 已有 A/B app OTA，缺组件 OTA；同命名问题；app 余量仅约 143 KB，先回收再谈新功能 |

---

## 1. 变更记录（推翻/修正过的结论）

| # | 曾经的结论 | 现在的结论 | 依据 |
|---|---|---|---|
| C1 | 「0.8.0 public 有 core，所以设备已有 core」 | 发布资产确有 `cjk_core.dat`（`0xF4C000`），**但运行时启用与否是另一件事**；真机 `拟/勾/综` 方框证明链断 | §4 |
| C2 | 「内置位图字体约 551 KiB 可以砍掉换 spiffs」 | 实测该构建内置位图 **594,458 B**，且 `notosans_cjk_*` 早已未链入；逐族判定见 §3.2，其中只有部分可删且必须截图核对 | `.pio/build/readpico_pdf_jjwxc/firmware.elf` nm |
| C3 | 「下次发版应阻塞 OTA 全刷一次」 | **0.8.1 不阻塞**（core 已在现表内，链路修复不动偏移）；阻塞推迟到 0.9.0 换表时 | §8 |
| C4 | 「把 UI-contract rebase 到统一 XIP 基线」 | 移出本方案；ui-contract 的「XIP 塞不下」本身是旧表误判（§2.4） | 用户指示 + 分区数字 |
| C5 | 「旧 NotoSans/Ubuntu 位图是动态国际文字的兜底」 | `kRtlFontId`（ubuntu_12）在 pack 路径下**没有任何 id 回退到它**，是真死重；非汉 UI 覆盖实际来自 `cpyos_ui_ext.def`（438 码位 supplement） | §3.3 |
| C6 | 「扩展字体列表里没有 core」 | 线上 Pages 清单**含** `cjk-core`；当时看到的更可能是 Pages/CDN 旧缓存或同名覆盖造成的显示混乱；仍需 §4.4 的状态页才能定案 | §4.4 / §5 |
| C7 | 「`kRtlFontId`（ubuntu_12）没有任何 id 回退到它 ⇒ 真死重，可删 124,658 B」（= 本表 C5 的结论） | **错。** `main.cpp:1042` 明确 `setFallbackFont(CJK_UI_12_FONT_ID, kRtlFontId)`；它在 `SystemFontPack::addFaceId() → removeFont()` 时被擦除（`GfxRenderer::removeFont` 会 erase 以该 id 为 key 的 fallback 项），**typography::apply() 只重建了 emergency、没重建 RTL** —— 所以它是「活的但被断开」的脸，不是死重。删掉 `ubuntu_12` 会永久消灭阿拉伯/波斯语唯一能画 shaping 结果的字体。**阶段 3 第 2 步作废。** | `src/main.cpp:555-557,1041-1042`、`lib/GfxRenderer/GfxRenderer.h:271-288`、`lib/EpdFont/builtinFonts/ubuntu_12_regular.h:6` 的构建命令（NotoSansArabic + `--additional-intervals 0xFE80,0xFEFC` 等） |
| C8 | 「渲染层不做 shaping，所以阿拉伯/希伯来/波斯必须永久拒绝下载门」（§6.3 与 font-tiers.md 的前提） | **错。** `lib/MiniBidi` 做 UAX#9 **和** `do_shape`（阿拉伯上下文变形 + Lam-Alef 连字）；真正的缺口是 **app0 两片字体一个 presentation form 都没有**（实测 0 个 U+FB50-U+FDFF / U+FE70-U+FEFF），shaping 产物只能由内置 RTL 脸画。⇒ 阿拉伯语的问题不是「要下载」，而是「RTL fallback 链被擦掉」，已在 §15.8 修复；希伯来字母按原样绘制且 app0 覆盖，**不该被拒绝**。 | `lib/MiniBidi/minibidi.h:9,120-143`、`GfxRenderer.cpp:131-160,209` 的 `appendShapedRtlTokens` |
| C9 | 「语言字体门（§6.3）是 0.8.1 要做的功能」 | **前提被实测否定**：编译期覆盖表算出 **36 种语言系统文案缺字均为 0**（app0 的两片字体正是从这 35 套目录子集出来的）。今天没有语言需要「先下载才能读」。门保留为**防漂移闸门**（新增文案带进 app0 没有的码位时，测试立刻红），不是用户流程。 | `scripts/build_language_font_coverage.py --report`、`src/LanguageFontCoverage.h` |

---

## 2. Read Pico 两渠道的实际差异

### 2.1 构建目标差异

相关文件：[platformio.ini:1370](../../platformio.ini)、[platformio.ini:1392](../../platformio.ini)、[platformio.ini:1419](../../platformio.ini)

| 项目 | `readpico_jjwxc` | `readpico_pdf_jjwxc` |
|---|---|---|
| 分区表 | `partitions_readpico.csv` | `partitions_readpico_xip.csv` |
| app0/app1 | 6.375 MiB ×2 | **6.0 MiB ×2**（实测镜像 5,928,928 B，余 **362,528 B**） |
| pdfmod | 无 | 1.875 MiB |
| spiffs | 3.125 MiB @ `0xCD0000` | **2.0 MiB @ `0xDF0000`** |
| MuPDF host / `CROSSPOINT_MUPDF` / `CROSSPOINT_PDF_XIP` | 否 | 是 |
| `CROSSPOINT_SYSTEM_FONT_PACK` + `CROSSPOINT_FONT_PACK_EMBEDDED` | 是 | **是**（继承 `readpico_hardware`，AGENTS.md §43 里「pdf env 取消 SYSTEM/EMBEDDED」的描述已过时） |
| PDF engine manifest URL | 无 | 有 |
| OTA manifest 数据基址 | `0xCD0000` | `0xDF0000` |
| full install 段数 | bootloader/table/app0/app1/spiffs | 额外必须写 pdfmod |
| release workflow 使用 | 否 | 是 |

**关键更正**：两渠道在字体架构上**并没有分叉**（都是 embedded 系统包 + spiffs core），
分叉点是分区偏移、core 是否进 manifest、以及 PDF 资产链路是否完整。

### 2.2 core 是否进 manifest：dev 与 public 已分叉

- dev：[cpyos-release.yml:135](../../.github/workflows/cpyos-release.yml) 仍
  `generate_data_manifest.py --partitions partitions_readpico_xip.csv --no-core`
- public：不带 `--no-core`；0.8.0 release 的 `readpico-packs.txt` 含
  `cjk_core.dat 0x15c000 642887 …`
- [exp/flash_device.sh:49,95](../../../exp/flash_device.sh) 注释仍写「XIP 布局里字体在 app0 内，
  不生成也不读 cjk_core.dat」——**代码路径已经不传 `--no-core`，注释在说谎**
- 代码侧一直会找 core：[SystemCoreFont.h:18](../../src/SystemCoreFont.h) `kPartitionOffset = 0x15C000`

⇒ dev 与 public 用同一张表却生成两套 manifest，是这类「静默少一个包」问题的温床。

### 2.3 nightly target 与 env 漂移

[nightly_targets.py:100](../../scripts/nightly_targets.py) 把 `readpico` target 的
`partitionsCsv` 指到 `partitions_readpico_xip.csv`，但 nightly env 仍是
`readpico_nightly`（继承 `readpico_hardware`，**普通表**）。
即 target 自称 XIP、env 不是 XIP，且 core 角色与偏移对不上。

### 2.4 UI-contract「塞不下」是旧表误判

ui-contract worktree 的 [partitions_readpico_xip.csv:11](../../../crossmux-ui-contract/partitions_readpico_xip.csv)
仍是旧布局 `app0 0x580000 (5,767,168)` / `app1 0x560000` / `pdfmod 0x1E0000` / `spiffs 0x320000 @0xCD0000`。
其文档 [ui-coordinate-contract.md:131](../../../crossmux-ui-contract/docs/engineering/ui-coordinate-contract.md) 记录
`readpico_pdf_jjwxc 5,928,911 B does not fit its 5,767,168 B app0`。

对照：dev 现表 app0 = **6,291,456 B**，同一镜像余 362,528 B。
所以结论是「旧表塞不下」，不是「XIP 塞不下」。ui-contract 合并留到 §9。

---

## 3. 字体与 flash：逐符号实测

### 3.1 测量方法（复跑命令）

```bash
cd repos/crossmux
~/.platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-nm \
    --print-size .pio/build/readpico_pdf_jjwxc/firmware.elf > /tmp/syms.txt
# 按家族求和（bitmaps + glyphs + intervals + kern + groups）
```

### 3.2 内置位图字体实测占用（dev `readpico_pdf_jjwxc`）

| 家族 | 字节 | 绑定的 id | pack 就绪时是否可达 | 判定 |
|---|---:|---|---|---|
| `notoserif_title` | 203,099 | `NOTOSERIF_TITLE_FONT_ID`（[main.cpp:1030](../../src/main.cpp)） | **可达**（`bindPreferred=false`，[font-tiers.md:195](../../docs/engineering/font-tiers.md)） | live 设计资产，见 §6.1 |
| `ubuntu_12` | 124,658 | 仅 `kRtlFontId`（[main.cpp:558,1025,1026](../../src/main.cpp)） | **不可达**（§3.3） | 0.8.1 删除 |
| `notosans_16` | 112,981 | `UI_12_FONT_ID` / `ui18FontFamily`（[UITheme.cpp:39,50](../../src/components/UITheme.cpp)） | 重绑为 vector 面 | 删（保留安全网除外） |
| `notosans_14` | 103,354 | `UI_10_FONT_ID`（[UITheme.cpp:37](../../src/components/UITheme.cpp)） | 重绑 | 删 |
| `notosans_12` | 45,113 | `SMALL_FONT_ID`（[main.cpp:505](../../src/main.cpp)） | 重绑 | **保留**，作 pack 失败安全网 |
| `calculator_18` | 3,426 | 计算器 | 可达 | 不动 |
| `chinese_chess_16` | 1,827 | `CHINESE_CHESS_FONT_ID` | 可达 | 重生成（§6.2） |
| **合计** | **594,458** | | | 回收 341,000 |

`notosans_cjk_*` **未链入**：[all.h:8](../../lib/EpdFont/builtinFonts/all.h) 在
`CROSSPOINT_SYSTEM_FONT_PACK` 分支已排除，注释还写明「embedded 构建里 3,500 字位图没有角色，
C3/spiffs 构建保留它」。因此**这批位图与中文缺字无关**，删它们不会让 `拟/勾/综` 回来，
留着也救不了 core 失败。

### 3.3 `ubuntu_12` 不可达的证据链

1. [main.cpp:1025-1026](../../src/main.cpp)：`insertFont(kRtlFontId, rtlFontFamily)` +
   `setFallbackFont(CJK_UI_12_FONT_ID, kRtlFontId)`。
2. [SystemFontPack.cpp:173-181](../../src/SystemFontPack.cpp) `addFaceId()`：
   `renderer.removeFont(id)` —— 注释明确「removeFont 会清掉指向它的 fallback」。
3. [Typography.cpp:176-190](../../src/Typography.cpp)：随后只把这些 id 的 fallback 重新指到
   `CJK_UI_8_FONT_ID`；emergency 列表里**没有** `kRtlFontId`。
4. 全仓 grep `kRtlFontId` / `0x52544C0C`：仅 main.cpp 那两行，无其它消费者
   （RTL 走的是 `BidiUtils`，与该 font id 无关）。

⇒ 结论：`kRtlFontId` 注册后成为孤儿。真正的非汉 UI 覆盖来自
[UiScriptFont.h](../../src/UiScriptFont.h) 的 `cpyos_ui_ext.def`（Tier 0b，438 码位）。
**这 124,658 B 买不到任何兜底，只会让「谁在兜底」的分析继续出错。**

### 3.4 删除动作的前置证明（不接受「编译过了就算」）

`notosans_14/16` 的「重绑」有两种可能机制（`removeFont`+`insertFont`，或
`setPreferredFont` 重定向，见 [Typography.cpp:165-172](../../src/Typography.cpp)）。
两者对结果的影响不同：前者让位图彻底不可达，后者在某些码位缺失时仍可能回落到原面。

因此 §7 的阶段 3 要求：

1. 先加 `CMD:FONTSTATUS`（§5）打印每个 UI 角色**实际命中的 face 指针/来源**；
2. 真机核对 Home/设置/晋江列表/阅读器/象棋/计算器/浏览器 的 16 级 + 快速翻页两套截图；
3. **每删一族一个独立 commit**，出现回归就单点回退；
4. 只有 `pack 就绪` 状态被证明后，才把 `ubuntu_12` 一并删除。

---

## 4. core 激活链的真实故障模型

### 4.1 三个字的归属（实测 cmap）

| 字体层 | cmap | `拟 U+62DF` | `勾 U+52FE` | `综 U+7EFC` |
|---|---:|---|---|---|
| app0 UI 子集 `CPYOSHanSansSC-UI.ttf` | 1,516 | 缺 | 缺 | 缺 |
| spiffs core `CPYOSHanSansSC-Core.ttf`（3,500 + GB2312-1 + UI 码位） | 3,639 | **有** | **有** | **有** |
| Pages 下载 `CPYOSCJKCore.ttf`（8,105） | 9,031 | **有** | **有** | **有** |

设计意图也印证：[build_ui_font_subset.py:1-25](../../scripts/build_ui_font_subset.py) 说明
Tier 0 覆盖「35 套翻译 + 硬编码 UI 串 + 农历」，**书名正文 Rare 字符由 core 承担**。
所以晋江列表里的中文属于「必须由 core 提供」的动态内容，不该指望 Tier 0。

### 4.2 链路与每一环的失败模式

```text
spiffs cjk_core.dat (CPFZ)
  → SystemCoreFont 读头 + size + CRC
  → releaseToSd() inflate 到 /fonts/CPYOSCJKCore/CPYOSCJKCore.ttf (.tmp → replaceFile)
  → 写 .core-crc sidecar
  → ready() = SD 文件 size 且 .core-crc 匹配
  → SdCardFontSystem 发现该家族并加载 UI 面
  → resolver 才会在 UI 缺字时选它
```

已知可静默失败点：

| 环节 | 位置 | 症状 |
|---|---|---|
| 数据分区没有 core | dev workflow `--no-core`（§2.2） | `[CORE] core carrier missing or invalid (run a full install)` |
| core 可选化 | [verify_device_packs.py:76,166](../../../exp/verify_device_packs.py) 把 core 当可选包；`--skip-data` 不核对 | 「刷写成功」不等于「core 在场」 |
| sidecar 写失败 | [SystemCoreFont.cpp:249](../../src/SystemCoreFont.cpp) **未检查返回值** | 日志已打「released」，下次 `ready()` 仍 false；反复 `installed core CRC marker is missing or stale` |
| SD 不可用/空间不足/替换失败 | `releaseToSd()` | 只有 TTF、没有 sidecar → 判 not ready |
| 未注册 supplement | [SdCardFontSystem.cpp:970](../../src/SdCardFontSystem.cpp) 只在 `ready()` 时加入 | 缺 `font supplements: N families … UI roles` |
| UI 面加载失败 | [SdCardFontSystem.cpp:1079](../../src/SdCardFontSystem.cpp) | `font supplement …: UI face failed` |

### 4.3 结构性修法（0.8.1）

1. **注册与 SD 解耦**：core 面直接以 spiffs 分区为流式源注册
   （照 [SystemFontPack.cpp:160-171](../../src/SystemFontPack.cpp) 的 `readSource`，
   它已同时支持文件与分区），SD 释放降级为「让字体选择器能看到该家族」的附加动作。
   顺带去掉 `StorageLock` 的 SD 竞争面。
2. **自证文件名**：`/fonts/CPYOSCore3500/core-<crc8>.ttf`，让「存在」等价于「正确」，
   消灭 sidecar 这个可失败写入，也顺手解决 §5 的同名覆盖。
3. **写完即回读校验**，任何一步失败都记录可 grep 的 `reason=`。
4. **不可用时必须响**：完整安装后 core 仍不可用 → 进入 §7 的字体状态/下载门，
   不允许继续静默画方框。
5. **工具闸门**（§7 阶段 1）。

---

## 5. core 命名分层（消灭同名覆盖）

现状冲突：spiffs 小包与 FontExtras 大包**同名同路径**。

```cpp
// SystemCoreFont.h
kFamilyName = "CPYOSCJKCore";  kTtfPath = "/fonts/CPYOSCJKCore/CPYOSCJKCore.ttf";
```
```json
// font-extras/packs.json
{"id":"cjk-core","family":"CPYOSCJKCore","file":"CPYOSCJKCore.ttf", size≈2553580}
```

后果：用户下载 8,105 → 下次开机 `releaseToSd()` 见 CRC 不符 → 覆盖回 3,500 →
用户认为「下载没生效」。**这不是显示问题，是数据互相踩踏。**

目标分层：

| 层 | family | 位置 | 来源 | 用户可见 |
|---|---|---|---|---|
| Tier 0 | `CPYOSHanSansSC-UI`（内部 id，不暴露） | app0 `cpyos_han_sans.def` | 内置 | 否 |
| Tier 0b | `CPYOSWorldScripts-UI` | app0 `cpyos_ui_ext.def`（438 码位） | 内置 | 否 |
| Tier 1 | `CPYOSCore3500` | spiffs carrier → `/fonts/CPYOSCore3500/core-<crc8>.ttf` | 完整安装自带 | 静默管理 |
| Tier 2 | `CPYOSCore8105` | FontExtras `cjk-core-8105` | 用户/门下载 | 是 |
| Tier 3 | `CPYOSCJK` / `CPYOSWorld` / emoji | FontExtras | 用户下载 | 是 |

规则：

- 旧设备上已存在的 `/fonts/CPYOSCJKCore/**` 一次性迁移或忽略，**自动层永不覆盖非本 carrier 文件**；
- 阅读字体优先级：用户所选 → `CPYOSCore8105` → `CPYOSCore3500` → Tier 0；
- 缺字提示：Tier 1 不足才提 Tier 2；Tier 2 已装不再重复提示；
- FontExtras 清单升 **`manifest-v2.txt`**，并在页面上显示当前缓存清单版本
  （同时解决 Pages/CDN 旧缓存命中，见 C6）。

---

## 6. 三个专题结论

### 6.1 衬线标题：保留，但可做编译期精确子集

[build-title-serif-font.sh](../../lib/EpdFont/scripts/build-title-serif-font.sh) 现状：
源是 `Noto Serif SC Bold`（OFL，vendored，LICENSE 在 `scripts/LICENSE.NotoSerifSC.txt`），
`fontTools.subset --text-file=cn_title_chars.txt
--unicodes="U+0020-007E,U+00A0-00FF,U+2010-2026,U+3000-303F,U+FF00-FF9F,U+FFA1-FFEF,U+FFFD"`。

实测 795 字形 / 191,467 B bitmaps ⇒ 平均 241 B/字形，23 px、2-bit、未压缩。

CPY 的标题串里不会出现半角片假名（`U+FF61-FF9F`）与全角假名区，
因此可按「真实调用站点 + 35 套 `*_TITLE` + 书名常用标点」重导码位表：

| 动作 | 预期收益 |
|---|---:|
| 去掉 `U+FF00-FF9F,U+FFA1-FFEF` 中未使用部分（约 200 码位） | ≈ −48 KB |
| 收窄 `U+2010-2026` 到实际用到的破折号/省略号 | ≈ −5 KB |
| 保留 ASCII/Latin-1/CJK 标点/`cn_title_chars.txt` | — |
| **合计** | **203,099 → 约 150,000 B，零视觉变化** |

再省只有两条路，都属产品决策、不进 0.8.1：

- **1-bit 渲染**（约 −50%）：16 级页面上的标题会变锯齿，与 §45/§51 的 AA 方向相反，不建议；
- **改走 vector face**（省 flash、多花一份 PSRAM + 首次光栅化）：若 0.9.0 需要 app 余量再测，
  必须核对 48 px 标题的视觉重量与基线不变。

### 6.2 象棋棋子字体：不是我们的，但不能靠插件化解决

[chinese_chess_16.h:1-6](../../lib/EpdFont/builtinFonts/chinese_chess_16.h) 头部命令：

```
fontconvert.py chinese_chess_16 16 /tmp/sthei_chess_subset.ttf --2bit --compress
  --additional-intervals 0x4ED5 … 0x9A6C      （15 个 interval：14 个汉字 + U+007C）
```

- `sthei` 指向中易黑体系列；仓库内**没有该源、没有 LICENSE、没有任何 builder 提到 `sthei`**
  （`lib/EpdFont/scripts/` 只有 title / calculator / cn-builtin 三个 builder）。
- 对开源固件这是两个独立问题：**再分发授权不明** + **不可复现**。

「塞进象棋插件」不成立：

1. Plus 确实把游戏外置成 ELF 插件
   （[CMakeLists.txt:30-32](../../ports/metalio_plus/components/cpyos_app/CMakeLists.txt) 排除
   `2048|sokoban|gomoku|minesweeper|sudoku|chinese-chess`）；
2. 但插件 ABI 只有 `draw_text(x,y,font,text,black)` / `text_width(font,…)`
   （[cpyos_plugin_api.h:123-124](../../src/plugins/cpyos_plugin_api.h)）——
   **没有注册字体的入口**，插件只能用固件已注册的 id；为 1.8 KB 增加一类字体注册 ABI
   是明显的负收益；
3. 1,827 B 对 app0 余量没有影响。

正确处置：

- 从已 vendor 的 OFL 源（`lib/EpdFont/source/NotoSansSC` 或 `NotoSerifSC`）重生成同一组码位；
- 提交 `lib/EpdFont/scripts/build-chess-font.sh` 使产物可复现；
- 真机棋盘截图 A/B 确认笔画粗细、圆形棋子框内居中与 `getTextWidth/Height` 未变；
- 顺带把 `ChineseChessGameActivity` 用到的 `NOTOSERIF_16` / `NOTOSANS_16`
  （现均指向 vector 面）纳入 §3.4 的回归。

### 6.3 语言字体门（阻塞式）

**触发**：

- 用户在 [LanguageSelectActivity](../../src/activities/settings/LanguageSelectActivity.cpp) 选了
  「静态翻译码位无法被已装面覆盖」的语言；
- 或开机恢复设置后发现当前语言已不可覆盖（旧设备/删了字体/数据包被回退）。

**核心不变量**：**字体没装好之前不切换语言。** `SETTINGS.language` 只在字体装好并通过校验后才写，
所以系统界面始终停留在「上一个确实能读的语言」，门本身不可能变方框。

流程：

```text
选中目标语言
  ├─ 覆盖表判定 OK → 正常应用
  └─ 覆盖不足 → FontExtrasActivity(Purpose::LanguageGate)   ← 阻塞
        文案用「当前语言」绘制
        目标语言只显示拉丁/ISO 名 + 语言码（它的原生名正是画不出的那个东西）
        动作只有三个：连接 Wi-Fi / 下载字体 / 改用 中文 或 English
        Back 与 Confirm 都不能回到系统界面；下载失败回到同一页
        下载+校验成功 → 写 SETTINGS.language → I18N.setLanguage() → typography::apply() → 回设置页
        pendingLanguage 单独持久化，重启后若仍未覆盖 → 重新进门
```

**必须诚实排除的语言**：阿拉伯语 / 希伯来语 / 波斯语还需要 GSUB 连字与 bidi shaping，
本项目渲染层不做 shaping（§59 已记录区域指示符不会合成旗帜）。装完字体只会得到
「孤立形式的字母」，不是可用排版。→ 这些语言继续走现有 `STR_NOT_AVAILABLE` 拒绝路径，
**不进字体门**。门只用于「字体是唯一缺口」的语言（越南语、捷克/波兰/斯洛伐克、土耳其、
西里尔系、匈牙利、葡语变音等）。这条区分必须写进代码注释，否则下一个人会以为
装了 `CPYOSWorldScripts` 就支持阿拉伯语。

**编译期覆盖表（门的数据来源，不做运行时全量扫描）**：扩
[build_ui_font_subset.py](../../scripts/build_ui_font_subset.py)：

- 逐语言收集该翻译目录 + 该语言相关的日期/农历/单位动态码位；
- 与 Tier 0 / Tier 0b / Tier 1 / FontExtras 各包 cmap 求差；
- 产出 `src/LanguageFontCoverage.h`：每语言一个位掩码
  （`NEED_CORE | NEED_WORLD_SCRIPT | NEED_SHAPING | UNFIXABLE`）+ 缺失码位数；
- `--check` 断言：EN/ZH 必须 0 缺失；任何 `UNFIXABLE` 语言在选择列表里必须被拒绝；
- 宿主测试含变异步骤（例如抹掉某语言的 world-script 依赖必须变红）。

**i18n 容量红线**：EN blob 有 15-bit 偏移上限（历史上加文案曾触发
`blob size exceeds 15-bit offset limit`，AGENTS.md §65）。本方案新增键较多，
**每个新键先跑 `gen_i18n.py` 看余量**，必要时缩短文案或复用现有键。

### 6.4 字体状态页（把「装没装上」变成可查询事实）

设置 → 阅读 → 扩展字体 顶部固定状态区，同时提供 `CMD:FONTSTATUS` 读取：

```text
Tier0 UI subset      app0  OK 1516
Tier0b UI scripts     app0  OK 438
Tier1 core 3500       carrier OK · partition-registered OK · supplements 3 sizes
Tier2 core 8105       installed / 未安装
emoji                 SD / partition / 未安装
serif title           embedded 795 glyphs
roles: SMALL=vector12 UI_10=vector14 UI_12=vector16 TITLE=serif-bitmap RTL=(none)
```

（15.20 之后：core 那一行的 tier 取自载体自己的标签 `Status.tier`，不再由大小反推；
`partition-registered` 必须读 `Status.faceInUse` 而不是 `ready()` —— 后者在「卡上有一张
更大的脸」时是 false，用它做这一页会正好在 15.19 的场景上撒谎。）

最后一行的 `RTL=(none)` 就是 §3.3 的直接证据；这一页存在的意义是让 C1/C5 这类
「我们以为生效其实没生效」的问题在 30 秒内可判定，而不是靠猜。

---

## 7. 执行计划（按阶段，每阶段独立可验证）

### 阶段 1 —— 闸门与事实（0.8.1，最先做）

1. dev workflow 去掉 `--no-core`；
2. `generate_data_manifest.py`：目标固件定义了 `CROSSPOINT_SYSTEM_FONT_PACK` 却无 core → **硬失败**；
3. `verify_device_packs.py`：manifest 里出现的包一律必核对（core 从「可选」改「必需」）；
4. `flash_device.sh --skip-data`：设备缺 core 时拒绝（`--allow-stale-data` 留给调试）；
5. 修 `flash_device.sh` 过时注释；修 `nightly_targets.py` 的 XIP/`readpico_nightly` 漂移；
6. `readpico_pdf_jjwxc` 成为唯一发布目标；文档/AGENTS/`private-book-source.md`/
   `metalio-eink4-plus-gaps.md` 同步，删除 `readpico_jjwxc` 的发布路径描述；
7. CI 断言：release 镜像必含 PDF 符号、`readpico-packs.txt` 必含 core、`SHA256SUMS` 必含 `cjk_core.dat`。

**产出**：任何人再问「core 到底有没有进包」，命令能回答，不靠读人。

### 阶段 2 —— core 链正确性（0.8.1）

1. ~~分区流式注册（不依赖 SD）~~ → **这条按字面做会崩，见 15.15**：渲染任务栈在 PSRAM，
   而 `esp_partition_read` 会关 cache ⇒ IDF 断言复位（AGENTS.md §43 已在本板上实测过一次）。
   安全形态只有一个：**主任务内**把载体 inflate 进 PSRAM，再 `addResidentSource`，
   且只在 SD 释放失败时兜底；
2. ~~自证文件名 `core-<crc8>.ttf`，废弃 `.core-crc` sidecar~~ → **15.7 用「写后回读 +
   CRC 标记自愈 + 内容校验」取代了文件名自证**（名字保持 `CPYOSCJKCore.ttf`，
   因为与 Pages 包同名正是「下载即覆盖升级」的语义，见 15.14）；
3. ~~命名分层（§5）+ 旧 `CPYOSCJKCore` 路径迁移/忽略~~ → **载体文件已按 tier 分层
   （`cjk_core_<tier>.dat`，15.9）；SD 目录不改名，见 15.14 与 §13 第 5 条**；
4. `FontExtras` 清单升 `manifest-v2.txt`；
5. 字体状态页 + `CMD:FONTSTATUS`；
6. core 不可用时开机进入字体门，不再静默方框；
7. 宿主测试：carrier 缺失/CRC 不符/只刷 app/用户装 8105 后不被覆盖（含变异）。

### 阶段 3 —— flash 回收（0.8.1，逐族独立 commit）

★ **§3.2/§3.3 的可达性判定方法已被 C7 证伪，整个阶段先停下重做。**
原方法只看「源码里有没有引用这个符号」，而内置位图脸是**通过 fallback/preferred 图**
被使用的：`main.cpp` 把 `ubuntu_12` 接成 `CJK_UI_12` 的后备，`UITheme.cpp:37-51` 把
`notosans_14/16` 接成 UI_10/UI_12/UI_18 的实体 —— 符号名层面全都「无引用」。

修订后的做法（顺序不能颠倒）：

1. **先让设备自己报告字体图**：新增 `CMD:FONTGRAPH`，遍历 `getFontMap()` /
   `fallbackFontMap_` / `supplementalFontMap_` / preferred 绑定，打印「每个 id 的实际可达链」。
   只有这份运行时输出才算 §3.4 的前置证明；grep 不再算证据。
2. 逐族判「在**每个出货配置**里都不可达」才允许删（readpico pack / 非 pack / C3 / Plus 四个配置
   的 `#if` 分支不同，`UITheme.cpp:36-45` 就是一例）。
3. `notoserif_title` 子集重导（约 −50 KB，§6.1）—— 这条不受影响，纯编译期数据。
4. `chinese_chess_16` 从 OFL 源重生成 + `build-chess-font.sh` 入库（§6.2）—— 需要真机棋盘 A/B，
   设备现在归 ui-contract 使用，**排到设备空窗**。
5. 目标余量在 1–2 步出结果前不写数字（原「≈703,000 B」是建立在 C5 错判上的推算）。

### 阶段 4 —— 语言字体门（按 C9 降级为「防漂移闸门 + 条件实现」）

已完成（§15.8）：编译期覆盖表 `src/LanguageFontCoverage.h` + 生成器 + 18 项宿主检查
（含枚举顺序对齐 `I18nKeys.h`、逐位重算、编译期 `constexpr` 断言、4 个变异）。

实测结论：**36 种语言的系统文案缺字都是 0**，`gateNeeded()` 全为 false —— 今天没有语言
需要「先下载才能读」。因此下面 1–5 是**条件步骤**，只有当覆盖表出现非零行、或用户明确
要求为动态内容（书名/作者/文件名/SSID）加门时才做：

1. ~~编译期覆盖表 + 宿主测试~~ → 已做，并把 `--check` 接进 CI（与 `gen_i18n.py` 同批）；
2. `Purpose::LanguageGate` 模态页（Wi-Fi 未连时先静默连已保存网络，失败再走 Wi-Fi 页）；
3. `pendingLanguage` 持久化（字体没装好之前不写 `SETTINGS.language`，这条不变量照旧）；
4. 只把 `kNeedsShapingFace`（阿拉伯/波斯）列为「下载不解决」，**希伯来语不再列为不可用**（C8）；
5. 真机验证改判：越南语/俄语**无需**闭环验证（app0 自足），改为验证阿拉伯语在修好 RTL 链后
   确实出字（§15.8 的设备侧判据）。

### 阶段 5 —— PDF 资产与引擎闭环（0.8.1 或 0.8.2）

1. `readpico-pdf-assets.bin` + `readpico-pdf-assets.txt` 进 release 资产；
2. `CPYOS_PDF_ASSETS_MANIFEST_URL`；
3. [PdfAssetDownload.cpp:5](../../src/pdf/PdfAssetDownload.cpp) 由占位改真实现
   （下载到 SD `.part` → size+SHA+sfnt 校验 → `replaceFile` → 原子展开
   `font_pack.dat` / `cmaps/`）；
4. **移除 app1 asset carrier 依赖**：双 OTA 会覆盖 app1，
   [PdfAssets.cpp `installFromApp1()`](../../src/pdf/PdfAssets.cpp) 的 readpico 分支注定漂移；
5. Plus 侧同样版本化：`plus-pdf-assets.txt` / `plus-pdf-assets.bin`
   （现在只有「开机展开」，没有「发现 bundle 版本变化并更新」）。

### 阶段 6 —— e4plus 组件 OTA

1. `plus-packs.txt`（含 core），复用 Read Pico 的 pack manifest 语义；
2. `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` + 新 app `esp_ota_mark_app_valid_cancel_rollback()`；
3. 抽共享组件更新器（不要复制两份）：
   ```text
   src/network/ComponentUpdater.{h,cpp}
   src/network/DataPackUpdater.{h,cpp}
   src/pdf/PdfEngineUpdate.{h,cpp}
   src/pdf/PdfAssetsUpdate.{h,cpp}
   ```
4. Plus 的位图可达性需**单独实测**（它不是 embedded-pack 构建，§3.2 的判定不能直接搬用）；
5. CI 硬门：`cpyos_metalio_plus.bin ≤ 6.375 MiB − 128 KiB`（当前 6,541,712 B，余约 143 KB，太薄）。

### 阶段 7 —— 0.9.0（换表 + ui-contract，一次全刷）

见 §9。

---

## 8. 发版与 OTA 门策（修正版）

### 8.1 0.8.1：**不阻塞 OTA**

理由：core 已经在当前 XIP 表的 2.0 MiB spiffs 内（`0xDF0000 + 0x15C000 = 0xF4C000`，
与 0.8.0 的 install manifest 一致）。本方案阶段 1-5 **不改分区表、不改 pack 偏移**，
所以：

- 0.8.0 → 0.8.1 可走普通 OTA（清单仍带 app0/app1 + 六个 pack）；
- **像用户这台 core 从未落地的设备，正是靠这次 OTA 把 core 补齐**；
- 阶段 3 的回收让 app 余量变宽，但表不变。

因此 0.8.1 的 release notes 写「支持 OTA 升级；若升级后仍缺字，请用官网完整安装一次」，
而不是强制全刷。

### 8.1a 语言包差异的实测口径（2026-11-26，别再用「键数没变」当直觉）

比较两个版本的 `build/i18n_pack.dat` 头部即可判定升级要求（JILP v2）：

```bash
python3 - <<'EOF'
import struct, pathlib, hashlib
def head(p):
    d = pathlib.Path(p).read_bytes()
    magic, ver, hsize, flags, keys, ksig, langs, esize, ioff, icrc, hcrc, total, csig = \
        struct.unpack_from("<4sBBHIIHHIIIII", d, 0)
    return magic.decode(), ver, keys, langs, f"{ksig:08x}", f"{csig:08x}", len(d), hashlib.sha256(d).hexdigest()[:16]
print(head("build/i18n_pack.dat"))
EOF
```

实测（本机 2026-11-26）：

| 来源 | keys | langs | keySig | contentSig | size | sha |
|---|---:|---:|---|---|---:|---|
| dev 工作树 | 1878 | 34 | `1fcefd28` | `85e0e972` | 354,379 | `1ee1706a7878` |
| public 0.8.0 构建 | 1877 | 34 | `a4360735` | `438febe6` | 354,379 | `a09e451d7fd8` |

⇒ 0.8.1 的语言包与 0.8.0 **不同**（键数 +1、内容签名不同）。这不是「要全刷」的信号，
而是「**OTA 清单必须带上 i18n 包**」的信号：只刷 app 的升级会让 33 种语言被判
`built for a different number of keys` 而回退英文（§29.1 同一个坑的正面用例）。
`package_nightly_target.py` 的数据资产里确有 i18n，`verify_release_artifacts.py`
比对 size+sha，所以这条已成立 —— 但每次发版都要重新跑上面的头部对比，
**格式（version）变了才是全刷条件，内容变只是必须随包发布。**

### 8.2 0.9.0：**必须阻塞 OTA、要求网页全刷**

换分区表时（§9）app0/app1/pdfmod/spiffs 基址全变，`readpico-packs.txt` 偏移全变，
OTA 客户端无法安全跨这种布局迁移（尤其 pdfmod 与 spiffs base 同时移动）。

发版时必须：

- `build_cpyos_release.py --full-install-only`；
- 不生成 `manifest-upgrade.json` / `manifest-app.json` / `readpico-ota.json`；
- 官网只显示完整安装/网页刷机；
- release notes 明确「本版本改变分区布局，必须网页完整刷机一次，之后恢复普通 OTA」；
- 沿用 §69.3 的规则：`flash_metalio_plus.py` / `flash_device.sh` 不得静默只写 app。

### 8.3 通用阻塞判据（照 §70.3，任何版本都适用）

必须完整安装：分区表/app 槽/spiffs 基址或大小变、pdfmod 布局变、core 包格式或偏移不兼容、
eFuse/secure boot 策略变、目标槽装不下、i18n 键集合变化却不带数据包。
可以 OTA：只改 app 代码；pack 格式与偏移兼容且清单带上；引擎 ABI/layout 不变。

### 8.4 e4plus 单独判断

只要仍用 `partitions_plus_ota.csv` 且 app ≤6.375 MiB，**不需要因布局变化阻塞**；
CloudZao 继续只写 app，GitHub/Pages 组件清单负责 packs/engine/assets，
首次安装仍必须官网完整包（§69.4 的边界不变）。

---

## 9. 分区表规划（留给 0.9.0，与 ui-contract 同时换）

### 9.1 目标表（Read Pico）

```text
nvs      0x009000 0x005000
otadata  0x00E000 0x002000
app0     0x010000 0x5C0000   5.75 MiB
app1     0x5D0000 0x5C0000   5.75 MiB
pdfmod   0xB90000 0x1E0000   1.875 MiB
spiffs   0xD70000 0x280000   2.5 MiB
coredump 0xFF0000 0x010000   → 正好 16 MiB
```

成立前提（缺一不可，否则退 9.2）：

- app 镜像 ≤ `6,029,312 − 100,000`：阶段 3 回收后当前代码约 5.59 MB，给 ui-contract 约 370 KB 预算；
- spiffs 2.0 → 2.5 MiB，pack 尾部自由 **28,857 → 约 553,145 B**；
- ★ 但 **2.5 MiB 装不下 8,105 载体**：打包后需要 3,006,464 B（见 15.16）。
  2.5 MiB 只是「让 3,500 档有增长余地」，不是「能让 readpico 自带全字库」。

### 9.2 回退表

```text
app0     0x010000 0x5E0000   5.875 MiB
app1     0x5F0000 0x5E0000   5.875 MiB
pdfmod   0xBD0000 0x1E0000   1.875 MiB
spiffs   0xDB0000 0x240000   2.25 MiB
```

→ spiffs 自由约 291,000 B，app 槽比现表还小 128 KiB。选它就必须把
「回收后镜像 ≤5.95 MB」当硬门。

### 9.3 当前 pack 预算（解释为什么 2.0 MiB 太紧）

```text
pinyin   349,500 @ 0x000000
web      124,263 @ 0x056000
hyphen   351,756 @ 0x090000
i18n     354,379 @ 0x0E6000
emoji    126,544 @ 0x13D000
core     642,887 @ 0x15C000   → 止于 2,068,295
spiffs   2,097,152           → 自由 28,857
```

任何 i18n 增长（一个键 × 33 语言约 +230 B）、core 重生成、对齐变化都可能炸包。

### 9.4 明确不做

- **不用** `app 6.0 ×2 + spiffs 2.0` 长期迭代（28,857 B 余量太脆）；
- **不把 Read Pico 改成 SD/PSRAM 引擎**：8 MB PSRAM 下会回到 §7/§49 那类
  PSRAM 见底导致的崩溃与性能问题，XIP 是正确妥协；
- **不把 e4plus 改成 XIP**：16 MB PSRAM 下 SD 引擎更合适。

### 9.5 e4plus 表

保持 `partitions_plus_ota.csv`（`app0/app1 0x660000 ×2`、`spiffs 0x320000 @0xCD0000`），
只加 CI 容量硬门与 §3 的可达性实测。若回收后仍逼近上限，再单独立项换表。

### 9.6 共享代码纪律

共享层每加一个 HAL 方法，Plus compat 必须同步补桩
（§67.2 的 `getControllerName()` 已打穿一次 Plus 构建）。
写进工程文档，并在 `scripts/run_host_tests.sh` 加一条静态检查。

---

## 10. 统一组件更新事务（两台设备共用）

技术前提：**PDF 引擎兼容性只能由新 app 判定** —— `kPdfModuleLayoutKey` 含新 app 的
`kPdfModuleCodeVaddr/RodataVaddr/DataVaddr` 与 ABI/hostApi，旧 app 无从替新 app 选引擎。
所以「app + 引擎原子切换」在架构上不成立，安全边界来自「新 app 先活下来，再补组件」+
bootloader rollback。

```text
旧 app：下载 app → 下载 packs/engine/assets 到 SD 暂存 → 写非活动槽 → 切 otadata
新 app：自检 → mark_app_valid_cancel_rollback()
        → 提交 packs（CRC 校验后写分区/释放 SD）
        → 校验 core 并注册（§4.3，分区流式，不依赖 SD）
        → 校验 PDF engine layoutKey/abi → 安装（先备份旧引擎到 SD）
        → 展开 PDF assets → 完成或「组件 X 未更新」提示
```

- packs 的提交点从「切换前」移到「确认后」，回滚更干净；
- 任一组件失败只影响该组件，不影响系统启动；
- 引擎写失败恢复旧引擎，PDF 明确失败而不是打开崩溃。

---

## 11. 验收清单

**构建**

1. `readpico_pdf_jjwxc` / `readpico_nosource`（`nm` 里 `JjwxcActivity` 必须为 0）/
   `default`(C3) / Plus shell 四路 SUCCESS；
2. `esp_app_desc.project_name` 与 `version` 按 §38 判据核对，不用 mtime/体积归因。

**数据与工具**

3. `data_manifest` 含 core；CI 在缺失时硬失败；`verify_device_packs.py` 六包全核对；
   发布装配器另有四道：`REQUIRED_DATA_ROLES` 六角色齐全 + `check_release_contents()`
   断言镜像里真的有晋江与 PDF 加载器（`38cd2440`）+ `check_pack_manifest_agreement()`
   断言发布目录与 `readpico-packs.txt` 的名字/偏移/大小/SHA 逐行相同（`98964db9`，见 15.13）
   + `check_ota_layout()` 断言布局没相对 `OTA_LAYOUT` 迁移（`faecf5d2`，见 15.17）。
   四道都由 `test_cpyos_release_packs` 的 `inspect.getsource(bundle.build)` 断言**确实在流程里**
   ——测过函数不等于函数被调用；
4. **manifest 偏移 == C++ 头里的常量**：readpico 侧由
   `scripts/tests/test_cpyos_release_packs.py::ManifestMatchesFirmwareConstantsTest` 钉住
   （web/hyphen/i18n/emoji/core 逐条比 header，另含不重叠、不碰 `0x80000` 保留字节、
   两种 readpico 布局分别选 3500/8105 载体）；Plus 侧由
   `ports/metalio_plus/test/test_data_layout.py::ManifestDrivenAddressesTest` 钉住。
   —— §11 原写的「构建期内断言」已由这两条宿主断言取代（它们比编译期内断言更早失败，
   且不需要构建设备镜像）。

**真机（新功能必须上机，不以构建/宿主测试代替）**

5. 全新完整安装 →（**先 `--verify-data` 证明六个包在位**，见 15.18）→ `CMD:FONTSTATUS` 全行 OK → 晋江列表出现 `拟/勾/综`；
6. **0.8.0 → 0.8.1 app-only OTA** → core 被补齐、不缺字、无需全刷（这条是 §8.1 的立论依据，必须真做）；
7. 故意造「分区无 core」→ 字体门出现、能下载、能回退中英、不出现静默方框；
8. 字体回收（阶段 3）前后截图矩阵一致：16 级 + 快速翻页两套 ×
   Home/设置/晋江列表/阅读器/象棋/计算器/浏览器；行高、基线、数字等宽、截断位置逐项看；
9. ~~语言门：越南语/俄语闭环~~ → **按 C9 改判**：越南语/俄语 app0 自足，无需闭环；
   改为验证 **阿拉伯语/波斯语在 RTL 链修复后真的出字**（截帧，判据见 15.8），
   希伯来语保持可选（它不需要 shaping 脸）；
10. `exp/refresh_soak.py` 36/36；无 `RLCK`、无 canary、无欠载。

**宿主**

11. font pack / i18n pack / webpack / coverage 表 / settings icons / row mapping /
    touch network / Jjwxc 全套；关键用例做变异测试。
    本轮的可信集（不依赖 fontTools、不依赖 GfxRenderer 桩，118→124 项全过）：
    `test_system_font_pack` `test_nightly_release` `test_release_artifacts`
    `test_cpyos_release_packs` `test_plus_flash_manifest` `test_emoji_pack`
    `test_language_font_coverage` `test_rtl_fallback` + `ports/metalio_plus/test/test_data_layout.py`；
    `scripts/tests` 的 discover 仍红（15.11），**发版判据用上面这组命令，不用 discover 的绿**。

**发布**

12. `SHA256SUMS` 在 zip 之后生成、覆盖全部资产（含 Plus 固件与 PDF 资产）；
13. Pages 部署后的 `latest.json` / `flash-*.json` / `manifest-v2.txt` 实测为新版
    （§50.4 的 Pages 同 commit 去重坑）；
14. release notes 写明「0.8.1 支持 OTA；0.9.0 需网页全刷」，且缺字口径按 15.14 分两类写
    （常用字随 0.8.1 恢复 ≠ 生僻字自带；XIP 只有 3,500 档）。

---

## 12. 发版顺序

```text
0.8.1  阶段 1 + 2 + 3（分区不变，OTA 放行，两台设备都发）
0.8.2  阶段 4 + 5（语言门、PDF 资产闭环）＋可选阶段 6（Plus 组件 OTA + rollback）
0.9.0  ui-contract 合并 + 新分区表（§9.1）→ 阻塞 OTA，官网完整刷机一次
```

0.8.1 的「OTA 放行」不是一句意图，它有四个必须逐条做完的动作（否则 OTA 仍在）：

1. **`cpyos-release.yml` 去掉 `--full-install-only`**（在工作树里约第 140 行；另一个会话正在重写
   这个文件的安装步骤，**行号一直在动**，发版轮以内容为准而不是行号）。留着它，
   release 只有 `manifest-install.json`，设备端 OTA 检查永远看不到新版本 —— 而把 core
   补到缺字设备上的正是这条 OTA。
   **15.22 之后这条从「应该做」变成「不做就发不出去」**：装配阶段会拒绝在
   布局仍等于 `OTA_LAYOUT` 时静默带该旗子，必须显式给 `--no-ota-reason`（或环境变量
   `CPYOS_NO_OTA_REASON`）。这正是目的 —— 0.8.0 就是这样把 OTA 路径悄悄带进了下一个版本。
2. **装配必须过 `check_ota_layout()` 的新基线**（`OTA_LAYOUT` = XIP app1 `0x610000` /
   spiffs `0xDF0000`，15.17）。旧常量会让 0.8.1 直接被拒绝发 OTA。
3. **`readpico-packs.txt` 六包齐全且与发布目录逐行同名同哈希**（15.13 已修 + 已测）。
4. **release notes 按 15.14 的字表口径写**：常用字恢复 ≠ 生僻字自带；
   XIP 的 3,500 档缺璐/曦/玥，要么下载 8,105 包，要么等 0.9.0 换表（15.16 的 226 KB 冲突）。

---

## 13. 待决问题（需要用户拍板，不要替用户决定）

1. **语言门是否对非中文语言默认开启**：若目标用户主要是中文，门可以先只对「已装 Tier1 仍不足」
   的语言生效；若面向国际用户，需先补齐 shaping 决策。
2. **阿拉伯/波斯语的态度（因 C8 改写）**：字形与连字都由内置 RTL 脸 + MiniBidi 提供，
   §15.8 已把断掉的链修回；剩下的问题不是「要不要拒绝」，而是
   **(a)** 要不要在设置里把阿拉伯/波斯标为「实验性」，**(b)** `ubuntu_12_*`（124,658 + 粗体）
   作为**唯一的 RTL 脸**是否从此不可删（阶段 3 已按此重做）。希伯来语 app0 自足，无需标注。
3. **衬线标题是否值得走 vector**（省 flash 换 PSRAM）——取决于 0.9.0 的 app 余量实测。
4. **`CPYOSCore8105` 是否直接进 spiffs（15.16 已算清，原判断是错的）**：8,105 载体
   1,640,306 B，连同其余五包按 4 KB 对齐 + 绕开 `0x80000` 打包后**止于 3,006,464 B**
   ⇒ 需要 **≥3.0 MiB** spiffs，2.5 MiB 表放不下。而 spiffs ≥3.0 MiB 会把 app 槽压到
   5,767,168 B，比今天的镜像（5,927,483 B）**还小 160,315 B**；3.125 MiB 表更差 65 KB。
   所以「自带全字库」只有三条路：(a) 阶段 3 把 app 再缩 ≥226 KB；(b) pdfmod 挪去 SD，
   腾出 1.875 MiB；(c) 维持 3,500 档 + 让用户下载 8,105（今天的行为）。需要用户选。
5. **`/fonts/CPYOSCJKCore/` 的处置（15.14 已改判，待用户确认）**：原计划把它改名成
   `CPYOSCore3500/8105` 以避开与 Pages `cjk-core` 包同名。实测该同名**是设计收益**：
   8,105 是 3,500 的超集，下载后就地覆盖即完成升级，而 15.7 的判据已保证设备侧
   永不静默覆盖外来脸。改名反而会造出「窄脸与宽脸两个 supplement family 并存」的状态。
   ⇒ 建议：**不改名**，只把「谁覆盖谁」写进文档。用户若仍要改名，则必须与 Pages 清单同批改。
6. **象棋字体的 OFL 替身选择**：Noto Sans SC（接近现观感）vs Noto Serif SC（更像传统棋子字）
   ——需要真机棋盘 A/B 图后再定。

---

## 14. 本文引用的实测数据来源

- 位图字体占用：`.pio/build/readpico_pdf_jjwxc/firmware.elf` 的
  `xtensa-esp32s3-elf-nm --print-size`（2026-11-26）；
- app 镜像 5,928,928 B / slot 6,291,456 B：同次构建 `firmware.bin`；
- pack 尺寸与偏移：`scripts/generate_data_manifest.py --partitions partitions_readpico_xip.csv`；
- 三个字在各层的归属：0.8.0 release 资产的 cmap 解析（`CPYOSHanSansSC-UI.ttf` 1,516 /
  `CPYOSHanSansSC-Core.ttf` 3,639 / `CPYOSCJKCore.ttf` 9,031）；
- Plus 镜像 6,541,712 B / slot 6,684,672 B：`ports/metalio_plus/build_shell/`；
- ui-contract 数字：`repos/crossmux-ui-contract` 的分区表与 `docs/engineering/ui-coordinate-contract.md`。

---

# 15. 执行记录（2026-11-25/26，dev 分支）

## 15.1 阶段 1 已完成

| 闸门 | 落点 | 实测证据 |
|---|---|---|
| 发布不再静默丢 core | [.github/workflows/cpyos-release.yml](../../.github/workflows/cpyos-release.yml) 去掉 `--no-core` | 六包全部落位，`28,857 bytes of partition left free` |
| `--no-core` 只在真的放不下时才允许 | [scripts/generate_data_manifest.py](../../scripts/generate_data_manifest.py) `collect()` | 现表 + `--no-core` → **exit 1** 并点名 `build/cjk_core.dat 642887 @0x15c000`；人造 1.5 MiB spiffs → 放行并打 warning、manifest 无 core 行 |
| manifest 里列出的包一律必核对 | [exp/verify_device_packs.py](../../../exp/verify_device_packs.py) `required` 含 emoji/core | `--skip-data` 的设备若缺 core，预检直接拒 |
| 过时注释/文案 | [exp/flash_device.sh](../../../exp/flash_device.sh) 四处（含「four data blobs」） | 现在写的是「六个 blob、28,857 B 余量、app0 内只有 UI 子集」 |
| target 声明的分区表 == env 实际编译的表 | [scripts/nightly_targets.py](../../scripts/nightly_targets.py) `partition_layout_conflicts()` + `package_target()`/`check_image()` 调用 | 见 15.2；`conflicts -> []` |
| 一个 target 两种布局 | `partitions_csv_for()` / `environment_from_firmware()`：从 `.pio/build/<env>/` **推导**而不是再声明一份 | `readpico_pdf_jjwxc` 镜像 → XIP 表；`readpico_nightly` 镜像 → 普通表 |
| 回归 | [scripts/tests/test_nightly_release.py](../../scripts/tests/test_nightly_release.py) 新增 `PartitionLayoutGateTest` 5 项 | 33 → **38 全绿**；变异（把 readpico 改回 XIP 声明）**3 条变红**，还原后回绿 |

## 15.2 闸门当场抓到的三处既有漂移（不是我引入的）

1. `readpico` target 声明 XIP 表，但它的 env 是 `readpico_nightly`（普通表）
   → nightly 完整安装包刷的是**固件没按它编译的表**；已改回 `partitions_readpico.csv`。
2. `eego_a4` 与 `metalio_eink4` 声明 `partitions_readpico.csv`（注释写「7.19 MiB，和 Read Pico 共享」），
   但 `[env:eego_a4_nightly]` / `[env:metalio_eink4_nightly]` **从未选择该表**（都是 `partitions.csv`）。
   这两台的发布包因此一直用错 app0 尺寸做 fit 检查。已改为 `partitions.csv` 并在注释里写明：
   **要更大槽位就改 env 并上机验证，不能只改这里的声明**。

## 15.3 新发现的缺陷（进入阶段 2，优先级高）

### F-A ★ 共享的 `SystemCoreFont::kPartitionOffset` 把 Plus 的 core 覆盖度悄悄降级了

- `c47c48cd fonts: ship the compressed reading core…` 把这一个常量从 `0x180000` 改成 `0x15C000`，
  同时把载体从 **8,105 字（1,640,306 → 释放 2,555,704 B）** 换成 **3,500 字（642,887 → 971,556 B）**。
- Read Pico 必须换（2.0 MiB spiffs 只装得下 3,500）；**e4plus 装得下 8,105**：
  `0x15C000 + 1,640,306 = 3,065,714 ≤ 3,276,800`，Plus 侧仍余 **211,086 B**。
- 因为两台共用一个常量与一个 `build/cjk_core.dat`，Plus 的覆盖度是**被动降级**的，
  而 `docs/engineering/font-tiers.md:327-330` 与 `ports/metalio_plus/README.md:441,463`
  还写着旧的 `0x180000` / `2553580-byte core` —— **文档与代码已经分叉**（真机判据行都对不上）。

**修法（阶段 2）**：载体按目标分层，而不是让一个常量代表两台设备。

1. `scripts/build_ui_font_subset.py --core-only --core-tier {3500,8105}`：输出同一 CPFZ 容器、
   不同内容，并打印 raw/crc；默认 3500 保持 readpico 行为不变。
2. `scripts/generate_data_manifest.py` 按 `--partitions` 选择 tier（Plus 用 8105、
   readpico 用 3500），并在**写入 manifest 前**断言 `offset + size ≤ partition_size`；
   放不下时报错并指出该降哪一档，而不是静默换成小载体。
3. 偏移仍只有一个（`0x15C000`），所以 `ports/metalio_plus/test/test_data_layout.py`
   与 `flash_metalio_plus.py` 现有「从头部读常量」的做法继续成立，不新增第二份知识。
4. 修正 `ports/metalio_plus/README.md` 与 `docs/engineering/font-tiers.md` 的地址与
   真机判据日志串（`[CORE] released the <N>-byte core`）。
5. 加一条断言：`cjk_core.dat` 的 cmap 字数必须等于该目标声明的 tier，
   否则 release 校验失败（否则「换了 tier 名、没换字体」这种错只能靠肉眼看缺字）。

### F-B Plus 的 `build/data_manifest_plus.txt` 是陈旧产物

本地 `build/` 里那份仍写 `core 0x180000 1640306`，而按现头文件重生成得到
`core 0x15c000 642887`。`build/` 不入库，所以只有「本机产物」可信度问题；
但 15.3 的 tier 改动必须连同重新生成它，否则 `flash_plus_parity.sh` 会按旧偏移写新载体。

## 15.4 尚未开始的阶段

阶段 2（core 链正确性 + F-A/F-B）、阶段 3（字体回收，需先做 §3.4 的可达性证明）、
阶段 4（语言字体门，**依赖 `lib/I18n/translations/*.yaml` 目前被另一 agent 占用**）、
阶段 5（PDF 资产闭环）、阶段 6（Plus 组件 OTA）。

## 15.5 本轮协作与环境约束（实际生效的）

- 构建被 `crossmux-ui-contract` 的 `pio run -e readpico_pdf_jjwxc` 占用（§38.2），
  因此本轮**只做了 python 工具链与文档改动 + 宿主测试**，没有触发任何 `pio run`。
- 未刷写任何设备（用户要求：ui-contract 正在用设备）。
- 避让的脏文件（其他 agent 在改）：`src/main.cpp`、`src/NetworkStartup.*`、
  `src/activities/network/Wifi*`、`lib/hal/HalPowerManager.*`、
  `lib/I18n/translations/{english,chinese}.yaml`、`lib/I18n/key_order.txt`、
  `src/activities/settings/SettingsActivity.cpp`、`src/pdf/*`。
  因此 `CMD:FONTSTATUS` 的**串口钩子**（要动 main.cpp）与**新 i18n 键**留到后续轮次，
  阶段 2 的注册/校验改动全部落在当前干净的 `src/SystemCoreFont.*`、
  `src/SdCardFontSystem.*`、`scripts/*` 上。

## 15.6 F-A 已修：core 载体 tier 改为按分区推导（2026-11-25 同日）

| 改动 | 落点 | 实测 |
|---|---|---|
| tier 定义与测量 | [scripts/build_ui_font_subset.py](../../scripts/build_ui_font_subset.py) `CORE_TIERS` / `core_carriers()` / `--core-tier` / `--core-sizes` | `--core-sizes` → `3500 642887`、`8105 1640306` |
| 按分区选最大可容纳 tier | [scripts/generate_data_manifest.py](../../scripts/generate_data_manifest.py) `choose_core_tier()`（纯函数） | Plus 表 → `core tier: 8105 …, 211086 bytes left after it`；readpico XIP 表 → `core tier: 3500 …, 28857 bytes left` |
| 没有 tier 放得下时**拒绝**而不是静默降级 | 同上（`tier is None` 且未显式 `--no-core` → fail） | readpico 上 `--no-core` 仍报 `error: --no-core was passed but the 3500 core fits (offset 0x15c000 + 642887 <= 2097152)` |
| `--check` 不再把合法的 Plus 载体判成 stale | `check()` 接受任意 tier 载体 | 11 tests OK（5 skip = 无 fontTools，既有） |
| Plus 覆盖度回归的钉子 | [ports/metalio_plus/test/test_data_layout.py](../../ports/metalio_plus/test/test_data_layout.py) `test_the_plus_partition_still_holds_the_widest_core` | 3 tests OK；同式对 2.0 MiB 表会失败（readpico 本就放不下），说明断言有鉴别力而非恒真 |
| 文档纠正 | [ports/metalio_plus/README.md](../../ports/metalio_plus/README.md)、[docs/engineering/font-tiers.md](../../docs/engineering/font-tiers.md) | 偏移 `0x180000 → 0x15C000`；真机判据日志改为 `1640306 -> 2555704`；`font-tiers.md` 里「两份副本都是 8,105」这句已改为**明写未修的命名冲突**并指向本文 §5 |

**注意**：Plus 的 8,105 载体 sha `cf72aa323c63f93a…` 与 §67.17 真机那次
`carrier present: 1640274 -> 2555704` 同源，说明这条规则**恢复的是 Plus 原本应有的覆盖度**，
不是新增行为。

### 仍在本轮之外的（有意为之）

- `cpyos-release.yml` 与 `verify_release_artifacts.py` 里各有一处我的改动，
  但这两个文件正被 PDF 线的 agent 修改（分别是 +63 / +112 行）。
  为避免把别人的未完成工作写进我的提交，**这两个文件本轮不提交**，
  我的改动留在工作树里，随他们的提交落地或被明确摘出。
  ★ 判据：`git diff cpyos-release.yml` 里应仍有去掉 `--no-core` 的那一行。
- `ports/metalio_plus/README.md` 里 `plus-pdfmod.bin` 那一行属于 PDF 线，
  与我的 tier 段落同文件；本轮一并提交并在提交信息中注明来源。

## 15.7 阶段 2a 已落地：core 安装判据变成可测的纯规则（2026-11-25/26）

| 改动 | 落点 | 验证 |
|---|---|---|
| 纯判据头（`Verdict` / `Facts` / `classify` / `mayInstall` / `usable`） | [src/SystemCoreFontCheck.h](../../src/SystemCoreFontCheck.h) | 无 HAL/ESP 依赖，可主机编译 |
| 宿主规则测试 + 4 个变异 | [test/system_core_font_check/](../../test/system_core_font_check/run_system_core_font_check_test.sh) | `bash test/system_core_font_check/run_system_core_font_check_test.sh` → 12 checks + 4 变异全检出，且 harness 证明正本 sha 未变 |
| `ready()` 改为收集事实→交给规则；**sidecar 丢失时用内容 CRC 自愈**（原实现直接把好字体判成不存在） | [src/SystemCoreFont.cpp](../../src/SystemCoreFont.cpp) | 规则由宿主测覆盖；固件侧待构建 |
| **不再覆盖外来字体**（下载的 8,105 与本机 3,500 同名同路径）：`mayInstall` 只在 `NotInstalled/Unreadable` 时安装 | 同上 | 变异 3（允许覆盖外来面）会变红 |
| sidecar 写入检查返回值（原来直接丢弃返回值） | 同上 | — |
| 失败可见化：`Status`/`problemName()` 三态（没刷 / 刷了没装上 / 装上被拒），关键路径由 `LOG_INF` 升为 `LOG_ERR` | `src/SystemCoreFont.h` | 供 §6.4 状态页与 `CMD:FONTSTATUS` 消费 |

★ **本轮没有构建**：`crossmux-ui-contract` 正在跑 `pio run -e readpico_pdf_jjwxc`（上一轮 4804 s），
§38.2 要求树空闲才动手。因此 `src/SystemCoreFont.*` 的 C++ 改动**只有宿主规则证据，没有编译证据**。
下一次树空闲时必须先跑：

```bash
pgrep -fl "pio run|scons.py"                      # 必须为空
PLATFORMIO_BUILD_CACHE_DIR=/tmp/cpyos_core_<topic>_$(date +%s) \
  pio run -e readpico_pdf_jjwxc > /tmp/rp_core.log 2>&1
grep -E "\[(SUCCESS|FAILED)\]|SystemCoreFont" /tmp/rp_core.log | tail
# 判据：SUCCESS + 该 TU 0 warning + nm 里有 system_core_font::status()/problemName
```

未刷写任何设备（用户要求）。真机判据（刷写后）：
`[CORE] repaired the core CRC marker from a content check` /
`[CORE] <path> is not this build's core size …; keeping the installed face`
两条新日志即证明规则在线上生效。


## 15.8 阶段 2 的一部分 + 阶段 4.1 + C7/C8 的修复（2026-11-26）

本轮仍**没有构建、没有刷写**（ui-contract 在跑 `pio run -e readpico_pdf_jjwxc`，设备归它使用）。
做的事全部有宿主证据。

| 改动 | 落点 | 验证 |
|---|---|---|
| 语言字体覆盖表：逐语言（含 EN 回退键）算缺字、映射到 Tier1/可下载包、标 `kNeedsShapingFace` / `kRtlScript` | [scripts/build_language_font_coverage.py](../../scripts/build_language_font_coverage.py) → [src/LanguageFontCoverage.h](../../src/LanguageFontCoverage.h) | `python3 -m unittest scripts.tests.test_language_font_coverage` **10 项**；`--report` 36 语言全 0 missing |
| 无 fontTools 依赖的 sfnt cmap 读取（第四份重复实现收敛成一份） | [scripts/font_cmap.py](../../scripts/font_cmap.py) | 计数与文档一致（UI 1,520 / ext 438 / core 3,639 / 8105 9,044 / world 27,267） |
| ★ **C7/C8 的修复**：`typography::apply()` 重建角色 fallback 时把 RTL 脸接回 backup 槽 | [src/Typography.cpp](../../src/Typography.cpp)、[src/UiRtlFontId.h](../../src/UiRtlFontId.h) | `scripts.tests.test_rtl_fallback` **8 项**（含 id 与 main.cpp 对齐、注册顺序、以及「app0 一个 presentation form 都没有 / RTL 构建命令确实带那些 interval」两条前提实测） |
| 宿主侧把生成头**真的编译**一遍 | 同上（`test_header_compiles_and_its_predicates_are_constexpr`） | 用 g++ 编 `constexpr` 断言；手工破坏头部 → 该项变红（已验），证明不是空断言 |
| 文档纠错 | [docs/engineering/font-tiers.md](../../docs/engineering/font-tiers.md)（426→438；删掉「渲染层无 shaping」的错误前提；写清 do_shape 产物与 RTL 脸）、[docs/engineering/generated-files.md](../../docs/engineering/generated-files.md)（登记新生成头） | 文本审查 |

### 为什么 RTL 这条比覆盖表更要紧

阿拉伯语/波斯语文案在 0.8.x 里**必然出方框**，而且没有任何日志会说明原因：

1. `main.cpp:1042` 把 `CJK_UI_12 → kRtlFontId` 接好；
2. `SystemFontPack::addFaceId()` 为装矢量面而 `removeFont(CJK_UI_12)`；
3. `GfxRenderer::removeFont()`（`GfxRenderer.h:277-282`）把以该 id 为 key 的 fallback 项**整条 erase**；
4. `typography::apply()` 注释里已经写着「removeFont 清了 fallbacks」，但它只补了 emergency；
5. `resolveTextFontId()` 在 `fallbackFontMap_` 没有条目时**直接返回**（`GfxRenderer.cpp:371-372`），
   于是候选链里根本没有 RTL 脸；
6. app0 两片字体对 U+FB50-U+FDFF / U+FE70-U+FEFF 的覆盖是 **0**（实测），shaping 产物无处可画。

⇒ 修复是把 RTL 脸放回 backup 槽（`setFallbackFont(id, emergency, shaping)`，两处循环都放），
并用 `hasFace()` 保住未注册该脸的构建（C3/非 high-DPI 分支）。

**仍需设备确认（本轮禁止刷写）**：阿拉伯语 UI 出字。判据不是日志而是截帧：
选阿拉伯语 → 设置页应显示连字形式的阿拉伯文而不是方框；`REFRESHMAP`/字体状态行里
`RTL=` 不再是 `(none)`（§6.4 的状态页尚未实现，先用截帧判定）。

### 阶段 3 的状态

按 C7 重写（见 §7）：`ubuntu_12` 不可删；`notosans_14/16` 的判定也必须改用运行时字体图，
新增 `CMD:FONTGRAPH` 作为 §3.4 的唯一可接受证据。**在设备空窗之前不删任何内置位图族。**

### 阶段 2 剩下的（按依赖排序，2026-11-26 按 §7 重列）

> 本表此前把 §7 已经**判定否掉**的三条又列了一遍（自证文件名、`CPYOSCore3500/8105` 改名、
> 分区直读注册）。执行者照这份表做就会把已关闭的决定重新打开，而 §7 的否决理由
> （15.7 / 15.14 / 15.15）当时并没有被推翻。**进度小节不能重列已决项**，故改写为
> 与 §7 一致的开放项，并逐条标注阻塞原因。

1. `CPFZ reserved` 里的 tier 标签 —— **已完成**（`7fae8aca` / 外层 `82ff63a`，见 15.20）；
   自证文件名部分**不做**（15.7 的 CRC 标记自愈 + 内容校验已取代，15.14）。
2. FontExtras 清单 `manifest-v2.txt`：**与 `site/fonts` 与 Pages 清单同批改**，
   站点在 public 树 ⇒ 属发版轮（§38），本轮不动。
3. 字体状态页 + `CMD:FONTSTATUS`：`main.cpp` 与两份 translation YAML 正被其他会话占用；
   状态页需要的 `tier` 与 `faceInUse` 两个字段已在 `Status` 里，页面本身等文件空窗。
4. core 不可用时的开机门：同上（要 `main.cpp` + i18n 键），与 阶段 4 的条件步骤合并判断。
5. 宿主测试补强：carrier 缺失 / CRC 不符 / 只刷 app / 用户装 8105 后不被覆盖 —— 已在
   `run_system_core_font_check_test.sh`（796 检查 + 6 变异 + 1 源码闸门）。

~~命名分层 `CPYOSCore3500/8105`~~、~~自证文件名~~、~~分区直读注册~~：见 §7 阶段 2 的删除线，
理由分别是 15.14（Pages 包同名才是「下载即覆盖升级」）、15.7、15.15（PSRAM 栈读 flash 会崩）。

## 15.20 载体自述 tier（2026-11-26）

`7fae8aca`（dev）+ 外层 `82ff63a`。**未刷写、未构建镜像**；验证手段是宿主测试 + 逐文件编译检查。

### 为什么还要这一条

15.13 把「bundler 发布的名字」和「`readpico-packs.txt` 里的名字」对齐了，但 `cjk_core.dat`
**一个名字对应两种内容**（tier 由分区表选），磁盘上留下的是**最后跑的那次**的 tier。
名字一致并不能回答「这堆字节到底是哪一档」。现在字节自己带答案：

| 位置 | 字段 | 谁读它 |
|---|---|---|
| CPFZ header `0x14..0x1c` | ASCII tier 标签（NUL 填充），后 4 字节仍保留 | `SystemCoreFontCheck.h::readTierLabel()`（设备）、`exp/verify_device_packs.py`（主机）、任何 hexdump |
| `Status.tier` / `tierLabel()` | 只读标签 | 日志、将来的 §6.4 状态页 |

实测同一批字节两侧解析一致：`cjk_core_3500.dat → 3500`、`cjk_core_8105.dat → 8105`、
`cjk_core.dat`（最后生成的是 8105）`→ 8105`，而 0.8.0 时代全零的载体两侧都是 unknown/untagged。

### 三条「只用于报告」的执法

`tierLabel()` 一旦进入条件，就会把「标签缺失/损坏」变成「字体没了」——那正是本文件要消除的故障。
所以：类型上只有 `readTierLabel` 一个读入口；源码闸门禁止它出现在任何非 `LOG_`/非 `out.tier =`
语句里（注入 `if (tierLabel()[0] == 0)` 实测被抓）；标签缺失一律 unknown 不影响判定。
**容器 version 仍是 1**：升版本会让 0.8.1 的数据包在 0.8.0 app 上读不出，而老代码根本不读这个字段。

### 本轮自己的两个缺陷（都由为本次改动写的测试抓到）

1. **第一版把 NUL 填充也当标签字符校验** ⇒ 任何真实标签都被拒（`3500` 后面是零字节，
   零不是 tier 字符）。是 256 个首字节的穷举扫描抓到的，现已作为**变异 5**钉住（还原旧写法必须变红），
   另加**变异 6**：接受任意字节。
2. **`test_core_carrier_round_trips_to_the_reading_font` 自己手搓了一份 CPFZ 头**，理由是「主机可能没有
   fontTools」。实际上 `core_carriers()` 只用 zlib（生成器自己的注释就是这么写的）。
   这份重复实现正是「头变了而测试还绿」的成因；改为直接取生成器的 blob 当候选集。
   ⇒ 与 §15.13 同一类：**同一规则的第二份实现是漂移的温床，测试也不例外。**

### 偏移量三处对齐

`kTierFieldOffset` 由 python 测试从 `SystemCoreFontCheck.h` 解析（复用
`generate_data_manifest.read_cpp_constant`），C++ 侧 `static_assert(offsetof(CarrierHeader, tier) == …)`，
写侧 `build_ui_font_subset._carrier()` 由构造保证。改任一处都会红（实测把常量挪到 0x18 → 测试失败）。

### 全套 `scripts/tests` discover 的归属（重要，别误读）

`python3 -m unittest discover -s scripts/tests` 在本机**不是全绿**：`Ran 361 … FAILED (failures=15, errors=57)`。
逐条核对后**与本计划无关**，两条具体证据：

- `test_ui_font_fallback` 是 `ImportError: No module named 'test_reading_ui_regressions'`
  ——AGENTS §65 已把该对测试列为既有桩漂移；
- `test_builtin_font_shrink` 报 `notosans_cjk_12.h: CJK interval tables differ`，
  属**阶段 3 位图字体（C7）**范畴，且 `lib/EpdFont/builtinFonts/` 在工作树里是干净的 ⇒ 该不匹配在 HEAD 就存在，
  是别人即将处理的内容，不是本次改动造成；本计划的改动文件在两者中都不被引用。

其余失败集中在 wifi/ble/pdf/plus 等**其他会话正在改**的模块。**因此**：
本计划的判据一直是它自己的闸门（`test_system_font_pack`、`test_cpyos_release_packs`、
`test_plus_flash_manifest`、`test_check_compilation`、`run_system_core_font_check_test.sh`、
逐文件编译检查），全部为绿；发版轮需要单独处理「discover 全量在 CI 上是否绿」这件事，
不能把它算作本计划已完成的一部分。

### 设备轮新增判据

- 开机日志 `carrier present: <packed> -> <raw> bytes, tier 3500`（旧固件的包会显示 `tier unknown`，
  这是**预期**而不是故障）；
- `exp/verify_device_packs.py` 每行 core 末尾 `tier=…`，必须与 `data_manifest.txt` 选的 tier 一致；
- 拔卡开机（15.15 的常驻兜底验证）时该日志仍应出现，因为它在 `probe()` 里、不依赖 SD。

## 15.21 UI 覆盖契约此前在 CI 上从未运行（2026-11-26）

`d91bae48`。**未构建、未刷写**；验证 = 宿主测试 + 生成物字节比对。

### 事实

`test_system_font_pack.py` 里承担「UI 每个码位都有脸」这条契约的四个测试
（`test_charset_is_covered` / `test_byline_punctuation_is_covered` /
`test_every_ui_codepoint_has_a_face` / `test_non_cjk_ui_is_in_the_supplement`）
全部 `skipTest('fontTools not installed')`。本机 `python3`、PIO venv、homebrew python
**都没有 fontTools**，CI 只装 pioarduino ⇒ **这条契约在任何地方都没跑过**。
而它正是 0.8.0 缺字报告（15.14 的「拟/勾/综」）本该拦住的那一类断言。

改法：四个测试改用 `scripts/font_cmap`（只用标准库）。该文件现在**跳过数 7 → 2**：
剩下的 2 个是 `test_committed_assets_match_the_generator`（真要跑生成器）与
新增的 `CmapParserEquivalenceTest`（有 fontTools 的机器才比对，消息里明说「本机没验过等价性」）。

### 「declared」不等于「drawn」

`cmap_codepoints()` 把所有 Unicode ish 子表**取并集**（含 Mac Roman `1/0`）。
Mac Roman 是 8 位遗留表，同一个槽位映射到不同字符，**不能算设备画得出来**。
新增 `rendered_codepoints()` 只取 FreeType 在 `FT_ENCODING_UNICODE` 下会用的
`(0,3)/(0,4)/(3,1)/(3,10)`。实测四个出货字体：

| 字体 | 子表 | rendered | union | 差 |
|---|---|---:|---:|---:|
| `CPYOSHanSansSC-UI.ttf` | (0,3)=1520 (3,1)=1520 | 1520 | 1520 | 0 |
| `CPYOSWorldScripts-UI.ttf` | (3,1)=438 | 438 | 438 | 0 |
| `CPYOSHanSansSC-Core.ttf` | (0,3)/(3,1)=3639 | 3639 | 3639 | 0 |
| `CPYOSHanSansSC-Regular-8105.ttf` | (0,3)=8848 (0,4)=9044 (3,1)=8848 (3,10)=9044 | 9044 | 9044 | 0 |

⇒ **1520 / 438 / 3639 / 9044 这些已写进文档的数字不变**，但现在是有依据的而不是碰巧；
且 `build_language_font_coverage.py`（决定语言门的那张表）改用同一口径后
**重新生成的 `src/LanguageFontCoverage.h` 与提交版逐字节相同**（`git status` 干净）——
即今天的行为没变，只是判据站到了正确一侧。

顺量到一条值得记的不对称：**宽档字体的 astral 码位只在 (3,10)/(0,4) 里**（(3,1) 只有 8,848），
而 `src/JjwxcFontMap.cpp` 走的是「format-4 platform 3/1」那条只读 BMP 的路。
新增测试按**单字体**钉住：任何字体自己声明的 BMP 码位不得缺于其 (3,1) 表，且 UI 用字不得超出 BMP。

### 本轮又由自己的测试抓到的自己的错

那条新测试第一版**失败**：我拿「UI 脸 + 补充脸两个集合的并」去比「UI 单字的 (3,1) 表」，
于是一批拉丁重音/阿拉伯/希伯来码位被报成缺失 —— 它们本来就只属于 `CPYOSWorldScripts-UI.ttf`。
改成逐字体比较才对。⇒ 与 §15.13/15.20 同一课的第三种形态：**口径写错方向时，测试会先假装成功或假装失败**，
两种都要靠"失败信息里点名是谁的码位"来发现。

### 另两处重复的 cmap 解析（未改，记此避免再漂）

`scripts/build_emoji_subset.py:91` 与 `scripts/build_font_extras_assets.py:83` 各有一份自己的
`cmap_of()`（外加 `test_emoji_pack.py` 里第三份内联解析）。同一个「这个字体有哪些码位」的问题
现在有 4 份实现。**发版轮之前**建议合并到 `font_cmap`（属别人的脚本，本轮不动以免撞车）。

### CI 侧的连带结论

任务 #11（全量 discover 的 CI 结果）现在更值得做：**契约第一次真正进 CI**，
如果 CI 上那些模块仍然红，需要能区分「本计划的闸门红」与「既有漂移红」。

## 15.24 构建轮开跑（2026-11-26）+ 完成后的验收清单

### 前置假设被证伪（这是本轮真正推进的东西）

15.23 说构建轮的阻塞是"别人的未提交代码可能编不过"。实测把**工作树里 37 个脏的 readpico 侧
源文件**逐个用发布旗标编译：`xargs python3 scripts/check_compilation.py` → **rc=0、37 个全 OK**。
⇒ 该阻塞今天不存在, 剩下的只有磁盘。于是启动了增量构建。

过程中的两个自己的错, 都是 §11「计数为 0 先证明对象存在」的变体：
- `FILES=$(...)` 后 `$FILES` 传参在 zsh 里**不做词分割**, 37 个文件名变成一个不存在的参数,
  报 "not in DB" → 我一度读成"有文件编不过"（假失败）;
- 上一轮把 `--quiet` 下"无输出"直接读成"成功", 也没验 exit code。
- 顺手记一条平台差异: macOS 的 `xargs` **没有 `-a`**, 要 `xargs cmd < file`。

### 构建怎么起的（可复现）

```bash
cd repos/crossmux
pgrep -fl "pio run|scons.py"            # 必须为空（§38.2）
df -h /                                 # 当时 2.6 GiB
nohup ~/.platformio/penv/bin/pio run -e readpico_pdf_jjwxc \
      > build/incremental_20261126.log 2>&1 &
```

**不套 `gg`**：没有下载需求, 而那层包装会吞退出码（§4.2）。
**日志写 `build/`（gitignore）而不是 `/tmp`**（§4.6: 承重的东西不留 /tmp）。
**不切 env、不换 `PLATFORMIO_BUILD_CACHE_DIR`**：切 env 或换缓存目录会触发全量重编 +
framework 重装, 峰值 ~4.5 GB（§69.5 实测）, 而这个卷只剩 1.5–2.6 GB。
注意 `.cache` 早先已被删过, 所以这次实际上是"几乎全量重编 app 对象"（数百个 .o）,
但 Arduino core 归档在位 ⇒ 不重装、不重编 core。

### 完成后的验收（一次做完, 别只说"构建通过"）

判据按 §6/§11 的规矩, 逐条给命令：

```bash
L=build/incremental_20261126.log
grep -E "\[(SUCCESS|FAILED)\]" $L | tail -1                    # 成败只看这行, 不看 $?
grep -E "Archiving .*libframework-arduinoespressif32.a" $L     # 有=重编过 core; 无=用了预编译归档
grep -E "^RAM:|^Flash:" $L | tail -2                            # 数字要报出来

# 1) 镜像归属: 必须读 esp_app_desc, 不能用 mtime/体积（§11）
python3 -c "
import sys, pathlib; sys.path.insert(0,'scripts')
import verify_release_artifacts as v
d = v.parse_app_desc(pathlib.Path('.pio/build/readpico_pdf_jjwxc/firmware.bin').read_bytes())
print(d['project_name'], d['version'])"
#    project_name ∈ {crossmux, cpyos, cpyos-public}; 出现 arduino-lib-builder = §6 的静默失效

# 2) 本次 C++ 改动是否真的进了镜像（§11 第 10 条: 编过 != 在里面）
NM=~/.platformio/packages/toolchain-xtensa-esp32s3/bin/xtensa-esp32s3-elf-nm
[ -x "$NM" ] || NM=$(ls ~/.platformio/packages/*/bin/xtensa-esp32s3-elf-nm | head -1)
"$NM" .pio/build/readpico_pdf_jjwxc/firmware.elf | grep -E "tierLabel|faceOnSd|readTierLabel"
strings .pio/build/readpico_pdf_jjwxc/firmware.elf | grep -E "tier %s|carrier present"
```

**这次构建能证明的**：core 链的 C++（`faceOnSd` 注册闸门、`facePresent`/`tierLabel`、
`Status.faceInUse/tier`）在出货配置里真的编译进目标文件并链接进镜像。
**不能证明的**：设备上 SD 释放/外来脸/拔卡三种路径的实际行为 —— 那是设备轮（#5/#10）,
且 §15.15 的常驻兜底本轮**仍未实现**（不是漏做, 是计划要求先有设备窗口）。
若构建因 ENOSPC 失败：先 `df -h`, 别顺着报错查工具链（§4.5）。

### 实测结果（同一轮完成, 1067 s）

| 判据 | 实测 |
|---|---|
| 成败 | `[SUCCESS] Took 1067.15 seconds` |
| RAM | **94,264 B / 327,680 (28.8%)** |
| Flash | **5,927,847 / 6,291,456 (94.2%)** —— 分母 0x600000 正是 XIP 表的 app0 槽, 口径自洽; **app0 余 363,609 B** |
| `firmware.bin` | 5,933,104 B |
| `esp_app_desc` | `project_name=cpyos-public`、`version=cpyos-0.8.0-7-g09de40fd-dirty` |
| §6 vendor-core 失效？ | **否**：日志里 `arduino-lib-builder` 出现 **0 次**；`project_name` 落在 `verify_release_artifacts.PROJECT_NAMES` 内 |
| 我的 C++ 是否真在镜像里 | `nm`：`system_core_font::faceOnSd()` = **T** @0x42146854、`system_core_font::tierLabel()` = **T** @0x42146074（不是未定义、不是被 gc-sections 丢掉） |
| 日志串是否编进去 | `strings firmware.elf`：`carrier present: %u -> %u bytes, tier %s` 与 `%s holds a %u-byte face, this build's core is %u (tier %s); keeping the installed face` 都在 |

`esp_app_desc` 的字符串来自**共享的 `libesp_app_format.a`**（最后一次由 public 树生成）, 这是
§23.6g 记录过的元数据现象, 两棵树 `custom_sdkconfig` 逐段相同 ⇒ 行为是 dev 的。
**但这条也界定了本次构建不能声称的东西**：日志里
`Archiving … libframework-arduinoespressif32.a` 出现 **0 次** ⇒ 本次**复用了预编译 core 归档,
没有重编 core**。§6 的验收要求（"必须看到 Archiving 才算 core 是自家配置"）在这里**不成立**,
我不能拿这次构建声称 core 配置刚被重烘过。发布镜像由 CI 从干净 `cpyos` 检出构建, 描述符会是
`cpyos` + tag 版本号, 那个判据归发版轮。

由此这次构建**证明**：出货配置（XIP + PDF + SYSTEM_FONT_PACK + JJWXC）下 core 链 C++ 编译并
链接进镜像、日志串与符号都在; **不证明**：设备上三条路径的实际行为（SD 释放 / 外来脸 / 拔卡）,
也**没有实现** 15.15 的常驻兜底（按计划要等设备窗口）。

### 顺带被闸门抓住的一处真实漂移

构建前 `generate_data_manifest.py --env readpico_pdf_jjwxc --check` 报
**`build/data_manifest.txt is stale`**：别的会话把 i18n 从 1789 键加到 **1878 键 / 354,379 B**,
而清单还记着旧包的哈希。重新生成后 `--check` 通过（`core tier: 3500 … 28857 bytes left`、
`reserved 0x080000..0x08000c untouched`）, 并复跑 `test_cpyos_release_packs`（34 OK）确认
别名 `cjk_core.dat` 与源 blob `build/cjk_core_3500.dat`（自带 `3500` 标签, 实测字节）在
清单/发布两条路上仍一致。⇒ 设备轮之前必须重跑这条 `--check`, 它抓的是真东西。



## 15.22 --full-install-only 不再能静默通过 + 构建窗口的真实门槛（2026-11-26）

### 闸门

`check_ota_layout()` 在 `--full-install-only` 时**按设计沉默**（换布局本就该只发完整包）。
这正是 0.8.0 把「没有 OTA」悄悄带进下一版的机制：旗子在，守卫就不说话。
新增 `check_full_install_claim()`：**布局仍等于 `OTA_LAYOUT` 时**带该旗子必须给
`--no-ota-reason`（或 `CPYOS_NO_OTA_REASON`），否则装配失败；真换布局时不需要第二条理由
（那是 `check_ota_layout` 的地盘）。理由写进构建日志。
测试 34 项 OK；三条变异都被抓（删掉 `build()` 里的调用 / 去掉 `strip()` / 把闸门改成 no-op），
其中「whitespace 不算理由」这条是测试先红、暴露我把 `strip()` 只放在 CLI 默认值里。

**后果（必须在发版轮处理，别当成 CI 挂了）**：dev 与 public 的 `cpyos-release.yml` 现在都带
`--full-install-only`，0.8.1 若照旧跑会**故意失败**。两条出路二选一，且都要显式：
删掉旗子（0.8.1 的本意，§12 第 1 条），或给出真实理由。
`cpyos-release.yml` 此刻在别的会话工作树里被重写（uv→pip 等），本轮**没有改它**，
只在此记录依赖；§12 第 1 条已升级成「不做就发不出去」。

### 构建窗口的真实门槛（纠正 15.15 的口径）

`df -h /` 只剩 **475 MiB**，但「不能构建 = 需要 4.5 GB」这个说法**不准确**，实测：

- `framework-arduinoespressif32-libs/esp32s3/lib/libframework-arduinoespressif32.a` **在**（11.9 MB，11-25）
  ⇒ core 已编好，不需要 §24 那 390 s 重装；
- 包内 `sdkconfig.crosspoint` 时间戳 **11-26 03:48**，比 `platformio.ini`（11-25 00:02）与
  `platformio.local.ini`（11-24）都新 ⇒ pioarduino 会认为配置已烘进 core，**不触发重装**；
- `~/.platformio` 本会话**可写**（与 §27 记的旧沙箱状态不同，别再照抄那条绕过方案）。

所以剩下的门槛只是「**编译 + 链接自己的增量空间**」而不是「整棵树重建」。但本轮仍**不启动构建**，
理由与磁盘无关而与他人有关：工作树里 `src/main.cpp`、`src/pdf/*`、两个 release workflow 都是
别人的未提交改动，一次 `pio run` 会连带编译它们（§58.3 就因此 C3 被挡），失败原因不是本计划的，
而我不能为让它通过去动别人的文件。⇒ **构建轮的前置条件是「dev 工作树里除我的文件外没有编译错误」**，
这句话比「磁盘要 6 GB」更准确，请按它排期（磁盘也需要，但量级是几百 MB 而非 4.5 GB）。



### 同轮的工具与环境事实

- `check_compilation.py`（15.19a）**会在共享树里写文件**：它剥依赖旗标的集合漏了 `-MMD`，
  而本树 DB 用的正是 `-MMD` + `-o .../a-Foo.cpp.o`，于是 gcc 按输出名推导 depfile，
  往仓库根丢了 5 个 `a-*.d`。已修（`b655fc9b`）并双向钉住：合成旗标测试 + 真实 DB 的
  `-M` 词表与脚本常量对齐（词表扫 990 条 0.1 s，慢的 shlex 路径只跑本计划碰的 4 个文件）。
  46 s → 0.44 s，且三条变异（漏 `-MMD`、漏 `-MF` 前缀、整体不剥）都变红。
- `compile_commands.json` 在**仓库根**，不在 `.pio/build/<env>/`；此前脚本的 usage 示例写错了
  路径，害我一度以为 DB 被别的会话删了、逐文件验证能力已失效。
- 本机磁盘已到 **~630 MiB 可用（100% 满）**：`pio run` 全线不可行（§4.5 的「像编译器 bug」状态），
  只影响构建轮；生成/校验类工具（`generate_data_manifest.py`、`--check-carriers`、
  逐文件编译检查、全部宿主测试）仍可用。可回收项里 `repos/crossmux/.cache` 已不存在，
  `.pio` 1.8 G 是活的构建产物（含本树 DB），`.qoder/worktrees` 只有 3.5 M，
  `/private/tmp` 19 G 属其他会话 ⇒ **本会话无安全的回收空间**，需要用户处理磁盘或授权清理范围。
- `scripts/tests` 的 **CI 全量 discover 在本机不绿**（见上面的归属小节）。发版轮必须单独确认
  CI 上那一步的结果，不能拿「本计划的闸门全绿」代替。

## 15.23 阶段 1 七条逐项复核（2026-11-26，用命令而不是凭记忆）

任务 #1 早先标了「完成」，本轮逐条重验，结论：**七条都成立，但两条的落点与本节原话不同**，
照原话去找会以为没做。

| 条 | 计划原话 | 实测落点 |
|---|---|---|
| 1 | dev workflow 去掉 `--no-core` | `.github/workflows/` 里 `--no-core` **0 命中** ✓ |
| 2 | `generate_data_manifest.py`：声明 SYSTEM_FONT_PACK 却无 core → 硬失败 | **不在生成器里**。生成器只按分区容量选 tier（放不下且显式 `--no-core` 才 warn/fail）；真正的硬失败在 `build_cpyos_release.py:280`（`REQUIRED_DATA_ROLES` 含 core，缺任一角色即 fail，报错文案点名「书标题/书架汉字变方框」），且 `test_cpyos_release_packs.py:81` 逐个角色都测过 ⇒ 语义达成，位置不同 |
| 3 | `verify_device_packs.py` 六包一律必核对 | `required = (pinyin, hyphen, i18n, web, emoji, core)` ✓ |
| 4 | `flash_device.sh --skip-data` 缺 core 拒绝 | `--skip-data` 前做包头比对预检 + `--allow-stale-data` 仅调试（`:113` 还拒绝误用）✓ |
| 5 | 注释与 `nightly_targets` 漂移 | 注释已改成「Full flash is the release path…」；`nightly_targets.py:108/111` 明确 `readpico_nightly` 的扩展关系 ✓ |
| 6 | 文档/AGENTS 同步，删除 `readpico_jjwxc` 发布描述 | `private-book-source.md:138` 已写「only Read Pico release target = XIP」；**外层 `AGENTS.md` 今天才修**（`39e380c`，11 行命令/散文）——它此前一直指挥 agent 去构建 `.pio/build/readpico_jjwxc`，而 bundler 的 `ENVIRONMENT`/`OTA_LAYOUT`/六包描述的是 `readpico_pdf_jjwxc`。**还剩 1 处未改**：该文件第 8242 行仍在别的会话未提交的段落里（见下） |
| 7 | CI 断言三条 | 「packs 必含 core」= 第 2 条；「SHA256SUMS 必含 cjk_core」= **传递成立**（`verify_release_artifacts.py:227` 要求 SHA256SUMS 覆盖 manifest 里每个资产，而 core 是必需资产）；「镜像必含 PDF 符号」= 同一文件 `:260+` 校验 CPM1 magic/ABI/host-API/layoutKey（属 PDF 会话，正在被改） |

### 遗留（发版轮）

`AGENTS.md:8242` 仍写「`readpico_jjwxc`（发布目标）」，但那行**在别的会话未追加完的段落里**，
不由我改。要么他们自己改，要么发版轮在同步 public 时一并纠正 —— **不要为了统一口径去动别人
正在写的段落**。

### ★ 共享树里做部分暂存的教训（本轮差点提交别人的工作）

第一次我给 `AGENTS.md` 挑「只属于我的 hunk」，用的是「新增行里含 `readpico_pdf_jjwxc`」这个
子串判据 —— 结果 **7 个 hunk 全保留、暂存区出现 206/11**：别人那段新写的 §69.9 内容里**也提到
这个 env 名**，子串判据根本区分不了「我改的 env 名」和「别人提到这个 env 名」。
按行号范围筛（跳过 old line 40 与 8084 两个 hunk）拼 patch 又报 `corrupt patch`。

**可靠做法是不碰 patch**：用 `git show HEAD:AGENTS.md` 拿到正本，在内存里只做我那 11 行的替换，
`git hash-object -w` + `git update-index --cacheinfo` 把这个 blob 直接写进索引。
判据是**数字本身**：暂存应为 `11/11`（一行改一行 = 一加一删），出现 `206/11` 就说明裹进了别人
整段新增。提交后再验 `git diff --numstat` = 他们那 195 行仍未暂存、工作树内容完好、`git stash` 空。
⇒ 通则：**在共享树里做部分暂存，用「blob 重建 + 计数校验」，别用「按文本内容筛 hunk」**；
文本内容正是别人也会写的东西，计数不会撒谎。
## 15.9 阶段 2 命名分层之外的一半 + F-B 收口（2026-11-26）

`3a2c5222` / 外层 `2dd65e0`。**仍未构建前**做的事都有宿主测试；构建在同一天稍后启动，见 15.10。

| 改动 | 为什么 | 判据 |
|---|---|---|
| 载体改名为 `build/cjk_core_<tier>.dat`（+ 兼容别名 `cjk_core.dat`） | 15.6 的 tier 选择留下了新坑：两台共用一个文件名，后生成的 manifest 会描述一个已被前者覆盖的文件。载体本身仍是合法 CPFZ，头部检查全过 —— **只是阅读字体少了 4,600 字**。 | `test_system_font_pack` +4（含 tierless 路径仍是歧义别名的反向对照） |
| Plus 打包/刷机脚本按 manifest 解析核心 blob | `package_metalio_plus.py` / `flash_metalio_plus.py` 原先硬编码 `build/cjk_core.dat` | `test_data_layout` +4（含「把 3,500 塞进 core 行必须 SystemExit」） |
| Plus 打包输出的 flash 地址改为读 manifest | 打印的 `i18n 0xDD0000 / emoji 0xE30000 / core 0xE50000` 里有 **3 个是错的**（真值 0xDB6000 / 0xE0D000 / 0xE2C000） | 同一测试类断言「不得再出现 `flash at 0x…` 字面量」 |
| `generate_data_manifest.py --env <pio env>` | 表由 `nightly_targets.env_partition_csv()` 从 `platformio.ini` 解析；`flash_device.sh` 丢掉「env 名含 pdf ⇒ XIP」的子串猜测 | 实测：`readpico_pdf_jjwxc` → spiffs `0xdf0000`/2.0 MiB/tier 3500；`readpico_jjwxc` → `partitions_readpico.csv`/tier 8105 |
| F-B 关闭 | `build/data_manifest_plus.txt` 先前是**自洽的陈旧产物**（旧偏移 + 旧别名文件仍在，所以没有任何检查会红） | 重新生成后 6 行地址全部等于 header 推导值 |

### §5 命名分层的剩余部分（仍未做，需要构建）

`cjk_core_<tier>.dat` 消除了**产物文件**的同名冲突；**SD 上的 family 目录**仍叫
`CPYOSCJKCore`（与 FontExtras 下载包同名）。2a 的「绝不覆盖外来脸」已经挡住了数据损坏，
剩下的 `CPYOSCore3500/8105` 目录改名要动 `SdCardFontSystem.cpp` 的三处 `kFamilyName`
比较 + `font-extras/packs.json` + 站点清单（`manifest-v2.txt`），必须与站点资产同批改，
否则会造出「代码说 v2、Pages 只有 v1」的新漂移。

### 别的 agent 的脏文件里我看到的过时陈述（不动，留给作者）

- `docs/file-formats.md:1153` 仍写核心在 **spiffs +0x180000**（真值 `0x15C000`，
  `src/SystemCoreFont.h:20`）。该文件在别人的工作树里，按 §38 不去改。
- `.github/workflows/cpyos-plus-release.yml:216` 仍 `cp build/cjk_core.dat`；别名仍由
  生成器写，所以功能正确，但改用 manifest 路径会更贴合 15.9。

### 15.9a 发布装配器原本按「另一个布局」写地址（同日实测）

`scripts/build_cpyos_release.py` 用 `ENVIRONMENT = 'readpico'` 与
`TARGETS['readpico'].partitionsCsv` 决定 FLASH.md / install manifest 里的地址，而 CI 实际
构建与打包的是 `readpico_pdf_jjwxc`（XIP：spiffs `0xDF0000/0x200000`、core `0xF4C000`）。
dev 树里这两个值都指向**非 XIP** 表（spiffs `0xCD0000/0x320000`），public 树则是把
`TARGETS['readpico'].partitionsCsv` 直接改成了 xip 才让 0.8.0 的地址对上 —— 也就是
「一处真实知识被复制成两处、每台树各自修自己的」。

现在（同一提交）：

1. `ENVIRONMENT = 'readpico_pdf_jjwxc'`，并且**校验 build-dir 里的镜像确实来自该 env**
   （`.pio/build/<env>/firmware.bin` 反推），否则拒绝装配；
2. 分区表来自 `[env:…]` 的 `board_build.partitions`（`nightly_targets.env_partition_csv`），
   不再来自 target 声明；
3. `build/data_manifest.txt` 的 `partition/spiffs` 行必须等于该表的 spiffs base/size，
   否则 fail（实测：旧的 0xCD0000 manifest 被拒绝，`--env readpico_pdf_jjwxc` 重新生成后通过）；
4. `verify_release_artifacts.check_image()` 收到的是同一个 csv（`dict(target,
   partitionsCsv=csv_name)`），所以不依赖别人工作树里那份未提交的改动。

测试：`scripts/tests/test_cpyos_release_packs.py` 5 项 —— 六个角色齐全、逐个缺角色都必须
被拒（防止只检查第一个的循环）、blob 被换掉时 size+sha 报错、spiffs 不匹配时报错、
齐全时地址逐条等于 manifest。

★ **同步 public 时要处理的一件事**：public 的 `TARGETS['readpico'].partitionsCsv` 是
`partitions_readpico_xip.csv`，而它的 `readpico_nightly` env 派生出什么表还没有在 dev 侧
验证过（public 没有 15.1 的 `partition_layout_conflicts()`）。同步后第一次跑
`test_nightly_release`/`verify_release_artifacts` 若报 target/env 表不一致，**以 env 为准**
改 target 声明，不要反过来把 `[readpico_pdf_jjwxc]` 的 `board_build.partitions` 改掉 ——
后者是 0.8.0 真机在用的 XIP 布局。

## 15.10 构建轮：15.7 的 C++ 改动已编译并进镜像（2026-11-26）

`pgrep -fl "pio run|scons.py"` 为空后启动（ui-contract 的 build #18 已 SUCCESS 结束），
独立缓存 `PLATFORMIO_BUILD_CACHE_DIR=/tmp/cpyos_dev_core_2b_1795635409`：

```
readpico_pdf_jjwxc  [SUCCESS] Took 1135.40 seconds
RAM   94,256 B / 327,680 (28.8%)
Flash 5,927,483 B / 6,291,456 (94.2%)      # app0 余 363,973 B
```

判据不是「构建通过」而是「代码在镜像里」（§11 第 10 条）：

| 断言 | 方法 | 结果 |
|---|---|---|
| 15.7 的 core 判据四行日志真的被链进去 | `strings firmware.elf` | `repaired the core CRC marker from a content check`、`%s holds a %u-byte face, this build's core is %u; keeping the installed face`、`installed the core but could not write its CRC marker`、`installed core is %u bytes with CRC …` **全部命中** |
| RTL backup 改动进了目标文件 | `Typography.cpp.o` 里搜 `0x52544C0C` 的小端字节 | 目标文件 **2** 处、`firmware.elf` **6** 处 |
| 不是 §6 的 vendor-core 失效 | `esp_app_desc` | magic `0xABCD5432`、`project_name=cpyos-public`（共享 `libesp_app_format.a` 的元数据现象，§23.6g/§37），**不是** `arduino-lib-builder`；RAM 94,256 在 dev 正常区间 |

★ 这次构建**同时编进了别人工作树里未提交的改动**（`src/main.cpp`、`src/NetworkStartup.*`、
`lib/hal/HalPowerManager.*`、`src/activities/network/*`、PDF/i18n 一整套），所以它只是
**编译验证**，不是可发布镜像；`version=cpyos-0.8.0-7-g09de40fd-dirty` 也说明树是脏的。
★ **没有刷写任何设备**（用户要求；设备归 ui-contract）。因此下面这些还只是「能编译」：
core 自愈/不覆盖外来脸、`typography::apply()` 的 RTL 恢复、语言覆盖表头文件（无人 include，
按计划留给 阶段 4 的门与状态页）。

## 15.11 `scripts/tests` 全量发现跑在本树是红的（发版判据必须换）

`python3 -m unittest discover -s scripts/tests`（CI 用的正是这条，ci.yml:217，ubuntu runner）
在本机脏树（100 个未提交文件，多数属于 Wi-Fi/PDF/ui-contract 三个会话）的结果：

```
Ran 325 tests in 389.4 s
FAILED (failures=15, errors=57, skipped=7)
```

按模块：`test_reading_ui_regressions` 13、`test_ui_font_fallback` 11、
`test_ble_chapter_lifecycle` 8、`test_ui_chrome_icons` 6、`test_vector_gray_fallback` 3 …
按成因（抽样归类）：

| 数量 | 成因 |
|---:|---|
| 37 | 测试自带的宿主 stub **编译失败**（`CalledProcessError`）：真实 `GfxRenderer` 已有 `supplementalFontMap_`、`SdCardFontSystem` 签名已变，stub 没跟上 |
| 15 | 断言失败（源码文案/几何改了，测试桩仍是旧的） |
| 9 | stub 里 `#include <cassert>` 之类的 Apple clang 差异（`-Werror,-Wnon-c-typedef-for-linkage`，CI 的 ubuntu 不一定复现） |
| 5 | 依赖缺失文件（`FileNotFoundError`，本机没有该构建产物） |
| 2 + 1 | 解析源码的测试用 `substring not found`；`WifiSelectionActivity::showNetworkError()` 签名被 Wi-Fi 会话改动 |

★ **与我本轮提交无关**（逐个自证）：`test_system_font_pack`、`test_cpyos_release_packs`、
`test_language_font_coverage`、`test_rtl_fallback`、`test_nightly_release`、
`test_release_artifacts`、`test_plus_flash_manifest`、`ports/metalio_plus/test/test_data_layout`
**全部单独通过**；这 72 项里没有一项涉及我改过的文件（`lib/EpdFont/builtinFonts/*.h`、
`lib/GfxRenderer/**`、`src/activities/**` 我都没动）。

★ **对发版的后果（写进 §70.4 检查单）**：在这批 stub 修好之前，「CI 全绿」既不是充分条件
也不是必要条件 —— 发版判据必须是**具体命令 + 具体数字**：

```bash
python3 -m unittest scripts.tests.test_system_font_pack scripts.tests.test_language_font_coverage \
    scripts.tests.test_rtl_fallback scripts.tests.test_cpyos_release_packs \
    scripts.tests.test_nightly_release scripts.tests.test_release_artifacts \
    scripts.tests.test_plus_flash_manifest scripts.tests.test_emoji_pack
python3 ports/metalio_plus/test/test_data_layout.py
python3 scripts/generate_data_manifest.py --env readpico_pdf_jjwxc --check
python3 scripts/build_language_font_coverage.py --check
python3 scripts/build_ui_font_subset.py --check
```
本轮新增的四套宿主测试刻意**不依赖 fontTools、不依赖 GfxRenderer 桩**（自己读 sfnt cmap、
自己编译纯规则头），所以它们在 mac 与 CI runner 上结果一致 —— 这是它们能在红的总榜里
单独可信的原因。
★ 另一条待办：把这四套 + `--check` 三条写进 `docs/engineering/testing-and-debugging.md`
（若该文件被别人占用则留给发版轮），否则下一个人仍然只会跑 discover 然后被噪声误导。

### 15.11a CI 里从没跑过的字体资产闸门（同日补）

顺着上面那条发现：`ci.yml` 只装 pioarduino，**从不装 fontTools** ⇒
`build_ui_font_subset.py --check` 与 `test_system_font_pack` 的 5 项断言在 CI 永远跳过，
「提交的 `.def` 确实是提交 TTF 的压缩形态」这条保证其实没有任何自动步骤在执行。

补法（都能在本机跑，无需 fontTools）：

1. `build_ui_font_subset.py --check-carriers`：只用 zlib 比对
   `cpyos_han_sans.def ↔ CPYOSHanSansSC-UI.ttf`、`cpyos_ui_ext.def ↔ CPYOSWorldScripts-UI.ttf`
   与 `cjk_core_<tier>.dat ↔ 两个 core 源`；
2. `--check` 在缺 fontTools 时**明确退出 1** 并说明只跑了部分 —— 不把部分通过粉饰成全通过；
3. 逐语言 UI 覆盖契约（原本也要 fontTools）由 15.8 的
   `build_language_font_coverage.py --check` 用 stdlib sfnt 读取器承担，已实测在 CI 环境可跑。

测试：`CarrierCheckWithoutFontToolsTest` 3 项（真实树通过、篡改 carrier 必须 STALE+退出 1、
配对正确必须 0）。写这三项时顺带暴露并修掉一个真缺陷：`carriers_only_check()` 用
`relative_to(ROOT)` 打印路径，对仓库外的路径直接抛 `ValueError` —— 报告代码自己崩掉，
正是「闸门在最需要说话时沉默」的形状，已改成 `_rel()` 回退绝对路径。

## 15.12 磁盘见底：本轮已回收的与必须由用户授权的（2026-11-26 20:14）

发现时 **Container Free = 1.2 GB**，而 `crossmux-ui-contract` 正在跑 build #19
（`pio run -e readpico_pdf_jjwxc`）。§4.5 记过这个形状：卷见底时构建失败**长得像编译器 bug**，
本轮开始前它已经把我的构建逼到过一次 ENOSPC（§24 需 ~4.5 GB 峰值才能重装 Arduino core）。
`tmutil listlocalsnapshots /` 为空，没有可清理的本地快照。

**已删（只删能证明归属、且纯可再生的）**：

| 对象 | 大小 | 归属判据 |
|---|---:|---|
| `/private/tmp/cpyos_dev_core_2b_1795635409` | 586 MB | 本轮我自己 40 分钟前建的 SCons 缓存 |
| `repos/crossmux/.cache` | 748 MB | dev 树的 SCons 内容缓存；删前 `lsof +D` 确认**没有任何进程打开其中的文件**（正在跑的是 ui-contract 自己的树/缓存），`disk_hygiene.sh` 自己就把它标为「regenerable, safe to delete」 |
| 本轮探测残留（`i18n_probe/`、三个 `*_manifest_probe.txt`、`*.bak`、`langcov_syntax`） | 数十 MB | 本会话产物 |

结果：**1.2 GB → 2.3 GB 可用**。代价只是下一次 dev 构建慢一些（SCons 缓存需重建）。

**没有删、需要用户点头才能动的（归属不属于本会话）**：

| 对象 | 大小 | 为什么没动 |
|---|---:|---|
| `/private/tmp/dev_readpico_cache` | 2.9 GB | 名字不像本会话建的，很可能是 Wi-Fi 会话的构建缓存 |
| `/private/tmp/cpyos_uicontract_cache` | 2.7 GB | ui-contract 会话的缓存（#18 用的），它随时可能复用 |
| `/private/tmp/cpyos_v2_cache` | 1.8 GB | §50.6 那轮**特意保留**的最新缓存 |
| `/private/tmp/cpyos_release_final` | 1.3 GB | 同上（0.8.0 发版留底） |
| `cpyos_dev_bench / cpyos_*_20261124 / cpyos_uicontract_sim_cache` 等 | ≈3.9 GB | 都是 idle 的 SCons 缓存，但不是本会话建的 |
| `repos/crossmux/.pio` 1.8 GB、`.scratch` 2.8 GB、`~/.platformio` 7.2 GB | — | 正在用/不可再生代价高（§4.6 闸 2） |

⇒ 若要为 0.8.1 的发布构建腾出安全余量（目标 ≥6 GB），最便宜的一刀是把上面 idle 的
`/private/tmp/cpyos_*` 旧缓存删掉（约 8–9 GB），**这需要用户确认这些不属于还在跑的其他会话**。
命令：`bash exp/disk_hygiene.sh`（只报告）、`du -sh /private/tmp/* | sort -rh | head`。

## 15.13 ★ 15.9 的分层改名把 OTA 的 core 资源名弄丢了（2026-11-26 实测并已修）

写这条的起因不是去找 bug，而是核对 §8.1 的那句「用户这台 core 从未落地的设备，正是靠 0.8.1
这次 OTA 把 core 补齐」。为它查证设备侧 OTA 到底写不写数据分区（`src/network/OtaUpdater.cpp`
确实写：`readpico-packs.txt` → 逐个下载校验 → 擦写 → **回读再校验**，并且 `packRangeValid()`
第 240 行守住 `0x80000` 那 12 个出厂字节），顺着就撞开了命名链。

### 事实

| 环节 | 名字 | 证据 |
|---|---|---|
| `build/data_manifest.txt` 的 core 行（15.9 之后） | `build/cjk_core_3500.dat` | 实测当前树 |
| 发布目录里实际写出的资产名 | **`cjk_core_3500.dat`** | `read_data_manifest()` 用 `DATA_FILES.get(role, blob.name)`，而 `DATA_FILES` 里**没有 `core`** ⇒ 退回文件名 |
| 设备 OTA 请求的资产名 | **`cjk_core.dat`** | `generate_pack_manifest.py` 的 `ASSETS['core']`；且 0.8.0 已发布的资产就是 `cjk_core.dat`（`gh release view` 核对） |

两者不等 ⇒ 设备取 core 时 404。而 `installDataPacks(required=false)` 的既有语义是
**「app 更新仍然有用，数据包跳过」**（日志 `data packs skipped for this app update`），
所以 0.8.1 会**照常升级成功、照常启动、照常缺字**。这就是 C1 的形状被我自己重新造了一遍，
而且造在发版路径上。

### ★ 我上一轮的测试为什么没抓到

`test_cpyos_release_packs.py` 断的是 `xip['path'].endswith('cjk_core_3500.dat')`
——**源文件路径**。缺陷发生在**发布名**上，两者不是同一件事；夹具造出的 `build/core.dat`
更是恰好绕过了它。**教训：改名类改动必须断「改名之后，两个消费者仍然说同一个名字」，
只断其中一端等于没断。**

### 修法（不再把同一件事写两处）

1. `scripts/data_manifest.py` 新增 **`PACK_ASSETS`**（role → 发布名）作为唯一表；注释写明
   「设备按这个名字取包、0.8.0 已发布过它，所以别名不能跟着 tier 一起改」。
2. `generate_pack_manifest.py` 的 `ASSETS` 与 `build_cpyos_release.py` 的 `DATA_FILES`
   都改为引用同一张表；`published_asset_name()` 对**未登记的 role 直接失败**，
   不再 `blob.name` 兜底（兜底正是这次的缺陷形状）。
3. `build_cpyos_release.py` 新增 `check_pack_manifest_agreement()`，装配时逐行比对
   发布目录与 `readpico-packs.txt` 的**名字 / 分区偏移 / 大小 / SHA-256**，并拒绝多余行、
   重复行、畸形行。这是这一类问题的通用闸：哪天后又改分层、又挪偏移，都在装配期红。

### Plus 侧同源的两处（一并修）

- `scripts/build_cpyos_site.py` 的 Plus 安装清单只按 manifest 的**文件列 basename** 找资产
  （`cjk_core_8105.dat`），而 Plus workflow 发布的是别名 `cjk_core.dat` ⇒ Pages 构建会红。
  现在**先试别名、再试载体名**，两者都无才失败。
- 顺带补上真正缺的那道闸：**发布文件必须等于 manifest 描述的那一个**（size + SHA-256）。
  `build/cjk_core.dat` 是「最后一次生成是哪个 tier」的别名，Plus workflow 正是 `cp` 它；
  没有这道闸，Pages 安装器会把 3,500 载体当 8,105 刷进 Plus，**装完没有任何症状**。
- 未动 `cpyos-plus-release.yml`（别人的工作树里正在改，且它自己的 CI 作业只生成 Plus tier，
  别名此刻是对的）。留给发版轮：把那句 `cp build/cjk_core.dat` 换成按 manifest 解析的路径。

### 验证（本机，无需构建设备）

- 目标套件：`test_system_font_pack + test_nightly_release + test_release_artifacts +
  test_cpyos_release_packs + test_plus_flash_manifest + test_emoji_pack +
  test_language_font_coverage + test_rtl_fallback` → **Ran 118 tests OK (skipped=5)**
  （5 项跳过是缺 fontTools 的，15.11a 已记）；`ports/metalio_plus/test/test_data_layout.py`
  **7/7**；四条 `--check` 全绿（data manifest / pack manifest / 语言覆盖表 / 载体）。
- 变异（每条都必须红）：
  | 改坏 | 结果 |
  |---|---|
  | `published_asset_name` 退回 `blob.name` 兜底 | 红 3 项 + 错 5 项 |
  | `PACK_ASSETS` 去掉 `core` | 红（别名断言 + pin + 兜底断言） |
  | 别名整体改名（两端仍一致） | **红 5 项** —— pin 表就是为这种情况存在 |
  | Plus 候选里忽略别名 | 红 1 项 + 错 1 项 |
  | Plus 只去掉 size 检查 | 绿（sha 已覆盖）；只去掉 sha 检查 → 红（同尺寸不同字节那一例）；整条去掉 → 红 2 项 |
- `build/readpico-packs.txt` 之前是**5 行的陈旧产物**（没有 core），已重新生成成 6 行；
  这正是 §15.11 说的「build/ 里的产物会被别的会话留下」，现在 `generate_pack_manifest.py --check`
  能一句话判它新不新。

### §8.1 的结论修正

「0.8.1 OTA 能把 core 补齐」这句**仍然成立**，但依据从「清单带着它」换成了实测链条：
设备读 `readpico-packs.txt`（6 行、含 `cjk_core.dat @0x15c000`）→ 逐个下载并校验 →
写分区 → **回读校验**；并且发布装配现在会拒绝任何名字/偏移/大小/哈希不一致的组合。

### 15.13a 这些闸门进了 CI 与文档（同日）

- `ci.yml` 新增 **`Run font and data-layout gates`** 一步，跑三条**不需要构建**的闸门：
  语言覆盖表 `--check`、载体 `--check-carriers`、`ports/metalio_plus/test/test_data_layout.py`
  （后者一直在 `scripts/tests` 之外，`discover` 永远碰不到它，而它是 Plus 打包地址的唯一断言）。
  `generate_data_manifest.py --check` / `generate_pack_manifest.py --check` **没有**放进这一步：
  它们读 `build/*.dat`，在没有 app 构建的作业里必然红，属于发版轮命令。
- `docs/engineering/testing-and-debugging.md` 补上这组命令、哪些进 CI、为什么另两条不进，
  以及「packs.txt 陈旧 → 设备 404 → 更新仍然成功」这条后果。
- `docs/engineering/font-tiers.md` 新增「**载体文件名 vs 发布资产名**」小节：
  分层文件是构建产物，`cjk_core.dat` 只是「最后一次生成是谁」的别名，任何要正确的东西都必须
  走 `data_manifest.blob(..., 'core')`；发布名由 `data_manifest.PACK_ASSETS` 唯一持有。
- 核对过 §7 阶段 1 的「单一渠道」在文档/脚本层面已成立：`readpico_jjwxc` 只剩**开发 env**
  （两种 readpico 布局选不同 tier 的那条测试依赖它），`private-book-source.md` 明确
  「唯一发布目标是 `readpico_pdf_jjwxc`」。`repos/crossmux/AGENTS.md` 仍在别处写
  「今天的 release 构建的是 readpico_jjwxc」——那份文件按 §规则不由我改，且它此刻在别人工作树里，
  留给发版轮请作者更新。

## 15.14 ★ C1 的判定收紧：用户缺的那三个字只在 core 里，不在 app0 的 UI 脸上（2026-11-26 实测）

用 `scripts/font_cmap.py`（纯 stdlib sfnt 读取器，15.8 起就是覆盖表的判据）直接量四个源：

| 源 | 字节 | cmap | 拟 | 勾 | 综 | 璐 | 曦 | 玥 |
|---|---:|---:|:-:|:-:|:-:|:-:|:-:|:-:|
| app0 UI 脸 `CPYOSHanSansSC-UI.ttf` | 298,808 | **1,520** | 缺 | 缺 | 缺 | 缺 | 缺 | 缺 |
| XIP 载体 `cjk_core_3500.dat` | 971,556 | 3,639 | ✓ | ✓ | ✓ | **缺** | **缺** | **缺** |
| 宽载体 `cjk_core_8105.dat` | 2,555,704 | 9,044 | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| Pages 可下载的 `CPYOSCJKCore.ttf` | 2,553,580 | 9,031 | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |

### 这张表说明了三件事

1. **用户报的「晋江列表缺 拟/勾/综」是「core 完全没参与」的指纹**，不是「字表不够大」。
   这三个字在**两个 tier 里都有**，唯独不在 app0 的 UI 脸上 ⇒ 只要 core 注册成功就一定出字。
   这正面确认了 C1 的诊断，也说明 15.7 的 SD-first/判据修复正是对症的那一刀。
2. **「用户必须下载扩展字体才能解决吗」的答案按字分两类**（用户当时要求就这一点给出可核对的口径）：
   拟/勾/综**不需要**下载；璐/曦/玥这类人名用字在 **XIP 布局的 3,500 档里确实没有**，
   要么下载 Pages 的 8,105 核心包，要么等 0.9.0 换表把宽载体放进来。
   ⇒ 0.8.1 的 release notes 必须这样写，不能笼统说「缺字请下载字体」。
3. **tier 边界是布局算出来的，不是拍的**：XIP 的 spiffs 尾部只剩 28,857 B，
   而 8,105 载体要 1,640,306 B ⇒ 差 **1,611,449 B**。0.9.0 的表若不给数据分区留出这 1.6 MiB，
   readpico 就永远是 3,500 档。§9.1 的目标表要按这个数复核（见下）。

### 关于「SD 字族改名」（§5 / 任务 #6）：建议不改，理由换了

实测发布链路后，`/fonts/CPYOSCJKCore/` 这个目录名**同时**是：
设备分区载体的释放目标（`SystemCoreFont::releaseToSd()`）与 Pages `cjk-core` 包的安装目标
（`font-extras/packs.json` 的 `family`，且线上 `manifest-v1.txt` 确实在发它，200 + 2,553,580 B）。

同名在这里**是收益而不是事故**：8,105 是 3,500 的超集，下载完成后同一个目录里就是宽脸，
不会出现「窄脸和宽脸同时作为两个 supplement family 被注册、渲染器为某串挑了窄的那个」。
而数据损坏的风险已经被 15.7 的四条判据挡住（尺寸不同 = `ForeignSize` 保留、同尺寸不同内容 =
`ForeignContent` 保留、都不静默覆盖）。改名成 `CPYOSCore3500/8105` 反而会**造出**那个双 family
并存的新问题，还要连带改 Pages 清单。

⇒ 建议：**不改名**，把这条从「待办」改成「已判定不做」；真正该做的是把包含关系写成文档并钉成测试，
两条都已执行：

- `font-extras/README.md` 重写（`bb4af953`）。顺带发现它开头那句
  「firmware embeds the 8,105-character base face」**一直是错的**，而且已发布表里
  **漏了 `cjk-core` 这一包**（线上 `manifest-v1.txt` 从 11-16 起就在发 2,553,580 B 的它）
  —— 也就是说，唯一能解决璐/曦/玥 的那一步在文档里根本不存在；
- 覆盖关系由 `test_system_font_pack.DocumentedCoverageTest` 钉住（`4e250767`）：
  四面字数量 1,520 / 438 / 3,639 / 9,044、拟勾综 ∈ 两档且 ∉ UI 脸、璐曦玥 反之，
  以及 **3,500 必须是 8,105 的子集** —— 这条正是「同名就地覆盖即升级」成立的前提；
  若将来重导子集打破包含关系，下载会**减少**覆盖，测试会先红。
  三条变异（窄档退化为 UI 脸 / 宽档不再是超集 / cmap 读取器丢掉 Path 支持）都验证过变红。

需要用户点头的只剩「是否采纳不改名」这个决定本身（§13 第 5 条已按此改写）。

## 15.15 「分区直读注册」不能照字面做（2026-11-26 代码级核对）

推进阶段 2 前核对了两件事，结论都是**这条会崩或者已被更好的形态取代**，所以先记下来，
避免下一个人（或下一轮的我）按清单原话去写。

### 现状事实（代码级，非推断）

- `src/SystemCoreFont.h` 的公开面只有 `carrierPresent() / releaseToSd() / ready() /
  status() / problemName()`；**没有任何分区流读取口**。core 进入渲染器只有一条路：
  `releaseToSd()` 把载体 inflate 成 `/fonts/CPYOSCJKCore/CPYOSCJKCore.ttf`，
  `SdCardFontSystem.cpp:971/1027` 再把它当作 SD 字族发现并注册。
- 所以「SD 不可用」= **core 完全不可用**，阅读器只剩 app0 那 1,520 码位的 UI 脸
  （15.14 的表），这正是这张清单里第 1 条想补的洞。
- `TtfEpdFont::addStreamSource(style, read, ctx, fileSize)` 确实接受通用读回调，
  技术上能挂分区 —— **但**：AGENTS.md §43 记着本板实测过的同一形状崩溃
  （渲染任务栈在 PSRAM → `HalOtaSlot::read` → `esp_partition_read` 关 cache →
  `esp_task_stack_is_sane_cache_disabled()` 断言复位），当时的修复就是
  「PSRAM 栈的任务拒绝读内部 flash，改走 SD 回退」。字形栅格化发生在渲染任务上，
  所以**分区流式读会在每一次翻页时命中这个断言**。

### 安全形态（唯一一种，留给构建轮）

1. 在**主任务**（`SdCardFontSystem::begin()` 调用 `releaseToSd()` 的同一个上下文，
   栈在内部 RAM）里，若 SD 释放失败，则把载体 inflate 进一块 **PSRAM 缓冲**；
2. 用 `addResidentSource()` 注册那块缓冲（与 SD 大字体「Resident TTF … in PSRAM」同一条路径，
   已被实测覆盖）；
3. 入口处照 `deviceSecret()` 的先例加 `esp_ptr_external_ram(esp_cpu_get_sp())` 守卫：
   **调用方栈在 PSRAM 就返回 nullptr 并大声打日志**，绝不静默；
4. 预算判定沿用 §49 的规矩：至少 `rawSize + 128 KB` 连续 PSRAM 才做（971,556 B 的 3,500 档
   或 2,555,704 B 的 8,105 档都要量一次），失败就保持「只有 UI 脸」并让状态页/日志说明；
5. 这块缓冲**永不释放**（与 §16 断词表同理：字体家族描述符比调用活得久），
   所以它只应在「没有 SD」这一异常态存在 —— 有卡时一律走 SD 流式，不动 PSRAM 预算。

⇒ 阶段 2 的第 1 条已被改写成上面这五条；**没有设备窗口与足够磁盘之前不实现**，
因为它同时需要（a）真机确认没有把 §7 的内存余量压回 TLS 的悬崖，
（b）一次不带 Arduino core 重装的增量构建。

### 磁盘与构建窗口（本轮实况）

`df -h /` 现在 **2.1 GiB 可用**，§24 需要 ~4.5 GB 峰值才能重装 Arduino core；
`pgrep -fl "pio run|scons.py"` 为空（盒子空闲），但**增量构建也随时可能被别的会话的全量构建撞车**。
所以本轮只做不需要构建的工作（15.13 / 15.13a / 15.14 的脚本、闸门与文档），
C++ 侧留到「磁盘 ≥6 GB 且用户同意清理」的那一轮。

### 0.8.1 release notes 的口径（15.14 的直接产物，别写错）

- 可以说：**「拟 / 勾 / 综」这类常用字随 0.8.1 恢复**（它们在两个 tier 里都有，
  0.8.1 修的是「core 没有参与渲染」这件事）；
- 不可以说：**「所有缺字都能靠 0.8.1 解决」**。Read Pico 的 XIP 布局只装得下 3,500 档
  （spiffs 尾部余 28,857 B，8,105 载体要 1,640,306 B，差 **1,611,449 B**），
  人名用字（璐 / 曦 / 玥 等约 5,405 个）仍需「设置 → 阅读 → 扩展字体 → 中文核心（8,105 字）」
  或等 0.9.0 换表；
- 因此 §9 的 0.9.0 表必须给数据分区留出**至少 1.6 MiB**，否则 readpico 永远是 3,500 档 ——
  这把「换表」从容量优化题变成了功能题。

## 15.16 0.9.0 换表的真实约束：8,105 载体与 app 槽是零和的（2026-11-26 算清）

§13 第 4 条原来写的是「2.5 MiB 表下理论放得下（8105 包压缩约 1.6 MB）」—— **算错了**，
错在只看了载体本身，没把其余五包的对齐与 `0x80000` 洞算进去。用与
`generate_data_manifest.py` 相同的打包规则重算（4 KB 对齐、遇 `0x80000` 跳到 `0x81000`）：

| core 档 | 载体 | 六包打包后止于 | 2.0 MiB | 2.25 MiB | 2.5 MiB | 3.0 MiB | 3.125 MiB |
|---|---:|---:|:-:|:-:|:-:|:-:|:-:|
| 3,500 | 642,887 | **2,007,040 B** | ✓ 余 90,112 | ✓ | ✓ | ✓ | ✓ |
| 8,105 | 1,640,306 | **3,006,464 B** | ✗ | ✗ | ✗ 差 414,976 | ✓ 余 120,320 | ✓ 余 270,336 |

（今天 XIP 表的实测止于 2,068,295 B / 余 28,857 B，与上表 3,500 行一致，差值来自
`build/*.dat` 的实际大小与清单行相同。）

而 16 MiB 里能给 app 槽多少（固定开销：`0x10000` 头 + `pdfmod 0x1E0000` + coredump `0x10000`）：

| spiffs | 每个 app 槽 | 与今天的镜像 5,927,483 B |
|---:|---:|---|
| 2.000 MiB（现表） | 6,291,456 | ✓ 余 363,973 |
| 2.250 MiB（9.2 回退） | 6,160,384 | ✓ 余 232,901 |
| 2.500 MiB（9.1 目标） | 6,029,312 | ✓ 余 101,829 |
| **3.000 MiB（放 8105）** | 5,767,168 | ✗ **短 160,315** |
| **3.125 MiB（放 8105 + 余量）** | 5,701,632 | ✗ **短 225,851** |

⇒ **「readpico 自带 8,105 全字库」与「app 槽不动」在 16 MiB 上是互斥的**，差的就是 226 KB 那一档。
三条可选路径（§13 第 4 条已改写）：

1. **阶段 3 真把 app 缩 ≥226 KB**：目前唯一有实测依据的是 §45 之后仍然存在的内置位图族，
   但 C7 已证「grep 不可达 ≠ 运行时不可达」——必须先有 `CMD:FONTGRAPH` 的运行时字体图（设备轮），
   不能拿旧估算当承诺；
2. **pdfmod 移出 flash**（引擎进 SD/下载），腾出 1.875 MiB ⇒ app 槽 6,694,912 B，
   8,105 与增长余量同时成立。代价：变砖/无卡设备上 PDF 不可用（引擎本来就在分区里是为了
   「刷完就能读 PDF」）；
3. **维持 3,500 档 + Pages 下载 8,105**（今天的行为）：0.9.0 只需把 spiffs 提到 2.5 MiB
   给 i18n/core 留增长，字库覆盖度问题交给字体扩展包。

判断依据要写清楚：**选 3 就是接受「人名生僻字需要用户联网下载一次」**（15.14：XIP 的 3,500 档
缺璐/曦/玥，5,405 个字在 8,105 里才有），选 1/2 才是「自带」。这是产品取舍，留给用户拍板。

## 15.17 OTA 布局守卫的基线本身就是陈旧的（2026-11-26 实测并修）

`check_ota_layout` 之前那两行硬比较的是 `app1 != 0x740000 or spiffs != 0xE70000`
——**0.8.0 之前的布局**。而当前两张 readpico 表都不等于它：

| 表 | app1 | spiffs |
|---|---:|---:|
| `partitions_readpico_xip.csv`（`readpico_pdf_jjwxc`，0.8.0 实际发布） | 0x610000 | 0xDF0000 |
| `partitions_readpico.csv`（非 XIP） | 0x670000 | 0xCD0000 |
| 守卫里的常量 | 0x740000 | 0xE70000 |

⇒ 任何一次装配都被判成「布局迁移」。它没炸只有一个原因：CI 一直传
`--full-install-only`（`cpyos-release.yml:149`），旗子把守卫短路了。
所以 0.8.1 想按 §8.1 放行 OTA 时，会在装配第一步就被拒绝，而且报错信息说的是
「this tree moved app1/spiffs」——一句对当时状态**正确但对现在毫无意义**的话。

改法（本轮提交，见 `git log -- scripts/build_cpyos_release.py`）：基线抽成 **`OTA_LAYOUT`** 常量并注明「等于上一次要求人人完整安装的
版本真正发布的布局；只有在随一次『所有人都要完整安装』的发版时才允许改」。
`check_ota_layout()` 成为纯函数，`OtaLayoutBaselineTest` 四条：

- 基线必须等于 `[env:readpico_pdf_jjwxc]` 真正解析出的表（防「改了表忘了搬基线」，
  也反向防「改了基线却没改表」）；
- XIP 表 → 允许 OTA；
- 旧 0x740000 表与非 XIP 表 → 都按迁移拒绝（两个都得红，否则循环只检查第一项）；
- `--full-install-only` 时任何布局都放行。

★ **还补了一条“守卫真的被调用”的断言**：把 `check_ota_layout(...)` 从 `build()` 里删掉时，
其余测试**全绿**（它们直接调函数），也就是说发版流程可以悄悄失去这道闸。
现在用 `inspect.getsource(bundle.build)` 钉住两处调用（布局闸 + 15.13 的 pack 一致性闸），
两条删除变异都变红。这与 §11 第 10 条「条件编译的修复必须证明那条分支真的被编进去」同源：
**测过函数 ≠ 函数在流程里**。

顺带清掉 `docs/cpyos/release.md` 里两条已经不成立的“已知缺口”（守卫常量、
以及「Pages 会因缺 `manifest-upgrade.json` 失败」—— `build_cpyos_site.py:310`
的 `OTA_MANIFESTS` 跳过早已支持无 OTA 清单的发版）。

验证：`test_cpyos_release_packs` **27 项全过**；三条变异（基线回退、布局闸删除、
一致性闸删除）分别红 3 / 1 / 1。

## 15.25 位图字体回收的实测口径：`absent` 有三种含义（2026-11-26）

阶段 3 的第一次尝试（C7）用源码 grep 判"未使用"，结论是错的：内置位图字面是被
fallback / preferred 绑定表（`main.cpp`、`UITheme.cpp`）引用的，不是被自己的名字引用。
本轮换成**链接图**：新增 `scripts/font_flash_cost.py`，把 GNU ld map 解析成
`section -> [{bytes, object}]`，按族汇总实际进镜像的 `.rodata` 字节。

### 实测（两份 map，都来自本机今天的构建，非估算）

| 族 | `readpico_pdf_jjwxc` | `metalio_plus` |
|---|---:|---:|
| `notosans_cjk (UI bitmaps)` | **0（未编译）** | 0（编译但被 gc） |
| `notosans (latin bitmaps)` | 261,448 B / 65 段 | 261,173 B / 64 段 |
| `ubuntu_12` | **124,658 B / 24 段** | 0 |
| `notoserif_title` | **203,099 B / 4 段** | 0 |
| `chinese_chess_16` | **1,827 B / 5 段** | 0 |
| `calculator fonts` | 3,426 B / 10 段 | 3,426 B / 10 段 |
| `cn ui charset tables` | 0 | 0 |

对得上既有记录，因此解析本身可信：`notoserif_title_23.h:11` 的
`notoserif_titleBitmaps[190955]` = map 里的 `0x2e9eb`，正是 §6.1 记的 191,467 B 总量
（位图 + 区间/字形表），chess 1,827 B 与 §6.2 一致。

### ★ 关键口径：**0 字节不等于"可以删"**

同一个"0"有三种成因，删不删的结论完全不同：

1. **根本没编译**——`notosans_cjk_*` 在 readpico 侧属于这一类。`lib/EpdFont/builtinFonts/all.h:8-22`
   在 `CROSSPOINT_SYSTEM_FONT_PACK` **且** `CROSSPOINT_FONT_PACK_EMBEDDED` 时不 include
   任何 `notosans_cjk_*.h`，注释直接写了原因（"the 3,500-glyph bitmap is unreachable and not
   linked (it cost 341 KB)"）。⇒ **删头文件从 readpico 一个字节都省不出来**；而且
   `[c3_hardware]`（platformio.ini:332）只定义 `SYSTEM_FONT_PACK`、不定义 `EMBEDDED`，
   走 `#if !defined(...EMBEDDED)` 那条，**故意保留 8pt 位图**（all.h 注释：app-only OTA 之后
   它们的包可能不在，"a readable 8pt UI beats tofu"）。
2. **编译了但被 `--gc-sections` 丢掉**——Plus 侧的 `ubuntu_12`/`notoserif_title`/`chinese_chess_16`
   属于这一类，判据不是猜测：`all.h` 只被 `src/main.cpp` include，而这三者的 include
   **不在任何 `#if` 里**（`chinese_chess_16.h`、`ubuntu_*.h` 是无条件行），
   Plus 的 map 里又确实有 `notosans_8_regular`、`calculator_18` ⇒ Plus 确实编了 all.h 的
   `#else` 分支，却没有任何保留段引用它们。
3. **模式没命中**——`cn ui charset tables` 两边都是 0，但 `cn_i18n_chars`/`cn_common_chars`
   不一定以 `.rodata.<sym>` 形态存在（可能并进字符串池或以别的符号名前缀），
   所以这一行是**测量缺口，不是"免费"**。别把它当成可删证据。

### 对阶段 3 的直接结论

- 出货的 readpico 配置上，真实可回收候选是 **`notoserif_title` 203,099 B**、
  **`ubuntu_12` 124,658 B**、latin `notosans` 261,448 B；chess 只有 1,827 B（§6.2 已判定
  它是厂商 `sthei` 子集、插件化拿不到字体注册 ABI，收益太小）。
- **删任何位图族的前置条件没变**：阶段 3 第 2 条要求"逐族判在**每个出货配置**里都不可达"。
  现在有两个配置（readpico_pdf_jjwxc、Plus），还缺 **C3/`readpico` 无源目标的 map**，
  而 C3 恰好是唯一被注释点名"要保留 8pt"的那个。⇒ **本轮不删任何字体头文件**，
  只把口径和数字钉在这里；C3 map 需要一次 C3 构建（§6 配方 + `sdkconfig.default` 兜拷），
  留给下一个纯构建窗口，不与本轮的 core 链改动混在一起。
- Plus 侧不需要任何动作：它已经在 gc 掉这些表，回收收益为 0。

### 工具的测试与被咬到的地方

`scripts/tests/test_font_flash_cost.py` **7 项**，两条变异各红在正确的断言上：
把 `/DISCARD/` 区域忽略 ⇒ `test_discarded_sections_are_not_counted` 红；
让 `.text` 行清掉 pending 段名 ⇒ `test_a_code_line_does_not_drop_a_pending_data_section` 红。
两条都是**真实形状**：ld 对长段名换行（名字一行、地址/大小/对象下一行），
`/DISCARD/` 里放的是链接脚本自己的模式而不是 gc 结果（把它当镜像成本会虚高），
以及"名字行与大小行之间可能插进别的段"。
写测试时先按记忆假设了实现（`head/parts` 状态机、缺失 map 会 `SystemExit`），
结果两条断言都红——**红的都是我的假设，不是代码**：工具只跟踪数据段，缺失 map 是
`return 1`。已改成断言真实契约，而不是把实现改得迎合测试。

## 15.26 cmap 解析"四份合并"的实际边界（2026-11-26）

任务清单里写的是"4 份 cmap 解析合并为一份"。**实测下来这个描述是错的**，
逐函数看过之后只有 1 份是真重复：

| 位置 | 形态 | 判定 |
|---|---|---|
| `scripts/build_emoji_subset.py:91` | `TTFont(...).['cmap'].tables` 取并集 | **fontTools 包装**，该脚本本来就要 fontTools 做子集化；换成手写 sfnt 反而增加风险 |
| `scripts/build_font_extras_assets.py:83` | 同上 | 同上（还要 wght 实例化） |
| `scripts/tests/test_emoji_pack.py:32` | 手写 sfnt（fmt4/fmt12，stdlib） | **真重复**，与 `font_cmap` 同一依赖层级 ⇒ 已删除，改调 `font_cmap.rendered_codepoints(TTF)` |
| `scripts/font_cmap.py` | 手写 sfnt + `cmap_subtables` / `rendered_codepoints` / `cmap_codepoints` | 正本 |

合并前先对拍，而不是直接改 import：三份在**三个出货资产**上结果逐位相同
（emoji 250 / UI 1,520 / Core 3,639 码位，`==canon:True ==rendered:True`），
所以这次替换是行为中性的。顺带量到一个有用的事实：**自有字体上 canonical 与
rendered 完全相等**（没有 Mac Roman (1/0) 子表），⇒ §15.21 引入的
`rendered_codepoints` 口径差异只在**第三方 SD 字体**上才起作用，
对我们自己的覆盖契约不构成回归。

### 顺手修掉正本的一个真缺陷

`font_cmap` 的三个入口只认 `pathlib.PurePath`，**传 `str` 会一路掉进
`TypeError: a bytes-like object is required, not 'str'`**（在 `_tables()` 里），
读起来像"这不是字体"而不是"参数类型不对"。已加 `_as_bytes()` 统一接受
bytes / Path / str，三个入口共用。这是我做对拍时被咬到才发现的——
之前所有调用方都恰好传 Path，所以从没暴露。

### ★ 变异测试的这次险情要记进纪律

第一次验证"改完 import 之后测试还咬不咬"时，我用
`src.replace('    return cps\n\n\ndef cmap_of', ...)` 做破坏，`assert bad != keep` 通过、
跑测试 rc=0 无红——**看起来像"测试是摆设"**。真因是文件里有 **5 个 `return cps`**，
我的锚点命中的是 `cmap_codepoints` 那个（`test_emoji_pack` 根本不调它），
破坏没进到被测函数。改成**先按函数名定位、断言替换发生在该函数体内**，
再跑 ⇒ 正确变红 `test_user_visible_codepoints_are_covered`
（`missing emoji: U+1F600, U+1F34E, ...`），恢复后 3/3 绿。

⇒ 与 §15.13/15.20/15.21 同一族的第四种形态：**"文件变了"不等于"改到了被断言的那段"**。
变异步骤必须断言*落点*（在哪个函数里），否则一次错位的破坏会把一个有效的门禁
误判成装饰性的——这比没有变异测试更糟，因为它会让你去"修"一个没坏的测试。

`test_system_font_pack` 与 `test_font_extras_manifest` 共 **31 项**在改动后仍全过。

## 15.27 阻塞式字体门：规则已落地，但今天的档位下**它没有触发对象**（2026-11-26）

用户要求的"选择超出范围的语言时阻塞式要求下载扩展字体"，规则本身写成了纯决策头
`src/LanguageFontGate.h`（`Decision decide(Request)` + `intercepts/unsupportedScript/
rendersFromApp0/packsMissing/mayFallBack`），宿主测试
`test/language_font_gate/run_language_font_gate_test.sh` **84 项 + 3 条变异全红**
（忽略 packsMissing / 永不 refuse / Back 总是放行，各红在对应断言上）。
刻意做成纯函数而不是直接改 UI：`SettingsActivity.cpp` 与 `FontExtrasActivity.cpp`
正被其他会话改（本轮不得动），接线只是两个调用点。

### ★ 实测结论：**当前 0 个语言会进这道门**

按生成表逐语言打印（`maskFor & kDownloadableMask`）：

| 分类 | 语言 | 数量 |
|---|---|---|
| 需要可下载包（会进阻塞门） | **无** | **0 / 36** |
| 必须直接拒绝（`kNeedsShapingFace`） | 阿拉伯语、波斯语（mask=0x60） | 2 |
| app0 可绘（含作后备出口） | 其余 | 34 |

原因是覆盖表量的是**内置 UI 文案**（35 份翻译 YAML）对 app0 两张面
（UI 子集 1,520 + `cpyos_ui_ext` 438 码位）的缺口，而今天的档位把这部分**已经补满**了：
所以"切到某个语言 → 整屏豆腐"这个场景在 UI 层不存在，阻塞下载门没有触发对象。
真正仍然存在缺口的是**阅读内容**（书名/正文超 8,105、韩/泰/阿拉伯正文、emoji），
那是 §45.3 / §59 的字体扩展路径，不是语言选择路径。

### 因此 0.8.1 的处置（写下来，避免下一轮又去"实现闸门"）

1. **现在唯一有用户价值的分支是拒绝**：阿拉伯语/波斯语在语言选择器里必须走
   `STR_NOT_AVAILABLE` 一类的显式拒绝 + 原因，而不是静默切过去出一屏 shaping 豆腐。
   这条依赖 `mustRefuse()`，与上面的 0-gated 结论无关，是**真会触发的**。
   接线点在 `SettingsActivity` 的语言选择路径（脏文件，待空窗）。
2. **阻塞门规则先以纯函数 + 测试入库**，UI 接线与它的第一批真实用户一起落地；
   现在接就是一份 0 命中的死代码（本项目反复警惕的那类）。
   `run_language_font_gate_test.sh` 会打印 `languages the table currently gates: N`，
   **N 一旦不为 0 就是接线信号**——这是刻意留在测试输出里的绊线，不是日志噪音。
3. 测试用**合成 requiredMask**（`kNeedWorldPack`）驱动阻塞分支，而不是拿某个语言当"超出范围"：
   第一版我拿越南语当例子，5 项直接红——因为表里越南语 `missing=0`。
   **红的是我的假设，不是规则**（与 §15.25 那次同源）。规则不该被今天的档位内容绑死。

## 15.28 无 SD 的 core 常驻兜底：实现落点与两处自伤（2026-11-26，构建验证中）

§15.15 把"分区直读注册"改写成五条安全形态后一直挂着（"没有设备窗口之前不实现"）。
本轮把**代码**做完并交给构建验证，设备侧"拔卡开机"验收仍留在任务 #5/#8 里。
实现前先核对了真实磁盘与构建窗口，没有照抄 §15.15 写的旧数字：
`df -h /` = **2.1 GiB** 可用、`pgrep -fl "pio run|scons.py"` 为空、
`.pio/build/readpico_pdf_jjwxc` 在位、`sdkconfig.crosspoint` mtime **新于** `platformio.ini`
⇒ 按 §15.22 的判据这次是增量构建、不会重装 core。**也正因为只有 2.1 GiB，这次沿用树内
`.cache` 而不是另开空缓存目录**——§38.4 的"每会话独立缓存"目的是防跨树 `esp_app_desc` 污染，
同一棵树同一个 env 复用缓存不违反目的，而空缓存要写下的量此刻放不下。

### 实现（5 个编辑点，只碰 4 个文件）

- `src/SystemCoreFont.h/.cpp`：新增 `installResident()` / `residentData(&len)`，
  并把 `releaseToSd()` 里的解压段抽成共享的 `inflateCarrier(raw, freePsram)`
  （**必须共享**：两条路径若各有一份 CRC 校验，坏载体就会从另一条路变成阅读字面）。
  三条守卫按 §15.15 落地：调用方栈在 PSRAM ⇒ 直接拒绝并打
  `refused: called from a PSRAM-stack task`（§43 那个 `esp_task_stack_is_sane_cache_disabled`
  断言就是这个形状）；最大**连续** PSRAM < `rawSize + 128 KB` ⇒ 拒绝并记 `PsramShort`；
  缓冲区**永不释放**（字体家族描述符比调用活得久，与断词表同理）。
  `#else`（非内嵌载体 / 无 PSRAM / 非 ESP 平台）加空桩，返回 false/nullptr。
- `src/SdCardFontSystem.cpp:150`：`begin()` 里 `releaseToSd()` 之后，
  `if (!faceOnSd()) installResident();` —— 主任务、内部 RAM 栈，唯一允许读分区的上下文。
- `src/SdCardFontSystem.{h,cpp}`：`TtfSource` 增加**借用**形态
  （`borrowed` / `borrowedLen`）+ `adoptBorrowedSource()`，`addTtfSourcesFrom` 优先走借用分支。
  ⇒ 不再为了复用同一条注册路径而把已经躺在 PSRAM 的 ~1 MB 再复制一遍。
- supplement 循环里：`family == nullptr && name == kFamilyName && residentData()` 成立时
  走内存字面，其余逻辑（reader 预算 4 MB / 1 MB 前缀 / 1 MB 字形缓存、`isCore` 语义）不变。

### ★ 两处我自己写出来又抓到的伤，值得留在文档里

1. **抽 `inflateCarrier` 的第一版把 `releaseToSd()` 整个删掉了。** 补丁用
   `src.index('  const esp_partition_t* partition = spiffsPartition();')` 定位，而这一行在文件里
   **出现两次**（`probe()` 里也有一次）——`index()` 命中的是我先插入的 helper 之前那处，
   于是切片跨过了整个函数体，替换后剩下 `bool releaseToSd() { return false; }`。
   症状是 grep 到 `releaseToSd now:` 打印出来的空函数，**不是编译错误**（返回值类型碰巧还合法）。
   修法：把锚点搜索**限定在 `bool releaseToSd() {` 到该函数 `}` 之间**再替换，
   并在动手前 `assert count(anchor) == 1`。第二次运行正是这条断言拦住了同一个锚点。
   ⇒ 与 §15.26 那条同源：**改代码前的断言要断"锚点唯一"，不是断"字符串存在"**；
   而恢复手段是 `git checkout --`，所以**动手前先确认该文件是干净的**（这次是）。
2. **借用分支引入过一次 `family` 空指针解引用。** `const auto* regular = family->findFile(0, 0);`
   在我新加的 `filePath` 守卫**之上**，而 resident 情形下 `family` 恰恰是 nullptr
   ——`filePath` 躲开了，`findFile` 没躲开。已把两行都改成 `family != nullptr` 条件式并注释说明。
   ⇒ 加"可以是空"的新分支时，要顺着往下看**已有代码里第一个解引用点**，不是只看自己要改的那行。

### 构建轮实况：两次失败都不是代码

- **attempt 1**（21.98 s）：`*** [firmware.bin] Error 2` —— 是我自己 `pkill` 掉旧构建树的
  SIGTERM 表现，且那次构建**根本没编到我的文件**（日志里 0 次提及）。
- **attempt 2**（270.73 s）：`src/SystemCoreFont.cpp:339: error: assignment of read-only variable 'ok'`
  —— 我抽 `inflateCarrier()` 时顺手给 `ok` 加了 `const`，而 CRC 不符时要写 `ok = false`。已去掉。
- **attempt 3**（514.30 s）：`ld: final link failed: No space left on device`，
  当时 `df -h /` = **126 MiB（100% 满）**。§4.5 记过这条：**卷满时失败长得像工具链/链接器 bug**。
  两个 `.o` 都在（`SystemCoreFont.cpp.o` 08:16、`SdCardFontSystem.cpp.o` 08:11，都比我的源文件新），
  ⇒ **代码编译通过，卡的是磁盘**。
- 处置：只删**本会话自己**的两个闲置 release 缓存（`/private/tmp/cpyos_v2_cache` 1.8 G、
  `cpyos_release_final` 1.3 G；`lsof +D` 确认无人持有，mtime 分别 11-24 / 11-25）。
  **没碰** `cpyos_uicontract_cache`（2.7 G，7 分钟前还在写 = 别的会话在用）和
  `dev_readpico_cache`（2.9 G，归属不明）。树内 `.cache`（663 M，可再生）保留 —— 它让增量构建快得多，
  磁盘够了就不值得删。126 MiB → **3.2 GiB**。

⇒ 记录这条是为了：**下次看到 `Error 2` / `collect2` 先 `df -h`，再怀疑代码**（§4.5 的同一个坑，
这轮又踩了一次，只是这次日志足够直白）。

### 验收判据（构建完成后）

- 构建 `[SUCCESS]` 且改动文件零 warning；`esp_app_desc.project_name` 仍是 `crossmux`
  （不是 `arduino-lib-builder`，§6 判据）。
- `nm firmware.elf` 里 `system_core_font::installResident()` / `residentData()` 是已定义 `T`
  （§11 第 10 条：条件编译的修复必须证明进了镜像）；`strings` 有
  `refused: called from a PSRAM-stack task` 与 `resident core installed`。
- 真机（待设备窗口）：拔卡开机 → 日志出现 `no SD card; ...` 之后紧跟
  `resident core installed: 949 KB tier 3500`，且阅读器仍能给 拟/勾/综 出字形；
  插卡正常启动时**不得**出现该行（有卡一律走 SD 流式，不动 PSRAM 预算）。
- 内存副作用要量：常驻 949 KB 只在无卡态存在；有卡时 PSRAM free 不应比本轮前少。

### 阶段 2 第 7 条的覆盖审计（同日核对，别当成已全绿）

按四个点名场景逐项核对 `test/system_core_font_check/`（不是按记忆宣布完成）：

| 点名场景 | 实际覆盖 | 位置 |
|---|---|---|
| carrier 缺失 | 覆盖（`NotInstalled` ×5、`Unreadable`/`NoPartition` ×4） | 纯规则宿主测试 |
| 用户装 8105 后不被覆盖 | 覆盖（`ForeignSize` ×5 / `ForeignContent` ×5 / 更宽脸 ×10） | 同上，含 2 条变异 |
| **CRC 不符** | **纯规则里没有同名断言**：`ForeignContent` 判的是"SD 上那张脸与载体不同"，
  而**载体自身 rawCrc 校验**发生在 `inflateCarrier()`（设备侧、`esp_partition` + tinfl），
  只能靠构建 + 真机验证。本轮把这段抽成共享函数后，两条安装路径共用同一道 CRC 闸，
  **没有**出现"一条有一条没有"的漂移 | `src/SystemCoreFont.cpp` |
| 只刷 app（数据分区是旧的） | 由 §15.20 的 tier 标签 + `BadCarrier`/`NotInstalled` 判据覆盖（同一测试） | 纯规则 |

⇒ 阶段 2 第 7 条**不能勾掉**：载体 CRC 那条要等真机窗口，故意翻转一次数据分区里的载体字节
（或刷一份旧包）看日志 `core carrier CRC mismatch` 才算验过。

### ★★ 第三处、也是最值钱的一处：兜底路径本来是**死代码**

`ensureLoaded()` 往 `families` 里塞核心字族的那一行是
`if (system_core_font::faceOnSd() && …) families.insert(…)` ——
**门控在 `faceOnSd()` 上**。而"没有 SD"恰恰是 `faceOnSd()` 为假的情形，
所以名字根本不会进 `families`，我在 supplement 循环里新加的内存分支**永远不会被执行**。
兜底代码写完了、编得过、日志一行也不会出现。已把门控改成
`faceOnSd() || residentData(nullptr) != nullptr`。

⇒ 教训：**新增一条"异常态才走"的路径时，要顺着往上找是谁决定这条路径进不进得来。**
本轮我是从"注册点"往下写的（begin → installResident → supplement 分支），
一路都自洽，唯独没检查**字族名字进入候选列表**这一步本身也被正常态的门控挡着。
构建成功和静态检查都抓不到它——只有真机拔卡开机，或者像这样把调用链反着走一遍。

另外记一笔流程：第一次构建是在这两处修正**之前**启动的，验证的是旧树，已 kill 重启。
**构建结果必须对应你即将提交的那份树**，否则"[SUCCESS]"证明的是别的代码。

### 抽取的等价性证明（第二次尝试才算数）

第一次用"手工切片 + unified_diff"比对 `inflateCarrier()` 与原 `releaseToSd()` 里的段，
结果是**假的**：我把原块截到第一个 `heap_caps_free(compressed);`，而这一行在文件里出现两次，
于是尾部相同的行被报成"新增"。**切片错了的 diff 比没有 diff 更危险**，因为它会给出自信的错误结论。

换成集合归属判定（去注释、折叠空白后，helper 的每一行是否本来就在 pristine 文件里）：
38 行里只有 **3 行**是新的 ——

1. `bool inflateCarrier(uint8_t* raw, const size_t freePsram) {`（抽取必需的签名）；
2. `return ok;`（把结果交回调用方必需）；
3. `if (freePsram < g_header.rawSize + 256u * 1024u + g_header.compressedSize)`
   —— 原来的 `need + g_header.compressedSize`，而 `need = g_header.rawSize + 256u * 1024u`，
   代入即恒等（helper 拿不到 `releaseToSd()` 的局部 `need`，只能展开写）。

其余 35 行逐字符等于正本 ⇒ 抽取是**行为保持**的，不是"看起来没改"。

## 15.29 本轮新增/修改文件的同步归属（2026-11-26）

上面的 16.1a 是本节要同步进 §16 清单的增量；分类依据是 `git log --diff-filter=A --name-only` 的实际输出。

### 16.1a 本轮新增文件（2026-11-26 晚，`git log --diff-filter=A` 实测，不是回忆）

§16 的 A–F 分类写于本轮工作之前，下面这些**当时不存在**，同步时必须补进清单，
否则 0.8.1 会把它们留在 dev：

**要同步（dev → public，A 类：public 里根本没有这些路径）**

- `scripts/font_flash_cost.py`、`scripts/tests/test_font_flash_cost.py`（链接图字体成本，§15.25）
- `scripts/tests/test_plan_doc_integrity.py`（方案结构自检，§15.23 的教训）
- `src/LanguageFontGate.h`、`test/language_font_gate/GateTest.cpp`、
  `test/language_font_gate/run_language_font_gate_test.sh`（阻塞门规则，§15.27）
- `scripts/tests/test_system_core_font_api.py`（声明↔两分支定义集合的闸门，§15.33）

★ **本文件不进 public**（这里与 §15.29 之前互相矛盾，现在统一到"不同步"）：
public 确实跟踪 `docs/plans/`（`git ls-files` 实测 8 个），但那 8 个是**设计/路线图**文档；
本文件是执行日志，内容含别的会话的 WIP、dev 侧调试路径与 §16.7 那条 SSID 讨论。
把它原样发布等于替整棵树做公开决定。若将来要给公众一份可读版本，那是**另一次刻意动作**
（浓缩成设计文档），不是同步的顺手副产品。
（SSID 已经先去掉了，那条修改仍然保留 —— 内部文档也不该带用户网络名。）

**不要按"dev 新增"同步（它们本来就来自 public / 别的会话）**

- `site/plus-flasher.js`、`site/vendor/plus-flasher/**`、`ports/metalio_plus/**`、
  `docs/releases/0.8.0.md`、`docs/releases/plus-0.8.0.md`、
  `src/activities/settings/UsbDownloadModeActivity.*`
  —— 这些是 §69.6–§69.9 从 public 回灌 dev 的东西，`--diff-filter=A` 只看 dev 历史，
  会把"回灌"显示成"dev 新增"。**按内容判存在性（§16 的 B/F 规则），不要按提交方向判。**

**修改过、要走 B 类整文件覆盖的**：`scripts/font_cmap.py`（`_as_bytes` +
`rendered_codepoints`）、`scripts/tests/test_emoji_pack.py`（删内联解析）、
`src/SystemCoreFont.{h,cpp}`、`src/SdCardFontSystem.{h,cpp}`（常驻兜底，§15.28，待构建通过）、
`lib/I18n/I18n.cpp` + `src/activities/settings/LanguageSelectActivity.cpp` +
`scripts/tests/test_language_save_feedback.py`（§15.27 的选择器/加载路径一致性）。
★ 这里原来写了一句"public 里有一个 dev 没有的 `languageFontGate()` 块"—— **是编的**：
`grep -c languageFontGate` 在**两棵树都是 0**。实测差异只有我自己那一处接线
（public 仍是改前基线：三个调用点还在问 `isLanguagePackAvailable`），
所以同步就是整文件覆盖，但**覆盖前必须再 diff 一次**确认没有别人的 hunk 混进来（共享 dev 树，
文件归属是移动目标）。
- `src/FontExtrasFormat.{h,cpp}`、`scripts/build_font_extras_manifest.py`、
  `scripts/tests/test_font_extras_manifest.py`（FEXT2 解析与生成器的 `--format`，§15.32；
  编辑前三者 `git status` 均干净）。**宿主测试与 runner 在外层 cpyos 仓**
  （`src/FontExtrasFormatTest.cpp`、`src/font_extras/run_font_extras_format_test.sh`），
  不在固件仓历史里，所以"同步进 public"对它们不适用 —— 但它们同样是发版判据的一部分，
  别只盯固件仓的 `git show --name-only`。

### 接线实况与一个必须让你知道的副作用（2026-11-26）

★ **这里原来的判断是错的，已更正**（保留错误过程，因为它是方法教训）：
我一度以为 `I18n::isLanguageAvailable()` 是"选择器与加载路径共用的唯一谓词"，
于是只改了它。`grep isLanguageAvailable` 的实测结果是**它只有一个调用方**
（`CrossPointSettings.cpp:790` 的加载路径），**语言选择器根本不问它** ——
选择器走的是 `LanguageSelectActivity.cpp:46/68/106` 上的
`I18n::isLanguagePackAvailable()`。`I18n.h:52-58` 写得很清楚：这是**故意分开的两个谓词**，
一个是"字符串在不在"（pack），一个是"字能不能画"（glyph）。
⇒ 只改 glyph 谓词的后果是：阿拉伯语仍然可以选、选完立刻变豆腐，
**重启之后才被静默改回默认语言**——正是这个方案反对的"静默"。
只改 pack 谓词也不对（会把两个概念混进一个函数，违反它自己的文档注释）。

正确接法（已实施）：在 `LanguageSelectActivity.cpp` 里加一个本地
`languageUsable(lang) = isLanguagePackAvailable(lang) && isLanguageAvailable(lang)`，
三个站点（行标签 / 选中拒绝 / 保存失败重算）统一用它。
两个谓词各自保持原语义与文档不变，**合并只发生在 UI 决策点**。
该文件在动手前 `git status` 干净。
而且这个函数里已经有一个完全同类的前例：**非中文构建下把 ZH_CN 判为不可用**，
理由原话是"strings render as garbled boxes even though ZH_CN's strings are compiled in"。
阿拉伯语/波斯语正是同一种情况（文案编进去了，但没有 shaping 字面 ⇒ 组件码位画成散块）。
所以没有新增 UI、没有新增 i18n 键（EN blob 只剩几十字节余量，加键会撞
`blob size exceeds 15-bit offset limit`），只是在这个谓词里加一条
`language_font::mustRefuse(lang)`，门控在 `CROSSPOINT_SYSTEM_FONT_PACK`
（覆盖表的数字是按系统字体档位量的，别的配置带着不同的字面）。

两个枚举的下标对齐是**实测**的（不是假设）：`I18nKeys.h:2037` 与
`LanguageFontCoverage.h:51` 各 36 项、名称逐位相同、AR=1 / FA=12 两边一致；
并补了三条 `static_assert` 钉住，将来重新生成若乱序会**编译失败**而不是悄悄拒错语言。
（第一次做这个比对时我的正则一个枚举项都没匹配到，于是"零处不一致"是空集比空集的假结论。）

★ **副作用（需要你拍板，与"临时回退"的措辞不完全一致）**：
`CrossPointSettings.cpp:790` 对不可用语言的做法是
`language = defaultLanguageIndex(); needsResave = true;` ——
也就是**把用户已存的阿拉伯语偏好永久改写掉**，不是运行时临时回退。
这台设备以后就算装上了 RTL 字面，用户的语言也不会自己回来。
现有代码对 ZH_CN-on-global 就是这个语义，我沿用了它（一致性优先），
但你原话是"除非下载完或**临时**回退到支持的中/英文"。要改成"只挡新选择、
已存的值保留但在渲染层回退"，就得把"选择时"与"加载时"分开，那是另一处改动。
**默认我不改**，等你定。

### 桩有牙之后仍漏了一类错：harness 看不到声明作用域（同日补）

把 `languageUsable` 插到 `fui::ListItem item;` 之前，看起来是"文件顶部"，其实那行在
`LanguageSelectActivity::onEnter()` **函数体里面**（第 23–68 行）。于是匿名命名空间变成
函数内的局部命名空间，另外两个函数看不见它。
**`test_language_save_feedback.py` 全程是绿的** —— 它用 `method(source, "...")` 把函数体
抽出来、在生成的 check.cpp 里**平铺到文件作用域**再编译，所以它验的是"这段逻辑拼起来能编译"，
**结构上不可能发现真实文件里的作用域问题**。

⇒ 教训：**抽取式宿主 harness 不能替代真实 TU 编译。** 它的价值在行为断言（配合有分歧的桩），
不在可编译性；改到 C++ 源里的结构（新增函数、命名空间、include 位置）必须以一次真实构建为准。
这次就是 `[FAILED] Took 253.37 s`、`'languageUsable' was not declared in this scope` ×3 抓出来的，
修法是把它提到文件作用域（第一个成员函数定义之前），重跑 harness 仍绿、重新构建。

（顺带：这也是今晚第二次"构建结果与我的树不匹配"——第一次是 attempt 1 验证的是改动前的树。
同一条纪律的两种表现：**改过源码就要重新构建，且要看报错文件路径判归属**。）

### 宿主桩必须让两个谓词**有分歧**，否则合取规则测不出（同日补）

我把合并规则接进选择器后，`test_language_save_feedback.py` 是绿的 —— 但**把源码里的
`&&` 改成 `||`，它还是绿的**。原因很直白：桩里
`isLanguagePackAvailable()` 和 `isLanguageAvailable()` 都返回 `true`，
于是 `&&` 与 `\|\|` 在所有输入上等价。**一次通过，证明的是"没编译错"，不是"规则生效"。**

修法（已实施）：让桩在一个语言上故意分歧（FR：pack=true、glyph=false），
并把"保存失败后重算行标签"那条旧断言改成新契约（FR 行应显示不可用）。改完立刻验证：

- 桩分歧后，**旧断言先炸**（`rowItems[2].value==nullptr` 失败）——
  这个失败本身是新规则**真的生效**的证据：仅凭 glyph 谓词，那一行就变了；
- 断言按新契约更新后全绿；
- 再把源码 `&&` → `\|\|`：**红在正确的那条断言上**
  （`rowItems[2].value==tr(STR_NOT_AVAILABLE)`），说明harness 现在有牙。

⇒ 通用规则：**测"A 且 B"这类组合规则时，桩必须存在 A≠B 的输入；
否则等价性让变异测试形同虚设。** 这与 §15.26 那条同源（变异要断言落点），
但这里是更隐蔽的一型：变异**能落到正确的位置**，只是桩让两种写法算出同一个结果。

★ 另一条流程事实（避免下轮误判）：验证合并规则的构建**不含**在选择器改动之前启动的那次里，
`build_arfa_refusal.log` 成功只覆盖 `lib/I18n/I18n.cpp`；选择器要等自己那次构建出结果才提交。

## 15.30 阶段 3 第 3 条被实测否掉：`notoserif_title` 已经没有可裁的宽块（2026-11-26）

§6.1 留着一个待做项：「`notoserif_title` 子集重导，约 −50 KB」，隐含前提是这张脸声明了
`0x4E00–0x9FFF` 那样的宽 CJK 区间（生成命令行里确实写着 `--additional-intervals 0x4E00,0x9FFF`）。
**实测出货头文件不是这样**：解析 `notoserif_title_23.h` 的 `notoserif_titleIntervals[]`
（格式是 `{ 0x20, 0x7E, 0x0 }`，第三列是偏移不是计数——第一次我用"计数"去解析，得到空结果，
那是我的解析错，不是数据空）：

- 区间 **151** 条，声明码位合计 **638**；
- 最大的四块：`U+FF01–U+FF9F` 159、`U+00A0–U+00FF` 96、`U+0020–U+007E` 95、`U+3000–U+303F` 64；
- 位图 190,955 B ÷ 638 ≈ **299 B/码位**，与 2-bit 23 px 一致。

⇒ 结论两条：

1. **没有"宽 CJK 块"可裁** —— 命令行里的 `0x4E00,0x9FFF` 没有体现在出货区间表里，
   所以按"砍未用的汉字区"去省 50 KB 这条路不存在。
2. 唯一接近 50 KB 量级的是 `U+FF01–U+FF9F`（159 码位 ≈ 47.6 KB），但它是**全角标点**：
   中文标题里的 `（）：！` 正好落在这块（U+FF08/FF09/FF1A…）。裁掉它等于让中文标题缺字，
   与用户"精简后视觉表现一致"的硬条件冲突。

⇒ **阶段 3 第 3 条按现有证据应当撤掉**，不是"待做"。要再从这张脸上省字节，只能降字号档或
改用矢量标题面（后者是 §43/§45 的字族工作，不是子集重导）。这是本轮第一次用实测推翻
清单里一条看起来合理的待做项，方法记在这里：**看出货头文件的区间表，不要看生成命令行。**

## 15.31 阶段 3 第 2 条对 CJK 位图族已有确定答案：**不可删**（2026-11-26 实测）

§15.25 把"能不能删某族"挂在"每个出货配置都不可达"上，并说还缺 C3 的 map。
对 **CJK 位图族**这一条现在可以提前定案，不必等 map —— 因为它根本不是可达性问题，
是**编译范围**问题。逐头文件读 `static const uint8_t notosans_cjk_NBitmaps[]` 的长度：

| 头 | 位图字节 | `all.h` 在哪些配置里被 include |
|---|---:|---|
| cjk_8 | 246,690 | 非内嵌 pack（C3）**和** 完全非 pack 配置 |
| cjk_10 | 371,717 | 非 pack 配置 |
| cjk_12 | **961,524** | 非 pack 且未定义 `CROSSPOINT_EXTERNAL_FONTS` |
| cjk_14 / 16 / 18 | 190,951 / 244,194 / 308,666 | 由 §27 的窄字集面使用 |
| 合计 | **2,323,742** | — |

⇒ 三条结论：

1. **readpico 侧删这些头 = 省 0 B**（§15.25 已测：本配置一段都没有）。
2. **C3 侧 cjk_8 是设计要保留的**（all.h 注释：app-only OTA 之后包可能不在，
   "a readable 8pt UI beats tofu"）。
3. **非 pack 配置（上游的其他 S3/C3 板）会编入 8/10/12**，其中 12pt 一张就 961 KB。
   我们没有那些板子、无法验机。**因此"逐族判每个出货配置不可达"这一条对 CJK 族的答案是
   "永远不满足"** —— 除非同时改掉 `all.h` 的守卫策略，而那是**别的板子的产品决定**，
   不在 0.8.1 的范围内。

⇒ 阶段 3 第 2 条就此收敛：CJK 位图族**移出 0.8.1 可回收清单**（不是"待验证"，是有条件的否定结论）。
C3 map 仍然要做，但它现在服务的是 `ubuntu_12` / `notoserif_title` 这两个在 readpico 上真实存在
（124,658 B / 203,099 B）的族，而不是 CJK 位图。

## 15.32 阶段 2 第 4 条（manifest-v2）的正确做法与一次被否掉的捷径（2026-11-26）

我试过最省事的推进方式：把设备侧 `FontExtrasFormat.cpp:226` 的
`fields.size() != kPackFields` 放宽成 `< kPackFields`，这样生成器加一列（tier）时
老设备不会整包拒绝。三条新断言全过 —— 但**已有一条断言变红**：
`src/FontExtrasFormatTest.cpp:92` 明确 `rejects("…9 字段 + extra")`。

⇒ 说明"多一列就拒绝"不是疏忽，而是**被测试钉住的、故意的 fail-closed 决定**
（AGENTS §59.2 也这么写：解析器拒绝重复 id/family、路径穿越、控制字符、超限清单）。
我用一条自己新写的断言去推翻一条既有决定，方向反了：**要改的是格式版本，不是校验强度。**
已把两处改动全部回滚（`git diff --stat` 空，48 checks 全过），没有留下半成品。

正确顺序（留给发版轮，且必须成对）：

1. **先发设备**：解析器识别 `FEXT2` 头并读第 10 列（tier），**同时继续接受 `FEXT1`**；
   `FEXT1` 的字段数校验保持严格不变（未知列仍然拒绝，这条决定继续有效）。
2. **再发清单**：生成器写 `FEXT2` + tier 列，Pages 上 v1 文件保留（老设备仍要能更新）。
3. 反向顺序会让老设备把新清单整包判废，正是 §59.10 那类"静默没有更新"的故障。

⇒ 阶段 2 第 4 条的状态因此是**「设计已定，实现属发版轮的一对改动」**，
不是"可以现在顺手做掉的小事"。这条判断本身是这轮实测出来的，比一个仓促的补丁有用。

### 2026-11-26 晚更新：第 1 半（设备侧）已做完，第 2 半仍刻意留在发版轮

**已完成**：`src/FontExtrasFormat.{h,cpp}` 现在**同时**接受 `FEXT1`（严格 9 列，原判定一字未放）
与 `FEXT2`（严格 10 列，末列 `tier`），`Pack` 新增 `char tier[8]`（v1 解析出来是 `"-"`，
表示"没声明"），并加了 `isValidTier()`。宿主测试从 48 涨到 **69 项**，runner 新增 **4 个变异**
（列数不随版本、tier 列不读、未知头当 v1 收下、tier 内容不校验）—— 全部检出，正本 sha256 未变。

**生成器也一起改了，但默认仍然是 v1**：`--format v2` 才写 tier 列；
并且 **spec 里声明了 `tier` 却没有 `--format v2` 会直接报错**，不是静默丢字段
（"发布一个设备读不懂的列"与"把声明的列丢掉"是同一个坑的两面）。
`scripts/tests/test_font_extras_manifest.py` 从 6 涨到 **11 项**，其中一条跨语言一致性检查
不是靠"两边各写一遍常量"，而是**从 C++ 源码里读出允许字符集与长度上限**再比：
把 C++ 里的 `'_'`/`'.'`/`'-'` 任一摘掉，这条断言就红（我在内存里逐个证过，并把这个循环写进测试，
否则它只是"当天对、以后不一定对"的等式）。

**仍属发版轮**（顺序不能反）：
1. 设备（含本改动）**先发布**；
2. 再给 `font-extras/packs.json` 加 `tier` 并以 `--format v2` 重出清单，Pages 上
   `manifest-v1.txt` **继续留着**（老设备靠它更新）；
3. 反序 = 老设备把新清单整包判废 ⇒ 又是一次"静默没有更新"（§59.10 那一类）。

实测确认**没有任何 workflow 调用这个生成器**（grep 只命中 docs/tests），
所以第 2 步是纯手工动作，不会被流水线意外触发。

## 15.34 本轮最终构建数字与镜像级证据（2026-11-26，`readpico_pdf_jjwxc`）

| 轮 | 结果 | RAM | Flash | 说明 |
|---|---|---:|---:|---|
| b4（新缓存全量，含 `f237a93c` + 转交的 `494ecf56`） | `[SUCCESS] 666.02 s` | **94,304 B (28.8%)** | 5,929,091 / 6,291,456 (94.2%) | 与 §89 的 94,216 B 连续，**没有 §6/§83 那种 +15 KB 的 vendor 口径跳变** |
| b5（增量，加 `CMD:FONTCORE`） | `[SUCCESS] 103.28 s` | 94,304 B (28.8%) | 5,929,659 (94.2%)，+568 B | RAM 一分不涨：`status()` 只读缓存，没有新静态量 |

**镜像级自证（不是"构建通过就算"）**：
- `nm firmware.elf`：`system_core_font::{faceOnSd, tierLabel, installResident, residentData}` 全是 `T`。
- `strings`：`resident core installed`、`…called from a PSRAM-stack task…`、
  `core status: carrier=%d` 各命中 1 次（FONTCORE 探针确实在镜像里）。
- **转交的 Wi-Fi 修复同样链上了**：`radio bring-up refused`（2）、
  `station claimed while a radio command…`、`ignoring a stored failure status`、
  `join rejected`、`modem sleep is off` 各命中 —— 所以"下次构建一并测"的前半段（编译+链接）已经过了，
  缺的只有上机。
- `esp_app_desc` 仍是 `project=cpyos-public`、`version=cpyos-0.8.0-7-g09de40fd-dirty`、
  `build_time=14:02:14`：**共享 `libesp_app_format.a` 由别的树最后生成**（§23.6g/§37），
  不是 §6 的 vendor core（那个是 `arduino-lib-builder`，且 RAM 会虚高）。
  本机 core 记录另有一道独立判据：`declared_core_config()` × `sdkconfig.crosspoint`
  ⇒ 三项（64 KB data cache / line-64B / 32768 内部保留）**全部一致，problems=NONE**。

## 16. 0.8.1 发版轮的 dev → public 同步清单（2026-11-26 逐文件实测）

按 §38，public 树本轮**一个字都没改**。下面这张表是给发版轮用的，
每行都用 `git rev-parse HEAD:<file>` 对两棵树比对过，不是记忆。

### 16.1 先落地的三条跨树事实（都验证过，省得发版时重新猜）

| 事实 | 判据 |
|---|---|
| 两棵树的 `partitions_readpico_xip.csv` **逐字节相同**（app0 `0x10000/0x600000`、app1 `0x610000/0x600000`、pdfmod `0xC10000/0x1E0000`、spiffs `0xDF0000/0x200000`） | `diff` 输出为空 |
| 两棵树 `[env:readpico_pdf_jjwxc]` 都解析到 xip 表，`readpico_jjwxc` / `readpico_nightly` 都解析到 `partitions_readpico.csv` | `nightly_targets.env_partition_csv()` 分别对两个 root 跑过 |
| public 的 CI **已经在构建 `readpico_pdf_jjwxc`** 并传 `--full-install-only`（`cpyos-public/.github/workflows/cpyos-release.yml:120` 与 `:159`） | grep |

⇒ 15.17 的 `OTA_LAYOUT` 基线对 public 同样成立；0.8.1 恢复 OTA 在 public 侧就是
**删掉 `:159` 那个旗子**这一行，不需要别的改动。

### 16.2 文件分类（按**内容差异**判，不按提交历史判）

我先前这一节写的是「整文件拷贝安全，因为 dev 侧最后一次提交属于本计划」——
**那个判据是错的**：`git log cpyos..dev -- file` 显示 `src/SdCardFontSystem.cpp` 有 9 个
dev-only 提交（含 `pdf:`、`feat(plus):`、`perf(font):` 等别人的工作），
但**内容上** `git diff cpyos..dev -- src/SdCardFontSystem.cpp` 只有 `+6/-1`，正是我改的那一处
（public 早已通过自己的线拿到了其余改动）。反过来，提交数少的文件也可能夹着别人的内容。
⇒ 判据换成逐文件比内容，命令：

```bash
git diff cpyos..dev --numstat -- <file>      # 差多少
git diff cpyos..dev -- <file> | grep '^+' | grep -icE "usb ?download|pcre|webdav|calibre|plugin|plus_resource|CloudZao|bionic|standby|notif"
```

**A. public 里不存在，直接拷（13 个新增文件，2026-11-26 逐条实测 public 中均不存在）**

```text
scripts/data_manifest.py                  scripts/font_cmap.py
scripts/build_language_font_coverage.py   src/LanguageFontCoverage.h
src/SystemCoreFontCheck.h                 src/UiRtlFontId.h
scripts/check_compilation.py              scripts/tests/test_cpyos_release_packs.py
scripts/tests/test_check_compilation.py   scripts/tests/test_language_font_coverage.py
scripts/tests/test_rtl_fallback.py
test/system_core_font_check/{run_system_core_font_check_test.sh,CoreCheckTest.cpp}
```

★ `scripts/data_manifest.py` 必须最先拷：`generate_pack_manifest.py`、`build_cpyos_release.py`、
`build_cpyos_site.py`、`flash_metalio_plus.py`、`package_metalio_plus.py`
加 `test_cpyos_release_packs.py` 共 **6 个消费者** import 它。

**B. 整文件拷贝安全（内容与 public 之差 100% 属于本计划，已按上面两条命令逐文件核对）**

```text
scripts/generate_data_manifest.py     scripts/generate_pack_manifest.py
scripts/build_cpyos_release.py        scripts/build_cpyos_site.py
scripts/nightly_targets.py            scripts/package_nightly_target.py
scripts/build_ui_font_subset.py       scripts/tests/test_system_font_pack.py
scripts/tests/test_plus_flash_manifest.py
src/SystemCoreFont.{h,cpp}            src/SdCardFontSystem.cpp
src/Typography.cpp                    font-extras/README.md
ports/metalio_plus/scripts/package_metalio_plus.py
ports/metalio_plus/scripts/flash_metalio_plus.py
ports/metalio_plus/test/test_data_layout.py
docs/engineering/font-tiers.md        docs/engineering/testing-and-debugging.md
```

（`src/SystemCoreFont.cpp` 的 `+180/-21` 与 `test_system_font_pack.py` 的 `+237/-2` 都是本计划
15.7/15.19 的体量；扫描出的 `pdfmod` 命中全部来自我自己写的注释，不是别人的改动。）

**C. 必须逐块合并，不能整文件覆盖（2 个）**

- `.github/workflows/ci.yml`：dev 侧除我加的 `Run font and data-layout gates` 一步之外，
  还有一段**别人的** cppcheck 依赖兜底（`libpcre3` apt 失败时按固定 SHA-256 装 deb）。
  整文件覆盖会把那段一起带进 public —— 可能是想要的，但**不由本计划决定**；
- `docs/cpyos/release.md`：dev 侧多出「★ 破坏性布局变更：合并回 public 前必须补的设备侧门禁」
  一节（PDF 会话写的，里面还是 5.5/5.375 MiB 的旧尺寸）。只把我改的两段搬过去。

**D. 明确不同步的字体资产（实测，2026-11-26）**

`git diff cpyos..dev --name-only` 里这三个属本计划范围，但**必须留在 public 的原样**：

```text
assets/fonts/CPYOSHanSansSC-UI.ttf     dev 298,808 B / public 297,828 B
assets/fonts/chars_ui.txt              dev   5,721 B / public   5,705 B
assets/fonts/cpyos_han_sans.def        dev 195,205 B / public 194,554 B
```

差集**只有 4 个码位**：`U+5434 吴 / U+5B87 宇 / U+6069 恩 / U+9648 陈`，public 一个都不缺
（`public-only = ∅`）。这四个只因为 dev 的 `src/main.cpp` 硬编码了私有测试书名
（§13.4 明令禁止进 public）才被 `chars_ui.txt` 的源码扫描收进来。
⇒ **把 dev 的字体资产拷过去 = 把私有书名的字形带进开源树**；不拷则两树各自自洽
（两边都满足 `face == chars ∪ {U+0020, U+3000, U+3007}`，实测均为真）。

由此得到一条同步期间的硬规则：**B 类测试文件同步前，先看它有没有把 dev 私有内容写成常量。**
我原先在 `test_system_font_pack.py` 里钉的 `len(UI face) == 1520` 正是这种断言 ——
同步到 public 后那边是 1,516，**public 自己的 CI 会因为我而红**，
而最容易犯的"修法"是把 dev 的字体资产也拷过去，正好造成上面那个泄漏。
现改成关系式（对两树都成立、去掉任一允许的附加码位实测变红），
共享资产（EXT 438 / Core 3,639 / 8,105 档 9,044）因**两树逐字节相同**（实测 `cmp` 一致）才保留绝对数。

**扫描本身的可信度（本轮踩到，别再用一次假干净）**

我第一次跑这份清单的私有串扫描写的是 `B="file1 file2 …"; grep -E '…' $B`，
返回 **0 命中**——那是假的：zsh **不对未加引号的变量做词分割**（§4.3 的老坑），
`grep` 收到的是**一个**含空格的"文件名"，什么都没读。
复核方式就是把同一批文件写成 `for f in <字面列表>` 逐个跑，并且**带一条正例对照**
（同一循环在一个已知含关键词的文件上必须给出非 0），否则「0」既可能是干净也可能是没扫到。
用字面列表重跑的结果：29 个文件全部存在、私有串 0 命中、正例对照
`scripts/build_cpyos_release.py` 对无害关键词给出 3 ⇒ 这次的 0 才算证据。
⇒ §13.4 的那条 `git grep --cached` 预提交扫描同理：**先证明它读到了文件**，再谈它报告干净。

**F. B 类里唯一"提交内容干净、工作树不干净"的文件（实测）**

`docs/file-formats.md` 对 public 的差异是 **`+11/-2`、全部属于我的 CPFZ 那一段**
（按别人的关键词扫新增行：0 命中），所以它**属于 B 类**。但它的工作树版本此刻还带着别的会话
未提交的「CloudZao installed-resource record」一节 —— 我用的是**部分暂存**（只提交我那 11 行，
别人的段落留在工作树）。
⇒ **同步这个文件必须从提交里取, 不能从磁盘拷**：

```bash
git -C repos/crossmux show dev:docs/file-formats.md > repos/cpyos-public/docs/file-formats.md
```

直接 `cp` 会把别人**尚未提交**的段落一起搬进 public —— 那是替别人做决定。
这条不是一次性结论：**发版轮开头要重跑下面两句**，因为工作树的脏状态一直在变：

```bash
# 1) B 类里现在哪些文件在工作树是脏的
for f in $(sed -n '/^\*\*B\./,/^```$/p' docs/plans/2026-11-26-*.md | grep -oE '[a-z0-9_./-]+\.(py|cpp|h|md)'); do
  [ -n "$(git status --porcelain -- "$f")" ] && echo "DIRTY $f"
done
# 2) 每个 B/A 类文件对 public 的差异是否仍然 100% 属于本计划
git diff cpyos..dev --numstat -- <file>
```

（实测 2026-11-26：20 个 B 类文件里只有 `docs/file-formats.md` 一条命中。）


**E. 其余差异文件属别的会话，发版轮逐个判、不由本计划同步**

同一次扫描里未列在 A/B/C/D 且与本计划关键词相撞的，都是别人的线：
`src/pdf/*`、`test/annotation_*`、`test/pdf_*`、`site/pdf-engine*/manifest-v1.txt`、
`lib/I18n/translations/{english,chinese}.yaml`、`docs/releases/0.8.0.ota.json`、
`docs/releases/plus-0.8.0.cloudzao.txt`、`docs/engineering/ota-data-packs.md`、
两个 release workflow，
以及 `scripts/verify_release_artifacts.py` + 它的两个测试（§16.1 说过
`PROJECT_NAMES` 已核对一致 —— 那指的是**该常量**，文件其余部分仍有别人的改动，
同步时按 C 类逐块合并处理，不要整文件覆盖）。

### 16.3 同步后必须在 public 里跑的命令（不是 discover）

```bash
python3 -m unittest scripts.tests.test_system_font_pack scripts.tests.test_nightly_release \
    scripts.tests.test_release_artifacts scripts.tests.test_cpyos_release_packs \
    scripts.tests.test_plus_flash_manifest scripts.tests.test_emoji_pack \
    scripts.tests.test_language_font_coverage scripts.tests.test_rtl_fallback
python3 ports/metalio_plus/test/test_data_layout.py
python3 scripts/generate_data_manifest.py --env readpico_pdf_jjwxc
python3 scripts/generate_pack_manifest.py
python3 scripts/generate_pack_manifest.py --check
python3 scripts/build_language_font_coverage.py --check
python3 scripts/build_ui_font_subset.py --check-carriers
```

判据与 dev 侧一致（本轮实测 124 + 7 全过，5 项因缺 fontTools 跳过属预期）。
**`python3 -m unittest discover -s scripts/tests` 的红灯不是这次同步的回归**（15.11），
但也不能拿它当发版判据。

### 16.3a 0.8.1 发布说明必须写进去的事实（逐条都今晚核过）

- ★★ **2026-11-26 更正：0.8.1 必须携带新的语言包**。本节原先写的是"不需要重刷数据分区
  （就本会话的改动而言）"—— 那句话对**我自己的提交**成立（`6c0cdcb0`、`346650c4` 均未触碰
  `lib/I18n/translations/*.yaml`），但**合并 ui-contract 之后不再成立**：它新增了
  `STR_UI_SCALE` 等键，实测 `lib/I18n/I18nKeys.h` 与 `english.yaml` 都是 **1878 键**
  （0.8.0 的包不是这个数）。语言包的 `I18N_CONTENT_SIGNATURE` 覆盖所有语言的全部串，
  新增一个键就会让整包签名变化 ⇒ **只发 app 会让 33 种打包语言因键集不符回退英文**。
  所以 0.8.1 的升级清单**必须带 `i18n_pack.dat`**（数据分区偏移未变，属于可 OTA 的那一类），
  发版前用 `generate_data_manifest.py --env <target> --check` 复核（**必须带 `--env`**）。
- **OTA 不阻塞**：§8.1 判定 0.8.1 不改分区表、不改 pack 偏移 ⇒ 走普通升级清单
  （app0 + app1 + 六个 pack）。因此 **#17 必须做**：public 里带着 0.8.0 的
  `--full-install-only`，而 §15.22 的闸门现在会让它**没有 `--no-ota-reason` 就硬失败**。
- **用户可见的修复**：无 SD 卡时阅读核心字面进 PSRAM（拔卡不再退化成 1,520 码位 UI 脸）；
  阿拉伯语/波斯语在语言列表里标为不可用并拒绝选择，
  而不是选完出豆腐、重启后被静默改回默认语言。
- **不要写的话**：不要说"0.8.1 解决所有缺字"——XIP 布局仍只装得下 3,500 档
  （8,105 载体 1,640,306 B，spiffs 尾余 28,857 B），人名生僻字仍走扩展字体包或 0.9.0 换表。

### 16.4 public 侧要保留、不得被 dev 覆盖的东西

- 品牌口径 `refreshed UI` / `kiikoread` / `脆皮鸭用户手册`（dev 仍是 `Pond v5` / `rpr`）；
  同步完跑 §13.4 的 `git grep --cached` 扫描。
- `platformio.ini` 的 `version` / `-DCROSSPOINT_VERSION="<v>-cpyos"` / `CPYOS_OTA_MANIFEST_URL`；
  `ENVIRONMENT = 'readpico_pdf_jjwxc'` 两边一致，**不要**改回 `readpico`。
- `scripts/verify_release_artifacts.py`：**不在本清单里**，因为 dev 侧那份是别的会话正在改的
  脏文件。已核对两边共享的关键常量没漂：`PROJECT_NAMES = ('crossmux','cpyos','cpyos-public')`
  在 dev 与 public 完全一致（`verify_release_artifacts.py:63`）。发版轮要么不碰它，
  要么先与那位作者确认后再单独合。
- 绝不 `git add src/jjwxc`（私有组件，§53）。

### 16.5 今晚增量（这些提交晚于 §16.2 的分类表，发版时并入）

★ **今晚树上有约 60 个别的会话的脏文件**（`src/pdf/*`、`src/activities/**` 大半、
`src/network/*`、`scripts/verify_release_artifacts.py`、`test/pdf_*`、`test/wifi_attempt/`、
`src/util/BookFormat.h` 等）。属于本会话的只有：`src/activities/settings/LanguageSelectActivity.cpp`
与 `scripts/tests/test_language_save_feedback.py`（其余我改过的都已提交）。两个直接后果：

1. **任何 `git add -A` / `git commit -a` 都会把别人的 WIP 一起提交**——本会话所有提交都用显式路径，
   并且提交后立刻 `git show --name-only` 复核文件清单（§15.23 记过一次近似事故）。
2. **构建结果不再只反映我的代码**：`[SUCCESS]` 是在"别人的未提交代码也能编过"的前提下成立的，
   反过来 `[FAILED]` 也未必是我改的（§15.22 说的正是这个）。判归属要看报错文件路径，
   不能只看有没有 SUCCESS。


| 文件 | 类别 | 依据 |
|---|---|---|
| `src/SystemCoreFont.{h,cpp}`、`src/SdCardFontSystem.{h,cpp}` | **B（整文件安全）** | 编辑前 `git status` 干净；内容 = 已提交历史 + 我的改动（`6c0cdcb0`）|
| `src/LanguageFontGate.h`、`test/language_font_gate/*` | **A** | `b9fc8ef0` |
| `scripts/font_flash_cost.py`、`scripts/tests/test_font_flash_cost.py` | **A** | `00a9cf07` |
| `scripts/tests/test_plan_doc_integrity.py` | **A** | `095b2c9e` |
| `scripts/font_cmap.py`、`scripts/tests/test_emoji_pack.py` | **B** | `3d3b8d59`（编辑前均干净）|
| `lib/I18n/I18n.cpp` | **B，但发版当天必须用构建结果复核** | AR/FA 拒绝是本轮加的，验证构建当时未出结果 |
| 本文件 | 不同步 | 内部执行文档 |

★ 取内容一律 `git show dev:path`，不要 `cp` 工作树（§16.2 的 F 类）：
工作树里 `docs/file-formats.md`、`ci.yml`、`cpyos-release.yml` 有别人未提交的改动。

## 15.12b 磁盘缺口的真相：那 4 GB 不是垃圾，是别人更新的在途工作（2026-11-26 实测）

发版轮需要 ≥4.5 GB 余量（§24：换 env 会重装 Arduino core）。本机现在只有 **2.1 GiB**，
最大的一块疑似冗余是 `repos/cpyos-public/repos/cpyos-release-0.8/`（**4.0 GB**，未跟踪）。
按 §4.6 的三道闸量完，结论是**不能删**：

| 判据 | 实测 |
|---|---|
| 归属 | `git worktree list` 里它是共享仓库的**在册 worktree**（分支 `work/release-0.8.0`）⇒ 要动只能 `git worktree remove`，`rm -rf` 会留下悬挂元数据（§4.5 的原话） |
| 是否唯一副本 | **是**（内容级核对，不只是 blob 号）：它的 `scripts/build_pdf_module.py` 是 dev 版的**严格超集**—— 在 dev 已有的改动之上再加 `compile_commands.json` 兜底与更安全的命令重写；mtime `11-25 03:45` vs dev 的 `11-24 22:12`，24,983 B vs 24,101 B ⇒ 这份更新且不在别处存在 |
| 活跃度 | 6 小时内无文件写入（最后一次 11-25 04:09），但「idle」不等于「可删」——§4.6 闸 3 说的是时机，不是归属 |

占用构成（决定能安全回收多少）：

```text
ports              1.6 GB   Plus 的 IDF 构建目录（§38.9：端口开发期间不动）
.cache             1.0 GB   SCons 内容缓存，纯可再生
.pio               759 MB   其中 build/readpico_pdf_jjwxc 644 MB
managed_components 444 MB   ESP-IDF 依赖
compile_commands.json 49 MB compiledb 产物，可再生
dist / build        31 MB   0.8.0 的发布产物
```

⇒ 只有在**作者明确同意**的前提下，才能回收 `.cache` + `compile_commands.json` ≈ **1.05 GB**；
其余都在别人手上。也就是说：**0.8.1 的构建窗口不是我能靠清理打开的**，需要用户
①向 PDF/Plus 会话要它们各自 ~1–2 GB 的 idle 缓存，或 ②把 `~/.espressif` +
`.scratch/esp-idf-6.1`（合计 ~6 GB，§38.9）挪到外置盘。在此之前本计划只做不需要构建的事。

★ 顺带记一条**协作事实**（不是我的判断，留给发版轮核对）：同一个 `scripts/build_pdf_module.py`
在 dev 与那个 worktree 里是**两个不同版本**，说明 PDF 会话跨树编辑。同步 public 时若把 dev 的
那份搬过去，会**静默回退**那个 worktree 里更晚的改动 —— 任何 `build_pdf_*` 的同步都必须先与该
会话确认哪一份是真源，不能按 mtime 猜（§11 第 5 条）。

## 15.18 ★ 这台 bench 设备的 core 缺失最可能是「只刷 app」造成的，所以设备轮的第一步是只读校验（2026-11-26）

顺着 15.14 往下问「如果 core 一直在分区里，用户为什么还缺字」，把发布链与本机刷写史对齐后得到一条
比「打包漏了 core」更可信的链条：

1. **0.8.0 的官方完整安装清单确实写了 core**。从 release 资产 `manifest-install.json` 实测段表：
   `0x0 bootloader / 0x8000 partitions / 0xe000 boot_app0 / 0x10000 firmware /
   0xc10000 pdfmod / 0xdf0000 pinyin / 0xe46000 web / 0xe80000 hyphen /
   0xed6000 i18n / 0xf2d000 emoji / 0xf4c000 cjk_core`
   —— `0xf4c000` 正是 `src/SystemCoreFont.h` 要的 `spiffs(0xdf0000)+0x15c000`。
2. 0.8.0 是 **full-install-only**（release 资产里没有 `manifest-app.json`，也没有面向旧设备的
   OTA 清单），所以**走官方路径的设备必然带上 core**。
3. 但本仓库的开发机不是走官方路径装 0.8.0 的：AGENTS.md §51/§55/§56/§58 一路记着
   **`exp/flash_device.sh --skip-data` 只刷 app0/app1**（0.8.0 之后又刷了无数轮 app-only）。
   旧 app 时代数据分区按**旧布局**写；换成 XIP 后固件到 `0xdf0000+0x15c000` 找载体，
   而那里躺着的是**旧布局在该偏移上的别的 blob 或 0xFF** ⇒ `BadCarrier` / `NotInstalled`
   ⇒ `ready()` 为假 ⇒ core 不作为 supplement 参与渲染 ⇒ UI（晋江列表、书名、作者）缺字。
4. 15.7/15.13 之前**没有任何一道闸会为此报错**：§69.3 才把 `--skip-data` 改成先比对六个包头、
   不匹配就拒刷；这条改动本身就是为这个形状写的，但它写在这台机器已经刷成混合状态之后。

### 对设备轮（任务 #5）的硬约束

**在做任何“缺字/RTL 是否修好”的判读之前，先只读校验数据分区**：

```bash
python3 exp/flash_device.sh --verify-data      # 只读六个包头，与本机 build 比对
python3 exp/verify_device_packs.py --manifest repos/crossmux/build/data_manifest.txt
```

- 六包全 OK ⇒ 设备状态干净，缺字才是代码问题，15.7/15.13 的判读有效；
- 任一包不匹配/缺失 ⇒ **先完整刷一次数据分区**（需要用户授权刷写），否则设备轮会把
  「分区里根本没有载体」误读成「修复无效」——这正是本项目反复出现过的误诊形状（§7 四轮误诊）。

★ 顺带说明为什么这条只能在**发版/设备轮**处理而不是现在：`--verify-data` 与刷写都要占串口，
而设备此刻归 ui-contract 会话使用（用户明确禁止刷写，也意味着不要抢占端口）。

### 这道闸到底证明了什么（读代码核对，别把它当全量校验）

`exp/verify_device_packs.py` 的判据是**用 esptool 回读每包开头的固定字节区（`HEADER_SIZES`：
pinyin 96 / hyphen 64 / i18n 64 / web 32 / emoji 32 / core 32 B），与本地 blob 的前 N 字节
逐字节比对**。所以：

- **能证明**：分区里该偏移确实是*本次构建的那个包* —— 每个包的头部都带尺寸与 CRC 字段
  （core 是 `CPFZ v? raw=… crc=… packed=…`），换 tier、换布局、换语言键集合都会让头部不同；
- **不能证明**：头部之后的正文没有被后续写入破坏（同一布局内只改了正文而头部不变的包，
  这台工具看不出来）。core 的正文由固件在首次 inflate 时用 `rawCrc` 校验（`releaseToSd()` 里
  `core carrier CRC mismatch`），所以这条缺口有兜底，只是**发生在设备上而不是发版机上**；
- `--skip-data` 的拒绝逻辑用同一道判据，因此 15.18 那条「app-only 刷成混合状态」的路径
  从下一次起会被挡在刷写之前，而不是等设备开机后靠日志发现。

## 15.19 ★ 15.7 的「不覆盖外来脸」顺带把外来脸**禁用**了（2026-11-26 已修）

修 15.7 时我在 `SystemCoreFontCheck.h` 写了这句注释：
「外来脸留着不动没关系，因为 font-extra 路径自己会把那个 family 注册上」——
**这句话是错的，而且是那种「注释解释了一个不存在的机制」的错**：

- `SdCardFontSystem::loadSupplementFonts()` 把 core family 插进 supplement 列表的**唯一入口**
  是 `if (system_core_font::ready())`（旧第 970 行）；
- 而 `ready()` 对 `ForeignSize` / `ForeignContent` 返回 **false**（这正是 15.7 故意做的）；
- `font_extras::installedFallbackFamilies()` 只列**经 FontExtras 安装**的包。

⇒ 于是存在一类设备状态：卡上有 8,105 脸，但**不是**通过 FontExtras 装上去的
（更早的宽档固件释放的、从备份拷回的、手工放的），
`mayInstall()` 正确地拒绝覆盖它，`ready()` 又正确地否认它是本构建的载体，
结果**没人去读它** —— 屏幕照常出方框，而卡上躺着比本构建更强的字体。
15.7 修掉的是「覆盖掉用户的东西」，代价是「把用户的东西当不存在」。

### 改法（`994aa40f`）

把两个问题拆开，两个判据都保持纯粹：

```text
mayInstall(v)   = NotInstalled | Unreadable          写不写
facePresent(v)  = Ready | RepairMarker | ForeignSize | ForeignContent   用不用（新增）
```

`SystemCoreFont.h` 新增 `faceOnSd()`（内部先跑 `ready()` 复用同一份缓存判定，避免二次探测），
`loadSupplementFonts()` 的闸门从 `ready()` 换成 `faceOnSd()`。
宿主测试新增三条不变量并逐条变异验证：

1. `usable ⇒ facePresent`（认证过的脸一定可用）；
2. `mayInstall ∧ facePresent` 永不同时成立（写与用互斥，这才叫拆开）；
3. `facePresent ⇒ 卡上确有文件`（无卡/无文件绝不谎报有脸）；
4. 显式表测试 + 「把 `ForeignSize` 从 `facePresent` 里删掉」必须变红 ✓ 已实测红。

结果：**18 项检查全过、4 条变异全红**，且三个被改的 TU 用 `compile_commands.json` 里
`readpico_pdf_jjwxc` 的真实旗标（`CROSSPOINT_PDF_XIP=1 / CROSSPOINT_SYSTEM_FONT_PACK=1 /
BOARD_HAS_PSRAM`）**逐文件 `-fsyntax-only` 编译通过** —— 见下条工具。

### 15.19a 顺带得到的能力：不发构建也能验 C++

磁盘只剩 2.1 GiB、`pio run` 峰值要 ~4.5 GB（§24），而 `compile_commands.json` 已经把
**发布环境的完整旗标**记在盘上。新增 `scripts/check_compilation.py <file...>`：
重放该文件的编译命令但只 `-fsyntax-only`，秒级、不动共享包、不删别的 env 的产物。
三条边界写进了 `docs/engineering/testing-and-debugging.md`：不链接（缺定义照样过）、
**不在 DB 里的文件按错误处理**（新文件必须真构建，静默跳过会被读成通过）、
DB 是快照（改了 `platformio.ini` 旗标就过期，所以脚本会打印它来自哪个编译器与哪些 define）。

⇒ 这让 §38.5「一次改完再构建」在磁盘紧张时仍然可执行：改完先逐文件验语法与包含，
真正的镜像验证留到构建窗口，但**镜像级的判据一条都不能省**（§11.10 依旧成立）。

## 15.33 C3 从 `994aa40f` 起根本链不上：整文件 `#if/#else` 的桩少两个符号（2026-11-26，已修）

审计常驻核心（§15.28）的跨配置完整性时抓到的，不是怀疑而是集合比对：

- `src/SystemCoreFont.cpp` 是**整文件**一个 `#if defined(CROSSPOINT_FONT_PACK_EMBEDDED) &&
  defined(BOARD_HAS_PSRAM) && defined(ESP_PLATFORM)` / `#else` 桩。头文件声明 9 个函数，
  桩只定义 7 个 —— **`faceOnSd()` 与 `tierLabel()` 没有**。
- 调用方没有被同样的门保护：`SdCardFontSystem.cpp:1000`（`loadSupplementFonts()`）无条件调
  `faceOnSd()`；该函数体在 900–1060 行**没有任何 `#if`**，而 `#include "SystemCoreFont.h"`
  的门是 `CROSSPOINT_SYSTEM_FONT_PACK` —— C3 有它、但没有 `..._EMBEDDED`
  （`platformio.ini:332` 只有 SYSTEM_FONT_PACK；`:1208-1209` 两个都有）。
- ⇒ 任何走桩分支的配置（C3 `default`、模拟器、`readpico_pdf*` 若 unflag EMBEDDED）
  在链接期就是 undefined reference。**引入点是 `994aa40f`（用外来核心面那条），不是我这次的
  `6c0cdcb0`** —— 桩在 `bb6cc15e~1` 就已经缺这两个符号。

**为什么一直没被发现**：§87 记的 C3 SUCCESS 是 11-23；此后 C3 构建一直被磁盘与别的会话挡住
（#13 至今未跑）。readpico 构建编的是**另一个分支**，`[SUCCESS]` 对桩分支一个字都不证明 ——
这正是 §11.10「编译通过不等于代码在镜像里」的**对偶**：编译通过也不等于别的配置能链接。

**修法**：在桩里补上两个定义（`faceOnSd()` 返回 false：本配置从未释放过载体，卡上没有核心面；
`tierLabel()` 返回 `"unknown"`：按头文件文档，这就是"没有可报的档"且**不参与任何判定**）。
两个值都让调用方的行为等于"功能不存在"，不会把一个可用字体判成缺失。

**闸门 `scripts/tests/test_system_core_font_api.py`（6 项）**：头文件声明集合 == 每个分支定义集合、
桩里不得出现未声明的名字、以及"调用方确实未被门保护"这条**注释自我证明**（若将来给调用点加了
`#if`，注释就失效，测试会先响）。两条自我变异：删掉桩里的 `faceOnSd` 必须报错；
只给真实分支加函数（=本 bug 的将来形态）必须报 `{"stub": [...]}`。

**闸门自己被自己抓到的两次（值得记，因为都"绿"过）**：
1. 两条正则都忘了 `re.MULTILINE` ⇒ `declared=∅`、`defined=∅`、`gaps=∅` —— 三个需要真匹配的断言
   立刻变红，**如果我没有写那两条变异自检，这个闸门会以"全绿"的姿态永远什么都不测**（§85.10 同一形状）。
2. 我最初把"未声明的定义"规则同时施加到真实分支，于是 `probe/fileCrc/inflateCarrier/crc32Update`
   这些**文件私有 helper** 全算违规。规则收窄到桩分支（桩应当是 API 的纯镜像，不该自带 helper），
   并把为什么只查一边写进 docstring，而不是留一条"看起来更严其实没人能过"的断言。

**对既有任务的影响**：#13（C3 link map）在修复前**必然失败**，失败原因是这个符号缺口而不是
阶段 3 的删族证据；现在先过闸门，再在能构建 C3 时一次拿到数字。

★ **#13 仍然不能现在跑**（同日想清楚）：§6 的 C3 配方要**写共享包**
（`framework-arduinoespressif32-libs/esp32c3/sdkconfig`），且 C3 构建会连带触发 pioarduino 的
framework/libs 重装 —— 那正是 §6 那次"readpico 静默退回 vendor core"的成因。别的会话随时可能在
这棵树上构建 readpico，所以此刻跑 C3 等于拿别人的构建结果冒险。
本轮改用的替身证据链（都不碰共享包）：跨配置符号集合闸门（静态）+ `declared_core_config()`
对 `sdkconfig.crosspoint` 的只读复核（problems=NONE）+ b4/b5 两轮 RAM 数字连续（94,304 不变）。
真链接证据留给发版轮里一个明确、树空闲的 C3 窗口。

## 16.6 发版轮 #17 的两半（2026-11-26 实测，不是"大概要去掉一个旗标"）

去旗标本身只是一半；另一半是 public 里**没有**逼着这个决定被说出来的那道闸门。

| 位置（按内容引用，行号会漂） | 现状 | 0.8.1 要做 |
|---|---|---|
| public `.github/workflows/cpyos-release.yml` 里 build 步骤的 `--full-install-only` | 传着（0.8.0 是布局迁移版，当时正确） | **去掉**，否则 CI 不产 `manifest-upgrade.json` / OTA 清单，用户只能网页重刷 |
| public `scripts/build_cpyos_release.py` 的 `check_ota_layout` | 有，但 `--full-install-only` 时**静默** | 同步 dev 的 `check_full_install_claim` + `--no-ota-reason`（dev 已实现：留旗标又给不出理由 ⇒ 直接失败） |

判据（本轮实测，不是推断）：`generate_data_manifest.py --env readpico_pdf_jjwxc --check` 报
分区表仍是 `partitions_readpico_xip.csv`、core 仍在 `0x15c000`、尾余 28,857 B ——
**表与偏移都没动**，所以 0.8.1 属于"可以从 0.8.0 走 app-only/OTA"的那一类；
而 i18n/emoji/core 三个包的**内容签名**若变，升级清单必须继续带上它们（§29.1 那类
"键数不符 ⇒ 33 语言回退英文"的静默退化就发生在这条线上）。

⇒ 发版轮动作：先同步 dev 的两个脚本改动（含 `scripts/tests/test_release_artifacts.py` 的新用例），
再去掉 workflow 的旗标，然后 `CPYOS_NO_OTA_REASON` 不设、看闸门是否真的放行 —— **放行本身就是
"布局没变"这条结论的机器证明**；若它拒绝，说明我上面的实测漏了什么，那时以闸门为准。

### `src/main.cpp` 是**手工合并**文件，不能整文件覆盖（2026-11-26 实测两树）

本轮为了 `CMD:FONTCORE` 第一次动了 dev 的 `src/main.cpp`（一个 include + `CROSSPOINT_SYSTEM_FONT_PACK`
块里一个分支）。实测两树的差异是**反方向的**，所以更要手工合：

| 计数 | dev | public |
|---|---:|---:|
| `CROSSPOINT_SERIAL_BENCH` 出现 | 3 | 4 |
| `disabled in release builds`（拒绝行） | **0** | 1 |
| `/BOOKS/...` 测试路径 | 7 | 7 |

- 那 7 条**内容完全不同**：public 全是 `/BOOKS/test.pdf`，dev 里有 **6 条指向真实人名的 PDF**
  和一条 `embedded-font-test.epub` —— 真名正是 §13.4 扫描明令禁止的串，我在此处也不写出。
- ⇒ **dev → public 整文件覆盖 main.cpp 会把真名与"无拒绝行"的 bench 面一起带进发布镜像**，
  等于把 §69.1 关掉的泄密面（`CMD:CAT` 可 dump `/ACCOUNT.txt` 与 cookie jar）重新打开。
- public 侧只需要两小块：① `#if defined(CROSSPOINT_SYSTEM_FONT_PACK)` 的 include 块里加
  `#include "SystemCoreFont.h"`；② 同一门内加 `CMD:FONTCORE` 分支（只读 `status()`，不打路径不打内容）。
- 判据（public 构建后）：`strings -a firmware.bin | grep -c "core status: carrier="` = 1，
  且 `grep -c "disabled in release builds"` 仍 ≥1、§13.4 的私有串扫描（含真名模式）为 0 命中。

## 16.7 私有串扫描真的抓到一个：本方案文档自己带了一条 SSID（2026-11-26）

按 §13.4 对**我本轮 21 个提交涉及的 17 个文件**跑私有串扫描，命中一处：
§17.3 里抄的现场症状带着用户网络的 SSID 名。已就地改成 `<用户 SSID>` 并写明原因
（这份文档在 §16 的"要同步进 public"清单里，SSID 属于必须清洗的串）。
其余 16 个文件干净；readerId / MAC / IP / 邮箱 在该文档里均为 0 命中。

★ **这个扫描前两次跑出来是假的"干净"**，两次都是我自己造的，且都长得像成功：
1. 我把六个提交号一次性传给 `git show`，其中**两个号根本不存在**（`git show` 直接 fatal、
   一个文件名都不输出）⇒ 文件列表为空 ⇒ 没有任何东西被扫，输出却只有一行"无命中"。
2. 改成 `for c in $COMMITS` 后仍然空 —— **zsh 不对未加引号的变量做词分割**（本仓 §4 记过的同一个坑），
   整个多行串变成一个"参数"，`git show` 报 `File name too long`，命中列表依旧是空。
⇒ 规矩：**任何"扫描无命中"的断言，必须先打印被扫对象的基数**（这里必须是
`commits=21 files=17` 这样的非零数字），否则它和"什么都没扫"在输出上完全一样（§11.13 的第 N 次）。
现在扫描命令里带 `if [ "$N" -lt 5 ]; then ABORT; fi`。

发版轮沿用这条：同步进 public 之前对该批文件重跑一次，并打印基数。

## 16.8 #11 的真答案：CPYOS 发布流水线**根本没跑** Python 测试（2026-11-26 实测）

跑之前我以为 #11 是"确认 discover 结果绿不绿"。两件事都不是：

1. `grep -rn "unittest|run_host_tests|pytest" .github/workflows/cpyos-release.yml
   .github/workflows/cpyos-plus-release.yml` ⇒ **零命中**。CPYOS 的两个发布工作流里
   没有任何 Python 测试步骤；只有上游的 `ci.yml:217` 跑 `python3 -m unittest discover -s scripts/tests`。
   ⇒ 我们新加的闸门（`test_system_core_font_api`、`test_release_artifacts`、`test_font_extras_*` …）
   **在发版路径上一条都不会被执行**。这不是"结果待确认"，而是"没有这道门禁"。
2. 本地跑了一次全量 discovery（185.8 s）：**Ran 388 tests — failures=15, errors=57, skipped=5**。
   本轮**没有**逐条归因（§50.3/§87 记过一批 C++ seam 用例在干净 dev 检出上同样红），
   所以不能说"72 条是我引入的"，也不能说"都是历史漂移"。

★ **顺带挖到一个必须写进纪律的危害**：discovery 里有测试会**真的改工作区与共享包** ——
输出里出现 `Restored cached Arduino framework for esp32s3`、`Restored missing
esp32s3/sdkconfig.orig`、`Patched wolfSSL settings: .pio/libdeps/readpico/Arduino-wolfSSL/src/user_settings.h`，
来源是 `scripts/patch_pioarduino_cache.py` 与 `scripts/patch_wolfssl.py`。
我第一次是**让它和构建并发**跑的（b5 刚起），这违反 §38.2 的精神：测试脚本改的正是构建要读的东西。
好在这次构建结果与上一轮逐字节连续（RAM 一分不差）且 core 记录独立复核通过，判据没有被污染 ——
但**顺序错了就是错了**，以后 discovery 只在树空闲时跑。

⇒ 发版轮动作（替换原 #11）：
(a) 先决定 CPYOS 要不要把发布相关的子集接进 workflow（建议点名跑
    `test_release_artifacts`、`test_system_font_pack`、`test_pdf_*`、`test_font_extras_manifest`、
    `test_system_core_font_api`，而不是全量 discover —— 全量里有会改共享状态的用例）；
(b) 若接，必须先做 388 条的归因清单，把"历史漂移"与"本轮/近期真回归"分开；
(c) 无论接不接，**闸门脚本本身要继续留在 `scripts/tests`**（上游 ci.yml 会跑它，那是另一条防线）。

## 17. 设备轮一次跑完的验收清单（2026-11-26；含 494ecf56 转交的 Wi-Fi 修复）

★ **2026-11-26 更新：设备已获授权刷写**，但 `/dev/cu.usbmodem*` 当时只有**一个**节点，
esptool 识别为 **ESP32-S31（e4plus）**；readpico（S3）不在 USB 上。所以下面按设备分开，
谁在线上就先跑谁。

### 17.0 ui-contract 的合并与它的验收面（同日新增）

`work/ui-contract`（aa1df38e，65 文件 +2605/-163）已合入 **隔离 worktree**
`repos/crossmux-merge-uic`（分支 `merge/uic-20261126`，合并提交 `52e38f1a`）——
dev 工作树当时有 11 个别的会话未提交的文件与它相交，直接合会被拒或吞掉别人的 WIP。
唯一冲突 `StandbyActivity.cpp` 保留 wifi 线（`joinStation` 已含 SIMULATOR 分支/命令闸门/int 返回）。
隔离 worktree 里 `freeink-sdk` 必须是**真实拷贝**：PlatformIO 的 `symlink://freeink-sdk/libs/…`
遇到符号链接会报 `Can not create a symbolic link … not a directory`（实测）。

ui-contract 自己已经把 100%/125% 扫过 readpico_pdf_jjwxc 与 Plus（见
`docs/engineering/ui-coordinate-contract.md` §Verification），所以本轮设备验收只需**抽查**
它们没覆盖到的交叉点，而不是重扫 23 屏：

| 项 | 命令 / 判据 |
|---|---|
| 视图空间自报 | `CMD:UIVIEWPORT` 打印 activity / 当前空间 / 原生与设计尺寸 / scale |
| 换档整帧重画 | `CMD:UISCALE 125` → 立即重绘，**无旧布局残影**；再 `CMD:UISCALE 100` 回退同样干净 |
| 125% 真手指触摸（他们未验） | 在 125% 下点设置行/键盘键，命中位置与视觉一致（脚本注入的是逻辑坐标，测不到原生→设计反算） |
| 已知 nit 复现 | 缺字提示卡的长正文行会省略号；"阅读热力图"是唯一仍被省略的五字标签（卡片副标题回显全名） |
| 文件传输页 | 需要可用 AP（用户已开 AP，本机与设备需同网段） |
| Plus 侧 OTA 页两处旧 bug 修复 | 型号行不再穿卡片边框、两个动作胶囊各自居中 |

若上屏出现新问题：按用户指示**分 subagent 按 `docs/engineering/ui-coordinate-contract.md` 处理**，
不在主会话里边查边改。

**前提**：本项目的设备轮**尚未授权**（用户Standing 要求「必须刷写时 pause goal」），
且设备此前由 ui-contract 会话占用。以下按"授权后一条会话跑完"的顺序写，避免多次刷机与多次抓日志。
★ 刷写期间不得开串口监听（§4.4），截图与命令要在 `Hash of data verified.` 之后再做。

### 17.1 先证明数据分区在位（#10）

★ **2026-11-26 补充：`partitions_readpico_xip.csv` 本身也变了**（app 槽 5.5/5.375 → **6.0 MiB**，
spiffs 3.125 → **2.0 MiB**，基址 `0xDF0000`）。所以设备上的数据分区**很可能在新偏移上是空的**，
不是"校验一下就行"：
- `exp/flash_device.sh` 会按 `build/data_manifest.txt`（解析自这张表）重算六个偏移；
- **必须完整刷一次数据分区**（不能 `--skip-data`），否则 core/i18n/emoji 在旧偏移上而固件在新偏移上读
  —— 表现正是"语言回退英文 + 缺字"，与本轮要验的东西不可区分；
- 刷之前先 `--verify-data` 记录旧状态（当作证据），刷之后 `--verify-data` 必须六包全 OK。

```bash
bash exp/flash_device.sh --verify-data     # 六个包头（pinyin/web/hyphen/i18n/emoji/core）
```
`core` 包不在位 ⇒ 后面的 core 断言全部无效（设备会退到 app0 的 1,520 码位 UI 面）。

### 17.0a e4plus 构建链在本机的修复（2026-11-26 实测，配方）

`source .scratch/esp-idf-6.1/export.sh` 会**失败在一句误导性的错误上**：

```
ERROR: ESP-IDF Python virtual environment
  "/Users/hongbin/.espressif/python_env/idf6.1_py3.13_env/bin/python" not found.
```

根因不是环境被删：`ls ~/.espressif/python_env/` 里躺着 **`idf6.1_py3.12_env`**，
而 export.sh 用的是系统 `python3`（**3.13.7**）去算 venv 路径。另外 export.sh 成功后
**也不会**把 `$IDF_PATH/tools` 加进 PATH，所以 `idf.py` 仍然 "command not found"。
可用配方（三步都要）：

```bash
export IDF_PATH=<repo>/.scratch/esp-idf-6.1
export IDF_PYTHON_ENV_PATH=$HOME/.espressif/python_env/idf6.1_py3.12_env
. "$IDF_PATH/export.sh"
export PATH="$IDF_PATH/tools:$PATH"     # ← 缺这行 idf.py 不在 PATH
idf.py --version                        # → ESP-IDF v6.1-dirty
```

★ 不要把系统 `python3` 降到 3.12 或重装 venv 来解决：那会影响本机其它 Python 工作，
而且重建 venv 要联网拉一大堆包。也不要给 readpico 用这条链 —— 两个目标各自独立（§67.4）。

★★ **`set-target` 必须带着功能环境变量，否则你会得到一个"成功的空壳镜像"**（2026-11-26 实测）：
`idf.py --preview -B build_shell set-target esp32s31` 如果不带
`CPYOS_SHELL_DEMO=1 CPYOS_ACTIVITY_PROBE=1 CPYOS_UI_PROBE=1 CPYOS_PLUS_JJWXC=1`，
CMake 会在**配置期**把 app 组件编成空壳；随后再带变量跑 `build` 也**不会重新配置**，于是
构建"成功"、`cpyos_metalio_plus.bin` 只有 **396,832 B**（正常约 6.4 MB），
而 `project_description.json` 里 `cpyos_app` 仍在组件表里 —— 组件在、内容不在。
判据就是**体积**；修法是带变量 `reconfigure build`（不必整树重编）。

### 17.5 设备轮结果（2026-11-26，readpico 已实测；e4plus 构建中）

**镜像**：合并树 `f237a93c` + ui-contract merge（`52e38f1a`）+ 设置行修复，`firmware.bin`
5,940,848 B、RAM **94,216 B (28.8%)**、Flash **5,935,583 / 6,291,456 (94.3%)**。
app0 与 app1 均 `Hash of data verified.`；六个数据包全部写入并**复验六头 OK**
（`core tier=3500`、`i18n 1878 键`、`web CWP1 6 项`）。

**启动**：`SDMMC 40000 kHz`、`pack: 34 languages, 1878 keys`、`0.8.0-rp`、
`[CORE] carrier present: 642855 -> 971556 bytes, tier 3500`、启动后 **0 个 `[ERR]`**、
`Free 56,463 / MaxAlloc 31,732 / PSRAM 3.17 MB`。

**合并引入的缺陷（已修，`fix(settings)` 提交）**：设备开机即报
`base settings has 117 rows but entryCount reserves 116`，随后发现 ui-contract 自己的
`test/settings_api/test_settings_api_keys.py` **直接崩溃**（`unsupported preprocessor
directive ... #ifdef CROSSMUX_UI_PROFILE_HIGH_DPI`）。两处同源：`STR_UI_SCALE` 行没进
`entryCount`，且用了全文件唯一的 `#ifdef` 写法。补 `+1` 并把守卫统一为 `#if defined(...)`
后，**8192 种能力组合零二次增长**、守卫复活；重刷后该 ERR 消失。

**Wi-Fi（转交的 `494ecf56`）**：`CMD:WIFICONNECT` → `NET mode=1 status=3`（**已连接**），
全程 `modem sleep is off (verified on the idle path)`，退出时
`radio released (association dropped, stack intact)`；**没有**任何
`radio bring-up refused` / `join rejected` / `ignoring a stored failure status`。
（注意：`WIFIPS` 在射频释放后不再打印，属正常。）

**核心字体链**：`CMD:FONTCORE` → `carrier=1 sd=1 ready=1 faceInUse=1 resident=0 tier=3500
problem=ok sizes=642855->971556 sd=971556`；另见
`[SDFS] Resident TTF /fonts/CPYOSCJKCore/... (948 KB)` 与
`font supplements: 1 families at 16pt (7 UI roles)` —— 即场报的"分区里有字却不参与渲染"
这一次是**在用**的。

**显示**：`exp/refresh_soak.py --no-photo` **36/36**。

**仍缺**：125% 真手指触摸（脚本注入的是逻辑坐标）、字体/emoji 观感、AR/FA 拒绝的可视确认
（无串口钩子）——这三项需要人眼看屏；PDF 打开会提示引擎需更新（ELF 变了，预期的
`appTag` 失配，重建引擎即可，见 §17.1b）。

### 17.6 e4plus（S31）设备轮（2026-11-26，同一合并镜像的 Plus 构型）

- 构建：`set-target esp32s31` **必须带** `CPYOS_SHELL_DEMO/ACTIVITY_PROBE/UI_PROBE/PLUS_JJWXC`
  否则得到 396 KB 空壳（§17.0a）；带上后 `cpyos_metalio_plus.bin` **6,469,024 B**
  （槽 6,684,672，余约 215 KB）。
- 刷写：app0 `0x10000` + app1 `0x670000` 各 `Hash of data verified.`；六个数据包按
  `partitions_plus_ota.csv` 写到 `0xcd0000…0xe2c000`，`--verify-data` 等价检查**六包全 OK**
  （core `CPFZ v1 raw=2555704 packed=1640274 **tier=8105**`、i18n 1878 键）。
- 运行时（`plus_session.py`，裸 termios 不动 DTR/RTS）：
  `version=0.8.0-e4p built=Nov 26 2026 13:23:32`、`internal free=93,739 largest=51,200`、
  `psram free=11.56 MB`、心跳 `alive=32..34` 稳定；`uiscale 125` →
  `uiscale: 125% native=684x1216 design=547x972 scale=1250`，`100` 回 684x1216；
  `wificonnect_saved <ssid>` 进入 `PLUS-WIFI: connecting to '<ssid>'`（关联结果本窗口未观察到，
  如实记下）。

  **补测（同日）**：给足等待后是 **`station disconnected reason=201` ×2 → `station connect failed`**
  （201 = NO_AP_FOUND），而**同一 SSID 在 readpico 上 `status=3` 已连接**。所以这条不是共享 wifi
  修复的问题（那是 DOM 层的 join 结果），而是 S31 自己看不到该 AP。待查方向按代价排序：
  ① AP 侧（2.4G 是否允许该客户端 / 客户端数上限 / 隐藏 SSID）；② S31 的 `sta nvs` phymode
  与 AP 的 11ax/40 MHz 组合；③ 天线/射频硬件（开发板的 IPEX 是否接好）。
  ★ 不要在没排除①之前改固件的 Wi-Fi 代码 —— readpico 用同一份代码连得好；`reason=201`
  是"扫不到"，不是"被拒"。
  **判别实验受阻（同日）**：想让 Plus 去连它扫得到的那个非 ASCII SSID（`-31 dBm`），
  控制台把命令截成 `wifico` 并回 `unknown command: wifico` —— **Plus 控制台的行读取不接受非 ASCII
  参数**（emoji SSID 在行首即断）。所以这条只能用 UI 或等 AP 侧信息，别在控制台上试非 ASCII。

  ★★ **2026-11-26 结案（用户实测）**：用户直接在设备上连上了 Wi-Fi——连的是**那个 emoji SSID**
  （`…as🔓🇮🇹`，正是 Plus 扫描里 `-31 dBm` 的那一个）。所以我一直连不上不是缺陷：
  **我拿的是 readpico 的保存 SSID（另一个网络），Plus 根本看不到它**，`reason=201` 是正确回答。
  两条教训：①"同一账号/同一台路由器"不等于"同一个 SSID"——多 SSID 路由上两台设备可以各连各的；
  ②判断"设备连不上网"之前必须先确认**它要连的是哪个 SSID**，而我在控制台无法传非 ASCII SSID 时
  就该停下来问，而不是继续用另一个 SSID 反复试。
- ★ **两次刷写事故（都已恢复，教训写在这里）**：
  1. 921600 下 16 MiB 整片备份与首次写入都在中途掉端口（`Device not configured`），
     app0 一度半写；改用 **230400** 后 app0/app1/数据包全部一次通过。S31 的 USB-Serial/JTAG
     在高波特率、长传输下不稳定，**Plus 刷写默认降到 230400**。
  2. `flash_metalio_plus.py` 的 eFuse 预检在本机坏了（`espefuse` 报
     `cannot import name 'BitStream' from 'bitstring'`），按工具提示
     `--skip-efuse-check` 继续；这台机器本项目已多次整槽刷写，不是安全启动锁定单元。

### 17.7 ★ 两个工具在"两台设备同时在线"时说谎（已修，2026-11-26）

这两条不是设备问题，而是**闸门本身**的问题，代价是差点把"已经写好的 Plus 数据分区"判成失败：

1. `exp/verify_device_packs.py` **四处叠加的"静默换设备"**：
   ① `--port` 只在端口是 S3 时才被采用，否则回退 `find_s3_port()`；
   ② `read_device()` 重试时把端口置空；
   ③ `--chip` 写死 `esp32s3`（对 S31 每次必失败，正好落进①的回退）；
   ④ `main()` 读完第一个包就把 `port_hint = None`，后续五包全去读 S3。
   症状：Plus 的 `pinyin/hyphen/i18n/web` 报 OK（命中的是 **readpico 旧 XIP 布局的残留副本**，
   内容恰好相同），而 `emoji/core` 报 MISMATCH —— 看起来像"刷写失败"，实际写入是好的
   （同地址直读 = `EMJ1 v1 ttf=126512`、`CPFZ v1 … tier=8105`）。四处已全部改为"显式端口全程固定、
   不复用发现结果、`--chip auto`"。
2. `exp/plus_session.py` 的 `find_port()` 取 `ports[0]`（= `usbmodem101` = readpico），
   于是它打印 **readpico 的心跳**（`Free 56,463 / MaxAlloc 31,732`）并报
   `console did not answer handshake` —— 读起来像"Plus 启动了但控制台没起来"。
   现改为：显式 `--port` / `CPYOS_PLUS_PORT` 优先；**总线上不止一个 usbmodem 且没指定端口时直接报错**，
   不再猜。

⇒ 通用规则（与 §10 的脱敏规则同源）：**验证工具"最省事"的默认行为必须与"不替用户做决定"一致**。
凡是有两台以上同名设备、两个以上同名文件、两种布局并存的工具，选择权要么来自参数，要么就报错。

### 17.8 合并树上的发版判据与 pdfmod 的前置（2026-11-26）

★★ **已落地（2026-11-26 晚）**：用户确认 dev 工作树已无其他会话，剩下 77 项改动**逐组审核后提交**
（PDF v2 主机表/滚动清单、Plus 资源记录 + `STR_DOWNLOADED`、书格式徽标、电源与电池胶囊、
wifi 漏提交的两个调用点、插件页 PDF 出口、XIP 6.0 MiB 表、AGENTS §88/§89 等 8 个提交），
随后在隔离 worktree 把 dev 合进分支（两处追加冲突按并集解决：AGENTS §71 与 §88/§89 并存、
`key_order.txt` 两个键都留），再让 dev **`--ff-only` 快进到 `dae2dba7`**。
`gen_i18n.py` 重生成后语言包为 **1879 键**（1878 + `STR_DOWNLOADED`）——§16.3a 里说的"必须带语言包"
用的是这个数。下面的原始步骤保留作记录。

**落地到 dev 的确切动作**（等那 11 个文件被各自会话提交后，一条命令）：

```bash
cd repos/crossmux
git status --porcelain | awk '{print $2}' | sort > /tmp/dirty_now.txt
comm -12 /tmp/uic.txt /tmp/dirty_now.txt        # 必须为空
git merge --ff-only merge/uic-20261126          # 快进，不再解冲突
```

`merge/uic-20261126` 已经是 dev 的后代（`git merge-base --is-ancestor dev HEAD` 通过），
树内容就是两台设备验证过的那份；唯一的前提是工作树里没有与该分支相交的未提交文件。
★ 若直接 `git merge` 而不是 `--ff-only`，会把 dev 的 11 个脏文件与合并结果混着算，
正是要避免的那种"替别人做决定"。

- **§16.3 那 8 套发版判据**在合并树上跑完：`Ran 138 tests … OK (skipped=2)`（跳过的是缺 fontTools
  的逐字节比对，与既有说明一致）。这是"合并本身没有破坏发版契约"的直接证据，不是推断。
- **pdfmod 重建被前置卡住**：`scripts/build_pdf_module.py` 需要根目录的 `compile_commands.json`，
  而生成它的 `pio run -t compiledb` 会**清掉 `.pio/build`**（§70.5 的教训），这台机器上那意味着
  要先搬走 644 MB 的 build 目录再搬回来。因此本轮**没有**重建引擎：readpico 打开 PDF 会显示
  "引擎需要更新"（预期的 `appTag` 失配），恢复它属于 PDF 那条线/发版轮的流程，
  不在共享树上用 `compiledb` 硬来。

### 17.9 合并树全量 discovery 的归因（2026-11-26，**不宣称零回归**）

| 运行 | 结果 |
|---|---|
| dev（基线，早前同一命令） | Ran **388** — failures **15**，errors **57**，skipped 5 |
| 合并树 | Ran **383** — failures **26**，errors **59**，skipped 8 |

数字不一致（多 11 个 failure、少 5 个用例），所以**不能**说"合并没有引入回归"。已逐条看的部分：

- `test_pdf_engine_site_gate.test_missing_manifest_is_refused`：代码已把消息改成
  `without manifest-v2.txt`，测试仍断言 `manifest-v1.txt` ⇒ **测试落后于 dev 里已发生的 v2 改名**；
  `test_pdf_module.test_xip_partitions_leave_data_at_the_same_base` 断言 `spiffs == 0xCD0000`，
  而新 XIP 表是 `0xDF0000` ⇒ **测试钉住旧布局**。两条都与合并无关。
- 失败分布：`test_reading_ui_regressions` 13、`test_pdf_engine_site_gate` 12、
  `test_ui_font_fallback` 11、`test_ble_chapter_lifecycle` 8、`test_ui_chrome_icons` 6……
  前两类属 §87 已知的"C++ seam 用例在干净 dev 检出上同样红"，`test_ui_*` 是 ui-contract 自己的。
  **没有任何一条落在 wifi 闸门或 core 字体闸门上**：`test/wifi_attempt/run_…sh` 不在 unittest
  发现范围内，单独跑过 **ALL PASS（16 项 + 6 变异）**；我的 `test_system_core_font_api`、
  `test_font_extras_manifest` 在合并树上也全绿。
- ★ **为什么仍不宣称零回归**：早先那次 dev 基线只保留了输出尾部（`| tail -40`），
  **没有留下失败用例名**，因此无法做名单级差分。要坐实"383 vs 388 的差全是陈旧断言"，
  需要在 dev 的干净检出上重跑一次并**保存完整输出**再 diff —— 这属于发版轮的活，
  不要用"我抽查的两条不是合并引起的"去代替它。
- **125% 的 22 帧已做包围盒量化**（自写 stdlib 解析，无 PIL）：绝大多数稳定在
  `(33,5)-(1186,678)`；`06_find`/`18_wifi` 触右缘（x=1215/1214），设置类/键盘/2048/统计触上下缘。
  `07_library` 整帧空白是灰阶页的 1-bit 代理（文档已注明，不是缺陷）。三张可疑帧已导出
  `artifacts/{06_find,18_wifi,08_settings_display}_125.png` 供人眼判读。

### 17.10 最终镜像 + 引擎配对已刷入（2026-11-26 晚）

- 构建（dev `bf7836e2`，含 06/18 的界面修复）：`[SUCCESS] 427.4 s`，RAM **94,312 B (28.8%)**、
  Flash **5,941,167 / 6,291,456 (94.4%)**、bin **5,946,432 B**。
- **pdfmod 重建（用户已授权）**：`compiledb` 74 s 生成 `compile_commands.json`（51 MB），
  ★ 实测**没有**清掉 `.pio/build`（§70.5 那条旧记录需要更正）；先整目录备份到
  `/tmp/keep_build_bf7836e2` 作为保险。引擎 `build/pdfmod.bin` **1,929,200 B**
  （分区 1,966,080，余 36,880），头部 `CMP1 / v2 / abi 4 / hostApi 1.0 /
  layoutKey 0x7D84634F（flash）/ engineRev 3562`，**`buildId == sha256(firmware.elf)`**
  （`cb152bf9…`）——v2 契约下这是"同一次构建"，配对成立。
- 刷入：app0 + **六个数据包**（`i18n` 现为 **1879 键**，`content=0xc75439a8`）+ app1（`0x610000`）
  + pdfmod（`0xC10000`），全部 `Hash of data verified.`；数据分区复验六头 OK（`core tier=3500`）。
- 开机：`pack: 34 languages, 1879 keys`、`CORE carrier 642855 -> 971556, tier 3500`、
  `0.8.0-rp`、0 个 `[ERR]`、`Free 56,451 / MaxAlloc 31,732`。
- ★ **随后 S3 的 USB-Serial/JTAG 卡死**：端口节点仍在，但 `before=usb_reset/no_reset/default_reset`
  三种策略都 `Failed to connect`，串口零输出。这是本板已记录的形态（反复开关端口会卡），
  **恢复只能物理断电**（拔插 USB 或长按电源）。因此下面两项仍待做：
  ① `CMD:PDFENGINE` / 打开 PDF 确认引擎可用（不再"需要更新"）；② 复拍 06/18 两帧给用户看屏。
- ★★ **2026-11-26 复现与定性（重要）**：用户插拔 USB 后设备**应用完全正常**（屏幕可操作），
  第一次会话也拿到了 `Boot → InxRecent` 与 `PDFENGINE` 守卫的输出；但随后我**每发一条命令就新开一次
  pyserial**（`serial_port.open_serial`），几次之后就**再次静默**（6 s 零字节、esptool 也连不上）。
  ⇒ 纪律：**S3 的每一次验证会话必须"开一次端口、把要做的事做完"**，且**优先用
  `exp/plus_session.py` 的 `RawPort`（termios，O_NOCTTY，永不碰 DTR/RTS）**，不要用会触发复位的
  pyserial 打开方式（S31 早就因为同一原因采用了 RawPort，S3 要照样）。
  另：`CMD:PDFENGINE` 受"必须打开 PDF 阅读器"守卫限制，**无需 PDF 文件**的等价判据是
  `CMD:PDFMODTEST`（直接加载模块并打 `[PDFM] PDFMODTEST ok=… ops=…`）；`CMD:LS` 在本构型下无输出，
  不要拿它找测试文件。

### 17.11 ★ 引擎窗口随 app IROM 右移；重建后 PDFMODTEST ok=1（2026-11-26 晚）

**症状**：§17.10 的镜像启动正常，但引擎加载被拒：

```
[ERR] [PDFM] code map err=0 at 0x42da0000 (need 0x42d50000)
[INF] [PDFM] PDFMODTEST ok=0 ops=0x0
```

`esp_mmu_map` 成功（`err=0`）但返回的窗口不等于 `kPdfModuleCodeVaddr`——**不是**内存不足，
而是 app 的 IROM 长大之后，分配器给出的第一个空闲指令窗口右移了
（`0x42D30000`(11-24) → `0x42D50000`(11-24) → **`0x42DA0000`(11-26, ui-contract 合并)**，
约 +320 KB）。引擎是按**固定地址**链接的，不能重定位，所以只能把常量改到分配器实际给的位置。

**修法**：`src/pdf/PdfModuleApi.h` 两处必须同时改——
① `kPdfModuleCodeVaddr = 0x42DA0000`；② `kPdfModuleLayoutKey` 重算
（`pdf_module_layout::compute()` 混入了该 vaddr）：
**flash 布局 `0x7D84634F → 0x6735634F`**，SD/PSRAM 布局（Plus）`0xEE4B634F` **不变**，
因此本轮 Plus 的 app/引擎配对不受影响。
★ 只改 vaddr 不改 key 会直接编译失败（`static_assert` 就是为这一步准备的），这是有意的。

**重建与配对**（同一棵树、同一份 ELF）：
- app：`[SUCCESS] 198 s`，RAM **94,312 B (28.8%)**、Flash **5,941,167 / 6,291,456 (94.4%)**、
  bin 5,946,432 B；`firmware.elf` sha256 **`3d73db60…84ab`**。
- 引擎：`build/pdfmod.bin` **1,929,200 B**（分区 1,966,080，余 36,880），
  `buildId == sha256(firmware.elf)` True，`CMP1 / v2 / abi 4 / hostApi 1.0 /
  layoutKey 0x6735634F / engineRev 3564`。
- 刷入：`exp/flash_device.sh --skip-data`（六头预检全 OK，i18n **1879 键**、core `tier=3500`）
  + app1 `0x610000` + pdfmod `0xC10000`，四次 `Hash of data verified.`。
  回读两个 app 槽的 `esp_app_desc` 一致（`magic abcd5432`），镜像里新 key 在、旧 key 不在。

**设备证据（同一次会话内完成）**：
```
[INF] [PDFM] code mapped at 0x42da0000
[INF] [PDFM] engine loaded: code=1209679 data=28656 bss=26012
[INF] [PDFM] PDFMODTEST ok=1 ops=0x3fcb31e0
[INF] [CORE] core status: carrier=1 sd=1 ready=1 faceInUse=1 resident=0 tier=3500 problem=ok
```
真实 PDF：`CMD:PDF /testcomplex.pdf` → `opened: pages=2 outline=0`、
`reflow engine: 16 blocks -> 19 paragraphs`、`reflow page 1: 129 lines, 6 screen(s)`、
`PdfReader first frame: render=8171ms`。`exp/refresh_soak.py --no-photo` **36/36**。

**★ 更正我自己的两条误判（都写在这里，避免下次再绕）**：
1. **readpico 的控制台没有 `act` 命令**，所有命令都必须带 `CMD:` 前缀
   （`if (line.startsWith("CMD:"))`）。我发裸 `act` / `PDFMODTEST` 时设备「读得到心跳、写进去没反应」，
   被我判成"USB CDC 输入方向卡死"——其实只差 4 个字符。`act: <name>` 是 **Plus 的 `shell_demo`** 才有的。
   判据：发 `CMD:PDFMODTEST` 能在 1 秒内拿到 `[INF] [PDFM] ...`。
2. **`CMD:LS` 在 readpico 上是好的**（§17.10 里"本构型下无输出"是错的）：本轮用它列出了 `/`
   与 `/BOOKS` 的 19 个测试 PDF。
   另外这一轮**没有再出现**端口卡死：`serial_port.open_serial`（两步打开、先清 DTR/RTS）
   一次会话内连发 `PDFMODTEST`/`FONTCORE`/`LS`/`PDF`/`PDFNEXT`/`HOME` 全部正常，
   所以 §17.10 的"必须物理断电"只适用于**用 pyserial 默认方式开端口**造成的 ROM 下载模式；
   termios/RawPort 与两步打开的路线都不需要拔线。

**给下次的判据**：任何 app 代码增长后，`PDFMODTEST` 若报
`code map err=0 at 0x…(need 0x…)`，直接读日志里的两个地址：前者是分配器的真实窗口，
把它写进 `kPdfModuleCodeVaddr` 并重算 key，然后**必须**重建引擎（旧引擎是旧地址链接的）。

### 17.1b 两条会伪装成"回归"的状态（刷完先看这里）

1. **pdfmod 与新 ELF 不配对**：app 每次重建，`appTag`（= firmware.elf 的 SHA-256）都变。
   只刷 app 不重建引擎 ⇒ 打开 PDF 会显示「引擎需要更新」，那是**预期**，不是本轮回归。
   Wi-Fi / UI 125% / 核心字体这三项都不依赖 PDF，可以先把它们验完再决定要不要重建引擎
   （重建需要 MuPDF 工具链，见 `docs/engineering/pdf-xip.md`）。
2. **数据分区在旧偏移上**（§17.1）：固件从 `0xDF0000+偏移` 读，旧包在别处 ⇒ 33 语言回退英文、
   常用字缺字。与 17.1 的"完整刷一次"是同一件事，别把它读成"字体链坏了"。

★ **设备可用性（2026-11-26 实测）**：一度只有 S31（`usbmodem1101`）在线，稍后连它也不见了 —
`/dev/cu.usbmodem*` 无匹配。设备轮必须从"端口真的在"开始；
`exp/serial_port.py` 的 `find_s3_port()` 会按芯片族拒绝把 S3 镜像写到 S31 上，别绕过它。

### 17.2 本计划自己的项

| 项 | 操作 | 判据 |
|---|---|---|
| core 是否真的在用（§15.28/15.33） | `CMD:FONTCORE`（本轮已实现，main.cpp 的 `CROSSPOINT_SYSTEM_FONT_PACK` 块内） | 一行 `core status: carrier=… sd=… ready=… faceInUse=… resident=… tier=… problem=… sizes=…->… sd=…`；`faceInUse=0` 才是"读者看到的还是小字面" |
| 无卡兜底 | 拔卡开机 | 出现 `resident core installed: ... KB tier 3500 (no SD card)`，晋江列表里的 拟/勾/综 不再是方框 |
| RTL（阿语/波斯语） | 设置 → 语言 → العربية / فارسی | 页面不空、正文右起、数字不误反；这是 `mustRefuse` 之后**仍然允许**的两条（走下载世界字族那条路时才拒绝） |
| 语言选择器与加载路径一致（§15.27） | 选一个 packed 语言再重启 | 选择器不再出现"能选但重启后静默改回"的第三种状态 |
| 字体观感 | `CMD:FONTDEMO 18` | 同屏四档差异肉眼可分（1-bit 25% / 1-bit 50% / 4 级 / 16 级） |

### 17.3 转交的 Wi-Fi 修复（`494ecf56`，宿主 16 项 + 6 变异已过，缺的是设备证据）

原始症状：首页「检查晋江更新」→「错误 / 通用故障 / `<用户 SSID>`」（末尾那串是 **SSID**，不是错误码）。
写进来时故意不留真名：这份文档一度被 §16.1a 列为"要同步进 public"（现已改为不同步，见那里的说明），
而 SSID 属于 §13.4 明令清洗的私有串 —— **无论是否发布，执行日志都不该带用户网络名**。
本轮的每条修复都留了会打字的判据：

| 断言 | 期望 |
|---|---|
| 命令闸门生效 | 正常路径**不应出现** `station claimed while a radio command was still executing` |
| 拒绝被命名 | 若仍有失败，日志给 `radio bring-up refused: cause=... mode=... status=... reason=... events=...`，而不是只剩「通用故障」 |
| 存储状态不再污染 | 出现 `ignoring a stored failure status (%d) from an earlier attempt; events=%u` 时，本轮连接仍应继续并成功 |
| join 侧 | 失败时是 `join rejected: ssid=... reason=... events=...` 或 `join not issued: ...`，两者可分（前者驱动收了请求、后者根本没发） |
| modem sleep 策略 | `modem sleep is off (verified on the idle path)`；若打 `cannot disable modem sleep; ...` 则 §85 的 PHY abort 风险仍在 |
| 待机静默重连 | 待机里不弹 Wi-Fi 页也能重连；释放时 `releasing radio (mode=%d)` / `radio released (association dropped, stack intact)` |
| 慢命令护栏 | `radio command gate held over %lu ms; proceeding anyway` 只应作为异常出现 |

跑法：一次会话内「首页 → 检查晋江更新」×3、设置 Wi-Fi 进出 ×2、待机→唤醒→再待机 ×2，
然后 `grep -nE "radio bring-up refused|station claimed while|join rejected|join not issued|ignoring a stored failure|modem sleep" device_log/live.log | tail -40`。
分享日志前必须 `python3 exp/redact_log.py --self-test` 再脱敏（§10 红线）。

### 17.4 收尾

`exp/refresh_soak.py`（显示链路未被字体/Wi-Fi 改动破坏）、启动 `0 个 [ERR]`、
`CMD:REFRESHMAP` 停在首页。**刷机与上机验收都属于用户**，本会话到此为止。

## 18. public 同步与 0.8.1 发版（2026-11-26 晚）

迁移原则：**public 自己的发布脚本/工作流/文档保持不动，dev 的共享源码整批过去，冲突按“哪边带发布修复”逐文件判定。**

### 18.1 同步范围（136 个文件 + 31 个新增）

- 整批复制：`src/**`、`lib/**`、`assets/fonts/*`、`ports/metalio_plus/**`（除 `plus_resource_key.local`）、
  `scripts/**`（除 public 自有）、`test/` 之外的新测试脚本。
- **保留 public 自有**：`README*`、`CHANGELOG`、`site/**`、`docs/**`、`AGENTS.md`、`.github/workflows/**`、
  `scripts/{build_cpyos_release,build_cpyos_site,verify_release_artifacts}.py`、`scripts/tests/test_release_artifacts.py`、
  `scripts/tests/test_web_flasher.py`、`scripts/tests/test_plus_flash_manifest.py`、`font-extras/README.md`。
- **从 dev 取新版**（public 的旧版会误判）：`nightly_targets.py`、`package_nightly_target.py`
  （按 env 推导分区表、`partition_layout_conflicts`）、`test_nightly_release.py`、`test_system_font_pack.py`
  （`font_cmap` 解析、tier 感知）、`generate_data_manifest.py`、`generate_pack_manifest.py`、
  `build_font_extras_manifest.py`、`build_ui_font_subset.py` 及 `data_manifest.py`/`font_cmap.py`/`font_flash_cost.py`
  等新模块。
- **`src/main.cpp`**：取 dev 版（含 viewport/PDF 钩子），再补回公共树的运行期闸门
  （`#if !CROSSPOINT_SERIAL_BENCH` 拒绝 CAT/LS/PUTFILE/RM/MOVE/UNLOCK 与全部 `*DEMO`），
  并把私有测试路径改为 `/BOOKS/test.pdf`、`/test.epub`。
  ★ 闸门里 `PUTFILE`/`CAT` 必须写成带尾空格的 `"PUTFILE "`/`"CAT "`，否则
  `test_serial_command_shadowing` 会判定“短前缀遮住后面的长前缀”——这是该测试存在的意义。
- 品牌清理：`Pond v5 → refreshed UI`、`rpr → kiikoread`（20 个文件），并抹掉 Plus 文档里一处真实 SSID
  （`<saved-ap>`）。字符表 `*.txt` 里的“塘”是字表内容，不改。
- `.gitignore` 增加 `/repos/`（本地发版暂存与整片备份，4 GB，绝不入库）。

### 18.2 发版闸门的三处修正

1. **`--full-install-only` 从发布工作流移除**。
2. **布局基线改为 0.8.0 的落盘布局**：`build_cpyos_release.py` 原来拿 `0x740000/0xE70000`
   当“未移动”的基准，而 XIP 表一直是 `0x610000/0xDF0000`，于是**每个 0.8.1 包都会被判成布局迁移**、
   拒绝生成升级清单。现在基线是 `(0x610000, 0xDF0000)`（0.8.0 已迁移到位），未来再移动仍会拦下。
3. **打包器按镜像所在 env 取分区表**：`nightly_targets.partitions_csv_for(..., firmware=...)`。
   原来用 `target['partitionsCsv']`（nightly 表 6.375 MiB / spiffs 0xCD0000）去量 PDF 镜像，
   既报假的“布局迁移”，又会把 app0 余量算错。现在打印 `partition table: partitions_readpico_xip.csv`。

### 18.3 构建与产物（public 树，本地）

- `readpico_pdf_jjwxc`：`[SUCCESS] 367.7 s`，RAM **94,288 B (28.8%)**、
  Flash **5,931,403 / 6,291,456 (94.3%)**、bin **5,936,672 B**。
  `esp_app_desc` 本地显示 `cpyos-public / cpyos-0.8.0-7-g09de40fd-dirty`（共享
  `libesp_app_format.a` 由别的树最后生成，§23.6g），**CI 从干净检出重建后才权威**。
- 引擎：`build/pdfmod.bin` **1,929,200 B**，`buildId == sha256(public ELF)`（`c122c2c1…`）、
  `layoutKey 0x6735634F`、`engineRev 2751`。
- `generate_data_manifest.py --env readpico_pdf_jjwxc`：spiffs `0xDF0000`，core **tier 3500**（642,887 B），
  尾余 28,857 B；`verify_release_artifacts.py` 六个数据包 sha 全 OK。
  ★ 只在构建前生成清单会被 `pio run` 的预脚本重写 `build/i18n_pack.dat`，**构建后要再生成一次**。
- 打包演练（`--output /tmp/dist081`）：11 个安装段、**8 个升级段**（app0/app1 + 六个数据包，
  引擎不进 OTA 清单，由阅读器的就地更新走 `pdf-engine` 滚动索引），`cpyos-readpico-0.8.1-full.zip` 10.3 MB。
- 测试：public 现有 20 个发布相关 Python 模块全过（`release_artifacts`/`nightly_release`/`system_font_pack`
  (25 项)/`emoji_pack`/`web_flasher`/`plus_flash_manifest`/`settings_icons`/`serial_command_shadowing`/
  `plan_doc_integrity`/`font_extras_manifest`/`language_font_coverage`/`font_flash_cost`/`rtl_fallback`/
  `system_core_font_api`/三个 pdf gate/`pdf_module_abi`/`license_scope`/`font_ids`）。
  ★ 其余失败属于 public 没有 dev 的 `exp/` 夹具与既有桩漂移，与本次同步无关。

### 18.4 发布

- 提交：`7d7a60fe`（同步）、`c7675038`（release 0.8.1，含版本号 0.8.1、CHANGELOG、`docs/releases/0.8.1.md`、
  `0.8.1.ota.json`、`plus-0.8.1.md`、`plus-0.8.1.cloudzao.txt`）。已推送 `fork/cpyos`，tag `cpyos-0.8.1` 触发
  **CPYOS Release**（Read Pico）与 **CPYOS Plus Release** 两条工作流（同一 tag 双触发）。
- **引擎契约提醒**：0.8.1 改了 `layoutKey`，0.8.0 的引擎会被拒（`Incompatible`），
  阅读器会就地弹出 `PdfEngineUpdateActivity`（拒绝原因可下载），完整安装自带新引擎。
  升级清单不含引擎是**有意**的：引擎由滚动索引单独更新，避免 OTA 清单与 pdfmod 分区耦合。
- 待 CI 结果：Release 资产（18 项左右）、`SHA256SUMS`、Pages `latest.json`/OTA、CloudZao `0.8.1-e4p`，
  以及 `esp_app_desc` 必须是 `cpyos` / `cpyos-0.8.1`（无 `-dirty`）。

### 18.5 发版事故与修复（2026-11-26 晚，0.8.1 已上线）

首次跑 `cpyos-0.8.1` 时 Read Pico 作业在三个地方依次失败，Plus 作业一次通过：

1. **`sha256sum: ota: Is a directory`**：0.8.1 是第一个带 `ota/` 清单的发布包，工作流仍用
   `sha256sum *`。改为 `find . -maxdepth 1 -type f -printf "%f\0" | sort -z | xargs -0 sha256sum`。
2. **Pages 要求本地 `site/pdf-engine`**：引擎索引早已迁到滚动 `pdf-engine` release（§88.3），
   站点脚本还在要求本地暂存。现在接受“随发布包上线的 `*-pdfmod.bin`”，并仍然校验 magic/abi/
   hostApi/layoutKey 与固件 0xB0 的 ELF build id。
3. **一份 release 同时下载了两台设备的引擎**：Pages 下载整个 release，`plus-pdfmod.bin`
   用的是 SD 布局。校验器改为**按 ELF build id 选出属于本固件的引擎**再验契约，别的设备的引擎
   只作为同级文件存在，不参与判定。

修复后 Pages 部署成功：live `latest.json` = 0.8.1、`ota/readpico.json` = 0.8.1；
`downloads/0.8.1/manifest-upgrade.json` 8 段（app0/app1 + 六个数据包，core 在 `0xf4c000`），
`cjk_core_3500.dat` 可直接下载（642,887 B）。引擎滚动索引里 0.8.1 的 readpico 条目
layout `0x6735634F`、rev 2753，build id 与已发布固件 `0xB0` 一致。

### 18.6 字体方案定稿：一个 core 档 + 扩展下载（2026-11-26 用户拍板）

- **两个设备统一预装 3,500 档**；`中文扩展 cjk-core = 8,105` 是两设备通用的可选下载
  （家族名 `CPYOSCJKCore`，就地覆盖升级），不再有“Plus 预装 8,105、扩展包形同虚设”的错位。
  依据是算术不是口味：Read Pico 的 2.0 MiB spiffs 六包后只剩 **28,857 B**，而 8,105 载体
  比 3,500 大 **997,419 B**，app0/app1 各余 ~355 KB、pdfmod 余 36 KB，无处可挪。
- 代码：`CORE_TIER_POLICY = "3500"`（`choose_core_tier` 在 preferred 放不下时仍回落），
  两布局的清单现在指向**同一个** `build/cjk_core_3500.dat`（同名同字节）。
- **同时修掉两个静默缺陷**：
  1. `readpico-packs.txt` 写别名 `cjk_core.dat`，而发布包里只有 `cjk_core_3500.dat`；
     数据包是 `required=false`，下载落空会被**静默跳过**，设备就不刷新 core。现在发布名
     **就是**包里的文件名，别名表删除，打包器逐行比对包清单与刚写出的文件。
  2. 0.8.1 已发布的 `readpico-packs.txt` 仍带旧别名（点“仅更新数据包”会拿 Plus 的 8,105
     并对 sha 失败）；**普通 OTA/网页安装不受影响**（它们走 manifest，名字本来就对）。这条
     留到 0.8.2 随新包一起换掉。
- **跨设备命名风险已核实为不存在**：曾怀疑 `i18n_pack.dat` 两设备不同（Plus 用
  `--builtin-langs en,zh_cn`）。实测同一棵树用 `all` 与 `en,zh_cn` 各生成一次，
  两个包**逐字节相同**（sha256 `6598cf8b…`，1,879 键 / 36 语言）——`gen_i18n.py` 的
  `build_pack_bytes` 取 `languages - I18N_PACK_EMBEDDED_CODES`，与内置语言无关，也没有
  e4plus 特有文案。§67.18 那次“different key set”是**陈旧包**（来自别的提交/旧生成器），
  不是设备差异。core 统一到 3,500 后六个数据包在两设备上字节一致，单名发布不再有歧义。
- **仍要做（0.8.2）**：Plus 的暂存改为按 `data_manifest_plus.txt` 取文件（原先硬编码
  `build/cjk_core.dat` 别名）；`SHA256SUMS` 拆分——Plus 作业改写 `plus-SHA256SUMS`，
  平名留给 Read Pico（0.8.1 的 `SHA256SUMS` 只覆盖 readpico 的 14 个文件）。

### 18.7 0.8.2 发布结果（2026-11-26 晚，已上线）

**版本与产物**：tag `cpyos-0.8.2`（commit `de6d7681`）；Read Pico `0.8.2-rp`、
Plus `0.8.2-e4p`。Release 共 38 个资产，`SHA256SUMS`（Read Pico）与
`plus-SHA256SUMS`（Plus）各覆盖自己那一半。

| 项 | 证据 |
|---|---|
| Read Pico 固件 | 5,937,760 B，镜像内含 `0.8.2-rp`，build id `8701af50…` |
| Plus 固件 | 6,557,984 B，镜像内含 `0.8.2-e4p`，build id `da63a13d…` |
| **core（两设备同一份）** | `cjk_core_3500.dat` 642,887 B / sha `d928f36e…`；两边清单都指向它，Plus 分区分区偏移 `0x15c000 → 0xe2c000` |
| 语言包（两设备同一份） | `i18n_pack.dat` sha `6598cf8b…`（与 `--builtin-langs` 无关，§18.6 实测） |
| Pages | `latest.json` / `ota/readpico.json` = 0.8.2；`downloads/0.8.2/manifest-upgrade.json` 8 段，core `0xf4c000`，`cjk_core_3500.dat` 可直接下载 |
| 引擎索引 | readpico：layout `0x6735634F` rev 2760 build `8701af50…`；Plus：`0xEE4B634F` rev 2760 build `da63a13d…`，均与各自固件 `0xB0` 一致 |
| 校验 | 下载后 `shasum -c` 对固件、core、packs 清单全部 OK |

**这一轮又修掉三处发版阻塞**（都在 `cpyos` 分支，不改写 tag）：
1. `gen_i18n` 的包与内置语言无关 → 统一发布名不再有歧义（§18.6 实测）；
2. Plus 的数据包暂存改为**按 manifest 取文件**，校验和拆分为 `plus-SHA256SUMS`；
3. **CloudZao 上传连续两次写超时**（180 s）：市场步骤改为 **3 次重试**，并把
   **GitHub Release 放到市场之前**——市场故障不再导致“一个 Plus 资产都没有”。上传器本身
   也改为 600 s 超时 + 传输层重试（只对下一个 tag 生效，因为作业在 tag 树上取脚本）。

**跨树同步**：dev 的共享脚本与 public 逐字节一致（数据清单/包清单/字体子集/`publish_cloudzao_plus.py`），
`platformio.ini` 版本都到 0.8.2。public 专有文件（发布工作流、`build_cpyos_*.py`、
`docs/releases/*`）不回灌 dev。

## 19. 上游 “behind” 计数：它跟的是 `cpyos`，不是 dev（2026-11-26）

**为什么 GitHub 显示 59 behind**：GitHub 的提示是针对**被推送的默认分支** `fork/cpyos` 的。
§86 那次 `-s ours` 祖先合并（`af94a86c`）只做在 **dev**；`cpyos` 的基座仍是 `83b0f81`，
所以它相对 `upstream/main` 仍缺 58 个（§86 处置过的那一批）+ 1 个（`86ef6dcc`）= **59**。
dev 这边当时是 0 behind，上游在 2026-11-24 又推进了一个提交后才变成 1。

**dev 已清零**：`cd618864`（`-s ours`），`git rev-list --left-right --count upstream/main...dev`
= `0 1142`，且 `git diff HEAD^1 HEAD` 为空——只是记录祖先，不改任何文件。

### 19.1 这 59 个提交的归属与 credit（public 清零时照此写 merge message）

| 组 | 提交（上游） | 处置 | credit |
|---|---|---|---|
| 上游 2.0.0 与排版线（§86 低风险批 + M2–M6 + 阅读/功能项） | `a6fd569f..27d54817` 共 58 个 | **吸纳/参考实现/跳过**（逐项见 §86；§40.2 列出明确不取的项与理由：SDK gitlink、2.0.0 排版重写、AES-256 清单、只认陀螺仪、行距改值、clippings、BLE 子系统） | Eszter Schuffert、Sung-jin Brian Hong、Tuan Q. Nguyen、SHMILYapos、Justin Mitchell、Leopoldo Pla Sempere、Joko Triyanto、Kentton Hamaluik、Uri Tauber、0x1abin |
| eego-a4 BLE 翻页恢复 | `86ef6dcc` | **跳过（本树已等价）**：`[eego_a4_hardware]` 本就用 `s3_ble_psram.lib_deps/extra_scripts`；测试改动只针对上游断言 | Moku Yui（co-author MokuMMk） |

> 上表是“把 behind 归零”的**依据**，不是又一轮合入：58 个里被吸纳的部分早已以本仓自己的提交落地
> （§86 逐项点名），被跳过的仍留在上游；`-s ours` 只是让 GitHub 的计数器归零，不改变任何文件。
> 写 merge message 时必须带上这张表（作者与处置），否则下一个人会再次问“这些提交去哪了”。

### 19.2 public 已同步清零（2026-11-26，用户要求三者同步）

要在 GitHub 上真正归零，需要在 **`cpyos` 分支**做同样的 `-s ours` 合并并推送：

```bash
cd repos/cpyos-public
git fetch upstream --prune
git merge -s ours upstream/main -m "<§19.1 的归属表>"
git rev-list --left-right --count upstream/main...cpyos   # 期望 0 <ahead>
git push fork cpyos
```

**已执行**：`cpyos` 合并提交 `c2ed6df8`（merge message 带 §19.1 的归属表与 credit），
推送后 `gh api .../compare/0x1abin:main...Yana-Hangabina:cpyos` 返回
`behind_by=0, ahead_by=389, status=ahead`；镜像分支 `main` 也 fast-forward 到 `86ef6dcc`
（6b5566c8 → 86ef6dcc，`status=identical`）。
`-s ours` 不改内容：`git diff HEAD^1 HEAD` 为空，0.8.2 的 tag/Release/Pages 不受影响。
**dev 不推送**（本地集成分支）。

## 20. 「还是缺字」与「无法写入存储卡」：两半的真因都不是 core 字体本身（2026-11-27，dev）

用户报 0.8.2 readpico 刷完后进晋江书籍列表仍有一堆方框（允许截图核对），e4plus 上想装
中文扩展字体（8,105 档）验证覆盖，漫长下载后报【扩展字体下载失败 / 无法写入存储卡】。
两边的直觉结论都是「core 没装上」——**两边都错**，而且错在不同的地方。

### 20.1 缺字：core 明明在用，是**回收没有配对的恢复**

`CMD:FONTCORE` 在同一台设备、同一次开机里报：

```
core carrier=1 sd=1 ready=1 faceInUse=1 tier=3500 problem=ok
```

分区里的 `CPFZ` 载体在、已释放到 `/fonts/CPYOSCJKCore/CPYOSCJKCore.ttf`、已注册、正被使用。
所以 §15.14 那一整条「装载/释放/占用」链没有坏。坏的是它**活不过一次联网**：

```
<进入晋江 App>  [SDFS] font supplements: 1 families (7 UI roles)      ← 已注册
               [NET] release render memory for network: psram=... internal free=... largest=...
               [SDFS] unloaded supplement family 'CPYOSCJKCore'       ← NetworkStartup::prepare() 卸掉
<打开书架/发现页>  [FCM] missing glyph U+771F / U+6551 / U+80E1 / U+6770   ← 真/救/胡/杰
```

`NetworkStartup::shouldReleaseRenderMemory()` 在 readpico 上几乎恒真（internal free
常在 64 KiB 门槛以下），而它回收的是**整个字体状态**——supplement（含从数据分区释放的
阅读 core）恰恰是 UI 唯一覆盖 3,500 字的来源，app0 内嵌只有 ~1,526 码位的 UI 子集。
`releaseLoadedFont() → unloadSupplementFonts()` 之后，**没有任何普通界面会把它们装回来**：
`ensureLoaded()` 只在阅读器/文字设置里调用，`sdFontReloadPending` 那块消费代码还被
`#if FREEINK_CAP_TOUCH && FREEINK_DEVICE_READPICO` 关着，且只在**深睡醒来**时跑。
于是联网之后画出来的每一页都退到 1,526 子集。四个被点的字里只有 箳 U+7B33 真的需要
8,105 档；其余全在 3,500 内——**用户看到的"还是缺字"其实是被卸掉的字体，不是覆盖不够**。

### 20.2 修法：把「回收—恢复」做成显式配对，规则只有一个属主

* `src/FontRestorePolicy.h`（纯头、宿主可测）：`font_restore::due()` 判定四个条件——
  有挂起回收、驱动侧没有在飞的命令（`!inFlight()`）、没有别的会话占住站点
  （`!stationClaimed()`）、没有网络工作持有（`networkHeld()` 或 `background_work::active()`），
  且静默期满 `kMinQuietMs = 1500`。
* `NetworkStartup.{h,cpp}`：`prepare()` 真正回收后 arm（`renderMemoryRestorePending()` /
  `renderMemoryArmedAtMs()`），提供 `rearmRenderMemoryRestore()` / `clearRenderMemoryRestore()`。
  回收方自己记账，别处不再猜。
* `src/main.cpp`：删掉 `sdFontReloadPending`，统一一个消费块——`due()` 通过才在
  `RenderLock` 下 `sdFontSystem.ensureLoaded(renderer)`；若加载后仍没有 supplement
  （SD 上真没字体），重新 arm 而不是静默放弃；然后 `requestUpdate()`。
  原来那块只服务「深睡后恢复」的 Read Pico 专用代码被它取代，非触摸/C3 也一并受益。

`test/font_restore_policy/`（9 检查 + 5 个变异全部检出）钉住四个门槛各自都能拦住恢复。

### 20.3 下载失败：`X.part.part` 与**五种原因共用一句"无法写入存储卡"**

`FontExtras` 把**自己已经叫 `CPYOSCJKCore.ttf.part` 的暂存路径**交给 `downloadToFile()`，
后者按 `<dest>.part` 约定又加一层，于是设备上真的落下一个 0 字节的
`/.fonts/CPYOSCJKCore/CPYOSCJKCore.ttf.part.part`（§61.6 那个坏簇链家族的成员），
而多出来的那次 FAT rename 毫无收益。更糟的是**错误归因**：无 Wi-Fi、超时、HTTP 非 2xx、
SHA-256 不符、卡上放不下，五者全部塌成 `Failure::SdCard`，UI 只会说「无法写入存储卡」。
漫长的下载 = 线路慢或中途断，跟存储卡没关系，**用户被指向了唯一不需要处理的方向**。
e4plus 的 core 面（971,556 B）完好，也证实卡本身能写。

同类「调用方已有 `.part` 却再套一层」的站点全树扫到三处，全部改掉：
`src/FontExtras.cpp`、`src/plugins/PluginCatalog.cpp`（`plugin.part`）、
`src/activities/apps/airpage/AirPageActivity.cpp`（`kDownloadPartPath`，两个调用点）。

### 20.4 修法：暂存归属显式化 + 发布阶梯 + 具名失败

* `HttpDownloader` 新增 `Staging::InPlace / CallerOwned`（末位默认参数，其余调用方零改动）。
  `CallerOwned` 表示「这条路径就是调用方的 scratch，验证归我」，不再套后缀、不再二次改名。
* `src/util/FilePublish.{h,cpp}` + `FilePublishRules.h`（纯判定表）：把「发布到最终名」收敛成
  一个属主。阶梯 rename → remove+rename → 原地逐字节覆盖；判定为
  `Renamed / Replaced / CopiedOver / SourceMissing / DestinationStuck / CopyFailed`。
  第三条是 §22.5b 那条 FAT 规则的正面处理：**rename 不替换已存在文件**，而坏簇链会让
  `remove` 失败——两者都不该静默变成「下载失败」。覆盖前先查可用空间，够才写。
  `FontExtras` 的安装落盘与 `PluginCatalog::installFile()/saveCatalogCache()` 都改走它。
* 失败分类补 `Failure::SdFull`，i18n 新增 `STR_FONT_EXTRAS_NO_SPACE`
  （「存储卡空间不足」/ "The SD card is full"），并在写文件之前做空间预检。
* `font_extras::lastDetail()` 把机器可读的细节带回 UI：`FontExtrasActivity::failureBody()`
  显示「译文原因 - 具体细节」（哪条线路、HTTP 码、差多少字节、目标路径），
  错误卡与离线降级提示都用它；入口清 detail，`clearScratch()` 同时清 `X.part` 与
  旧版遗留的 `X.part.part`。

### 20.5 镜像与「设备自动选最快线路」

* 用户提的两个镜像：`ghproxy.net/` **0.8.0 起就在列表里**，本轮补上
  `ghproxy.homeboyc.cn/`；因 §48 实测它曾对 release asset 返回 403，排在末位
  （探测会自己把它淘汰，不会因此变慢）。
* 清单唯一化：`CPYOS_DOWNLOAD_MIRRORS` 从 `#ifdef CPYOS_OTA_MANIFEST_URL` 里挪出来，
  成为 OTA 与字体扩展共用的**同一份**；删掉 `src/FontExtras.cpp` 里那份 7 条的
  `kFallbackMirrors` 手写副本（两份必然漂移，AGENTS §60.6 同一教训）。
* 探测抽取：原先只有 OTA 内联一段采样循环。新增 `src/network/DownloadProbe.{h,cpp}`：
  `bestIndex()` 纯选择（按测得 bps，first-byte 破平，并列取更早者）+
  `selectUrl()` 用 `HttpDownloader::probeUrl` 每条线路拉前 32 KiB 实测。
  `OtaUpdater::selectFastestDownloadUrl()` 改为调用它，`FontExtras` 在
  **包体 ≥512 KiB 且候选 >1** 时先探测、把最快线路旋到首位（小文件付不起三次握手）。
* **为什么不用 ping**：这些是 HTTP 代理，ICMP RTT 不等于设备实际要付的时间——
  不含 TCP/TLS 建立、不含镜像自己回源、也不含它的带宽上限；有镜像直接禁 ICMP，
  而 §59.10 已证明这条链路上真正会变的量是 goodput。`probeUrl` 测的就是实际端点的实际吞吐，
  有界（32 KiB、每候选独立超时、可取消），且复用下载本身要走的 TLS 路径。

### 20.6 测试与工程约束

* 新增 `test/font_restore_policy/`（9 + 5 变异）、`test/file_publish/`（177：6 个手写现场用例
  + 32 组合性质扫描 + 六种 Outcome 可达性正对照；6 个变异全部检出）。
* 新增 `scripts/tests/test_download_staging.py`（CI 会 discover 到）：解析全部 `downloadToFile`
  调用、识别「目的地是由 `... + ".part"` 绑定的变量」这类暂存名，要求它必须显式
  `Staging::CallerOwned`；含好/坏形状双向 fixture 与「真实树至少解析到 6 处」的下限。
  实测把 `FontExtras` 的 `CallerOwned` 临时删掉，它会准确报 `src/FontExtras.cpp: temp`。
* i18n：1881 → **1882 键**，EN 内嵌 blob 32,712 / 32,767（**余 55 B**）——
  下一批英文键必须先跑 `gen_i18n.py` 再动笔；键数变了 ⇒ 与本机数据分区必须配套整包重刷。

### 20.7 真机验证（2026-11-27，readpico / `/dev/cu.usbmodem1301`，两槽 + 六个数据包）

镜像 6,015,904 B，`esp_app_desc.project_name=crossmux`（version 字段现在是
`backup/dev-pre-reconcile-202611` —— 别的会话建了那个 tag，`git describe` 就取到它，
不是别的树的构建）；RAM **94,440 B (28.8%)**、Flash **6,010,639 / 6,291,456 (95.5%)**。
`exp/flash_device.sh` 写 app0 + 六个 blob，六个包头回读一致
（i18n **1882 键 / 354,380 B**、core `CPFZ v1 tier=3500 packed=642855 raw=971556`）；
同一镜像再写 app1（`0x610000–0x00bccfff`，pdfmod 未碰），两次 `Hash of data verified.`；
`0xe70000` 的 12 个出厂字节仍在保留区间内、未被擦。

**回收—恢复配对（本轮主修）在真机上成对出现，且缺字归零**：

```
[5697] [NET] before font reclaim: ... PSRAM free=3200540
[5701] [NET] after font reclaim:  ... PSRAM free=4450860     ← +1.25 MB，supplement 被卸
[7654] [SDFS] font supplements: 1 families at 16pt (7 UI roles)
[7801] [MAIN] render memory reclaimed for the network was given back: 591 ms
```

- 整场会话 `[FCM] missing glyph` **0 条**（修复前同一台设备同一入口是 4 条：
  U+771F/U+6551/U+80E1/U+6770）。
- 决定性画面：未登录走 **发现 → 古言** 榜单（`discovery 古言 page 1: 98 rows`，
  GBK 34,793 B），截帧 `artifacts/jjwxc-font-20261127-online/03_list.png` 逐行干净
  —— 黑化/造物主/逢魔/巡礼/阴湿/病态/伪君子/女尊/强夺/招惹/燎野 全部是 3,500 档内、
  app0 UI 子集外的字。
- `CMD:FONTCORE` 全程 `carrier=1 sd=1 ready=1 faceInUse=1 tier=3500 problem=ok`，
  并且数据分区 core 与 SD 面从此同源（不再有 §66 那条 `keeping the installed face` ERR）。

**下载那半：错误不再被说成存储卡，但 10 MB 包在本机链路上取不下来**

- 走真实 UI 路径装 `中文扩展（含日文假名）9.9 MB`：静默连上保存的网络
  （`connecting saved network` → `saved network connect ok`，不弹 Wi-Fi 页），
  worker 全程持 240 MHz 锁；探测按预期发生并打出数字：

```
[FEXT] probe github: 5 KB in 13470 ms (0 KB/s, first byte 1417 ms)
[FEXT] probe mirror: failed after 6543 ms
[FEXT] error (6): 下载失败          ← 旧版这里会说「无法写入存储卡」
```

- 同一时刻同一 URL 在 Mac 上（同一 AP、`--noproxy`）：**direct 144 KB/s、gh-proxy.org
  123 KB/s，TTFB 1.4–1.7 s**。所以设备侧不是「镜像慢」，而是**设备的 TLS 传输在十几秒内
  断流**（`wolfSSL request failed: status -1`），两次真实尝试分别在 18.3 s / 7.0 s 断开。
  这推翻了「线路慢」的省事解释，是一个**尚未收盘的独立问题**（下一步按 §60.11 用
  `CMD:HEAPINFO` + `probe` 拆分握手/首字节/持续流，并和 OTA 的测速路径对拍）。
- 因此本轮不宣称「8k 版覆盖」已被证明：设备上仍是 `tier=3500`，`installed packs: 1`
  （emoji-full）。8,105 档的覆盖验证要在能跑满 100 KB/s 的网络上做。
- 顺带把探测的措辞改成诚实的：当所有线路都测不出吞吐时打
  `no route measured any throughput; using <label> (first byte N ms, transfer broke)`，
  而不是把一条 0 KB/s 的失败线路说成「选中的快线路」。

**另一件与本轮无关但要知道的事**：设备上那次会话的 `sid` 已失效
（`shelf redirected to .../my/login -- the session is dead`、`在线书架 -> 需要登录`）。
**没有**为验证去触发任何登录或验证码请求（每次都是风控计数）；需要在线书架的用户
要自己在设备上重新登录或用 §62 的网页会话导入。

## 21. 内存「归属 + 配对 + 契约」第一轮：只读账本落地，契约表被第一次真机 dump 改正（2026-11-27，dev）

用户上一轮要的是理论分析，这一轮要的是"合理推进建议的验证与归属+配对+契约"。
先把结论定住，再写做了什么。

### 21.1 路线取舍（为什么不是"再包一层分配器"）

readpico 上"涉及 Wi-Fi 容易出问题"不是 PSRAM 总量（8 MB，显示驱动先拿走约 3.1 MB），
而是**内部 RAM 的连续块 + 谁拿着、什么时候还**。四条历史事故（§7 分配器静默用内部 RAM、
§49 切 40 次字体后 largest 2.75→1.18 MB、§59.10 `free 19 KB / largest 7156` 握手失败、
§20 回收字体未配对恢复）没有一条是"总量不够"，全部是**归属不可见 + 配对缺失**。

因此三条候选里只选第三条：

| 路线 | 结论 |
|---|---|
| 自建 arena / 替换系统堆 | **否**：IDF、SdFat、wolfSSL、FreeRTOS 内部直接 malloc，钩不全；双池必然漂移 |
| 配额制（分配前问预算、超了就拒） | **否**：有权拒绝的抽象就会复刻 §7 那种"谎报自己位置"的静默失败 |
| 只读账本 + 契约表 + 配对规则 | **做**：记录、不决定；判据是"账本与堆是否一致"，不一致就报数而不是抹平 |

### 21.2 落地内容

**L0 只读账本**（`lib/Memory/MemoryLedgerRules.h` 纯判定 + `MemoryLedger.{h,cpp}` 实现）

* 链接期 `--wrap` 八个入口：`malloc/free/calloc/realloc` + `heap_caps_malloc/heap_caps_calloc/
  heap_caps_aligned_alloc/heap_caps_free`。归属键是**调用点返回地址**，离线用 nm 解析成函数名，
  所以它能覆盖"从没听说过这个模块"的代码（包括 IDF 库）；代价是 dump 必须配同一份 ELF。
* 256 行直接映射表 + **乘法散列**：先前写的 `(ptr>>8)&255` 在 4 KiB 步长的堆上只落到 16 行，
  宿主测试的分布断言把它抓住了（`distinctSlots(4 KiB 步长, 64 块) >= 48`），换成
  Knuth 乘数后同一断言通过。这条 mutation 也进了套件（`shift-mask index restored` 必须变红）。
* 无锁：行内唯一原子是 `ptr`（release 发布 / acquire 读取），计数用 relaxed 原子；
  表在 **内部 RAM**，且整个表 + 计数器都在 `CROSSPOINT_MEMORY_LEDGER` 后面——
  不能放 PSRAM（写内部 flash 时 cache 关闭，账本会在调用方脚下消失），
  也不能让未接线构建为它付 RAM（第一轮就把它从"永远存在"改成"接线才存在"）。
* 判据不是"账本说了多少字节"，而是 `crossCheck()`：**begin 以来堆的消耗 vs 账本归因**，
  四态 `not-wired / consistent / gap / contradiction`。负 gap 必须报 contradiction 而不是 gap
  （符号比较那处把 int32 与 uint32 混用会把"归因多于消耗"读成最大 gap；
  这条也有 mutation `sign comparison restored`）。

**L1 契约表**（`lib/Memory/MemoryContracts.h`，纯）：23 行，每行是
`{feature, declaredLimit, largestAsk, releases, restorer, measured}`，两条硬规则：
可被网络回收 ⇒ 必须有恢复属主；`declaredLimit == 0` ⇒ 必须 `measured == false`。
`kKnownUnpaired` 是显式债务清单（当前为空），新增"可释放无属主"就会变红。

**门槛与工具**：`test/memory_ledger`（807 检查 + 9 变异）、`test/memory_contracts`（394 检查 + 6 变异）、
`scripts/tests/test_memory_ledger_wiring.py`（宏与 `--wrap` 必须同现，且只管账本自己的符号，
不误伤 `panic_abort` / `xTaskCreatePinnedToCore` 这些别人的 wrap）、
`test_serial_command_shadowing` 仍覆盖新命令。设备侧 `CMD:MEMLEDGER`，主机侧
`exp/memledger_resolve.py`（地址→函数名）与 `exp/memledger_scenario.py`（三个场景重放）。

### 21.3 第一次真机 dump 的收获——这才是"值不值"的答案

启动后第一次 dump（readpico，`0.8.2-rp`，`wired=1`）把 43 个 ≥2 KiB 块、4.72 MB PSRAM 归了因：

```
1,118,544 B ×20  fiFontMalloc            844,596 B  emoji_font::install
  831,744 + 415,872 ×2  epd_hl_init      326,967 B ×6  hyphenation::loadBlob
  300,512 B  system_font_pack::begin      49,332 B  ui_script_font::begin
  103,968 B ×3（三个站点各一块）framebuffer  98,304 B ×2  xTaskCreatePinnedToCoreWithCaps
  14,336 B ×4  pvPortMalloc（= 内部 RAM 全部归因）
```

三条契约因此是**被改正**而不是被确认：framebuffer 是 3 块（311,904 B）不是 1 块；
新增 `display.hlBuffers`（epd_hl_init 1,663,488 B —— 这就是"为什么开机 PSRAM 少了一半"的第一句答案）；
`display.scanInternal` 标成 `measured=false`，因为它那 45 KB 连续内部 RAM 的分配
**根本不经过被包装的入口**，dump 里的内部 gap 就是它。

同时 `MEMCHECK` 诚实报出自己的盲区：PSRAM 自 begin 消耗 4,982,208 B、归因 4,723,813 B
（gap 258 KB，约 5%）；内部 RAM 消耗 126,868 B、只归因 14,336 B（gap 112 KB）。
**内部 RAM 这一半基本没被解释**（小于一千个 1–2 KiB 的 Wi-Fi/LWIP 缓冲 + IDF 自有路径），
所以"账本能回答内部 RAM 问题"这句话现在还不成立，只能说它把不成立量化了出来。

还有一个差点被误读的收获：2 KiB 门槛 + 256 行表在只有 43 个块时就开始挤（一次网络会话
steals 12→17），并把 `ui_script_font` 的行挤掉——我差点据此宣布"又抓到一条没有配对的释放"。
查代码后事实是 `ui_script_font::release()` **没有任何调用者**，那块内存还活着，
消失的只是表格行。处置：门槛提到 **8 KiB**（本模块要抓的事故都是 ≥32 KiB 的块），
dump 的措辞改成"离开表格（释放或被挤掉）"并把 steals 增量作为读判据。
★ 这条本身就是方法论：**没有配对判据的"消失"不是证据**。

### 21.4 有意不做（不是遗漏）

* **不做配对注册表**。今天只有一个恢复属主（render-memory），注册表是为假想的第二个用户付真实
  成本；契约表 + `kKnownUnpaired` 已经拒绝"可释放但无属主"的写法。等第二个释放者出现，
  抽象才有依据——这条与 §16「合成数据容器」是同一个判断。
* **不让 `contract::yieldOrder()` 接管 `NetworkStartup::prepare()` 的判定**。它现在是纯函数 +
  测试；把回收决策交给它的前提是账本能解释内部 RAM（见 21.3 的 112 KB gap），否则等于
  用一个看不见的表去决定最稀缺的资源。
* **不做 per-feature 手工 tag**：漏标的数据比没有数据更坏（读起来像测过了）。调用点返回地址
  是自动的，代价是必须离线解析。
* **不在未接线的构建里为账本付 RAM**：public/release、C3、模拟器、Plus 都不定义该宏，
  表与计数器一起消失。Plus 端口逐个列源文件，本轮没有把 `MemoryLedger.cpp` 加进去，
  因此它连符号都不存在（§71 那条"属主加文件三处同步"在这里的正确形态是**不动**）。

### 21.5 构建、刷写与真机数字（2026-11-27，dev `f040dc38`，readpico 已刷入）

- `readpico_pdf_jjwxc` **SUCCESS**：RAM **98,600 B (30.1%)**、链接 Flash **6,020,579 / 6,291,456**、
  `firmware.bin` 6,025,840 B；相对接线前基线（94,440 / 6,010,535）= **+4,160 B 静态内部 RAM
  （表 4,096 + 计数）与 +10,044 B Flash**。`esp_app_desc.project_name=crossmux`。
  链接自证：`nm` 有 `__wrap_malloc/__wrap_heap_caps_malloc/__wrap_heap_caps_aligned_alloc`
  与 `memory::ledger::begin`，`gSlots` 落在 **0x3fcaef74（内部 DRAM）**——不是 PSRAM，
  这是"写内部 flash 时账本不能消失"的物理证据。
- 刷写：`exp/flash_device.sh --skip-data` 预检六个包头一致后写 app0，同一镜像写 app1
  （`0x610000`），两次 `Hash of data verified.`；数据分区未动。
- 真机三张 dump（同一次开机口径，`exp/memledger_scenario.py`）：

| 场景 | live blocks | 归因 PSRAM | steals | 子门槛抖动 | MEMCHECK |
|---|---|---|---|---|---|
| 开机静置 | 26 | 4,811,897 B | 1 | 1,176,188 B / 4,854 | — |
| 一次网络会话 | 26→27 | +28,672 B | 1→1 | **+1,136,929 B / +2,849** | `gap cause=below-floor`，internalGap 130,500 |
| 文字设置 10 轮 | 26→27 | +80,544 B | 1→1 | **+1,948,252 B / +5,847** | 同上 |

- 归因结果（`exp/memledger_resolve.py`，17 个站点）：`fiFontMalloc` 1,024,804×5、
  `emoji_font::install` 844,596、`epd_hl_init` 831,744+415,872+415,872、
  `hyphenation::loadBlob` 326,967×6、`system_font_pack::begin` 300,512、
  **四个** 103,968 帧缓冲站点（`EpdiyLcdDriver::begin`×2、`epdiyLcdBegin`、
  `FreeInkDisplay::allocFrameBufferStorage`）、`xTaskCreatePinnedToCoreWithCaps` 98,304×2、
  `ui_script_font::begin` 49,332、`InxRecentActivity::tryLoadCoverCache` 33,302、
  `GfxRenderer::setBandUpdates` 103,968、`drawBitmapGrayscale16` 14,592。
  ★ 契约表因此被**改正**四处（framebuffer 由 1 块改 4 块、新增 hlBuffers / bandSnapshot /
  coverCache），并把 `display.scanInternal` 标成 measured=false。
- 回归门槛：`exp/refresh_soak.py --no-photo` **36/36**，0 欠载 / 0 Frame failed /
  0 unaligned band / 0 崩溃 —— 这是"全局包装 malloc/free 会不会拖垮 16 µs/行的喂给"
  这个问题的实测答案（在本场景集内：不会）。
- **两次工具纠正了我自己**（这两条比数字值钱）：
  1. 归因地址最初取在 helper 帧里，整表解析成 `__wrap_heap_caps_malloc+0x16`
     —— 一张"归因了任何东西都没有"的满表；改成每个 wrapper 内的宏。
  2. 2 KiB 门槛 + 移位散列让表在 43 个块就开始挤行，`ui_script_font` 的行被挤掉时
     我几乎据此宣布"又抓到一条没有配对的释放"；查代码发现 `release()` 无调用者，
     内存还活着。→ **没有配对判据的"消失"不是证据**；散列改乘法、门槛提到 8 KiB、
     dump 措辞改成"离开表格（释放或被挤掉）"并把 steals 作为读判据。
- 仍未闭合（写清楚，不算已验证）：
  * **内部 RAM 的归因几乎为零**（`internal=0`，gap 130,500 B，cause=below-floor）：
     内部 RAM 的持有者都在 8 KiB 门槛以下，本设计看不到"谁"，只看到"量"。
     下一步要么按区域分档门槛（内部 2 KiB / PSRAM 8 KiB），要么与
     `CMD:HEAPINFO` 的 region map 并读；在那之前 `yieldOrder()` 不接管 `prepare()` 的判定。
  * 每页面板耗时未做 A/B：`CMD:READ /JJWXC/…` 被 DRM 拒绝（见下），阅读器没能打开，
     所以只有 soak 的 36/36，没有"接线前后每页毫秒数"的对照。
- 顺带在真机上看到的两件事（都不是本轮引入，也都没有为验证去触发登录）：
  1. `[BKEY] wrapped by another identity or tampered` → `book key not for this device`：
     用户这张卡上的 `.key` 是**旧的 NVS 秘密（v1）**包裹的，而他那次整片网页刷写已经
     把 NVS 秘密换掉。§71.8 的硬件身份 v2 只保护**今后写入的键**，救不了已写坏的旧键，
     所以那本书需要「重新缓存」。这正是 §71.8 里写明"未做真机验证"的那一条被真机撞上了。
  2. `shelf redirected … the session is dead`：设备 `sid` 仍失效（与 §20.7 同一状态）。

## 22. 0.8.4 现场反馈第二轮：设置崩溃 / 文字消失 / Wi-Fi 全失败 / 缺字（2026-11-27，dev）

用户设备是 **0.8.4-rp**（同一份固件代码即 0.8.5），四个症状被要求分头查到确定为止。
四个分析结论（代码级证据）如下；标 UNPROVEN 的是唯一还缺的环节与它的取证方式。

### 22.1 崩溃：`PNC-04` = `operator new` 失败，且崩溃屏自己也死了

现场：`abort() was called at PC 0x4206e04c on core 1 ver=0.8.4-rp fult=PNC-04x1 +15
screen=Crash stage=enter crash#1 (new address) mem=35211/24564 psram=723388 up=4s`。

- PC 在 **0.8.4 的本地 ELF** 里就是 `HalSystem::crashNewHandler()` 的 `abort()`
  （`lib/hal/HalSystem.cpp:382-387`），**不是崩溃现场**。`PNC-04` = `operator new` 失败
  （`lib/Diagnostics/FaultCodes.h:137`），`-fno-exceptions` 下由 libstdc++ 的 new_handler 走到终止。
- `screen=Crash stage=enter` 是 `ActivityManager` 打的进入阶段戳（`ActivityManager.cpp:503`），
  说明这次 abort 发生在 **CrashActivity 自己的 onEnter 里**——第一死因不在这一屏。
  环里 `+15` 是**更早几次开机**留下的 15 个码（环只在主动复位时清）。
- **设置页的确定性失败点**：`getSettingsList()` **按值**返回（`src/SettingsList.h:1040-1044`），
  每次调用深拷贝约 130 个 `SettingInfo`（含 4 个 `std::function` 与若干 vector），约 **18 KB**；
  `rebuildSettingsLists()`（`SettingsActivity.cpp:489`）在临时表仍存活时又把条目 **copy** 进
  4 个分类 vector（再 ~18 KB）。现场 `largest=24,564 B`：第一次 18 KB 刚好放下，第二次必失败。
- 崩溃屏要求分配的地方：`CrashActivity::onEnter` 里有 `std::string panicMessage`、
  `bootTrailMessage` 与 `std::vector<std::string> contextLines`（`CrashActivity.cpp:11-30,42-140`），
  在堆已空时必然再抛一次 —— 所以"设置里崩 → 重启 → 崩溃屏也崩"。
- 首次死亡的确切分配点 **UNPROVEN**（新 handler 不记录请求大小）。取证方式：给
  `operator new/_Znam` 加 `--wrap`，把请求大小写进 `PNC-04` 的 detail，崩溃屏直接显示
  `new=<size>B`；并在 new_handler 里把当时的 `free/largest` 一起记下。

### 22.2 「文字不显示也没有方框」：face 在、字形为空的静默路径

- `GfxRenderer::drawTextRun` 有 5 条**什么都不画**的出口（`GfxRenderer.cpp:1342/1530/1539/917/806`）：
  字体 id 不在 `fontMap`、`fontCacheManager_->isScanning()`（整帧无字——对应"一闪一闪"）、
  字形位图为空（`TtfEpdFont::bitmapThunk` 在 `dataLength==0` 时返回 null，正是字形 arena 分配
  失败后的形态）、字形命中但没有位图。对"面存在但码位缺"才会画方框；**空白与方框是两条路**。
- 与空白最吻合的持久成因：`NetworkStartup::prepare()` 回收字体后，恢复块
  （`src/main.cpp:1826-1858`）只调 `sdFontSystem.ensureLoaded()`，**从不重新 `typography::apply()`**；
  而 `unloadAll()` → `clearPreferredFonts()` 会把角色到 pack 面的绑定清掉
  （`SdCardFontManager.cpp:118`），于是 `smallText` 角色指向的面没了 —— 设置行标签正好都用
  `smallText`（`SettingsActivity.cpp:1843`），整排标签空白而图标/取值仍在。
- 具体渲染出口属哪一条 **UNPROVEN**，但两条修复（恢复后重新 apply、解析到的 id 不在表里时
  退回 fallback 链并记码）不必等取证：它们把"静默"变成"有字或至少可见错误"。

### 22.3 Wi-Fi 全部失败：驱动在 0.8.x 不再被重建，一次拒绝就固化了

- 0.8.4 **已包含** dev 的门闩/站声明修复（与 dev 逐字节相同，0.8.3 落地）。
- 关键回归在 `releaseRadio()`（`NetworkStartup.cpp:507-546`）：0.7.0 是 `disconnect(true)` +
  `mode(WIFI_OFF)` + `esp_wifi_deinit()`；0.8.x 出于关 cache/tcpip 断言的考虑**只丢关联**，
  驱动与模式常驻。于是 `WiFi.mode(WIFI_STA)` 在 Arduino 里短路返回（`WiFiGeneric.cpp:602-606`），
  `setMode()` 的失败/拒绝状态随整场开机保留，每次点 Wi-Fi 字节一致地失败。
- 「连接失败 通用故障」来自 sheet 的 `NETWORK_ERROR` 文案（`WifiSelectionActivity.cpp:2092`）；
  三个入口：`setMode` 失败（A，内存/驱动）、`beginRefused_`（B，`WiFi.begin()` 当场被拒、无事件）、
  带事件的拒连（C）。
- 修复方向：失败时做一次**有界站复位**（`disconnect(true)` → `esp_wifi_stop()` → 200 ms →
  `esp_wifi_start()`；**不用** `mode(OFF)`/deinit，那条会 panic 在 tcpip_thread），再重试一次；
  把 `WiFi.persistent(false)` 提到扫描前的第一次 `setMode` 之前；给 A/B/C 不同的日志与文案。
- 具体入口（A/B/C）**UNPROVEN**：需要 `join not issued` / `join rejected` / `radio bring-up refused`
  三行中的哪一行。0.8.4 已带这些日志。

### 22.4 缺字：冥 永远缺；邪/世纪 是"补充脸不在"

- 3,500 核心面实际 3,639 码位：**冥 U+51A5 不在内**（`scripts/font_cmap.py` 实测），
  而 readpico 上 8pt 内置位图面被编译掉（`main.cpp:536`），所以**任何状态都会方框**。
- 邪/世纪 在核心面内、不在 1,526 码位 UI 子集里 —— 它们出方框即"补充脸没注册"。
  两条已知机制：`loadSupplementFonts` 在分配失败时 `break` 却仍记录 `supplementPointSize_/uiRoleCount_`
  （`SdCardFontSystem.cpp:1137/1171`），下一次调用据 `same` 短路；以及 22.2 的"回收不恢复"。
- 冥 的正解是**字体扩展包 cjk-full**（设置 → 阅读器 → 字体与词典 → 扩展字体）；提示链路已存在
  （`[FCM] missing glyph` → `FEXT` 弹窗），但要确保它在"只有冥这类**任何包都覆盖**的码位"时也能
  引导用户下载（而不是被当成噪音）。

### 22.5 修复清单（按确定性排序，本轮落地）

1. **崩溃屏零分配**：`CrashActivity` 全部改为定长 `char` 缓冲；`HalSystem` 增加
   `getPanicInfo(char*, size_t, bool)` 缓冲版本。
2. **记录失败分配**：readpico 用 `--wrap=_Znwm/_Znam` 把请求大小写进 `PNC-04` 的 detail，
   `new_handler` 同时记录 `free/largest`。
3. **设置页峰值分配减半**：分类表用 `move` 搬条目并 `reserve`，不再出现两份 18 KB 同时存活。
4. **恢复后重新绑定字体角色**：恢复块在 `ensureLoaded()` 之后调 `typography::apply()`。
5. **`drawTextRun` 对不存在的字体 id 退回 fallback 链**并记新码 `0xA3`（不再静默）。
6. **补充脸记账**：部分建成不记成健康；`hasSupplementFonts()` 检查阅读面 + UI 角色数；
   部分失败记新码 `0xA4` 并允许下次重试。
7. **Wi-Fi 站复位**：失败后一次有界 `stop/start` 重试；`persistent(false)` 前移；A/B/C 分类日志。
8. **冥 的引导**：缺字提示在"核心面不含、包可修"时给出确定文案（不新增英文键或复用现有键）。

验证：宿主测试（崩溃屏零分配的源码门禁、设置峰值、补充脸记账、drawText fallback）、
`test_fault_codes` 扩容、readpico + Plus + C3 三目标构建；真机验收矩阵在本轮末尾给出。

### 22.6 落地与验证（2026-11-27，dev）

提交：`4a950907`（崩溃屏零分配 + 失败分配取证 + 两道门禁）、`e0d1f8fa`（字体恢复/路由/补充脸）、
`489fe0af`（Wi-Fi 站复位）、设置列表 move 与之一并。

- `readpico_pdf_jjwxc` **SUCCESS**：RAM **98,608 B (30.1%)**、Flash **6,022,535 / 6,291,456 (95.7%)**、
  `firmware.bin` 6,027,792 B。镜像自证：`__wrap__Znwj/__wrap__Znaj` 在符号表、`new=%uB heap=%uK/%uK`
  与四条新日志串各 1 处、`resetStation`/`firstRegisteredFallback` 各 1 个符号。
- **为什么必须是 `_Znwj`**：xtensa 上 `size_t` 是 `unsigned int`，0.8.4 的镜像里 `nm | grep Znw`
  只有 `_Znwj`；包 `_Znwm` 链接通过、**一个字节都不记录**。`test_new_trace_wiring` 钉住这条与
  "定义 ↔ --wrap ↔ 宏" 三处一致。
- 新门禁：`test_crash_screen_alloc`（禁止 std::string/vector/wrappedText/new，变异验证为红）、
  `test_fault_codes` 扩展到 `STR-04..06`、`test_settings_api_keys`/`row_mapping`/`icons`、
  `test_memory_ledger_wiring`、`test_internal_flash_guard`、`test_callback_invocation_guard`
  全绿；`record_faults`/`stack_safety`/`invoke_callback` 三套宿主回归 PASS（`stack_safety`
  的本地 `detailOf` 助手因与新 API 同名而重命名）。
- **dev 全量发现集对比**：dev 失败 64 个模块 vs public 94 个；仅 `test_cpyos_release_packs`
  在 dev 独有，原因是 dev 的 `build_cpyos_release.py`（XIP 版）引用了 `data_manifest.PACK_ASSETS`，
  而两树的 `data_manifest.py` 都已改成 `asset()` API —— **这是既有漂移，与本轮无关**，
  发布脚本归 public 管，记录待单独收口。
- **Plus**：`lib/Diagnostics/NewTrace.cpp` 已加入 `cpyos_ui` 源列表（属主加文件三处同步的源列表那一处）。
  完整 shell 增量重链 **SUCCESS、0 error**，镜像 **6,626,624 B**（`0x651d40`，槽余 1%）；
  首轮只有 Plus 失败于 `getPanicMessage` 未在端口 compat 镜像（已补，`7327e04a`）——
  readpico 全绿不能证明端口，**Plus 必须真编**。
- **仍未证明（设备侧）**：崩溃屏在真实低堆下的显示、`STR-04` 的数值、Wi-Fi 复位是否解决该台设备、
  邪/世纪 恢复与 冥 的字体扩展指引。验收矩阵见 §22.7。

### 22.7 真机验收矩阵（下一轮刷写后执行）

| # | 操作 | 期望（串口/屏幕） |
|---|---|---|
| 1 | 正常开机后 `CMD:HEAPINFO` | `largest` 回到 ~24 KB 之上；进设置不再 abort |
| 2 | 打开设置 → 阅读器页 | 行标签全部有字（小字号角色已绑定） |
| 3 | 进入 Wi-Fi 页再返回 → 回设置页 | 标签仍正常（恢复后 `typography::apply` 生效）；`[MAIN] render memory ... given back` 出现 |
| 4 | 点 Wi-Fi 并连一个已保存网络 | 失败时出现 `station reset:` 行且最多一次；成功则 `join retried after a station reset` |
| 5 | 打开旧 key 的晋江书 → 重新缓存 | Wi-Fi 能连上（不再静默回首页）；返回后首页无 邪/世纪 方框 |
| 6 | 制造一次 bad_alloc（bench：`CMD:CRASHTEST new`） | 崩溃屏出现 `new=<size>B heap=<free>K/<largest>K`，且屏幕本身可翻页 |
| 7 | 搜索/打开含 冥 的书名 | 出现缺字提示并可进入「扩展字体」安装 cjk-full（3,500 档不含此字，属覆盖限制） |

### 22.8 不靠日志收口：把每条分支在代码里闭死（2026-11-27 第二轮）

用户明确：现场反馈拿不到串口日志，三个版本还没好。所以本轮不再"等下一份报告确认分支"，而是把
**所有已知分支**都做成自愈，并把诊断放到屏幕上：

- **Wi-Fi 恢复上移到唯一属主**（`NetworkStartup`，`04e03d9b`）：
  `setModeInternal()` 在 400 ms 重试仍失败后**重启驱动一次**（disconnect → `esp_wifi_stop`
  → 150 ms → `esp_wifi_start`，不碰 mode-off/deinit）再应用一次模式；`joinStation()` 在
  "`WL_CONNECT_FAILED` 且没有任何新断开事件"（= join 从未上过空口）时同样重启并**重新发起 join 一次**。
  这样 sheet、待机静默重连、晋江缓存队列三条路径**共用同一恢复策略**，sheet 里那份局部恢复已删除。
  Plus 端口与模拟器返回 false（compat 层自管链路）。
- **字体角色看门狗**（`760f1f44`）：主循环每秒检查 UI 实际使用的四个角色
  （`UI_10/UI_12/SMALL/CONTROL_18`）是否已注册；缺失就在渲染锁内 `ensureLoaded()` +
  `typography::apply()` 重建并重绘，记 `STR-07`。不再依赖"哪条路径记得恢复" —— 这直接消除
  "设置标签空白"和"联网后缺字方框"的任何未知成因。
- **崩溃屏零分配 + `new=<size>`**（上一轮）让下一次崩溃的照片自带分配大小与堆余量；
  即使拿不到串口，也够定位。
- 构建自证：readpico SUCCESS（RAM 98,616 B / Flash 95.7%），镜像内含
  `join refused without a radio event`、`station mode still refused`、
  `UI font roles were unbound`、`new=%uB heap=%uK/%uK`；`test_fault_codes`（新增 STR-07）、
  `test_crash_screen_alloc`、`test_new_trace_wiring` 全绿。

### 22.9 「从实现上避免」而不是自愈（2026-11-27 第三轮）

用户要求：不能只靠自愈，必须让错误状态在结构上无法出现。四条各自改成"不变量由唯一属主保证"：

1. **设置页：只存在一张表**（`7a18eaa9`）。`forEachDeviceSetting()` 带着全部板级/IMU 过滤与
   动态字体条目遍历源行，Activity **直接**把每行追加进四个分类 vector；不再有"整表 + 分类表"
   两份同时存活，`getSettingsList()` 保留但重用同一 visitor（一处定义"设备显示哪些行"）。
   0.8.4 现场那个 `operator new failed` 所依赖的第二次 ~18 KB 分配因此不可能发生。
2. **Wi-Fi：join 前必定先启动站**（`025dc175`）。`WiFi.mode()` 在模式未变时会短路，驱动停止状态
   可能藏在"看起来成功"的 mode() 之后；`esp_wifi_start()` 幂等（已运行返回 ESP_OK），现在在
   **每次 `WiFi.begin()` 之前**以及每次成功 `mode()` 之后无条件调用，"在已停止的站上 join"
   不再是可达状态。`NetworkStartup` 内的有界 stop/start 恢复只作为兜底。
3. **字体：策略是共享组件，不再只存在于 readpico 的 main**（`813d1dea`）。恢复配对与角色看门狗
   抽成 `font_health::tick()`（`src/FontHealth.{h,cpp}`），readpico 的 `src/main.cpp` 与 Plus 的
   `ports/metalio_plus/main/shell_demo.cpp` 都调用。**Plus 之前根本没有恢复消费者**——`prepare()`
   回收、无人归还，这是"换目标就漏"的又一例（与 `HalDisplay::getControllerName`、
   `getPanicMessage` 同形）。另外：补充脸完整才记账、`drawTextRun` 缺 id 退回已注册面、
   `removeFont` 清所有引用（既有），看门狗只作最后防线。
4. **崩溃屏：不变量是"零分配"**，由 `test_crash_screen_alloc` 门禁钉住；失败分配的大小与堆余量
   由 `--wrap=_Znwj/_Znaj` 与 new_handler 写进 `PNC-04/STR-04` 并显示在屏上——没有串口也能定性。

构建自证：readpico SUCCESS（RAM 98,616 B / Flash 95.7%），镜像含
`UI font roles were unbound`、`render memory reclaimed for the network`、`font_health::tick` ×3；
Plus **重新 configure 后** SUCCESS、0 error，镜像 **6,615,104 B**（1% 余量），同样含
`font_health::tick` ×3 与两条策略串。
★ 端口教训：`src/` 新增文件靠 `file(GLOB ...)`，**必须 `idf.py reconfigure`** 才会进构建
（只 `build` 会在链接期报 `undefined reference to font_health::tick`）。

## 23. 双设备鲁棒性全量审计（2026-11-27，四面并行 + 结构化修复）

四个只读审计面（网络生命周期、字体生命周期、分配/崩溃路径、非致命错误呈现），目标 readpico /
e4plus（含端口 main 与 compat）。本轮落地（提交 `809606d8`）：

| 面 | 已修（结构性） | 证据/门禁 |
|---|---|---|
| 网络 | `releaseRadio()` 尊重站声明/持有/后台工作（不再把队列的会话拆掉）；SNTP 持有按会话归还（四个 teardown 全部 resume，含 NULL 提前返回与蜂窝早退）；失败复位恢复 auto-reconnect；`wifi_attempt::classifyFailure` 把 status+802.11 reason 映射成具体原因并在 sheet 显示（未找到网络/超时/请检查密码/内存不足/驱动拒绝），不再一律「通用故障」 | `test/wifi_attempt` 新增 8 条映射断言；镜像含 `releaseRadio: a station claim is live` |
| 字体 | `font_health` 加有界退避（1s..60s），只有成功才重绘；"有 core 但无 supplement"才算失败；无 core 时不空转；core 的**阅读面**失败不再算完整；缺字提示只被 CJK 包抑制（world-scripts 不再让 冥 永远沉默） | 镜像含 `font restore incomplete` / `UI font roles unbound`；STR-06/07 |
| 崩溃/分配 | `pushActivityWith<T>`（no-throw + STR-08）替换全部 30 处 `pushActivity(std::make_unique…)`；PDF 文本缓冲改 PSRAM→内部 no-throw（STR-09）；Plus 端口装 C++ 失败钩子、开机记录 fault ring、RTC 保存 activity/stage/heap、panic 启动路由到共享崩溃屏（此前完全无崩溃路径） | 新门禁 `test_activity_push_alloc`（2 项）；`test_fault_codes` 覆盖 STR-08/09 |

### 23.1 第二轮：把上表"未做"里的可判定项全部收口（`76ff6124` / `adb6dcd8`）

- **字体释放统一入口**：`font_reclaim::releaseForMemory()`（释放 + arm 恢复配对），BLE/浏览器/
  WeRead/Boot/SD 更新五处改用它；PDF 阅读器是**有意的例外**（MuPDF 打开期间占用内存，
  `onExit()` 自己 `ensureLoaded`）。新增门禁 `test_font_release_arming`（2 项，含允许名单理由）。
- **core 探测三态**：`system_core_font::presence()`（Present/Absent/Unknown）；渲染任务上的
  拒绝不再被当作"不存在"，`loadSupplementFonts` 在这种情况下保留现有脸并等内部栈重试。
- **字体分配不再静默回落内部 DRAM**：`fiFontMalloc/fiFontRealloc` 在**有 PSRAM** 时不再回退
  内部堆（独立 SDK 补丁 `patches/freeink-sdk/font-alloc-psram.patch` + `apply.sh` 幂等接入），
  失败即返回 NULL，由调用方日志/降级 —— 内部 RAM 留给射频与 TLS。
- **等待卡/消息卡零分配**：新增 `lib/GfxRenderer/TextFit.h`（截断/换行都写调用方缓冲），
  `status_card` 不再用 std::string/std::vector；"内存不足"的卡片不会再因分配失败而 abort。
- **WDT/掉电重启可取证**：`HalSystem::isRebootUnexplained()` + `checkPanic()` 覆盖看门狗与欠压，
  readpico 启动时路由到崩溃屏并写 `crash_report.txt`（Plus 端口同样镜像了判定）。
- **失败原因贯穿到界面**：`WifiResult` 增加 `failed/failure(StrId)`，sheet 不再把失败当取消；
  JJWXC 深链失败时显示具体原因（私有组件，需推 `cpyos-jjwxc`）。设置写失败走
  `saveSettingsChecked()`（弹窗「无法写入存储卡」+ STR-10）；PDF 引擎与 OPDS 失败补上原因；
  队列中断行改为「缓存已停止 · 点按重试」（为容纳 EN blob，三条通用错误文案各缩短几字节）。
- 构建：readpico SUCCESS（RAM 98,624 B / Flash 95.8%）；Plus SUCCESS、0 error，6,631,456 B（1% 余量）。
  门禁：fault-codes（含 0xA8/0xA9 与 STR-08..10）、crash-screen、new-trace、activity-push、
  font-release-arming 共 22 项全绿。

**仍只剩两项（都有明确原因）**：
1. **Plus 的蜂窝 `mode()/begin(connect=true)` 在 UI 任务、命令锁内阻塞 30–45 s**：需要一个异步
   拉起 + 轮询的端口改造，而本环境**没有第二台 S31 可验**；盲改把 4G 主数据通路弄坏的风险大于收益，
   按"不可测目标不改"的既定纪律保留，设计（worker 拉起 + `begin(connect=false)` + 轮询）已写入本节。
2. **开机系统字体包失败的 toast**：目前是 `[SDFS]/[SFP]` 日志 + STR-07 + 可自愈重建；
   增加首帧 toast 需要新的 Activity 级通知通道（现有 Toast 是每 Activity 成员），收益低于改动面。

**本轮未做（已记录，不冒充完成）**：

1. Plus 的 compat `WiFi.mode()/begin(connect=true)` 会在 **UI 任务、命令锁内**阻塞 30–45 s（蜂窝拉起
   45 s、begin 两次 15 s）；且其他任务的 `CommandLock` 1.5 s 超时后会继续执行，独占性在最糟时
   反而变弱。正解是把蜂窝拉起留在 worker、`begin(connect=false)` + 轮询；属端口行为改动，需真机。
2. 字体**未配对的释放点**（BLE、浏览器、WeRead、Boot、SD 固件更新）目前靠看门狗 ≤1 s 修复；
   结构性收口是统一 `font_reclaim::release(arm)` 入口（每个释放点要么 arm 要么显式恢复）。
3. core 探测"在 PSRAM 栈上被拒绝"仍被当作"不存在"（会卸载活着的补充脸）；需 Present/Absent/Refused
   三态并在 Refused 时保留现状、转 UI 任务重试。
4. `fiFontMalloc` 在 PSRAM 失败时**静默回落内部 DRAM**（freeink-sdk）；大字体面会把内部 RAM 吃光，
   影响 Wi-Fi/TLS。建议字体分配 PSRAM-only（或分配后断言外部 RAM 并记码）。
5. PDF 打开时 `releaseSdFamilies` 卸掉补充脸且本会话不再挂回（需真机确认；确认后应只释放 reader pack 面）。
6. readpico 的 **WDT/掉电重启**目前只进故障环，不路由到崩溃屏、也不写 `crash_report.txt`。
7. 仍只记日志的非致命失败（按 ux 审计排序）：设置保存失败、系统字体包失败、JJWXC 队列行仍显示
   "服务端错误"、PDF 引擎更新失败无细节、FontExtras/OPDS 只显示通用卡片、`status_card` 在阅读器
   路径上会分配（OOM 时"内存不足"卡片自己会崩）、Toast 在 Activity 退出时丢失。
8. `ActivityResult` 只有 `isCancelled`：Wi-Fi 失败与用户取消不可区分，深链因此静默回首页
   （需改为 `Connected/CancelledByUser/Failed(cause)`）。

**预算与验证**：EN 内嵌 blob 32,765 / 32,767 B（新增 1 键后仍在限内，再增英文文案前必须走
`gen_i18n.py` 量余量）；readpico SUCCESS（RAM 98,6xx / Flash 95.7%）；Plus 重建结果见 §23.1。
`i18n_pack` 宿主套件仍是既有 10 个场景红（spiffs 重排后夹具未更新，与本次无关）。

## 24. 待机/电源四项收口：浅睡不再粘滞、深睡 UI 退场、空闲关机、锁屏按键重入（2026-11-28，dev）

四条都按“唯一属主 + 纯逻辑可测”落地；**未刷机**，设备验收见 §24.4。

### 24.1 锁屏按一次电源 → 解锁又锁屏（根因：延迟判定 + 释放即清）

主循环的 Read Pico 电源状态机在释放后 300 ms 才判定短按（连续性窗口），而锁屏页在释放当帧就
`finish()`；判定时 `!activityManager.isStandbyActivity()` 已成立，于是同一次按压又开了一次待机。
附带两条独立路径：`notePowerWakeFromSleep()` 只覆盖浅睡唤醒且是“释放即清”的 bool，活不到 300 ms；
PMU 松手后 ~110 ms 的幽灵按压也能落进 tap 分支。

修复：
- `src/util/PowerGestureGate.h`（纯函数，wrap-safe）：`kConsumeWindowMs = 1500`、`activeAt()`、`extended()`。
- `MappedInputManager::consumePowerGesture(ms)` / `powerGestureBlocked()` 替代 bool 屏障；**不再有释放即清**。
- `StandbyActivity` 的两条离开路径（普通 `power-release`、浅睡 `PowerButton`）都登记该窗口。
- main 改读 `powerGestureBlocked()`；Plus shell 的 tap 分支同样尊重它。
- 宿主测试 `test/power_gesture/run_power_gesture_gate_test.sh`（含 300 ms 判定点、幽灵按压时长、
  重叠窗口不缩短、32 位回绕边界）。

### 24.2 锁屏十分钟整屏 GC16：按用户决定删除

`StandbyActivity::processFaceTick` 删除 `#if FREEINK_DEVICE_READPICO` 的
`requestNextRefresh(FULL_REFRESH)`，只保留 Xteink 的 `HALF_REFRESH` 分支；十分钟桶信号仍由 face
返回但不消费。若实屏发现数字区发灰，正解是对数字 dirty union 做局部 GC16，**不再整屏**。

### 24.3 浅睡准入：射频“占用”而非“驱动存在”，并允许软停

根因：0.8.0 起 `releaseRadio()` 只断关联（deinit/mode-off 会在 tcpip_thread panic），而待机仍把
`WiFi.getMode()!=NULL` 当占用 ⇒ 一次联网/一次锁屏静默对时/一次后台缓存结束就把本场开机浅睡永久掐掉。

修复：
- `NetworkStartup::radioInUse()`：claim / network hold / 后台任务 / 命令在飞 / `WL_CONNECTED`
  （Plus 另含蜂窝在活）。驱动存在不再算占用。
- `parkRadioForLightSleep()` / `resumeRadioAfterLightSleep()`：`esp_wifi_stop()` + 唤醒 `start()`，
  不 deinit、不改 mode；`releaseRadio()` 的崩溃教训保持不变。
- `StandbyActivity::lightSleepBlockers()` 成为唯一判据（后台任务 / 同步在飞 / 射频占用 / USB /
  硬件），进入与逐 tick 复查共用；阻塞原因变化时打一行 `STBY light sleep blocked by 0x..`。
- 拒绝重试与用户空闲解耦（`kLightSleepRetryMs = 10 s`），缓存结束/拔线后自动恢复浅睡；
  失败日志按失败码去重，避免每分钟写 SD。
- 删除 Plus 的 `pdf_module::isLoaded()` 整场粘滞门；Plus park 在入睡前
  `esp_sleep_pd_config(VDD_SDIO, ON)`（失败即拒绝入睡），唤醒后恢复 AUTO，保证 PSRAM 里的
  引擎/文档在浅睡后仍有效。配置失败码 `PdConfig(15)`。
- Plus shell 的自动待机不再要求 `WiFi.getMode()==NULL`（同根因的第二处）。
- 缓存仍在运行时锁屏显示“缓存中”徽标（现在带下载图标）；缓存结束即解除阻塞。

### 24.4 深睡 UI 退场 + 空闲关机（两台设备）

- readpico 定义 `CROSSPOINT_PORT_NO_DEEP_SLEEP_SCREENS=1`（与 Plus 同一道门）：深睡样式/图片/
  封面裁切/滤镜行不再出现；设置入口里的深睡选图分支编译掉。
- 超时（`sleepTimeoutMinutes`）在无深睡目标的语义改为**进入待机**（原来 readpico 是深睡）。
  `shortPwrBtn=SLEEP` 在同目标映射为待机，不再是死选项（枚举值不变，旧设置立即生效）。
- 新增 `idleShutdownMinutes`（显示 → 休眠与待机；0=从不，15 min 步进至 180 min；
  JSON key `idleShutdownMinutes`；标签 `STR_IDLE_POWER_OFF`，中英各一）。在锁屏/浅睡阶段，
  连续空闲达到该时长即走关机屏并断电；后台任务在跑或插着 USB 时推迟。
- 关机路径唯一实现：`src/util/Shutdown.{h,cpp}`（鸭子 + “已关机” + 全刷）+ `HalPowerManager::powerOff()`
  （Read Pico: `pmuPowerOff()`；Plus: P1.3 脉冲；其他板：返回 false → 重启兜底）。共享
  `PowerOffActivity` 与 Plus 的 `power_off_activity` 都改为调用它，不再各自维护一份。
- 关机屏文字仍是既有的硬编码“已关机”（EN blob 只有 6 B 余量；该屏不只显示英文 UI）。

**占位/预算**：`i18n_pack.dat` 1886 键 / 354,380 B（+1 键；EN blob 32,761 / 32,767，余 6 B）；
设置表 `entryCount` 107→108，`test_settings_api_keys` 8192 组合仍过；新增键会改内容签名，
**发版必须带新的数据分区包**。

### 24.5 构建与验证

- `readpico`（dev，含本改动）`[SUCCESS]`：RAM 94,464 / 327,680（28.8%）、Flash
  5,604,110 / 6,684,672（83.8%）、`firmware.bin` 5,609,376 B，sha256 `1a3c80dd…f5d5`。
  `power_off::shutdownNow` / `NetworkStartup::radioInUse` / `parkRadioForLightSleep` /
  `MappedInputManager::consumePowerGesture` / `HalPowerManager::powerOff` 全部在 ELF；
  `light sleep blocked by` / `idle shutdown after` / `Idle power-off` 与 UTF-8 “自动关机” 均可在镜像中检出。
- Plus（`build_verify2`，`CPYOS_PDF=1 CPYOS_PLUS_JJWXC=1 CPYOS_SHELL_DEMO=1
  CPYOS_ACTIVITY_PROBE=1 CPYOS_UI_PROBE=1`）`Project build complete`：`cpyos_metalio_plus.bin`
  6,632,832 B，sha256 `c0bd4054…7636`；同样四组符号与 `idleShutdownMinutes` / “自动关机” 在镜像内。
  新增 `src/util/Shutdown.cpp` 必须 `idf.py reconfigure` 才会进 GLOB（已执行）。
- 宿主：power_gesture 全过；设置 3 道门禁（api 8192 组合 / row mapping / icons）+ groups 全过；
  `test_settings_translations` 仅剩既有的 `STR_THEME_CPY` 漂移。

### 23.2 0.8.6 发版结果（2026-11-27/28）

- tag `cpyos-0.8.6`；Release 44 资产：readpico 6,009,632 B（`cpyos-0.8.6`/`cpyos`）、
  Plus 6,620,752 B（`0.8.6-e4p`）+ 分区表 + `plus-*`；CloudZao 发布步骤 success；
  `latest.json`/`ota/readpico.json`/`downloads/0.8.6/flash-plus.json` 现网 200。
- 第一次 tag 因"从 dev 整文件复制带入 dev-only API"（powerGestureBlocked / idleShutdownMinutes）
  导致 Plus 作业失败、readpico 半成品 Release → 删 release+tag 重发（`32b90f60`），随后站点修复
  `8525c4e5` 走 branch pages 重新部署。
- readpico 真机（发布镜像 + 六包）：8×`Hash of data verified`、`0.8.6-rp`、i18n 1886 键、
  补充脸 7 UI 角色完整；HEAPINFO largest 31,732；**实机配对归还**日志 1,910 ms。
- 待人工验收项见 AGENTS §77。

## 25. 下一步任务方案（2026-11-28）：缺字提示噪声 / 现场与开发机差异 / e4plus 对齐

三条分析合并为一份可执行清单。逐条 Plus 证据（`path:line`）在
`ports/metalio_plus/docs/plus-feature-matrix.md` 的「Parity gaps vs Read Pico」章节；本文只放
方案、验收与顺序，不重复抄行号。

### 25.0 三条贯穿原则

1. **一个属主**：每条规则只在一个模块里判定，调用点只转发。0.8.0 的教训——只在部分调用点
   生效的规则不是规则。
2. **坏状态不可表示**：能用结构消掉的状态不做自愈（缺字记录、内部 flash 拒绝、回收配对都按这条）。
3. **现场必须能自证**：凡是"用户报了、我们复现不了"的判定，都要能在屏幕上（或一张照片里）
   读出来，而不是等下一次串口日志。

### 25.1 现场与开发机为什么表现不同（口径更正）

**先更正上一轮的说法**：现场设备**没有**长期状态累积——产品上线不到一个月，不存在"多年设置 /
几百本批注"这类解释。差异全部落在一周内可达的状态轴上，而且此前漏掉了一条关键：
**我们观测的时刻与它崩溃的时刻不是同一个时刻**。现场照片是
`up=4s fult=PNC-04 screen=Crash stage=enter`，即崩溃发生在开机几秒内（并且第二死在崩溃屏自己身上），
而我们在 bench 上通常等系统稳定几十秒后才取 `HEAPINFO`——拿稳定态的 57 KB 去解释启动瞬态的
35 KB，本身就是错误对照。

| 轴 | 现场 | 开发机 | 它解释了什么 | 怎么变成可复现 |
|---|---|---|---|---|
| 观测时刻 | 开机约 4 s，建索引/加载字体包/首帧同时进行 | 多为稳定态；CMD 注入时还可能已降到 80 MHz | `mem=35211/24564` 的窄带是**启动瞬态**，不是累积 | 启动阶段计时 + 第 N 秒堆快照；把设置页操作放进启动窗口复跑（G7/R2） |
| 安装路径 | 0.7.0 → 网页整片刷（NVS 被清）→ app-only OTA 到 0.8.4：数据分区是旧包、`.key` 包裹键已换 | 每次六包全刷、同源 | 旧 key 判 ForeignDevice →「重新缓存」静默回首页；语言包签名/键数不符静默回英文 | G5 升级彩排：上一版全刷 → 新版 app-only → 判据 |
| 构建旗标 | 发布镜像：无 `CROSSPOINT_SERIAL_BENCH`、无 ledger `--wrap`、无 `CPYOS_DEV_SLEEP_DEFAULT_NEVER` | bench 镜像带以上全部，常是 dirty 树 | 睡眠默认值、静态 RAM 多约 4 KB、可用诊断命令不同 | G6 旗标差异表；诊断卡打印关键旗标 |
| 供电 | 电池（可能边用边掉电） | USB 充电：浅睡准入被拒、SOC 钉住、无欠压 | 睡眠/重启类现象在 bench 结构性不可见 | 设备验收必须有一次"拔线"轮 |
| 输入方式 | 手指触摸（抬频、事件顺序、长按分类） | `CMD:` 注入不算用户活动 → 3 s 后 80 MHz | 设置页死锁、欠载、ECC 时长一类只在触摸路径出现 | G7 触摸等价回放（持 quiet 电源锁 + 走 mappedInput 链） |
| 射频环境 | 自己的 AP（制式/信道/隔离/热点） | 办公室 AP | "一次被拒 → 整场粘滞"需要一次真实失败才出现 | 手机热点 + 弱信号，脚本化制造一次失败 |
| 账号/会话 | sid 已失效 | 导入的活会话 | 晋江重缓存走不同分支 | 不主动重登（风控）；用失效会话做负路径验收 |
| 卡内容体积 | 一周内可达：整本缓存一本书就是上千章文件，字体扩展约 10 MB，表情包 | 少量测试书 | 开机建索引耗时与瞬态堆形状 | G7 golden 卡夹具（含一本整本缓存） |
| 用户设置 | 一小时就能改出不同分支（密度/字号/快速翻页/翻页效果/SD 字族/夜间/休眠） | 出厂或固定组合 | 字体面、刷新节律、菜单样式不同 | 诊断卡打印这些值；验收跑两套 profile |

结论不是"再等一次现场日志"，而是：把「观测时刻 / 安装路径 / 构建旗标 / 供电 / 输入方式」
做成 bench 可选条件（G5/G6/G7），把「射频 / 会话 / 卡内容 / 用户设置」做成现场自述（G4）。

### 25.2 共通任务（共享代码与流程）

**G1 缺字队列：覆盖纪元 + 采信前复判**（既有任务 #14）

- 根因：`reportMissingCodepoint`（`lib/GfxRenderer/FontCacheManager.cpp:227`）记录的是"记录时刻
  没有任何面覆盖"；而决策发生在 `font_health::tick()` 恢复之后、同一轮主循环里
  （`src/main.cpp:1837` 早于 `src/main.cpp:3829`）。队列里只有裸码位，不带样式也不带纪元。
- 方案：`FontCacheManager` 增加注册表 epoch；缺失项存 `codepoint + style + epoch`；提示前调用
  `retainStillMissingCodepoints()`，**复用记录侧同一条覆盖判定**（同一函数，不允许两份定义）。
  纪元不符或"现在已被覆盖"的直接丢弃；`[FCM] missing glyph` 日志保留（它是诊断面）。
- 验收：宿主三态测试 + 变异（去掉 epoch 比较必须红、去掉覆盖复判必须红）；设备判据：一次联网
  往返后不再弹提示，而真缺字（3,500 档之外的"冥"）仍弹。
- 附带：`fixable` 判定不再靠硬编码字族名（`src/main.cpp:1124` 的 `CPYOSCJKCore/CPYOSCJK`），
  改问已装包的 kind/覆盖，否则 tier 改名会让提示永久静默或永久误弹。

**G2 联网字体回收按"能兑现的池"判定**（既有任务 #13）

- 证据（本机 `device_log/live.log` 中 265 次 readpico 回收）：`internal largest < 32768` 在
  265/265 次触发；释放后仍低于该阈值 264/265；internal free 中位增益 **0 B**（最大 9,240 B）；
  PSRAM 增益 <8 KB 占 156/265。即"用 internal 条件触发、在 PSRAM 兑现"——它连自己的触发条件
  都无法满足。
- 方案：`shouldReleaseRenderMemory()`（`src/NetworkStartup.cpp:52`）摘掉 internal 两项（internal 池
  由 `canAffiliate()`、BLE 停止、Plus 的 I2S 释放负责），只看 PSRAM free + **largest block**
  （真正的大消费者要连续块，现有 `MIN_FREE_PSRAM=256 KB` 抓不到碎片化）。释放与
  `rearmRenderMemoryRestore` 同址不动。
- 验收：同卡同脚本 A/B——`radio bring-up refused` 计数不变、`NET` 行行为不变（因为 internal
  数字逐字节相同），联网后的 `[FCM] missing glyph` 与假提示归零；浏览器 2 MB / carrier inflate
  等真实 PSRAM 需求仍由各自显式 `font_reclaim::releaseForMemory()` 释放。

**G3 一次性预算守恒**：`wasPromptShownThisBoot()` 的每次开机一次额度不得被假阳性花掉。G1 落地
即自动满足，作为 G1 的一条宿主断言写死。

**G4 发布镜像内的只读"诊断卡"**（既有任务 #15，两端口同源实现）

- 一屏、无堆分配、可拍照。字段：版本与 `esp_app_desc`、i18n 本机键数 vs 包键数 + 内容签名、
  字体覆盖档位（UI 子集 / core tier / 补充脸 / emoji 来源）、internal 与 PSRAM 的 free+largest、
  最近一次 Wi-Fi 失败分类（不带 SSID 明文）、sid 是否存在 + readerId、PDF 引擎 abi/layoutKey、
  复位原因 + 开机阶段计时、故障环、**关键构建旗标**。
- 崩溃屏追加两行：覆盖档位、键数比对。
- 验收：一张照片能分清"0.8.4 的方框是没装字体，还是包不同源"。UX 约束：只读页，离开即消失，
  不做常驻徽标（诊断信息收敛到崩溃屏/一屏，符合既有取向）。

**G5 升级彩排进发布门禁**（新）

- 每版两台各一次：上一版全刷（app + 数据包）→ 新版**按用户方式**只更 app → 跑启动判据
  （版本、i18n 键数、覆盖档位、语言是否仍是中文、`[ERR]` 计数）。
- 0.8.3 的包名互覆盖、app1 静默不生效、`.key` 失效、语言包静默回英文，都只有这条路径能捕到。
- 同时把 Python 测试接进发布工作流：现状是发布**不跑任何** Python 测试，而
  `ports/metalio_plus/test/test_flash_metalio_plus.py` 在 HEAD 上就 2/22 红（见 P5）。

**G6 构建旗标对齐**（新，并入 G5 检查表）

- bench 与发布镜像的旗标/默认值差异列成一张表（`SERIAL_BENCH`、`MEMORY_LEDGER --wrap`、
  `CPYOS_DEV_SLEEP_DEFAULT_NEVER`、dirty 树）。任何"bench 上正常"的结论必须注明旗标；
  诊断卡打印它们。

**G7 现场状态夹具 + 触摸等价回放**（新）

- golden 卡目录：含一本整本缓存书、旧 v1 `.key`、已装字体扩展记录、含 emoji 的保存 SSID、
  两套 settings profile；bench 侧 `CMD:HEAPPRESSURE` 把 internal largest 压到约 24 KB；
  `CMD:` 注入时持 quiet 电源锁并走 mappedInput 事件链（让频率与事件顺序不再是隐藏变量）。

**G8 失败原因不得塌成一句话**（跨所有网络消费者）

- 一个属主把 802.11 reason / HTTP / 超时映射成分类，调用点只显示，不各自造文案。readpico 已有
  一半（0.8.6 的 `wifi_attempt::classifyFailure` + `WifiResult.failure`），Plus 侧缺输入（见 P2）。

### 25.3 readpico 专门

- **R1 把"回收-归还"变成每版固定断言**：每次联网往返都必须出现
  `render memory reclaimed for the network was given back: N ms` 且 PSRAM 回落；0.8.6 已实测
  1,910 ms，纳入 soak 判据而不是人工看日志。
- **R2 启动瞬态可复现**（新）：目标是把 PNC-04 的窄带（开机几秒内 largest 落在两次约 18 KB
  分配之间）变成可重复回归。手段：启动阶段计时 + 第 N 秒堆快照 + `CMD:HEAPPRESSURE`；host 侧
  保留"设置页峰值只允许一张表"的门禁（0.8.6 已实现，禁止为别的改动放宽）。
- **R3 既有结构修复纳入回归清单**：一次表、零分配崩溃屏、`pushActivityWith`、内部 flash 守卫——
  每版重跑对应 host 门禁；任何"临时放宽"必须在本文留痕。
- **R4 阅读器**：无新工作；0.8.6 的翻页/字体修复进入常规 soak（30 页 + 拨线轮）。

### 25.4 e4plus 专门

按依赖排序，**P1 是一切的前提**：

- **P1 证据面**（#16）：`crash_report.txt`、`getCrashHistory()`、失败分配大小、coredump
  （当前 `TO_NONE`）、STUCK 取证任务、memory ledger、刷新统计 console。没有它，P4/P6 的验收
  不存在（`exp/refresh_soak.py` 的 38 项断言在 Plus 上一项都跑不了）。
- **P2 射频释放归一 + Wi-Fi 原因**（#17）：四级释放收成一个带 `Level` 的属主入口，蜂窝护栏
  只做一次（`shutdownStation()/powerDownRadio()` 目前会经 compat 停掉调制解调器）；compat 闩住
  `d->reason` 并由共享属主读取，`begin()` 不再把一切失败压成 `WL_CONNECT_FAILED`。
- **P3 数据包更新通道 + 刷包来源门禁**（#18）：app-only 更新必须能察觉"包与本机键数/签名不符"
  并在屏幕上说明需要完整安装；`flash_dev.sh` 与 CI 共用同一个包来源。
- **P4 扫描看门狗同语义**（#19）：记录 `PNL-*` 后降级整页，而不是静默 `esp_restart()`；
  共享 arm/disarm 要么接真实现，要么删掉（空壳会让读者误以为有保护）。
- **P5 刷写偏移断言随清单推导**（#20）：当前 HEAD 2/22 红且不进 CI；断言改为从 manifest/分区表
  推导，并入 Plus 发布前置门禁。
- **P6 体验差异的实测与取舍**（#21）：async 推屏/合成底图/页缓存、16 级区域提交、autohint、
  扫描排序。全部以 P1 的统计与照片门禁为前提；autohint 是照片决策，不翻旗标了事。
- **P7 命名与陈旧说明**（#22）：`power.log` vs `wake.log`、`shell_demo.cpp:4044` 死注释、
  `WiFiClientSecure.h` placeholder 注释、`CROSSPOINT_VERSION` 硬编码、Plus 船运的 dead web 包。

### 25.5 UX 契约（验收逐条对照）

1. 提示只在"真的缺字且可修"时出现；每次开机最多一次，同一原因不重复（G1/G3）。
2. 提示必须说明缺什么（哪个字、哪个界面）与装哪个包能修，禁止"通用故障"式空话（G4/G8）。
3. 等待超过 2 s 的操作一律有真实进度或阶段文字，并且可取消（既有规范）。
4. Wi-Fi 失败给出具体原因 + 重试；不把三种不同失败说成同一句（P2）。
5. 升级后语言包/字体档位不匹配时，必须在屏幕上明说"需要完整安装/重装数据包"，禁止静默回英文（P3）。
6. 诊断信息只出现在崩溃屏与 G4 的只读页，不做常驻徽标。

### 25.6 顺序与出口判据

| 阶段 | 内容 | 出口判据 |
|---|---|---|
| 0 前提 | G4、G6、G7、P1 | 一张照片可读出机型/版本/包/覆盖/堆/失败原因；Plus 有与 readpico 等价的断言面 |
| 1 静默错误 | G1、G2、G8、R2、P2、P3、P5 | host 门禁全绿 + 两次升级彩排（两机型各一次）+ 一次拔线轮 |
| 2 体验对齐 | R1、R4、P4、P6 | soak 断言 + 照片对照（autohint / 灰阶 / 翻页） |
| 3 收尾 | P7、G5 固化 | 发布工作流自带 Python 门禁与升级彩排 |

### 25.6b 进度（2026-11-28，代码与门禁层；设备列仍空）

| 项 | 状态 | 证据 |
|---|---|---|
| G1 缺字队列纪元 + 采信复判 | 已实现 | 队列项带 `{cp, style, epoch}`；记录与采信共用 `anyRegisteredFaceCovers()`；`insertFont/removeFont` 仅在注册表真变时通知。`test/font_missing` 35 项 + 3 变异红；Plus 端口那份提示改成同一规则（不再"装了任意字族就算有"） |
| G2 回收按池拆分 | 已实现 | 新纯头 `lib/Memory/NetworkReclaim.h`；判据只看 PSRAM free + largest（1 MiB，按 PDF 预留/浏览器缓冲的真实连续请求定），internal 仅上报。`test/network_reclaim` 26 项 + 3 变异红 |
| G3 一次性预算守恒 | 已满足 | G1 落地后假阳性不再入队，额度只给真缺字 |
| G4 只读诊断页 | 已实现 | 设置→系统「状态」；24×48 定长缓冲、render 零分配；含版本/关键旗标/i18n 键数+签名/覆盖档位/堆/网络分类/PDF 配对/复位原因/故障环；30 s 无操作自动返回；已入设置搜索。三道设置门禁全绿，EN blob 前后均 32,761 B |
| G5/G6/G7 升级彩排与夹具 | 部分 | Python 门禁已进两个发布工作流（42 项）；彩排脚本/golden 卡/HEAPPRESSURE 未做（需要设备轮） |
| G8 失败原因归一 | readpico 已具备，Plus 已补输入 | 见 P2 |
| R1/R4 | 待设备 | — |
| R2 启动瞬态复现 | 未做 | 依赖 bench 命令；`HEAPPRESSURE` 与第 N 秒快照待实现 |
| P1 Plus 证据面 | 已实现（仅编译验证） | 共享环 + `abnormalBootStreak`、开机写 `/crash_report.txt`、失败分配大小/异常类型进崩溃屏、STUCK 取证、`PNC-08`、coredump 落盘、`power.log`+`wake.log` 双写 |
| P2 释放归一 + reason 闩锁 | 已实现 | `runTeardown/teardownRadio` 属主；`test_radio_teardown_owner` 7 项（含自变异）；`wifi_attempt` 43 项，IDF reason 常量对 6.1 头文件实校 |
| P3 数据包通道 | 已实现（仅编译验证） | 清单 `plus-packs.txt` 由 `generate_pack_manifest.py --manifest … --asset-prefix plus-` 生成并进 Plus 发布；URL 按 `cpyos-plus-<base>` 版本钉死（`-e4p`/`-plus` 由 `releaseTagBase()` 归一）；写入规则收进 `src/network/PartitionPackPlan.h`，readpico 的 `OtaUpdater` 与 Plus 共用（`test/partition_pack_plan` 111 项 + 4 变异，含三套真实布局）；Plus 侧下载/校验/写分区/回读哈希 + `/.crosspoint/packs_installed.txt` 记录跳过已同步包，UI 在更新页显示语言包/核心档差并原地修复后重启；`test_plus_packs_manifest` 12 项（1 项因构建产物属别的树而诚实跳过） |
| P4 看门狗同语义 | 已实现（仅编译验证） | 记 `PNC-08` 后重启；共享 arm/disarm 转发到端口实现 |
| P5 刷写断言随推导 | 已实现 | Plus 刷写测试 23/23、布局 7/7（改为从属主头/`CORE_TIER_POLICY` 推导，策略变异必红）、包暂存 5/5 |
| P6 体验对齐 | 待设备 | 依赖 P1 的测量面 |
| P7 命名与陈旧说明 | 已做一半 | `power.log`+`wake.log` 双写、`WiFiClientSecure.h` 注释已改；`shell_demo` 死注释、版本 stamp、dead web 包待做 |

构建：`readpico_pdf_jjwxc` **SUCCESS**（首次干净缓存 + 最终增量复验两次），RAM
**98,672 B (30.1%)**、Flash **6,032,839 / 6,291,456 (95.9%，余 ≈258 KB)**；新符号与特征串均在
ELF 中（DiagnosticsActivity、consumeStillMissing、shouldReleaseRenderMemory、TeardownLevel、
classifyIdfReason、abnormalBootStreak、LoopStuck）；按大小排序的静态符号前十里**没有**
本次新增的大块数组（仍是既有字体/i18n/GBK 表），RAM 增量分散在多个小静态量上。
任务表分支在 readpico 上被保留（`uxTaskGetSystemState` 引用 1 处，降级文案字符串 0 次），
Plus 的两个分支各被一次真实链接验证过（facility 开/关各一轮）。
Plus 与本轮其余目标的链接验证留到设备轮；C3/nosource 因共享树下切 env 会删掉别人的
`.pio/build`，按既有纪律改用逐 TU 编译核查（待办 #3）。

已知的**既有红**（不是本轮引入，不要拿它当回归）：`scripts/tests/test_cpyos_release_packs.py`
在 import 期就报 `data_manifest has no attribute PACK_ASSETS` —— `scripts/build_cpyos_release.py`
与 `scripts/data_manifest.py` 的接口漂移（AGENTS §75 已记），两文件本轮均未改动
（`git status` 为空）。Plus 侧的刷写/清单类 Python 门禁已改由新增的三套套件覆盖。

### 25.6c Plus 构建与槽位（2026-11-28 实测）

- `idf.py --preview -B build_verify_plan reconfigure build`（`CPYOS_PDF=1 CPYOS_PLUS_JJWXC=1
  CPYOS_SHELL_DEMO=1 CPYOS_ACTIVITY_PROBE=1 CPYOS_UI_PROBE=1`）**Project build complete**；
  镜像 **6,668,160 B / 槽 6,684,672 B（余 16,512 B，0%）**。
- 链接期抓到一个真实缺口：共享 `ActivityManager::debugDumpTaskStates()` 无条件调用
  `uxTaskGetSystemState()`，而 Plus 的 sdkconfig 没开 `CONFIG_FREERTOS_USE_TRACE_FACILITY`
  —— 这次 STUCK 取证第一次引用该函数才暴露。**两处都改了**：共享函数在宏关闭时改为
  只打印锁持有者并说明"任务表不可用"（共享代码不得假设只有部分目标才有的配置），
  Plus 的 `sdkconfig`/`sdkconfig.shell`/`sdkconfig.defaults` 都开启该配置。
- **实测成本**：开启与关闭同一棵树差 **976 B**（6,668,160 vs 6,666,184），所以保留——
  去掉既救不回容量，又会让冻结取证丢掉任务表。
- STUCK 任务栈 3,072 → **4,096**（`debugDumpTaskStates` 内含 24×`TaskStatus_t` ≈1 KB 与
  printf）；栈是运行期堆分配，不占 Flash。
- ★ **Plus 槽位已到 99.75%**：任何后续 Plus 功能都必须先解决容量。本轮不擅自处理，
  三个选项留给你定：(a) 把 `src/components/themes/cpy/cpy_sleep_scene.h` 的
  `kSleepSceneBits`（0x19880 ≈ **104 KB**）移出 app（数据分区或按需生成），代价是睡眠画
  面渲染路径要改、分区布局要动；(b) 接受现状并把 Plus 新功能冻结到扩容之后；
  (c) 另找 app 内可回收项（本轮没有发现比它更大的单一静态块）。

### 25.6f XIP 引擎窗口：从"打开才知道"变成构建期失败（2026-11-28 真机）

**现场**：app-only 刷写后打开 PDF 报"内存错误"，Back 要等十几秒。根因不是内存：引擎在编译期常量
`kPdfModuleCodeVaddr` 链接，而 `esp_mmu_map` 给的是**本 app 镜像的首个空闲 IROM 窗口**；app 长大
跨过 64 KiB 边界，窗口移动（0x42DA0000 → 0x42DB0000），映射被自己拒绝。旧代码把这种"布局漂移"
归成 `MapFailed`，于是显示成内存错误。

**试过并否掉的两条**（都留在代码注释里，别再走）：
1. **裸 `mmu_hal_map_region` 固定地址映射**：日志显示 entries 写入、entry 被调用，随后**设备复位**
   （下一次开机是全新的）。它绕过了 `esp_mmu_map` 内部在写 MMU 前后停 cache 的步骤。
2. **`esp_mmu_map_reserve_block_with_caps` 把分配器推到保留窗口**：调用成功但 `esp_mmu_map` 仍
   返回 0x42DB0000（旧 MMU 库的簿记不按此推进）。

**现在的做法（构建期把耦合变成显式失败）**：
- `scripts/check_pdf_engine_window.py` 从链接符号 `_instruction_reserved_*` / `_rodata_reserved_*`
  按 IDF 的 64 KiB 对齐规则复算窗口，并加上 PSRAM 静态项（本板 8 MiB）：
  `0x42000000 + align(0x3C786C→0x3C0000) + align(0x1E594C→0x1F0000) + 8 MiB = 0x42DB0000`
  —— **与设备实测逐字节相同**。窗口一变，脚本以非零退出并打印新地址、常量名、`layoutKey` 需重算
  与 `build_pdf_module.py` 命令。宿主测试 `scripts/tests/test_pdf_engine_window.py` 6 项（含设备
  样本复算与 +1 页变异）。
- 拒绝语义改为 `Incompatible`：窗口不一致 = 引擎与本 app 布局不匹配 → 阅读器给"引擎需要更新"，
  并在 `esp_mmu_unmap()` 之后返回（不再把簿记留在原地）。
- **打开不再自动联网更新**：原先 `handleLoadFailure` 直接推 `PdfEngineUpdateActivity`，无可用网络时
  打开一本书要卡 20 s，Back 看起来是死的。现在只出卡片（文案已含"点按重试"），点按才更新。
- 设备证据：`code mapped at 0x42db0000 (1245184 bytes)` → `opened: pages=1`（约 250 ms）；
  状态页自截 `artifacts/diag_final_20261128.png` 显示 `pdf abi=4 lay=6832634F`、`pdf live=0 abi=4`。

**退出延迟：先纠正一次误判，再给出实测（2026-11-28 真机，本树镜像）**。上一版把
`back returned after 15.14s` 读成"退出要 15 s"，这个读数**不成立**：备份驱动用 `CMD:BACK`，而
`PdfReaderActivity::debugBack()` 只在"越过最后一页"时才有动作，一页文档停在第 1 页时是空操作
——15.14 s 恰是驱动的 15 s 等待上限，即 Back 根本没离开阅读器（另一次 12.22 s 是固定地址映射把
设备复位后的重新开机，`InxRecent` 是开机产生的）。

`fault TSK-08x8`（LoopStuck）也不是退出路径造成的，而是取证环自己的两个噪声源：
1. **串口命令在本任务内联执行**：一次 104 KB 截屏按构造就要 ~10 s，八次截图就是八个计数；
2. **检测器在 UI 主循环第一次心跳之前就开始计时**：`lastSeen/lastDump` 从 0 起算，刷写后的慢启动
   （字体载体释放、库索引）一旦超过 10 s，就在 ~13 s 处记一次"卡死"——真机 `FAULTS` 里
   `TSK-08 x11 last 13s` 正是这个形状（13 s 是那次开机的时间戳，不是本机这一次）。

本轮改动（都为了让取证环只描述真实 wedged UI）：
- `main.cpp`：`SCREENSHOT` 改为**持渲染锁只做 memcpy**（PSRAM 快照块），出锁后再流式发送；
  渲染任务不再被一次控制台传输挡住近 10 s（分配失败时退回旧的锁内发送）。
- `main.cpp`：命令处理期间 `s_serialCommandDepth>0`，检测器在这段时间**重置判据而不记码**。
- `main.cpp`：检测器改成"**先看见心跳动过一次**才开始 10 s 计时"（`sawBeat`）；开机前段的停顿
  交给启动路径与任务看门狗，不再污染 `TSK-08`。
- `PdfReaderActivity::debugBack()` 对普通阅读页执行与短按 Back 相同的去向
  （`SETTINGS.backShortToFileBrowser` 决定文件浏览器或主页），不再静默返回。
- `PdfReaderActivity::onExit()` 每阶段计时；`renderPage()` 增加仅在串口打开时（`debugInitialPage>=0`）
  输出的 `render phase <name> at <ms>`。

**实测（README 里的单会话驱动 `exp/rp_pdf_diag.py`，先等 `render phase done` 再 HOME）**：
- **退出（阅读页空闲时）**：`bookkeeping 1ms → probe 1 → worker 1 → document 4 → reflow 4 →
  engine 4 → hyphenation 4 → external-fonts 5 → emoji 266 → sd-fonts 743 → base-exit 826 ms`；
  `HOME → Entering activity: InxRecent` **1.04 s**。即 `pdf.reset()` 只有 3 ms，
  **不需要把文档析构交给分离任务**；0.74 s 是离开 PDF 后必须的重建（emoji 0.9 MB + SD 字族），
  它们依赖文档先释放 PSRAM，顺序不能颠倒。
- **首屏（`test.pdf`，1 页）**：`reflow 0 → has-text 30 → wait-card 603 → raster 3365 →
  bmp-open 3377 → present-16 6126 ms`。拆开是 **worker 光栅 2.76 s + 16 级呈现 2.75 s +
  等待卡推送 0.57 s**。先前看到的"HOME 6.99 s 才回首页"就是 HOME 发在第一页仍在渲染时，
  loopTask 在 `RenderLock` 上等这一帧——不是退出成本。
  这是**下一个可量化的体验项**（首屏 6.1 s），候选：光栅/呈现各自的成本是否随页面复杂度增长、
  等待卡是否值得在快页上省掉一次推送；在拿到多页样本前不改。
- **取证环稳定性**：刷入带上述修复的镜像后，`FAULTS` 在开机、静置 25 s、104 KB 截屏前后**都是
  `TSK-08x11 STK-04x2 PNL-03x1` 不变**（计数来自修复前的开机，RTC_NOINIT 保留），
  证明截屏与开机窗口都不再记账。`PNL-03 x1 last 1s` 与 `STK-04 x2 last 136s` 是历史记录
  （IO 扩展器上电探测、PSRAM 栈读内部 flash 被守卫拒绝），保留即为现场证据。

### 25.6d 设备轮清单（代码轮之后）

**readpico 已完成的第一轮（2026-11-28 12:1x，本树镜像）**：按 XIP 表只写 app0 `0x10000` +
app1 `0x610000`，两次 `Hash of data verified.`；横幅 `0.8.2-rp`（dev 基版本，非旧镜像）、
i18n 1886 键 / 354,380 B @+0xE6000、补充脸 7 个 UI 角色、`[BOOT] boot` 有阶段计时、
开机块 **0 个 `[ERR]`**；`exp/refresh_soak.py --no-photo` **36 checks, 0 failures**。
仍待人工看/点：①设置→系统→「状态」页拍照（新页只有编译证据）；②PDF 打开/退出已用单会话驱动
验收（见 §25.6f：首屏 6.1 s、退出 0.83 s），剩下的只是观感；
③任一联网往返后确认不再弹扩展字体、串口有 `render memory ... given back`；④拔线一轮浅睡。

readpico（已在机）：
1. 设置 → 系统 →「状态」拍照：i18n 键数 1886、覆盖档位、internal/PSRAM、复位原因、故障环。
2. 任一联网功能走一遍 → 回首页 → 串口应出现 `render memory ... given back`，且**不再**弹
   扩展字体；状态页无新方框。
3. 开一本书翻 10 页；`exp/refresh_soak.py` 期望 36/36。
4. 拔线一轮：浅睡/待机（本轮未改睡眠，作为回归）。

e4plus（需换机）：
1. 刷 `build_verify_plan/cpyos_metalio_plus.bin` 到 app0+app1（chip 先确认 esp32s31；
   串口 230400），数据分区按 `data_manifest_plus.txt` 同步。
2. 开机：状态页拍照（`flags` 行应含 `plus`）；`/.crosspoint/crash_report.txt` 首启不应存在。
3. Wi-Fi：错密码/AP 不在范围各一次，确认屏幕上给出不同原因；正常网络能连。
4. 更新页：数据包卡片显示语言包/核心档与镜像的差异；用本地 HTTPS 清单跑一次"检查+修复"
   → 重启后语言与核心生效（清单需按 `cpyos-plus-<base>` 版本钉死）。
5. 崩溃面：一次真实 abort → 崩溃屏 `new=<bytes>B`、`crash#N`；重启后 `/crash_report.txt` 出现，
   `crash#N` 带到下一次崩溃屏。
6. `wake.log` 与 `power.log` 同时增长。
7. 仍未验证：看门狗重启路径（无法主动制造）、coredump 解码、4G 护栏、autohint/异步推屏。

### 25.6e 明确不做的

- 不在没有设备时改 Plus 的观感参数（autohint、异步推屏）——沿用"不可测目标不改"的纪律。
- 不整体删掉 `prepare()` 的回收（浏览器 2 MB、carrier inflate 真的需要它），只拆判据。
- 不再拟合阈值（历史教训：7 KB / 17 KB 的阈值拟合）；判据一律用"这个池是否被兑现"。
- 不为缺字提示增加常驻入口或徽标。
- 新增任何英文可见文案前先量 EN blob 余量（当前 1,886 键、约 6 B）；G4/G8 的字段优先复用
  既有键或走非翻译的技术标记。

## 26. 阅读器排版工作集迁出内部 RAM：无内容阈值、无降级（2026-11-28，已并入 dev：74ae6d51）

**问题**：阅读器的行排版工作集（词句柄 8 B/词、样式/边界/焦点数组 ~5 B/词、行宽 2 B/词、
DP 工作区 8 B/词、词文本 ~3 B/UTF-8 字节）按段落增长，而它一直落在内部堆。`ChapterHtmlSlimParser`
的 750/320 词 soft flush 就是为了给内部堆封顶，代价是**每个窗口边界处的断行搜索被截断**
（最后一个已输出的行看不到后面的词）。这不是可以继续加阈值解决的问题，也不是"再省一点"的
问题：内部堆只有 ~270 KB，Wi-Fi 关联一次就要 ~39 KB，实测稳态只剩 38.8 KB。

**机制（不是封顶）**：`lib/Memory/LayoutMemory.h`（header-only）把池策略收在一处：
PSRAM 优先 → 内部兜底 → 两者都拒才返回 nullptr；`ParsedText` 的段落级容器与 `WordStore`
的 2 KB 词块、DP 工作区、`Section` 的构建期页 LUT 全部走它。PSRAM 池存在时 soft flush 被禁用；判定是**运行期**的
（`heap_caps_get_total_size(MALLOC_CAP_SPIRAM)`），不是 `BOARD_HAS_PSRAM`——e4plus 端口按组件
定义该宏，编译期判断会让行为取决于哪个组件编了调用方。另加一道**资源型**保险：parser 构造时
按空闲池的 1/4（32 B/词）快照预算，块超过预算才回退有界窗口，正常书永不触发；无 PSRAM 的
C3 保持原窗口，行为逐字节不变。`.pxc` 槽改为 PSRAM 优先，不再在内部有余量时抢占内部堆。
`SECTION_FILE_VERSION` 98/99：长段落的分页可能变化，旧分页缓存一次性重建。

**验证（宿主，先于实机）**：`test/layout_memory/run_layout_memory_test.sh`
- 短章：bounded / unbounded / mutant 三者摘要**逐字节相同**（普通内容零变化）；
- 5000 词单段：bounded 与 unbounded 摘要不同（阈值确实生效），且 mutant（在 unbounded 构建里
  用 sed 把窗口改回 750）**精确复现 bounded 结果**；
- 工作集峰值：bounded/mutant 41.5 KB，unbounded/runtime **231.4 KB**，全部经注入的 layout 后端计入——
  证明整段工作集在排版池里，而不是被砍掉了；
- **runtime 构建（无宏，caps 桩报 PSRAM）与 unbounded 摘要/峰值逐字节相同**——即 e4plus 的
  运行期判定路径；**guard 构建（同一路径但桩只报 64 KB 池）精确复现 bounded**——资源保险生效；
- 拒绝分配：`WordStore::append` 返回 false（可读失败），不 abort；同一输入两次结果一致。
- 受影响的既有套件全绿：`layout_m2/m3/m4/m5b/m6`、`hyphenated_line_breaks`（顺带修掉一条
  因 M6 插入 drop-cap 后**指向错函数**而永远存活的变异）、`parser_whitespace`。

**边界**：本分支未做"阅读中预取"；Plus/C3 未在本会话链接（Plus 的完整 shell 构建需 IDF
会话，C3 切 env 会删别的构建目录）。Plus 与 readpico 的差异只有池是否存在，而
`BOARD_HAS_PSRAM` 在两者都定义；C3 走 bounded 路径且宿主 bounded 构建即其行为。

## 27. readpico Wi-Fi 连接判据重做：面板不再拿"缓存状态 + 一个短截止"当事实（2026-12-03，dev）

**问题**：0.8.8 现场仍能复现「连接失败 / `<SSID>` / 错误:通用故障」——复现动作就是找书页
点「晋江书架」；设备**实际已接入**，页面停在失败页不动。e4plus 同版本没有此问题。
本节把根因判到代码，并把 §22.3/§22.5/§22.8 那条"分类已覆盖所有失败点"的结论纠正掉。

**根因（三条耦合，全部由代码判定，不需要上机确认是哪一条）**

1. **判据模型错**：面板只认 `WiFi.status()`，而 Arduino core 只在 **DHCP 拿到地址**时才写
   `WL_CONNECTED`（`libraries/WiFi/src/STA.cpp:183`），关联成功那一刻写的是
   `WL_IDLE_STATUS`（`:128`）；失败侧旧判据只认 `WL_CONNECT_FAILED`/`WL_NO_SSID_AVAIL`，
   core 又只在 reason 202/201 才写它们（`:147-155`）。reason 15（含错密码的 4 路握手超时）
   → `WL_DISCONNECTED`，reason 200/204 → **`WL_CONNECTION_LOST`(=5)，该值既不在
   `isFailureStatus()` 也不在面板判据里**。于是"成功"和"失败"两个信号在最常见情形下**同时
   不存在**，唯一还在做决定的是墙上时钟——旧值 `AUTO_CONNECTION_TIMEOUT_MS = 7000`，而从
   `setMode` 起算的路径含全信道扫描 + 认证 + 关联 + 握手 + DHCP（`attemptConnection` 显式
   要求 `WIFI_ALL_CHANNEL_SCAN`）。7 s 不是这条链的预算。
2. **失败漏斗必然二次失败**：到点后旧代码 `dropAssociation()` 再兜圈进 `startWifiScan()`
   （因为本会话 `networks` 是空的，"下一个已存网络"只从扫描结果里挑）；而扫描需要驱动安静，
   此时驱动正被 core 自己的重连链占着（`STA.cpp:159-170`：reason 落在可重连集合就
   `disconnect(); connect();`，应用既看不见也停不掉）。扫描被拒 → `showNetworkError()`。
3. **失败页既不可判读也不能自愈**：`showNetworkError()` 是唯一不写 `connectionError` /
   `lastFailure_` / `hadFailure_` 的失败点，于是渲染取构造默认串「错误:通用故障」
   （`failureText()` 永远不会返回该串，所以它**只可能**来自这里），而 `onComplete()` 的
   `isCancelled = !connected && !hadFailure_` 把射频拒绝上报成"用户按了返回"，调用方
   `JjwxcActivity` 因此只弹「Wi-Fi 未连接」且不打那条 `Wi-Fi failed before the job`。
   进入 NETWORK_ERROR 后 `checkConnectionStatus()` 首行即返回，**没有任何代码再看链路**——
   链路随后起来也看不见，这就是"已接入但停在失败页"。

**放大项（同轮收口）**：`JjwxcActivity::onExit()` 的 `wifiSessionActive_` 在面板**仅被构造**
时就置位，于是取消/失败也会 `shutdownStation()`（disconnect + mode-off + `esp_wifi_deinit`），
第二次点击变成冷 `esp_wifi_init`（实测 ~42.8 KB 内部 RAM）而第一次不是；`withNetwork()` 全程
不 claim，从"决定要网络"到面板 `onEnter` 之间后台缓存队列可自起 join；`canAffiliate()` 只有一个
建在 free 上的 12 KiB 门，**驱动已常驻时也照旧拒绝**（注释自己记着"曾拒掉一次射频已经连上的
下载"）；`WifiPowerSaveGuard` 从 `jjwxcJob`/`jjwxcCache` 任务裸调 `esp_wifi_get_ps`/`set_ps`/
`start` 绕开 `CommandLock`；`OtaUpdater` 失败路径写回 `WIFI_PS_MIN_MODEM`，重新武装
`phy_track_pll_init` 那条 abort。

**为什么只有 readpico（e4plus 结构上不会）**：`ports/metalio_plus/components/cpyos_ui/compat/`
`WiFi.cpp:267-272` 的 `status()` 现问 `esp_wifi_sta_get_ap_info()`（永不残留失败态）、
`:275-330` 的 `begin()` **阻塞到拿到地址**并按真实 reason 返回、`:381` 的 `setAutoReconnect()`
是空实现（没有背地里重连）、`WiFi.h:84` 的 `setScanMethod()` 是空函数；且 Plus shell 从不调
`booksource::start/poll`，`jjwxcCache` 任务不存在。compat 注释里甚至写着同一个症状（首连失败一次、
第二次成功，否则"调用方会一直卡在 Wi-Fi 面板直到基于扫描的兜底，约 40 秒后"）——**只在 Plus
侧绕开过，readpico 侧从没消掉**。

**机制（一条规则一个属主，不是逐点补丁）**

- 链路阶段收敛成纯函数 `wifi_attempt::phaseFrom(status, driverReportsLink, rejectionIsLive)`
  → `Ready / Associated / Joining / Rejected / DriverDown`，`isFailureStatus()` 补上
  `WL_CONNECTION_LOST`，`classifyFailure()` 认 reason 200/204。属主 `NetworkStartup` 提供
  `stationAssociated()`、`stationPhase(attemptStart)`、`stationDriverResident()`。
  ★ 探针刻意选 `esp_wifi_get_channel`（契约里明写 `ESP_ERR_WIFI_NOT_INIT`）而不是
  `esp_wifi_get_mode`：compat 层 `#define wifi_mode_t idf_wifi_mode_t`，拼那个类型在 S31 上
  **编不过**——与 §22 记录的 `wl_status_t` 陷阱同形，本轮由 Plus 侧逐 TU 校验当场抓到。
- 预算改两档：`kAssociateBudgetMs = 15000` + `kAddressBudgetMs = 10000`（已关联只等地址时
  切换档位并打一行 `associated, waiting for an address`），轮转总封顶
  `kAutoConnectTotalBudgetMs = 45000`；晋江后台队列同一形状（`kWifiConnectTimeoutMs` 15→25 s，
  按 `stationPhase` 判定并在超时时带 `lastFailureDetail()`）。
- **截止不再拆链路**：`dropAssociation()` 从截止路径移除；`startWifiScan()` 只在
  `!stationAssociated()` 时断开，并先 `suspendCoreReconnect()`（`onExit` 配对归还），扫描
  请求改为"等静默 + 三次有界重试"；候选列表改由凭据库给出（`tryNextSavedCredential()`：
  先扫描可见的已存网络按信号序，再卡片上其余凭据），**扫描不再是失败的兜底**。
- 所有失败点统一走 `recordFailure(kind, cause)`；`showNetworkError()` 也记录，故
  `hadFailure_` 为真、`WifiResult::failed` 为真、调用方说出原因；扫描 / NETWORK_ERROR /
  CONNECTION_FAILED / legacy 非面板布局都不再固定显示「错误:通用故障」；失败页新增
  `"<cause> / wifi=4 reason=15 events=3"`（`lastFailureDetail()` 已存在，之前没上屏）。
- `SCANNING` 加 `kScanBudgetMs = 20000`（旧代码"驱动没回来"就是永久卡在「扫描中」）；
  `noticeLinkIfUp()` 让面板在等待/失败帧仍会认链路（§22.9 的口径：结构上避免为主，
  看门狗为最后防线）。
- 所有权收口在**属主**：站点 claim 移到 `WifiSelectionActivity` 构造函数（RAII
  `std::optional<StationClaim>`），20 个调用点一次覆盖，而不是给报出的那两条路径各加一个标志；
  `wifiSessionActive_` 改为"面板真的连上了"才置位。
- 门禁：新增 `scripts/tests/test_radio_command_owner.py`（src/lib 内 `esp_wifi_*` 命令只准出现在
  `NetworkStartup.cpp`，查询额外允许 `main.cpp` 的 `CMD:WIFIPS`；带夹具 + **注入违例的实证** +
  命中数下限，防"正则失配即绿灯"），并挂进 `cpyos-release.yml` 的发布门。`WifiPowerSaveGuard`
  改为纯 `NetworkStartup::requestNoModemSleep()` + `hold()`，去掉写回 MIN_MODEM。
- ★ 同轮修好**两道早已静默失效的门禁**（都是"改了实现、没改桩"，此后一直无人看管）：
  1. `scripts/tests/test_wifi_startup_failure.py` 抽取 `void WifiSelectionActivity::showNetworkError()`，
     而该签名自 0.8.x 起带 `cause` 参数 → `method()` 直接 `substring not found` 抛错。现改成钉住
     当前签名，并把新不变量写成断言：把"未条件判断就 dropAssociation"改回旧写法，立刻红在
     `NetworkStartup::disconnects == 0`（已实测）。
  2. `scripts/tests/test_download_memory_lifecycle.py` 的桩里**根本没有 `NetworkStartup`**，而
     `OtaUpdateActivity::onExit()` / `FontDownloadActivity::onExit()` 自 `ac1e2e64`（"one
     radio-teardown owner"）起改调属主，于是该套件在 HEAD 上连编译都过不去（`use of undeclared
     identifier`，报的是 error 不是 failure）。补属主桩并把断言从 `WiFi.disconnects == wifi`
     重钉成 **`NetworkStartup::drops == wifi` 且 `WiFi.disconnects == 0`**——即"teardown 只能走属主、
     界面不许自己断开"这条决定第一次真正被执行；删掉 `dropAssociation()` 调用即红（已实测）。
   ★ 制度结论：抽取式宿主桩**不会**因为源文件改名/改调用而失败，只会因为签名漂移而抛异常——
   两道门都是这么哑掉的。新增门禁时要同时回答"它能不能失败"，并给桩留路径覆写钩子
   （`CPYOS_WIFI_SHEET` / `CPYOS_FONT_DOWNLOAD_ACTIVITY`）以便随时做变异实证。

**验证（宿主先于真机）**

- `bash test/wifi_attempt/run_wifi_attempt_test.sh`：**64 条断言 + 12 条变异全部被抓**，
  `wl_status_t` 8 个值与 IDF reason 10 个值都对着已安装头文件钉死（含新增 0/5/254/255）。
- `python3 -m unittest scripts.tests.test_radio_command_owner`：10 tests OK；注入
  `esp_wifi_stop()` 到 `src/activities/Sneaky.cpp` 即红。
- `python3 -m unittest test_wifi_startup_failure`（`scripts/tests` 内运行）：2 tests OK，
  且对旧行为红（见上）。
- `python3 -m unittest scripts.tests.test_download_memory_lifecycle`：2 tests OK（此前在 HEAD
  上就编不过），删掉属主调用即红。
- 同批跑过且绿：`test_internal_flash_guard`、`test_activity_push_alloc`、
  `test_font_release_arming`、`test_radio_teardown_owner`、`test_render_path_no_flash`、
  外层 `scripts.tests.test_doc_budget`（20 tests）、public 树的
  `test_serial_open_discipline`（7 tests，覆盖新写的 `exp/drive_wifi_reconnect.py`）。
- readpico `pio run -e readpico_pdf_jjwxc` [SUCCESS]：RAM 101,880 B（31.1%）、
  Flash 5,996,895 / 6,291,456（95.3%，余 289,296 B；bin 6,002,160 B）。对比 §25 记录的
  99,584 B / 6,011,683 B：RAM +2.3 KB（新增原子量与 optional 成员），**Flash −14.8 KB**。
- 跨目标：Plus 完整 shell **实际链接通过**——
  `CPYOS_SHELL_DEMO=1 CPYOS_ACTIVITY_PROBE=1 CPYOS_UI_PROBE=1 idf.py --preview -B build_shell
  reconfigure build` → `Project build complete`，`cpyos_metalio_plus.bin` 6,281,872 B / 槽
  `0x660000` → **余 402,800 B（6.0%）**，比本轮之前同一目录里的镜像（6,379,888 B）**小 98,016 B**。
  逐 TU 校验（`scripts/check_compilation.py --db ports/metalio_plus/build_shell/compile_commands.json`）
  对 7 个改动 TU 也全 OK。★ 注意 `build_shell/` 是共享构建目录：本轮把它从另一会话 12-03 01:21
  的镜像重建成含本改动的版本（谁要刷那台请先重编或另用 `-B` 目录）。
- 两个出货口径的镜像都用 `strings` 验到本轮独有串（`radio bring-up allowed on a resident
  driver`、`attempt ended: cause=`）——不用横幅判归属：dev 树 `platformio.ini` 的
  `version = 0.8.8`，启动横幅与发布版同为 `0.8.8-rp`，**横幅在这台机器上不可判别**。
- 真机（readpico，两槽同写后单端口跑 `exp/drive_wifi_reconnect.py`；取证
  `artifacts/wifi-20261204/`，`shared.log` 已脱敏、`raw.log` 含已存 SSID **不得外发**）：
  ★ **根因被实测复现**——进入面板时 `after BLE stop: internal free=6424 largest=2804`，本轮打出
  `radio bring-up allowed on a resident driver: free=6424 B (cold ask is 12288 B)`，全场 6 次
  bring-up 都在 6.1–6.4 KB（末段 `Free 3820 / MaxAlloc 948`，同时 `[SCANWD] watchdog task
  creation failed (internal RAM)`），**旧的单一 12 KiB free 门会拒绝这 6 次里的每一次**，而那
  正是「连接失败 / `<SSID>` / 错误:通用故障」的来路。失败侧按新模型命名并轮换：
  `join rejected: status=4 reason=202 events=4` → `attempt ended: cause=join rejected` →
  **不经任何扫描**直接 `Attempting saved network: <第二个凭据>`；第二个网络无应答 →
  `attempt deadline: phase=1 status=6 reason=36 waited=15003 ms (budget 15000)`，**其后没有
  dropAssociation**（旧代码在这里拆掉自己正在等的链路）。扫描支路（`CMD:WIFI`，autoConnect=false）
  在内部仅剩 3.8 KB 时判 **PASS**：无 `radio bring-up refused`、无 `scan start refused`、
  无 `Station initialization failed`。
  ★ 本跑**没有**也**无法**验证端到端连接成功：这台设备的两个已存网络在此台架都连不上（一个回
  reason 202 认证拒绝，一个完全不响应）。凭据是用户的网络所有，本轮不猜密码、不重配、不代为登录。

**本轮让哪条旧结论失效**

- §22.5/§22.8 记的"每个失败点都会说自己为什么失败"**不成立**：`showNetworkError()` 三个调用点
  （`station init` / `scan start` / `scan never completed`）从不记录原因，而它们恰好是书架点击
  落进去的那条路。现已闭死并有门禁。
- 外层 `docs/lessons-system.md` 那条"门控分档 **冷 48 KB / 暖 12 KB**、`gDriverInitialised`
  在两个 deinit 点清零"在 dev 代码里已被简化成**单一 12 KiB free 门**——即"暖档免检"丢了，
  本轮以驱动自答的方式恢复暖档（**只放宽不收紧**，冷档数字不动，因为历史上所有建在
  `largest` 上的阈值都既误拒又漏拒）。
- "`releaseRadio()` 在面板 `onExit` 里负责收尾释放"**从来就没生效**：`releaseStation()` 曾排在
  `releaseRadio()` 之后，`releaseRadio()` 见 `stationClaimed()` 为真即早退。改为 RAII claim 后
  这个次序依旧，但语义说清楚了：面板**不该**断开用户已有的链路。

**边界**：C3/X4 走同一面板代码但非高 DPI 的 legacy 布局，本轮把 legacy 失败屏也改成显示已分类
文案；C3 未在本会话构建（切 env 会删别的构建目录）。i18n **未新增任何键**（新增键会让 34 种
语言整包被拒、两台都必须随包重刷 `i18n_pack.dat`）——复用 `STR_WIFI_CONN_FAILED` /
`STR_DICT_LOW_MEMORY` / `STR_ERROR_NETWORK_NOT_FOUND` / `STR_ERROR_CONNECTION_TIMEOUT` /
`STR_WIFI_AUTH_FAILED`，技术性原因行用不上翻译的 `lastFailureDetail()`。
`src/jjwxc/` 五个文件属私有组件仓（dev 树里未跟踪），须与 `repos/cpyos-jjwxc` 同批提交并更新
`release-lock.json` 的 SHA，否则发版树编不到本轮改动。

### 27.4 复测把根因从"判据"推进到"内存"（2026-12-04，dev，真机 readpico）

27.1–27.3 修的是**判定**（面板不再拿缓存状态当事实），修完真机仍报
`station init (connect) wifi=6 reason=0`。本轮把设备接上重量，根因在别处：

- **失败点是 `esp_wifi_init`，不是关联。** 设备实测同一 boot 内两个端点：
  `DMA free=41995` 时驱动**给**，`DMA free=38599` 时驱动**拒**，
  报 `wifi:Expected to init 4 rx buffer, actual is 2` → `esp_wifi_init 0x101: ESP_ERR_NO_MEM`。
  即驱动要 ≈42 KB 内部 DMA，阅读器只剩 ≈38.6 KB。
- **"4" 不是 sdkconfig 的 8。** `sdkconfig.readpico_pdf_jjwxc:2292` 写 `STATIC_RX_BUFFER_NUM=8`，
  但 core 3.3.11 的 `WiFiGeneric.cpp:231` 默认 `_wifiUseStaticBuffers=false`，
  `:278` 随后把 `static_rx_buf_num` 改写成 4。**调 `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` 是空转**。
- **一次失败不可回滚，且中毒整次开机。** `rollbackFailedBringUp()` 实测
  `deinit=12289(0x3001) DMA-capable internal 16463->16463 B`：驱动自认未初始化，
  拒绝对自己半途分配的东西做清理，**一次失败净损失 22,132 B**。
  于是同 boot 的下一次尝试只能报 `actual is 0`。这就是「Wi-Fi 反复坏、重启才好」的机制。
- **持有那 38.6 KB 的是什么。** `CMD:HEAPINFO` 的 region 表（bring-up 前一刻，caps 0x808）：
  `0x3fcc1418 len 32767 free 32019 largest 31732 alloc 0` /
  `0x3fce9710 len 22308 free 56 largest 0 alloc 193` /
  `0x3fcb9000 len 198416 free 6520 largest 2292 alloc 558`。
  main 区 558 个内部块、最大空闲块只剩 **2,292 B**；`render.c:520-523` 解释其来源——
  16-bit 总线把 `queue_len` 强制成 64，而 `lq_init` 每元素一次
  `heap_caps_aligned_alloc(16, 304, MALLOC_CAP_INTERNAL)`，两条队列 = **128 个内部块 ≈39 KB**，
  外加 `epd_prep` 2×16 KB 与 `epd_scan` 4 KB 常驻任务栈（`render_thread` 是
  `while(true)` 阻塞常驻，不是每帧建销）。
- **`CMD:MEMLEDGER` 归因不了内部**：`wired=1 internal=0`、`MEMCHECK ... internalGap=122680`。
  驱动经 `g_wifi_osi_funcs` 函数指针走 `xPortMalloc` 一类未被 `--wrap` 的入口，
  账本只看得到我们自己显式带 caps 的分配。**"账本说内部 0"是工具覆盖面，不是"内部没人占"。**

**本轮代码结论**（全部真机复测过）：冷启动前先看池子——
低于 44 KiB（实测 42 KB 需求 + 2 KiB）就不再向驱动要一次**注定失败**的初始化，
`stationDriverResident()` 为真时不比较（那 42 KB 早已付过）；
重试前重测，若上一问已经"花了又赖账"（DMA 掉 >8 KiB 且驱动仍不在位）就不再重试。
复测证据：修复前一次失败后 `DMA free 38595→16463`；修复后设备走
`cold bring-up skipped`，**该 boot 结束时 `DMA free=40243` 完好**，无 `Expected to init`、无 `0x3001`。

顺带两条实测，都不是解法：`esp_bt_controller_mem_release(ESP_BT_MODE_BLE)` 在本 build
**err=0 成功但只回来 1,648 B**（文档常见的几十 KB 在这里不成立，缺的是 3.4 KB，量级不够）；
`CONFIG_ESP_WIFI_CSI_ENABLED` 虽为 y 但全仓无 CSI 调用方（改它要动 `custom_sdkconfig`，
而改 `custom_sdkconfig` 会触发 pioarduino 重装 framework —— 那是跨会话动共享包，本轮不做）。
这条 BT 假设是本轮**先信了常见文档再实测推翻**的：readpico 是
`CONFIG_BT_CONTROLLER_ONLY=y` 且 `CONFIG_BT_NIMBLE_ENABLED is not set`（NimBLE host 由
`BleKeyboardHost` 自带、运行时才从堆取），所以控制器常驻的只有 1.6 KB 而不是 20–30 KB。
`after BLE stop` 的读数由 38,595 抬到 **40,243** —— 方向对、量级不够；
调用 err=0 且全 boot 只做一次，保留但不构成修复。

**27.1–27.3 里被本轮推翻的两条**：① 「旧的 12 KiB 单一门是根因」——它确实是错的**判据**，
但不是这次失败的原因，真正缺的是 ~4 KB 头寸；② 「不必拒绝，让驱动自答 + 重试兜底」——
`esp_wifi_init` 失败不可回滚，**重试是放大器不是恢复**，所以本轮把门加回来且改判正确的量
（`MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA|MALLOC_CAP_8BIT` 总量，不是 `largest`）。
另：上一轮我判的「已存凭据过期（reason 202）」是**误判**，用户 AP 与密码均正常；
凭据文件的 `password_len`+`password_crc32` 自校验通过。

**未闭合**：~4 KB 头寸仍未拿到，因此**书架点进去现在会明确报"内存不足、需重启"而不再假装连接失败**，
但也**连不上**。拿到头寸的两条候选都要带测量才能上：① 降低 readpico 的 `queue_len`
（`epd_init()` 全仓只有 `EpdiyLcd.cpp:368` 一个调用方，改动只影响这一块板；
`exp/refresh_soak.py` 与故障环是验收口，代价是 LCD 喂队变浅——而本板 PSRAM 是 OPI，
`render.c` 注释说 16-bit 加深正是为了避开与 PSRAM 抢 SPI0）；
② 在 `esp_wifi_init` 前后瞬时 `epd_deinit()`/`epd_init()` 借出 ≈50 KB 再重建
（`render.c` 的 init/deinit 是完整对称的，`epd_renderer_init()` 靠 `renderer_ready` 可重建，
代价是重编 LCD 时钟期间不能刷新，且唤醒后需强制一次全刷）。
本轮另修一处工具谎报：`scripts/check_compilation.py` 用相对路径 + 构建目录 cwd 调用编译器，
`cc1plus: fatal error: No such file or directory` 会把健康树报成坏树；
现按 DB 的 `file` 字段解析绝对路径，并用注入错误验证过它仍然有牙。

### 27.5 修复落在"谁付那次冷初始化"，不是"腾出 4 KB"（2026-12-04，dev，真机闭环）

**27.4 的归属是错的，先记下来。** 它把 ≈39 KB 记到 `render.c` 的显示喂队上（代码事实成立），
但 region 表否证了它是**瓶颈**：`0x3fce9710 len 22308 allocated 18416 alloc_blocks 193`
在 t=13.9 s 与四次换页之后的 t=43.5 s **逐字节相同**；换页真正动的是保护区
`0x3fcc1418 32019→25975`（+5,964）与 main 区 `10488→3268`。也就是说
**显示那块账在开机时就已经付掉了，不是 app 的增量**——所以 27.4 末尾提的两条候选
（调浅 `queue_len`、瞬时 `epd_deinit()/epd_init()` 借出 ~50 KB）**都否决**：
既然没有可安全腾出的持有者，拿显示质量换内存就是净损失。

**真正的账**：`esp_wifi_init` 一次要吃 internal `49659→6828`、`DMA free 45627→3983`
（**≈41.6 KB**），同期 PSRAM 只降 17 KB ⇒ `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`
搬得动 LWIP 与栈，**搬不动驱动的缓冲池**。而 boot 形状的堆刚好够（45.6 KB），
阅读器形状不够（38.6 KB）——差的就是"已经被所有人付掉了"的那点。

**决定性的一笔是：付过一次之后，常驻驱动在 2 KB 上就能干活。** 同一份日志里
`WiFi mode ready` 连续出现在 `DMA free=2300 / 2148 / 2204 / 2348`，
且 `NetworkStartup.h:267` 写的就是这条不变式（0.8.0 起 `releaseRadio()` 只断关联、
**永不 deinit**，因为 mode-off/deinit 在 `tcpip_thread` 里 panic 过）。
⇒ ★ **每 boot 只付一次冷初始化，付在堆最胖的地方即可，不需要任何腾挪。**

**为什么过去总是付错地方**：`deliverSleepPluginEvents()` 早就写对了——注释明说
"sleep 可能是开机后第一次用 Wi-Fi"，并且 claim + `setMode()` + join 一步不缺——
**但它开头是 `if (!pluginevents::wantsConnectAny()) return;`**。
默认设备上没有任何插件要联网，这条 boot 路径一次都不走，于是冷初始化被推迟到
用户点「晋江书架」那一刻付，而那里已经没有 41.6 KB 了。
**这就是"为什么是这台、为什么是这里、为什么历史上反复出现"的答案。**

**改法**（三处，无新增共享组件 API、无 sdkconfig、无 framework 重装）：

- `NetworkStartup::warmUpDriverOnceAfterBoot(bool haveSavedNetwork)`：在 `setup()` 末尾
  （boot 堆形状还在、`registerRenderer()` 之后）做一次冷启动，**随后 `dropAssociation()` + `esp_wifi_stop()` 把 RF 停掉但保留驱动**
  以保留驱动常驻；每 boot 只试一次；已有 claim 或 `background_work::active()` 时不参与；
  没有已存网络时一分钱不花（凭据由调用方回答，本模块不碰凭据存储）。
- 冷启动前的门改成比 **驱动真正取用的那组 caps**（`INTERNAL|DMA|8BIT` vs 44 KiB），
  且**只在驱动不在位时比**——常驻时那 42 KB 早付过，比它就是把 0.8.x 的
  "拒绝一次已经连上的下载"重新请回来。
- 拒绝后不再重试（见 27.4 的 22 KB 净损失），并把日志里会出现网络名的地方全部改为
  `wifi_attempt::describeSsid()` 的 FNV 摘要 + 长度：sheet 的
  `Attempting saved network` / `join not issued`（两处）/ `join rejected` /
  `associated, waiting for an address` / `attempt deadline` / `saved network visible`，
  加 `main.cpp` 里 bench 的 `WIFICONNECT`。同一网络跨行同号（本轮实测
  `<69512-len9>` 在多行稳定复现），可对齐不可还原；要名字时用
  `exp/wifi_credential_metadata.py` 本地查 index→name。
  ★ 口径说准：`CROSSPOINT_SERIAL_BENCH` 在发布树里是关掉的，bench 那行本来就进不了
  出厂镜像；改它是为了**开发机日志**——本项目的 bug 报告绝大多数正是这类日志，
  而本轮 `raw.log` 里已存 SSID 出现了 10 次。

**真机验收**（readpico 两槽同写、`esptool` 各 `Hash of data verified`）：

```
[3864] boot-time driver warm-up asking for the radio (DMA free=45627 B)
[3929] WiFi mode ready: internal free=11775 largest=7156, DMA free=3983 largest=1780
[3931] boot-time driver warm-up done; later joins run on the resident driver
```

**全场 `Expected to init N rx buffer`、`esp_wifi_init 0x101`、`radio bring-up refused`
一个都没有出现**；11 次 bring-up 全部走常驻路径成功（`DMA free 2547–3983`），
p3（第二次进同一界面）与 p4（扫描支路）PASS。
**"连接失败 / `<SSID>` / 错误:通用故障" 这一类到此为止。**

**剩余是射频层，且已能自己说明自己**：`join rejected: network=… status=4 reason=202
events=10`，同一网络 `saved network visible: network=… rssi=-34 auth=7`
（auth 7 = WPA2_WPA3_PSK 过渡网，信号极好），第二个已存网络是
`reason=36 / phase=1 association deadline`。
`station security (read back): sae_pwe=… set=0` 这条已从"打印我们写进去的值"
改成"回读驱动真正生效的值"——因为 `set=0` 加一个忽略该字段的驱动，
和真成功，原先长得一模一样。
⇒ 面板现在报的是"AP 拒绝认证"，而不是 reason=0 的通用故障。

**回读把 WPA3 参数这条假设也关掉了**（同一台、同一轮）：读回
`sae_pwe=3 pmf_capable=1 pmf_required=0 threshold=3` ——
**3 就是 `WPA3_SAE_PWE_BOTH`**。枚举在
`esp_wifi_types_generic.h:506-509`（UNSPECIFIED=0 / HUNT_AND_PECK=1 /
HASH_TO_ELEMENT=2 / BOTH=3），★ **Espressif 自己在 `:546` 与 `:576` 写的
"Default value :2 (WPA3_SAE_PWE_BOTH)" 数字是错的**（2 是 HASH_TO_ELEMENT），
本节此前引用它，已按实测改正。
⇒ §27.2 的 `restoreStationSecurityDefaults()` 确实生效，而 AP 仍然拒绝：
**SAE 参数选择不是拦路者**。
★ 更关键的是本轮日志里出现了
`associated, waiting for an address: network=… at=3058 ms` ——
**驱动层面关联已建立**，202 发生在关联之后。
⇒ 剩下的候选是 AP 侧的接入策略（PMF/SAE-confirm 之后的拒绝、MAC 过滤、
最大客户端、隔离），**这些不是本会话能判定的**；
但面板已把它们分成 Auth / Timeout 报出，下一次现场报告自带答案。
脱敏后网络在日志里是 `network=<69512-len9>` / `<16804-len22>`：
同一网络跨行同号，可对齐、不可还原。

**门禁**：`scripts/tests/test_radio_command_owner.py` 新增
`test_cold_bring_up_is_paid_at_boot_not_from_a_reader`（删掉 `main.cpp` 的调用即红，
已用注入验证过有牙，源文件按字节还原）；同文件把 `recordFailure(...)` 的精确串断言
放宽成形状断言并补 `; reboot needed` 的在岗断言——原先那条精确匹配只是把
一轮改进变成了无信息的红灯。

**27.5 让 27.4 的一条结论失效**：「持有那 38.6 KB 的是显示喂队，解法是腾显示」。
真实解法是**不重付**；显示侧一行未动。

**边界**：本函数刻意不在 `ports/metalio_plus/main/shell_demo.cpp` 里调
（AGENTS 6.1 说"只在共享 setup 里调一次的钩子必须在那边补一遍"）——
e4plus 本来就没有此症状，Plus 的 `esp_wifi_init` 由 compat 层拥有，
而那份文件正被另一会话改动；故只记为**待确认项**，不在本会话代改。
Plus 侧本轮只做到逐 TU 编译 OK，未重链整 shell；C3/X4 未构建。
`src/jjwxc/` 无本轮改动（该文件不打 SSID）。

**私有组件的推送状态按 `diff -rq` 量过，别再当已完成**（2026-12-04）：
`repos/cpyos-jjwxc` 工作树是干净的，且**仍没有**本轮之前那些改动——
`app/JjwxcCacheService.cpp` 私有侧还是 `kWifiConnectTimeoutMs = 15000` 且无
`NetworkStartup::stationPhase` 等待环，`app/JjwxcActivity.cpp` /
`app/JjwxcCommentActivity.cpp` 私有侧仍是 `shutdownStation()` 而没有
`releaseRadio()`。⇒ **发版树 CI 是把私有仓 clone 到 `src/jjwxc` 的，
所以在推送之前，出厂镜像里的后台缓存路径不带这两项**。
本轮不在私有仓单方面动刀的原因是归属：dev 树里那几个文件**同时含另一会话未推的
缓存引擎改动**，整文件覆盖等于替别人发半成品；须与那一批同批提交并更新
`release-lock.json` 的 SHA（§27.1 那条 P0 依旧未闭）。
主修复不在此列：`src/main.cpp` 与 `src/NetworkStartup.cpp` 是 dev 树跟踪的文件，
发版快照会带走。

**AGENTS 6.1 那条本轮又抓了一次，而且是 readpico 构建永远看不见的形状**：
`warmUpDriverOnceAfterBoot()` 起初写 `setMode(WIFI_MODE_STA)`——
① 该公开重载定义在本函数**之后**，匿名 namespace 里看不到；② 改成
`setModeInternal(g_registeredRenderer, WIFI_MODE_STA)` 后 **readpico 全绿，
但 Plus 报 `cannot convert 'idf_wifi_mode_t' to 'wifi_mode_t'`**
（`compat/WiFi.h:8` 的 `#define wifi_mode_t idf_wifi_mode_t` 只封一个方向，
函数体内那个裸字面量属于另一个枚举）。正解
`static_cast<wifi_mode_t>(WIFI_MODE_STA)`，两侧同形。
⇒ 与 §27.3 记的 `stationDriverResident()` 是同一个坑的两个方向：
Arduino 与 Plus 的 `wifi_mode_t` 身份不等价，
凡在本文件内以射频模式字面量作实参的调用点，都必须过
`scripts/check_compilation.py --db ports/metalio_plus/build_shell/compile_commands.json`
（★ 该脚本本轮修好了相对路径谎报——否则这一步只会给出假红灯或假绿灯）。

**顺带否证了一条本轮自己刚写的判据**：44 KiB 冷启动门最初用
`stationDriverResident()`（`esp_wifi_get_channel()`）判断"是否还要付那次 init"，
但 **`parkRadioForLightSleep()` 是刻意调 `esp_wifi_stop()` 的**（停 RF、保留驱动，
否则浅睡整晚带电）——"已停止"与"未初始化"在这个探针里是同一种答法，
于是**第一次浅睡之后门会把已付过的 40 KB 当成没付，拒绝此后每一次连接**，
且面板还会写"需要重启"。这正是本文件反复撞的那类"拿代理量当事实"：
`started != initialized`。
⇒ 探针改成 **`get_channel()` 或 `get_config()` 任一为 OK 即算在位**：
两个调用的契约都只写 `ESP_ERR_WIFI_NOT_INIT`，而配置在停止后仍可读，
所以"未初始化"必须两个都否，误判方向被关掉（不会假在位，只会假不在位——
而后者正是被消掉的那一侧）。
**这条修复对显示安全吗**（`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=32768` 那 32 KB 是给 epdiy 的，
AGENTS 又写着"显示 DMA 需要 45 KB 连续内部 RAM，不足会黑屏且不报错"）——
**答案是不能靠推理，已按真机量过**：`setup()` 末尾的暖机发生在 splash 与首次成帧之后
（面板在 2.7 s 报 `panel 1216x684 … internal free=81851`，5.5 s 出首帧，暖机在 3.86 s 的
`millis()` 上开问、3.93 s 付完），付完之后**画面照常刷新**：`[GFX] Time = 8628 ms …`、
`WifiSelection first frame: render=695ms`、`[RDP] EPD rails on/off` 多次成对出现，
四次换页也都画出来了。⇒ 顺序是"显示先付、射频后付"，不是抢同一块钱的两个人。

★ 但要留一句硬约束给后来人：**暖机之后 `DMA free` 只剩 2.5–4.9 KB**。
这台板上任何**新的** `MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA` 常驻分配都会直接把
`esp_wifi_init` 挤到 42 KB 需求以下；写新代码前先看 `after BLE stop` 那行的 DMA 数，
别看 `ESP.getFreeHeap()`。

**浅睡→唤醒→连接的真机周期仍未点验**（台架跑 `CMD:NOSLEEP` 不进浅睡），列入 P1。

**排查过程中撞到的一个真 UX 缺陷，已修**：面板只在**连上之后**的 SAVE_PROMPT 里
保存用户手输的密码（`onPromptEvent` → `addCredential`）。于是"连不上 → 忘了重输 →
还是连不上"这条路上，**每一次重输都没有落盘**；设备重启后列表里干脆没有那个网络了。
本轮实测到了这个后果：两次抓取之间 `WCS Loaded 2 WiFi credentials` 变成
`Loaded 1`，而剩下那条是另一个 SSID、`passlen=8`——即"用户说重输过"的那次，
在文件里不存在。这也让诊断卡住：没有凭据就没法用 `CMD:WIFIJOIN` 对真实 AP 做变体测试。
⇒ `recordFailure()` 现在会把手输的密码存进凭据库一次
（`manualPasswordPersisted_` 去重；成功路径的 SAVE_PROMPT 不变）。
★ 产品判断写在这里：输入密码=添加网络，AP 的拒绝不取消"用户输入过"这个事实；
代价是打错一次会存下一条错误凭据，用户可随时 forget。

**802.11ax 这条候选先被代码否掉了，没上机**：本仓 S3 的 `sdkconfig` 里根本没有
`CONFIG_SOC_WIFI_HE_SUPPORT`（ESP32-S3 硬件只有 Wi-Fi 4），而**能连上的 Plus 侧是 `=y`**。
即 HE 能力在失败的那台不存在、在成功的那台存在——方向相反，不可能是差异；
先前加在 `restoreStationSecurityDefaults()` 里写 `WIFI_PROTOCOL_11AX` 的那段已经删掉，
免得每次连接都往协议掩码里塞一个本 SoC 不支持的位。
⇒ 目前剩下的唯一**枚举差异**仍是 `threshold.authmode`：readpico 继承 Arduino 的
`WPA2_PSK`，Plus 显式写 `WIFI_AUTH_OPEN`（其注释记录过同类 AP 在 WPA2 门槛下被拒）。
变体 1 就是把本站配置改成与"能连上的那台"逐字段一致，作为直接 A/B。

**同日又量掉了三条假设，并修掉两处真缺陷**：

① **"读-改-写把口令抹掉"不成立**：`esp_wifi_get_config()` 确实交回口令
（`pwlen-before=16`），写回后 `pwlen-after=16`。护栏（写完再按调用方给的值重铺
ssid/password）保留——代价一次 `strncpy`，防的是"驱动某天开始脱敏"。
② **`threshold.authmode` 在 readpico 上改不动**：写 `WIFI_AUTH_OPEN` 后回读仍是 3，
而同一次 `set_config` 里 `sae_pwe` 的修改生效——即调用成功、是驱动不接受低于
WPA2_PSK 的门槛。⇒ "e4p 用 OPEN 所以能连"这条 A/B 在本机做不出来，
它也就**不能**作为修复候选（这也回头解释了 e4p 注释里的那条经验在 S3 上不成立）。
③ **早前的变体结果被 Arduino 自带重连污染**：20 s 窗口里 `station disconnected
reason=2` 出现 5 次（reason 2 = AUTH_EXPIRE，是核心在重连），把 AP 的真实判决盖掉。
`CMD:WIFIJOIN` 现在先 `suspendCoreReconnect()` 再测。
④ **密码输入框 `InputType::Text` → `Ascii`**（真缺陷）：Text 会启用中文输入法与
组合输入（`KeyboardEntryActivity.cpp:194`），而本仓其它凭据输入（KOReader 用户名/密码、
OPDS、PDF 跳页）**全部是 Ascii**——这是 readpico 独有的输入路径差异。
⑤ **手动失败不再静默退回列表**（真缺陷）：轮转语义被套用到手动连接上，
于是"输错/被拒"表现为"点了一下什么都没发生"。现在手动失败落到失败页并显示原因。

**用户指出这是"我们改坏"的回归后，做的一轮系统排除（全部真机，命令为 `CMD:WIFIJOIN <变体>`）**：

| 结论 | 证据 |
|---|---|
| 不是 join 管线 | 变体 14 = 原生 `WiFi.begin(ssid, pass)`（重写前的形状）→ 同样 202 |
| 不是多处 BSSID 选点 | `CMD:WIFISCAN` 显示该 SSID 只有一个 BSSID（`auth=7 rssi=-36 ch=6`）；变体 13 = FAST_SCAN → 202 |
| 不是口令字节 | 两次不同键盘（Text→Ascii）+ 一次 forget/重录，CRC 恒为 `0xe8979859`、长度 16 |
| 不是驱动不接受低位门槛 | 写 `OPEN` 回读仍是 3（驱动把下限夹在 WPA2_PSK） |
| 不是 PMF | 变体 2（required=1）/ 8（capable=0）→ 202 |
| 不是 SAE 派生 | 变体 3/4/5（H2E/H&P/unspecified）→ 202 |
| 不是强制 SAE 就能解决 | 变体 15/16/17（threshold=6/7、+PMF）**回读确认已写入**，仍 202 |
| 不是读-改-写吃掉口令 | `pwlen-before=16 / after=16` |

**顺带修掉的真缺陷**：① 面板在计时自己的连接时不挂起 Arduino 核心的隐藏重连循环，核心的
自动重连会把 `<自造>` 的断开事件（`reason=2/3/36`）喂给阶段机；现在 attemptConnection 期间挂起、
成功/失败结束再交还（Plus compat 没有这个循环，这也是两台行为不同的一个来源）。
② `suspendCoreReconnect()` 的 `g_coreReconnectLive` 与 `setAutoReconnect` 会失步
（applyMode 每次都 `setAutoReconnect(true)`，而 suspend 见标志已是 false 就直接返回），
导致后续 suspend 变成空操作。③ 手动失败静默回列表（已改）。④ 密码框 `Text`→`Ascii`。

**版本级 A/B 已把回归窗口夹死**：

- `device/pre088_readpico_20261202/app1_pre-0.8.8_cpyos-0.8.7.bin` 用**同一份已存凭据**
  连接同一 AP **成功**：`WIFICONNECT … status=3 ip=192.168.101.13`；dev 失败。
- 凭据正确性另有独立证明：把 e4p 的 `/.crosspoint/wifi.json` 读出来（只取摘要/长度/CRC，
  不打印 obf），同一条网络在 e4p 上是 `pw_len=16`、`pw_crc32=0xe8979859`，
  与 readpico **完全相同**（CRC 对明文计算，与设备密钥无关）。⇒ 口令与 AP 都排除。
- 两个版本的 `WIFICONNECT` 调用序列逐行相同（`StationClaim → setMode → joinStation`），
  所以差异在 `setMode` 建立的运行时状态，而不是 join 调用本身（变体 14 也印证）。
- 0.8.7 没有、而 dev 在 bring-up 前后新加的运行时调用只剩三项，按此顺序排除：
  ① `esp_bt_controller_mem_release(ESP_BT_MODE_BLE)`（BT 与 Wi-Fi 共用射频）；
  ② 开机提前 `esp_wifi_init`+start 的暖机；③ 面板/台架的 `suspendCoreReconnect()`。
  另：`esp_wifi_stop()` 停 RF 已用"不停 RF"镜像排除（仍 202）。

**暖机之后必须把 RF 关掉，否则是拿续航换连接**：`setMode()` 里带的是
`WiFi.setSleep(false)`（PS off 是为躲 `phy_track_pll_init()` 的 ESP_ERROR_CHECK abort），
所以"驱动常驻 + station 仍 started"= **从开机起整晚吃射频电流**；
对一台离线读几小时的书机，这比它修掉的故障更难被用户接受。
⇒ 冷启动成功后立刻 `esp_wifi_stop()`（**这是 `parkRadioForLightSleep()` 用的同一个原语：
停 RF、保留驱动缓冲**），后续 `applyMode()` 里的 `esp_wifi_start()` 再抬起来。

**而这条改动当场揭出一个更糟的耦合**：`StandbyActivity.cpp:608` 是
`if (!parkRadioForLightSleep()) { light sleep skipped }`，
而 park 把 `esp_wifi_stop()` 的任何非 OK 都算失败——
一个已经被开机暖机停过的 station 会返回 `ESP_ERR_WIFI_NOT_STARTED`，
⇒ **浅睡从此再也不进，待机页的定时唤醒全部失效**。
这比它要修的省电问题更大（`NetworkStartup.h:299` 本来就写着
"Both are safe to call when the radio is already off"，是实现没兑现自己的契约）。
⇒ park 现在接受 `ESP_ERR_WIFI_NOT_STARTED` 为成功，
`test_radio_command_owner` 同时钉住"暖机必须 stop"与"park 必须容忍已停"两条，
缺任一条即红。

### 27.6 暖机的位置才是回归：它在字体之后把"射频储备"挤进了不归射频管的堆（2026-12-05，dev，真机闭环）

**27.5 改对了一件事（冷初始化只付一次），却把它放在了一个会摧毁另一半的时点。**
本节把 27.5 的两条结论各推翻一条：① 暖机放在 `setup()` **末尾**是把渲染态从 UI 正在用的位置
剥走；② "剩余是射频层、AP 拒绝认证"——202 是我们的 supplicant 没内存，不是 AP。

**逐段测得的那 6.5 KB 是谁、去哪儿了**（`releaseLoadedFont` 三步各打一次 heap；字体 16 pt / 7 UI 角色）：

| 时刻 | bitmap 家族 | resident TTF | supplements | DMA 合计 |
|---|---|---|---|---|
| 开机首次 release（字体在 DRAM） | +1,076 B | 0 | **+6,456 B** | 52,939 |
| 配对 restore 之后再 release | +160 B | 0 | **+1,064 B（internal +6,452）** | 4,583 |

→ supplements（Font Extras 的 UI 面）就是那 6.5 KB；`CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP=y`
给出的 8 KB RTC fast 堆 **是 INTERNAL|8BIT 但不带 DMA**，`internal - DMA` 差值实测恒为 **7,664 B**：
暖机结束后 boot 形状的 DRAM 只剩 11.4 KB、largest 8.7 KB，配对 restore 的 6.4 KB 就落到了 RTC 里。
于是**下一次** reclaim 释放 7.6 KB internal，其中只有 1.2 KB 能被射频 DMA —— 握手只剩 **4.4 KB**，
`AUTH_FAIL(202)` 每 4.4 s 重来一次，永远连不上。
（被否决的中间方案：init 成功后把 RTC 堆整块 hold 住。实测那样 restore 改落 PSRAM，
release 只回 1.2 KB DMA，更差。）

**决定性实验：同样的代码，只改 join 的时点。** 开机 5.6 s 时（boot release 还生效、字体尚未 reload）
直接 `CMD:WIFIJOIN` → join 时 `DMA 7,939` → **connected=1**；同一镜像在 12.4 s（restore 已把字体放进
RTC）join → `DMA 4,399` → 202 风暴。⇒ 变量就是"associate 时可用的 DMA"，不是遍体变异。

**改法（这一轮）**

- `NetworkStartup::prepare()` 的 reclaim 判据改成**射频自己的池**：`12 KB 握手余量 +
  (驱动不在位 ? 43 KB 冷初始化 : 0)`，不再只看 PSRAM。0.8.8 那条 PSRAM-only 规则就是"从不释放"。
- 暖机从 `setup()` 末尾**前移到 `setupDisplayAndFonts()` 之前**（实测 init 在 1,213 ms 付掉，
  之后 DMA free=96,099）。字体随后加载到 **DRAM**：join 时 release 回 7.5 KB → `DMA 11,007` →
  connected=1（先一个 202，4.4 s 后驱动/supplicant 自己重试成功）；同一次开机第二次 join
  `2,579 → 10,191` 也 connected。开机首页不再缺字、不再弹 Font Extras。
- 真机对照：`README` 的门禁只钉 call 存在不够，现在钉**顺序**——暖机必须在
  `setupDisplayAndFonts(resume != BootResume::Splash` 之前；把 call 挪回去即红。

**顺便修掉面板的两个"提前判负"**（同一 AP 实测，均为独立缺陷）：

- 首个 **auth 类 202/2/203** 不再立即结束：驱动自己会在 ~4.4 s 后重跑交换并成功，
  面板原来的 `Phase::Rejected` 立即 `endAttemptAndAdvance` 就是"已关联却停在连接失败"。
  现改为必须持续 `wifi_attempt::kRejectionConfirmMs = 6000` 才判负（非 auth 原因仍立即退出，
  选错候选不受 6 s 拖延）；纯函数在 `test/wifi_attempt`，含变异。
- 地址预算**从关联时刻起算**，不再从 begin() 起算。实测：关联用了 ~3 s，驱动再跑一轮交换，
  10 s 的租约预算到点时站已经 associated、只在等 DHCP，却被报成 "no address after association"。

**仍开着的口子（已量清，未在本轮动刀）**：WiFi 选择面板自己那条路径。面板进入时就把字体
释出去付 `setMode`（扫一次要驱动），扫描/列表再把释放出的空间吃掉；tap 时实测只剩
`DMA 2,187–5,391`，join 仍然 202。同一命令在首页（无面板）以 ~11 KB 连上，说明是**面板自身
4–6 KB 的 UI 占用**。下一刀要么在 join 前释放面板的列表/系统字库面（需要配对的 re-begin），
要么缩小面板的常驻占用；不能靠"再等一会"。

### 27.7 把"射频储备"收成一条规则：join 才回收，系统字库面也算储备（2026-12-05，dev，真机矩阵）

27.6 之后设置→WiFi 已恢复，但"所有入口都能调起"还差一条规则和一次归因。本轮把两者都做了，
并在真机上把六种上下文逐一连上（同一 AP、同一凭据，`WIFIPS status=3` 为通过）。

**规则：`prepare()` 只在真正发命令的那一刻调，屏幕进入时不调。** 0.8.2 起"进入即回收"是
为了治缺字，但它把射频储备变成了屏幕临时缓冲：浏览器/微信读书/晋江书架/待机页在 `onEnter`
释放 7.5 KB，真正 join 在几十秒之后，中间全被自己的列表吃掉。现在这些入口的 `onEnter` 不再
调用；`setMode()` 在 join 那一刻回收。门禁把这条写成机器规则：`::onEnter()` 体内出现
`NetworkStartup::prepare()` 即红（唯一豁免是 WiFi 选择面板——它的扫描本身要拉起驱动），
并用注入验证过有牙。

**归因：那 6-10 KB 是系统字库面，不是 SD 字体。** `unloadSupplementFonts` 只释放 Font Extras
与 SD 家族；UI 的 CJK 面由系统字库包（`system_font_pack`）持有，`prepare()` 从来碰不到它。
新增 `system_font_pack::releaseFaces()`：卸掉所有已注册面、保留 pack 缓冲与 ready 状态，
配对 restore 里的 `typography::apply() -> configure()` 从常驻缓冲重建（实测重建 ~520-780 ms）。
实测同一 join 的回收量：首页 `3,535 → 18,507`（此前 11,007），面板 tap 时 `13.0 KB`（此前
`2.4–5.8 KB`），面板打开时 13.4 KB，晋江书架 20.0 KB，浏览器 20.1 KB。

**PDF 阅读器是另一类：它进入时深度释放射频，我们的冷启动门用 boot 的 43 KB 拒绝了它。**
实测深度释放只退回 **24,872 B**（lwIP 那侧还在），同一时刻 38.6 KB 就能初始化并连上；
而门拒绝之后 Arduino 核心自己的 `mode()` 又把驱动初始化了——这正是单一属主规则要防的
"第二个不受门管的 owner"。现在 `g_driverDeepReleased` 由 `releaseRadioDeep()` 置位、
成功 bring-up 清除；`prepare()` 的需求与门分别改用 26 KB / 30 KB 的深度释放档。PDF 里 join
现在走本模块：`avail 38,727 / target 38,912`（只差 185 B，日志降为 INF），`WiFi mode ready`
后 `DMA 13,563`，连上，截图确认页面中文完整（字库面已重建）。

**兼容性分档（P1）。** `wifi_attempt::securityProfileFor(auth)`：WPA3-only → PMF required
（每次 attempt 由扫描结果设置，不全局开，否则 WPA2-only 会被拒）；WPA2/WPA3 过渡与 WPA2 →
默认；企业（802.1X）/WEP/WPA-only/WAPI/DPP/WPA3-ENT-192 → **预检拒绝并给出名字**，不再等一个
通用 202。企业网需要 `esp_wpa2` 与一套凭据 UI，是明确的不做项；WEP/WPA 被驱动夹在 WPA2
下限（写 OPEN 回读 3），属"硬件可、驱动不可"。宿主测试含两条变异（WPA3 不要求 PMF、
企业网当可连）。

**现场自证（P3）。** `lastFailureDetail()` 追加 `dma=<当前 DMA free>`；reclaim 后仍低于目标时
打一行（低于 bring-up 底线是 ERR，只在目标与底线之间是 INF）。以后现场报告能直接分开
"头寸不足"与"AP 拒绝"。

**真机矩阵（readpico，同一 AP，均 `status=3`）**

| 上下文 | join 时 DMA | 结果 |
|---|---|---|
| 首页（bench，同 boot 两次） | 17.5 / 18.5 KB | 连上 |
| 设置→WiFi 面板（点行） | 13.0 KB | 连上 |
| 面板打开时（bench join） | 13.4 KB | 连上 |
| 晋江书架 | 20.0 KB | 连上；恢复后书架中文正常 |
| 浏览器 | 20.1 KB | 连上 |
| PDF 阅读器（深度释放后） | 13.6 KB | 连上；恢复后页面中文正常 |

**P0-c 私有仓**：`repos/cpyos-jjwxc` 已同步并推送 `07c4f60`（含本轮之前未推的缓存引擎与
packaging 容错、以及本轮的 phase 等待/`releaseRadio()`/书架 onEnter 去回收）。宿主套件
cache queue / chapter rules / mock book / pack report 全 PASS。

**Plus 侧（2026-12-07，e4p 已接）**：完整 shell 重链通过（6,309,888 B），并抓到一个真实的
端口差异——bring-up 诊断里的 `getCpuFrequencyMhz()` 是 Arduino API，Plus 没有；改成
`cpuFrequencyMhz()`（simulator 0 / Plus 固定 240 / Arduino 真值）。readpico 复建同绿，
Plus 逐 TU 的 `-Wno-error` 旗标下只剩既有枚举混用警告。**真机 STA 连接未能验**，原因不是卡
本身（用户确认卡已插好且是好的）：刷完后的第一次启动（t=2.3 s，早于我任何串口动作）就在六个
档位全部 `sdmmc_init_ocr ... 0x107` 超时，说明卡的 ACMD41 无应答。接着每个串口会话都会复位
SoC 再跑一遍注定失败的挂载阶梯——这正是 lessons「不要在 open/重启的窗口里判 SD」那一条：
SoC 复位不停卡的 3.3 V，卡被停在某个命令中途后不会随 SoC 自行恢复。软件侧已试 `sdhealth 0` /
`sdremount`（write-wedge 的文档解法，前提是卡还能挂上；这里连 init 都过不去），控制台随后
被 FATFS/复位卡住。⇒ **需要一次整机断电（PMU 关机后再开机）**，卡才会重新上电。断电复起后
再验 `mounted + write-verified`，然后用 `wificonnect_saved` 跑 STA（不写明文口令）。

**断电后复现出了历史里那类"误判无逃逸"，已修并真机闭环**（2026-12-07）：卡挂上、六档
`write test: read-back mismatch` → 兜底 `mounted 1-bit SD at 1000 kHz read-only`；同一轮控制台
`sdwrite: PASS (4096 bytes)`、`putfile` 4 KiB/16 B 也 PASS —— **卡能写，是挂载时的写自证误判**
（lessons「拦人的是门，不是卡」第三次成立）。另发现控制台 `sdremount` 走裸 BSP 重挂，FATFS 有
活句柄时会复位（本轮实测 remount 后直接新启动阶梯）。修法：

- `sd_mount_card` 记录只读判定的来源：真 `EROFS/EACCES/ENOSPC` vs **写自证失败**，新增
  `cpyos_sd_readonly_is_escapable()`；真只读/满卡维持原判。
- `HalStorage::recoverAfterWriteFailure()` 对可逃逸判定做一次**安全的 plain remount**
  （pause writers + park + `restoreAfterLightSleep(false)`）；成功即清标志。
- `sdHealthTask` 每 boot 对可逃逸判定尝试一次（它不产生 I/O error，原分支看不到）。
- 控制台 `sdremount` 改走 `cpyos_sd_remount_plain_safe()`（pause + park + plain remount），
  不再用会复位的裸重挂，也不再走会重跑写自证的 verified 恢复。

**真机验证（新镜像，两槽）**：boot `8.0 s` 健康任务 `read-only came from the write test;
trying a plain remount` → `14.5 s mounted 4-bit SD at 20000 kHz (attempt 1, no write test)` →
`write path restored after a false read-only verdict`；控制台 `sdremount` 安全返回；
`sdwrite: PASS (4096 bytes)`；`wifisaved: 3 network(s)`；`wificonnect_saved` →
`result=3 status=3 ip=192.168.101.18` —— **e4p 的 STA 连接首次在本轮矩阵中验过**。
刷写：S31 的 USB-JTAG 第一次在第一 chunk 掉线（`chip stopped responding`），拔插 USB 后
chunked 刷写两槽全过。

**仍未闭**：C3/X4 未构建；企业网/WEP 明确不支持；首个 202 后由驱动自愈（4.4 s，面板等 6 s）
在退避更长的 AP 上是否够，未测；空口扫描之外的多 BSSID 选点沿用现状。
