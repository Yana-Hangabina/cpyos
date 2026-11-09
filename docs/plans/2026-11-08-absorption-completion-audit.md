# 吸纳完成度审计（对照用户决定与控制目标）

审计对象：用户 2026-11-08 的拍板 + `/goal` 控制目标
"完整推进计划落实，确保 readpico 侧实机验证正确鲁棒（尤其 PSRAM 占用）"。

每条给出**证据指针**（提交/命令输出/设备日志），不引用意图或自述。

## 1. 用户明确要求

| # | 要求 | 状态 | 证据 |
|---|---|---|---|
| R1 | 上游 2373 commits behind 清零 | ✅ | upstream 合并基 `a6fd569f`；`-s ours` 祖先合并 + 按内容吸纳（见下） |
| R2 | 三相审计 + 分桶计划 | ✅ | `docs/plans/2026-11-08-upstream-sync-audit.md`、`…zeroing-plan.md` |
| R3 | 重复审阅结论改为"按功能整合" | ✅ | `2026-11-08-upstream-kept-rejected-review.md` 头部标注、roadmap 重写 |
| R4 | 深入吸纳排版/字体；批注取长补短；内圆角；插件兼容性；新增 az | ✅（内圆角数值待照片） | 见 §2 |
| R5 | 排版 M1–M6 全做 | ✅ | §3：M1–M6 全部落地；`Section` 94/93、CSS 15 |
| R6 | readpico 实机正确鲁棒 + PSRAM | ✅（持续复测） | §4 |

## 2. 主题级结论

| 主题 | 处置 | 落地证据 |
|---|---|---|
| 排版引擎（6 项） | 分阶段吸纳 M1–M6，不整包合并 | §3 |
| 批注/剪贴（3 项） | 保留 AnnotationStore；新增短语查询第三胶囊；拒绝 clipping/8 B 词 | `src/util/SelectionText.h`、`test/phrase_query`（51 项+变异）、`test/annotation_store`（含 7 类损坏拒绝+变异） |
| 封面中间态（2 项） | 终态已用；失败重试转为 RAM 备忘 | `BookCoverLoader` 失败备忘 + `book_cover_loader` 25/25（含变异） |
| 阅读器交互/设置（23 项） | 1 立即、12 部分、7 计划、3 真拒绝 | KOSync 弹窗、板级过滤收口、getter/setter 守卫、`ActivityManager` 生命周期外移、release 调试守卫、时钟过滤、`headerBand`、`PanelInsets` 等 |
| 板卡/外设（5 项） | 陀螺仪能力查询 + BLE 三机制；3 板卡代码拒绝 | `HalTiltSensor` 用 `hasGyroscope()`；`BleRemotePolicy.h` 空闲关射频/有界重试/切屏前停止 |
| 字体/i18n（11 项） | P0/P1 完成；2 真拒绝 | 字体 ID 生成器 + 包 CRC、`build_font_ids.py`、`azerbaijani.yaml`（36 语言）、`Ə/ə` 入包、supplement 字号 |
| 网络/插件/Web（7 项） | 1 立即、2 部分、4 计划 | PR 固件链接、插件错误态、`browseLists` 上限、`FirmwareIdentity`/列表索引/requires |
| 构建/发布/文档（13 项） | 1 立即、5 部分、3 计划、4 拒绝 | `ci.yml` 分支、发布规则两句话等 |

## 3. 排版里程碑

| 里程碑 | 内容 | 宿主门禁 | 设备证据 |
|---|---|---|---|
| M1 | 复合/ID/后代选择器、specificity、`::first-letter`、`white-space` | `css_cascade`（含变异）、`css_parser` | 章节按 CSS 14 重建，无崩溃 |
| M2 | 块级 CSS `font-size` + 块字体 provider | `layout_m2`（36 行/5 面+变异） | `[RBF]` 日志；SD 家族按设计禁用 |
| M3 | 分页/孤行寡行/keep-with-next | `layout_m3`（全过+2 变异） | 15 页不变、`nextStarts` 一致、11 页/248 行/115 段不变量全过 |
| M4 | 边框/底纹（CSS 15、TAG 5 元素、跨页切分） | `layout_m4`（11 例+2 变异） | 普通书版式逐页一致；盒子仅在带规则的书出现 |
| M5c | small-caps 端到端 | `utf8_compose`（20 项映射）、layout 套件回归 | 构建通过；待带 small-caps 的书目视 |
| M6 | drop cap（TAG 4 元素 + 行预留 + 首字消费） | `layout_m6`（几何/3 行预留后回边距/<2× 与无规则逐字节等同/单字词/竖排/表格；2 变异） | 合并后 Section 93/92；同一本书页映射与 M4b 完全一致；构建 SUCCESS |
| M5b | 逐词字体 run（单一 arena：`fontSlots[numWords]` + 3 项 id 表） | `layout_m5b`（无 run 时与对照逐字节相同/2em run 位移精确/arena 仅 +numWords/序列化往返/第 4 种字号回退/粗斜下划线并存 + 2 变异） | Section **94/93**；同书页映射与 M4b/M6 完全一致；构建 SUCCESS（RAM 89,608 / Flash 7,212,390，M5b 净 +2.4 KB Flash、+0 B 静态 RAM）；冷启单开 PSRAM **2,322,012 / MaxAlloc 2,228,212**（与 M6 同量级）；`refresh_soak` 36/36 |

## 4. 构建与真机门禁

| 门禁 | 证据 |
|---|---|
| `readpico` 构建 | SUCCESS，RAM 89,608 B (27.3%)、Flash 7,207,206 / 7,536,640 (95.6%) |
| `default`（C3） | **SUCCESS（最终 HEAD 复验）**：RAM **69,768 B (21.3%)**、Flash **5,923,051 / 6,553,600 (90.4%)**。含 M1–M6、注入器、Rect 重载、PHRASE 钩子与三处上屏修复。★ C3 的 `firmware.bin` 会被随后一次 readpico 构建删除（PlatformIO 换 env 的既定行为），证据以构建日志为准。★ 复验时框架被重装，ROM-libc 守卫按既定配方放行：`cp sdkconfig.default ~/.platformio/packages/framework-arduinoespressif32-libs/esp32c3/sdkconfig`（该文件含 `# CONFIG_LIBC_OPTIMIZED_MISALIGNED_ACCESS is not set` 注释形式） |
| 宿主全量 | 881 项 96% 通过；37 失败已逐类归因（陈旧目标/过期夹具），两处真错已修 |
| `refresh_soak` | 冷启动与热跑均 **36/36**（Home 阶段已加预热，消除长期假阴性） |
| 分页夹具 | `exp/pagination_soak.py`：页号步进、y 单调、段落不回退、`final` 唯一；跨 spine 自动停止；章节未建完会明确报错 |
| PSRAM | 冷启动 Home 3,859,784；冷启单开书 Reading 2,321,312 / MaxAlloc 2,293,748（较合并前不劣）。口径：必须冷启动单开，遍历多页会因页缓存增长而偏低 |
| 字体包清理 | 真机首启删除 4 份陈旧 `system_font_*.dat`（≈10 MB）；复核 `/.crosspoint` 只剩当次文件 |
| public/private 边界 | 公开目标镜像 `nm \| grep -c JjwxcActivity` = **0**；宽泛 `Jjwxc` 的 25 个符号均为边界 API/桩（`goToJjwxc` 在无名源时直接返回）。"找书·晋江 未登录"是本树无私有组件的预期表现 |
| 版式目视 | 截帧：首行缩进一致、无越界/重叠、章节/页码/进度正常；**我的·工具**（3 列 9 应用，"晋江文学城"不截断）、**找书**（五张来源卡长中文不溢出）在放大后的 UI 字面下均正常。灰阶页（Home/书架）的 1-bit 代理帧为空是既定现象，改用 `GRAYSTATS/PUSHSTATS` 与实屏 |
| 子页日期头 | `CMD:STATSPAGE` → 热力图：日期 + **单个** CPY 胶囊（此前 `drawHeaderTopLine` 多画一枚电池，与主题头叠加成两枚；`72645bed`） |
| 俄罗斯方块风格页（推箱子） | 真机发现中文 `STR_SOKOBAN_LEVEL` 只有「第」一字：按钮显示为「第」，HUD/列表读作「第 1/155」。改为「关卡」并同步触摸提示措辞（`68943fc7`），复拍按钮为「悔棋 / 关卡」 | 
| 热力图摘要卡 | 真机发现固定 66 px 卡片在放大后的 UI 字面下把标签压到卡片边框外；改为按 `UI_12+UI_10` 行高动态取高（下限 66）并随布局传递（`43d1170a`），复拍后四项「值/标签」全部落在卡内 |
| 符号自证（最终 readpico 镜像） | `fontIdAt`/`slotForFontId`/`beginInlineFontRun`/`computeDropCapLineBreaks`/`layoutDropCap`/`getScaledCodepointMetrics`/`drawScaledCodepoint`/`fillRectShade`/`utf8UppercaseForSmallCaps` 均在 ELF 中（各 ≥1），排除“编译进去但被 gc-sections 丢掉” |
| 长读 soak | 同一章连走 15 页 / 335 行 / 168 段，页号步进与 `nextStarts` 全程连续，无 y 逆序/段落回退/重复 `final`，止于章节边界；跨度前后 PSRAM 2,388,288 →（回首页）2,296,344，MaxAlloc 回升到 2,228,212，无单调下降 |
| M6 合并后门禁 | `readpico` SUCCESS（RAM 89,608 / Flash 7,209,942，95.7%）；冷启单开 PSRAM 2,686,920 / MaxAlloc 2,555,892；分页 11 页/248 行/117 段不变量全过；`refresh_soak` **36/36** |
| 串口触摸注入器（`CMD:TAP`） | `GfxRenderer::logicalToTap()`（`tapToLogical` 的逆）把逻辑像素换成归一化触点；`HalGPIO::debugQueueTouchTap()` 只在**下一帧**对全部 `wasTouchTap()` 消费者可见（与真实 release 事件同寿命），之后丢弃。真机自证：`[TAP] inject logical 342,1116 -> 0.9178,0.4985`；2048 新局（游戏结束→重开、进行中→确认框、确认→重开）、推箱子（关卡→选关列表→关卡 3）、首页触摸反馈（BZR 脉冲 + 240 MHz）均按手指路径生效；未命中时无副作用 |
| `wasTapInRect` 收敛 | 27 处调用改为传**绘制所用的同一个 `Rect`**（`wasTapInRect(const Rect&)`，删除四参版本）；编译通过、行为不变；真机用 `CMD:TAP` 复验 2048 与推箱子两条 `wasTapInRect` 路径 |
| 本轮最终门禁（Rect 重载 + 注入器） | `readpico` SUCCESS：RAM **89,624 B (27.4%)**、Flash **7,212,866 / 7,536,640 (95.7%)**；app0+app1 均 `Hash of data verified.`；`refresh_soak` **36/36**；分页 13 页/293 行/163 段不变量全过；冷启单开 PSRAM **2,325,316 / MaxAlloc 2,228,212**（较里程碑基线 2,322,012 不劣，MaxAlloc 相同）；注入器与注入日志符号在 ELF 中（`logicalToTap`/`debugQueueTouchTap`/`inject logical`） |
| 样书上屏 + 词典命中（最终门禁） | `readpico` SUCCESS：RAM **89,624 B (27.4%)**、Flash **7,214,794 / 7,536,640 (95.7%)**；app0+app1 均 `Hash of data verified.`。设备：M4 边框/底纹、M6 首字下沉、M5c 行内 small-caps、强制分页全部按预期上屏（修复三处真缺陷，见 §5 第 2 项）；`CMD:PHRASELOOKUP hello` 弹出真实释义；`refresh_soak` **36/36**；分页 13 页/293 行/163 段不变量全过；冷启单开样书 PSRAM **2,803,220**、内部 `largest 31,732`（与基线一致）；`SECTION_FILE_VERSION` **97/96** |
| 最终刷入镜像复跑 | `CMD:LANG` 版本（Flash **7,215,022 / 7,536,640 (95.7%)**，RAM 89,624）刷入 app0+app1 后复跑：`refresh_soak` **36/36**；分页 **11 页/247 行/141 段**不变量全过；阅读中内部 `largest 31,732` 保持；设备已恢复到中文 / 首页 / `NOSLEEP 0` |
| az UI 上屏 | `CMD:LANG 2` 切到阿塞拜疆语并截帧：`Ana ekran` / `Oxumağa davam et` / `Kitabxana` / `Me` 正常，`Ə/ə/ğ` 字形齐全；首页仪表盘上不在 552 键译表内的标签按既有规则回退英文（其余 32 种语言同为 ~519–552 键，不是 az 特有缺口）。随后 `CMD:LANG 35` 恢复中文并 `NOSLEEP 0` |
| 排版栈分配审计（PSRAM 视角） | 逐条核对 M1–M6 的运行时分配：`TextBlock` 用 `makeUniqueNoThrow<uint8_t[]>` 单块 arena（每行一次，**混合字体行只多 `wordCount` 字节**，例：60 词一行 +60 B；OOM 只打 `TXB OOM` 不 abort）；`drawScaledCodepoint`/`getScaledCodepointMetrics`/`smallCapsRun`/`utf8UppercaseForSmallCaps` **零堆分配**（纯采样/纯映射，字形位图走既有 face 缓存，预算 128 KB–1 MB 且失败可降级）；`PageDropCap`/`PageBorderBox` 是固定结构体随页序列化；`computeDropCapLineBreaks` 原先每次返回一个小 `std::vector<size_t>`（逐行提取时每行一次堆分配），因上限固定为 3 行，已改为**固定容量 `DropCapBreaks`（4 槽）**，该路径现为零分配。结论：**排版里程碑没有新增无界/可抛的 PSRAM 分配**，冷启单开实测与合并前持平（见上一行） |

## 5. 尚未完成（不得据此宣告完成）

1. ~~内圆角数值~~ → **用户 2026-11-09 决定保持 0**；`PanelInsets`/主题接入保留，后续给一个像素值即可启用。
2. ~~带 CSS 边框/底色、small-caps、drop-cap 的书目视~~ → **已上屏验收，并抓出三处真缺陷（全部修复）**。
   样书：`exp/make_layout_showcase_epub.py` → `exp/layout-showcase.epub`；CSS 预检
   `bash exp/check_showcase_css.sh` 10/10；设备侧经 `exp/putfile.py`（`CMD:PUTFILE`，64 B 分块）上传，
   逐页截帧与 `PAGEDUMP`。验收中发现并修复：
   - **M4 边框泄漏到兄弟段落**：`.shaded` 的 `<div>` 关闭后，空的续接块仍带着它的 box，垂直合并又把
     box 从旧块继承给下一个 `<p>`，于是底纹盖住了整段后继正文。修法：空块复用容器样式时用
     `BlockStyle::withBoxFrom(incoming)` 只取**正在进入的容器**的 box；`layout_m4` 新增
     `testSiblingAfterContainerKeepsNoBox`（先红后绿）。
   - **M6 首字下沉向上侵入标题**：`PageDropCap` 存的是行基线，3× 字形向上抬约两行，压住标题。
     改为存**首行行顶**并新增 `GfxRenderer::drawScaledCodepointTop`（顶锚渲染）；`layout_m6` 断言更新。
   - **M5c 行内 small-caps 完全不生效，修好后又有基线错位**：通用行内标签的 StyleStackEntry 没有把
     `hasSmallCaps` 记下来（只有块级生效）；补上后 `drawTextRun` 又把 drawText 的"ascender 顶"当成
     `drawScaledCodepoint` 的基线，导致整段上移一行压住上一行。两处都修，`layout_m5b` 新增
     `testInlineSpanSmallCaps`（先红后绿）。
   上屏结果：2 px 实线框+浅灰底纹只包两段、单上边框/单底纹正确、`page-break-before` 从新页顶开始、
   `D` 占三行且文字绕排、`SMALL CAPS EXAMPLE` 为缩小大写且基线正确、跨页无孤行寡行。
   `SECTION_FILE_VERSION` 95→97（三次缓存失效：box 泄漏、cap 锚点、行内 small-caps 位）。
3. ~~短语查询实际命中~~ → **已设备验证**：经 `CMD:DICTSELECT testdict` 选中
   `exp/make_test_stardict.py` 生成的三词条 StarDict，`CMD:PHRASELOOKUP hello` 走
   `DictionaryWordSelectActivity` 的真实梯度（`Indexed 3 entries ... in 3 ms`）并弹出
   `hello: a greeting. (cpyos test dictionary)` 的释义页（截帧 `dict_hello.raw`）。该路径与选择
   胶囊共用 `startPhraseLookupWithQuery()`，不是旁路。
4. **C3 真机**：无硬件，仅构建。最终 HEAD 已复验 SUCCESS（69,768 B / 5,923,051 B，90.4%），见 §4 的 C3 行；ROM-libc 守卫用 `cp sdkconfig.default <pkg>/esp32c3/sdkconfig` 放行。
5. **Batch 3 余项**：设置分组（用户决定不做）、前端灯图标（ReadPico 无前灯）、clang-format 21（本机未装）。
   ~~`wasTapInRect` 迁移~~ → **已按"一致性 + 可验证"收口**，见 §4 的两行证据与下面的决定：
   - 27 处调用逐一核对：命中矩形与绘制矩形**同源**（游戏/头像/阅读统计用 `gameTouchActionRect`，
     ImageViewer 用 `sleepCoverActionRect`/`cpyBackRect`/`cpyPager*Rect`，且同一表达式同时喂给
     `GUI.drawActionButton`）；因此迁到 FreeInkUI 只移除旧桥接层，不改变几何一致性。
   - 保留 `wasTapInRect`（它是这些 1-bit 页面唯一的共享几何源，上游删除它的理由在 CPYOS 不成立）；
     改为只接受 `Rect`（`wasTapInRect(const Rect&)`），调用点把**画给用户的同一个矩形对象**传进来，
     参数错位这一类错误从此不可表达。
   - 真机可验证性由串口注入器提供（`CMD:TAP`），已覆盖两条路径：`wasTapInRect`（2048 新局/确认、
     推箱子关卡/选关）与 FreeInkUI 路由（弹出确认框吞掉开框那一次接触后，第二次点击生效）。

## 6. 维护方式

每完成一项，更新本文件的证据列；只有 §5 清空（或明确降级并获用户同意）才能宣告目标完成。
