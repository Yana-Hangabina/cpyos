# Read Pico 失联恢复（本机型没有 BOOT/RESET 键）

## 症状分级

| 症状 | 含义 | 处理 |
|---|---|---|
| USB 仍枚举为 `USB JTAG/serial debug unit`（`ioreg -p IOUSB` 可见，序列号正常），但 **esptool 报 `Failed to connect … No serial data received`**，串口读 8 s **0 行** | ROM 在，但既不进下载模式也不跑固件（通常是一次刷写被中断/挤掉之后残留的状态） | **断电**：拔插 USB（等 ≥2 s），或长按电源键关机再短按开机。本机型唯一手段。 |
| esptool 能连、串口有 `Starting CrossPoint version …` | 固件在跑，只是没在动 | 正常；用 `CMD:HOME` / `CMD:NET` 确认响应 |
| 串口有输出但反复重启（`Rebooting`/`Guru`） | 固件崩溃循环 | 读最后一段日志；必要时用设备内 SD 固件更新或整片备份回滚 |
| USB 不枚举 | 更底层（供电/线/PMU） | 换线换口；长按电源关机再开 |

## 为什么会进这个状态（2026-11-21 实测）

一次刷写**在写 flash 期间**被另一个进程打开同一串口挤掉，esptool 中断，随后设备就落到
“USB 在、ROM 不答、固件不跑”。**不是砖**：断电即恢复，app/分区表都没坏。

判据与预防（已工程化）：
- 刷写成败**只数日志里的 `Hash of data verified.`（app0+app1+pdfmod = 3）**，不看退出码；
- 任何串口工具（`pdf_shot`、矩阵、复现脚本）在 `esptool` 在跑时**拒绝开串口**；链条启动时也拒绝与它们并发。

## 恢复后第一件事

```bash
bash exp/pdf_verify_round.sh      # 数满 3 个 Hash → repro → 两张卡 → 完整矩阵
```
若设备上的镜像与当前源码不同，这一步会先刷三镜像再验证，不需要手工拼 esptool 参数。

## 不要做的事

- 不要 `erase_flash`，不要写 bootloader / 分区表 / otadata / nvs；
- 不要在刷写还没结束（日志里还没出现 3 个 `Hash of data verified.`）时打开任何串口工具；
- 不要把“进程退出”当作“刷写完成”（父 shell 退出 ≠ esptool 退出）。
