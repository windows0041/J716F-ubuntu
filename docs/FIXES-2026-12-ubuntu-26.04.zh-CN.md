# J716F Ubuntu 26.04 LTS / GNOME 50 适配与稳定性修复（2026-12）

本说明汇总了联想小新 Pad Pro 2021（TB-J716F，`7.4.0-rc2-j716f`）从 Ubuntu 24.04 LTS 升级至 **Ubuntu 26.04 LTS (GNOME 50)** 后的全套硬件、休眠与桌面交互修复（包含此前遗漏未合入主分支的 `ff1e3ac` 自动旋转重连修复）。

## 1. 传感器与自动旋转修复
- **`tools/sensors/j716f-autorotate-daemon` & `j716f-autorotate.service`**（补齐原 `ff1e3ac` 提交）：
  - 监听 `iio-sensor-proxy` 的 D-Bus `notify::g-name-owner` 与 `PrepareForSleep` 信号，并增加 30s 健康检查；在休眠唤醒或 `iio-sensor-proxy` 重启后自动重新 `ClaimAccelerometer`，避免自动旋转永久失效。
- **`configs/ubuntu/sensors/iio-sensor-proxy-ssc.conf`**：
  - Ubuntu 26.04 的上游 `iio-sensor-proxy.service` 新增了 `RestrictAddressFamilies=AF_UNIX AF_LOCAL AF_NETLINK`，拦截了高通 SLPI 传感器所需的 `AF_QIPCRTR`。在 drop-in 中追加 `AF_QIPCRTR` 放行后，加速度计与自动旋转恢复正常。

## 2. 长休眠（s2idle）唤醒登录界面卡死 & 高负载桌面假死修复
- **`configs/ubuntu/systemd-no-watchdog/99-j716f-no-watchdog.conf`** & **`tools/stability/j716f-fix-suspend-freeze.sh`**：
  - 根因：J716F 采用 `s2idle` 睡眠，挂起超过 3 分钟唤醒瞬间 `systemd` 触发 `WatchdogSec=3min` 误杀并重启 `systemd-logind`，导致 `gnome-shell` 接管 `/dev/input/event*` 全部报 `Device already taken`，登录与桌面输入彻底瘫痪。
  - 修复：为 `systemd-logind` / `systemd-udevd` / `systemd-journald` 配置 `WatchdogSec=0`；同时安装并启用 `rtkit`（`RealtimeKit1`），恢复 GNOME 50 / Mutter 50 KMS 渲染线程的实时高优先级调度，避免高负载下桌面假死。

## 3. GNOME Shell 50 扩展适配
- **`tools/gnome-extensions/j716f-touch-drag@local/`**：更新 `shell-version` 支持至 `50`，并将已移除的 `win.get_maximized()` / `unmaximize(flags)` 适配为 GNOME 50 的 `win.is_maximized()` 与兼容调用。
- **`tools/gnome-extensions/j716f-autorotate-qs@local/`**：更新 `shell-version` 支持至 `50`。

## 4. 微信单指触屏滑动 & 手写笔侧键（Wayland / XWayland）
- **`tools/input/j716f_wechat_touchd.c` & `j716f-wechat-touchd.service`**：
  - 通过 XInput 2.2 `XIGrabTouchBegin` / `XIAllowTouchEvents` 被动接管 XWayland 微信窗口单指纵向滑动，并通过内核 `/dev/uinput` 发送绝对坐标定位 + `REL_WHEEL` / `REL_WHEEL_HI_RES` 虚拟滚轮，绕开 GNOME 50 Mutter 对 `XTEST` 的拦截，彻底解决微信聊天框单指滑动误触发文字全选的问题（单指轻点 `XIRejectTouch` 原生回放，不影响实体鼠标）。
- **`tools/input/j716f_stylus_btn.c` & `j716f-stylus-btn.service`**：
  - 被动监听 `Goodix Active Pen`（不 `EVIOCGRAB`，不影响绘画压感与倾斜），通过 `/dev/uinput` 同步笔尖绝对坐标并映射上侧键为右键菜单、下侧键为菜单确认 / 终端 `Ctrl+Shift+V` 一键粘贴。

## 5. 保留定制内核安全升级 Ubuntu 26.04 LTS 工具
- **`tools/stability/j716f-upgrade-to-26.04.sh`**：写入 APT `Pin-Priority: -1` 禁止安装官方内核/引导包，升级前自动备份 UCM2 音频、udev 规则与 `/boot` 内核 SHA256，升级后自动校验恢复。
- **`tools/stability/j716f-restore-26.04.sh`**：升级后一键恢复 `iio-sensor-proxy` `AF_QIPCRTR`、`/dev/uinput` `input` 组权限、第三方源与 `gir1.2-webkit-6.0` / `mesa-va-drivers`。

## 6. GJS OSK 屏幕键盘加固、锁屏键盘修复与单页符号层
- **`tools/gnome-extensions/gjsosk-j716f/`**（`extension.js`、`stylesheet.css`）：
  - **锁屏/唤醒稳定性加固**：修复 `Main.keyboard.maybeHandleEvent` 对空 `actor` 抛出异常打断 `unlockDialog` 的问题，增加 `_disabled`/`_destroyed` 生命周期守卫与定时器清理，消除挂起唤醒后的对象已销毁报错；
  - **锁屏密码键盘必弹**：锁屏 `disable()` 时开启 `screen-keyboard-enabled=true`（避免存在磁吸/虚拟键盘时锁屏不弹键盘），解锁 `enable()` 时延迟 400ms 再关闭以避开内置键盘收起动画竞态；
  - **单页 32 符号切换层与键帽区分**：将第 5 行 `Alt` 替换为 `符`/`Ab` 符号切换键（单页全覆盖 32 个常用中英文符号，兼容 Fcitx5/WowType 中英文标点），并将 `Ctrl` 从图标改为清晰文字 `Ctrl` 以与 `Shift`（`⇧`）明确区分。

## 7. GNOME 50 Wayland 中文输入（Chrome / 终端 / Qt6）与 ChatGPT 拖动修复
- **`configs/ubuntu/j716f-desktop/90-j716f-fcitx5.conf`** & **`configs/ubuntu/dconf/35-j716f-fcitx5-im`**：显式设置 `gtk-im-module='fcitx'` 与 `QT_IM_MODULES=fcitx`（覆盖 Ubuntu 26.04 默认的 `wayland;ibus`），修复 GTK4 终端（Ptyxis）及 Qt6 应用回退至未运行 IBus 导致无法输入中文的问题。
- **`configs/ubuntu/desktop/google-chrome-wayland-fcitx5.desktop`**：使用 `--gtk-version=4 --ozone-platform=wayland` 启动 Google Chrome，使其在 GNOME 50 Wayland 下通过 `libim-fcitx5.so` 正常使用 Fcitx5/WowType 输入中文。
- **`configs/ubuntu/desktop/chatgpt-wayland.desktop`**：使用 `--ozone-platform=wayland --enable-wayland-ime` 启动 ChatGPT，修复更新后回退 XWayland 导致窗口标题栏无法拖动的问题。
