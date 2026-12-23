# 小智 MCP 多智能体部署与管理

## 从项目根目录一键部署

适用于 Ubuntu 24.04 LTS、systemd 和 Python 3。选择可信的源码检出，在含有 `deploy.sh` 的目录操作。中文自定义词在机器人本地识别，无需安装任何服务器。搜索和韩语模型是两个各自独立的可选服务。

| 需求 | 命令 |
| --- | --- |
| 离线检查脚本、内嵌程序和依赖清单 | `bash deploy.sh --check` |
| 安装并启动 MCP 搜索实例 home | `sudo bash deploy.sh` |
| 新增独立搜索实例 office | `sudo bash deploy.sh mcp --instance office` |
| 安装只监听本机的韩语模型服务 | `sudo bash deploy.sh ko-wake` |
| 依次部署 MCP 和本机韩语模型服务 | `sudo bash deploy.sh all --instance home` |
| 查看运行状态 | `sudo bash deploy.sh status` |
| 从官方 main 快进并升级已有服务 | `bash deploy.sh update` |
| 仅比较本机与当前检出的程序 | `sudo bash deploy.sh upgrade --check` |
| 使用当前可信源码升级 | `sudo bash deploy.sh upgrade` |
| 仅创建本机服务加密快照 | `sudo bash deploy.sh backup` |
| 撤回最近一次升级或完成中断的恢复 | `sudo bash deploy.sh rollback` |
| 进入管理菜单 | `sudo bash deploy.sh menu` |

首次安装 MCP 会询问小智接入点、OpenAI API Key 和模型。使用当前账号可用的模型。脚本准备共享程序、依赖和 systemd 模板，然后启用实例并检查连接和搜索工具进程。重复运行会复用已有凭据和运行中的连接。已停止的实例会重新启动。新实例连接失败时回退该实例，其他实例保持原状。已有配置和输入文件冲突时会停止，请通过菜单修改。组合部署按顺序执行，第二项失败时保留第一项，可单独重试失败的服务。

无人值守安装可在服务器上预先准备仅 root 能读的普通文件（例如 `/root/xiaozhi.env`，权限 0600）。用安全的编辑器填写下面三行。接入点和密钥必须替换成真实值，模型可省略以使用管理器的默认值。不要放进仓库、命令行或聊天记录。

```dotenv
MCP_ENDPOINT='wss://example.invalid/REPLACE_ME'
OPENAI_API_KEY='REPLACE_ME'
OPENAI_MODEL='REPLACE_ME'
```

```bash
sudo bash deploy.sh mcp --instance home --env-file /root/xiaozhi.env
```

韩语服务首次默认绑定 `127.0.0.1:18765`，机器人直连时需要可达的 HTTPS 地址。使用现有证书和密钥可运行 `sudo bash deploy.sh ko-wake --tls /path/to/fullchain.pem /path/to/privkey.pem 8443`。未指定证书时再次部署会复用原服务，不改已有监听方式。首次安装会补齐 Python venv、FFmpeg 等依赖。以下旧版命令均从 `deploy_mcp_service/` 子目录执行，仍可用于证书、配对和管理。

## 已安装服务的升级与回滚

使用 Ubuntu 24.04、systemd、GnuPG 和本项目标准安装目录。首次使用新命令前，在可信的独立源码目录取得新版脚本。不要把仓库检出到 `/opt/xiaozhi-mcp` 或 `/opt/xiaozhi-ko-wake`。已经有干净的官方 `main` 检出时可按以下步骤操作。以前只复制过子目录时，先在普通用户目录执行 `git clone https://github.com/cylim76/xiaozhi-esp32.git` 并进入新目录。

```bash
# 首次取得新版入口，先确认是正确的 main 且没有未保存的改动
git status --short --branch
git remote get-url origin
git pull --ff-only origin main
bash deploy.sh --check
sudo bash deploy.sh status
sudo bash deploy.sh upgrade --check
sudo bash deploy.sh upgrade
```

以后用普通用户执行 `bash deploy.sh update` 即可。脚本只接受官方 HTTPS origin 的干净 main，拒绝独立提交、分叉和本地修改，快进后检查脚本并通过 sudo 执行升级。此命令信任并运行上游代码，需要审查时可分开同步、检查并执行 `sudo bash deploy.sh upgrade`。菜单的升级使用当前检出。旧单实例先通过菜单「迁移旧版单实例」完成迁移。遇到自定义 systemd 覆盖、异常状态或缺少文件时先人工核对。

1. 仅处理已安装服务。检测到程序、桥接版本或依赖清单变化才升级。版本相同会直接返回，需要主动备份可运行 `sudo bash deploy.sh backup`。不会自动创建 home，保留已停止的实例和原自启设置。
2. 在同一文件系统准备候选目录，清单未变时复制现有虚拟环境，变化时重建并执行依赖检查。桥接更新或文件摘要不符时需要访问 GitHub，依赖变化时需要软件包源。保留足够的磁盘空间。运行中的韩语生成任务完成后再操作。
3. 用 SQLite 在线备份接口保存配对、任务及模型，连同 MCP 各实例配置、服务单元、程序、依赖清单、启停状态及韩语直连 TLS 证书和私钥加密。复读校验失败会在停机前中止。
4. 只短暂停止受影响且原先运行的实例。启动后核对 MCP 新进程的 WebSocket 连接和搜索进程、韩语本机 HTTP 或 HTTPS `/health`、原有设备记录。未改动的服务继续运行。操作后再用原设备测试一次搜索和已配对的韩语试听，确认公网链路和模型可用。
5. 切换或检查失败会尝试一起恢复旧程序和虚拟环境。手动 `sudo bash deploy.sh rollback` 可撤回最近一次成功升级，撤回前也会备份。程序回退沿用当前配置、证书和数据库，保留升级后新增的配对。Git 检出保持不变。断电、进程被强制结束或回滚失败时，先检查磁盘和服务日志，再用同一命令恢复未完成的切换。存在 `pending.json` 时禁止继续升级。

### 备份保管与灾难恢复

- 加密快照放在 `/var/backups/xiaozhi-services/*.tar.gz.gpg`。首次创建的随机密钥为 `/etc/xiaozhi-upgrade/backup.key`，由 root 保管。请把密钥和快照分开安全备份，不能上传到仓库。密钥丢失后无法解密。外部反向代理配置和 ACME 续期账户需另行保管。
- `/opt/.xiaozhi-upgrades/` 保留本机回滚所需的程序目录、虚拟环境和事务记录。没有自动清理，定期检查空间。不要删除最近一次升级或待恢复事务引用的目录。
- 自动快照和下文 MCP 导入包格式不同。需要灾难恢复时，先在仅 root 可读的隔离目录检查归档。以下示例只列出内容。用实际快照路径替换示例文件名。

```bash
sudo gpg --batch --pinentry-mode loopback --passphrase-file /etc/xiaozhi-upgrade/backup.key \
  --decrypt /var/backups/xiaozhi-services/TIMESTAMP.tar.gz.gpg | tar -tzf -
```

先保存当前现场，停止目标服务，将可信归档解到隔离目录。按清单核对程序、依赖、单元、配置文件和权限，按需重建虚拟环境。恢复 SQLite 前核对备份时间及新增配对，另存原数据库和关联的 WAL、SHM 文件，避免把不同时点的数据混用。恢复后执行 `systemctl daemon-reload`，按 `services.json` 的原状态恢复启停并重新验证。避免在两台主机同时连接同一接入点。

## 韩语自定义唤醒服务

韩语模型服务是独立的 systemd 服务，同一实例可以给多台机器人生成模型。每台机器人使用自己的配对凭据。Linux 需要 Python 3.11 或更高版本、Python venv 和 FFmpeg。

先在服务器本机试运行：

```bash
sudo bash deploymcp.sh ko-wake install
curl -fsS http://127.0.0.1:18765/health
```

为服务器准备受信任的 HTTPS 证书后，可启用公网端口。证书必须覆盖机器人设置中填写的域名或 IP 地址。

```bash
sudo bash deploymcp.sh ko-wake install --tls /path/to/fullchain.pem /path/to/privkey.pem
sudo bash deploymcp.sh ko-wake pair-code
```

将证书续期工具的部署钩子设置为调用 `ko-wake tls-sync`，并传入续期后的证书和私钥路径。

安装后的管理命令也可直接从 `/opt/xiaozhi-ko-wake/ko_wake_admin.sh` 运行。例如 `sudo bash /opt/xiaozhi-ko-wake/ko_wake_admin.sh pair-code`。

只有公网 IPv4 时，可用下列命令申请 Let's Encrypt IP 证书并启用自动续期。脚本申请 RSA 证书并优先使用 ISRG Root X1 证书链，便于现有 ESP32 固件验证。请先放通 TCP 80 和所选 HTTPS 端口，80 用于签发和续期的 HTTP 验证。使用非 443 端口时，机器人设置里的 HTTPS 地址要带端口。将示例 IP 替换成自己的公网地址。

```bash
sudo bash deploymcp.sh ko-wake public-ip 203.0.113.10 8443
```

在机器人网页勾选并保存「韩语唤醒」，选「韩语 → 自定义」，展开「模型服务」。填 HTTPS 地址和 8 位配对码。码在 5 分钟内有效，每台机器人使用一个新码。配对后输入完整的韩语唤醒词并生成。模型就绪后可在网页试听合成读音，机器人试说通过后可保存。

试听接口为 `GET /v1/jobs/{id}/preview`，使用同设备的配对凭据，仅为已就绪的任务返回合成读音。服务一次处理一个新的生成任务，可复用同设备、同名称的在途或就绪任务。板上校准可在机器人网页单独开始，实际识别效果以独立试说为准。

一台服务器只安装一份搜索程序和 Python 虚拟环境。每个小智智能体各有一个 `xiaozhi-mcp@实例名.service` 和独立的接入点、OpenAI Key、模型。办公室和家里可以分别使用 `office` 与 `home`。同一智能体下的多台机器人共用该实例。

## 安装和日常管理

适用于 Ubuntu 24.04 LTS 和 systemd。把整个 `deploy_mcp_service` 目录复制到服务器，只在可信目录内运行。管理器使用 Python 3.10+，搜索运行环境使用 Python 3.12。部署需要 GitHub、PyPI、小智接入点和 OpenAI API 的出站网络。

```bash
cd deploy_mcp_service
sudo bash deploymcp.sh
```

用 ↑ / ↓ 选择，Enter 确认，Esc 返回。

1. 选「添加智能体」，输入实例名，例如 `office`。实例名允许 1–20 位小写字母、数字和连字符，第一位须为字母或数字。
2. 在[小智控制台](https://xiaozhi.me/console/)进入该智能体的「配置 → 扩展能力 → MCP 接入点」。把完整的 `wss://` 地址和该智能体专用的 OpenAI Key 填入菜单，输入时不回显。模型默认 `gpt-6.2-sol`。 [小智接入点说明](https://docs.xiaozhi.me/zh/mcp/quickstart.html)
3. 首次添加会安装共享程序并启动实例。给另一个智能体添加服务时，重复步骤 1–2。脚本会检查完全相同的接入点地址是否已经登记。
4. 回到对应智能体，刷新 MCP 工具列表并确认出现 `web_search`。让小智查一次实时信息，核对对话记录中的实际调用和结果。 [官方验证流程](https://docs.xiaozhi.me/zh/mcp/quickstart.html)

菜单还可以查看状态、修改配置、启动并启用自启，或停止并禁用自启。修改已运行的实例时，仅重启对应实例。要让不同智能体分别统计和限额，请在 OpenAI 为它们配置各自的 Key。

程序位于 `/opt/xiaozhi-mcp`。配置在 `/etc/xiaozhi-mcp/agents/<实例名>.env`，只允许 root 读取。systemd 按实例分配不同的动态用户，模板为 `/etc/systemd/system/xiaozhi-mcp@.service`。

```bash
sudo bash deploymcp.sh status
sudo systemctl status xiaozhi-mcp@office.service --no-pager
sudo journalctl -u xiaozhi-mcp@office.service -n 50 --no-pager
```

分享日志前，先遮盖接入点和查询内容。

## 从原单实例迁移

运行统一菜单，选择「迁移旧版单实例」，输入实例名（默认 `office`）和备份密码。程序会在 `/var/backups/xiaozhi-mcp` 生成并复读校验一份包含凭据的加密备份。校验通过才会停止旧 `xiaozhi-mcp.service`，用原配置启动新实例。

如果新实例连不上小智或搜索进程未启动，程序会尝试恢复旧服务。切换成功后保留原来的共享运行目录，旧服务单元及旧配置退出使用。备份密码另存，恢复到另一台服务器时要同时准备加密包和密码。不要让两台服务器同时连接同一个端点。

## 备份和还原

从管理菜单选「备份 / 还原」，或运行下面的快捷入口。

```bash
sudo bash backuprestore.sh
```

- 备份时可以选一个智能体或全部。普通包保存共享程序、桥接版本、依赖清单、systemd 模板、模型和启停设置。完整加密包另含各实例的接入点及 OpenAI Key，依赖 GnuPG。
- 还原会在脚本所在目录按时间倒序列出备份，支持之前生成的单实例归档。迁移生成的加密包可复制到这个目录后从菜单选择。
- 空白服务器可以直接还原，程序会安装依赖。普通备份还原时，已有实例可沿用本机凭据，新实例会提示填写。加密备份可以直接恢复凭据。
- 覆盖已有实例会先要求确认。若备份中的共享程序版本与本机不同，程序会暂停还原，已运行的其他实例可以继续使用原程序。只还原自己信任的归档。

管理器内置固定名称和路径的归档校验，并且在开启服务前验证文件摘要。系统凭据及备份不应进入 Git。
