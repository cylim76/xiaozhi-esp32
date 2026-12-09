"""Credential parsing and portable backup format for the XiaoZhi MCP manager."""

import hashlib
import io
import json
import os
import re
import subprocess
import tarfile
from dataclasses import dataclass
from pathlib import Path
from tempfile import NamedTemporaryFile, TemporaryDirectory
from urllib.parse import urlsplit

RUNTIME_FILES = ("mcp_pipe.py", "web_search.py", "requirements.lock")
TEMPLATE = "xiaozhi-mcp@.service"
LEGACY_UNIT = "xiaozhi-mcp.service"
LEGACY_HASH = "71a025d70a36e30eee6e94ce66f9f2e3efc4ad2cb8abcaf06986ca6730b61e42"
DEFAULT_MODEL = "gpt-6.2-sol"
AGENT_ID = re.compile(r"[a-z0-9][a-z0-9-]{0,19}")
MODEL = re.compile(r"[A-Za-z0-9][A-Za-z0-9._:-]*")
REVISION = re.compile(r"(?:[a-f0-9]{40}|[a-f0-9]{64})")
ARCHIVE_NAME = re.compile(r"xiaozhi-mcp-\d{8}T\d{6}(?:\d{6})?Z\.tar\.gz(?:\.gpg)?")
DEPENDENCY = re.compile(r"[A-Za-z0-9_.-]+==[A-Za-z0-9_.+!-]+")
MAX_MEMBER = 262144
MAX_ARCHIVE = 1048576


@dataclass(frozen=True, repr=False)
class Credentials:
    endpoint: str
    key: str
    model: str

    def __post_init__(self):
        try:
            parsed = urlsplit(self.endpoint)
            valid_url = (parsed.scheme == "wss" and parsed.hostname and
                         not parsed.username and not parsed.password and
                         not re.search(r"[\s'\x00]", self.endpoint))
        except ValueError:
            valid_url = False
        if not valid_url:
            raise ValueError("小智 MCP 接入点必须是完整的 wss:// 地址。")
        if not re.fullmatch(r"sk-[A-Za-z0-9_-]+", self.key):
            raise ValueError("OpenAI API Key 格式无效。")
        if not MODEL.fullmatch(self.model):
            raise ValueError("OpenAI 模型名格式无效。")

    def encode(self):
        return (f"MCP_ENDPOINT='{self.endpoint}'\nOPENAI_API_KEY='{self.key}'\n"
                f"OPENAI_MODEL='{self.model}'\n").encode()

    @classmethod
    def parse(cls, raw, model=None):
        values = {}
        for line in raw.decode("utf-8").splitlines():
            match = re.fullmatch(r"\s*(MCP_ENDPOINT|OPENAI_API_KEY|OPENAI_MODEL)\s*=\s*(.*?)\s*", line)
            if match:
                name, value = match.groups()
                if len(value) >= 2 and value[0] in "\"'" and value[0] == value[-1]:
                    value = value[1:-1]
                values[name] = value
        return cls(values.get("MCP_ENDPOINT", ""), values.get("OPENAI_API_KEY", ""),
                   model or values.get("OPENAI_MODEL") or DEFAULT_MODEL)


@dataclass(frozen=True, repr=False)
class Agent:
    model: str
    enabled: bool
    running: bool
    credentials: Credentials | None = None


@dataclass(frozen=True, repr=False)
class Backup:
    runtime: dict
    revision: str
    agents: dict
    unit: bytes
    version: int = 2


def digest(data):
    return hashlib.sha256(data).hexdigest()


def validate_runtime(files, revision):
    if not isinstance(revision, str) or not REVISION.fullmatch(revision):
        raise ValueError("桥接提交号无效。")
    if set(files) != set(RUNTIME_FILES) or any(not 0 < len(data) <= MAX_MEMBER for data in files.values()):
        raise ValueError("运行文件缺失或大小异常。")
    lines = files["requirements.lock"].decode("utf-8").splitlines()
    if not lines or any(not DEPENDENCY.fullmatch(line) for line in lines):
        raise ValueError("依赖清单必须使用固定的软件包版本。")


def encode_backup(backup, include_secrets):
    validate_runtime(backup.runtime, backup.revision)
    if not backup.agents or len(backup.agents) > 64:
        raise ValueError("可备份 1 至 64 个智能体。")
    files = dict(backup.runtime)
    files[TEMPLATE] = backup.unit
    agents = {}
    for name, agent in backup.agents.items():
        if not AGENT_ID.fullmatch(name) or not MODEL.fullmatch(agent.model):
            raise ValueError("智能体名称或模型格式无效。")
        agents[name] = {"model": agent.model, "enabled": agent.enabled, "running": agent.running}
        if include_secrets:
            if agent.credentials is None:
                raise ValueError("加密备份缺少智能体凭据。")
            files[f"agent-{name}.env"] = agent.credentials.encode()
    manifest = {
        "format": "xiaozhi-mcp-backup", "version": 2, "bridge_revision": backup.revision,
        "agents": agents, "has_credentials": include_secrets,
        "sha256": {name: digest(data) for name, data in files.items()},
    }
    files["manifest.json"] = json.dumps(manifest, ensure_ascii=True, indent=2).encode()
    if any(not 0 < len(data) <= MAX_MEMBER for data in files.values()):
        raise ValueError("备份文件大小超出限制。")
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w:gz") as tar:
        for name, data in sorted(files.items()):
            member = tarfile.TarInfo(name)
            member.size = len(data)
            member.mode = 0o600
            tar.addfile(member, io.BytesIO(data))
    if buffer.tell() > MAX_ARCHIVE:
        raise ValueError("备份大小超出限制。")
    return buffer.getvalue()


def decode_backup(data, encrypted):
    if len(data) > MAX_ARCHIVE:
        raise ValueError("备份大小超出限制。")
    files = {}
    try:
        with tarfile.open(fileobj=io.BytesIO(data), mode="r|gz") as tar:
            for member in tar:
                name = member.name
                allowed = (name in {*RUNTIME_FILES, TEMPLATE, LEGACY_UNIT, "manifest.json", "credentials.env"}
                           or re.fullmatch(r"agent-[a-z0-9][a-z0-9-]{0,19}\.env", name))
                if (not allowed or name in files or not member.isfile()
                        or not 0 < member.size <= MAX_MEMBER or len(files) >= 69):
                    raise ValueError("备份内含无效文件。")
                files[name] = tar.extractfile(member).read()
        manifest = json.loads(files.pop("manifest.json"))
        if (manifest["format"] != "xiaozhi-mcp-backup" or manifest["version"] not in (1, 2)
                or manifest["has_credentials"] is not encrypted):
            raise ValueError("备份格式或加密标记不符。")
        hashes = manifest["sha256"]
        if set(hashes) != set(files) or any(hashes[name] != digest(content) for name, content in files.items()):
            raise ValueError("备份文件校验失败。")
        runtime = {name: files.pop(name) for name in RUNTIME_FILES}
        revision = manifest["bridge_revision"]
        validate_runtime(runtime, revision)
        if manifest["version"] == 1:
            unit = files.pop(LEGACY_UNIT)
            if digest(unit) != LEGACY_HASH:
                raise ValueError("旧版备份的服务文件不是已知版本。")
            configs = {"office": {"model": manifest["model"], "enabled": True, "running": True}}
        else:
            unit = files.pop(TEMPLATE)
            configs = manifest["agents"]
        if not isinstance(configs, dict) or not 1 <= len(configs) <= 64:
            raise ValueError("备份中的智能体清单无效。")
        agents = {}
        for name, row in configs.items():
            if (not AGENT_ID.fullmatch(name) or not MODEL.fullmatch(row["model"])
                    or type(row["enabled"]) is not bool or type(row["running"]) is not bool):
                raise ValueError("备份中的智能体配置无效。")
            credentials = None
            if encrypted:
                keyfile = "credentials.env" if manifest["version"] == 1 else f"agent-{name}.env"
                credentials = Credentials.parse(files.pop(keyfile), row["model"])
            agents[name] = Agent(row["model"], row["enabled"], row["running"], credentials)
        if files:
            raise ValueError("备份内含未识别的配置。")
        return Backup(runtime, revision, agents, unit, manifest["version"])
    except (tarfile.TarError, OSError, EOFError, KeyError, TypeError, AttributeError, UnicodeError,
            json.JSONDecodeError) as exc:
        raise ValueError("备份无法读取，可能损坏或格式不符。") from exc


def crypt(data, passphrase, decrypt=False):
    """Keep the passphrase off the command line and plaintext out of persistent storage."""
    with TemporaryDirectory(dir="/run", prefix="xiaozhi-mcp-crypt-") as directory:
        source = Path(directory) / "input"
        source.write_bytes(data)
        command = ["gpg", "--batch", "--pinentry-mode", "loopback", "--no-symkey-cache",
                   "--passphrase-fd", "0", "--output", "-"]
        command += (["--decrypt"] if decrypt else ["--symmetric", "--cipher-algo", "AES256",
                                                    "--compress-algo", "none"])
        try:
            result = subprocess.run([*command, "--", str(source)], input=passphrase.encode() + b"\n",
                                    capture_output=True, check=True, timeout=30)
        except (OSError, subprocess.SubprocessError) as exc:
            raise ValueError("GnuPG 操作失败，请确认软件已安装且密码正确。") from exc
        return result.stdout


def save_archive(path, data):
    with NamedTemporaryFile(dir=path.parent, prefix=".xiaozhi-mcp-backup.", delete=False) as output:
        temporary = Path(output.name)
        try:
            output.write(data)
            output.flush()
            os.fsync(output.fileno())
            os.link(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)
