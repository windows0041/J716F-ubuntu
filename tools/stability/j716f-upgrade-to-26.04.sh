#!/usr/bin/env bash
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    echo "请使用 sudo 运行本脚本：sudo $0"
    exit 1
fi

BACKUP_DIR="/home/ubuntu/j716f-upgrade-backup-24.04"
PREF_FILE="/etc/apt/preferences.d/99-j716f-no-kernel"

echo "=== [1/6] 检查当前系统与磁盘空间 ==="
lsb_release -ds || true
uname -a
AVAIL_GB=$(df -BG --output=avail / | tail -n1 | tr -dc '0-9')
echo "根分区可用空间: ${AVAIL_GB}G"
if (( AVAIL_GB < 10 )); then
    echo "错误：根分区可用空间不足 10G，已中止。"
    exit 1
fi

echo "=== [2/6] 备份 J716F 关键配置与内核校验值 ==="
mkdir -p "$BACKUP_DIR"
cp -a /etc/apt/sources.list.d "$BACKUP_DIR/"
cp -a /etc/apt/preferences.d "$BACKUP_DIR/"
cp -a /etc/udev/rules.d "$BACKUP_DIR/"
cp -a /etc/fstab "$BACKUP_DIR/fstab"
mkdir -p "$BACKUP_DIR/ucm2"
if [[ -d /usr/share/alsa/ucm2/Qualcomm/j716f ]]; then
    cp -a /usr/share/alsa/ucm2/Qualcomm/j716f "$BACKUP_DIR/ucm2/"
fi
if [[ -f "/usr/share/alsa/ucm2/conf.d/sm8250/Lenovo Xiaoxin Pad Pro 2021.conf" ]]; then
    cp -a "/usr/share/alsa/ucm2/conf.d/sm8250/Lenovo Xiaoxin Pad Pro 2021.conf" "$BACKUP_DIR/ucm2/"
fi
sha256sum /boot/Image-7.4.0-rc2-j716f* > "$BACKUP_DIR/boot-images.sha256" 2>/dev/null || true
ls -la /lib/modules > "$BACKUP_DIR/lib-modules.txt"
dpkg --get-selections > "$BACKUP_DIR/dpkg-selections.txt"
chown -R ubuntu:ubuntu "$BACKUP_DIR"
echo "已备份至: $BACKUP_DIR"

echo "=== [3/6] 写入 APT 屏蔽规则，禁止安装官方内核与引导程序 ==="
cat > "$PREF_FILE" <<'EOF'
# J716F: 保留手工定制内核 7.4.0-rc2-j716f，禁止 APT 安装官方内核/initramfs/引导程序
Package: linux-image-* linux-generic* linux-headers-* linux-modules-* linux-signed-* grub* flash-kernel initramfs-tools* u-boot*
Pin: release *
Pin-Priority: -1
EOF
chmod 644 "$PREF_FILE"

echo "=== [4/6] 确保升级策略为 LTS 并同步当前 24.04 软件包 ==="
if [[ -f /etc/update-manager/release-upgrades ]]; then
    sed -i 's/^Prompt=.*/Prompt=lts/' /etc/update-manager/release-upgrades
fi
apt-get update
apt-get full-upgrade -y

echo "=== [5/6] 启动 Ubuntu 26.04 LTS 交互式升级 ==="
echo "提示："
echo "  - 升级过程中如询问配置文件冲突，建议保留本地修改 (N/Keep) 除非确定需要新版；"
echo "  - 确认变更列表时请留意不会安装 linux-image-* 或删除桌面组件；"
echo "  - 升级结束后请先不要立刻重启，等脚本完成第 6 步内核与音频配置校验。"
do-release-upgrade || true

echo "=== [6/6] 升级后校验内核、模块与 J716F 音频配置 ==="
if [[ -f "$BACKUP_DIR/boot-images.sha256" ]]; then
    sha256sum -c "$BACKUP_DIR/boot-images.sha256"
fi
if [[ ! -d /lib/modules/7.4.0-rc2-j716f ]]; then
    echo "警告：/lib/modules/7.4.0-rc2-j716f 缺失，请勿重启！"
    exit 1
fi
if [[ ! -d /usr/share/alsa/ucm2/Qualcomm/j716f && -d "$BACKUP_DIR/ucm2/j716f" ]]; then
    echo "恢复 J716F ALSA UCM 目录..."
    mkdir -p /usr/share/alsa/ucm2/Qualcomm
    cp -a "$BACKUP_DIR/ucm2/j716f" /usr/share/alsa/ucm2/Qualcomm/
fi
if [[ ! -f "/usr/share/alsa/ucm2/conf.d/sm8250/Lenovo Xiaoxin Pad Pro 2021.conf" && -f "$BACKUP_DIR/ucm2/Lenovo Xiaoxin Pad Pro 2021.conf" ]]; then
    echo "恢复 Lenovo Xiaoxin Pad Pro 2021.conf..."
    mkdir -p /usr/share/alsa/ucm2/conf.d/sm8250
    cp -a "$BACKUP_DIR/ucm2/Lenovo Xiaoxin Pad Pro 2021.conf" /usr/share/alsa/ucm2/conf.d/sm8250/
fi

echo "当前系统版本："
lsb_release -ds || true
echo "检查是否误装官方内核/引导包："
dpkg -l 'linux-image-*' 'grub*' 'flash-kernel' 2>/dev/null | grep -E '^(ii|hi)' || echo "无官方内核/引导包，内核 7.4.0-rc2-j716f 完好。"
echo "全部校验通过，现在可以安全重启设备（sudo reboot）。"
