# 机器人接手指南

1. 本 repo 是 ESP32-S3 小智机器人固件，网关是独立的 ESP32-C6 项目。先读 [AGENTS](../AGENTS.md)、[README](../README.md)、[STATUS](STATUS.md) 和 [INDEX](INDEX.md)。
2. 核对工作树和远端，按 [Cloud 初始化](CLOUD_ENVIRONMENT.md) 检查两仓和 SDK。机器人用 6.1 系，网关用 5.5.4。配置改动按板型隔离，保留未经授权的改动和硬件状态。
3. 先验证脚本/宿主测试，再按[开发说明](DEVELOPMENT.md)运行 `python scripts/build.py bread-compact-wifi-lcd --zip`。固定使用四键双语触控版，不按是否接触控线分包。网络、显示、唤醒与控制的关键约束见 [DECISIONS](DECISIONS.md)，历史坑见 [TROUBLESHOOTING](TROUBLESHOOTING.md)。
4. 调用网关时以两仓 API 为准。线程/任务、NVS、OTA 标识、引脚、Zigbee 实机映射不能随意改。端到端记录用精确 SHA，不把接单、红外发送或编译误当实际动作。
5. 使用四键双语触控构建验证本次变更。首次联网校时并进入待命后会请求 ipwho.is 和 Open-Meteo。测试时可在网页「设置 → 显示 → 待命天气与位置」切换为固定城市或关闭。测试记录中不要包含用户实际 IP、位置、授权码或私人聊天画面。
6. 待命时钟、字幕和「报时与提醒」的方式见 [SOFTWARE](SOFTWARE.md)。使用 [TESTING](TESTING.md) 的模拟时间验证跨日和计数。现场测试用临时提醒，完成后清理该条并恢复原有设置。避免提交提醒内容或屏幕照片。
7. 在根目录用 `bash deploy.sh --check` 离线检查服务入口。实际部署和凭据留在服务器侧，操作见 [DEPLOYMENT](DEPLOYMENT.md)。中文词切换与新词试说见 [SOFTWARE](SOFTWARE.md#中文唤醒词切换)。
8. 当前优先做 [ROADMAP](ROADMAP.md) 里已授权的验证。能访问的会话、源码及 CI 已交叉核对；较早对话工具输出、当时失败日志及用户现场记录并非完整可取。缺口应从 Git 或经授权的现场实测补齐。
9. 见[办公助手](SOFTWARE.md#办公助手)。已能查库存的服务可沿用，更新固件时保留 NVS。库存只在实体触摸屏上连续上下滑动。间歇性超时先点[公文包](SOFTWARE.md#公文包和库存表格)看具体原因。普通唤醒后智能体调用设备工具，不重启、无需 BOOT。USB Bridge 录音仅为兼容入口。优先用获准数据按[测试清单](TESTING.md#办公助手)核实真实选工具、候选追问和撤销。顶栏显示状态或固定四位码，日期移到底部。
