# 固件、烧录、部署

- 机器人通常从 [指定板型构建](DEVELOPMENT.md)。单独记录板型、Flash/PSRAM、精确源码 SHA、SDK 版本、烧录地址与 ZIP SHA-256；下载和烧录见 [firmware](../firmware/README.md)。全量 merged image 会覆盖区段中的已有配置。烧录前确认串口、目标板和备份。
- OTA 与发布约束见 [OTA 中文文档](ota_zh.md) 和 [发布指南](releasing.md)。板型身份、分区表和固件包必须一致，不混刷网关或其他板型。
- 在 Ubuntu 24.04 / systemd 主机的项目根目录使用 [deploy.sh](../deploy.sh)。`bash deploy.sh --check` 只做离线检查。安装 MCP 搜索使用 `sudo bash deploy.sh`，本机韩语模型服务使用 `sudo bash deploy.sh ko-wake`。组合安装使用 `sudo bash deploy.sh all`。中文自定义词由板端识别。
- 已安装服务使用[升级与回滚流程](../deploy_mcp_service/README.md#已安装服务的升级与回滚)。`sudo bash deploy.sh upgrade --check` 对比当前源码，`sudo bash deploy.sh backup` 单独备份，`sudo bash deploy.sh upgrade` 升级，`sudo bash deploy.sh rollback` 恢复。密钥须与快照分开保管。
- MCP 部署与备份恢复操作见 [服务目录说明](../deploy_mcp_service/README.md)。服务和模型持久数据按部署环境的授权及备份流程处理，GitHub 只保留源代码及公开文档。运行测试前避免对真实服务或个人设备下发命令。
