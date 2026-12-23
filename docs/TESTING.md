# 测试与证据

- 主机：`python -m unittest discover -s scripts/tests -v`。改服务代码前阅读 [.github/workflows/test-mcp.yml](../.github/workflows/test-mcp.yml)，优先运行其离线测试，不运行部署脚本。
- 固件：按 [开发命令](DEVELOPMENT.md) 构建目标板。CI 的 [Build Boards](../.github/workflows/build.yml) 依受影响范围选择变体；数量是板型配置/变体数量，同一芯片可有多个。
- 已核对：[e6b43e7 的 CI](https://github.com/cylim76/xiaozhi-esp32/actions/runs/48761527576) 选择器成功，矩阵构建跳过；不把该次 CI 当作主板固件重编译。历史 `2e3462a` ESP32-S3 烧录包及哈希记录见 [固件说明](../firmware/README.md)。
- 浏览器测试能验证页面表单、路由与状态流程。韩语浏览器转写和试说不代表实体板载麦克风、模型或 TLS 通过。
- 本轮通过四项韩语模型服务单测、网页流程模拟及板上模板匹配台架测试，并完成目标固件编译和刷入校验。Windows 的全量主机测试记录有 11 项错误和 57 项跳过，涉及临时目录、Git 测试环境和宿主 C++ 编译器。参见 [当前状态](STATUS.md) 的实体结果。
- 实体清单：无屏语音报码；热点弹窗和 QR；Wi‑Fi 错密、换网、满 10 条和重启；中文三次结果及切回默认；韩语/双语离线唤醒与 TLS；LCD 旋转后的文本和扫码；机器人调用兼容版本网关时的实际反馈。记录板型、固件 SHA、环境、结果。

## 语音查询局域网 IP

- 在 Linux 主机运行 `python -m unittest scripts.tests.test_robot_lan_ip -v`。测试使用实际板级查询函数，模拟 Wi-Fi 和屏幕，覆盖数字 0–9、重复调用、换网、配网、断线、无效地址及无快捷设置面板的情况。
- 本次 Linux 主机测试 208 项通过。另用真实 MCP 分发器和模拟板级依赖验证两版协议的 `tools/list` 与 `tools/call`。测试地址 `192.0.2.105` 对应「一九二，点，零，点，二，点，一零五」。四键中韩双语触控版经 ESP-IDF 6.1.1 构建，应用为 3,376,912 字节，最小应用分区剩余 18%。LVGL 与网页模拟通过。
- 待实机验证。连上 Wi-Fi 和智能体后先息屏，唤醒并问「你的 IP 地址是多少？」。核对实际语音、LCD、手机扫码网址和路由器分配的地址。再问一次应继续显示网络页，约 60 秒后关闭。更换 Wi-Fi 后重复验证。无需接触控线，需保持喇叭和麦克风可用。

## ST7789 与 CST836U 回归

先按[开发说明](DEVELOPMENT.md)构建目标板，以取得托管组件。在仓库根目录运行下列 Linux 主机测试，使用宿主 C++20、CMake、Ninja 和 Node.js（Playwright 1.48 以上及 Chromium）。若使用 Playwright 自带的浏览器则省略 `CHROMIUM`。

~~~sh
cmake -S scripts/tests/robot_panel -B ../panel-native -G Ninja
cmake --build ../panel-native -j4
PANEL_SNAPSHOTS=1 ctest --test-dir ../panel-native --output-on-failure
CHROMIUM=/usr/bin/chromium node scripts/tests/robot_panel/web.cjs
~~~

本分支用 LVGL 9.5.0 和内置 20 像素基础字库模拟四个方向。将构造的 CST836U 数据包送入实际解析函数和 LVGL 指针输入，验证三行分页、图标动作、超时收起、唤屏、双击与话筒待机。ZXing 解码四张屏幕网络页截图及由固件 QR 生成函数和浏览器画布渲染的网页二维码，均得到测试地址 `http://192.0.2.12/`。网页测试用模拟 WebSocket 验证 320、390、900 像素宽度布局、命令、状态回推、断线重连及保留待保存角度。更新 LVGL 后重点复查私有换行接口及 QR 符号命名。

## 虚拟触控、待命和定时切换

2026-12-23 在 ESP32-S3 N16R8 验证 `bread-compact-wifi-lcd-zh-ko-wake-buttons-touch`。应用 3,399,392 字节，SHA-256 为 `ace71b2fec524058c587dd237dbfd90342e6a6e338869f73e76b2688c5b7ec90`。烧录前核对分区表一致，五段写入均通过校验，未写入 NVS。设备联网后进入待命。实机网页与源文件内嵌 HTML 逐字节一致，虚拟屏返回 320×240 RGB565 游程帧，解码像素计数正确，未变化时返回 204。自动天气接口返回城市和天气。此次 CST836U 未响应，已回退到网页控制。实体触摸、手机点击命中及语音切换仍需现场确认。

上面的 CTest 会分别通过模拟实体和网页指针操作实际 LVGL 面板，并在天气测试中用真实 cJSON 和模拟 HTTPS、NVS、时钟运行天气工作任务。浏览器测试可额外设置 `PANEL_SCREEN_DIR` 指向已用 `PANEL_SNAPSHOTS=1` 跑过的测试构建目录，直接加载模拟器输出的 .screen 包并保存测试截图。两类模拟均不访问真实用户位置。

1. 对比四档旋转时的手机和实物画面，点四角、抽屉、字幕和表情，确认息屏首击只唤醒。合上页面后检查 PSRAM 回收。验证长按 BOOT 显示网关授权码时网页暂停。
2. 开启自动，20:00 语音选夜间，次日 07:00 回日间。00:00 选日间，22:00 回夜间。重复跨天、重启、校时前设置和关闭自动的场景。
3. 验证实机顶栏居中、进入待命后提示词常驻、日期和天气每 8 秒切换。依次验证公网 IP 城市、手动城市、手机权限受限、重启、断网、恢复自动和关闭天气。网络不可用时保证语音主循环不被天气查询阻塞。

此前 `5a8cb55` 的 Linux 主机测试 207 项通过。ESP-IDF 6.1.1、ESP32-S3、zh-CN、16 MB Flash 下完成以下构建，按 `flasher_args.json` 逐项比对合并镜像内的 5 个文件及偏移，三种均一致。

| 构建 | 应用字节数 | 最小应用分区剩余 |
|---|---:|---:|
| `bread-compact-wifi-lcd` | 3,096,832 | 25% |
| `bread-compact-wifi-lcd-touch` | 3,111,856 | 25% |
| `bread-compact-wifi-lcd-zh-ko-wake-buttons-touch` | 3,375,664 | 18% |

实机待测，按下列顺序记录结果。

1. 只接 1–8 脚，核对界面与配套中文资源、网页调节、息屏再点亮、校时后自动夜间模式和重启恢复。
2. 断电接齐[触控线](HARDWARE.md)，启动触控版。确认网页显示寄存器应答，每个方向都能点中齿轮、关闭、音量和亮度键。核对四角轴向、连点和松手。
3. 屏幕与网页交替控制，复核停止、话筒待机、静音恢复、字幕翻页、长中文与实体按键。检查首击唤屏无误触、扫码进入本机网页，配网模式恢复配网二维码。
