# 终端核心、多协议后端与 X11 转发实现方案

本文说明终端基类 `BaseTerminal`、三种协议后端（Local / SSH / Serial）、跨平台 X11 转发及终端历史补全的实现机制。

---

## 1. `BaseTerminal` 统一终端流水线

源码：`src/ui/terminal/BaseTerminal.{h,cpp}`

`BaseTerminal` 继承自 `QTermWidget`，为三种协议屏蔽公共交互逻辑，统一维护以下数据通路：

```mermaid
flowchart LR
    USER["键盘 / 粘贴 / CommandWindow / Lua / MCP"] --> SEND["sendUserData()"]
    SEND --> DET["XyModemCommandDetector\n(命令上下文监控)"]
    SEND --> COMP["TerminalCommandCompletion\n(回显与前缀补全状态)"]
    SEND --> WRITE["writeToBackend() (纯虚)"]
    WRITE --> BACKEND["PtyQt / libssh2 / QSerialPort"]
    BACKEND --> RECV["receiveBackendData()"]
    RECV --> XFER{"活动文件传输?\nZMODEM / X/YMODEM / SerialFileAccess"}
    XFER -- 是 --> PROTO["协议状态机消费原始字节"]
    XFER -- 否 --> DISP["displayTerminalData() -> QTermWidget::recvData()"]
    DISP --> LOG["日志录制 / 时间戳 / 关键字高亮 / onNewLine 信号"]
```

核心设计要点：

- **串口/文件访问互斥**：当 `isFileAccessBusy()` 为真（如串口目录浏览或文件读写进行中）时，统一拦截键盘、粘贴、按钮栏与 Lua/MCP 的发送请求，避免控制帧与用户输入交错。
- **日志录制**：监听 `QTermWidget::onNewLineWithTimestamp`，按需导出已有滚动缓冲（`saveHistory`）并每 10 行刷盘；自动日志根据全局 `autoSaveLog` 与 `autoSaveLogDirectory` 在打开会话时启动。
- **关键字高亮**：通过 `BaseTerminal::buildHighlightMenu()` 将高亮词及颜色交给 `QTermWidget` 渲染层，并维护色块菜单供修改或移除。
- **工作目录定位**：定义虚接口供右键「在文件中打开当前工作目录」调用，解析成功后发射 `workingDirectoryResolved(path, error)`，由 `MainWindow` 统一退出全屏、展开侧边栏并定位至对应目录。

---

## 2. 三种协议后端实现

### 2.1 本地 Shell（`LocalTerminal`）

源码：`src/ui/terminal/LocalTerminal.{h,cpp}`

- 使用 `third_party/ptyqt`（`IPtyProcess`）创建本地伪终端（Unix PTY / Windows ConPTY），默认环境变量 `TERM=xterm-256color`，初始目录为用户主目录。
- **工作目录探测**：
  - Linux：读取 `/proc/<foreground_pid>/cwd`。
  - macOS：通过 `proc_pidinfo(..., PROC_PIDVNODEPATHINFO, ...)` 读取当前进程工作目录。
  - Windows：优先通过 PEB `ReadProcessMemory` 获取进程当前目录，无法读取时回退解析 PowerShell 提示符路径。
- 内置 `LocalFileAccess`（实现 `RemoteFileAccess`），所有目录遍历、文件读写与 VCS 命令均通过 `QtConcurrent::run` / `QProcess` 异步执行。

### 2.2 SSH 后端与非阻塞事件泵（`SSHTerminal`）

源码：`src/ui/terminal/SSHTerminal.{h,cpp}`, `src/ui/terminal/SshSocket.h`

三平台统一基于 `libssh2-1.11.1`（Linux/macOS 链接 OpenSSL，Windows 链接 WinCNG）实现**单 Socket、非阻塞、事件驱动**的多路复用引擎：

- **连接、主机密钥与认证**：
  - 连接前将 TCP Socket 设为非阻塞并关闭 Nagle（`TCP_NODELAY`），避免小交互包与 X11 请求受延迟确认拖慢。
  - `verifyHostKey()` 通过 `libssh2_knownhost_*` 校验 `~/.ssh/known_hosts`（支持 RSA / DSS / ECDSA 256/384/521 / ED25519）；未知主机自动记录（TOFU），指纹冲突则阻断连接并给出 SHA-256 指纹警告。
  - `authenticate()` 支持公钥优先（自动探测 `<key>.pub`）与密码认证。
- **多通道复用事件泵（`pumpIo()` / `scheduleIoPump()`）**：
  - 由 `QSocketNotifier`（`readNotifier_` / `writeNotifier_`）触发，同一 `LIBSSH2_SESSION` 上同时驱动：
    1. 交互式 Shell 通道（`xterm-256color`，支持 `termSizeChange` 稳定重发 PTY resize 跨越 `EAGAIN`）。
    2. 多个并发 X11 转发通道（`X11Forward`）。
    3. 异步 SFTP 状态机（`pumpSftp()`）。
    4. 旁路工作目录探测通道（`pumpWorkingDirectory()`，在远端执行 `ps` / `/proc/<pid>/cwd` / `lsof`）。
    5. 排队式远程命令执行通道（`pumpExec()`，供 Git/SVN 命令执行，单次 stdout/stderr 上限 `16 MiB`）。
  - 使用 `libssh2_session_block_directions()` 区分底层 TCP 发送背压与等待远端通道窗口调整；所有 `EAGAIN` 状态下的写缓冲保持地址稳定。
  - 由于读/写某通道时 libssh2 可能在内部缓冲其他通道的数据包，泵会在必要时触发 `QTimer::singleShot(0)` 调度下一拍；单通道单次批量上限 `256 KiB`，并对本地 X11 Socket 写队列施加背压，防止高频绘图饿死 Qt 事件循环；远端 EOF 前会排空剩余绘制字节再关闭本地连接。

### 2.3 串口后端（`SerialTerminal`）

源码：`src/ui/terminal/SerialTerminal.{h,cpp}`

- 基于 `QSerialPort`，支持可编辑波特率、数据位、校验位、停止位、硬件/软件流控。
- **Text 模式**：将字节流交由 `BaseTerminal::receiveBackendData()` 正常渲染；按需懒创建 `SerialFileAccess` 并在收到原始串口数据时由其钩子优先截获协议帧。
- **Bin（十六进制）模式**：
  - 接收字节按大写两位十六进制分组（如 `41 00 FF`）格式化输出；发送数据同样以十六进制回显。
  - 底部附加专用 `QLineEdit`（`binaryInput_`），用正则 `\A(?:[0-9A-Fa-f]{2}\s*)+\z` 校验合法字节串；非法输入不发送且保留在输入框。
  - 禁用 `SerialFileAccess`、历史命令补全以及 X/Y/ZMODEM 自动识别。

---

## 3. 跨平台 SSH X11 转发实现

源码：`src/ui/terminal/UnixX11Display.{h,cpp}`, `WindowsX11Server.{h,cpp}`, `X11RequestFilter.h`, `X11Clipboard.{h,cpp}`

### 3.1 本地 X Server 接入

- **Linux / macOS（`UnixX11Display`）**：解析 `$DISPLAY`（支持 `/tmp/.X11-unix/X<N>`、XQuartz launchd Socket 与 `host:N` TCP），调用 `xauth`（macOS 兼容 `/opt/X11/bin/xauth`）获取 `MIT-MAGIC-COOKIE-1` 并验证连通性。
- **Windows（`WindowsX11Server`）**：
  - 查找顺序：环境变量覆写（`QSHELL_X11_SERVER` 等）→ 同目录 `x11/` → `x11-runtime/` 中的 `7zr.exe` + `vcxsrv*.7z`。
  - 首次使用时免提权解压到 `QStandardPaths::AppLocalDataLocation/x11/vcxsrv`（通过包含包名与体积的标记文件实现升级自动刷新）。
  - 在 `:44..:99` 中分配首个空闲显示号，生成每进程独立的随机 16 字节 `MIT-MAGIC-COOKIE-1` 并写入 `.Xauthority`，静默拉起 `vcxsrv.exe -multiwindow -clipboard -silent-dup-error -noreset -listen tcp -auth <file> -wgl`。退出进程时回收子进程。

### 3.2 独立 D-Bus 会话、DRI 过滤与剪贴板防死锁

1. **D-Bus 会话（`tryStartDbusShell()`）**：X11 转发就绪后，先尝试在远端通过 `dbus-run-session -- sh -c '... exec "$SHELL" -l'`（3 秒超时）启动登录 Shell，使远端 `qsvn`/`meld` 等共享独立总线；失败时回退至普通 `libssh2_channel_shell`。
2. **DRI2 / DRI3 协议过滤（`X11RequestFilter.h`）**：在转发流中拦截 X11 `QueryExtension`（opcode 98）对 `DRI2`/`DRI3` 的查询，将扩展名改写为 `----`，促使远端图形程序直接回退到兼容渲染路径，避免尝试本地 DRM/FD 传递导致报错。
3. **X11 剪贴板防死锁（`X11Clipboard`）**：当用户向 QShell 粘贴来自远端 X11 应用复制的文本时，如果在主线程直接调用 `QClipboard::text()`，主线程会阻塞等待 X11 Selection 响应，而该响应又必须依赖主线程中的 SSH X11 转发泵才能送达，形成死锁。QShell 在检测到存在活跃 X11 客户端且剪贴板不归本进程所有时，派生短生命周期子进程 `qshell -platform <p> --read-x11-clipboard <mode>` 异步读出剪贴板内容，主线程保持事件循环畅通从而彻底规避死锁。

---

## 4. 终端历史命令补全与嵌套分屏

### 4.1 终端内联前缀补全（`TerminalCommandCompletion`）

源码：`src/ui/terminal/TerminalCommandCompletion.{h,cpp}`, `src/ui/command/CommandCompletionPopup.{h,cpp}`

- 通过观察终端回显与当前光标位置推断正在编辑的命令行，在以下场景自动静默暂停：备用屏幕（`vim`/`top` 等）、应用光标模式、密码无回显输入、`Ctrl+C`/`Ctrl+D` 中断与串口 `bin` 模式。
- 与 `CommandWindow` 共享 `CommandHistory` 单例与 `CommandCompletionPopup`（最多 20 条不区分大小写前缀匹配）。
- 接受候选回填时，发送 `Ctrl+E` + 按 Unicode 字素簇计数的退格字符清除原输入，再写入选中命令（多行命令在 Shell 启用括号粘贴模式时自动包裹 `\x1b[200~...\x1b[201~`）。

### 4.2 嵌套分屏与全屏

源码：`src/ui/MainWindow.cpp`

- 每个标签页根容器可以是 `BaseTerminal`、空分屏 `QFrame` 或递归 `QSplitter` 树。
- 拆分时将目标终端替换为新的双槽 `QSplitter`（一侧保留原终端，另一侧插入可选中的空分屏占位符）；双击左侧会话若存在 `activeEmptySplitPane_`，直接调用 `QSplitter::replaceWidget()` 原地填充。
- 关闭分屏时将兄弟节点提升替换父级 `QSplitter`，保持剩余空间比例稳定。
- 全屏模式将当前标签页根控件从 `SessionTabWidget` 临时移至独立顶层 `QWidget` 窗口，附带可拖拽并持久化相对坐标的 `DraggablePushButton`，退出全屏时恢复原标签位置。
