#!/usr/bin/env bash
# Compatibility entry point for the unified multi-agent backup menu.
set -euo pipefail
script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
if [[ ${1:-} == --help || ${1:-} == -h ]]; then
    printf '%s\n' '用法：sudo bash backuprestore.sh' '备份和还原列表使用脚本所在目录。'
    exit 0
fi
exec python3 "$script_dir/mcp_admin.py" backup-menu "$@"
