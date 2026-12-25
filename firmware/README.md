# 固件下载与烧录

本项目只维护 **四键中韩双语触控版**。普通 ST7789 240×320 IPS 屏与同规格触摸屏使用同一份固件。未接 CST836U 时通过网页「设置 → 显示 → 打开虚拟触摸屏」操作，四个外接按键也可不装。先按[硬件说明](../docs/HARDWARE.md)确认供电、控制器、背光、SPI 接线及 GPIO8–14、17 无冲突。

从 [Build Boards](https://github.com/cylim76/xiaozhi-esp32/actions/workflows/build.yml) 选择目标提交的成功运行，下载名称含下方固件标识的测试件（保留 3 天）。也可以按照[开发指南](../docs/DEVELOPMENT.md)执行 `python scripts/build.py bread-compact-wifi-lcd --zip`。正式版本以 [Releases](https://github.com/cylim76/xiaozhi-esp32/releases) 实际附件为准。

| 项目 | 规格 |
| --- | --- |
| 板型目录 | `bread-compact-wifi-lcd` |
| 固件标识 | `bread-compact-wifi-lcd-zh-ko-wake-buttons-touch` |
| 芯片 | ESP32-S3 |
| 内存 | 16 MB Flash、8 MB PSRAM |
| 烧录文件 | ZIP 内的 `merged-binary.bin` |
| 烧录起始地址 | `0x0` |

## 整包烧录

已有四键双语触控固件无需因本次整理重刷。其他旧版本升级前请核对分区、固件标识并备份 Wi-Fi、唤醒、配对及其他本机配置，不要假设跨标识 OTA 兼容。以下步骤用于含 `merged-binary.bin` 的整包。需要按各段地址写入时，请使用[分段包说明](../docs/korean-wake-test.md)。

1. 下载并解压 ZIP，把 ESP32-S3 通过 USB 接到电脑。
2. 在烧录工具中选择设备的串口，将 `merged-binary.bin` 的起始地址设为 `0x0`。整包烧录会覆盖原有 Wi-Fi 等本机设置。
3. 使用命令行时，安装 `esptool` 并执行以下命令。将 `PORT` 换成实际串口，例如 `COM3` 或 `/dev/ttyACM0`。

   ```sh
   python -m esptool --chip esp32s3 --port PORT write-flash 0x0 merged-binary.bin
   ```

4. 烧录完成后重启机器人，按提示配网。连上家里的 Wi-Fi 后，在浏览器打开 `http://机器人IP` 进入聊天页。

## 历史校验记录（仅供追溯）

历史校验构建为 **v2.6.0（`2e3462a`）**，对应 [源码提交](https://github.com/cylim76/xiaozhi-esp32/commit/2e3462a96efc177d2905dcc117586d52d26fcf4f)。

历史构建名为 `v2.6.0_bread-compact-wifi-lcd_2e3462a.zip`。核对时对应 [Release](https://github.com/cylim76/xiaozhi-esp32/releases/tag/v2.6.0-2e3462a) 无烧录包附件；如需当前固件，请按 [构建指南](../docs/DEVELOPMENT.md) 从目标提交生成。

旧包 SHA-256，仅适用于上述历史构建

```text
ed629825060a6d6687f9390b7c4c936d1c209bdc1db5a1c8809b4d4d7271e460
```
