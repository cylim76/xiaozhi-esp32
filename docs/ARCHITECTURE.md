# 系统架构与仓库边界

~~~mermaid
flowchart LR
  User["用户 / 浏览器"] -->|"麦克风或 LAN HTTP"| Robot["ESP32-S3 小智机器人"]
  Robot <-->|"WebSocket 或 MQTT/UDP"| Cloud["小智智能体"]
  Robot -->|"局域网 API 与命令结果查询"| Gateway["ESP32-C6 lightctl 网关"]
  Gateway -->|"Zigbee On/Off"| Light["三路照明"]
  Gateway -->|"红外发送"| AC["LG 空调"]
~~~

- `main/application.*` 维护状态机、激活和协议生命周期；`main/audio/` 负责采集、播放、唤醒；`main/protocols/` 维护网络传输；`main/display/` 维护屏幕能力。板型选择由 `scripts/build.py`、Kconfig、CMake 和板级配置共同决定。
- `main/boards/bread-compact-wifi-lcd/` 拥有网页、板级 GPIO、网关客户端及板型唤醒入口；`main/boards/common/wifi_board.cc` 协调热点和 STA，Wi‑Fi 底层使用 `78/esp-wifi-connect`。
- [RobotLcdDisplay](../main/boards/bread-compact-wifi-lcd/robot_lcd_display.cc) 在板级复用状态栏、配网层和旋转，使用 [RobotPanel](../main/boards/bread-compact-wifi-lcd/robot_panel.cc) 绘制经典界面。可选 [CST836U 输入](../main/boards/bread-compact-wifi-lcd/robot_touch.cc) 在 LVGL 任务读 I²C 原始竖屏坐标，由 LVGL 统一旋转。中断只唤醒任务。
- 触控和局域网 WebSocket 操作调度到应用主循环。已有音量、静音和停止消息继续使用，新增 `panel_control` 校验动作及参数。`display_state` 返回旋转和快捷设置，`panel_state` 广播变化，避免覆盖用户尚未提交的角度。IP 变化时才重新生成网页二维码。语音云协议和网关接口保持原样。
- LCD 板在 `InitializeTools()` 注册无参数的 `self.network.get_local_ip`。MCP 在主循环查询 Wi-Fi 站点地址，通过 `HandleControl(PanelAction::Network, 1)` 打开网络页并同步网页。若刷新后地址变化则提示重试。通用设备状态和用户专用系统信息的可见范围不变。
- `deploy_mcp_service/` 是服务部署和验证代码，产生的环境配置与凭据由部署端保存。韩语自定义词所用模型服务通过 HTTPS 配对；本地默认唤醒与服务验证边界见 [韩语测试说明](korean-wake-test.md)。
- [网关仓库](https://github.com/cylim76/lightctl-esp32) 单独构建和发布。不要把网关的配网 Boot 手势、SDK、串口包或 NVS 规则套到机器人。跨库协议以 [网关 API](https://github.com/cylim76/lightctl-esp32/blob/main/docs/guides/LOCAL_CONTROL_API.md) 和双方实际代码为准。
