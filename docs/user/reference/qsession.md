# qsession 后台会话保持工具

`qsession` 是随 QShell 附带的轻量级命令行工具（支持 **Linux** 与 **macOS**，不依赖 Qt），用于在 SSH 断连后保持 Shell 会话在后台继续运行，并在重新连接时恢复现场。

与 `tmux` / `screen` 不同，`qsession` **不做分屏、窗口管理或终端屏幕模拟**，也不切换到备用屏幕（alternate screen）。程序输出直接交给当前终端，因此可以继续使用 QShell 滚动条、鼠标滚轮以及手机 SSH 客户端（如 Termius）的原生滑动来查看滚动历史。

---

## 1. 编译与安装

### 随 QShell 一起安装

在 Linux / macOS 上构建并安装 QShell 时，`qsession` 会自动一起编译并安装到 `bin/qsession`：

```bash
cmake -B build -S .
cmake --build build
cmake --install build
```

也可以只安装 `qsession` 到用户目录（无需 `sudo`）：

```bash
cmake --install build/tools/qsession --prefix ~/.local
```

### 独立编译（无 Qt 依赖）

如果需要在仅安装了基础 C++ 编译器的远端服务器上使用，可以直接单独构建 `tools/qsession`：

```bash
cmake -S tools/qsession -B build-qsession
cmake --build build-qsession
cmake --install build-qsession --prefix ~/.local
```

> 请确保 `~/.local/bin` 已加入远端用户的 `PATH`，以便通过 SSH 登录后直接执行 `qsession`。

---

## 2. 常用命令

| 命令 | 说明 |
| --- | --- |
| `qsession` | 连接名为 `main` 的会话；若不存在则自动新建 |
| `qsession <name>` | 连接名为 `<name>` 的会话；若不存在则自动新建 |
| `qsession attach [name]` / `qsession a [name]` | 同上，`name` 省略时默认为 `main` |
| `qsession list` | 列出当前存活的会话（同时自动清理失效 socket） |
| `qsession kill <name>` | 强制结束指定会话及其后台进程 |
| `qsession -h` / `qsession --help` | 显示用法帮助 |

> 会话名不能包含 `/` 或控制字符，也不能以 `.` 开头。新建会话默认启动当前环境变量 `$SHELL` 指定的 Shell（未设置时回退到 `/bin/sh`）。

### 典型工作流

在电脑（QShell）上启动任务：

```bash
qsession work
# 执行耗时命令，例如编译或监控日志
./build.sh
```

离开电脑时直接关闭终端或按 `Ctrl+\` 断开，任务会在后台继续运行。随后在手机（如 Termius）SSH 登录同一主机并接管会话：

```bash
qsession work
```

---

## 3. 断开与退出会话

| 操作 | 效果 |
| --- | --- |
| 按 `Ctrl+\` | **断开（detach）**：退出前台客户端，Shell 与正在运行的程序留在后台继续运行 |
| 直接断开 SSH / 关闭终端窗口 | **断开（detach）**：同上，会话继续在后台运行 |
| 在空命令行按 `Ctrl+D` 或输入 `exit` | **退出会话**：Shell 正常退出，后台进程清理 socket 并结束会话 |
| 在会话外执行 `qsession kill <name>` | **强制结束会话**：向会话进程发送挂断信号并清理 socket |

进入会话后，环境变量 `QSESSION` 会被设为当前会话名，可用于在 Shell 提示符中显示当前会话，同时用于防止在会话内部嵌套执行 `qsession`。

---

## 4. 会话状态提醒与 Shell 提示符配置

### 开箱即用的自动提醒

- **进入 / 重连横幅**：每次新建或重连会话时，终端会输出一行暗色提示（如 `[qsession: created 'main' (detach: Ctrl+\)]` 或 `[qsession: attached to 'main' (detach: Ctrl+\)]`），退出或断开时输出对应结束提示。
- **QShell 顶部状态栏自动联动**：`qsession` 进入与退出时会发送 `OSC 1337;QSession=<name>` 转义序列。在 QShell 中使用时，终端顶部会自动显示当前会话名称与 `Ctrl+\ detach` 提示条（即使在 `vim`、`htop` 或刷屏日志中也持续可见），并在退出、断开或连接中断时自动隐藏；其他不支持该序列的终端会静默忽略，无副作用。

### 在 Shell 提示符中显示当前会话

在外部终端或手机 SSH 客户端（如 Termius）中，推荐结合 `$QSESSION` 环境变量将当前会话名加入 Shell 提示符，以便随时确认自己正处于 `qsession` 内：

**Bash**（添加到 `~/.bashrc` 末尾）：

```bash
if [ -n "$QSESSION" ]; then
    PS1="[qs:$QSESSION] $PS1"
fi
```

**Zsh**（添加到 `~/.zshrc` 末尾）：

```zsh
if [[ -n "$QSESSION" ]]; then
    PROMPT="[qs:$QSESSION] $PROMPT"
fi
```

**Fish**（添加到 `~/.config/fish/config.fish`）：

```fish
if set -q QSESSION
    functions -c fish_prompt _orig_fish_prompt
    function fish_prompt
        echo -n "[qs:$QSESSION] "
        _orig_fish_prompt
    end
end
```

**Starship**（添加到 `~/.config/starship.toml`）：

```toml
[env_var.QSESSION]
format = "[[qs:$env_value]($style) ]"
style = "bold cyan"
```

---

## 5. 行为特点与注意事项

- **重连历史重放**：每个会话的后台进程会缓存最近 **200 KB** 的原始输出。重新 attach 时会从完整行边界开始原样重放给终端，重放内容会自然进入终端的本地滚动缓冲区。
- **单客户端独占**：同一会话同时只允许一个客户端连接。新的 `qsession attach` 会自动踢掉旧客户端（旧端显示 `[qsession: detached from '<name>']`）；执行 `qsession list` 不会影响已连接的客户端。
- **窗口尺寸同步**：连接时及终端窗口大小变化时会自动向远端 PTY 同步尺寸并触发 `SIGWINCH`。
- **全屏程序说明**：由于重放的是原始字节流而非终端快照，`vim`、`htop` 等全屏交互程序在重连后可能出现画面错位，按 `Ctrl+L` 触发重绘即可恢复。
- **快捷键占用**：`Ctrl+\` 被 `qsession` 用作断开快捷键，无法透传给会话内的程序（如需发送 `SIGQUIT` 请改用 `kill -QUIT`）。
- **Socket 路径与权限**：会话 socket 存放在 `/tmp/qsession-<uid>/<name>`，目录权限严格校验为 `0700` 且归属当前用户。
- **后台进程存活前提**：若远端 Linux 启用了 systemd 且配置了注销时清理用户进程（`KillUserProcesses=yes`），需要执行 `loginctl enable-linger <user>` 才能在所有 SSH 会话断开后继续保留后台进程。
