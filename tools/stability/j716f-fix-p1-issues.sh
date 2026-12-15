#!/usr/bin/env bash
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    echo "请使用 sudo 运行：sudo $0"
    exit 1
fi

echo "=== [1/3] 修复 j716f-primary-pon.py (兼容新内核无辅助 pmic@a:pon 节点) ==="
cat > /usr/local/libexec/j716f-primary-pon.py <<'PYEOF'
#!/usr/bin/python3
"""Prefer J716F primary PON so its power-key children can be instantiated."""
from pathlib import Path
import json, os, subprocess, time

BASE = Path('/sys/bus/platform/devices')
PRIMARY = BASE / 'c440000.spmi:pmic@0:pon@800'
AUX = BASE / 'c440000.spmi:pmic@a:pon@800'
DRIVER = Path('/sys/bus/platform/drivers/qcom-pon')

def need(ok, message):
    if not ok:
        raise RuntimeError(message)

def main():
    need(os.geteuid() == 0, 'root required')
    need(b'lenovo,j716f' in Path('/sys/firmware/devicetree/base/compatible').read_bytes().split(b'\0'), 'J716F only')
    uptime = float(Path('/proc/uptime').read_text().split()[0])
    if uptime < 8:
        time.sleep(8 - uptime)
    need(PRIMARY.exists(), 'primary PMIC PON node missing')
    result = {
        'primary_bound': (PRIMARY / 'driver').exists(),
        'aux_present': AUX.exists(),
        'aux_bound': AUX.exists() and (AUX / 'driver').exists(),
        'rebound': False,
    }
    if not result['primary_bound']:
        need(b'qcom,pm8941-pwrkey' in (PRIMARY / 'of_node/pwrkey/compatible').read_bytes(), 'wrong power-key node')
        if AUX.exists() and (AUX / 'driver').exists():
            need((AUX / 'driver').resolve() == DRIVER, 'unexpected auxiliary driver')
            need(not any(x.is_dir() for x in (AUX / 'of_node').iterdir()), 'auxiliary PON has children')
            (DRIVER / 'unbind').write_text(AUX.name + '\n')
            time.sleep(0.5)
        try:
            Path('/sys/bus/platform/drivers_probe').write_text(PRIMARY.name + '\n')
            need((PRIMARY / 'driver').exists(), 'primary did not bind')
        except BaseException:
            if AUX.exists() and not (AUX / 'driver').exists():
                Path('/sys/bus/platform/drivers_probe').write_text(AUX.name + '\n')
            raise
        result['rebound'] = True
    subprocess.run(['modprobe', 'pm8941_pwrkey'], check=True)
    result['primary_bound'] = (PRIMARY / 'driver').exists()
    result['input_names'] = [
        (x / 'device/name').read_text().strip()
        for x in Path('/sys/class/input').glob('event*')
        if (x / 'device/name').exists() and 'pm8941' in (x / 'device/name').read_text()
    ]
    d = Path('/var/lib/j716f-input')
    d.mkdir(mode=0o700, exist_ok=True)
    (d / 'primary-pon.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result))

if __name__ == '__main__':
    main()
PYEOF
chmod 755 /usr/local/libexec/j716f-primary-pon.py
systemctl reset-failed j716f-primary-pon.service 2>/dev/null || true
systemctl restart j716f-primary-pon.service
echo -n "j716f-primary-pon: "; systemctl is-active j716f-primary-pon.service

echo "=== [2/3] 消除双 OOM 冲突（停用 systemd-oomd，优化 earlyoom 保护桌面与输入法） ==="
systemctl disable --now systemd-oomd.service systemd-oomd.socket 2>/dev/null || true
cat > /etc/default/earlyoom <<'EOF'
EARLYOOM_ARGS="-r 60 -m 5 -s 10 --avoid '(^|/)(systemd|sshd|gnome-shell|gdm3|Xwayland|pipewire|wireplumber|fcitx5|j716f-wechat-touchd|j716f-stylus-btn)$' --prefer '(^|/)(chrome|chromium|firefox|wps|et|wpp|electron|spark-store|Web Content|WebKitWebProcess)$'"
EOF
systemctl enable --now earlyoom.service
systemctl restart earlyoom.service
echo -n "earlyoom: "; systemctl is-active earlyoom.service
echo -n "systemd-oomd: "; systemctl is-active systemd-oomd.service || true

echo "=== [3/3] 降低 Clash Verge 软件渲染 UI 的 CPU 调度优先级 ==="
if [[ -f /usr/local/bin/clash-verge-gnome ]] && ! grep -q 'nice -n 10' /usr/local/bin/clash-verge-gnome; then
    sed -i 's|^exec /usr/bin/clash-verge|exec nice -n 10 /usr/bin/clash-verge|' /usr/local/bin/clash-verge-gnome
    echo "已更新 /usr/local/bin/clash-verge-gnome (nice -n 10)"
fi

echo "=== 验证系统失败服务清单 ==="
systemctl --failed --no-pager --plain
echo "全部 3 项中优先级修复完成！"
