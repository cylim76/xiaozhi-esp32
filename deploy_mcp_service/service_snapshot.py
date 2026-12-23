"""Verified, encrypted, host-local recovery snapshots for the two services."""

from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import sqlite3
import subprocess
import tarfile
from tempfile import TemporaryDirectory

from mcp_admin import OperationError, atomic_write, exists

BACKUPS = Path("/var/backups/xiaozhi-services")
KEY = Path("/etc/xiaozhi-upgrade/backup.key")


def private_dir(path):
    path.mkdir(mode=0o700, parents=True, exist_ok=True)
    info = path.lstat()
    if path.is_symlink() or info.st_uid != os.geteuid() or info.st_mode & 0o077:
        raise OperationError(f"{path} 必须是仅 root 可访问的真实目录。")


def backup_key():
    private_dir(KEY.parent)
    if not exists(KEY):
        if any(BACKUPS.glob("*.gpg")):
            raise OperationError("已有历史快照但缺少备份密钥，请先找回原密钥。")
        atomic_write(KEY, (secrets.token_hex(32) + "\n").encode(), 0o600)
    info = KEY.lstat()
    if (KEY.is_symlink() or not KEY.is_file() or info.st_uid != os.geteuid()
            or info.st_mode & 0o077 or info.st_size != 65
            or not re.fullmatch(rb"[a-f0-9]{64}\n", KEY.read_bytes())):
        raise OperationError("升级快照密钥文件不安全或损坏。")
    return KEY


def gpg(source, dest, decrypt=False):
    command = ["gpg", "--no-options", "--batch", "--pinentry-mode", "loopback",
               "--passphrase-fd", "0", "--no-symkey-cache", "--output", str(dest)]
    command += ["--decrypt"] if decrypt else ["--symmetric", "--cipher-algo", "AES256",
                                              "--compress-algo", "none"]
    with backup_key().open("rb") as key:
        try:
            subprocess.run([*command, "--", str(source)], stdin=key, capture_output=True,
                           timeout=180, check=True)
        except (OSError, subprocess.SubprocessError) as exc:
            raise OperationError("快照加密或解密失败，请检查 GnuPG 和磁盘空间。") from exc


def checksum(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.digest()


def paired_devices(path, snapshot=None, check_busy=True):
    """Use SQLite's backup API (including committed WAL pages), never copy a live DB."""
    with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True, timeout=5)) as db:
        if db.execute("PRAGMA quick_check").fetchone() != ("ok",):
            raise OperationError("韩语服务数据库检查失败。")
        if check_busy and db.execute("SELECT 1 FROM jobs WHERE state='running' LIMIT 1").fetchone():
            raise OperationError("韩语模型正在生成，请完成后重试。")
        devices = set(db.execute("SELECT token FROM devices"))
        if snapshot:
            with closing(sqlite3.connect(snapshot)) as target:
                db.backup(target)
                if target.execute("PRAGMA quick_check").fetchone() != ("ok",):
                    raise OperationError("配对数据库快照损坏。")
        return devices


def save(tag, files, states, database):
    """Only publish the encrypted archive after decrypting and comparing every byte."""
    private_dir(BACKUPS)
    archive = BACKUPS / f"{tag}.tar.gz.gpg"
    with TemporaryDirectory(dir=BACKUPS) as temp:
        work = Path(temp)
        metadata = work / "services.json"
        metadata.write_text(json.dumps(states, sort_keys=True))
        devices = set()
        if database:
            devices = paired_devices(database, work / database.name)
        plain = work / "snapshot.tar.gz"
        with tarfile.open(plain, "w:gz") as tar:
            tar.add(metadata, "services.json")
            for path in files:
                if path.is_symlink() or not path.is_file():
                    raise OperationError(f"不支持备份链接或特殊文件 {path}。")
                tar.add(path, str(path.relative_to("/")), recursive=False)
            if database:
                entry = tar.gettarinfo(str(work / database.name), str(database.relative_to("/")))
                entry.uid, entry.gid = database.stat().st_uid, database.stat().st_gid
                entry.uname = entry.gname = ""
                entry.mode = 0o600
                with (work / database.name).open("rb") as stream:
                    tar.addfile(entry, stream)
        encrypted = work / "snapshot.gpg"
        gpg(plain, encrypted)
        encrypted.chmod(0o600)
        gpg(encrypted, work / "verify", decrypt=True)
        if checksum(plain) != checksum(work / "verify"):
            raise OperationError("升级快照复读校验失败。")
        with encrypted.open("rb") as stream:
            os.fsync(stream.fileno())
        os.link(encrypted, archive)
    print(f"已验证加密快照 {archive}")
    return devices
