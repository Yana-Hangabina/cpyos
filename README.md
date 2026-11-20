# 脆皮鸭 CPYOS

面向 **Read Pico（小纸 Pico，RDP-G01-W）** 墨水屏的阅读系统，基于 [CrossMux](https://github.com/0x1abin/crossmux) 开发。

官网与网页刷机：<https://yana-hangabina.github.io/cpyos/><br>
发布、完整安装包与校验和：<https://github.com/Yana-Hangabina/cpyos/releases>

## 这是什么

CPYOS 只面向 Read Pico，目标是让这块 4.7 英寸墨水屏能舒服地读中文网络小说、本地书和网页。

它在 CrossMux 的基础上做了这些事：

- 重做界面，首页、书架、找书、我的和阅读器按墨水屏重新排版；
- 内置晋江文学城客户端和网页阅读；
- 统一中文字体、拼音输入、断词和 emoji 回退；
- 针对这块面板做局部刷新、抗锯齿和翻页效果；
- 提供设备内 OTA 与网页刷机。

> **Metalio E-INK4 Plus（4.7″，ESP32-S31，1216×684 并口墨水屏）是实验性移植：尚未实机验证，也没有预编译包。**
> 独立的 ESP-IDF 6.1 工程在 `ports/metalio_plus/`：显示（E0470A14-AF / GC16）、
> TPS65185/TCA9555、FT6336U、4-bit SD、BQ27220 电量计与 PCF8563 RTC 已链接；提供四种构建——
> 纯 BSP、bring-up 状态页（`CPYOS_UI_PROBE=1`）、**端到端阅读 demo**（`CPYOS_READER_DEMO=1`：
> SD 扫描 → EPUB 解析 → 排版 → 上屏，触摸/盖板键翻页与跨章），以及 **完整 CPYOS Activity 壳**
> （`CPYOS_SHELL_DEMO=1`：首页/书架/设置/应用/阅读器/文件浏览/睡眠，主题、字体、i18n、
> 真实 `esp_wifi` + `esp_tls`）。16 级文字与窗口局部刷新已实现，但**全部未经实机验证**。
> 受 app0 7.19 MiB 限制，目前只编 EN+ZH、CJK 共用 12pt 字面，游戏/AirPage/PixelSwitch 与
> 网页服务/Calibre 页面不编入；**OTA 发布通道、USB MSC、BLE 尚未移植**（受保护 EPUB 与字体扩展已接入）。
> 它使用另一套 SoC 与显示/电源拓扑，不在本项目的预编译目标内。源码树中的 `metalio_eink4`
> 环境对应的是 3.97″ 的 Metalio E-Ink 4（ESP32-S3 + SSD1677 SPI），与 Plus 不是同一台设备。
> **请勿把 Read Pico 固件刷到 Plus 上。** 移植分析见
> [`docs/engineering/metalio-eink4-plus.md`](docs/engineering/metalio-eink4-plus.md)。

## 相对 CrossMux 上游的新增与改进

### 界面与交互

- 首页只保留上次读到、最近阅读、近 7 天阅读和晋江更新；书库、找书、我的共用底部导航。
- 设置按分类子页组织；应用统一收进「我的 → 工具」，不再有单独的旧应用页。
- 阅读器使用单行标题栏，进度百分比放在页脚波浪条上，正文多出一行高度。
- 弹窗、等待卡、消息卡、Toast 和底部抽屉统一为同一套表面；弹窗打开时底层页面变淡，而不是压暗。
- 书籍封面使用 8-bit 灰阶缩略图，主界面之间切换不再整屏闪烁。

### 晋江文学城

- 书架、发现与榜单、书籍 / 作者 / 高级搜索（中文关键词按 GBK 发送）、收藏夹管理。
- 章节列表窗口化与跳章、章节购买（价格确认 + 6 位支付密码）、未购章占位与重试。
- 免费章节和已购买的 VIP 章节都可以缓存、离线阅读并同步进度。
- 段评与章评：读取、点赞、回复、发表段评；段评正文可离线缓存，并支持前台阅读时后台预取。
- 「作者有话说」随正文缓存；阅读进度双向同步；书架追更快照；读到末页可继续下载新章。
- 成品 EPUB 与章节缓存使用设备绑定密钥加密。

### 网页阅读

输入网址后抓取网页并提取正文，按当前阅读字号重新排版。支持页面内链接、翻页、页面菜单、书签和访问历史；中文页面自动识别 GBK / GB18030 / UTF-16，HTTPS 与明文 HTTP 都可打开。不支持 JavaScript、表单和图片。

### 中文与字体

- 一套覆盖 8,105 个通用规范汉字 + GB2312 的可缩放中文字体，界面、书名、晋江与正文共用。
- 界面字号与阅读字号分开设置（阅读 10–40pt，按屏幕尺寸自动收窄；固定 .cpfont 只列自带字号，并在两端提供一个内置字体档）；生僻字可放 SD 卡完整字体。
- 离线拼音书名搜索与连续拼音输入；11 种语言断词按需加载。
- 内置部分 emoji 字形；Wi-Fi 名称、书名和正文里的常见 emoji 不再显示方框。
- 可选扩展字体包（完整 Emoji、扩展中文、多语言文字）按需下载到 SD 卡，缺字时自动提示；字体不占固件空间。

### 墨水屏显示与翻页

- 16 级文字与界面抗锯齿；列带局部刷新与局部残影清理。
- 水波纹翻页（移植自 kiikoread，按本机内存调整）与 DU 快速翻页。
- 异步推屏、前向预绘、整页扫描看门狗、状态栏时钟局部刷新、屏幕修复。
- 倾斜 / 摇晃体感翻页。

### 系统与连接

- 设备内 OTA（优先 GitHub、失败自动换镜像 + 双 app 槽升级清单）、SD 卡固件更新。
- 数据分区按需加载：拼音、断词、语言包、网页资源、emoji。
- 33 种界面语言；崩溃报告页记录重启原因与上次启动阶段。
- 可选 U 盘模式、浏览器传书与设置、WebDAV、OPDS、Calibre 无线（沿用 CrossMux）。

## 安装

预编译包**只面向 Read Pico**。**不要**把这里的固件刷到 Metalio E-INK4 Plus 或其它 ESP32 设备上：Plus 使用 ESP32-S31，分区表、面板接口和电源拓扑都不同。第一次安装前先做整片 16 MiB 备份，并把备份放到另一台机器上：

```bash
python -m esptool --chip esp32s3 read_flash 0x0 0x1000000 readpico-backup.bin
```

然后用桌面版 Chrome 或 Edge 打开[官网刷机页](https://yana-hangabina.github.io/cpyos/#install)：

- **首次安装 / 恢复**：从出厂固件或 CrossMux 1.6.5 切换时使用，会重建分区表；
- **从 CPYOS 升级**：已经在跑 CPYOS 的设备使用，保留设置和数据分区。

设备内 OTA 在 **设置 → 系统 → 检查更新**。OTA 只写非活动的 app 槽和需要更新的数据包，不动 SD 卡、书库和设置。

**0.2.1 及更早版本**的设备 OTA 清单在 GitHub Pages，部分网络无法访问，请先用官网网页刷机升级一次。

设备 OTA 会同时更新 app 与数据包；只有分区表或包格式发生破坏性变化时，才需要完整安装或网页刷机。完整包的偏移量、校验和与手动命令见包内 `FLASH.md` 和 `SHA256SUMS`。

### PDF / XIP 构建（本分支）

带 MuPDF 引擎的构建使用独立的 `pdfmod` 分区，分区表与普通固件**不同**：
app0 5.5 MiB、app1 5.375 MiB、`pdfmod` 1.875 MiB（普通固件是 6.375 MiB 双槽）。
因此在普通固件与 PDF/XIP 固件之间切换时：

- **必须使用「首次安装 / 恢复」完整刷写**（网页刷机，或 `python3 scripts/flash_pdf_xip.py --first-install`），
  不能使用设备内 OTA，也不能点网页上的「从 CPYOS 升级」——布局不同，app1/数据分区会重叠。
- **更新 PDF 引擎不需要刷机**：设置 → **PDF 引擎**（与「应用」「WiFi 网络」「日期与时间」同一列表，
  仅 XIP 构建有这一行）→ **检查更新**。设备会静默连接已保存的
  Wi-Fi、取引擎清单、下载，并在**擦写之前**校验大小、SHA-256 与「这份引擎是否配当前固件」，
  三项都对才写 `pdfmod` 分区；SD 卡、书库与设置都不受影响，下载过程显示真实进度且可取消。
- 没有网络时的兜底：把 `pdfmod.bin` 拷到 TF 卡根目录，同一菜单选「从 /pdfmod.bin 安装？」。
- 三种提示都是**保护**而不是故障：「SD 卡无 /pdfmod.bin」、
  「引擎与固件不匹配」（那份引擎是按另一版固件的符号地址链接的）、以及正开着 PDF 时拒绝安装
  （不能替换正在执行的引擎）。
- 上述「检查更新」依赖维护者把引擎清单与二进制发布到站点（配方见
  `docs/engineering/pdf-xip.md`）；未发布时该菜单只会报无法获取列表。
- 刷机侧：PDF 引擎是单独的 `build/pdfmod.bin`，`scripts/flash_pdf_xip.py --pdfmod-only`
  只重写引擎、不动 app；`--first-install/--full` 会**先读设备真实的分区表**，如果这次改表会把
  数据分区挪位就直接拒绝（否则设备照常启动、而拼音/断词/语言包/web/emoji 全部静默失效）。
- app 本身一旦改动，模块必须按新固件重建并一起刷入（模块按 app 的绝对符号地址链接）。
- 文本页按 EPUB 阅读器设置重排（字体、字号、页边距、行距、段距、首行缩进、对齐）；
  开启断词后英文长词按读音断行并带行尾连字符。图片、表格与多栏页保留位图渲染；
  图片页会自动裁掉白边并按阅读器页边距等比适配。
- 加密 PDF 会在设备上弹出密码键盘；密码只留在内存中，不写 SD、不写日志。
  书签、批注和高亮会保存在书的缓存目录，PDF 自带目录会出现在阅读器 Contents 面板。
- 阅读器工具栏的「排版」打开文字设置；面板切换只重绘 chrome，不再每次重排页面。
  长按文本可选中文字并使用与 EPUB 阅读器相同的动作栏创建高亮或批注。
- 依赖外部 CMap 的中文 PDF 需要先把 CMaps 放到 SD 的 `/.crosspoint/cmaps`。

## 从源码构建

需要 PlatformIO Core、Python 3 和 Git。`freeink-sdk` 是固定提交的子模块，显示相关补丁放在 `patches/`：

```bash
git clone --recursive https://github.com/Yana-Hangabina/cpyos.git
cd cpyos
git submodule update --init --recursive

bash patches/freeink-sdk/apply.sh
python3 scripts/patch_pioarduino_cache.py --prepare-platform

# 构建 Read Pico
pio run -e readpico

# 生成数据分区内容
python3 scripts/gen_i18n.py lib/I18n/translations lib/I18n/ --strip-unused
python3 scripts/build_web_pack.py
python3 scripts/generate_hyphenation_db.py
python3 scripts/generate_pinyin_db.py /path/to/pypinyin-0.55.0-py2.py3-none-any.whl
python3 scripts/generate_data_manifest.py
```

构建成功的判据是日志里出现 `[SUCCESS]`，并且镜像的 `esp_app_desc.project_name` 是 `crossmux` 或 `cpyos`（不是 `arduino-lib-builder`）。

桌面模拟器：

```bash
pio run -e simulator_readpico -t run_simulator
```

## 参与开发

- 默认分支是 `cpyos`；`main` 只镜像上游，不放 CPYOS 提交。
- 功能改动请从 `cpyos` 切分支，构建通过后再合并。
- 不要提交账号 / Cookie / 抓包正文或设备截图。
- 问题反馈请附设备型号、CPYOS 版本、复现步骤和脱敏后的串口日志。

同步上游：

```bash
git remote add upstream https://github.com/0x1abin/crossmux.git
git fetch upstream
git switch main
git merge --ff-only upstream/main
git switch cpyos
git merge main
```

## 致谢

- **CrossMux**、**CrossPoint Reader**、**Inx**、**cpr-vcodex**、**diy-esp32-epub-reader**：上游固件、界面与 EPUB 阅读的早期探索。
- **kiikoread（read-pico-reader）**：水波纹翻页、TEXTTURN 提前回浅、gamma 覆盖表、离线拼音搜索与输入、摇晃翻页判定。
- Noto Sans CJK / Source Han Sans、FreeType、pypinyin、Lucide 与断词词典作者。

## 许可证

CPYOS 原创代码与官方固件采用 [CPYOS Project License 1.0](./LICENSE)：源码可见、仅限个人非商业使用、禁止商用；晋江组件源码不公开，官方固件可包含其二进制。第三方组件保留各自许可（MIT / Apache-2.0 / LGPL-3.0 / OFL / AGPL 等），详见 [THIRD_PARTY_NOTICES.md](./THIRD_PARTY_NOTICES.md)。上游 MIT 代码（CrossMux / CrossPoint 等）仍可按其原始 MIT 许可使用；本许可不改变第三方组件的原有授权。晋江支持声明见 [NOTICE-JJWXC.md](./NOTICE-JJWXC.md)。

此前已按 MIT 发布的版本仍按其发布时的许可；本许可适用于 2026-11-06 及之后发布的版本。

## 免责声明

这是**非官方固件**，与 MindReset、晋江文学城、微信读书均无隶属关系。晋江与微信读书使用的是非公开接口，可能随时变化。设备流量经过 TLS，但客户端不校验服务器证书与主机名，请只在可信网络中使用。刷机有风险，第一次安装前务必保留整片备份。
