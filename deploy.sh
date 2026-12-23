#!/usr/bin/env bash
# Run from a trusted checkout. Configuration is read on the target host only.
set +x
set -euo pipefail
umask 077

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
services="$root/deploy_mcp_service"
manager="$services/deploymcp.sh"

usage() {
    cat <<'EOF'
小智服务一键部署 · Ubuntu 24.04 / systemd
  sudo bash deploy.sh [mcp] [--instance home] [--env-file /root/xiaozhi.env]
  sudo bash deploy.sh ko-wake [--tls FULLCHAIN.pem PRIVKEY.pem [PORT]]
  sudo bash deploy.sh all [--instance home] [--env-file /root/xiaozhi.env]
  sudo bash deploy.sh status
  sudo bash deploy.sh menu
  bash deploy.sh --check
默认安装 MCP 搜索。首次交互输入接入点和 Key，已有实例保留凭据。
all 同时安装本机韩语模型服务。公网 HTTPS 需单独明确指定 --tls。
中文自定义词在机器人本地识别，不依赖服务器。
EOF
}

check_files() {
    local file
    for file in "$root/deploy.sh" "$manager" "$services/ko_wake_admin.sh" "$services/backuprestore.sh"; do
        bash -n "$file"
    done
    python3 -B - "$services" <<'PY'
import pathlib
import subprocess
import sys
import tempfile

directory = pathlib.Path(sys.argv[1])
if sys.version_info < (3, 10):
    sys.exit("需要 Python 3.10 或更高版本")

for name in ("mcp_admin.py", "mcp_archive.py", "ko_wake_generator.py", "ko_wake_service.py"):
    compile((directory / name).read_bytes(), name, "exec")
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["bash", str(directory / "deploymcp.sh"), "--extract", work], check=True)
    search = (pathlib.Path(work) / "web_search.py").read_bytes()
    compile(search, "web_search.py", "exec")
    for lock in (pathlib.Path(work) / "requirements.lock", directory / "ko_wake_requirements.txt"):
        lines = lock.read_text().splitlines()
        if not lines or any(line.count("==") != 1 or not all(line.split("==")) for line in lines):
            sys.exit(f"请检查 {lock.name} 中的依赖版本")
print("离线检查通过。已核对脚本、搜索程序和依赖清单，未安装或启动服务。")
PY
}

# In particular, "all --help" must not start the second installer.
for arg in "$@"; do
    case "$arg" in -h|--help) usage; exit 0 ;; esac
done
case ${1:-} in
    help) usage; exit 0 ;;
    --check) [[ $# == 1 ]] || { usage >&2; exit 2; }; check_files; exit 0 ;;
    mcp|all|ko-wake|status|menu) mode=$1; shift ;;
    ''|--instance|--env-file) mode=mcp ;;
    *) usage >&2; exit 2 ;;
esac
if [[ ! -d /run/systemd/system || $EUID != 0 ]]; then
    echo '请在使用 systemd 的 Linux 服务器上用 sudo bash deploy.sh 运行。离线检查用 bash deploy.sh --check。' >&2
    exit 1
fi
export PYTHONDONTWRITEBYTECODE=1
case $mode in
    status|menu)
        [[ $# == 0 ]] || { usage >&2; exit 2; }
        if [[ $mode == menu ]]; then exec bash "$manager"; fi
        bash "$manager" status
        if [[ -e /etc/systemd/system/xiaozhi-ko-wake.service ]]; then
            printf 'xiaozhi-ko-wake.service '
            systemctl is-active xiaozhi-ko-wake.service
        fi
        ;;
    mcp) exec bash "$manager" deploy "$@" ;;
    ko-wake) exec bash "$manager" ko-wake deploy "$@" ;;
    all)
        bash "$manager" deploy "$@"
        exec bash "$manager" ko-wake deploy
        ;;
esac
