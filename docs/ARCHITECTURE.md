# 系统架构与仓库边界

~~~mermaid
flowchart LR
  User["用户 / 浏览器"] -->|"麦克风或 LAN HTTP"| Robot["ESP32-S3 小智机器人"]
  Robot <-->|"WebSocket 或 MQTT/UDP"| Cloud["小智智能体"]
  Robot -->|"设备授权与只读问题"| Server["EnterpriseAI Server"]
  Robot -->|"局域网 API 与命令结果查询"| Gateway["ESP32-C6 lightctl 网关"]
  Gateway -->|"Zigbee On/Off"| Light["三路照明"]
  Gateway -->|"红外发送"| AC["LG 空调"]
~~~

- `main/application.*` 维护状态机、激活和协议生命周期；`main/audio/` 负责采集、播放、唤醒；`main/protocols/` 维护网络传输；`main/display/` 维护屏幕能力。板型选择由 `scripts/build.py`、Kconfig、CMake 和板级配置共同决定。
- `main/boards/bread-compact-wifi-lcd/` 拥有网页、板级 GPIO、网关客户端及板型唤醒入口；`main/boards/common/wifi_board.cc` 协调热点和 STA，Wi‑Fi 底层使用 `78/esp-wifi-connect`。
- [办公助手](../main/boards/bread-compact-wifi-lcd/office_inventory.cc) 将普通智能体的设备工具 `self.inventory.lookup` 交给单独工作任务，使用 `POST /api/office/inventory/query`（`0.1.0-office-query.draft.1`）。只发当轮问题和可选默认型号。设备从 NVS 读取地址、凭据和可选指纹，登记沿用 `/api/devices/register`。审批轮询与工具串行，开关变更丢弃迟到结果。保留 `robot_mode/office` 和 `office_profile`，增加 `office_speak` 与 `office_usb`。显示明细期间镜像暂停。USB 录音入口独立。
- [办公显示](../main/boards/bread-compact-wifi-lcd/robot_office_view.cc) 读取工作任务的状态快照。网页和公文包共享 `retrying` 及恢复后的错误记录。设备工具将 `choose_model` 传为本机显示角色 `office_candidates`，其余结果为 `office_inventory`。LVGL 只从已知格式提取垛位及数量，不改语音回答、审批或库存协议。库存使用独立的 LVGL 纵向滚动区，固定表头，按可见高度复用行控件。普通对话保留三行字幕与翻页，库存不向网页发布字幕页码。
- [RobotLcdDisplay](../main/boards/bread-compact-wifi-lcd/robot_lcd_display.cc) 在板级复用状态栏、配网层和旋转，使用 [RobotPanel](../main/boards/bread-compact-wifi-lcd/robot_panel.cc) 绘制经典界面。可选 [CST836U 输入](../main/boards/bread-compact-wifi-lcd/robot_touch.cc) 在 LVGL 任务读 I²C 原始竖屏坐标，由 LVGL 统一旋转。中断只唤醒任务。
- [RobotMirror](../main/boards/bread-compact-wifi-lcd/robot_mirror.cc) 在 LV_EVENT_FLUSH_START 阶段、SPI 字节交换前复制 RGB565 可见区域。仅首个请求到来时申请 150 KiB PSRAM，连续约 3 秒无请求释放。发送副本与压缩缓存按帧临时申请。压缩和 HTTP 写入在 LVGL 锁外执行。点击由虚拟指针在 LVGL 任务中成对按下和释放，面板动作仍经应用主循环。`POST /api/screen` 保留轮询和点按格式，增加 5 个小端 uint32 组成的滑动请求 `[layout, x0, y0, x1, y1]`。在 LVGL 锁内检查画面、布局代号及坐标，只允许从可见的待命天气条水平滑动翻页。
- [RobotClockFace](../main/boards/bread-compact-wifi-lcd/robot_clock_face.cc) 根据面板的逻辑宽高绘制尖角七段数字和天气符号。日期与提示词共用底部标签，日期变化不重置天气条。日间待命配色独立于对话与夜间主题。天气条在 LVGL 中横向滚动并对齐整点，和双击对话区域分开。一次 HTTPS 请求读取当前天气和 14 个逐小时样本。按缓存经过的小时数偏移，始终展示从当前整点起的 13 格，额外一格用于缓存跨整点，滑动不发起天气查询。
- [RobotAgenda](../main/boards/bread-compact-wifi-lcd/robot_agenda.cc) 处理本地日历、重复、去重、延后和优先级。[RobotClockService](../main/boards/bread-compact-wifi-lcd/robot_clock_service.cc) 串行处理网页和 MCP 调用。日程保存在 NVS 的 `robot_clock/schedule`，变更提交失败时向调用端报错。刷新面板时判定到期事件，单个音频任务按设备状态逐段播放。
- `robot_clock.oggpack` 为板级音频源资源。文件头为 27 个小端 uint32 偏移量，最后一个等于文件长度。0–23 是离线合成的普通话整点语音，24 是合成的布谷鸟双音，25 是提醒提示音。片段为 16 kHz 单声道 Ogg Opus，单帧 60 ms。仅在该板 ST7789 240×320 经典界面构建中嵌入。
- 同源 POST `/api/reminders` 接收至多 512 字节 JSON，支持 status、chime、add、edit、toggle、delete、later 和 done。语音调用 `self.reminder.add` 或 `self.reminder.manage`。任务内容可能显示在局域网页面和屏幕镜像中，语音查询会将结果返回给智能体。
- 网页同源 POST /api/screen、/api/weather 和 /api/reminders 均要求 X-Robot-Screen 请求头值为 1。前者请求体为小端 uint32 序列，拉取发一个帧序号，点击发送布局号和逻辑坐标 x、y。帧头 16 字节依次为 XZ、版本 1、格式、16 位宽高、32 位帧号及布局号。格式 0 为 RGB565，1 为 16 位计数和像素值组成的游程，2 为息屏。未变化或已接收点击返回 204，重绘中返回 202，布局过期返回 409。无跨域授权，无用户身份认证。
- [RobotWeather](../main/boards/bread-compact-wifi-lcd/robot_weather.cc) 独立低优先级任务使用证书包校验 HTTPS，网络请求时不持互斥锁。天气配置 JSON 的 action 可为 status、set、auto、clear。set 要求 open_meteo 为真、city、整数 lat10 及 lon10。robot_weather/grid 的 -2 对应自动，-1 对应关闭，其余是固定位置网格。自动位置仅在内存保留。配置变更使旧请求失效。
- 触控和局域网 WebSocket 操作调度到应用主循环。已有音量、静音和停止消息继续使用，新增 `panel_control` 校验动作及参数。`display_state` 返回旋转和快捷设置，`panel_state` 广播变化，避免覆盖用户尚未提交的角度。IP 变化时才重新生成网页二维码。语音云协议和网关接口保持原样。
- LCD 板在 `InitializeTools()` 注册无参数的 `self.network.get_local_ip`。MCP 在主循环查询 Wi-Fi 站点地址，通过 `HandleControl(PanelAction::Network, 1)` 打开网络页并同步网页。若刷新后地址变化则提示重试。通用设备状态和用户专用系统信息的可见范围不变。
- `deploy_mcp_service/` 是服务部署和验证代码，产生的环境配置与凭据由部署端保存。韩语自定义词所用模型服务通过 HTTPS 配对；本地默认唤醒与服务验证边界见 [韩语测试说明](korean-wake-test.md)。
- [网关仓库](https://github.com/cylim76/lightctl-esp32) 单独构建和发布。不要把网关的配网 Boot 手势、SDK、串口包或 NVS 规则套到机器人。跨库协议以 [网关 API](https://github.com/cylim76/lightctl-esp32/blob/main/docs/guides/LOCAL_CONTROL_API.md) 和双方实际代码为准。
