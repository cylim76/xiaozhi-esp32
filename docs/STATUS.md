# 当前状态

- 家庭与办公模式已纳入唯一的四键中韩双语触控预设，默认使用家庭模式。运行 `python scripts/build.py bread-compact-wifi-lcd --zip` 即可构建。长按「停止」约两秒切换模式，详见[使用说明](SOFTWARE.md#家庭与办公模式)。下文的两款预发布包仅供追溯。
- 小智 LCD 机器人统一使用[四键中韩双语触控版](DEVELOPMENT.md)。默认中文界面。实体按键与 CST836U 可不接，预留引脚见[硬件](HARDWARE.md)。[测试记录](TESTING.md)中其他版本名只用于追溯。[7abb5ba 的 CI](https://github.com/cylim76/xiaozhi-esp32/actions/runs/51733109483) 仅生成 1 个固件，下载校验、主机和界面模拟均通过，新一轮硬件验证待做。
- [Build Boards](../.github/workflows/build.yml) 新上传的测试固件保留 3 天。需要长期回退的版本请及时另存。GitHub Releases 的固件和编译缓存不受此设置影响。

核对日期 2026-12-25（Asia/Shanghai）。机器人源码为 2.6.0。LCD 快捷设置已合入 [5a8cb55](https://github.com/cylim76/xiaozhi-esp32/commit/5a8cb55)。

- [办公型号确认](SOFTWARE.md#家庭与办公模式)已完成四键中韩双语触控版的 ESP-IDF 6.1.1 构建和 USB 宿主检查。办公 Wi-Fi 支持在设备网页保存私有入口的服务器证书指纹，按顺序接收 Server 的 24 kHz 播报分段。使用真实 Vosk 和 Piper 在本机回环验证了查型号、选择编号和播报多个垛位。USB 使用 Bridge `0.3.0-preview.5` 的电脑扬声器。待烧录并试听实体设备。

- 四键中韩双语触控版[家庭／办公切换](SOFTWARE.md#家庭与办公模式)保留两种模式的 Wi-Fi。家庭关闭企业查询，办公录音优先用 Bridge `d641e72` 的 USB，或经企业 HTTPS 查询，Server 对应 `1b03a14`。ESP-IDF 6.1.1 构建通过，应用分区剩余 13%，合并镜像检查通过。宿主测试覆盖 USB 分帧和双通道选择，网页 JavaScript 语法检查通过。回环 HTTPS 测试验证批准办公设备、Server 本机普通话识别和模拟垛位。实际烧录、拔插、Wi-Fi 准入和真人识别待验收。

- LCD 面包板版新增[家庭模拟库存](SOFTWARE.md#家庭模拟库存)。设备网页填写一个 Server 地址后自动登记，后台处理开关和审批。C++ 宿主模拟通过地址保存、授权、模拟响应和地址切换检查，并与 Server 和 Chromium 做过回环联调。网页 JavaScript 语法检查和 29 项相关宿主回归通过。跨仓接口 `0.1.0-xiaozhi-home.draft.1` 对应 EnterpriseAI Server `7d67edf`。
- `033c4d2` 使用锁定的 ESP-IDF `f055aa2`（6.1.1）编译 `bread-compact-wifi-lcd` 标准 ESP32-S3 变体通过，使用板型默认 `en-US`。链接确认库存工具与网页两条设置路由所用处理程序，应用分区剩余 20%。应用镜像 SHA-256 为 `774fa49d2177eeb352a11d4b31d310e3618a0c42528a84f8df2609a519900494`。家用实物板型、烧录与云端语音实机验收待确认。
- `home-inventory-2.6.0-preview.1` 指向 `3a2e474`。普通 LCD 和四键中韩双语触控两种 ESP32-S3 固件按简体中文配置构建，ESP-IDF 为 `f055aa2`（6.1.1）。从 GitHub 公开下载后核对了 ZIP 的 SHA-256、芯片及 2.6.0 版本。对应 EnterpriseAI Server `7d67edf`。实体烧录与语音查询待验收。 [预发布下载](https://github.com/cylim76/xiaozhi-esp32/releases/tag/home-inventory-2.6.0-preview.1) · [构建验证](https://github.com/cylim76/xiaozhi-esp32/actions/runs/51729420801)

- [服务器升级](../deploy_mcp_service/README.md#已安装服务的升级与回滚)已支持检查、快进更新、加密快照、失败回滚和手动撤回。Linux 隔离验证通过，尚未在实际服务器验证 systemd 和小智云端重连。
- 已验证[网页中文词切换](SOFTWARE.md#中文唤醒词切换)及取消试说恢复配置。项目根目录新增[一键部署入口](../deploy.sh)，复用现有搜索实例及韩语服务管理器。详见[部署说明](DEPLOYMENT.md)和[离线验证](TESTING.md)。未部署到线上服务器。
- [待命电子钟、整点报时和定时提醒](SOFTWARE.md)已在四键双语触控版编译和烧录。日间待命深底白字、彩色天气，夜间黑底绿字。对话每页最多三行。已验证实机启动、自动天气、网页和提醒状态读取、夜间待命镜像。日间及多行文字经过四方向模拟，实体屏、扬声器和语音工具选用仍待现场确认。详见[测试记录](TESTING.md)。
- 已增加[虚拟触摸屏与待命显示](SOFTWARE.md)。四键双语触控构建启动时探测 CST836U，未响应时仍可用网页。自动日夜开启后，手动选择保持到下次相反时段。默认按公网 IP 估算城市，可固定或关闭。已完成四键双语触控版编译、离线模拟及一次实机烧录，实机网页和自动天气可用。CST836U 未响应，尚未验证实体点击。详见[测试记录](TESTING.md)。
- 本分支已实现[大表情、三行字幕、夜间模式、抽屉及网页联动](SOFTWARE.md)。目标屏为 2.4 英寸 ST7789 240×320，规格标明 CST836U。现场已接 1–8 脚，可用网页。触控需另接 [10–13 脚](HARDWARE.md) 后重启。
- 新增本机局域网 IP 语音查询。板级工具支持中文逐位读法和网络页联动，不依赖触控线。四键双语触控版已编译，主机模拟验证了工具调用、换网和地址不可用场景。实体触控、云端选用工具、实际读音与二维码内容待按[测试清单](TESTING.md)验证。
- 已合入：热点 QR 和聊天端口 80、音量、唤醒、显示及 Zigbee 网关设置页签、网页中文自定义唤醒、中韩唤醒选择及韩语模型/TLS 工作。云端绑定码数字播报和 LCD 板级旋转能力都可从源码确认。
- 屏幕旋转可在 LCD 面包板版网页「设置 → 显示」保存，四档即时应用并在重启时恢复。适用于显示偏移为 0 的屏幕配置。四个方向的实体画面和配网二维码待现场验证。
- 韩语设置支持在线发音试听、在板上独立录三遍、试说后保存、自动填词和取消在线生成。模型服务提供配对后的试听接口，取消每小时次数上限。操作见 [韩语唤醒](korean-wake-test.md)。
- 12 月 11 日已构建并烧录 ESP32-S3 N16R8、ST7789 240×320 的四键双语固件。应用镜像 SHA-256 为 `87309d968fea844749f01743aa866c50982a45508cace5c07122daaefc2f9bb5`。核对了写入校验、启动及内置 `오픈클로` 命中。新版手机试听及真人完成本地校准仍待现场确认。
- 先前知识迁移基线的 [GitHub Actions](https://github.com/cylim76/xiaozhi-esp32/actions/runs/48761527576) 完成，板型构建 job 跳过。历史 `2e3462a` 机器人烧录包有构建和校验记录，核对时对应公开 Release 没有附件。
- 待确认的现场项目包括其他板的应用镜像 SHA、电气接线及完整回归结果。已核对 Wi‑Fi 组件 v3.3.3 的 10 项上限及淘汰实现。仍需用目标固件记录实际依赖版本，并用 11 个网络验证换网、淘汰与重启。
- 已知跨仓兼容缺口：机器人自动等待只接受 `CONFIRMED`、`SENT`、`FAILED` 的终态；网关还可返回 `SUPERSEDED`、`UNCONFIRMED`、`PARTIAL`。实际触发这些新终态时，机器人快速等待可能退回「已提交，尚未确认」。本次只记录，待功能任务补覆盖。
- 下一步：按 [HANDOVER](HANDOVER.md) 同步两仓，按 [TESTING](TESTING.md) 先核对固件标识和接线，再做有授权的实体验证。专用环境发布验收另见 [CLOUD_ENVIRONMENT](CLOUD_ENVIRONMENT.md)。
