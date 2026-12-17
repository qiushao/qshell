# 本地 MCP 终端控制协议

QShell 内置了本地 **Streamable HTTP MCP（Model Context Protocol）** 服务端，使 Codex CLI、Codex IDE 插件或其他兼容 MCP 的 AI Agent 能够在你的授权与监督下，安全地读取终端输出、发送指令、管理会话以及自动收发文件。

- 默认处于**关闭**状态，开启后仅监听本机回环地址：`http://127.0.0.1:<port>/mcp`。
- 遵循 **MCP `2025-06-18`** JSON-RPC 2.0 规范，支持 `initialize`、`notifications/initialized`、`ping`、`tools/list` 和 `tools/call`（不提供 SSE 流，对 `GET` 请求返回 HTTP `405`）。

---

## 1. 启用 MCP 服务

![MCP 本地服务设置](../../assets/settings-mcp.png)

1. 打开 **文件 → 设置 → MCP**。
2. 勾选 **启用本地 MCP 服务**。
3. 保留默认端口 `8765` 或修改为其他空闲本地端口。
4. 复制自动生成的 **MCP 令牌（Token）**，或点击 **重新生成** 轮换新令牌。
5. 点击 **确定**。

### Linux / macOS 自动环境变量配置

在 Linux 和 macOS 上勾选启用并点击确定后，QShell 会自动完成以下配置：

- 将 `QSHELL_MCP_TOKEN` 写入 `~/.config/qshell/mcp.env`（文件权限 `0600`）。
- 根据 `$SHELL` 自动识别当前 Shell（支持 Bash `~/.bashrc`、Zsh `~/.zshrc`、Fish `~/.config/fish/config.fish`、Ksh/Mksh `~/.kshrc`、Sh/Dash/Ash `~/.profile`），在对应启动文件中写入 `source "$HOME/.config/qshell/mcp.env"`（若已存在则不重复添加）。
- 重新打开一个终端即可加载环境变量；轮换令牌后仅更新 `mcp.env`，不会重复插入启动行。
- 取消勾选启用会立即释放监听端口，保留 `mcp.env` 与启动行以便下次重新启用。

---

## 2. 配置 Codex 接入

Codex CLI、Codex IDE 插件与 ChatGPT 桌面端共享本机配置（全局 `~/.codex/config.toml` 或可信项目 `.codex/config.toml`）。请确保 **QShell 已运行且已开启 MCP**，且启动 Codex 的进程能读取到 `QSHELL_MCP_TOKEN`。

### 2.1 通过 CLI 添加

**Linux / macOS**（在重启后的新终端中执行，或先执行 `source ~/.config/qshell/mcp.env`）：

```bash
codex mcp add qshell --url http://127.0.0.1:8765/mcp --bearer-token-env-var QSHELL_MCP_TOKEN
codex mcp get qshell
codex mcp list
```

**Windows PowerShell**：

```powershell
$env:QSHELL_MCP_TOKEN = '<从 QShell 设置中复制的令牌>'
codex mcp add qshell --url http://127.0.0.1:8765/mcp --bearer-token-env-var QSHELL_MCP_TOKEN
codex mcp get qshell
codex mcp list
```

> 若此前已注册同名 `qshell`，请先执行 `codex mcp remove qshell` 再重新添加。修改配置或轮换令牌后需要重启 Codex；在 Codex 终端界面输入 `/mcp` 可检查连接与工具列表。

### 2.2 手动编辑 `config.toml`

```toml
[mcp_servers.qshell]
url = "http://127.0.0.1:8765/mcp"
bearer_token_env_var = "QSHELL_MCP_TOKEN"
enabled = true
default_tools_approval_mode = "writes"
# 如果在等待工具中使用接近 300 秒的最大超时，建议同时调高客户端超时：
# tool_timeout_sec = 310
```

> `default_tools_approval_mode = "writes"` 允许只读工具（读取状态、屏幕内容等）自动执行，而在写入或改变终端状态前弹窗征求你的确认。

### 2.3 端到端连通性验证

重启 Codex 后，向它提问：

```text
调用 qshell_get_status 并返回结构化结果。
```

若返回包含 QShell 版本号且 `mcp.listening` 为 `true`，说明连接与鉴权均已打通。

---

## 3. 安全机制

QShell MCP 端点严格定位于**本机受控自动化**：

- **仅绑定回环地址**：仅监听 `127.0.0.1`，不对外网或局域网暴露。
- **强制 Bearer Token 鉴权**：每个请求都必须携带 `Authorization: Bearer <token>`，否则返回 `401 Unauthorized`。
- **Origin 校验**：携带 `Origin` 头的请求仅接受来自 `localhost`、`127.0.0.1` 或 `[::1]` 的来源。
- **文件权限与脱敏**：类 Unix 系统上 `config.json` 与 `mcp.env` 权限均为 `0600`；Shell 启动脚本中只写入 `source` 语句而不直接暴露明文令牌；`qshell_list_sessions` 返回结果剥离密码、私钥口令等敏感字段。
- **能力边界**：不暴露任意 Lua 代码执行接口；单次请求体限制在 `1 MiB` 以内。

---

## 4. 全部 17 个 MCP 工具一览

所有工具均同时返回 MCP `content` 文本与 `structuredContent` JSON。业务级失败（如无当前会话、等待超时）作为工具结果返回；协议级错误（如未知方法、非法 JSON）按 JSON-RPC 错误返回。

| 工具名 | 只读 | 参数说明 | 用途 |
| --- | --- | --- | --- |
| `qshell_get_status` | 是 | 无 | 返回 QShell 版本、标签数、当前标签名与 MCP 监听状态 |
| `qshell_list_sessions` | 是 | 无 | 列出全部已配置会话的 `id`、`name`、`protocol`（`local`/`ssh`/`serial`）与 `groupId`（不含凭据） |
| `qshell_open_session_by_id` | 否 | `sessionId` | 按会话 ID 打开并连接会话 |
| `qshell_open_session_by_name` | 否 | `sessionName` | 按会话名称打开并连接会话 |
| `qshell_switch_tab` | 否 | `index`（从 0 开始）或 `name` | 切换至指定索引或名称的标签页 |
| `qshell_next_tab` | 否 | 无 | 切换到下一个标签页 |
| `qshell_connect_current` | 否 | 无 | 若当前标签已断开，重新连接 |
| `qshell_disconnect_current` | 否 | 无 | 若当前标签已连接，断开连接 |
| `qshell_send_text` | 否 | `text`、`interpretEscapes`（默认 `true`） | 向当前终端发送文本（支持解析 `\r`、`\n`、`\t`） |
| `qshell_send_key` | 否 | `key` | 发送功能键或组合键，如 `Enter`、`Tab`、`Ctrl+C`、`Up`、`F1` |
| `qshell_get_screen_text` | 是 | 无 | 获取当前终端可见屏幕的全部文本 |
| `qshell_get_last_line` | 是 | 无 | 获取当前终端最后一行文本 |
| `qshell_clear_screen` | 否 | 无 | 清空当前终端屏幕 |
| `qshell_zmodem_upload` | 否 | `filePaths`（字符串数组） | 为下一次远端 `rz` 预设本地上传文件列表，跳过文件选择框 |
| `qshell_zmodem_download` | 否 | `directoryPath` | 为下一次远端 `sz` 预设已存在且可写的本地目录，跳过目录选择框 |
| `qshell_wait_for_string` | 是 | `text`、`timeoutMs` 或 `timeoutSeconds`（默认 30s，最大 300s） | 异步等待终端出现指定字符串（先立即检查当前屏幕，再监听后续输出） |
| `qshell_wait_for_regex` | 是 | `pattern`、`timeoutMs` 或 `timeoutSeconds`（默认 30s，最大 300s） | 异步等待终端输出匹配正则表达式，并返回命中子串 |

### ZMODEM 自动化调用示例

先调用预设工具，再通过 `qshell_send_text` 触发远端 `sz` 或 `rz`：

```json
{"name": "qshell_zmodem_download", "arguments": {"directoryPath": "/tmp/downloads"}}
{"name": "qshell_send_text", "arguments": {"text": "sz /var/log/app.log\\r"}}
```

```json
{"name": "qshell_zmodem_upload", "arguments": {"filePaths": ["/tmp/report.txt", "/tmp/result.bin"]}}
{"name": "qshell_send_text", "arguments": {"text": "rz\\r"}}
```

---

## 5. 手动协议联调与排错

### 使用 `curl` 验证协议握手与工具调用

```bash
# 1. 初始化握手
curl -sS http://127.0.0.1:8765/mcp \
  -H "Authorization: Bearer $QSHELL_MCP_TOKEN" \
  -H "Content-Type: application/json" \
  -H "Accept: application/json, text/event-stream" \
  -d '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"curl","version":"1"}}}'

# 2. 发送 initialized 通知（预期返回 HTTP 202）
curl -sS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:8765/mcp \
  -H "Authorization: Bearer $QSHELL_MCP_TOKEN" \
  -H "Content-Type: application/json" \
  -H "Accept: application/json, text/event-stream" \
  -H "MCP-Protocol-Version: 2025-06-18" \
  -d '{"jsonrpc":"2.0","method":"notifications/initialized"}'

# 3. 查询工具列表
curl -sS http://127.0.0.1:8765/mcp \
  -H "Authorization: Bearer $QSHELL_MCP_TOKEN" \
  -H "Content-Type: application/json" \
  -H "Accept: application/json, text/event-stream" \
  -H "MCP-Protocol-Version: 2025-06-18" \
  -d '{"jsonrpc":"2.0","id":2,"method":"tools/list"}'

# 4. 调用只读工具 qshell_get_status
curl -sS http://127.0.0.1:8765/mcp \
  -H "Authorization: Bearer $QSHELL_MCP_TOKEN" \
  -H "Content-Type: application/json" \
  -H "Accept: application/json, text/event-stream" \
  -H "MCP-Protocol-Version: 2025-06-18" \
  -d '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"qshell_get_status","arguments":{}}}'
```

### 常见故障排查

- **`401 Unauthorized`**：启动客户端的进程中未加载 `QSHELL_MCP_TOKEN`，或令牌在 QShell 中已重新生成但未重启客户端。
- **`Connection refused`**：QShell 未运行、未勾选启用 MCP，或端口不一致。
- **已配置但看不到工具**：重启 Codex 客户端重新触发 `initialize` 与 `tools/list`。
- **长等待在 60 秒附近超时**：在 `~/.codex/config.toml` 中增加 `tool_timeout_sec`。
