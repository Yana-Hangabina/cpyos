# e4plus 迁移到 PlatformIO 的可行性与测试方案（2026-11-24 提案，未实施）

> 状态：**调研完成，未改代码**。本文回答"把 e4plus 的 ESP-IDF 端口迁到 PlatformIO 构建"能否落实、
> 怎么落实、怎么测，以及迁移后能消掉多少与 readpico 不一致的代码。
>
> 关系：本文**取代** `2026-11-23-upstream-58-sync-and-e4plus.md` §4 的结论
> "保留 IDF 端口、不迁移构建体系"。当时的前提是"迁移＝重写 `ports/metalio_plus` 约 58k 行"；
> 本轮重新核对后这个前提**不成立**：上游已经用 PlatformIO 构建同一块 S31 板并进了 CI，
> 我们的 58k 行里约一半是可以直接换成 PIO 库的第三方拷贝，另一半是上游没有的 Plus 专属功能，
> 不需要重写，只需要隔离。

## 0. 结论先行（TL;DR）

1. **可行，且上游已把工具链跑通**：pioarduino `61.04.00-RC1` 自带 `esp32-s31-coreboard-1` 板定义，
   使用 Arduino-ESP32 `4.0.0-RC1` + RISC-V GCC `15.2.0`；上游 CI 的 `build_s31` job 已构建、打包并跑
   板级契约测试。本机 PlatformIO Core **6.2.0** 正好满足其 `>=6.2.0` 要求。
2. **但不是"新增一个 env"就完事**。有 5 个硬阻塞：两套启动入口（`app_main` vs `setup/loop`）、
   Arduino API 兼容层（6.2k 行）、板级身份（我们在假扮 Read Pico）、S31 显示后端（我们的 SDK
   epdiy 没有 S31 支持）、以及 17 个 IDF 组件在 PIO 下的打包方式。
3. **推荐 T3 分阶段**：
   - **P0** 可行性 spike（不碰产品树）；
   - **P1** PIO 共享应用壳（先让 `src/main.cpp` + 共享库跑起来）；
   - **P2** 板级/显示收敛（真正的"一套代码"，消除 fake board 与 53 处逃生口）；
   - **P3** Plus 专属功能迁到 PIO（音频/4G/相机/语音/PDF/ELF/Web/CloudZao）；
   - **P4** 切换并冻结 IDF 构建。
4. **收益是实打实的**：P2 完成后可删除约 **6.2k 行通用 Arduino 仿真层**（保留约 0.9k 行
   Plus 网络/I2C 后端，供 4G 双模与单一 I2C 主使用）+ **4k 行重复 HAL + 约 12k 行
   第三方拷贝**（JPEGDEC/PNGdec/AnimatedGIF/QRCode/ArduinoJson/PubSubClient 都换成 readpico
   已在用的同一份 PIO 库），Plus 变成 `pio run -e metalio_plus` 的普通目标，和 readpico
   共用同一个 `src/`、同一套宿主测试、同一套板级能力宏。
5. **最大风险不是工具链，是显示栈与 SDK 补丁**：我们的 `d9a1304c-local.patch` 有 3,992 行，
   直接升到上游 `c77ef90` 需要 rebase；而 Plus 的 4-bit SD/40 MHz、分带刷新、局部清理等
   已验证行为不能为了"统一"而丢掉。因此建议**先保留我们的显示后端，把 SDK 的 Plus 板级支持
   以增量方式回移**（方案 O2），不要一次性换 SDK。
6. **工期**：P0 1–2 天；P1 4–7 天；P2 5–10 天；P3 10–18 天（含音频/4G/相机，不含等模块）；
   P4 1–2 天。**只做 P0+P1（构建层统一）约 1–1.5 周；做完 P2 才叫"一套代码"，累计约 2–4 周；
   全功能累计约 3–6 周。**
7. **设备边界**：e4plus 单元归另一个 agent，本文的 P0–P2 只做**构建 + 宿主 + 静态**；
   真机刷写必须单独协调窗口，且**只写非活动 app 槽**，不碰 bootloader/NVS/分区表。

## 1. 已核实的事实（不是推断）

### 1.1 上游 PlatformIO/S31 路径

| 项 | 事实 | 证据 |
|---|---|---|
| 平台包 | `platform-espressif32.zip` **1,791,042 B**，解包 20.9 MB | GitHub Release `pioarduino/platform-espressif32@61.04.00-RC1` |
| 板定义 | `boards/esp32-s31-coreboard-1.json` **1,235 B**，`mcu=esp32s31`、16 MB Flash、OPI PSRAM、320 MHz、`memory_type=qio_opi` | 已解包核对 |
| 框架/工具链 | Arduino-ESP32 **4.0.0-RC1**；`toolchain-riscv32-esp` **15.2.0** | `platform.json` |
| 主机要求 | PlatformIO **>=6.2.0**；本机 6.2.0 | `platform.json` engines |
| bootloader 偏移 | pioarduino 的 `espidf.py:3052` 对 `esp32s31` 固定 **0x2000** | 已读 builder |
| 组件管理器 | Arduino 构建也会跑 IDF Component Manager | `espidf.py:979` |
| 上游 env | `metalio_eink4_plus_hardware`：board、`mcu=esp32s31`、`qio_opi`、`-flto=auto`、`-DFREEINK_DEVICE_METALIO_EINK4_PLUS=1`、`FREEINK_BLE_STACK_S31`、NimBLE `--wrap`、`CROSSMUX_UI_PROFILE_HIGH_DPI`、TinyUSB 裁剪 | 上游 `platformio.ini` 第 814–861 行 |
| 上游 CI | `hardware-ci.yml` 的 `build_s31` 构建 `metalio_eink4_plus_nightly`、打包并 `sha256sum` 校验；**commit `27d54817` 的 Hardware CI 已 success（run 44925919287）** | GitHub Actions |
| 板级契约测试 | `scripts/tests/test_metalio_eink4_plus.py`：env 结构、板标签、SDK 宿主测试 | 上游仓 |
| SDK Plus 支持 | `freeink-sdk@c77ef90` 新增 `libs/hardware/MetalioPlusBoard`、`BoardConfig` 的 `METALIO_EINK4_PLUS` profile、FT6336U 触摸队列、SD 1-bit/20 MHz、电量/充电/RTC/IMU/前光/震动/关机 | 已 sparse-checkout 核对 |
| 上游未实现 | **BH1098G 蓝牙音频、4G 模组、摄像头**（原文是 "Not supported yet"，不是硬件限制；详见 §8） | 上游 `docs/metalio-eink4-plus-support.md` |
| 硬件验收 | 上游称已在真机验证显示方向/可读性、触摸翻页、睡眠唤醒、BLE 翻页器、SD 挂载与弹出 | 同上 |

### 1.2 我们当前的 e4plus 端口

| 项 | 现状 | 证据 |
|---|---|---|
| 构建 | 独立 ESP-IDF 6.1 工程，`idf.py --preview set-target esp32s31` | `ports/metalio_plus/CMakeLists.txt` |
| 组件 | **17 个** `idf_component_register` 组件 | `components/*/CMakeLists.txt` |
| 启动 | `main/main.c` 的 `app_main`（357 行）+ 板级自检/看门狗/SD 健康/I2C 扫描 | `ports/metalio_plus/main/main.c` |
| 应用层 | 用 CMake glob 把共享 `src/activities/**` 等编进来，**15 条 `list(FILTER ... EXCLUDE ...)`** | `components/cpyos_app/CMakeLists.txt` |
| Arduino 兼容层 | **6,243 行**（`compat/Arduino.h`、`WiFi`、`WebServer`、`Wire`、`Preferences`、`MD5Builder`、`base64` 等） | `components/cpyos_ui/compat` |
| 板级 HAL | **约 3,986 行**（`HalDisplay/HalStorage/HalGPIO/HalPowerManager/HalClock/HalSystem` + WiFi/WebServer） | `components/cpyos_ui` |
| 板级身份 | `components/cpyos_ui/CMakeLists.txt` 里 **`FREEINK_DEVICE_READPICO=1`**（假扮 readpico）；`FirmwareBoardTag.cpp` 没有 Plus 分支，镜像标签是 `readpico` | 已核对 |
| 共享代码逃生口 | `CROSSPOINT_PLUS_PORT` / `CPYOS_PLUS_BOARD_PROFILE` 共 **53 处**；`ActivityManager.cpp` 占 27 处 | grep |
| 显示后端 | 端口自带 vendor epdiy 拷贝（`cpyos_metalio_bsp/vendor/board/display`，含 S31 `lcd_driver.c`）；**我们的 SDK epdiy（d9a1304c）没有 S31 支持** | 已比对 |
| 第三方拷贝 | `imgcodecs`（9.5k 行，JPEGDEC/PNGdec/AnimatedGIF）、`qrcode`、`ArduinoJson`、`pubsubclient`、`uzlib_lib`、`expat_lib` | 组件清单 |
| SDK patch | `patches/freeink-sdk/d9a1304c-local.patch` **3,992 行 / 196,512 B**；`freeink-sdk` 是**未初始化的 gitlink + 打过补丁的工作树** | `patches/freeink-sdk/README.md` |
| 分区 | `partitions_plus_ota.csv` 与 readpico 相同：app0/app1 各 **0x660000 (6.375 MiB)**，spiffs 0xCD0000/0x320000 | 文件 |
| 镜像 | 全功能 shell **6,088,592 B**，槽内剩余 **596,080 B（8.9%）** | `ports/metalio_plus/README.md` |
| 4-bit SD | 端口用 **4-bit/40 MHz**（已在本机验证）；上游明确写"同型号 4-bit 写测试失败，保持 1-bit/20 MHz" | 双方文档 |
| Plus 专属功能 | 音频、4G、摄像头、AI 语音、PDF XIP、ELF 插件、原生 Web/WebDAV/Calibre/WS 上传、CloudZao OTA/资源绑定 | 端口 README/组件 |

### 1.3 为什么不能只加一个 env

1. **入口不同**：共享代码是 Arduino `setup()/loop()`（`src/main.cpp`），端口是 `app_main()`。
   直接加 env 会得到两个入口、两套初始化顺序。
2. **API 层不同**：共享 `src/` 依赖 Arduino API；IDF 端口靠 6.2k 行 `compat/` 假装。PIO 下这些
   兼容层必须删掉（否则与真实 Arduino 头冲突），而不是照搬。
3. **板级身份不同**：我们假扮 `FREEINK_DEVICE_READPICO`，`FirmwareBoardTag` 会写 `readpico`；
   PIO 目标必须变成 `FREEINK_DEVICE_METALIO_EINK4_PLUS` / `metalio_eink4_plus`。
   这不是改一行：53 处 `CROSSPOINT_PLUS_PORT` 和 27 处 `ActivityManager` 分支都挂在假身份上。
4. **显示栈不同**：readpico 用 SDK `EpdiyLcd`（S3），Plus 用端口自带的 vendor epdiy（S31）。
   "一套代码"要么把 S31 后端并进 SDK，要么把端口后端做成 PIO 库；不能两边各写一份 HAL。
5. **组件打包不同**：17 个 IDF 组件里有 Kconfig（`elf_loader`）、`EMBED_FILES`（声音）、
   托管依赖（TinyUSB/WS/cJSON/Opus）；PIO 的 Arduino 构建默认只编 `src/` + `lib_deps`，
   不会自动把这些 `idf_component_register` 编进来。

## 2. 目标态：一套代码的边界

### 2.1 分层

```
共享层（两个目标同一份源码，同一份宿主测试）
  src/  lib/  freeink-sdk/libs/**            ← 阅读、设置、书架、EPUB、UI、网络、字体
  src/main.cpp + board hooks                 ← 唯一入口
板级层（设备差异只允许出现在这里）
  BoardConfig 的 METALIO_EINK4_PLUS profile  ← 引脚、能力、触摸/电源/前光/IMU/RTC
  EpdiyLcd + MetalioPlusBoard                ← 显示/电源轨（S31 LCD 后端）
  PIO env 的 build_flags/custom_sdkconfig    ← PSRAM/CPU/BT/TLS/分区
Plus 专属层（上游没有、我们保留，但隔离）
  ports/metalio_plus/platform/**             ← 音频、4G、相机、语音、CloudZao、ELF、Web transfer、PDF
```

### 2.2 能力宏（替代板名分支）

| 宏 | 用途 | 谁定义 |
|---|---|---|
| `FREEINK_DEVICE_METALIO_EINK4_PLUS=1` | 板级身份、板表、SDK 驱动选择 | PIO env |
| `FREEINK_CAP_TOUCH` / `FREEINK_CAP_HAPTIC` / `FREEINK_CAP_FRONTLIGHT` | 能力开关（现有体系） | BoardConfig |
| `CROSSPOINT_CAP_4BIT_SD`（新） | 4-bit/40 MHz SD 路径 | Plus env |
| `CPYOS_FEATURE_{WEB,PDF,ELF_PLUGINS,VOICE,CELLULAR,CAMERA,CLOUDZAO}`（新） | Plus 专属功能 | Plus env |
| `CROSSPOINT_PLUS_PORT` | **迁移完成后删除**；不应再出现在共享 `src/lib` | — |

### 2.3 收敛的量化目标

| 项 | 迁移前 | P2 后目标 |
|---|---:|---:|
| Arduino 兼容层 | 6,243 行 | **通用 Arduino 仿真 0**；保留 Plus 网络/I2C 后端约 0.9k 行（4G 双模与单一 I2C 主所需，见 §8.3） |
| 重复板级 HAL | ~3,986 行 | ≤1,000（只留音频/4G/相机等上游没有的驱动） |
| 第三方拷贝（imgcodecs/qrcode/ArduinoJson/pubsubclient） | ~12,000 行 | **0**（改用 readpico 的 PIO 库） |
| 共享代码里的 Plus 逃生口 | 53 处 | **0**（改能力宏） |
| CMake `list(FILTER ...)` 排除 | 15 条 | **0**（PIO 自动扫描） |
| 启动入口 | 2 个 | **1 个** |
| 板标签 | 假 `readpico` | `metalio_eink4_plus` |
| 构建命令 | `idf.py` + 独立工程 | `pio run -e metalio_plus` |
| Plus 专属功能 | 混在组件里 | `ports/metalio_plus/platform`，功能宏隔离 |

## 3. 三种方案

| | T1 全量上游替换 | **T2 PIO + 现 HAL** | **T3 分阶段（推荐）** |
|---|---|---|---|
| 做法 | SDK 升 `c77ef90` + 上游 BSP + 删除端口实现 | 加 PIO env，端口 HAL/BSP 原样打成 PIO 库 | 先 T2，再逐块把板级换成 SDK/共享实现 |
| 代码收敛 | 最高 | 中（只删 compat/glob） | 高（分阶段达到 T1 的 80%） |
| 显示行为风险 | 高（换 epdiy/波形） | 低（保留现后端） | 中（每块单独验证） |
| SDK patch 风险 | 高（3,992 行 rebase） | 无 | 可控（先增量回移，不整包升） |
| 工期 | 20–35 天，一次性暴露 | 6–9 天 | 15–27 天，逐段可回滚 |
| 适合 | 确定要跟上游同栈 | 只想要一个构建命令 | 既要一套代码又要保住已验证行为 |

**推荐 T3。** 理由：本项目最贵的资产是"真机已验证"的显示/电源/SD 行为；T1 会在一次构建里
同时换工具链、换 epdiy、换板级驱动，出问题无法归因。T3 把"构建统一"和"代码收敛"分开，
每一步都有独立门禁。

## 4. 分阶段落实方案

### P0 可行性 spike（1–2 天，不碰产品树）

1. 在 `/tmp` 用上游 `27d54817` 的干净检出，按上游文档：
   ```bash
   export PLATFORMIO_CORE_DIR=/tmp/pio_s31_spike
   export PLATFORMIO_BUILD_DIR=.pio/build-s31-spike
   pio run -e metalio_eink4_plus
   ```
2. 记录并归档：
   - 下载量/磁盘占用、首次/增量构建时间；
   - `esp_app_desc`（project/version）、镜像大小、静态 RAM；
   - `.pio/build/<env>/flasher_args.json`：bootloader **0x2000**、partition **0x8000**、app **0x10000**；
   - `sdkconfig`：`CONFIG_IDF_TARGET=esp32s31`、PSRAM OPI、320 MHz、tick、console；
   - `Serial` 实际映射（CDC vs HWCDC）与 `CMD:` 输入是否可用。
3. 运行上游契约测试：
   ```bash
   python3 -m unittest discover -s scripts/tests -p test_metalio_eink4_plus.py
   ```
4. **门禁**：构建 SUCCESS + 契约测试通过 + flasher 偏移与板 JSON 正确。**不刷机。**
5. 产出：`artifacts/e4plus-pio-spike/`（日志、镜像、flasher_args、尺寸）；本文追加实测数字。

### P1 PIO 共享应用壳（4–7 天）

目标：用 PIO 编出"当前端口同等功能"的镜像，先不追求删除端口 HAL。

1. **新增 env**（草案，最终以 spike 结果为准）：
   ```ini
   [metalio_plus_hardware]
   extends = base
   platform = https://github.com/pioarduino/platform-espressif32/releases/download/61.04.00-RC1/platform-espressif32.zip
   board = esp32-s31-coreboard-1
   board_build.mcu = esp32s31
   board_build.flash_mode = qio
   board_build.arduino.memory_type = qio_opi
   board_build.partitions = ports/metalio_plus/partitions_plus_ota.csv
   build_unflags = ${base.build_unflags} -std=gnu23
   extra_scripts =
     pre:ports/metalio_plus/scripts/pio_s31_env.py
     pre:ports/metalio_plus/scripts/pio_s31_nimble.py
     pre:scripts/gen_i18n.py
     pre:scripts/build_web_pack.py
     pre:scripts/git_branch.py
     post:ports/metalio_plus/scripts/pio_s31_trim_tinyusb.py
   lib_deps =
     ${base.lib_deps}
     MetalioPlusPlatform=symlink://ports/metalio_plus/platform
   build_flags =
     ${base.build_flags}
     -DFREEINK_DEVICE_METALIO_EINK4_PLUS=1
     -DBOARD_HAS_PSRAM
     -DCROSSMUX_UI_PROFILE_HIGH_DPI=1
     -DCROSSPOINT_SYSTEM_FONT_PACK=1
     -DCROSSPOINT_I18N_PACK=1
     -DCROSSPOINT_CAP_SOUND_FEEDBACK=1
     -DCROSSPOINT_CAP_4BIT_SD=1
   custom_sdkconfig =
     CONFIG_SPIRAM=y
     CONFIG_SPIRAM_MODE_OCT=y
     CONFIG_SPIRAM_SPEED_200M=y
     CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_320=y
     CONFIG_FREERTOS_HZ=1000
     CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y
     CONFIG_TINYUSB_MSC_ENABLED=y
     CONFIG_BT_ENABLED=y
     CONFIG_BT_NIMBLE_ENABLED=y
     CONFIG_ELF_LOADER=y
     CONFIG_ESP_TLS_INSECURE=y
     CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y
     CONFIG_MBEDTLS_HARDWARE_AES=n
     CONFIG_MBEDTLS_HARDWARE_SHA=n
     CONFIG_FATFS_LFN_HEAP=y
     CONFIG_FATFS_API_ENCODING_UTF_8=y
   ```
   ★ 不要用板定义默认的 `default_16MB.csv`；必须用我们的 `partitions_plus_ota.csv`，
   否则数据包偏移和 OTA 槽全变。
2. **入口收敛**：让共享 `src/main.cpp` 成为唯一入口；把 `main.c` 的 Plus 板级逻辑
   （boot watchdog、SD 健康、I2C 扫描、触摸初始化、面板自检）移到
   `ports/metalio_plus/platform`，通过**通用 board hooks**（`beforeSetup/afterSetup/beforeLoop`）
   挂接。hooks 是共享层的小增量，所有板子受益。
3. **组件 PIO 化**（按依赖顺序）：
   - 直接换成 `lib_deps`：JPEGDEC/PNGdec/AnimatedGIF/QRCode/ArduinoJson/PubSubClient/WebSockets；
   - 保留为 PIO 库：`cpyos_metalio_bsp`、`cpyos_cellular`、`iot_eth`、`elf_loader`、`uart_uhci`；
   - `EMBED_FILES`（声音/字体）改用 `board_build.embed_files`，符号名按 PIO 的路径规则核对；
   - `elf_loader` 的 Kconfig 改成 `-D`/`custom_sdkconfig`，并核对 `esp_elf` 符号来源。
4. **删除兼容层**：用真实 Arduino 4 头编译；保留确实缺失的 shim（例如 `SecureClient_port`、
   wolfSSL 分配器）并加注释，其余删除。
5. **门禁**：
   - `pio run -e metalio_plus` SUCCESS；`esp_app_desc` 正确；镜像 ≤ 0x660000 且余量 ≥192 KiB；
   - `flasher_args.json` 的 bootloader/partition/app 偏移正确；
   - `scripts/verify_port_features.py` 的 marker 全在；`nm` 里有 `ActivityManager`/`CpyTheme`/`Reader`；
   - 宿主：`ports/metalio_plus/scripts/run_host_tests.sh` + 上游 S31 契约测试 + 共享回归；
   - readpico 构建 + soak 36/36（确认共享改动无回归）。
6. **回滚**：只新增 env/文件；删 env 即回到 IDF。

### P2 板级/显示收敛（5–10 天，真正的"一套代码"）

1. **板级身份**：
   - `FirmwareBoardTag.cpp` 增加 `FREEINK_DEVICE_METALIO_EINK4_PLUS → "metalio_eink4_plus"`；
   - 删除 `FREEINK_DEVICE_READPICO=1` 假扮，改真实板宏；
   - About/OTA/固件校验/崩溃页的板名随之正确；补一条静态测试防回退。
2. **共享逃生口清零**：
   - `ActivityManager` 的 27 处 `CROSSPOINT_PORT_MINIMAL_APPS` 改为按能力/功能宏（完整 shell
     不再"最小应用"）；网络壳的 `PlusTransferActivity` 改成共享注册点（与 readpico 的
     `CrossPointWebServerActivity` 同一接口）；
   - `SettingsList.h` 的 6 处改用能力宏；
   - `GfxRenderer`/WebBrowser/Frontlight 的 4 处改能力宏；
   - 新增 `scripts/tests/test_plus_macro_hygiene.py`：共享 `src/lib` 里出现
     `CROSSPOINT_PLUS_PORT` 或 `FREEINK_DEVICE_METALIO_EINK4_PLUS` 直接失败（板级层除外）。
3. **板级驱动收敛（二选一，先在 P2 设计评审定）**：
   - **O2（推荐先做）**：把上游 `MetalioPlusBoard` + `BoardConfig` 的 Plus profile + 触摸队列 +
     电源/电量/前光/RTC/IMU 以**增量补丁**回移到我们的 `d9a1304c` 工作树，保留我们已 patch 的
     epdiy（S3 readpico 行为不变）；S31 LCD 后端仍用端口 vendor epdiy，但收进
     `EpdiyLcd` 的 board 分支，形成单一显示接口。代价：仍需维护一个 SDK 补丁分支。
   - **O1（后续）**：SDK 升 `c77ef90`，采用上游 epdiy + Plus board；先把 3,992 行补丁拆成
     6 个特性补丁（CKV/水波纹/分带与窗口/轨道/SD/SecureClient），逐个 rebase。只有在 O2
     稳定且上游 epdiy 覆盖我们的刷新特性后才做。
4. **4-bit SD**：保持 Plus 的 4-bit/40 MHz 作为 `CROSSPOINT_CAP_4BIT_SD`；补一次大文件写压力
   与 MSC 测试；若出现上游报告的写失败，回退 1-bit/20 MHz 只改一个 profile 常量，不改共享代码。
5. **门禁**：
   - 两个目标都构建 SUCCESS；共享头文件/宏矩阵测试通过；
   - Plus 镜像里没有 `readpico` 板标签；readpico 镜像里没有 `metalio_eink4_plus` 标签；
   - `nm` 证明端口 HAL 只剩 Plus 专属驱动；`strings` 证明显示/触摸/电源路径进了镜像；
   - 显示/电源/SD 的 Plus 真机验收（协调 e4plus 所有者）。

### P3 Plus 专属功能迁移（10–18 天，按价值排序；不含等待 4G/相机模块）

| 功能 | 迁移方式 | 验收 |
|---|---|---|
| ELF 插件运行时 | PIO 库 + `CPYOS_FEATURE_ELF_PLUGINS` | 载入 hello/game ELF，失败可回退 |
| 原生 Web/WebDAV/Calibre/WS 上传 | PIO 库 + 共享注册点 | WebDAV 冒烟 11/11、Calibre、WS 上传 |
| PDF XIP-SD | PIO 库 + 共享阅读器入口 | 300 页/加密 PDF、书签、引擎安装 |
| 音频（扬声器/麦克风） | 保留 `plus_audio.c`，PIO 库包装；`CPYOS_FEATURE_AUDIO` | 已真机验证；PIO 下重验 UART/I2S/功放/轨道 |
| 4G（NT26/UART-Ethernet） | 保留 `uart_eth_modem` + `iot_eth` + Plus 网络后端；`CPYOS_FEATURE_CELLULAR` | 需模块：attach/DHCP/TLS、Wi-Fi/4G 切换、音频断电重连 |
| 相机（GC2145 DVP） | 保留 `plus_camera.c`；显示后端提供总线挂起/恢复；`CPYOS_FEATURE_CAMERA` | 需模块：拍照、面板恢复后全刷、无并发推屏 |
| AI 语音 / 蓝牙音频 | 保留 voice client + Opus/WebSocket；`CPYOS_FEATURE_VOICE` | 需耳机/服务端：hello、上行/下行、16k 转换 |
| CloudZao OTA/资源绑定 | PIO 库 + 共享 OTA 钩子 | 查询/安装/回滚、绑定状态 |
| USB MSC | 复用 SDK 的 `UsbMassStorage` | 主机挂载/弹出/重挂载 |

每个功能独立开关、独立尺寸记账；超预算时优先把游戏/相机/语音做成 ELF 插件（我们有运行时），
不要去动分区表或数据包偏移。

### P4 切换与清账（1–2 天）

1. `metalio_plus` 成为产品 env；CI/夜间/CloudZao 发布改用它；IDF 构建保留一个发布周期作为回滚。
2. 删除 `components/cpyos_ui`、`components/cpyos_app` 的 glob 聚合与 `compat/`；
   `ports/metalio_plus` 只留平台驱动/专属功能。
3. 更新 README / `docs/engineering/metalio-eink4-plus.md` / AGENTS；
   `scripts/check_target_isolation.py` 增加 PIO env 检查（platform/board/mcu/partitions）。
4. 添加 CI 作业：`metalio_plus` + `readpico` + `readpico_nosource` + 契约测试 + 宏卫生测试。

## 5. 测试方案

### 5.1 主机 / 构建 / 静态

| 层 | 命令 | 判据 |
|---|---|---|
| 构建 | `pio run -e metalio_plus` | `[SUCCESS]`；日志无 error |
| 目标隔离 | `python3 scripts/check_target_isolation.py --target e4plus` | 新 PIO 检查通过；读 fallback 时也通过 |
| 镜像身份 | 解析 `.pio/build/metalio_plus/firmware.bin` 的 `esp_app_desc` | target=esp32s31、project/version 正确、无 `-dirty`（发布） |
| 板标签 | `strings`/`nm` + `FirmwareBoardTag` 测试 | Plus 镜像 = `metalio_eink4_plus`；readpico 不含 Plus 标签 |
| 分区/偏移 | 读 `flasher_args.json` + `partitions_plus_ota.csv` | bootloader 0x2000、partition 0x8000、app 0x10000、双 0x660000 |
| 尺寸 | `xtensa/riscv size` + 脚本 | ≤0x660000，余量 ≥192 KiB（P1）/ ≥128 KiB（P3） |
| 功能存在 | `verify_port_features.py` markers | 每个 shell 功能 marker 都在 |
| 宏卫生 | 新 `test_plus_macro_hygiene.py` | 共享层无板名/端口逃生口 |
| 宿主 | `ports/metalio_plus/scripts/run_host_tests.sh` | 全绿 |
| 上游契约 | `test_metalio_eink4_plus.py` | 全绿 |
| 共享回归 | 现有宿主套件（M2–M6、changed_band、line_mask、band_policy、waterturn…） | 全绿 |
| readpico | `pio run -e readpico`、`refresh_soak.py` | SUCCESS + 36/36 |

新增静态测试建议：
- `scripts/tests/test_metalio_plus_pio.py`：env 字段、板 JSON、partitions、bootloader、镜像 desc、
  尺寸、marker、板标签。
- `scripts/tests/test_plus_macro_hygiene.py`：共享层禁用板名/端口宏。
- `scripts/tests/test_image_board_tags.py`：两个镜像的板标签互斥。

### 5.2 构建矩阵

| env | 用途 | 门禁 |
|---|---|---|
| `metalio_plus`（PIO，dev） | 产品开发 | P1 起每批构建 |
| `metalio_plus_nightly` | 发布/OTA | P4 起 |
| `readpico` / `readpico_nightly` / `readpico_nosource` | 共享回归 | 每批构建 |
| `default`（C3） | 共享编译检查 | 触及共享头时 |

### 5.3 e4plus 真机验收（需所有者协调；只写非活动槽）

1. 启动 `0.7.0-...-e4p`、板标签 `metalio_eink4_plus`、0 `[ERR]`、内部 RAM/PSRAM 基线。
2. 显示：方向、16 级文字、Full/Half/Fast、分带/窗口/局部清理、翻页效果、轨道空闲、无横向条纹。
3. 输入：触摸点按/滑动/双指、边框键、震动、前光。
4. SD：挂载、4-bit 40 MHz 大文件读写、MSC 挂载/弹出/重挂载、睡眠停放。
5. 网络：Wi-Fi 连接、TLS、EPUB/受保护 EPUB 下载、`PS_NONE`/11b/g/n/15 dBm 策略。
6. BLE 翻页器；Wi-Fi 共存。
7. 睡眠/唤醒/关机；`wake.log`；PMU 事件。
8. OTA：CloudZao 查询、写非活动槽、重启版本、回滚。
9. 数据包：i18n 33 语言、拼音、断词、emoji、core 字体；语言切换。
10. Plus 专属：PDF、ELF 插件、Web/WebDAV/Calibre/WS、4G/相机/语音（若保留）。
11. 共享阅读：晋江/微信读书、排版、字典、批注。

### 5.4 回滚

- 每个阶段独立提交；P1 对共享层只允许**新增** board hooks/能力宏，P1/P2 的板级实现都放
  `ports/metalio_plus/platform`，删 env/库即回到 IDF 构建。
- IDF 构建保留到 P4 后一个发布周期；镜像存 `artifacts/`。
- 升级 SDK 前把 `freeink-sdk/` 整目录快照到 `artifacts/freeink-sdk-<pin>-patched/`；
  **绝不 `git submodule update --init`**（会覆盖补丁工作树）。
- 只为 app 槽刷写；不写 bootloader/NVS/分区表。

## 6. 风险与缓解

| # | 风险 | 影响 | 缓解 |
|---|---|---|---|
| R1 | SDK patch 与上游 Plus 支持冲突（3,992 行） | 高 | 先 O2 增量回移；不做整包 rebase |
| R2 | 换 epdiy/波形导致显示回归 | 高 | T3 保留现显示后端；O1 只在单独验证后 |
| R3 | Arduino 4 core 使镜像超 6.375 MiB | 高 | P0 实测；LTO/选择性 core/ELF 插件；必要时砍功能 |
| R4 | 4-bit SD 与上游 1-bit 结论冲突 | 中 | 保留 4-bit，压测；失败回 1-bit 单常量 |
| R5 | 音频/4G/相机上游未实现（不是不可行，见 §8） | 中 | 保留 IDF 驱动，PIO 库包装；功能宏隔离；按音频→4G→相机顺序 |
| R6 | `Serial` 映射/CDC 与主机工具不一致 | 中 | P0 实测；必要时显式 HWCDC |
| R7 | GCC 15/C23、NimBLE、TinyUSB 裁剪 | 中 | 用上游三个 pre/post 脚本；构建门禁 |
| R8 | 17 个 IDF 组件的 PIO 打包 | 中 | 先做完 P1 的组件清单；Kconfig 转宏 |
| R9 | 双平台/工具链占磁盘（约 3–5 GB） | 中 | 独立 `PLATFORMIO_CORE_DIR`；`df` + 清理；不同时构建 |
| R10 | e4plus 归他人，无法随时真机验证 | 中 | P0–P2 只做构建/宿主；刷机窗口单独约 |

## 7. 需要拍板

- **D1 目标层级**：只做 T2（构建统一，~1.5 周）还是 T3（构建 + 代码收敛，~2–3.5 周）？
- **D2 SDK 路线**：先 O2（回移 Plus 板级到 d9a1304c，推荐）还是直接 O1（升 c77ef90 + rebase）？
- **D3 首版 PIO 镜像范围**：先核心阅读（reader/shelf/settings/EPUB），还是一次到位全 shell？
- **D4 尺寸超限策略**：LTO/砍功能，还是把游戏/相机/语音做成 ELF 插件？
- **D5 e4plus 刷机窗口**：由谁、何时、刷哪个槽；是否允许写非活动槽做 A/B？
- **D6 回滚周期**：IDF 构建保留几个发布版本？
- **D7 4G 双模后端**：保留 Plus 网络后端 shim（推荐，~0.9k 行），还是引入 `NetworkBackend`
  抽象并改 305 处 `WiFi.`（会影响 readpico）？

## 8. 音频 / 4G / 摄像头：上游是"没做"，不是"做不了"

### 8.1 结论

- 三项都**不是硬件或 Arduino/PIO 框架的能力边界**。上游文档的原话是
  "Not supported yet"（尚未支持），上游 SDK 里没有对应驱动；板级头文件仍然把共享电源轨和
  引脚标出来，**没有禁用**它们。
- 我们自己的 IDF 端口已经给出可参考实现：
  - **音频**：`plus_audio.c` 746 行，**2026-11-14 真机验证**（mode ready、6,400 帧写出、mic RMS 95）。
  - **4G**：`uart_eth_modem.cc` + `PlusCellular.cc` 2,101 行，已编进 shell；本机**无 4G 模块**，
    未真机验证。
  - **相机**：`plus_camera.c` 604 行，已编进 shell；本机**无相机模块**，未真机验证。
- PlatformIO 目标所需的底层，在 **Arduino-ESP32 4.0.0-RC1 的 `esp32s31-libs` 预编译包**里
  都已实际核对到（解包 + `nm`）：
  - `libesp_driver_uart.a`：`uhci_new_controller` / `uhci_start_receive_continuous` /
    `uhci_receive` / `uhci_transmit`（4G 的 UHCI 传输）
  - `libesp_driver_i2s.a`：`i2s_new_channel`（音频）
  - `libesp_driver_cam.a`：`esp_cam_ctlr_dvp_start_clock` / `esp_cam_ctlr_dvp_deinit`（相机）
  - `libesp_driver_jpeg.a`：`jpeg_encoder_process`（相机硬件 JPEG）
  - `libesp_pm.a` / `libesp_netif.a` / `libesp_eth.a`（4G 的 PM、netif）
- 真正的阻塞是**集成**，不是驱动能力：I2C 单主、共享电源轨、4G 与 Wi-Fi 的网络后端、
  相机与面板共用 LCD_CAM。

### 8.2 逐项技术核对

| 项 | 硬件接口（已核对） | 我们的参考实现 | 上游 | PIO/Arduino 可用性 | 集成难点 | 真机状态 | 结论 / 工作量 |
|---|---|---|---|---|---|---|---|
| 音频 BH1098G | UART1 115200（TX39/RX38，AT `AT+RX=2`→`AT+MODE=1`）；I2S **slave** 16 kHz 32-bit 立体声（BCLK42/WS43/DOUT44/DIN45）；功放 TCA P0.4；P1.4 电源轨 | `plus_audio.c` 746 行 | 无 Plus 音频；上游 `docs/metalio-audio.md` 是 **Metalio E-Ink 4（S3）** 的另一套引脚，且写着 "Physical validation is pending" | UART/I2S/GPIO 全部在 Arduino 4 的 S31 库里 | ① I2C 锁统一；② P1.4 断电复位会切断 4G；③ I2S DMA 与 Wi-Fi 抢内部 RAM；④ UART1/I2S0 不能被 Arduino 初始化占用 | **扬声器/麦克风已验证** | **可做，最容易**；2–3 天 + 真机复验 |
| 4G NT26 | UART2 2 Mbaud（TX58/RX59，MRDY60/SRDY3）+ UHCI DMA；自带 `esp_netif` + DHCP | `uart_eth_modem.cc` 1,881 行 + `PlusCellular.cc` 220 行；`iot_eth` 0.1.0 vendored | 无 | `uhci_*` 在 `libesp_driver_uart.a`；`esp_pm`/`esp_netif` 在 S31 库；`iot_eth` 已 vendor | ① 共享代码有 **305 处 `WiFi.`**；② 默认 netif/DNS 与 Wi-Fi 并存；③ PM/浅睡与 modem 唤醒；④ 无模块时只能编译/链接验证 | **编译进 shell，未真机**（本机无模块） | **驱动可做；主要工作量在网络后端**；4–7 天 + 模块 |
| 相机 GC2145 | DVP 8-bit：D0=46…D7=53、PCLK54、MCLK55、VSYNC56、HREF57；SCCB 0x3C 在 I2C1；硬件 JPEG | `plus_camera.c` 604 行；显式 `bus_hold_low`/`bus_restore` | 无 | `esp_cam_ctlr_dvp_*` 在 `libesp_driver_cam.a`；`jpeg_encoder_*` 在 `libesp_driver_jpeg.a` | ① **与 EPD 共用 LCD_CAM**，必须挂起面板总线→拍照→恢复→全刷；② P0.5 屏/相机共用电源；③ 显示后端必须暴露挂起/恢复 | **编译进 shell，未真机**（本机无相机） | **可做，但最依赖显示后端**；O2 几乎现成，O1 需加 SDK 钩子；5–8 天 + 模块 |

### 8.3 为什么说"不是做不了"

1. **音频没有 ESP 蓝牙协议栈依赖**：BH1098G 自己负责蓝牙链路，ESP 只通过 UART AT 把它切到
   mode 1，再用 I2S 喂 PCM。Arduino 4 的 S31 库里 UART/I2S/GPIO 齐全，没有缺失的中间件。
   我们已经在真机上验证过 mode ready 和 PCM 读写。
2. **4G 不是 USB 模块**：它是 UART2 + UHCI 的帧协议，自带 netif/DHCP。因此与 USB MSC、
   USB Serial/JTAG、TinyUSB 裁剪**没有冲突**；`uhci_*` 符号就在 Arduino 的
   `libesp_driver_uart.a` 里。驱动层可原样搬。
3. **相机的低层驱动是 IDF 6.1 的标准组件**：`esp_cam_ctlr_dvp` 和 `jpeg_encode` 都在
   Arduino 4 的 S31 预编译库里。真正需要补的是**显示后端的挂起/恢复接口**，不是相机驱动。
   我们的 vendor epdiy 已经有 `epd_board_..._bus_hold_low()` / `bus_restore()`，这是一个
   可移植的参考实现；上游 `EpdiyLcd` 已有 `epd_lcd_deinit` / `boardDeinit` /
   `epdiyLcdDeepSleep`，缺的是一对"保留高层状态的总线挂起/恢复"公开方法。

### 8.4 共同约束（必须在设计里解决，但不是不可行）

1. **I2C 只能有一个主**：音频、相机 SCCB、触摸、TPS/TCA、电量/RTC/IMU 都在 I2C1。
   现在端口用 vendor `metalio_i2c1`，上游 SDK 用 `Wire`/`I2cBusLock`。迁移时必须二选一，
   不能两套锁并存；建议保留一个 **Plus I2C 桥**（把 Arduino `Wire` 路由到 vendor 锁，或反之）。
   这也是 §2.3 里"保留约 0.9k 行后端"的一部分（`Wire.cpp` 96 行 + `Wire.h` 42 行）。
2. **电源轨顺序**：P1.4 同时供 4G/BT 音频/功放；音频初始化会断电复位，**必然切断 4G**。
   端口已有 `plus_audio_prepare_rail_cycle()` / `plus_audio_rail_cycle_done()` 让 4G 先停、
   后后台重连；迁到上游板级时改成 `metalioplus::setOutput(PIN_RADIO_POWER, …)` 并保留这两个钩子。
   P0.5 屏/相机共用、P1.2 触摸/4G 共用，顺序必须集中到 board profile。
3. **网络双模**：共享代码有 **305 处 `WiFi.`**（45 个文件）。当前 `compat/WiFi.cpp` 620 行
   已经实现了"Wi-Fi 或 4G"的同一 API。迁移时有两个选择：
   - **推荐**：保留为 Plus 网络后端（含 `WiFiClient`/`WiFiClientSecure`），不当作通用 Arduino
     仿真删除；代价约 0.9k 行，但 4G 立刻可用，也不动 readpico。
   - 或者引入 `NetworkBackend` 抽象并改 305 处调用；工程量大、会影响 readpico，不建议本轮做。
4. **显示总线**：相机与面板共用 LCD_CAM，不能并发。相机会话必须：
   持渲染锁 → 等在飞扫描结束 → 挂起面板总线 → 相机初始化/拍照 → 恢复面板 → **FULL 重刷**。
   这条契约已经写在 `plus_camera.h`；迁移时把它接到所选显示后端即可。
5. **内存/DMA**：I2S DMA、JPEG 编码器、UHCI、Opus 都抢内部 DMA 块。端口已有
   `plus_audio_release_i2s()`、lean Wi-Fi 配置、PSRAM 拍照缓冲等缓解手段；PIO 下要保留，
   并用功能宏分开构建，避免一次全开把 596 KB 余量吃光。
6. **浅睡的既有约束**：上游文档明确说 pioarduino 61.04 RC1 上浅睡会损坏 PSRAM 帧缓冲
   （厂商固件有 S31 PSRAM 时钟交接补丁）；我们的 IDF 端口已有可用的浅睡。迁 PIO 后，
   4G 唤醒/相机电源策略需要重验，**但这不影响三者在醒着时的功能**。
7. **验证硬件**：本机没有 4G 模块和相机模块，音频已验证。没有模块时只能做到
   "编译 + 链接 + 宿主 + 静态 marker"，不能宣称真机可用；这属于验证条件，不是技术不可行。

### 8.5 建议

- 把三项从"上游不支持 = 跳过"改成 **"上游未实现 = 我们的 Plus 专属功能（P3）"**，
  按 **音频 → 4G → 相机** 的顺序推进：音频已验证、风险最低；4G 驱动现成但先定网络后端；
  相机最后做，因为它依赖显示后端的挂起/恢复。
- 每项一个 `CPYOS_FEATURE_*` 开关、独立尺寸记账、独立 marker；无模块的功能可以做
  "无硬件构建 + 宿主 + 静态"门禁，等有模块的单元再补真机项。
- 因为 4G 双模，`compat` 的删除目标要精确成：**通用 Arduino 仿真删掉，保留 Plus 网络/I2C
  后端 shim**；不要为了"0 行 compat"去改 305 处 `WiFi.`。

## 9. 不在本轮范围

- readpico 从 55.03.311/Arduino 3.3 升到 61.04/Arduino 4（另一场迁移）。
- proportional UI（已决定只作参考）。
- 上游整包 merge / 升级 freeink-sdk pin（除非 D2 选 O1）。
- 改分区表、数据包偏移、发布体系（`cpyos-plus-*`/CloudZao 保持不变）。
- 未经协调刷写 e4plus。

---

**附：本机已完成的只读核对（2026-11-24）**

- 下载并解包 `61.04.00-RC1` 平台包：板 JSON 存在，字段如上；未安装到 `~/.platformio`。
- sparse-checkout `freeink-sdk@c77ef90`：`MetalioPlusBoard`、BoardConfig Plus profile、
  InputManager 触摸队列、文档均已读取；未改动 `repos/crossmux/freeink-sdk`。
- 读取上游 `platformio.ini`、`hardware-ci.yml`、`test_metalio_eink4_plus.py`、
  `docs/engineering/metalio-eink4-plus.md`。
- 统计本树：17 组件、15 条 FILTER、6,243 行 compat、3,986 行 HAL、53 处端口宏、
  shell 6,088,592 B / 槽余 596,080 B。
- 解包 Arduino-ESP32 **4.0.0-RC1 的 `esp32s31-libs`**（87,471,492 B zip）并用 RISC-V `nm` 核对：
  `libesp_driver_uart.a` 有 `uhci_new_controller`/`uhci_start_receive_continuous`/…；
  `libesp_driver_cam.a` 有 `esp_cam_ctlr_dvp_start_clock`/`…_deinit`；
  `libesp_driver_jpeg.a` 有 `jpeg_encoder_process`；`libesp_driver_i2s.a` 有 `i2s_new_channel`；
  `libesp_pm.a`/`libesp_netif.a`/`libesp_eth.a` 均在。**这是 §8 判定"底层可用"的直接证据。**
- 本机 e4plus 单元：音频已于 2026-11-14 真机验证；4G 模块与相机模块**不在位**，
  因此 4G/相机只能做到编译/链接/宿主/静态验证。
- 未构建 S31（P0 才做）、未刷任何设备、未改产品树。
