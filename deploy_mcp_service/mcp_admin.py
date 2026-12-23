#!/usr/bin/env python3
"""Manage XiaoZhi search instances on a systemd host."""

import argparse
from contextlib import contextmanager
import fcntl
import getpass
import os
import select
import shutil
import stat
import subprocess
import sys
import termios
import time
import tty
from datetime import datetime, timezone
from pathlib import Path
from tempfile import NamedTemporaryFile, TemporaryDirectory

from mcp_archive import (AGENT_ID, ARCHIVE_NAME, DEFAULT_MODEL, LEGACY_HASH, MAX_ARCHIVE,
                         RUNTIME_FILES, TEMPLATE, Agent, Backup, Credentials, crypt,
                         decode_backup, digest, encode_backup, save_archive, validate_runtime)

HERE = Path(__file__).resolve().parent
APP = Path("/opt/xiaozhi-mcp")
AGENTS = Path("/etc/xiaozhi-mcp/agents")
UNIT_DIR = Path("/etc/systemd/system")
LEGACY_ENV = Path("/etc/xiaozhi-mcp.env")
LEGACY_SERVICE = "xiaozhi-mcp.service"
BRIDGE = "https://github.com/78/mcp-calculator.git"
BRIDGE_REVISION = "c537f71d61fd73b47d6c8955b5df6d3721acf4e4"
BRIDGE_SHA256 = "31af96a0bd83062251bafe31c22cc01dc02a6b687c5775c5f70e3cf552372df8"
UNIT = b"""[Unit]
Description=XiaoZhi MCP Web Search Bridge (%i)
Wants=network-online.target
After=network-online.target

[Service]
Type=simple
DynamicUser=yes
User=xzmcp-%i
WorkingDirectory=/opt/xiaozhi-mcp
EnvironmentFile=/etc/xiaozhi-mcp/agents/%i.env
Environment=PYTHONDONTWRITEBYTECODE=1
ExecStart=/opt/xiaozhi-mcp/.venv/bin/python /opt/xiaozhi-mcp/mcp_pipe.py /opt/xiaozhi-mcp/web_search.py
Restart=on-failure
RestartSec=10s
TimeoutStopSec=20s
NoNewPrivileges=yes
PrivateTmp=yes
PrivateDevices=yes
ProtectSystem=strict
ProtectHome=yes
ProtectProc=invisible
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectControlGroups=yes
RestrictSUIDSGID=yes
RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6
LockPersonality=yes
MemoryMax=512M

[Install]
WantedBy=multi-user.target
"""


class OperationError(Exception):
    pass


def console_menu(title, options):
    if not options:
        return None
    fd = sys.stdin.fileno()
    if not os.isatty(fd) or not sys.stdout.isatty():
        raise OperationError("此菜单需要交互式终端。")
    index = 0
    first = 0
    settings = termios.tcgetattr(fd)
    try:
        tty.setcbreak(fd)
        while True:
            first = min(index, max(first, index - 11))
            lines = [f"\033[2J\033[H{title}\n"]
            for number in range(first, min(len(options), first + 12)):
                line = f"  {options[number]}"
                lines.append(f"\033[7m{line}\033[0m" if number == index else line)
            lines.append("\n↑ / ↓ 选择，Enter 确认，Esc 返回")
            print("\n".join(lines), flush=True)
            char = os.read(fd, 1)
            if char in (b"\r", b"\n"):
                return index
            if not char:
                return None
            if char != b"\x1b":
                continue
            if not select.select([fd], [], [], 0.25)[0]:
                return None
            prefix = os.read(fd, 1)
            if prefix not in (b"[", b"O") or not select.select([fd], [], [], 0.25)[0]:
                continue
            arrow = os.read(fd, 1)
            if arrow == b"A":
                index = max(0, index - 1)
            elif arrow == b"B":
                index = min(len(options) - 1, index + 1)
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, settings)


def confirm(message):
    return console_menu(message, ["取消（默认）", "确认"]) == 1


def run(*args, capture=False, check=True):
    try:
        return subprocess.run(args, capture_output=capture, check=check, text=True)
    except (OSError, subprocess.CalledProcessError) as exc:
        raise OperationError(f"{Path(args[0]).name} 执行失败。") from exc


def systemctl(*args, capture=False, check=True):
    return run("systemctl", *args, capture=capture, check=check)


def unit_name(name):
    if AGENT_ID.fullmatch(name) is None:
        raise ValueError("实例名使用 1 至 20 位小写英文字母、数字和连字符。")
    return f"xiaozhi-mcp@{name}.service"


def agent_file(name):
    unit_name(name)
    return AGENTS / f"{name}.env"


def names():
    return sorted(p.stem for p in AGENTS.glob("*.env")
                  if p.is_file() and not p.is_symlink() and AGENT_ID.fullmatch(p.stem))


def exists(path):
    return path.exists() or path.is_symlink()


def atomic_write(path, data, mode):
    if path.is_symlink():
        raise OperationError(f"拒绝覆盖符号链接 {path}。")
    with NamedTemporaryFile(dir=path.parent, prefix=".xiaozhi-mcp-", delete=False) as output:
        temporary = Path(output.name)
        try:
            os.fchmod(output.fileno(), mode)
            output.write(data)
            output.flush()
            os.fsync(output.fileno())
            os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)


def active(unit):
    return systemctl("is-active", "--quiet", unit, check=False).returncode == 0


def enabled(unit):
    return systemctl("is-enabled", "--quiet", unit, check=False).returncode == 0


def wait_connected(unit, timeout=25):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        invocation = systemctl("show", unit, "-p", "InvocationID", "--value", capture=True).stdout.strip()
        if len(invocation) == 32 and active(unit):
            journal = run("journalctl", f"_SYSTEMD_INVOCATION_ID={invocation}", "-n", "80",
                          "--no-pager", "-o", "cat", capture=True, check=False).stdout
            if ("Successfully connected to WebSocket server" in journal
                    and "Started server process:" in journal):
                return
        time.sleep(1)
    raise OperationError(f"{unit} 未在规定时间内连上小智并启动搜索工具。")


def current_runtime():
    revision_file = APP / ".bridge-revision"
    if revision_file.is_file():
        revision = revision_file.read_text().strip()
    else:
        revision = run("git", "-C", str(APP), "rev-parse", "HEAD", capture=True).stdout.strip()
    files = {name: (APP / name).read_bytes() for name in RUNTIME_FILES}
    validate_runtime(files, revision)
    return files, revision


def release_files(directory):
    """Get the pinned bridge and the search payload from this checkout."""
    run("bash", str(HERE / "deploymcp.sh"), "--extract", str(directory))
    run("git", "init", "--quiet", str(directory))
    run("git", "-C", str(directory), "fetch", "--no-tags", "--depth=1", BRIDGE, BRIDGE_REVISION)
    run("git", "-C", str(directory), "checkout", "--quiet", "--detach", BRIDGE_REVISION)
    files = {name: (directory / name).read_bytes() for name in RUNTIME_FILES}
    validate_runtime(files, BRIDGE_REVISION)
    if digest(files["mcp_pipe.py"]) != BRIDGE_SHA256:
        raise OperationError("桥接程序与锁定版本的摘要不符。")
    return files


def prepare_runtime(bundle=None):
    if exists(APP):
        if APP.is_symlink() or not (APP / ".venv/bin/python").is_file():
            raise OperationError("共享程序目录已存在但不完整，请检查后重试。")
        current = current_runtime()
        if bundle and current != (bundle.runtime, bundle.revision):
            raise OperationError("备份的共享程序版本与本机不同，请在空白服务器还原或先审查版本。")
        return
    packages = []
    if not shutil.which("git") and bundle is None:
        packages.append("git")
    if (not shutil.which("python3.12") or
            run("python3.12", "-c", "import ensurepip, venv", capture=True, check=False).returncode):
        packages += ["python3.12", "python3.12-venv", "ca-certificates"]
    if packages:
        run("apt-get", "update")
        run("apt-get", "install", "-y", *packages)
    if bundle is None:
        with TemporaryDirectory(dir="/run", prefix="xiaozhi-mcp-source-") as directory:
            files = release_files(Path(directory))
        revision = BRIDGE_REVISION
    else:
        files, revision = bundle.runtime, bundle.revision
    validate_runtime(files, revision)
    for filename in ("mcp_pipe.py", "web_search.py"):
        try:
            compile(files[filename], filename, "exec")
        except SyntaxError as exc:
            raise OperationError(f"{filename} 无法通过语法检查。") from exc
    APP.mkdir(mode=0o755)
    try:
        APP.chmod(0o755)
        for filename, data in files.items():
            atomic_write(APP / filename, data, 0o644)
        run("python3.12", "-m", "venv", str(APP / ".venv"))
        python = str(APP / ".venv/bin/python")
        run(python, "-m", "pip", "--disable-pip-version-check", "install", "--only-binary=:all:",
            "-r", str(APP / "requirements.lock"))
        run(python, "-m", "pip", "check")
        atomic_write(APP / ".bridge-revision", (revision + "\n").encode(), 0o644)
    except BaseException:
        shutil.rmtree(APP)
        raise


def ensure_template():
    path = UNIT_DIR / TEMPLATE
    if path.is_symlink() or (path.exists() and path.read_bytes() != UNIT):
        raise OperationError(f"{path} 存在非标准配置，请先检查。")
    if not path.exists():
        atomic_write(path, UNIT, 0o644)
        systemctl("daemon-reload")
    if AGENTS.is_symlink() or AGENTS.parent.is_symlink():
        raise OperationError("拒绝使用符号链接形式的配置目录。")
    AGENTS.mkdir(mode=0o700, parents=True, exist_ok=True)
    AGENTS.chmod(0o700)


def check_endpoint(endpoint, excluded=(), ignore_legacy=False):
    for name in names():
        if name not in excluded and Credentials.parse(agent_file(name).read_bytes()).endpoint == endpoint:
            raise OperationError(f"此接入点已配置在 {name}。")
    if LEGACY_ENV.is_file() and not ignore_legacy:
        if Credentials.parse(LEGACY_ENV.read_bytes()).endpoint == endpoint:
            raise OperationError("此接入点仍属于旧服务，请先完成迁移。")


def read_new_credentials(model=DEFAULT_MODEL):
    print("填写该智能体的接入点和 OpenAI Key。输入内容不会显示。")
    return Credentials(getpass.getpass("小智 MCP 接入点：").strip(),
                       getpass.getpass("OpenAI API Key：").strip(),
                       input(f"OpenAI 模型 [{model}]：").strip() or model)


def deployment_credentials(source):
    """Read the supplied root-only file without sourcing shell expressions."""
    fd = os.open(source, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o077:
            raise OperationError("部署配置必须是 root 持有且只有 root 可读的普通文件。")
        raw = stream.read(16385)
    if len(raw) > 16384:
        raise OperationError("部署配置超过 16 KiB。")
    return Credentials.parse(raw)


def deploy_instance(name, source=None):
    """Provision one instance, preserving other agents and existing credentials."""
    service = unit_name(name)
    path = agent_file(name)
    if AGENTS.parent.is_symlink() or AGENTS.is_symlink() or path.is_symlink():
        raise OperationError("拒绝通过符号链接操作实例配置。")
    cfg = deployment_credentials(source) if source is not None else None
    existing = path.exists()
    if existing:
        previous = Credentials.parse(path.read_bytes())
        if cfg is not None and cfg != previous:
            raise OperationError(f"{name} 已有不同配置。请在管理菜单中修改，未覆盖原配置。")
        cfg = previous
    elif cfg is None:
        if not sys.stdin.isatty():
            raise OperationError("首次部署需要交互终端，或通过 --env-file 指定配置。")
        cfg = read_new_credentials()
    check_endpoint(cfg.endpoint, excluded=(name,))
    prepare_runtime()
    ensure_template()
    if existing:
        # Repeating a successful deployment should never drop a live connection.
        running, autostart = active(service), enabled(service)
        try:
            if not autostart:
                systemctl("enable", service)
            if not running:
                systemctl("start", service)
                wait_connected(service)
        except BaseException:
            if not running:
                systemctl("stop", service, check=False)
            if not autostart:
                systemctl("disable", service, check=False)
            raise
        if running:
            print(f"{service} 已在运行，保留当前配置与连接，已启用开机自启。")
            return
    else:
        apply_instances({name: Agent(cfg.model, True, True, cfg)})
    print(f"{service} 已启用开机自启，已连接小智并启动搜索工具。")


def apply_instances(records):
    """Replace only the selected configurations and roll back on an unsuccessful start."""
    previous = {}
    changed = []
    for name, agent in records.items():
        cfg, service = agent_file(name), unit_name(name)
        if cfg.is_symlink():
            raise OperationError(f"拒绝覆盖 {cfg}。")
        if agent.credentials is None:
            raise OperationError(f"{name} 缺少凭据。")
        previous[name] = (cfg.read_bytes() if cfg.exists() else None, enabled(service), active(service))
    try:
        for name in records:
            changed.append(name)
            if previous[name][2]:
                systemctl("stop", unit_name(name))
        for name, agent in records.items():
            service = unit_name(name)
            atomic_write(agent_file(name), agent.credentials.encode(), 0o600)
            systemctl("enable" if agent.enabled else "disable", service)
            if agent.running:
                systemctl("start", service)
                wait_connected(service)
    except BaseException:
        print("正在尝试回退选定的实例。", file=sys.stderr)
        errors = []
        for name in changed:
            systemctl("stop", unit_name(name), check=False)
        for name in reversed(changed):
            service = unit_name(name)
            try:
                old, was_enabled, was_running = previous[name]
                if old is None:
                    systemctl("disable", service)
                    agent_file(name).unlink(missing_ok=True)
                else:
                    atomic_write(agent_file(name), old, 0o600)
                    systemctl("enable" if was_enabled else "disable", service)
                    if was_running:
                        systemctl("start", service)
            except (OperationError, OSError):
                errors.append(name)
        if errors:
            print(f"这些实例需要人工检查：{', '.join(errors)}", file=sys.stderr)
        raise


def build_backup(selected):
    files, revision = current_runtime()
    configs = {}
    for name in selected:
        cfg = Credentials.parse(agent_file(name).read_bytes())
        configs[name] = Agent(cfg.model, enabled(unit_name(name)), active(unit_name(name)), cfg)
    return Backup(files, revision, configs, UNIT)


def prompt_passphrase(new=False):
    password = getpass.getpass("设置备份密码：" if new else "解密密码：")
    if not password or (new and password != getpass.getpass("再次输入密码：")):
        raise OperationError("密码不能为空，两次输入必须一致。")
    return password


def store_backup(backup, directory, password=None):
    tag = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    suffix = ".tar.gz.gpg" if password else ".tar.gz"
    path = directory / f"xiaozhi-mcp-{tag}{suffix}"
    data = encode_backup(backup, password is not None)
    save_archive(path, crypt(data, password) if password else data)
    if directory == HERE and os.environ.get("SUDO_UID", "").isdigit() and os.environ.get("SUDO_GID", "").isdigit():
        os.chown(path, int(os.environ["SUDO_UID"]), int(os.environ["SUDO_GID"]))
    return path


def read_backup(path, password=None):
    if path.is_symlink() or not path.is_file() or path.stat().st_size > MAX_ARCHIVE + 65536:
        raise OperationError("备份不可用或大小超过上限。")
    encrypted = path.name.endswith(".gpg")
    data = path.read_bytes()
    if encrypted:
        data = crypt(data, password or prompt_passphrase(), decrypt=True)
    return decode_backup(data, encrypted)


def select_agent(title):
    available = names()
    if not available:
        print("还没有配置智能体。")
        return None
    choice = console_menu(title, available)
    return None if choice is None else available[choice]


def backup_menu():
    available = names()
    if not available:
        print("还没有可备份的智能体。")
        return
    choice = console_menu("备份范围", ["全部智能体", *available])
    if choice is None:
        return
    selected = available if choice == 0 else [available[choice - 1]]
    variant = console_menu("备份类型", ["普通备份（不含凭据）", "完整加密备份"])
    if variant is None:
        return
    path = store_backup(build_backup(selected), HERE, prompt_passphrase(new=True) if variant == 1 else None)
    print(f"备份已保存：{path}")


def restore_menu():
    paths = sorted((p for p in HERE.iterdir() if p.is_file() and not p.is_symlink()
                    and ARCHIVE_NAME.fullmatch(p.name)), key=lambda p: p.name, reverse=True)
    if not paths:
        print(f"{HERE} 中没有备份文件。")
        return
    choice = console_menu("选择备份", [p.name for p in paths])
    if choice is None:
        return
    bundle = read_backup(paths[choice])
    if bundle.version == 2 and bundle.unit != UNIT:
        raise OperationError("备份使用不同的服务模板，请检查版本后还原。")
    available = list(bundle.agents)
    selection = console_menu("还原范围", ["全部备份实例", *available])
    if selection is None:
        return
    source_names = available if selection == 0 else [available[selection - 1]]
    target_names = source_names[:]
    if len(target_names) == 1:
        target_names[0] = input(f"目标实例名 [{target_names[0]}]：").strip() or target_names[0]
    for target in target_names:
        unit_name(target)
    collisions = sorted(set(target_names) & set(names()))
    if collisions and not confirm(f"覆盖这些现有实例？ {', '.join(collisions)}"):
        return
    restore_records(bundle, dict(zip(target_names, source_names)))


def restore_records(bundle, mapping):
    records = {}
    endpoints = set()
    for name, source in mapping.items():
        agent = bundle.agents[source]
        cfg = agent.credentials
        if cfg is None:
            if agent_file(name).is_file():
                cfg = Credentials.parse(agent_file(name).read_bytes(), agent.model)
            else:
                print(f"为 {name} 输入凭据。")
                cfg = read_new_credentials(agent.model)
        check_endpoint(cfg.endpoint, excluded=mapping)
        if cfg.endpoint in endpoints:
            raise OperationError("待还原的实例包含重复的小智接入点。")
        endpoints.add(cfg.endpoint)
        records[name] = Agent(cfg.model, agent.enabled, agent.running, cfg)
    prepare_runtime(bundle)
    ensure_template()
    apply_instances(records)
    print(f"已还原：{', '.join(records)}。")


def migrate(name, backup_dir, password):
    """Back up and verify the old instance before switching the live endpoint."""
    cfg_path = agent_file(name)
    old_unit_path = UNIT_DIR / LEGACY_SERVICE
    if not LEGACY_ENV.is_file() or not old_unit_path.is_file():
        raise OperationError("找不到待迁移的旧版配置或服务。")
    template_path = UNIT_DIR / TEMPLATE
    old_cfg, old_unit = LEGACY_ENV.read_bytes(), old_unit_path.read_bytes()
    if digest(old_unit) != LEGACY_HASH or LEGACY_ENV.is_symlink() or old_unit_path.is_symlink():
        raise OperationError("旧服务有自定义配置，请检查后再迁移。")
    if systemctl("show", LEGACY_SERVICE, "-p", "DropInPaths", "--value", capture=True).stdout.strip():
        raise OperationError("旧服务有额外的 systemd 配置，请先审查。")
    if exists(cfg_path):
        raise OperationError(f"实例 {name} 已存在。")
    cfg = Credentials.parse(old_cfg)
    check_endpoint(cfg.endpoint, ignore_legacy=True)
    files, revision = current_runtime()
    state = Agent(cfg.model, enabled(LEGACY_SERVICE), active(LEGACY_SERVICE), cfg)
    backup_dir.mkdir(mode=0o700, parents=True, exist_ok=True)
    if backup_dir.is_symlink() or backup_dir.stat().st_mode & 0o077:
        raise OperationError("迁移备份目录须为仅 root 可访问的真实目录。")
    archive = store_backup(Backup(files, revision, {name: state}, UNIT), backup_dir, password)
    verified = read_backup(archive, password)
    if (verified.runtime != files or verified.revision != revision
            or verified.unit != UNIT or verified.agents != {name: state}):
        raise OperationError("迁移备份复读校验失败。")
    print(f"迁移前的加密备份已验证：{archive}")
    template_existed = template_path.exists()
    prepare_runtime()
    ensure_template()

    try:
        systemctl("disable", "--now", LEGACY_SERVICE)
        # Verify the endpoint while switching, even if this was a stopped installation.
        apply_instances({name: Agent(cfg.model, state.enabled, True, cfg)})
        if not state.running:
            systemctl("stop", unit_name(name))
        LEGACY_ENV.unlink()
        old_unit_path.unlink()
        systemctl("daemon-reload")
    except BaseException:
        print("迁移失败，尝试恢复旧服务。", file=sys.stderr)
        systemctl("disable", "--now", unit_name(name), check=False)
        cfg_path.unlink(missing_ok=True)
        if not template_existed and not names():
            template_path.unlink(missing_ok=True)
        if not LEGACY_ENV.exists():
            atomic_write(LEGACY_ENV, old_cfg, 0o600)
        if not old_unit_path.exists():
            atomic_write(old_unit_path, old_unit, 0o644)
        systemctl("daemon-reload")
        systemctl("enable" if state.enabled else "disable", LEGACY_SERVICE)
        if state.running:
            systemctl("start", LEGACY_SERVICE)
            wait_connected(LEGACY_SERVICE)
        raise
    print(f"迁移完成：{unit_name(name)}。")


def show_status():
    for name in names():
        cfg = Credentials.parse(agent_file(name).read_bytes())
        print(f"{name}: {'运行中' if active(unit_name(name)) else '已停止'}"
              f" | {'开机自启' if enabled(unit_name(name)) else '手动启动'} | {cfg.model}")
    if LEGACY_ENV.exists():
        print("发现待迁移的旧版 xiaozhi-mcp 服务。")


def manage_menu(maintenance=None):
    while True:
        options = [
            "添加智能体", "修改智能体配置", "查看实例状态", "启停实例", "备份 / 还原",
            "迁移旧版单实例", "韩语唤醒服务",
        ]
        if maintenance:
            options += ["检查当前源码与服务版本", "备份并升级已安装服务", "回滚上次服务升级", "创建全服务加密快照"]
        command = console_menu("小智服务器管理", options + ["退出"])
        if command in (None, len(options)):
            return
        try:
            if command == 0:
                name = input("实例名（例如 home）：").strip()
                if exists(agent_file(name)):
                    raise OperationError("实例已存在。")
                cfg = read_new_credentials()
                check_endpoint(cfg.endpoint)
                prepare_runtime()
                ensure_template()
                apply_instances({name: Agent(cfg.model, True, True, cfg)})
            elif command == 1:
                name = select_agent("选择要修改的实例")
                if name:
                    old = Credentials.parse(agent_file(name).read_bytes())
                    print("直接回车可保留原值。")
                    cfg = Credentials(getpass.getpass("小智 MCP 接入点：").strip() or old.endpoint,
                                      getpass.getpass("OpenAI API Key：").strip() or old.key,
                                      input(f"OpenAI 模型 [{old.model}]：").strip() or old.model)
                    check_endpoint(cfg.endpoint, excluded=(name,))
                    apply_instances({name: Agent(cfg.model, enabled(unit_name(name)), active(unit_name(name)), cfg)})
            elif command == 2:
                show_status()
            elif command == 3:
                name = select_agent("选择要启停的实例")
                if name:
                    action = console_menu(f"管理 {name}", ["取消", "启动并设为开机自启", "停止并关闭开机自启"])
                    if action in (1, 2):
                        systemctl("enable" if action == 1 else "disable", "--now", unit_name(name))
                        if action == 1:
                            wait_connected(unit_name(name))
            elif command == 4:
                backup_shell()
            elif command == 5 and confirm("迁移旧服务？旧端点会短暂断开，失败时尝试回退。"):
                name = input("旧智能体的实例名 [office]：").strip() or "office"
                migrate(name, Path("/var/backups/xiaozhi-mcp"), prompt_passphrase(new=True))
            elif command == 6:
                action = console_menu("韩语唤醒服务", ["查看服务状态", "生成一次性配对码", "返回"])
                if action in (0, 1):
                    run("bash", str(HERE / "ko_wake_admin.sh"), ("status", "pair-code")[action])
            elif command == 7:
                maintenance("check")
            elif command in (8, 9) and confirm("操作可能短暂中断服务。继续？"):
                maintenance("upgrade" if command == 8 else "rollback")
            elif command == 10:
                maintenance("backup")
        except (ValueError, OperationError, OSError) as exc:
            print(f"操作未完成：{exc}", file=sys.stderr)
        input("\n按 Enter 返回菜单。")


def backup_shell():
    choice = console_menu("小智 MCP 备份和还原", ["备份", "还原", "返回"])
    if choice == 0:
        backup_menu()
    elif choice == 1:
        restore_menu()


@contextmanager
def management_lock():
    if os.geteuid() != 0 or not Path("/run/systemd/system").is_dir():
        raise OperationError("请在使用 systemd 的 Linux 服务器上以 root 或 sudo 运行。")
    with open("/run/lock/xiaozhi-mcp-deploy.lock", "a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise OperationError("另一个 MCP 管理操作正在运行。") from exc
        yield


def main():
    parser = argparse.ArgumentParser(description="小智 MCP 多智能体管理")
    commands = parser.add_subparsers(dest="operation")
    commands.add_parser("backup-menu")
    commands.add_parser("status")
    commands.add_parser("print-template")
    deploy = commands.add_parser("deploy", help="部署并启动搜索实例，复用已有配置")
    deploy.add_argument("--instance", default="home")
    deploy.add_argument("--env-file", type=Path)
    migration = commands.add_parser("migrate")
    migration.add_argument("--instance", required=True)
    migration.add_argument("--backup-dir", type=Path, default=Path("/var/backups/xiaozhi-mcp"))
    migration.add_argument("--passphrase-file", type=Path)
    options = parser.parse_args()
    if options.operation == "print-template":
        sys.stdout.buffer.write(UNIT)
        return
    with management_lock():
        if options.operation == "deploy":
            deploy_instance(options.instance, options.env_file)
        elif options.operation == "migrate":
            file = options.passphrase_file
            if file:
                info = file.lstat()
                if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o077:
                    raise OperationError("密码文件必须为 root 持有且只有 root 可读取。")
                password = file.read_text().rstrip("\r\n")
                if not password or "\n" in password or "\r" in password:
                    raise OperationError("密码文件必须包含一行非空密码。")
            else:
                password = prompt_passphrase(new=True)
            migrate(options.instance, options.backup_dir, password)
        elif options.operation == "status":
            show_status()
        elif options.operation == "backup-menu":
            backup_shell()
        else:
            manage_menu()


if __name__ == "__main__":
    try:
        main()
    except (OperationError, ValueError, OSError, EOFError, KeyboardInterrupt) as exc:
        print(f"操作未完成：{exc or '已取消'}", file=sys.stderr)
        sys.exit(1)
