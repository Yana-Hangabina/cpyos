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
| 布局指纹不同 | **完整安装**：bootloader + 分区表 + `boot_app0` + 两个槽 + 六个包 + PDF 引擎 |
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
  "flashBytes": 16777216,
  "target": {"version": "0.8.7-rp", "project": "cpyos"},
  "tableAddress": 32768, "otadataAddress": 57344,
  "nvs": {"offset": 36864, "size": 20480},
  "partitions": [ {"name": "app0", "type": 0, "subtype": 16, "offset": 65536, "size": 6291456}, ... ],
  "layoutKey": "92cf8e88…",
  "slots": [{"index": 0, "offset": 65536}, {"index": 1, "offset": 6356992}],
  "upgradeSlots": [0, 1],
  "parts": [
    {"role": "partition-table", "path": "readpico-partitions.bin", "offset": 32768, "size": 4096, "sha256": "…"},
    {"role": "app", "slot": 0, "path": "readpico-firmware.bin", "offset": 65536, "size": 64, "sha256": "…"},
    {"role": "pack", "name": "i18n", "path": "i18n_pack.dat", "offset": 15556608, "size": 354379,
     "sha256": "…", "md5": "…"},
    {"role": "pdf-engine", "path": "readpico-pdfmod.bin", "offset": 12648448, "size": 1863304,
     "sha256": "…", "md5": "…"},
    …]
}
```

规则：

* `role` 只有 `bootloader` / `partition-table` / `boot-app0` / `app` / `pdf-engine` / `pack`；
  `app` 必须带 `slot`，`pack` 必须带 `name`，每个 part 必须同时带 `sha256`（下载后校验）
  与 `md5`（与设备侧 `flash_md5sum` 对比，决定是否重写）。
* 所有 part 的 `offset + size ≤ flashBytes`（页面和生成器各查一次）。
* 缺失任一数据包角色、包文件与清单大小/摘要不符、出现未知包文件名 → **站点构建失败**。
  这几个错误在设备上都只会表现为“某个功能悄悄没更新”。

Plus 的包在发布时带 `plus-` 前缀（0.8.3 的两个目标同名覆盖事故），计划直接引用发布名。

## 5. 写入与自证（`site/flash/session.js`）

1. 下载每个 part，校验 size + SHA-256（与计划一致才写）；需要重写哪些区域已由第 3 节的
   MD5 对比在确认前算好。
2. 一次 `writeFlash`（`eraseAll: false`，压缩）。
3. 逐 part 用设备端 `flashMd5sum` 与本地 MD5 比对。
4. 可选：NVS 写 0xFF 并读回校验。
5. 复核：分区表必须等于计划值（安装）或与写入前逐字节相同（升级）；安装时 otadata 必须等于
   `boot_app0`，升级时 otadata 必须未被改动。

任何一步失败都会先尝试复位再关闭端口；**失败后不会把设备留在 download 模式**（S31 有专门的
复位序列，S3 用 `loader.after('hard_reset')`）。

## 6. 页面文案与状态（`site/flash/page.js`）

连接后卡片只回答四个问题：设备是什么、当前固件是什么、目标版本是什么、会不会丢数据。
“开始写入 / 开始完整安装”是唯一的确认点；“清除设备设置”是一个默认不勾的复选框（两种动作都提供）。
取消只在写入开始前有效（写入中途断开只会导致重新连接，文案里明说）。

## 7. 回归与验证

```bash
# 纯逻辑 + 假 loader 驱动的写入序列（31 项，Node 自带 test runner）
node --test "site/flash/__tests__/*.test.mjs"

# 计划生成、跨语言一致性、发布资产一致性（12 项）
python3 -m unittest scripts.tests.test_install_plan scripts.tests.test_flash_site_js

# 站点整体构建（含计划生成）
python3 scripts/build_cpyos_site.py --release-dir <release> --output /tmp/site
```

**没有真机覆盖的部分**：S3 的 stub 上传与写入时序（复用 esp-web-tools 的既有路径）、
S31 的 ROM 解锁（沿用 0.8.0 起的同一段代码）、以及 512 字节读取在两种芯片上的实际吞吐。
上机验收时先看日志里的 `已连接…`、`分区布局`、`设备端 MD5` 与最终版本串。