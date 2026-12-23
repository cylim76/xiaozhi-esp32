"""In-place upgrades of existing XiaoZhi services. Never rewrite live credentials or units."""

import argparse
from dataclasses import dataclass
from datetime import datetime, timezone
import fcntl
import http.client
import json
import os
from pathlib import Path
import shlex
import shutil
import signal
import sqlite3
import ssl
import sys
from tempfile import TemporaryDirectory
import time

import mcp_admin as m
from mcp_archive import Credentials, DEPENDENCY, RUNTIME_FILES, TEMPLATE, digest
import service_snapshot as snapshot

KO = Path("/opt/xiaozhi-ko-wake")
KO_UNIT = "xiaozhi-ko-wake.service"
KO_CONFIG = Path("/etc/xiaozhi-ko-wake")
KO_DB = Path("/var/lib/xiaozhi-ko-wake/wake.sqlite3")
KO_LOCK = Path("/run/lock/xiaozhi-ko-wake.lock")
KO_FILES = ("ko_wake_service.py", "ko_wake_generator.py", "ko_wake_requirements.txt", "ko_wake_admin.sh")
HISTORY = Path("/opt/.xiaozhi-upgrades")
REVISION = ".bridge-revision"


@dataclass
class Service:
    app: Path
    units: list
    files: tuple
    config: list
    port: int = 0
    cert: Path | None = None

    def version(self, directory):
        return {name: digest((directory / name).read_bytes()) for name in self.files
                if (directory / name).is_file()}


def regular(path):
    if path.is_symlink() or not path.is_file():
        raise m.OperationError(f"缺少标准文件或存在符号链接 {path}。")
    return path


def korean_service():
    unit = regular(m.UNIT_DIR / KO_UNIT)
    entries = [shlex.split(line.removeprefix("ExecStart=")) for line in unit.read_text().splitlines()
               if line.startswith("ExecStart=")]
    prefix = [str(KO / ".venv/bin/python"), "-u", str(KO / KO_FILES[0]), "--state-dir",
              str(KO_DB.parent), "serve", "--bind"]
    error = m.OperationError("韩语服务启动参数或状态目录非标准，请先人工核对。")
    if len(entries) != 1 or entries[0][:7] != prefix:
        raise error
    args = entries[0][7:]
    if len(args) < 3 or args[1] != "--port" or not args[2].isdigit() or not 1 <= int(args[2]) <= 65535:
        raise error
    config, cert = [unit], None
    if args[0] == "0.0.0.0":
        cert, key = KO_CONFIG / "fullchain.pem", KO_CONFIG / "privkey.pem"
        if args[3:] != ["--cert", str(cert), "--key", str(key)] or KO_CONFIG.is_symlink():
            raise error
        config += [regular(cert), regular(key)]
    elif args[0] != "127.0.0.1" or args[3:]:
        raise error
    if KO_DB.parent.is_symlink():
        raise error
    regular(KO_DB)
    return Service(KO, [KO_UNIT], KO_FILES, config, int(args[2]), cert)


def inventory():
    if m.exists(m.LEGACY_ENV) or m.exists(m.UNIT_DIR / m.LEGACY_SERVICE):
        raise m.OperationError("请先在管理菜单中迁移旧版 MCP 单实例。")
    services = {}
    if m.AGENTS.is_symlink() or m.AGENTS.parent.is_symlink():
        raise m.OperationError("MCP 配置目录不能是符号链接。")
    configs = sorted(m.AGENTS.glob("*.env"))
    template = m.UNIT_DIR / TEMPLATE
    if configs:
        if regular(template).read_bytes() != m.UNIT:
            raise m.OperationError("MCP 模板有自定义修改，请先人工核对。")
        for path in configs:
            Credentials.parse(regular(path).read_bytes())
        services["mcp"] = Service(m.APP, [m.unit_name(p.stem) for p in configs],
                                  (*RUNTIME_FILES, REVISION), [template, *configs])
    elif m.exists(m.APP):
        raise m.OperationError("发现没有实例配置的 MCP 程序目录，请先检查。")
    if m.exists(m.UNIT_DIR / KO_UNIT) or m.exists(KO):
        services["ko"] = korean_service()
    for service in services.values():
        app = service.app
        if (app.is_symlink() or (app / ".venv").is_symlink() or
                not (app / ".venv/bin/python").is_file() or app.stat().st_uid != os.geteuid()
                or app.stat().st_mode & 0o022):
            raise m.OperationError(f"{app} 程序目录不完整或权限不安全。")
        for name in service.files:
            if name != REVISION or m.exists(app / name):
                regular(app / name)
        for unit in service.units:
            if m.systemctl("show", unit, "-p", "DropInPaths", "--value", capture=True).stdout.strip():
                raise m.OperationError(f"{unit} 含自定义 systemd 覆盖配置。")
    return services


def current_states(services):
    states = {}
    for service in services.values():
        for unit in service.units:
            state = m.systemctl("show", unit, "-p", "ActiveState", "--value", capture=True).stdout.strip()
            if state not in ("active", "inactive"):
                raise m.OperationError(f"{unit} 状态异常或正在切换，请先检查。")
            states[unit] = {"active": state == "active", "enabled": m.enabled(unit)}
    return states


def payload(name, check=False):
    if name == "ko":
        return {file: regular(m.HERE / file).read_bytes() for file in KO_FILES}
    current, revision = m.current_runtime()
    with TemporaryDirectory() as temp:
        directory = Path(temp)
        if check or (revision == m.BRIDGE_REVISION and digest(current["mcp_pipe.py"]) == m.BRIDGE_SHA256):
            m.run("bash", str(m.HERE / "deploymcp.sh"), "--extract", temp)
            files = {file: (directory / file).read_bytes() for file in RUNTIME_FILES[1:]}
            files["mcp_pipe.py"] = current["mcp_pipe.py"]
        else:
            files = m.release_files(directory)
    m.validate_runtime(files, m.BRIDGE_REVISION)
    files[REVISION] = (m.BRIDGE_REVISION + "\n").encode()
    return files


def stage(app, dest, files):
    """Build and validate dependencies away from the service path before downtime."""
    lock = "requirements.lock" if app == m.APP else "ko_wake_requirements.txt"
    requirements = files[lock].decode().splitlines()
    if not requirements or any(not DEPENDENCY.fullmatch(line) for line in requirements):
        raise m.OperationError("依赖清单必须使用固定版本。")
    rebuild = (app / lock).read_bytes() != files[lock]
    ignore = ["__pycache__"]
    if rebuild:
        ignore.append(".venv")
    shutil.copytree(app, dest, symlinks=True, ignore=shutil.ignore_patterns(*ignore))
    for file, data in files.items():
        if file.endswith(".py"):
            compile(data, file, "exec")
        m.atomic_write(dest / file, data, 0o644)
    env = dest / ".venv"
    python = str(env / "bin/python")
    if rebuild:
        # The final service account needs read/execute access to the rebuilt venv.
        mask = os.umask(0o022)
        try:
            m.run("python3.12" if app == m.APP else "python3", "-m", "venv", str(env))
            m.run(python, "-m", "pip", "--disable-pip-version-check", "install",
                  "--only-binary=:all:", "-r", str(dest / lock))
        finally:
            os.umask(mask)
        # Entry-point shebangs and activation scripts must reference the final venv path.
        for entry in (env / "bin").iterdir():
            if entry.is_symlink() or not entry.is_file():
                continue
            content = entry.read_bytes()
            if b"\0" not in content and bytes(env) in content:
                entry.write_bytes(content.replace(bytes(env), bytes(app / ".venv")))
    m.run(python, "-I", "-B", "-m", "pip", "check")
    if app == KO:
        m.run("bash", "-n", str(dest / "ko_wake_admin.sh"))
        m.run("ffmpeg", "-version", capture=True)
        m.run(python, "-I", "-B", "-c", "import edge_tts, pymicro_features")
    else:
        m.run(python, "-I", "-B", "-c", "import dotenv, httpx, websockets; from mcp.server.fastmcp import FastMCP")


def wake_health(service):
    for _ in range(12):
        if service.cert:
            # Match the installed certificate even when its IP/DNS name isn't localhost.
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
            context.check_hostname = False
            context.load_verify_locations(cafile=str(service.cert))
            context.verify_flags |= ssl.VERIFY_X509_PARTIAL_CHAIN
            conn = http.client.HTTPSConnection("127.0.0.1", service.port, timeout=2, context=context)
        else:
            conn = http.client.HTTPConnection("127.0.0.1", service.port, timeout=2)
        try:
            if service.cert:
                conn.connect()
                leaf = service.cert.read_text().split("-----END CERTIFICATE-----", 1)[0]
                if conn.sock.getpeercert(binary_form=True) != ssl.PEM_cert_to_DER_cert(
                        leaf + "-----END CERTIFICATE-----"):
                    raise m.OperationError("韩语服务证书与本机配置不符。")
            conn.request("GET", "/health")
            response = conn.getresponse()
            result = json.loads(response.read(4096))
            if (response.status == 200 and isinstance(result, dict) and
                    result.get("service") == "xiaozhi-ko-wake" and m.active(KO_UNIT)):
                return
        except (OSError, http.client.HTTPException, ValueError):
            pass
        finally:
            conn.close()
        time.sleep(0.5)
    raise m.OperationError("韩语服务未通过本机 /health 检查。")


def start_and_verify(running, devices=None):
    errors = []
    for unit in running:
        try:
            m.systemctl("start", unit)
            if unit == KO_UNIT:
                wake_health(korean_service())
            else:
                m.wait_connected(unit)
        except (OSError, m.OperationError, ValueError) as exc:
            print(exc, file=sys.stderr)
            errors.append(unit)
    if errors:
        raise m.OperationError(f"启动验证失败 {', '.join(errors)}。")
    if devices is not None and not devices <= snapshot.paired_devices(KO_DB, check_busy=False):
        raise m.OperationError("韩语配对记录校验失败。")


def app_path(name):
    return {"ko": KO, "mcp": m.APP}[name]


def recover(plan, devices=None):
    """Idempotent even if the host stopped between the two directory renames."""
    work = HISTORY / plan["tag"]
    if any((work / f"old-{name}").exists() for name in plan["versions"]):
        for unit in plan["running"]:
            m.systemctl("stop", unit)
    for name in plan["versions"]:
        old, app = work / f"old-{name}", app_path(name)
        if old.exists():
            if app.exists():
                app.rename(work / f"failed-{name}")
            old.rename(app)
        if not app.is_dir():
            raise m.OperationError(f"{app} 回滚目录缺失，请保留快照并人工检查。")
    start_and_verify(plan["running"], devices)
    (HISTORY / "pending.json").unlink()
    print("已回滚并验证原服务。")


def switch(plan, paired):
    pending = HISTORY / "pending.json"
    work = HISTORY / plan["tag"]
    m.atomic_write(pending, json.dumps(plan).encode(), 0o600)
    try:
        for unit in plan["running"]:
            m.systemctl("stop", unit)
        for name in plan["versions"]:
            app = app_path(name)
            app.rename(work / f"old-{name}")
            (work / f"new-{name}").rename(app)
        start_and_verify(plan["running"], paired)
        pending.replace(HISTORY / "last.json")
    except BaseException:
        if pending.exists():
            print("切换未通过，正在恢复原服务。", file=sys.stderr)
            try:
                recover(plan, paired)
            except BaseException as exc:
                raise m.OperationError("回滚未完成，请检查服务后运行 sudo bash deploy.sh rollback。") from exc
        raise


def backup(tag, services, states):
    files = [path for service in services.values() for path in service.config]
    for service in services.values():
        files.extend(service.app / file for file in service.version(service.app))
    return snapshot.save(tag, files, states, KO_DB if "ko" in services else None)


def upgrade(operation):
    pending = HISTORY / "pending.json"
    last = HISTORY / "last.json"
    if m.exists(HISTORY):
        snapshot.private_dir(HISTORY)
    if m.exists(pending):
        if operation != "rollback":
            raise m.OperationError("检测到未完成的切换，请先执行 sudo bash deploy.sh rollback。")
        recover(json.loads(regular(pending).read_bytes()))
        return
    services = inventory()
    if not services:
        raise m.OperationError("未找到已安装服务，请先通过 deploy.sh 安装。")
    tag = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    if operation == "backup":
        backup(tag, services, current_states(services))
        return
    rollback = operation == "rollback"
    targets = {}
    if rollback:
        if not last.exists():
            raise m.OperationError("没有可回滚的升级记录。")
        previous = json.loads(regular(last).read_bytes())
        if previous["rollback"]:
            raise m.OperationError("最近一次升级已撤回。")
        for name, version in previous["versions"].items():
            if name not in services or services[name].version(services[name].app) != version:
                raise m.OperationError("升级后程序已变动，拒绝覆盖。")
            source = HISTORY / previous["tag"] / f"old-{name}"
            if (not (source / ".venv/bin/python").is_file() or
                    services[name].version(source) != previous["original"][name]):
                raise m.OperationError("回滚目录不完整或程序摘要不符。")
            targets[name] = source
    else:
        for name, service in services.items():
            files = payload(name, check=operation == "check")
            changed = [file for file, data in files.items()
                       if not (service.app / file).exists() or (service.app / file).read_bytes() != data]
            if name == "mcp" and digest(files["mcp_pipe.py"]) != m.BRIDGE_SHA256:
                changed.append("mcp_pipe.py")
            print(f"{service.app.name} " + ("待更新 " + ", ".join(changed) if changed else "已与当前源码一致"))
            if changed:
                targets[name] = files
    if not targets or operation == "check":
        return

    snapshot.private_dir(HISTORY)
    original = {name: services[name].version(services[name].app) for name in targets}
    work = HISTORY / tag
    work.mkdir(mode=0o700)
    versions = {}
    try:
        for name, source in targets.items():
            service = services[name]
            dest = work / f"new-{name}"
            if service.app.stat().st_dev != work.stat().st_dev:
                raise m.OperationError("程序和回滚目录必须在同一文件系统。")
            if rollback:
                shutil.copytree(source, dest, symlinks=True)
            else:
                stage(service.app, dest, source)
            versions[name] = service.version(dest)
        states = current_states(services)
        devices = backup(tag, services, states)
        if any(services[n].version(services[n].app) != original[n] for n in targets):
            raise m.OperationError("准备期间程序已变动，请重新检查。")
        if current_states(services) != states:
            raise m.OperationError("服务状态在备份期间发生了变化，已取消切换。")
        if "ko" in targets and devices != snapshot.paired_devices(KO_DB):
            raise m.OperationError("备份期间配对记录发生变化，请重新执行升级。")
    except BaseException:
        shutil.rmtree(work)
        raise

    running = [unit for name in targets for unit in services[name].units if states[unit]["active"]]
    switch(dict(tag=tag, versions=versions, original=original, running=running, rollback=rollback),
           devices if "ko" in targets else None)
    print("已撤回最近一次服务升级。" if rollback else "服务升级完成，原配置及启停设置已保留。")


def maintain(operation):
    with KO_LOCK.open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise m.OperationError("另一个韩语服务管理操作正在运行。") from exc
        mask = os.umask(0o077)
        try:
            upgrade(operation)
        except (sqlite3.Error, SyntaxError, shutil.Error) as exc:
            raise m.OperationError("数据库、源码或文件操作失败，请检查服务及磁盘空间。") from exc
        finally:
            os.umask(mask)


def interrupted(signum, frame):
    raise KeyboardInterrupt


def main():
    parser = argparse.ArgumentParser()
    modes = parser.add_subparsers(dest="mode", required=True)
    modes.add_parser("upgrade").add_argument("--check", action="store_true")
    modes.add_parser("backup")
    modes.add_parser("rollback")
    modes.add_parser("menu")
    args = parser.parse_args()
    # Existing MCP installs from the menu create a venv readable by DynamicUser.
    os.umask(0o022 if args.mode == "menu" else 0o077)
    for sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, interrupted)
    with m.management_lock():
        if args.mode == "menu":
            m.manage_menu(maintain)
        else:
            maintain("check" if getattr(args, "check", False) else args.mode)


if __name__ == "__main__":
    try:
        main()
    except (m.OperationError, ValueError, OSError, EOFError, KeyboardInterrupt) as exc:
        print(f"操作未完成：{exc or '已取消'}", file=sys.stderr)
        sys.exit(1)
