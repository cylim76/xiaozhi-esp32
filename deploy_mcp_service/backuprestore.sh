#!/usr/bin/env bash
# Interactive backup and restore for the Ubuntu 24.04 XiaoZhi MCP service.
set +x
set -euo pipefail
umask 077

script_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
app=/opt/xiaozhi-mcp
env_file=/etc/xiaozhi-mcp.env
service=xiaozhi-mcp.service
unit=/etc/systemd/system/$service
account=xiaozhi-mcp
scratch='' archive_temp='' snapshot=''
changed=0 app_moved=0 app_created=0 env_written=0 unit_written=0 enabling=0
old_active=0 old_enabled=0

die() { printf 'backuprestore: %s\n' "$*" >&2; exit 1; }

cleanup() {
    local status=$? rollback_error=0
    set +e
    if (( changed )); then
        printf '还原未完成，正在尝试恢复之前的状态。\n' >&2
        systemctl stop "$service"
        if (( enabling && !old_enabled )); then
            systemctl disable "$service" || rollback_error=1
        fi
        if (( app_created )); then
            mv -T -- "$app" "$snapshot/failed-app" || rollback_error=1
        fi
        if (( app_moved )); then
            mv -T -- "$snapshot/app" "$app" || rollback_error=1
        fi
        if (( env_written )); then
            if [[ -f $snapshot/original.env ]]; then
                cp -p -- "$snapshot/original.env" "$env_file" || rollback_error=1
            else
                unlink "$env_file" || rollback_error=1
            fi
        fi
        if (( unit_written )); then
            if [[ -f $snapshot/original.service ]]; then
                cp -p -- "$snapshot/original.service" "$unit" || rollback_error=1
            else
                unlink "$unit" || rollback_error=1
            fi
        fi
        systemctl daemon-reload || rollback_error=1
        if (( old_active )); then
            systemctl start "$service" || rollback_error=1
        fi
        printf '还原前的文件和失败产物保存在 %s\n' "$snapshot" >&2
        if (( rollback_error )); then
            printf '自动回退未全部成功，请查看服务日志并检查上述目录。\n' >&2
        fi
        status=1
    fi
    [[ -z $archive_temp ]] || rm -f -- "$archive_temp"
    [[ -z $scratch ]] || rm -rf -- "$scratch"
    exit "$status"
}

# The active row is kept visible when the list is longer than one screen.
menu() {
    local title=$1 key direction index=0 first=0 i
    shift
    local -a items=("$@")
    while :; do
        (( index < first )) && first=$index
        (( index >= first + 12 )) && first=$((index - 11))
        printf '\033[2J\033[H%s\n\n' "$title"
        for ((i=first; i<first+12 && i<${#items[@]}; i++)); do
            if (( i == index )); then
                printf '\033[7m  %s  \033[0m\n' "${items[i]}"
            else
                printf '  %s\n' "${items[i]}"
            fi
        done
        printf '\n↑ / ↓ 选择，Enter 确认，Esc 取消  (%s/%s)\n' "$((index+1))" "${#items[@]}"
        IFS= read -rsn1 key || return 1
        case "$key" in
            '') selected=$index; return 0 ;;
            $'\e')
                IFS= read -rsn1 -t 0.25 key || return 1
                [[ $key == '[' || $key == 'O' ]] || continue
                IFS= read -rsn1 -t 0.25 direction || continue
                case "$direction" in
                    A) if (( index > 0 )); then index=$((index-1)); fi ;;
                    B) if (( index+1 < ${#items[@]} )); then index=$((index+1)); fi ;;
                esac
                ;;
        esac
    done
}

# Archives have a small fixed layout. Extract only ordinary files at known paths.
archive_data() {
    python3 - "$@" <<'PY'
import hashlib
import json
import re
import sys
import tarfile
from pathlib import Path
from urllib.parse import urlsplit

mode, directory, *args = sys.argv[1:]
root = Path(directory)
base_names = {"mcp_pipe.py", "web_search.py", "requirements.lock", "xiaozhi-mcp.service"}
known_unit_hash = "71a025d70a36e30eee6e94ce66f9f2e3efc4ad2cb8abcaf06986ca6730b61e42"
revision_pattern = r"[0-9a-f]{40}(?:[0-9a-f]{24})?"
model_pattern = r"[A-Za-z0-9][A-Za-z0-9._:-]*"
default_model = "gpt-6.2-sol"


def parse_config(path):
    config = {}
    pattern = re.compile(r"""^\s*(MCP_ENDPOINT|OPENAI_API_KEY|OPENAI_MODEL)\s*=\s*(.*?)\s*$""")
    for line in path.read_text(encoding="utf-8").splitlines():
        match = pattern.match(line)
        if not match:
            continue
        key, value = match.groups()
        if value and value[0] in "\"'" and value[-1] == value[0]:
            value = value[1:-1]
        config[key] = value
    return config


def validate_credentials(endpoint, key):
    try:
        parsed = urlsplit(endpoint)
    except ValueError:
        raise ValueError("小智 MCP 接入点格式无效") from None
    if parsed.scheme != "wss" or not parsed.hostname or re.search(r"[\s']", endpoint):
        raise ValueError("小智 MCP 接入点必须是完整的 wss:// 地址")
    if not re.fullmatch(r"sk-[A-Za-z0-9_-]+", key):
        raise ValueError("OpenAI API Key 格式无效")


def save_config(path, config, model):
    endpoint, key = (config.get(name, "") for name in ("MCP_ENDPOINT", "OPENAI_API_KEY"))
    validate_credentials(endpoint, key)
    path.write_text(
        f"MCP_ENDPOINT='{endpoint}'\nOPENAI_API_KEY='{key}'\nOPENAI_MODEL='{model}'\n",
        encoding="utf-8",
    )


def file_hash(data):
    return hashlib.sha256(data).hexdigest()


def pack():
    env, revision, encrypted = args
    if not re.fullmatch(revision_pattern, revision):
        raise ValueError("无法确认桥接提交")
    if file_hash((root / "xiaozhi-mcp.service").read_bytes()) != known_unit_hash:
        raise ValueError("现有 systemd 单元不同于 KO5 的标准单元，请手动备份")
    config = parse_config(Path(env))
    model = config.get("OPENAI_MODEL") or default_model
    if not re.fullmatch(model_pattern, model):
        raise ValueError("模型名格式无效")
    names = set(base_names)
    if encrypted == "yes":
        save_config(root / "credentials.env", config, model)
        names.add("credentials.env")
    if any((root / name).stat().st_size > 262144 for name in names):
        raise ValueError("单个配置或程序文件超过备份大小上限")
    manifest = {
        "format": "xiaozhi-mcp-backup",
        "version": 1,
        "bridge_revision": revision,
        "model": model,
        "has_credentials": encrypted == "yes",
        "sha256": {name: file_hash((root / name).read_bytes()) for name in sorted(names)},
    }
    (root / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def unpack():
    filename, encrypted = args
    records = {}
    allowed = base_names | {"manifest.json", "credentials.env"}
    if Path(filename).stat().st_size > 1048576:
        raise ValueError("备份超过大小上限")
    with tarfile.open(filename, "r|gz") as archive:
        for member in archive:
            if member.name not in allowed or member.name in records or not member.isfile():
                raise ValueError("备份内含不受支持的文件")
            if not 0 < member.size <= 262144:
                raise ValueError("备份文件大小异常")
            records[member.name] = archive.extractfile(member).read()
    manifest = json.loads(records["manifest.json"])
    revision = manifest["bridge_revision"]
    model = manifest["model"]
    secret = manifest["has_credentials"]
    if (manifest["format"] != "xiaozhi-mcp-backup" or manifest["version"] != 1
            or type(secret) is not bool or secret != (encrypted == "yes")
            or not re.fullmatch(revision_pattern, revision) or not re.fullmatch(model_pattern, model)):
        raise ValueError("备份版本或信息不受支持")
    expected = base_names | ({"credentials.env"} if secret else set())
    if set(records) != expected | {"manifest.json"} or set(manifest["sha256"]) != expected:
        raise ValueError("备份文件缺失")
    for name in expected:
        if file_hash(records[name]) != manifest["sha256"][name]:
            raise ValueError(f"文件校验失败：{name}")
    if file_hash(records["xiaozhi-mcp.service"]) != known_unit_hash:
        raise ValueError("备份中的 systemd 单元不同于 KO5 的标准单元，请手动审查后还原")
    package = r"[A-Za-z0-9_.-]+==[A-Za-z0-9_.+!-]+"
    requirements = records["requirements.lock"].decode("utf-8").splitlines()
    if not requirements or any(not re.fullmatch(package, item) for item in requirements):
        raise ValueError("依赖清单必须使用固定的软件包版本")
    for name in base_names:
        (root / name).write_bytes(records[name])
    if secret:
        incoming = root / "incoming.env"
        incoming.write_bytes(records["credentials.env"])
        save_config(root / "install.env", parse_config(incoming), model)
        incoming.unlink()
    print(model)
    print(revision)


try:
    if mode == "pack":
        pack()
    elif mode == "unpack":
        unpack()
    elif mode == "reuse":
        env, model = args
        save_config(root / "install.env", parse_config(Path(env)), model)
    elif mode == "prompt":
        model, = args
        import getpass
        with open("/dev/tty", "w", encoding="utf-8") as tty:
            endpoint = getpass.getpass("小智 MCP 接入点：", stream=tty)
            key = getpass.getpass("OpenAI API Key：", stream=tty)
        save_config(root / "install.env", {"MCP_ENDPOINT": endpoint, "OPENAI_API_KEY": key}, model)
    else:
        raise ValueError("未知的备份步骤")
except (KeyError, TypeError, AttributeError, EOFError, OSError, ValueError, tarfile.TarError) as exc:
    detail = str(exc) if isinstance(exc, ValueError) and not isinstance(exc, UnicodeError) else ""
    print(detail if detail else "备份格式错误、文件无法读取或输入已取消。", file=sys.stderr)
    sys.exit(1)
PY
}

require_gpg() {
    if ! command -v gpg >/dev/null; then
        printf '加密功能需要安装 GnuPG。\n' >&2
        return 1
    fi
}

prompt_passphrase() {
    local description=$1
    IFS= read -rsp "$description" passphrase || die '密码输入已取消。'
    printf '\n'
    [[ -n $passphrase ]] || die '密码不能为空。'
}

backup() {
    local encrypted=$1 revision timestamp archive passphrase confirmation
    local bundle=$scratch/bundle
    local -a files=(mcp_pipe.py web_search.py requirements.lock xiaozhi-mcp.service manifest.json)
    [[ -f $env_file && -f $unit ]] || die '找不到已部署的 MCP 配置或服务。'
    if [[ -f $app/.bridge-revision ]]; then
        IFS= read -r revision < "$app/.bridge-revision"
    else
        revision=$(git -C "$app" rev-parse --verify HEAD) || die '找不到桥接的 Git 提交号。'
    fi

    mkdir -- "$bundle"
    install -m 0600 "$app/mcp_pipe.py" "$app/web_search.py" "$app/requirements.lock" "$bundle/"
    install -m 0600 "$unit" "$bundle/xiaozhi-mcp.service"
    archive_data pack "$bundle" "$env_file" "$revision" "$encrypted"

    timestamp=$(date -u +'%Y%m%dT%H%M%SZ')
    archive=$script_dir/xiaozhi-mcp-$timestamp.tar.gz
    archive_temp=$(mktemp "$script_dir/.xiaozhi-mcp-backup.XXXXXXXX")
    if [[ $encrypted == yes ]]; then
        require_gpg || return 1
        prompt_passphrase '设置加密备份密码：'
        IFS= read -rsp '再次输入备份密码：' confirmation || die '密码输入已取消。'
        printf '\n'
        [[ $passphrase == "$confirmation" ]] || die '两次密码输入不同。'
        unset confirmation
        files+=(credentials.env)
        archive+=.gpg
        tar -C "$bundle" -czf - -- "${files[@]}" |
            gpg --batch --pinentry-mode loopback --no-symkey-cache --passphrase-fd 3 \
                --symmetric --cipher-algo AES256 --output - 3<<< "$passphrase" > "$archive_temp"
        unset passphrase
    else
        tar -C "$bundle" -czf "$archive_temp" -- "${files[@]}"
    fi
    if [[ ${SUDO_UID:-} =~ ^[0-9]+$ && ${SUDO_GID:-} =~ ^[0-9]+$ ]]; then
        chown -- "$SUDO_UID:$SUDO_GID" "$archive_temp"
    fi
    ln -- "$archive_temp" "$archive" || die '备份文件已存在，请稍后重试。'
    printf '备份已保存：%s\n' "$archive"
}

prepare_host() {
    if ! python3.12 -c 'import ensurepip, venv' >/dev/null 2>&1; then
        command -v apt-get >/dev/null || die '请先安装 Python 3.12 及 venv。'
        apt-get update
        DEBIAN_FRONTEND=noninteractive apt-get install -y ca-certificates python3.12 python3.12-venv
    fi
    if ! getent group "$account" >/dev/null; then
        groupadd --system "$account"
    fi
    if ! id -u "$account" >/dev/null 2>&1; then
        useradd --system --gid "$account" --home-dir "$app" \
            --no-create-home --shell /usr/sbin/nologin "$account"
    fi
}

restore() {
    local archive=$1 encrypted=no input=$1 passphrase details model revision existing=no
    local bundle=$scratch/bundle
    [[ -r $archive && -f $archive && ! -L $archive ]] || die '无法读取选定的备份。'
    mkdir -- "$bundle"

    if [[ $archive == *.gpg ]]; then
        encrypted=yes
        require_gpg || return 1
        [[ $(stat -c %s -- "$archive") -le 1100000 ]] || die '加密备份超过大小上限。'
        prompt_passphrase '输入备份解密密码：'
        input=$scratch/decrypted.tar.gz
        gpg --batch --pinentry-mode loopback --no-symkey-cache --passphrase-fd 3 \
            --decrypt --output - -- "$archive" 3<<< "$passphrase" > "$input"
        unset passphrase
    fi

    details=$(archive_data unpack "$bundle" "$input" "$encrypted") || return 1
    model=${details%%$'\n'*}
    revision=${details##*$'\n'}
    if [[ -L $app || -L $env_file || -L $unit ]]; then
        die '发现符号链接形式的现有安装，请手动处理。'
    fi
    if [[ -e $app || -e $env_file || -e $unit ]] || systemctl cat "$service" >/dev/null 2>&1; then
        existing=yes
        if [[ ! -f $unit || -n $(systemctl show -p DropInPaths --value "$service" 2>/dev/null) ]]; then
            die '现有服务使用非标准路径或额外配置，请先手动审查。'
        fi
        if ! menu "覆盖已有服务 $service？将更换 $app 和 /etc 下的服务与配置文件。" \
            '取消（默认）' '保留旧文件并继续覆盖' || (( selected != 1 )); then
            printf '已取消还原。\n'
            return 0
        fi
    fi

    if [[ $encrypted == no ]]; then
        if [[ -f $env_file ]] && archive_data reuse "$bundle" "$env_file" "$model" 2>/dev/null; then
            printf '将沿用目标机原有的小智接入点和 OpenAI Key。\n'
        else
            archive_data prompt "$bundle" "$model" || return 1
        fi
    fi

    printf '正在安装依赖并还原桥接版本 %s…\n' "$revision"
    prepare_host
    snapshot=$(mktemp -d /opt/.xiaozhi-mcp-previous.XXXXXXXX)
    if [[ $existing == yes ]]; then
        [[ ! -f $env_file ]] || cp -p -- "$env_file" "$snapshot/original.env"
        cp -p -- "$unit" "$snapshot/original.service"
        if systemctl is-active --quiet "$service"; then old_active=1; fi
        if systemctl is-enabled --quiet "$service"; then old_enabled=1; fi
    fi
    changed=1
    if [[ $existing == yes ]]; then systemctl stop "$service"; fi
    if [[ -e $app ]]; then
        mv -T -- "$app" "$snapshot/app"
        app_moved=1
    fi
    install -d -m 0755 "$app"
    app_created=1
    install -m 0644 "$bundle/mcp_pipe.py" "$bundle/web_search.py" "$bundle/requirements.lock" "$app/"
    (umask 022; printf '%s\n' "$revision" > "$app/.bridge-revision")
    (
        umask 022
        install -d -o "$account" -g "$account" -m 0755 "$app/.venv"
        runuser -u "$account" -- python3.12 -m venv "$app/.venv"
        runuser -u "$account" -- "$app/.venv/bin/python" -m pip \
            --no-cache-dir --disable-pip-version-check install \
            --only-binary=:all: -r "$app/requirements.lock"
        runuser -u "$account" -- "$app/.venv/bin/python" -m pip check
        cd "$app"
        runuser -u "$account" -- "$app/.venv/bin/python" -B -c 'import httpx, websockets, web_search'
        chown -hRP root:root "$app/.venv"
    )
    env_written=1
    install -o root -g "$account" -m 0640 "$bundle/install.env" "$env_file"
    unit_written=1
    install -m 0644 "$bundle/xiaozhi-mcp.service" "$unit"
    systemctl daemon-reload
    enabling=1
    systemctl enable --now "$service"
    sleep 2
    systemctl is-active --quiet "$service" || die '服务启动检查失败。'
    changed=0

    if [[ $existing == yes ]]; then
        printf '旧安装保存在仅 root 可访问的 %s\n' "$snapshot"
    else
        rmdir -- "$snapshot"
    fi
    printf '还原完成，服务已启动。请在小智控制台刷新 MCP 工具列表并测试 web_search。\n'
}

choose_archive() {
    local path name
    local -a candidates=() archives=()
    for path in "$script_dir"/xiaozhi-mcp-*.tar.gz "$script_dir"/xiaozhi-mcp-*.tar.gz.gpg; do
        [[ -f $path && ! -L $path ]] || continue
        name=${path##*/}
        [[ $name =~ ^xiaozhi-mcp-[0-9]{8}T[0-9]{6}Z\.tar\.gz(\.gpg)?$ ]] || continue
        candidates+=("$name")
    done
    if (( ${#candidates[@]} == 0 )); then
        printf '脚本目录没有可用备份：%s\n' "$script_dir"
        return 0
    fi
    mapfile -t archives < <(printf '%s\n' "${candidates[@]}" | LC_ALL=C sort -r)
    if menu '选择要还原的备份' "${archives[@]}"; then
        restore "$script_dir/${archives[selected]}"
    else
        printf '已取消还原。\n'
    fi
}

if [[ ${1:-} == --help || ${1:-} == -h ]]; then
    printf '%s\n' '用法：sudo bash backuprestore.sh' '在菜单中选择普通备份、加密备份或还原。' \
        '备份和还原列表都使用脚本所在目录。'
    exit 0
fi
(( $# == 0 )) || die '请使用 sudo bash backuprestore.sh。'
(( EUID == 0 )) || die '请用 sudo 运行。'
[[ -t 0 && -t 1 ]] || die '方向键菜单需要交互终端。'
[[ -d /run/systemd/system ]] || die '需要正在运行的 Linux systemd。'
command -v python3 >/dev/null || die '请先安装 Python 3。'
command -v flock >/dev/null || die '请先安装 util-linux。'

exec 9>/run/lock/xiaozhi-mcp-deploy.lock
flock -n 9 || die '另一个 MCP 部署或备份还原操作正在运行。'
scratch=$(mktemp -d /run/xiaozhi-mcp-backup.XXXXXXXX)
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
if menu '小智 MCP 联网搜索服务' '普通备份（无需密钥）' '完整加密备份（包含密钥）' '从备份还原' '退出'; then
    case "$selected" in
        0) backup no ;;
        1) backup yes ;;
        2) choose_archive ;;
    esac
fi
