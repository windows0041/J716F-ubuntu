#!/usr/bin/env bash
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    echo "请使用 sudo 运行：sudo $0"
    exit 1
fi

echo "=== [1/2] 禁用 systemd-logind / udevd / journald 在 s2idle 长休眠下的 Watchdog 误杀 ==="
for svc in systemd-logind systemd-udevd systemd-journald; do
    dir="/etc/systemd/system/${svc}.service.d"
    mkdir -p "$dir"
    cat > "${dir}/99-j716f-no-watchdog.conf" <<'EOF'
# J716F s2idle: prevent false WatchdogSec timeout killing logind/udevd on long-sleep resume
[Service]
WatchdogSec=0
EOF
    chmod 644 "${dir}/99-j716f-no-watchdog.conf"
    echo "已配置: ${dir}/99-j716f-no-watchdog.conf"
done

echo "=== [2/3] 安装并启用 rtkit (恢复 GNOME/Mutter KMS 线程实时高优先级，防高负载桌面卡死) ==="
if ! dpkg -s rtkit >/dev/null 2>&1; then
    apt-get update -qq
    apt-get install -y rtkit
fi
systemctl enable --now rtkit-daemon.service || true

echo "=== [3/3] 重载 systemd 配置（不中断当前桌面会话） ==="
systemctl daemon-reload
for svc in systemd-logind systemd-udevd systemd-journald; do
    printf "  %-20s %s\n" "${svc}:" "$(systemctl show "${svc}.service" -p WatchdogUSec)"
done
printf "  %-20s %s\n" "rtkit-daemon:" "$(systemctl is-active rtkit-daemon.service || true)"
echo "全部修复完成！WatchdogUSec=0 且 rtkit-daemon=active 即已生效，建议注销重登或重启一次让 KMS 线程立即拿到高优先级。"
