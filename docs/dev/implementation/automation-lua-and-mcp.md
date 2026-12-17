# Lua 脚本引擎与本地 MCP 服务实现方案

QShell 提供两条互补的自动化控制通道：面向批处理与嵌入式压测的**内置 Lua 5.4 脚本引擎**，以及面向 AI Agent 协同交互的**本地 Streamable HTTP MCP 服务端**。两者均复用 `MainWindow` 暴露的 `Q_INVOKABLE` 终端控制原语，保证能力一致且行为可控。

---

## 1. Lua 脚本引擎实现

核心源码：`src/scriptengine/LuaScriptEngine.{h,cpp}`, `ScriptRunner.{h,cpp}`, `Lua*Module.{h,cpp}`

### 1.1 运行线程与跨线程同步模型

```mermaid
sequenceDiagram
    participant UI as MainWindow (GUI 主线程)
    participant T as ScriptRunner (QThread)
    participant ENG as LuaScriptEngine / sol::state

    UI->>T: runScript(path, args) -> start()
    T->>ENG: executeScript(path, args)
    ENG->>ENG: 注入 arg[0..n] & 更新 package.path
    ENG->>UI: BlockingQueuedConnection 调用 MainWindow API
    UI-->>ENG: 返回执行结果 / 屏幕文本
    Note over T,ENG: 每执行 1000 条指令触发 interruptHook 检查 gShouldStop
    UI->>ENG: stopScript() -> gShouldStop = true
    ENG-->>T: 抛出中断异常，自动关闭日志与串口
    ENG-->>UI: emit scriptFinished / scriptError
```

关键工程设计：

- **独立脚本线程（`ScriptRunner`）**：Lua 脚本运行在专用 `QThread` 中，避免 `sleep`、`waitFor*`、HTTP 或串口阻塞冻结主界面。
- **跨线程 UI 封送**：`LuaAppModule`、`LuaSessionModule`、`LuaScreenModule`、`LuaZmodemModule` 中所有涉及 Qt 控件或终端的操作，均通过 `QMetaObject::invokeMethod(mainWindow_, ..., Qt::BlockingQueuedConnection)` 在 GUI 主线程执行，严格遵守 Qt 线程亲和性。
- **协作式安全中断**：
  - 通过 `lua_sethook(L, interruptHook, LUA_MASKCOUNT, 1000)` 周期检测全局原子标志 `gShouldStop`，一旦用户点击「停止脚本」即抛出 Lua 错误中止死循环。
  - 所有阻塞等待原语（`sleep`、`waitForString*`、`waitForRegexp`、`http.*`、`serial.*`）内部以最大 50 ms 步长轮询 `shouldStop()`，确保即时响应停止请求。
- **自动资源回收**：在 `executeScript()` / `executeCode()` 的正常返回与 `catch (const sol::error&)` 分支均强制调用 `appModule_.closeLog()` 和 `serialModule_.closeAll()`，并在脚本启动前 `timerModule_.reset()`，杜绝句柄泄漏。

### 1.2 7 大内置模块实现要点

| 模块 | 实现文件 | 关键机制 |
| --- | --- | --- |
| `qshell`（App） | `LuaAppModule.cpp` | `showMessage`/`input` 封送模态弹窗；`setLogFile`/`log` 带 `[yyyy-MM-dd hh:mm:ss:zzz] ` 毫秒时间戳即时刷盘；`exit` 置停标志并异步 `QCoreApplication::exit(code)` |
| `qshell.session` | `LuaSessionModule.cpp` | 直接桥接 `MainWindow` 的 `openSessionByName`、`switchToTab`、`nextTab`、`onConnectAction`/`onDisconnectAction` |
| `qshell.screen` | `LuaScreenModule.cpp` | `waitForStrings`/`waitForRegexp` 在主线程订阅 `QTermWidget::onNewLine` 并以 `qScopeGuard` 保证断连，脚本线程每 50 ms 检查原子命中标志并每 200 ms 补查 `getLastLine()` 以兼容无换行提示符；`sendBinary` 严格校验 0–255 连续整型数组 |
| `qshell.zmodem` | `LuaZmodemModule.cpp` | 封送至 `MainWindow::prepareZmodemUpload` / `prepareZmodemDownload` 预设一次性路径 |
| `qshell.timer` | `LuaTimerModule.cpp` | 基于 `std::chrono::steady_clock` 与互斥锁维护单次/周期定时器；`interruptibleSleep`、`waitFor*` 与 `http` 等待期间自动调用 `processTimers()` 驱动回调 |
| `qshell.http` | `LuaHttpModule.cpp` | 每次调用在脚本线程内创建局部 `QNetworkAccessManager` + `QEventLoop` + 超时/中断检查定时器，实现同步 API 体验且可中断、可泵定时器 |
| `qshell.serial` | `LuaSerialModule.cpp` | 将 `LuaSerialPort`（包装 `QSerialPort`）注册为 sol2 `usertype`，直接在脚本线程中以 50 ms 切片 `waitForReadyRead`/`waitForBytesWritten`，写失败或超时自动关闭端口避免残留待发队列 |

---

## 2. 本地 MCP 服务实现

核心源码：`src/mcp/McpHttpServer.{h,cpp}`, `src/mcp/McpToolRegistry.{h,cpp}`, `src/core/McpShellEnvironment.{h,cpp}`

### 2.1 HTTP/1.1 与安全校验（`McpHttpServer`）

- 基于 `QTcpServer`，硬编码绑定 `QHostAddress::LocalHost`（`127.0.0.1`），随 `ConfigManager::globalSettingsChanged` 动态启停或重启端口。
- 逐连接解析 HTTP/1.1 请求头与 `Content-Length` 请求体（硬限制 `1 MiB`），拒绝 `GET`（返回 `405 Method Not Allowed`，不暴露 SSE）。
- 安全校验顺序：
  1. 路径必须为 `/mcp`。
  2. 若存在 `Origin` 头，主机名必须属于 `localhost`、`127.0.0.1` 或 `::1`。
  3. 必须携带匹配的 `Authorization: Bearer <token>`（令牌为 64 位随机十六进制串）。
- 完整实现 MCP `2025-06-18` JSON-RPC 2.0 分发：`initialize`、`ping`、`tools/list`、`tools/call`，通知类请求返回 HTTP `202 Accepted`。

### 2.2 工具调度与无阻塞异步等待（`McpToolRegistry`）

- 共注册 17 个工具，均声明结构化 JSON Schema 输入与只读标注（`readOnlyHint`），返回同时包含文本 `content` 与结构化 `structuredContent`。
- **与 Lua 的关键差异 —— 全异步事件驱动等待**：
  - `McpHttpServer` 运行在 Qt 主线程事件循环中，因此 `qshell_wait_for_string` 与 `qshell_wait_for_regex` **绝不能阻塞主线程**！
  - 实现方式：先即时检查当前终端可见屏幕，若已命中则立刻回包；否则挂起当前 HTTP 响应回调，同时连接 `QTermWidget::onNewLine` 与一个单次 `QTimer`（默认 30s，上限 300s），监听到匹配行、超时或终端销毁时异步写回 JSON-RPC 响应并释放监听。

### 2.3 Unix Shell 环境自动同步（`McpShellEnvironment`）

- 在 Linux / macOS 启用 MCP 点击确定时，原子写入 `~/.config/qshell/mcp.env`（权限设为 `0600`，内容为 `export QSHELL_MCP_TOKEN='...'` 或 Fish 的 `set -gx`）。
- 根据 `$SHELL` 定位用户启动脚本（`.bashrc`、`.zshrc`、`config.fish`、`.kshrc`、`.profile`），幂等追加一行 `source` 指令，保证令牌本身不写入普通可读的 rc 文件，且多次轮换令牌不会重复追加。
