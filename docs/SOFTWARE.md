# 软件接口与交互

| 场景 | 入口与约束 |
|---|---|
| Wi‑Fi | 手机连热点，自动弹窗取决于手机系统；可扫屏幕 QR，未装屏可从设备提示或串口获取配网页 URL。家庭 Wi‑Fi 联通后恢复聊天 HTTP 服务。 |
| 局域网聊天 | 打开机器人 LAN 地址的 HTTP 80，使用机器人绑定的智能体。设置页为音量、唤醒、Zigbee 网关。只在可信 LAN 使用。 |
| 唤醒 | 据实际固件选择默认词、自定义中文或中韩模式；历史 LCD 变体默认「你好小智 / Hi ESP」。中文试说是识别校验；韩语模型流程查 [测试文档](korean-wake-test.md)。 |
| 云端激活 | `Application::ShowActivationCode()` 显示激活信息，用内置数字音频逐位播报云端下发的数字码。 |
| 网关设置 | 所选 LCD 板启动阶段短按 BOOT 可进配网，长按生成短时八位十六进制配置授权码；从网页管理页复制，不要求语音播报。网关长期 API 密钥在网关端生成，和这两个临时码分开管理。 |
| 网关联动 | HTTP 接收只表示接单；需用 `command_id` 查结果。照明以 Zigbee 回读确定，红外仅能确定发送结果。跨库变更同时验证服务器字段和机器人解析。 |

入口见 [Wi‑Fi 板支持](../main/boards/common/wifi_board.cc)、[聊天服务](../main/boards/bread-compact-wifi-lcd/text_chat_server.cc)、[板级初始化](../main/boards/bread-compact-wifi-lcd/compact_wifi_board_lcd.cc)。
