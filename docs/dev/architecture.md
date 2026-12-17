# QShell 总体架构设计

本文从系统分层、模块边界、核心类协作、线程模型与第三方依赖栈五个维度介绍 QShell 的整体架构设计。

---

## 1. 分层架构总览

QShell 采用清晰的四层桌面客户端架构，通过 `RemoteFileAccess` 与 `BaseTerminal` 两个核心抽象将 UI 展示层与底层传输协议彻底解耦：

```mermaid
flowchart TD
    subgraph UI["UI 展示与工作区层 (src/ui)"]
        MW["MainWindow / SessionTabWidget / CollapsibleDockWidget"]
        CMD["CommandWindow / CommandButtonBar / CommandHistoryDialog"]
        TREE["SftpFileTree / SftpTextEditor / PlainTextEditor / CodeHighlighter"]
        VCS["GitClient / GitDialogs / GitDiffView / SvnActions"]
        THEME["InterfaceTheme (QPalette + interface.qss + SVG IconEngine)"]
    end

    subgraph AUTO["自动化控制层"]
        LUA["LuaScriptEngine + ScriptRunner (src/scriptengine)"]
        MCP["McpHttpServer + McpToolRegistry (src/mcp)"]
    end

    subgraph TERM["终端与协议层 (src/ui/terminal)"]
        BASE["BaseTerminal (QTermWidget + 高亮/日志/补全/文件传输)"]
        LOCAL["LocalTerminal (PtyQt + LocalFileAccess)"]
        SSH["SSHTerminal (libssh2 非阻塞事件泵 + SFTP + X11 + Exec)"]
        SERIAL["SerialTerminal (QSerialPort + Text/Bin + SerialFileAccess)"]
    end

    subgraph CORE["核心能力与协议库 (src/core)"]
        CFG["ConfigManager / CryptoHelper / LanguageManager / CommandHistory"]
        RFA["RemoteFileAccess 接口 / SerialFileAccess / GzipCodec"]
        XFER["ZmodemProtocol/Transfer & XyModemProtocol/Transfer/Detector"]
    end

    subgraph TP["静态集成第三方库 (third_party)"]
        LIBS["qtermwidget · libssh2 · ptyqt · lua 5.4 · sol2 · tree-sitter · utf8proc · vcxsrv-runtime"]
    end

    MW --> BASE
    MW --> CMD
    MW --> TREE
    TREE --> RFA
    VCS --> RFA
    LUA --> MW
    MCP --> MW
    BASE --> LOCAL
    BASE --> SSH
    BASE --> SERIAL
    LOCAL --> RFA
    SSH --> RFA
    SERIAL --> RFA
    BASE --> XFER
    TERM --> LIBS
    CORE --> LIBS
    AUTO --> LIBS
```

---

## 2. 源码目录与职责划分

| 目录 | 核心职责 |
| --- | --- |
| `src/main.cpp` | `QApplication` 引导、X11 剪贴板防死锁子进程入口（`--read-x11-clipboard`）、CLI `--script` 参数解析、Windows 调试控制台开关 |
| `src/core/` | 无 UI 依赖的核心模型（`datatype.h`）、配置与凭据加密（`ConfigManager`、`CryptoHelper`）、国际化（`LanguageManager`）、共享历史库（`CommandHistory`）、Gzip 编解码（`GzipCodec`）、统一文件访问接口（`RemoteFileAccess`、`SerialFileAccess`）、MCP Shell 环境写入（`McpShellEnvironment`） |
| `src/core/zmodem/` | ZMODEM 协议帧编解码与传输状态机（`ZmodemProtocol`、`ZmodemTransfer`） |
| `src/core/xymodem/` | XMODEM / YMODEM 协议编解码、状态机与命令上下文检测（`XyModemProtocol`、`XyModemTransfer`、`XyModemCommandDetector`） |
| `src/ui/` | 主窗口 `MainWindow`、设置对话框 `SettingDialog`、主题引擎 `InterfaceTheme.h`、通用对话框布局 |
| `src/ui/terminal/` | `BaseTerminal` 及其三个协议子类 `LocalTerminal` / `SSHTerminal` / `SerialTerminal`、终端历史补全 `TerminalCommandCompletion`、跨平台 X11 支持（`UnixX11Display`、`WindowsX11Server`、`X11RequestFilter`、`X11Clipboard`） |
| `src/ui/session/` | 会话树与属性窗（`SessionTreeWidget`、`SessionEditDialog`、`GroupEditDialog`）、多标签（`SessionTabWidget`）、可折叠侧边栏（`CollapsibleDockWidget`）、统一文件树与作业（`SftpFileTree`、`SftpFileJob`）、内置代码编辑器及查找/大纲（`SftpTextEditor`、`PlainTextEditor`、`CodeHighlighter`、`EditorFindDialog`、`EditorFunctionOutline`、`EditorFunctionDialog`）、VCS 菜单探测（`VcsMenus.h`） |
| `src/ui/command/` | 命令窗口 `CommandWindow`、流式快捷按钮栏 `CommandButtonBar`、前缀补全弹窗 `CommandCompletionPopup`、历史管理弹窗 `CommandHistoryDialog` |
| `src/ui/git/` & `src/ui/svn/` | Git 客户端解析与 LCS 内存 Diff（`GitClient`）、统一并排差异视图（`GitDiffView`）、Git 对话框集（`GitDialogs`）、SVN 动作与对话框（`SvnActions`）、共享历史路径标红委托（`HistoryFileDelegate`） |
| `src/scriptengine/` | Lua 5.4 + sol2 引擎核心（`LuaScriptEngine`）、独立运行线程（`ScriptRunner`）及 7 个绑定模块（`App`、`Session`、`Screen`、`Timer`、`Zmodem`、`Http`、`Serial`） |
| `src/mcp/` | 本地 Streamable HTTP 服务（`McpHttpServer`）与 17 个 JSON-RPC 工具注册表（`McpToolRegistry`） |
| `src/resources/` | QRC 资源、`interface.qss` 主题模板、Bootstrap SVG 图标集、三语 `.ts` 翻译、平台元数据（`.desktop` / `Info.plist.in` / `qshell.rc.in`） |

---

## 3. 核心类协作关系

### 3.1 工作区与多终端组织

- `MainWindow` 拥有唯一的 `SessionTabWidget`、`CollapsibleDockWidget`、`CommandWindow`、`CommandButtonBar`、`LuaScriptEngine` 和 `McpHttpServer`。
- `SessionTabWidget` 的每个标签页根节点可以是单个 `BaseTerminal`、空分屏占位 `QFrame`，或是由 `QSplitter` 递归嵌套组成的任意分屏树。
- `MainWindow::currentTab_` 通过 `QApplication::focusChanged` 与标签页切换事件实时追踪当前激活终端，并将之同步给 `CollapsibleDockWidget::setTerminal()`（每个终端对应独立的 `SftpFileTree` 实例，切换标签或分屏时侧边栏视图自动跟随）。
- 全屏模式下，`MainWindow` 将当前标签页根控件从 `SessionTabWidget` 临时拆出移入独立全屏窗口，退出时原位插回并恢复全部状态与信号。

### 3.2 统一文件访问抽象（`RemoteFileAccess`）

`SftpFileTree`、`SftpTextEditor`、`GitClient` / `GitDialogs` 和 `SvnActions` 均**只面向抽象基类 `RemoteFileAccess` 编程**：

- **SSH** → `SshFileAccess`（内部复用 `SSHTerminal` 的非阻塞 libssh2 SFTP 与 Exec 通道）
- **本地 Shell** → `LocalFileAccess`（内部通过 `QtConcurrent::run` + `std::filesystem` + `QProcess` 异步执行）
- **文本串口** → `SerialFileAccess`（内部通过串口子 Shell 协议状态机与可选 ZMODEM/Gzip 完成文件浏览与编辑）

这使得目录树、代码编辑器、复制粘贴上传下载以及 Git/SVN 界面无需针对不同连接协议写重复代码。

---

## 4. 线程与并发模型

QShell 坚持 **GUI 单主线程 + 明确隔离的异步边界**，避免锁竞争与跨线程 UI 崩溃：

| 子系统 | 执行线程 | 与 GUI 线程的交互机制 |
| --- | --- | --- |
| UI 控件、事件分发、SSH 非阻塞 I/O、串口读写、X/Y/ZMODEM 状态机、MCP HTTP 服务 | 主线程（Qt 事件循环） | `QSocketNotifier` / `QSerialPort::readyRead` / `QTcpServer` 驱动，高吞吐下采用批量限流与 `QTimer::singleShot(0)` 让渡事件循环 |
| 本地文件系统 I/O、本地 VCS 命令行、Tree-sitter 函数大纲解析 | `QtConcurrent` 线程池 | 后台计算/执行完毕后通过 `QFutureWatcher` / `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 将结果派发回主线程 |
| Lua 自动化脚本 | 独立工作线程 `ScriptRunner`（`QThread`） | 所有 UI/终端调用经 `QMetaObject::invokeMethod(mainWindow_, ..., Qt::BlockingQueuedConnection)` 同步封送到主线程；`waitFor*` 在主线程订阅 `onNewLine` 并通过原子标志通知脚本线程 |
| X11 剪贴板读取（存在远端 X11 客户端时） | 短生命周期辅助子进程（`qshell --read-x11-clipboard`） | 防止主线程阻塞在系统剪贴板等待而卡死 X11 转发循环 |

---

## 5. 配置持久化、主题与国际化

### 5.1 配置与历史存储

- `ConfigManager`（单例）负责 `QStandardPaths::AppConfigLocation/config.json` 的读写，并通过信号（`sessionTreeUpdated`、`buttonGroupsChanged`、`quickButtonsChanged`、`globalSettingsChanged`、`interfaceThemeChanged`）驱动各视图刷新。
- SSH 密码与私钥口令经 `CryptoHelper`（基于机器特征派生 SHA-256 密钥做 XOR + Base64）加密后落盘；类 Unix 系统上配置文件权限收紧为 `0600`。
- `CommandHistory`（单例）独立持久化至 `command_history.json`，并与 `ConfigManager` 解耦。

### 5.2 主题引擎（`InterfaceTheme`）

- 支持 `system` / `light` / `dark` / `warm` 四套主题。
- 将颜色令牌填充进 `:/interface.qss` 模板并同步设置 `QApplication::palette`、各类控件局部调色板及自定义 `MenuCheckProxyStyle`。
- 所有工具栏与面板图标采用 Bootstrap SVG 源码 + 自定义 `ThemedSvgIconEngine`，按当前主题实时替换 `currentColor` 并在原生 DPR 下矢量渲染。

### 5.3 国际化（`LanguageManager`）

- 封装在静态库 `qshell_i18n` 中，同时管理 `qshell_<lang>.qm` 与 `qtbase_<lang>.qm`。
- 切换语言时安装新 `QTranslator` 触发全应用 `QEvent::LanguageChange`，各窗口和控件通过 `retranslateUi()` 原地刷新文本，不销毁终端对象。

---

## 6. 第三方依赖栈（`third_party/`）

全部第三方源码均在构建时作为静态库编译，最大程度降低跨平台部署复杂度：

| 库名 | 版本 / 来源 | 作用 |
| --- | --- | --- |
| `qtermwidget` | 定制版 | VT102/xterm 终端仿真控件、配色方案、搜索栏、关键字高亮与时间戳 |
| `libssh2` | 1.11.1 | SSH2 传输、认证、`known_hosts`、SFTP、Exec 与 X11 转发（Linux/macOS 用 OpenSSL，Windows 用 WinCNG） |
| `ptyqt` | 静态集成 | 跨平台伪终端（Unix PTY / Windows ConPTY） |
| `lua` + `sol2` | 5.4.8 / 3.3.0 | 嵌入式 Lua 脚本运行时与现代 C++17 绑定层 |
| `tree-sitter` | 内置 C/C++/Java/JS/Bash 语法 | 内置代码编辑器异步函数大纲解析 |
| `utf8proc` | 2.11.2 | Unicode 字符宽度计算与规范化（供 `qtermwidget` 使用） |
| `vcxsrv-runtime` | VcXsrv 21.1.10.0 + `7zr.exe` | Windows 端免安装便携 X11 Server 运行时 |
