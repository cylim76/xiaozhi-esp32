# 机器人开发

机器人要求 ESP-IDF ≥ 6.0.1，推荐上游 `release/v6.1`，不使用网关的 5.5.4。芯片目标 `esp32s3`。ESP-SR 2.4.7 与 Wi‑Fi 组件范围以 [组件清单](../main/idf_component.yml) 为准；每次核对实际解析结果。依赖由 IDF Component Manager 解析。普通固件开发无需部署 MCP 或模型服务。

- Linux / Codex Cloud：按 [环境手册](CLOUD_ENVIRONMENT.md) 安装所需 target；在机器人终端 `source <IDF目录>/export.sh`。
- Windows：从 Espressif 安装对应 ESP-IDF release 和 S3 工具，使用相应 ESP-IDF PowerShell 或 Command Prompt。确认 `idf.py --version` 后，在项目根执行同样的 Python 命令；独立窗口使用网关 SDK。
- Build cache：`build.py` 会操作本地 `sdkconfig` 和构建状态；不同固件变体/SDK 使用不同工作树或独立工作区。恢复同一板型以前先确认目录里的 SDK/目标。对 SDK、依赖、分区变化做一次干净构建。

~~~sh
idf.py --version
python scripts/build.py --list-boards
python -m unittest discover -s scripts/tests -v
python scripts/build.py bread-compact-wifi-lcd --zip
~~~

执行上述命令后，整包在 `releases/v<版本>_bread-compact-wifi-lcd-zh-ko-wake-buttons-touch.zip`。ZIP 和 merged image 见 [发布指南](releasing.md) 与 [固件说明](../firmware/README.md)。韩语实验和构建命令见 [韩语测试文档](korean-wake-test.md)。实际发布、OTA、串口监视与烧录参见 [DEPLOYMENT](DEPLOYMENT.md)。

## 唯一的 LCD 机器人固件

[板级配置](../main/boards/bread-compact-wifi-lcd/config.json)只登记 `bread-compact-wifi-lcd-zh-ko-wake-buttons-touch`。直接传入板目录即可，删除旧命令里的 `-c` 和 `--name` 及其参数。保留在用四键触控版的 OTA 名称、分区和引脚。普通版等其他旧标识的设备升级前要核对实际板型、分区和备份，不能假定跨标识 OTA 兼容。

- 中文界面默认启用。网页「设置 → 唤醒」可选中文、韩语或两者。四键和触控属于可选硬件。普通屏按[硬件说明](HARDWARE.md)核对控制器、引脚和显示参数。无需为未接触控线的设备另编一版。
- 编译时校验 `CONFIG_BILINGUAL_WAKE_WORD`、`CONFIG_ROBOT_CONTROL_BUTTONS`、`CONFIG_ROBOT_I2C_TOUCH` 等配置。应用与字库、语音资源需配套，旧资源可能导致字号或唤醒模型不匹配。
- [Build Boards](../.github/workflows/build.yml) 在手动运行、通用固件或本板变化时最多生成一个固件。仅文档或仅其他板型变动跳过固件编译。上游板型仍可手动研究，`--list-boards` 展示源码目录可选项。测试及正式发布都使用同一个产品标识。
