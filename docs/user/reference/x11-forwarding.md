# SSH X11 图形转发

QShell 在建立 SSH 会话时会自动请求多连接 X11 转发，让你在远端 Linux 开发机上直接启动 `meld`、`xclock`、`qsvn`、`studio.sh` 等图形界面应用并显示在本地桌面。如果本地不存在可用 X Server 或远端服务器禁止 X11 转发，SSH 会话仍会正常连接，仅不开启转发。

---

## 1. 各平台使用方式

### 1.1 Windows：内置便携 VcXsrv，零配置即用

Windows 发布包已内置便携 X11 运行时（`x11-runtime/7zr.exe` 与带版本号的 `vcxsrv*.7z`），**无需安装 VcXsrv、无需运行 XLaunch、也无需手工配置 `DISPLAY`**：

1. 首次建立 SSH 连接时，QShell 无需管理员权限自动将 VcXsrv 解压至当前用户的本地应用数据目录（`%LOCALAPPDATA%\qiushao\qshell\x11\vcxsrv`）。升级 QShell 更换便携包版本后会自动刷新解压。
2. QShell 在 `:44` 至 `:99` 范围内挑选第一个空闲显示号，在后台静默启动私有 VcXsrv 实例，并生成本次进程专用的随机 `MIT-MAGIC-COOKIE-1` 与 `.Xauthority` 文件（不使用不安全的 `-ac` 开放访问选项）。
3. 进入的 SSH X11 通道通过回环 TCP 桥接至该本地 VcXsrv 实例；QShell 退出时自动关闭该私有实例。
4. 若你使用自行编译且未打包内置运行时的版本，QShell 仍可回退连接本机 `127.0.0.1:6000` 上已手动启动的 X Server。

> **Windows 防火墙提示说明**：上游 VcXsrv 的 TCP 监听默认绑定所有本地网卡，在全新的 Windows 用户配置下首次启动时可能会弹出一次 Windows Defender 防火墙授权提示，属正常现象。由于启用了每进程随机 Xauthority Cookie 校验，未持有该 Cookie 的外部客户端无法连接到该显示服务。

### 1.2 Linux

- QShell 自动读取当前环境变量 `DISPLAY` 与 `XAUTHORITY`（支持 `:0` 类 Unix Domain Socket 及 `host:display.screen` TCP 地址），并通过 `xauth` 读取认证 Cookie。
- 请确保已安装 `xauth`（Ubuntu/Debian：`sudo apt install xauth`）。
- 在 Wayland 桌面环境下，需要系统已启用 Xwayland。

### 1.3 macOS

1. 安装并启动 [XQuartz](https://www.xquartz.org/)（首次安装后通常需要注销或重启一次使 launchd `DISPLAY` 生效）。
2. QShell 会自动从 `PATH` 或 `/opt/X11/bin/xauth` 查找 `xauth`，并支持 XQuartz 的 launchd socket 路径。

---

## 2. 独立 D-Bus 会话支持

启用 X11 转发后，QShell 会优先尝试通过远端的 `dbus-run-session` 为当前 SSH 登录 Shell 创建独立的 D-Bus 会话：

- 典型场景：在远端工作副本直接运行 `qsvn`，它拉起的 `meld` 等工具会共享同一条独立 D-Bus 总线，不会相互冲突或无法弹窗；退出 Shell 时总线自动销毁。
- 如果远端主机未安装 `dbus-run-session` 或启动失败，QShell 会在短暂超时后自动回退为普通 SSH 登录 Shell。

---

## 3. 安全注意事项

- 三个平台均会将本地 X Server 的认证 Cookie 提供给远端 SSH 会话（与 Windows 一致，不再采用系统 `ssh -X` 的不可信扩展受限策略）。
- **请仅在可信的 SSH 开发/编译主机上使用 X11 转发。**
- 远端服务端 `/etc/ssh/sshd_config` 需开启 `X11Forwarding yes`（若缺少 `xauth`，远端也需安装 `xauth` 以便 `sshd` 写入远端 `.Xauthority`）。

---

## 4. 性能基准测试与排错

QShell 在跨平台 X11 通道中禁用了 TCP Nagle 算法，并对所有通道实施背压与分批调度，确保窗口高频重绘时终端输入和界面事件循环依然流畅。

### 复现 X11 性能对比

确保远端服务器已安装 `x11perf`，关闭其他高负载图形程序后运行仓库内置的基准脚本：

```bash
qshell --script scripts/lua/x11_benchmark.lua -- <ssh会话名> /tmp/x11-result.log
```

脚本会在远端执行 `x11perf -repeat 3 -time 2 -rect500 -putimage500`，并将汇总结果写入日志文件，可用于对比不同网络环境或版本间的 X11 吞吐表现。

### 常见问题排查

| 现象 | 排查方向 |
| --- | --- |
| 远端 `echo $DISPLAY` 为空 | 检查服务端 `sshd_config` 是否开启 `X11Forwarding yes` 以及远端是否安装了 `xauth` |
| Linux / macOS 无法显示窗口 | 确认本机 `xauth list $DISPLAY` 有输出；macOS 确认 XQuartz 已启动；Wayland 确认 Xwayland 正在运行 |
| 远程软件提示 `DRI2` / `DRI3` 错误 | QShell 已内置 X11 `QueryExtension` 过滤机制自动屏蔽远端 `DRI2`/`DRI3` 探测，若仍有渲染异常可尝试在远端设置 `LIBGL_ALWAYS_INDIRECT=1` |
| 粘贴远程 X11 应用内容时卡顿 | QShell 已内置跨平台 X11 剪贴板子进程读取防死锁机制，避免主界面事件循环阻塞 |
