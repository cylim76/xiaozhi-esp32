# 固件下载与烧录

历史校验构建为 **v2.6.0（`2e3462a`）**，对应 [源码提交](https://github.com/cylim76/xiaozhi-esp32/commit/2e3462a96efc177d2905dcc117586d52d26fcf4f)。

历史构建名为 `v2.6.0_bread-compact-wifi-lcd_2e3462a.zip`。核对时对应 [Release](https://github.com/cylim76/xiaozhi-esp32/releases/tag/v2.6.0-2e3462a) 无烧录包附件；如需当前固件，请按 [构建指南](../docs/DEVELOPMENT.md) 从目标提交生成。

| 项目 | 规格 |
| --- | --- |
| 固件板型 | `bread-compact-wifi-lcd` |
| 芯片 | ESP32-S3 |
| 内存 | 16 MB Flash、8 MB PSRAM |
| 烧录文件 | ZIP 内的 `merged-binary.bin` |
| 烧录起始地址 | `0x0` |

## 烧录

1. 下载并解压 ZIP，把 ESP32-S3 通过 USB 接到电脑。
2. 在烧录工具中选择设备的串口，将 `merged-binary.bin` 的起始地址设为 `0x0`。整包烧录会覆盖原有 Wi-Fi 等本机设置。
3. 使用命令行时，安装 `esptool` 并执行以下命令。将 `PORT` 换成实际串口，例如 `COM3` 或 `/dev/ttyACM0`。

   ```sh
   python -m esptool --chip esp32s3 --port PORT write-flash 0x0 merged-binary.bin
   ```

4. 烧录完成后重启机器人，按提示配网。连上家里的 Wi-Fi 后，在浏览器打开 `http://机器人IP` 进入聊天页。

ZIP SHA-256

```text
ed629825060a6d6687f9390b7c4c936d1c209bdc1db5a1c8809b4d4d7271e460
```
