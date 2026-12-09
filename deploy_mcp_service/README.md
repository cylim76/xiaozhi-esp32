# 小智 MCP 联网搜索服务部署手册

适用于 Ubuntu 24.04 LTS 和 systemd。KO5 上的服务由 `xiaozhi-mcp.service` 管理，使用 Python 3.12。它主动连接小智的 MCP 接入点，由 `/opt/xiaozhi-mcp/web_search.py` 调用 OpenAI Responses API 搜索。

## 自动部署

把同目录的 `deploymcp.sh` 放到新服务器，使用 Bash 执行。

```bash
sudo bash deploymcp.sh
```

脚本会隐藏输入内容，依次读取小智 MCP 接入点和 OpenAI API Key，安装系统包和锁定的 Python 依赖，加载搜索工具并将服务设为开机自启。OpenAI 模型默认沿用 KO5 的 `gpt-6.2-sol`。目标服务器需要能访问 GitHub、Python 软件包仓库、小智接入点和 OpenAI API。

如果自动化系统已经安全地把 `MCP_ENDPOINT`、`OPENAI_API_KEY` 和可选的 `OPENAI_MODEL` 注入当前环境，可使用下面的命令。

```bash
sudo --preserve-env=MCP_ENDPOINT,OPENAI_API_KEY,OPENAI_MODEL bash deploymcp.sh
```

安装脚本遇到已有服务或 `/etc/xiaozhi-mcp.env` 会退出。现有 KO5 服务的改密钥和重启方法见文末。脚本判断服务已经启动后会提示你到小智控制台验证实际接入。

## 手动部署

以下命令用于一台还没有安装这项服务的服务器。从 `deploymcp.sh` 所在目录开始执行。

### 1. 安装 Python 和程序

```bash
sudo apt-get update
sudo apt-get install -y ca-certificates git python3.12 python3.12-venv

bundle_dir=$(mktemp -d)
bash ./deploymcp.sh --extract "$bundle_dir"

sudo git clone https://github.com/78/mcp-calculator.git /opt/xiaozhi-mcp
sudo git -C /opt/xiaozhi-mcp checkout --detach c537f71d61fd73b47d6c8955b5df6d3721acf4e4
sudo install -m 0644 "$bundle_dir/web_search.py" "$bundle_dir/requirements.lock" /opt/xiaozhi-mcp/
sudo python3.12 -m venv /opt/xiaozhi-mcp/.venv
sudo /opt/xiaozhi-mcp/.venv/bin/python -m pip install -r /opt/xiaozhi-mcp/requirements.lock
sudo /opt/xiaozhi-mcp/.venv/bin/python -m pip check
```

`mcp_pipe.py` 来自[小智桥接仓库](https://github.com/78/mcp-calculator/tree/c537f71d61fd73b47d6c8955b5df6d3721acf4e4)。`--extract` 提取的是 KO5 实际部署的 `web_search.py`、`requirements.lock` 和 systemd 单元。

### 2. 创建服务账户并填写配置

找到设备所属智能体，在「配置 → 扩展能力 → MCP 接入点」复制完整的 `wss://` 地址。OpenAI API Key 从 [OpenAI Platform](https://platform.openai.com/api-keys) 取得。两个值都只保存在服务器配置中。 [小智接入点文档](https://docs.xiaozhi.me/zh/mcp/quickstart.html)

```bash
sudo groupadd --system xiaozhi-mcp
sudo useradd --system --gid xiaozhi-mcp --home-dir /opt/xiaozhi-mcp \
  --no-create-home --shell /usr/sbin/nologin xiaozhi-mcp
sudo touch /etc/xiaozhi-mcp.env
sudo chown root:xiaozhi-mcp /etc/xiaozhi-mcp.env
sudo chmod 0640 /etc/xiaozhi-mcp.env
sudoedit /etc/xiaozhi-mcp.env
```

把下面的占位符替换成自己的值。现有服务账户可以复用。

```ini
MCP_ENDPOINT='在这里粘贴小智智能体的完整接入点'
OPENAI_API_KEY='在这里粘贴 OpenAI API Key'
OPENAI_MODEL='gpt-6.2-sol'
```

### 3. 安装 systemd 单元并启动

```bash
sudo install -m 0644 "$bundle_dir/xiaozhi-mcp.service" /etc/systemd/system/xiaozhi-mcp.service
sudo systemctl daemon-reload
sudo systemctl enable --now xiaozhi-mcp.service
sudo systemctl status xiaozhi-mcp.service --no-pager
```

该单元以 `xiaozhi-mcp` 账户运行，加载 `/etc/xiaozhi-mcp.env`，工作目录为 `/opt/xiaozhi-mcp`。其启动指令如下。

```text
/opt/xiaozhi-mcp/.venv/bin/python /opt/xiaozhi-mcp/mcp_pipe.py /opt/xiaozhi-mcp/web_search.py
```

### 4. 验证联网搜索

1. 确认服务显示 `active (running)`。
2. 回到同一智能体的 MCP 接入点，刷新后确认已连接，并能看到 `web_search`。
3. 让小智查询天津 0 号柴油的实时价格，检查对话记录是否实际调用了 `web_search`，并且回答包含数据来源。 [小智官方验证流程](https://docs.xiaozhi.me/zh/mcp/quickstart.html)

## 日常维护

更换 OpenAI Key、模型或小智接入点后，重启服务即可加载配置。查看日志前注意接入点和查询内容可能出现在服务日志里，分享前先遮盖。

```bash
sudoedit /etc/xiaozhi-mcp.env
sudo systemctl restart xiaozhi-mcp.service
sudo journalctl -u xiaozhi-mcp.service -n 50 --no-pager
```

只有修改了 `.service` 文件时，才需要在重启前执行 `sudo systemctl daemon-reload`。

## 备份和还原

把 `backuprestore.sh` 放到服务器上的可写目录。在 SSH 终端运行下面这一条命令。

```bash
sudo bash backuprestore.sh
```

- **普通备份**生成 `xiaozhi-mcp-日期时间.tar.gz`，包含桥接脚本和提交号、搜索脚本、依赖清单、systemd 单元和模型名。它不含 OpenAI Key、小智接入点、日志或 Python 虚拟环境。
- **完整加密备份**使用 GnuPG AES-256，生成 `xiaozhi-mcp-日期时间.tar.gz.gpg`，同时保存 OpenAI Key 和小智接入点。加密和解密密码以隐藏方式输入，备份包与密码分开保管。需要时先运行 `sudo apt-get install gnupg`。
- **从备份还原**会在脚本所在目录按时间倒序列出备份。用 ↑ / ↓ 选文件，按 Enter 继续，按 Esc 取消。两台服务器之间迁移时，把脚本和备份包一起复制到新服务器的同一目录。

空白服务器直接从菜单还原。普通备份在空白机上会提示填写接入点和 Key。覆盖现有标准安装时，普通备份优先沿用目标机的凭据，加密备份使用包里保存的凭据。覆盖必须在菜单里再确认一次，旧程序与配置会留在 root 专用的 `/opt/.xiaozhi-mcp-previous.*` 中，启动失败时脚本会尝试自动回退。

还原只接受此脚本生成且通过校验的归档，使用 KO5 的标准 systemd 单元。改过 systemd 单元或使用额外 drop-in 的安装需手动审查。只还原自己信任的备份，因为归档里包含可运行的 Python 代码。还原会下载锁定版本的 Python 软件包，需要软件源提供目标架构的二进制包。切换同一个小智接入点时，先停止旧服务器上的服务，再启动新服务器上的还原服务。
