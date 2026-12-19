# 机器人开发

机器人要求 ESP-IDF ≥ 6.0.1，推荐上游 `release/v6.1`，不使用网关的 5.5.4。芯片目标 `esp32s3`。ESP-SR 2.4.7 与 Wi‑Fi 组件范围以 [组件清单](../main/idf_component.yml) 为准；每次核对实际解析结果。依赖由 IDF Component Manager 解析。普通固件开发无需部署 MCP 或模型服务。

- Linux / Codex Cloud：按 [环境手册](CLOUD_ENVIRONMENT.md) 安装所需 target；在机器人终端 `source <IDF目录>/export.sh`。
- Windows：从 Espressif 安装对应 ESP-IDF release 和 S3 工具，使用相应 ESP-IDF PowerShell 或 Command Prompt。确认 `idf.py --version` 后，在项目根执行同样的 Python 命令；独立窗口使用网关 SDK。
- Build cache：`build.py` 会操作本地 `sdkconfig` 和构建状态；不同固件变体/SDK 使用不同工作树或独立工作区。恢复同一板型以前先确认目录里的 SDK/目标。对 SDK、依赖、分区变化做一次干净构建。

~~~sh
idf.py --version
python scripts/build.py --list-boards
python -m unittest discover -s scripts/tests -v
python scripts/build.py bread-compact-wifi-lcd --name bread-compact-wifi-lcd
~~~

脚本生成的 ZIP 和 merged image 见 [发布指南](releasing.md) 与 [固件说明](../firmware/README.md)。韩语实验和构建命令见 [韩语测试文档](korean-wake-test.md)。实际发布、OTA、串口监视与烧录参见 [DEPLOYMENT](DEPLOYMENT.md)。

## LCD 快捷设置

以下命令按硬件与唤醒需求选一条。原版和原四键双语版支持新界面与网页，无需占用触控引脚。后两条启用 [独立 I²C 触控](HARDWARE.md)，沿用现有板型和分区。检查实际 `sdkconfig` 中的 `CONFIG_ROBOT_I2C_TOUCH`、`CONFIG_ROBOT_CONTROL_BUTTONS` 和 `CONFIG_BILINGUAL_WAKE_WORD`。

~~~sh
python scripts/build.py bread-compact-wifi-lcd --language zh-CN --name bread-compact-wifi-lcd
python scripts/build.py bread-compact-wifi-lcd --language zh-CN -c config.zh-ko-wake-test.json --name bread-compact-wifi-lcd-zh-ko-wake-buttons-test
python scripts/build.py bread-compact-wifi-lcd --language zh-CN -c config.touch.json --name bread-compact-wifi-lcd-touch
python scripts/build.py bread-compact-wifi-lcd --language zh-CN -c config.touch.json --name bread-compact-wifi-lcd-zh-ko-wake-buttons-touch
~~~

触控配置文件在 [config.touch.json](../main/boards/bread-compact-wifi-lcd/config.touch.json)。刷入时确保字库资源与应用匹配。仅更新应用且沿用旧资源可能仍显示旧字号。主机模拟及实机清单见 [测试](TESTING.md)。
