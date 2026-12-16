# 软件接口与交互

| 场景 | 入口与约束 |
|---|---|
| Wi‑Fi | 手机连热点，自动弹窗取决于手机系统；可扫屏幕 QR，未装屏可从设备提示或串口获取配网页 URL。家庭 Wi‑Fi 联通后恢复聊天 HTTP 服务。 |
| 局域网聊天 | 打开机器人 LAN 地址的 HTTP 80，使用机器人绑定的智能体。设置页包含音量、唤醒、显示和 Zigbee 网关。只在可信 LAN 使用。 |
| 屏幕旋转 | 在「设置 → 显示」选 0°、90°、180° 或 270°，点「保存」后立即应用，重启后恢复。角度相对板型默认方向顺时针计算。此入口支持 LCD 面包板版偏移为 0 的屏幕配置。 |
| 唤醒 | 选择中文、韩语或双语模式。韩语可用默认词 `오픈클로`，也可在线生成或在板上录三遍。网页可试听在线合成读音、自动带入当前名称。用独立的一遍试说验证后保存。详见 [韩语唤醒](korean-wake-test.md)。 |
| 云端激活 | `Application::ShowActivationCode()` 显示激活信息，用内置数字音频逐位播报云端下发的数字码。 |
| 网关设置 | 所选 LCD 板启动阶段短按 BOOT 可进配网，长按生成短时八位十六进制配置授权码；从网页管理页复制，不要求语音播报。网关长期 API 密钥在网关端生成，和这两个临时码分开管理。 |
| 网关联动 | HTTP 接收只表示接单；需用 `command_id` 查结果。照明以 Zigbee 回读确定，红外仅能确定发送结果。跨库变更同时验证服务器字段和机器人解析。 |


Wi‑Fi 源码证据：manifest 约束为 `78/esp-wifi-connect ~3.3.3`。查过上游 `v3.3.3` 的 [SSID 保存逻辑](https://github.com/78/esp-wifi-connect/blob/v3.3.3/ssid_manager.cc#L88-L109)，上限 10 项，新 SSID 插至队首，满时移除队尾；同名 SSID 原位更新。热点 [提交处理](https://github.com/78/esp-wifi-connect/blob/v3.3.3/wifi_configuration_ap.cc#L427-L439) 试连成功才调用保存。该组件会将 STA 关联事件也视为连接成功，因此这项源码证据不等同于保证保存前 DHCP 已取得 IP；与网关明确等待 IP 的规则分开。目标固件的实际依赖版本与实体表现以构建及现场记录为准。

入口见 [Wi‑Fi 板支持](../main/boards/common/wifi_board.cc)、[聊天服务](../main/boards/bread-compact-wifi-lcd/text_chat_server.cc)、[板级初始化](../main/boards/bread-compact-wifi-lcd/compact_wifi_board_lcd.cc)。
