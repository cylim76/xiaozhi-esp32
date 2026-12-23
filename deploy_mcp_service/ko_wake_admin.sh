#!/usr/bin/env bash
set -euo pipefail

source_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
app=/opt/xiaozhi-ko-wake
state=/var/lib/xiaozhi-ko-wake
config=/etc/xiaozhi-ko-wake
account=xiaozhi-ko-wake
service=xiaozhi-ko-wake.service
unit=/etc/systemd/system/$service

usage() {
    cat <<'EOF'
bash deploymcp.sh ko-wake deploy [--tls FULLCHAIN.pem PRIVKEY.pem [PORT]]
bash deploymcp.sh ko-wake install
bash deploymcp.sh ko-wake install --tls FULLCHAIN.pem PRIVKEY.pem [PORT]
bash deploymcp.sh ko-wake public-ip PUBLIC_IPV4 [HTTPS_PORT]
bash deploymcp.sh ko-wake tls-sync FULLCHAIN.pem PRIVKEY.pem
bash deploymcp.sh ko-wake pair-code
bash deploymcp.sh ko-wake status
EOF
}

die() { printf '%s\n' "$*" >&2; exit 1; }

copy_tls() {
    local cert=$1 key=$2
    [[ -r $cert && -r $key ]] || die '无法读取证书或私钥。'
    openssl x509 -checkend 60 -noout -in "$cert" >/dev/null || die '证书已过期或即将过期。'
    local cert_public key_public
    cert_public=$(openssl x509 -in "$cert" -pubkey -noout)
    key_public=$(openssl pkey -pubout -in "$key")
    [[ $cert_public == "$key_public" ]] || die '证书和私钥不匹配。'
    install -d -m 0750 -o root -g "$account" "$config"
    install -m 0640 -o root -g "$account" "$cert" "$config/fullchain.new"
    install -m 0640 -o root -g "$account" "$key" "$config/privkey.new"
    mv -f -- "$config/fullchain.new" "$config/fullchain.pem"
    mv -f -- "$config/privkey.new" "$config/privkey.pem"
}

install_service() {
    local bind=127.0.0.1 port=18765 tls='' capabilities=''
    if [[ ${1:-} == --tls && ( $# == 3 || $# == 4 ) ]]; then
        bind=0.0.0.0
        port=${4:-443}
        [[ $port =~ ^[1-9][0-9]{0,4}$ ]] && (( port <= 65535 )) || die 'HTTPS 端口号无效。'
        tls=" --cert $config/fullchain.pem --key $config/privkey.pem"
        if (( port < 1024 )); then capabilities=CAP_NET_BIND_SERVICE; fi
    elif (( $# > 0 )); then
        usage
        exit 2
    fi
    command -v python3 >/dev/null && command -v ffmpeg >/dev/null || die '请先安装 python3-venv 和 ffmpeg。'
    if ! id "$account" >/dev/null 2>&1; then
        useradd --system --user-group --no-create-home --shell /usr/sbin/nologin "$account"
    fi
    install -d -m 0755 -o root -g root "$app"
    install -d -m 0700 -o "$account" -g "$account" "$state"
    if [[ ! -x $app/.venv/bin/python ]]; then
        python3 -m venv "$app/.venv"
    fi
    "$app/.venv/bin/python" -m pip --disable-pip-version-check --timeout 20 install \
        --only-binary=:all: -r "$source_dir/ko_wake_requirements.txt"
    "$app/.venv/bin/python" -c 'import edge_tts, pymicro_features'
    if [[ $source_dir != "$app" ]]; then
        install -m 0644 "$source_dir/ko_wake_generator.py" "$source_dir/ko_wake_service.py" \
            "$source_dir/ko_wake_requirements.txt" "$source_dir/ko_wake_admin.sh" "$app/"
    fi
    if [[ -n $tls ]]; then copy_tls "$2" "$3"; fi
    cat > "$unit" <<EOF
[Unit]
Description=XiaoZhi Korean Wake Model API
After=network-online.target
Wants=network-online.target

[Service]
User=$account
Group=$account
WorkingDirectory=$app
Environment=PYTHONDONTWRITEBYTECODE=1
ExecStart=$app/.venv/bin/python -u $app/ko_wake_service.py --state-dir $state serve --bind $bind --port $port$tls
Restart=on-failure
RestartSec=5
UMask=0077
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
PrivateTmp=true
ReadWritePaths=$state
CapabilityBoundingSet=$capabilities
AmbientCapabilities=$capabilities
MemoryMax=256M
CPUQuota=75%
TasksMax=64
Nice=10

[Install]
WantedBy=multi-user.target
EOF
    systemctl daemon-reload
    systemctl enable "$service"
    systemctl restart "$service"
    for _ in 1 2 3 4 5; do
        if systemctl is-active --quiet "$service"; then
            if "$app/.venv/bin/python" - "$port" <<'PY'
import socket
import sys

try:
    with socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=1):
        pass
except OSError:
    sys.exit(1)
PY
            then return; fi
        fi
        sleep 1
    done
    die "启动验证失败。请查看 journalctl -u $service。"
}

deploy_service() {
    # An unqualified repeat must not replace an existing HTTPS unit with plain HTTP.
    if (( $# == 0 )) && [[ -f $unit ]]; then
        systemctl enable --now "$service"
        systemctl is-active --quiet "$service" || die '已有韩语服务未运行，请检查服务日志。'
        printf '已复用 %s，保留监听地址、证书和配对数据。\n' "$service"
        return
    fi
    if (( $# )); then
        [[ $1 == --tls && ( $# == 3 || $# == 4 ) ]] || { usage >&2; exit 2; }
        [[ -r $2 && -r $3 ]] || die '无法读取证书或私钥。'
        local port=${4:-443}
        [[ $port =~ ^[1-9][0-9]{0,4}$ ]] && (( port <= 65535 )) || die 'HTTPS 端口号无效。'
    fi
    local packages=()
    if ! python3 -c 'import sys, ensurepip, venv; sys.exit(sys.version_info < (3, 11))' 2>/dev/null; then
        packages+=(python3 python3-venv)
    fi
    command -v ffmpeg >/dev/null || packages+=(ffmpeg)
    command -v openssl >/dev/null || packages+=(openssl)
    if (( ${#packages[@]} )); then
        apt-get update
        apt-get install -y ca-certificates "${packages[@]}"
    fi
    python3 -c 'import sys; sys.exit(sys.version_info < (3, 11))' || die '韩语服务需要 Python 3.11 或更高版本。'
    install_service "$@"
    printf '韩语模型服务已启动。可通过 bash deploy_mcp_service/deploymcp.sh ko-wake pair-code 生成配对码。\n'
}

install_public_ip() {
    (( $# >= 1 && $# <= 2 )) || die '请提供公网 IPv4 地址，可选填 HTTPS 端口。'
    local ip=$1 port=${2:-443}
    [[ $port =~ ^[1-9][0-9]{0,4}$ ]] && (( port <= 65535 && port != 80 )) || die 'HTTPS 端口号无效，或与证书验证端口冲突。'
    python3 - "$ip" <<'PY' || die '请输入可公开访问的 IPv4 地址。'
import ipaddress
import sys

sys.exit(0 if ipaddress.IPv4Address(sys.argv[1]).is_global else 1)
PY
    local acme=/opt/xiaozhi-ko-wake-acme
    local acme_config=/etc/xiaozhi-ko-wake-acme
    local acme_work=/var/lib/xiaozhi-ko-wake-acme
    local acme_logs=/var/log/xiaozhi-ko-wake-acme
    local certbot=$acme/.venv/bin/certbot
    local cert_name=xiaozhi-ko-wake-ip-rsa
    local lineage=$acme_config/live/$cert_name
    local renewal=xiaozhi-ko-wake-renew

    install -d -m 0700 "$acme" "$acme_config" "$acme_work" "$acme_logs"
    if [[ ! -x $certbot ]]; then
        python3 -m venv "$acme/.venv"
        "$acme/.venv/bin/python" -m pip --disable-pip-version-check --timeout 20 install 'certbot>=5.4,<6'
    fi
    "$certbot" certonly --config-dir "$acme_config" --work-dir "$acme_work" --logs-dir "$acme_logs" \
        --standalone --preferred-profile shortlived --preferred-chain 'ISRG Root X1' \
        --key-type rsa --rsa-key-size 2048 --ip-address "$ip" --cert-name "$cert_name" \
        --keep-until-expiring --non-interactive --agree-tos --register-unsafely-without-email
    install_service --tls "$lineage/fullchain.pem" "$lineage/privkey.pem" "$port"

    cat > "$acme/reload.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
bash /opt/xiaozhi-ko-wake/ko_wake_admin.sh tls-sync \
    "$RENEWED_LINEAGE/fullchain.pem" "$RENEWED_LINEAGE/privkey.pem"
EOF
    chmod 0700 "$acme/reload.sh"
    cat > "/etc/systemd/system/$renewal.service" <<EOF
[Unit]
Description=Renew the XiaoZhi Korean wake API certificate
After=network-online.target
Wants=network-online.target

[Service]
Type=oneshot
ExecStart=$certbot renew --cert-name $cert_name --config-dir $acme_config --work-dir $acme_work --logs-dir $acme_logs --non-interactive --deploy-hook $acme/reload.sh
EOF
    cat > "/etc/systemd/system/$renewal.timer" <<EOF
[Unit]
Description=Check the XiaoZhi Korean wake certificate twice a day

[Timer]
OnCalendar=*-*-* 01,13:00:00
RandomizedDelaySec=30m
Persistent=true

[Install]
WantedBy=timers.target
EOF
    systemctl daemon-reload
    systemctl enable --now "$renewal.timer"
    if (( port == 443 )); then
        printf 'HTTPS 地址 https://%s\n' "$ip"
    else
        printf 'HTTPS 地址 https://%s:%s\n' "$ip" "$port"
    fi
}

command=${1:-help}
if [[ $command == help || $command == --help ]]; then usage; exit 0; fi
[[ $EUID == 0 ]] || die '请使用 root 或 sudo 运行。'
shift
exec 9>/run/lock/xiaozhi-ko-wake.lock
flock -x 9
case $command in
    deploy) deploy_service "$@" ;;
    install) install_service "$@" ;;
    public-ip) install_public_ip "$@" ;;
    tls-sync)
        (( $# == 2 )) || die 'tls-sync 需要证书和私钥两个路径。'
        copy_tls "$1" "$2"
        systemctl try-restart "$service"
        ;;
    pair-code)
        (( $# == 0 )) || die 'pair-code 不接受参数。'
        runuser -u "$account" -- "$app/.venv/bin/python" "$app/ko_wake_service.py" --state-dir "$state" pair-code
        ;;
    status) systemctl status --no-pager "$service" ;;
    *) usage; exit 2 ;;
esac
