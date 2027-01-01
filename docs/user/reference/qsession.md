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

### 将已经运行的本地任务转入后台

在 Linux 或 macOS 上，即使启动 Codex 等交互程序前没有运行 `qsession`，也可以中途移交整个 QShell 本地终端。

1. 在运行任务的本地终端内右键，选择 **转入 qsession 后台运行…**。
2. 输入未使用的会话名，例如 `codex-work`，确认后可在原标签继续操作。屏幕和滚动历史会保留，右键菜单中可以查看重连命令。
3. 在手机上通过 SSH 以**同一用户**登录**运行 QShell 的电脑**，先确认列表中有目标会话，再连接。

```bash
qsession list
qsession attach codex-work
```

手机执行 `qsession attach` 后，电脑端的标签会断开，任务会继续运行。仅执行 `qsession list` 不会断开原标签。也可以提前按 `Ctrl+\` 断开，或直接关闭 QShell。电脑需要保持开机且不休眠。

移交保留原 Shell、工作目录和前台进程。重连时会先显示移交时当前屏幕的纯文本和之后的输出，移交前的滚动历史及颜色不会复制。全屏程序如果显示不完整，可尝试调整窗口大小或按 `Ctrl+L` 重绘。移交不会修改已运行进程的环境变量，原 Shell 中不会自动新增 `$QSESSION`。

请使用随 QShell 一起安装的同版本 `qsession`。如果名称已占用，原终端会保持连接，可以换个名字重试。**内置 SSH 和串口标签不支持移交**。如果在本地终端内手动运行了 `ssh`，移交的会话保存在本机，手机仍需先连回本机。

### 启动任务前创建后台会话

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

新建或重连会话时，终端会显示一行提示，例如 `[qsession: attached to 'main' (detach: Ctrl+\)]`。分离或退出时也会显示对应的会话名。

### 在 Shell 提示符中显示当前会话

如果希望每次输入命令时都能看到会话名，可以在提示符中加入 `$QSESSION`。例如，在 `codex` 会话中，下面的配置会为提示符加上 `[qs:codex]` 前缀。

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
