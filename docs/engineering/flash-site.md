# 网页刷机：计划驱动、自动判定升级还是完整安装

适用：`site/flash/`（页面与刷写逻辑）、`scripts/install_plan.py`（发布侧计划生成）、
`scripts/build_cpyos_site.py`（站点构建时调用）。

## 1. 为什么不再是“勾选是否擦除”

旧页面用 esp-web-tools。它判断“设备上是不是同一个固件”的唯一来源是 **Improv over Serial**，
而 CPYOS 固件没有实现 Improv，所以它永远认为“无法识别”。在这个前提下：

| 清单 | esp-web-tools 的行为 |
|---|---|
| `new_install_prompt_erase: true` | 弹窗让用户勾“Erase device”（整片擦除） |
| `new_install_prompt_erase: false` | **不问，直接整片擦除**（`_startInstall(true)` → `eraseFlash()`） |

也就是说“从 CPYOS 升级”按钮会在用户不知情时抹掉 NVS（Wi-Fi 与全部设置）。0.8.7 之前发布的
`manifest-upgrade.json` 就是 `false`。

现在页面自己连接、自己读设备、自己决定，esp-web-tools 只作为手工刷写的清单格式保留
（`scripts/build_cpyos_release.py` 现在把所有清单的 `new_install_prompt_erase` 都设为 `true`，
并加 `new_install_improv_wait_time: 0` 以免空等 10 秒）。

## 2. 判定输入（全部只读，来自裸 flash）

刷机时设备在 ROM 下载模式，app 不运行，所以判定只能读 flash。读取由
`site/flash/reader.js` 完成：**一次只放 512 字节在途、逐包 ACK、最后比对 stub 的 16 字节 MD5**。
标准 esptool-js 的 `readFlash()` 用 4 KiB 包 + 1024 窗口并按长度提前返回，会把结尾的 MD5 帧留在
缓冲里；S31 上实测不稳定（本项目的 `readS31Flash` 记录）。所以这里自己实现。

| 区域 | 偏移 | 用途 |
|---|---|---|
| 分区表 | `0x8000` + 0x1000 | 布局指纹；槽位、spiffs 基址 |
| otadata | `0xE000` + 0x2000 | 活动槽、是否有未完成更新 |
| esp_app_desc | 每个槽 + `0x20` + 96 B | 固件名与版本（`+0x10` version、`+0x30` project） |
| 数据包与 PDF 引擎 | 计划里的偏移 + 文件长度 | 设备侧 `flash_md5sum` 与发布文件 MD5 是否逐字节相同 |

**otadata 的 CRC 约定是实测出来的，不是猜的**：对 `ota_seq` 的 4 个字节做反射 CRC-32、
初值 0、末尾异或 `0xFFFFFFFF`。`device/plus_full_backup.bin` 的 `seq=1` 记录给出
`0x4743989a`，测试里钉住了这个向量（`site/flash/__tests__/format.test.mjs`）。

`layoutKey` = sha256(`JSON.stringify(排序后的 [name,type,subtype,offset,size])`)。
JS（`site/flash/format.js`）与 Python（`scripts/install_plan.py`）必须算出一模一样的字符串；
`scripts/tests/test_install_plan.py` 用 Node 现场比对。

## 3. 判定规则（`site/flash/plan.js` 的 `decide`）

| 条件 | 动作 |
|---|---|
| 芯片 ID / Flash 容量与计划不符 | **拒绝**，说明是哪一个 |
| 安全启动或 Flash 加密 | **拒绝**（网页不可能完成） |
| 布局指纹一致 | **升级**：写计划的 `upgradeSlots`（两台都是两个槽），只写 MD5 与发布文件不同的数据包与 PDF 引擎 |
| 布局指纹不同 | **完整安装**：写计划里有的 bootloader/分区表/`boot_app0` + 两个槽 + 六个包 + PDF 引擎（Plus 发布不带 `boot_app0`，保留原厂启动记录） |
| 分区表读不到 | **完整安装**，并在卡片上说明“无法读取” |
| 某个区域算不出 MD5 | 该区域按“需要更新”处理（宁写不猜） |

刻意不提供的选项：**整片擦除**。它不可逆地抹掉数据分区 `spiffs+0x80000` 那 12 个出厂字节
（AGENTS §5 的红线），而完整安装已经能把设备恢复到干净可启动状态。破坏性选项只有
“清除设备设置”（NVS 清零；升级与安装都可勾选，默认不勾）。

版本号只用于提示（同版本重写、降级警告、未完成更新提醒），**不参与布局判断**——
0.8.2 只改版本串、0.8.4/0.8.5 只改打包，按版本猜布局必然误判。

**为什么数据包和引擎按 MD5 而不是按头部字段判断**：引擎头里的 `abi/hostApi/layoutKey`
只说明“兼容”，`engineRev` 才是版本新旧，`buildId` 每次重编都变；只看兼容字段会把一个
更旧的引擎当成“最新”。按整段 MD5 比较能同时覆盖“发布带了新引擎”“包体被改坏”“同版本重写”
三种情况，代价是每条目一次 `flash_md5sum`（设备自己算，只回 16 字节）。
**发布里带了新引擎，升级就会写它**；只有逐字节相同才跳过。

## 4. 计划文件（`downloads/<ver>/install-plan-<device>.json`）

由 `scripts/install_plan.py` 在 `build_cpyos_site.py` 里生成，输入全部来自发布资产：
分区表二进制、`manifest-install.json` 的 parts、固件镜像里的 `esp_app_desc`、
`readpico-packs.txt`（或 Plus 的 `data_manifest_plus.txt`）与文件本身。

关键字段：

```json
{
  "schema": 1, "device": "readpico", "chipId": 2, "chipName": "ESP32-S3",
  "flashBytes": 16777216, "version": "0.8.7",
  "target": {"version": "cpyos-0.8.7", "project": "cpyos"},
  "tableAddress": 32768, "otadataAddress": 57344,
  "nvs": {"offset": 36864, "size": 20480},
  "partitions": [ {"name": "app0", "type": 0, "subtype": 16, "offset": 65536, "size": 6291456}, ... ],
  "layoutKey": "92cf8e8878b88599…",
  "slots": [{"index": 0, "offset": 65536}, {"index": 1, "offset": 6356992}],
  "upgradeSlots": [0, 1],
  "parts": [
    {"role": "partition-table", "path": "readpico-partitions.bin", "offset": 32768, "size": 3072,
     "sha256": "…", "md5": "…"},
    {"role": "app", "slot": 0, "path": "readpico-firmware.bin", "offset": 65536, "size": 6036448,
     "sha256": "…", "md5": "…"},
    {"role": "app", "slot": 1, "path": "readpico-firmware.bin", "offset": 6356992, "size": 6036448,
     "sha256": "…", "md5": "…"},
    {"role": "pack", "name": "i18n", "path": "i18n_pack.dat", "offset": 15556608, "size": 354380,
     "sha256": "…", "md5": "…"},
    {"role": "pdf-engine", "path": "readpico-pdfmod.bin", "offset": 12648448, "size": 1929200,
     "sha256": "…", "md5": "…"}
  ]
}
```

（这段是从 **0.8.7 已发布资产**真跑 `install_plan.py` 得到的，不是设想出来的形状：12 个 part、
两个 app 槽共用一份 `readpico-firmware.bin`、`target.version` 就是 tag 串。）

规则：

* `role` 只有 `bootloader` / `partition-table` / `boot-app0` / `app` / `pdf-engine` / `pack`；
  `app` 必须带 `slot`，`pack` 必须带 `name`，每个 part 必须同时带 `sha256`（下载后校验）
  与 `md5`（与设备侧 `flash_md5sum` 对比，决定是否重写）。
* **一份固件写两个槽**是发布约定（`manifest-install.json` 只在 `0x10000` 放镜像），所以
  唯一性按 `(offset, path)` 判定，不能按 `path` 判定——按 path 判重会拒绝掉每一份真实清单。
  同一个地址被两个不同文件占用、或两段写入区间互相压头，都是硬错误（会话按计划顺序写，
  后一段会静默吃掉前一段的尾巴）。
* 所有 part 的 `offset + size ≤ flashBytes`；`app` 另查 **镜像不得超过该槽自身容量**
  （`check_sizes.py` 在真机构建里就是这么拦的），且必须落在该槽的偏移上。
* `esp_app_desc.version` 在出货镜像里是 git tag（`cpyos-0.8.7`），本地构建可能是
  `0.8.7-rp` 或带 `-dirty` 的 describe 串，所以 `versionRelation()` 允许一个字母前缀；
  只含数字的杂串（分支名、`202611`）必须继续判 `unknown`，不能凭空造出一个"降级"告警。
* 缺失任一数据包角色、包文件与清单大小/摘要不符、出现未知包文件名 → **站点构建失败**。
  这几个错误在设备上都只会表现为"某个功能悄悄没更新"。

Plus 的包在发布时带 `plus-` 前缀（0.8.3 的两个目标同名覆盖事故），计划直接引用发布名。

★ **计划 URL 必须先变成绝对地址**：`new URL('.', planUrl)` 的第二个参数不能是相对路径，
否则安装会先正常识别设备，等到准备下载分段时才抛
`Failed to construct 'URL': Invalid base URL`。页面用
`new URL('./downloads/<ver>/', document.baseURI)` 生成计划 URL，`browser.js` 的
`resolvePlanUrl()` 再兜底一次；`site/flash/__tests__/transport.test.mjs` 两个相对形式都钉住了。

## 5. 写入与自证（`site/flash/session.js`）

1. 下载每个 part（同一路径只下一份：两个 app 槽用的是同一个 6 MB 镜像），校验 size + SHA-256
   （与计划一致才写）；需要重写哪些区域已由第 3 节的 MD5 对比在确认前算好。
2. 一次 `writeFlash`（`eraseAll: false`，压缩）。
3. 逐 part 用设备端 `flashMd5sum` 与本地 MD5 比对。
4. 可选：NVS 写 0xFF 并读回校验。
5. 复核：分区表必须等于计划值（安装）或与写入前逐字节相同（升级）；计划带 `boot_app0` 时
   otadata 必须等于它，不带时（Plus）必须与写入前逐字节相同；升级时 otadata 必须未被改动。

任何一步失败都会先尝试复位再关闭端口；**失败后不会把设备留在 download 模式**（S31 有专门的
复位序列，S3 用 `loader.after('hard_reset')`）。

★ Web Serial 端口必须交给 esptool-js 的 `Transport`，**不能**用 `WebUSBSerialPort`。后者是
WebUSB/CH340 传输层，只有 open/read/write，没有 `connect()`/`readLoop()`；
`ESPLoader.openAndSync()` 的 `await this.transport.connect(...)` 会直接报
`this.transport.connect is not a function`。更糟的是 Plus 的 S31 首次握手失败时，回退到 S3
路径会把这个错误当成最终原因显示，掩盖真正的 S31 失败。`site/flash/__tests__/transport.test.mjs`
钉住了 S3/S31 两条传输层都有 `connect()`，并禁止 `browser.js` 再实例化 `WebUSBSerialPort`；
`connectAny()` 在两条路径都失败时必须同时报出两个原因。

★ **Plus 的安装计划没有 `boot-app0`**：它的发布资产只有分区表、应用与数据包，原厂 bootloader
和 otadata 保留。因此安装复核不能直接取 `role('boot-app0').path`——那会在全部写入完成后抛
TypeError；没有该 part 时必须断言 otadata **与写入前逐字节相同**。`session.test.mjs` 同时
钉住了“未改动通过”和“被意外改动必须失败”两个方向。

## 6. 页面文案与状态（`site/flash/page.js`）

连接后卡片只回答四个问题：设备是什么、当前固件是什么、目标版本是什么、会不会丢数据。
“开始写入 / 开始完整安装”是唯一的确认点；“清除设备设置”是一个默认不勾的复选框（两种动作都提供）。
取消只在写入开始前有效（写入中途断开只会导致重新连接，文案里明说）。

## 7. 回归与验证

```bash
# 纯逻辑 + 假 loader 驱动的写入序列（40 项，Node 自带 test runner）
node --test "site/flash/__tests__/*.test.mjs"

# 计划生成、跨语言一致性、发布资产一致性（17 项）与发版兼容门禁（6 项，含按设备选表）
python3 -m unittest scripts.tests.test_install_plan scripts.tests.test_flash_site_js \
  scripts.tests.test_release_compatibility

# 站点整体构建（含计划生成）
python3 scripts/build_cpyos_site.py --release-dir <release> --output /tmp/site
```

★ **上一条命令要用"上一版已发布资产"跑一次，不能只用测试夹具**。0.8.8 的三处形状错误
（每槽必须各有一个固件文件、按 `path` 判重、版本串必须是 `X.Y.Z-rp`）全部只在真实资产上现形，
当时 33 项 Node + 63 项宿主测试全绿：

```bash
python3 scripts/install_plan.py --release-dir <上一版发布目录> --out /tmp/plans
node --input-type=module -e '
import { validatePlan } from "./site/flash/plan.js";
import fs from "node:fs";
validatePlan(JSON.parse(fs.readFileSync("/tmp/plans/install-plan-readpico.json", "utf8")));
console.log("real plan accepted");'
```

**真机侧**：`repos/crossmux/exp/flash_plan_probe.py` 用同一份 `plan.js`/`format.js` 跑判定，
默认只读（读表/otadata/两个描述符 + 逐段 `verify-flash` 比字节）。加 `--write --confirm <动作>`
才按 `decide()` 给出的区域写入，写前拒绝任何压到 `spiffs+0x80000` 出厂字节的区间、拒绝在升级里
写引导/分区表/otadata，写完重读并要求全部 match 且两槽版本串等于计划目标。

**没有真机覆盖的部分**：S3 的 stub 上传与写入时序（浏览器路径需要人点击"连接"，脚本无法代跑）、
S31 的 ROM 解锁（沿用 0.8.0 起的同一段代码）、以及 512 字节读取在两种芯片上的实际吞吐。
上机验收时先看日志里的 `已连接…`、`分区布局`、`设备端 MD5` 与最终版本串。