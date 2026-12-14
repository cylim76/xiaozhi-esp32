# 测试与证据

- 主机：`python -m unittest discover -s scripts/tests -v`。改服务代码前阅读 [.github/workflows/test-mcp.yml](../.github/workflows/test-mcp.yml)，优先运行其离线测试，不运行部署脚本。
- 固件：按 [开发命令](DEVELOPMENT.md) 构建目标板。CI 的 [Build Boards](../.github/workflows/build.yml) 依受影响范围选择变体；数量是板型配置/变体数量，同一芯片可有多个。
- 已核对：[e6b43e7 的 CI](https://github.com/cylim76/xiaozhi-esp32/actions/runs/48761527576) 选择器成功，矩阵构建跳过；不把该次 CI 当作主板固件重编译。历史 `2e3462a` ESP32-S3 烧录包及哈希记录见 [固件说明](../firmware/README.md)。
- 浏览器测试能验证页面表单、路由与状态流程。韩语浏览器转写和试说不代表实体板载麦克风、模型或 TLS 通过。
- 本轮通过四项韩语模型服务单测、网页流程模拟及板上模板匹配台架测试，并完成目标固件编译和刷入校验。Windows 的全量主机测试记录有 11 项错误和 57 项跳过，涉及临时目录、Git 测试环境和宿主 C++ 编译器。参见 [当前状态](STATUS.md) 的实体结果。
- 实体清单：无屏语音报码；热点弹窗和 QR；Wi‑Fi 错密、换网、满 10 条和重启；中文三次结果及切回默认；韩语/双语离线唤醒与 TLS；LCD 旋转后的文本和扫码；机器人调用兼容版本网关时的实际反馈。记录板型、固件 SHA、环境、结果。
