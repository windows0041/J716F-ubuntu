#!/usr/bin/env bash
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    echo "请使用 sudo 运行本脚本：sudo $0"
    exit 1
fi

BACKUP_DIR="/home/ubuntu/j716f-upgrade-backup-24.04"

echo "=== [1/4] 修复 iio-sensor-proxy (允许 AF_QIPCRTR 高通传感器通信) ==="
DROPIN="/etc/systemd/system/iio-sensor-proxy.service.d/iio-sensor-proxy-ssc.conf"
mkdir -p "$(dirname "$DROPIN")"
cat > "$DROPIN" <<'EOF'
[Unit]
Requires=j716f-sensor-rpc.service
After=j716f-sensor-rpc.service

[Service]
ExecStart=
ExecStart=/opt/j716f-sensors/libexec/iio-sensor-proxy
RestrictAddressFamilies=AF_UNIX AF_LOCAL AF_NETLINK AF_QIPCRTR
EOF
chmod 644 "$DROPIN"
systemctl daemon-reload
systemctl restart iio-sensor-proxy.service
sleep 1
systemctl is-active iio-sensor-proxy.service && echo "iio-sensor-proxy 已恢复运行！"

echo "=== [1.5/4] 允许 input 组读写 /dev/uinput (微信单指滚轮驱动) ==="
cat > /etc/udev/rules.d/99-j716f-uinput.rules <<'EOF'
KERNEL=="uinput", SUBSYSTEM=="misc", GROUP="input", MODE="0660"
EOF
udevadm control --reload-rules
udevadm trigger /dev/uinput || true
chgrp input /dev/uinput && chmod 0660 /dev/uinput
echo "已放行 /dev/uinput 给 input 组！"

echo "=== [2/4] 恢复第三方 APT 源 (Google Chrome / ChatGPT / APM) ==="
for f in /etc/apt/sources.list.d/google-chrome.sources /etc/apt/sources.list.d/chatgpt.sources; do
    if [[ -f "$f" ]]; then
        sed -i '/^Enabled:[[:space:]]*no$/d' "$f"
        echo "已重新启用: $f"
    fi
done
if [[ -f "$BACKUP_DIR/sources.list.d/apm.list" ]]; then
    cp -a "$BACKUP_DIR/sources.list.d/apm.list" /etc/apt/sources.list.d/apm.list
    rm -f /etc/apt/sources.list.d/apm.list.disabled
    echo "已恢复: /etc/apt/sources.list.d/apm.list"
fi

echo "=== [3/4] 补装被移除的视频硬解、WebKit GI 绑定与 X11 工具 ==="
apt-get update
for pkg in gir1.2-webkit-6.0 mesa-va-drivers va-driver-all xinput; do
    if apt-cache show "$pkg" >/dev/null 2>&1; then
        apt-get install -y "$pkg" || echo "警告: $pkg 安装跳过"
    else
        echo "跳过 (26.04 仓库无此包): $pkg"
    fi
done

echo "=== [4/4] 最终状态检查 ==="
echo -n "iio-sensor-proxy: "; systemctl is-active iio-sensor-proxy.service || true
echo -n "j716f-sensor-rpc: "; systemctl is-active j716f-sensor-rpc.service || true
echo -n "内核保护规则: "; ls -l /etc/apt/preferences.d/99-j716f-no-kernel
echo "还原完成！请注销重新登录（或重启）以使 3 个 GNOME 50 扩展立即生效。"
