# Lua 自动化脚本参考手册

QShell 内置 **Lua 5.4** 脚本引擎（基于 `sol2` 绑定），提供 7 大模块，将终端交互、多会话协同、ZMODEM 传输、定时器、HTTP 通信以及独立多串口控制统一到简洁的脚本能力中。所有内置 API 均挂载在全局命名空间 `qshell` 下。

> Lua 基础语法可参考 [Lua 5.4 官方手册](https://www.lua.org/manual/5.4/)。

---

## 1. 运行方式、启动参数与模块加载

### 1.1 从界面运行与停止

- **运行脚本**：点击顶部菜单 **脚本 → 运行 Lua 脚本…** 选择 `.lua` 文件；执行过的脚本会自动记录在 **脚本 → 最近脚本**（最多保留 10 条）。
- **随时停止**：点击 **脚本 → 停止脚本**，引擎会在 Lua 钩子或可中断等待点（`sleep`、`waitFor*`、`http`、`serial` 读写）安全中止脚本执行。
- **自动资源清理**：无论脚本正常结束、抛出错误还是被手动停止，QShell 都会自动关闭 `qshell.setLogFile` 打开的日志文件以及 `qshell.serial.open` 打开的全部串口，并重置活动定时器。

> **Windows 路径提示**：Windows 下暂不支持包含中文或其他非 ASCII 字符的脚本路径，请将脚本放在纯英文路径下执行。

### 1.2 命令行无人值守启动与传参（`--script`）

**使用场景**：在 CI 流水线、夜间压测任务或外部调度脚本中自动拉起 QShell 执行指定任务，并通过命令行向脚本传入目标会话名、压测次数、日志路径等参数。

```bash
qshell --script scripts/lua/startup_args_test.lua -- dev_session "echo hello" 3
```

参数会按标准 Lua 约定注入全局表 `arg`：

- `arg[0]`：脚本文件路径
- `arg[1..n]`：`--` 之后依次传入的位置参数

**案例：接收外部参数并批量执行命令后退出**

```lua
-- 运行：qshell --script run_cmd.lua -- build-ubuntu-01 "uptime" 3
local sessionName = assert(arg[1], "缺少参数 1：会话名称")
local cmd = assert(arg[2], "缺少参数 2：待执行命令")
local repeatCount = tonumber(arg[3] or "1")

assert(qshell.session.open(sessionName), "无法打开会话: " .. sessionName)
qshell.sleep(1)

for i = 1, repeatCount do
    qshell.screen.sendText(cmd .. "\r")
    qshell.sleep(1)
end

qshell.exit(0)
```

### 1.3 标准库与模块化（`require`）

引擎默认开启 Lua 标准库：`base`、`string`、`table`、`math`、`os`、`io`、`package`，并自动将以下两个路径加入 `package.path`：

1. 当前执行脚本所在目录（`<scriptDir>/?.lua` 与 `<scriptDir>/?/init.lua`）
2. 应用程序目录下的 `scripts` 目录（`<appDir>/scripts/?.lua` 与 `<appDir>/scripts/?/init.lua`）

**使用场景**：把重复用到的设备指令（如遥控器按键表、开发板登录/关打印封装）抽成 `common/ir.lua`、`common/tv.lua`，在多个测试脚本中复用。如果希望每次运行重新加载修改后的模块，可先清空 `package.loaded`：

```lua
package.loaded["common/tv"] = nil
local tv = require("common/tv")
```

---

## 2. 应用与通用模块（`qshell`）

### `qshell.showMessage(msg)`

弹出模态信息对话框，等待用户点击确定后继续执行。

- **参数**：`msg` (`string`) — 提示内容。
- **使用场景**：交互式脚本在关键节点提醒人工介入（例如“请拔插电源后点击确定”），或在脚本完成/异常时给出醒目通知。

```lua
qshell.showMessage("请确认开发板已接上 U 盘，点击确定后开始抓取日志。")
```

---

### `qshell.input(prompt, [defaultValue], [title])`

弹出文本输入对话框，返回用户输入的字符串；用户点击取消时返回空字符串 `""`。

- **参数**：
  - `prompt` (`string`)：提示文字
  - `defaultValue` (`string`，可选)：输入框默认值
  - `title` (`string`，可选)：对话框标题，默认为 `"Script Input"`
- **返回值**：`string`
- **使用场景**：避免在脚本中硬编码临时 IP、版本号、压测轮数或单次口令，在运行时向操作者询问。

```lua
local loopsStr = qshell.input("请输入本次压测循环次数：", "20", "压测参数")
local loops = tonumber(loopsStr)
if not loops or loops < 1 then
    qshell.showMessage("已取消或输入无效。")
    return
end
qshell.log("计划执行轮数: " .. loops)
```

---

### `qshell.setLogFile(path, [append])`

设置脚本日志文件；设置后，后续 `qshell.log(msg)` 会同时输出到调试控制台和该 UTF-8 文件。

- **参数**：
  - `path` (`string`)：文件路径（相对路径基于进程当前工作目录；父目录须已存在）；传入空字符串 `""` 关闭当前日志文件。
  - `append` (`boolean`，可选)：默认 `true`（追加写入）；传入 `false` 会清空原文件重新记录。
- **注意**：打开失败会抛出 Lua 错误（可用 `pcall` 捕获）；仅记录 `qshell.log`，不包含 Lua `print` 输出；脚本结束自动关闭文件。
- **使用场景**：长时间夜间烤机、自动化巡检时落盘带毫秒时间戳的执行轨迹，便于次日复盘失败轮次。

```lua
qshell.setLogFile("reboot_test.log", false) -- 每次运行从头记录
qshell.log("开始执行压测")
-- ...
qshell.setLogFile("") -- 显式关闭文件
```

---

### `qshell.log(msg)`

输出日志到调试控制台；若已调用 `qshell.setLogFile`，会自动附加 `[yyyy-MM-dd hh:mm:ss:zzz] ` 时间戳前缀并逐行刷新写入文件。

- **参数**：`msg` (`string`)
- **使用场景**：记录每轮测试的开始/结束、捕获到的设备 IP、报错上下文等关键状态。

```lua
qshell.log(string.format("第 %d 轮测试通过，设备 IP = %s", 3, "192.168.1.58"))
```

---

### `qshell.sleep(seconds)`

暂停脚本执行指定秒数（支持小数，如 `0.2` 表示 200 毫秒）。等待期间可随时响应“停止脚本”，并且**会自动驱动到期的 `qshell.timer` 定时器回调**。

- **参数**：`seconds` (`number`)
- **使用场景**：命令发送后的节流等待、设备重启缓冲期等待，或作为主循环休眠防止占满 CPU。

```lua
qshell.screen.sendText("sync\r")
qshell.sleep(0.5)
qshell.screen.sendText("reboot\r")
```

---

### `qshell.getVersionStr()`

返回当前运行的 QShell 版本号字符串。

- **返回值**：`string`
- **使用场景**：在测试报告头部写入环境信息，或针对特定版本做兼容日志标记。

```lua
qshell.log("运行环境 QShell 版本: " .. qshell.getVersionStr())
```

---

### `qshell.exit([code])`

停止当前脚本并以指定退出码退出整个 QShell 进程。

- **参数**：`code` (`number`，可选，默认 `0`) — 进程退出码（`0` 表示成功，非 `0` 表示失败）。
- **使用场景**：配合命令行 `qshell --script ...` 用于 CI/CD 或无人值守批处理，任务通过返回 `0`，断言失败返回非 `0` 供外层脚本判断成败。

```lua
if not qshell.screen.waitForString("ALL TESTS PASSED", 60) then
    qshell.log("回归测试超时失败")
    qshell.exit(1)
end
qshell.log("回归测试全部通过")
qshell.exit(0)
```

---

## 3. 屏幕交互模块（`qshell.screen`）

### `qshell.screen.sendText(text)`

向当前激活终端发送文本，支持解析 `\r`、`\n`、`\t`，**不会**自动追加回车（需手动在末尾加 `\r`）。

- **参数**：`text` (`string`)
- **使用场景**：向 SSH、串口或本地 Shell 下发命令行指令或交互应答。

```lua
qshell.screen.sendText("cd /var/log && ls -lh\r")
```

---

### `qshell.screen.sendBinary(data)`

面向串口十六进制（`bin`）模式，向当前终端发送单个字节或字节数组，不附加换行，并将发送字节以十六进制回显到终端。

- **参数**：`data` — `0–255` 整数，或从索引 1 开始连续排列的 `0–255` 整数数组。
- **返回值**：`boolean` — 已向当前已连接后端提交时为 `true`；参数非法（越界/小数/索引不连续）、无当前会话、未连接或正在进行文件传输时返回 `false`（空数组在可发送时返回 `true` 且不发送数据）。
- **使用场景**：在已打开的串口 `bin` 模式会话中发送十六进制协议帧（如 Modbus、私有 MCU 帧、红外编码），并同步在终端窗口观察十六进制收发记录。

```lua
-- 发送单字节帧头，再发送完整 4 字节协议帧
assert(qshell.screen.sendBinary(0xAA))
assert(qshell.screen.sendBinary({ 0x55, 0x01, 0x00, 0xFF }))
```

---

### `qshell.screen.sendKey(keyName)`

向当前终端发送功能键、方向键或组合键。

- **参数**：`keyName` (`string`)
  - 功能键：`Enter` / `Return`、`Tab`、`Escape` / `Esc`、`Backspace`、`Delete` / `Del`、`Insert`
  - 方向与导航：`Up`、`Down`、`Left`、`Right`、`Home`、`End`、`PageUp`、`PageDown`
  - F 键：`F1`–`F12`
  - 组合键：`Ctrl+C`、`Ctrl+D`、`Ctrl+Z`、`Alt+...`、`Shift+...`（用 `+` 连接）
- **使用场景**：终止正在持续刷屏的 `ping`/`tail -f`/`dmesg -w` 命令、在 TUI 菜单中移动光标选择选项、向 Bootloader 发送按键中断启动。

```lua
qshell.screen.sendText("dmesg -w\r")
qshell.sleep(5)
qshell.screen.sendKey("Ctrl+C") -- 停止内核日志监听
```

---

### `qshell.screen.getScreenText()`

获取当前终端可视屏幕的全部文本内容。

- **返回值**：`string`
- **使用场景**：执行 `ifconfig`、`ip addr`、`df -h`、`uname -a` 等查询命令后，用 Lua 模式匹配（`string.match`）从屏幕文本中提取 IP 地址、磁盘使用率、固件版本等结构化数据。

```lua
qshell.screen.sendText("ifconfig eth0\r")
qshell.sleep(1)
local text = qshell.screen.getScreenText()
local ip = text:match("inet%s+addr:([%d%.]+)") or text:match("inet%s+([%d%.]+)")
if ip then
    qshell.log("解析到网卡 IP: " .. ip)
else
    qshell.log("未获取到 IPv4 地址")
end
```

---

### `qshell.screen.getLastLine()`

获取当前终端屏幕的最后一行文本。

- **返回值**：`string`
- **使用场景**：快速检查当前是否停留在某个特定提示符（如 `root@board:~#`、`uboot>`），或在长耗时任务中轮询最后一行进度条文本。

```lua
local last = qshell.screen.getLastLine()
qshell.log("当前终端末行: " .. last)
if last:find("uboot>", 1, true) then
    qshell.screen.sendText("boot\r")
end
```

---

### `qshell.screen.containString(str)`

判断当前终端屏幕是否包含指定子串（区分大小写）。

- **参数**：`str` (`string`)
- **返回值**：`boolean`
- **使用场景**：执行命令后做非阻塞的快速状态判定，例如检查当前屏幕是否已出现登录提示、错误关键字或特定服务状态。

```lua
qshell.screen.sendText("systemctl is-active nginx\r")
qshell.sleep(0.5)
if qshell.screen.containString("active") then
    qshell.log("Nginx 服务运行正常")
end
```

---

### `qshell.screen.clear()`

清除当前终端屏幕。

- **使用场景**：在执行关键查询命令（如 `ifconfig` 或自检脚本）前先清屏，避免 `getScreenText()` 或 `containString()` 误匹配到历史残留输出。

```lua
qshell.screen.clear()
qshell.screen.sendText("cat /etc/os-release\r")
qshell.sleep(0.5)
qshell.log(qshell.screen.getScreenText())
```

---

### `qshell.screen.waitForString(str, timeoutSeconds)`

在指定超时秒数内，持续监听新输出行并定期检查屏幕末行（支持无换行提示符），一旦出现目标子串（区分大小写）即返回 `true`，超时返回 `false`。等待期间支持响应停止脚本并驱动定时器。

- **参数**：`str` (`string`)，`timeoutSeconds` (`number`)
- **返回值**：`boolean`
- **使用场景**：等待耗时命令完成、等待设备重启进入登录提示或 Shell 提示符、等待自定义结束标记。

> **防回显误匹配技巧**：若通过 `echo DONE` 输出结束标记，终端回显命令行本身就会包含 `DONE`！把命令写成 `echo QSHELL_"DONE"`，可让回显文本与实际执行输出区分开，精准等到命令真正执行完毕。

```lua
-- 利用引号拆分标记，避免匹配到命令回显本身
qshell.screen.sendText("make -j8 && echo BUILD_\"OK\"\r")
if qshell.screen.waitForString("BUILD_OK", 300) then
    qshell.log("编译成功！")
else
    qshell.showMessage("编译超时或失败，请检查终端输出。")
end
```

---

### `qshell.screen.waitForStrings(strings, timeoutSeconds)`

同时等待一组候选字符串，命中其中**任意一个**即刻返回 `true`，全部超时返回 `false`（区分大小写子串匹配，非正则）。数组非连续或含非字符串会抛出错误；空数组或非正超时立即返回 `false`。

- **参数**：`strings` (`table` — 索引从 1 开始的字符串数组)，`timeoutSeconds` (`number`)
- **返回值**：`boolean`
- **使用场景**：同一脚本适配多种机型/权限提示符（例如普通用户 `$` 与 root `#`、不同 Android 版本 `console:/` 与 `shell@`），或同时监听“成功”与“错误”关键字以提前结束等待。

```lua
qshell.screen.sendText("reboot\r")
qshell.sleep(5)
if qshell.screen.waitForStrings({ "console:/ $", "console:/ #", "shell@" }, 45) then
    qshell.log("开发板已成功启动到 Shell")
else
    qshell.log("等待开机超时")
end
```

---

### `qshell.screen.waitForRegexp(pattern, timeoutSeconds)` 与 `qshell.screen.getLastMatch()`

使用正则表达式持续匹配终端新输出行及末行，命中返回 `true` 并把完整匹配子串缓存，随后可通过 `qshell.screen.getLastMatch()` 读取。

- **参数**：`pattern` (`string`，Qt/PCRE 正则语法，注意 Lua 字符串中反斜杠需双写 `\\`)，`timeoutSeconds` (`number`)
- **返回值**：`waitForRegexp` 返回 `boolean`；`getLastMatch` 返回 `string`
- **使用场景**：匹配格式不固定的动态输出，例如带动态版本号的启动 banner、动态分配的 IPv4 地址、错误码 `ERR-[0-9]{4}` 或多种 Shell 提示符。

```lua
qshell.screen.sendText("ip -4 addr show eth0\r")
if qshell.screen.waitForRegexp("inet\\s+[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+", 10) then
    local matched = qshell.screen.getLastMatch()
    qshell.log("正则捕获到 IP 字段: " .. matched)
else
    qshell.log("未匹配到 IPv4 地址")
end
```

---

## 4. 会话与标签页模块（`qshell.session`）

### `qshell.session.open(sessionName)`

按名称打开已在左侧会话树中配置好的会话并自动连接。

- **参数**：`sessionName` (`string`)
- **返回值**：`boolean` — 会话存在且打开成功返回 `true`。
- **使用场景**：脚本启动时自动打开测试所需的全部环境（如 1 个串口会话 + 1 个 SSH 服务器会话 + 1 个本地 Shell），免去人工提前逐个双击连接。

```lua
assert(qshell.session.open("ttyUSB0 (开发板)"), "请先配置名为 ttyUSB0 (开发板) 的会话")
assert(qshell.session.open("Local Bash"), "请先配置名为 Local Bash 的会话")
```

---

### `qshell.session.tabName()`

返回当前激活标签页的会话名称（无打开会话时返回 `""`）。

- **返回值**：`string`
- **使用场景**：在通用辅助脚本或巡检日志中记录当前操作的是哪台主机，或在执行高危命令前校验当前标签页名称防止误操作。

```lua
local cur = qshell.session.tabName()
if cur:find("prod", 1, true) then
    qshell.showMessage("当前处于生产环境标签 (" .. cur .. ")，脚本已中止以防误操作！")
    return
end
```

---

### `qshell.session.switchToTab(tabName)`

根据标签页名称切换到指定已打开的标签页。

- **参数**：`tabName` (`string`)
- **返回值**：`boolean` — 找到并切换成功返回 `true`。
- **使用场景**：多机/多会话协同编排 —— 例如先在串口会话里查板卡 IP、再切到本地 Shell 执行 `adb connect` 拉取日志、再切回串口执行下一轮重启。

```lua
assert(qshell.session.switchToTab("Local Bash"), "未找到 Local Bash 标签")
qshell.screen.sendText("adb devices\r")
```

---

### `qshell.session.nextTab()`

循环切换到下一个标签页。

- **使用场景**：在已经手动打开的 N 个服务器标签页中逐一轮询执行相同命令（如统一查看磁盘空间或刷新环境）。

```lua
local firstTab = qshell.session.tabName()
if firstTab == "" then return end

repeat
    qshell.log("正在巡检标签: " .. qshell.session.tabName())
    qshell.screen.sendText("df -h /\r")
    qshell.sleep(0.5)
    qshell.session.nextTab()
    qshell.sleep(0.2)
until qshell.session.tabName() == firstTab
```

---

### `qshell.session.connect()` 与 `qshell.session.disconnect()`

连接或断开当前激活会话。

- **使用场景**：
  1. 串口热插拔或升级固件期间，先调用 `disconnect()` 释放串口设备给外部烧录工具（或给 `qshell.serial.open` 独占使用），烧录结束后再调用 `connect()` 重新连回控制台。
  2. 长时间压测中检测到连接异常后主动断开重连。

```lua
-- 临时释放当前串口以便独立串口模块独占发烧录命令
qshell.session.disconnect()
qshell.sleep(1)

local port = qshell.serial.open("/dev/ttyUSB0", { baudRate = 115200 })
port:writeBinary({ 0x7F, 0x00, 0xFF })
port:close()

-- 重新恢复终端会话
qshell.session.connect()
```

---

## 5. ZMODEM 自动化模块（`qshell.zmodem`）

> 调用规则：**必须先调用 `upload` / `download` 预设本地路径，再通过 `qshell.screen.sendText` 触发远端 `rz` / `sz`**。每次预设只消费一次，握手出现后自动静默传输，不弹文件选择窗。

### `qshell.zmodem.upload(filePaths)`

为下一次远端 `rz` 预设单个本地文件路径或路径数组。

- **参数**：`filePaths` (`string` 或 1 起始字符串数组) — 文件须可读。
- **返回值**：`boolean` — 当前会话已连接、全部文件可读且预设成功返回 `true`。
- **使用场景**：自动化部署补丁包、向无网络的串口嵌入式板卡批量推送测试二进制与配置文件。

```lua
local files = { "/tmp/test_runner", "/tmp/test_case.json" }
assert(qshell.zmodem.upload(files), "ZMODEM 上传预设失败，请检查文件是否存在且会话已连接")
qshell.screen.sendText("cd /tmp && rz -y\r")
-- 等待远端提示符恢复，确认传输结束
assert(qshell.screen.waitForRegexp("[\\$#]\\s*$", 120), "上传等待超时")
qshell.log("测试包已上传至目标设备 /tmp")
```

---

### `qshell.zmodem.download(directoryPath)`

为下一次远端 `sz` 预设本地接收目录（目录必须已存在且可写；同名文件按编号保存不覆盖）。

- **参数**：`directoryPath` (`string`)
- **返回值**：`boolean`
- **使用场景**：压测或故障复现后，通过串口或跳板机 SSH 自动把设备里的 `/var/log/app.log`、崩溃 core dump 或诊断压缩包拉回本机归档目录。

```lua
assert(qshell.zmodem.download("/tmp/qshell-logs"), "本地接收目录不存在或不可写")
qshell.screen.sendText("sz /var/log/app.log\r")
assert(qshell.screen.waitForRegexp("[\\$#]\\s*$", 120), "下载等待超时")
qshell.log("日志已自动下载至 /tmp/qshell-logs")
```

---

## 6. 定时器模块（`qshell.timer`）

定时器在脚本线程中协作式调度：当你调用 `qshell.sleep`、`qshell.timer.sleep`、`qshell.screen.waitFor*` 或 `qshell.http.*` 时，引擎会自动检查并执行到期回调；在纯计算自定义循环中可手动调用 `qshell.timer.process()`。

### `qshell.timer.setTimeout(callback, delayMs)`

创建单次定时器，在 `delayMs` 毫秒后执行一次 `callback`，返回定时器 ID。

- **使用场景**：在等待复杂流程的同时设置看门狗或延迟提醒（例如 10 秒后自动发送一次回车唤醒串口控制台）。

```lua
local wakeId = qshell.timer.setTimeout(function()
    qshell.log("10 秒未见响应，尝试发送回车唤醒终端")
    qshell.screen.sendText("\r")
end, 10000)
```

---

### `qshell.timer.setInterval(callback, intervalMs)`

创建周期重复定时器，每 `intervalMs` 毫秒触发一次，返回定时器 ID。

- **使用场景**：长时间压测期间定期向终端发送保活心跳（防止 SSH 超时断开），或每隔 30 秒记录一次压测进度日志。

```lua
local tick = 0
local keepAliveId = qshell.timer.setInterval(function()
    tick = tick + 1
    qshell.log("压测保活心跳 #" .. tick)
end, 30000)
```

---

### `qshell.timer.clear(timerId)` 与 `qshell.timer.clearAll()`

- `clear(timerId)`：取消指定 ID 的定时器，找到并取消返回 `true`，否则返回 `false`。
- `clearAll()`：立即清除所有活动定时器。
- **使用场景**：目标条件提前满足后取消看门狗定时器，或在测试阶段切换时统一清理后台定时任务。

```lua
local watchdog = qshell.timer.setTimeout(function()
    qshell.log("警告：阶段 1 耗时超过预期！")
end, 15000)

if qshell.screen.waitForString("STAGE1_DONE", 20) then
    qshell.timer.clear(watchdog) -- 阶段已按时完成，取消超时提醒
end
```

---

### `qshell.timer.process()`、`qshell.timer.count()` 与 `qshell.timer.sleep(milliseconds)`

- `process()`：手动派发所有已到期的定时器回调（在未调用 `sleep` 的高频自定义循环中使用）。
- `count()`：返回当前活动定时器数量。
- `sleep(milliseconds)`：以**毫秒**为单位的可中断休眠，期间持续处理定时器回调（与 `qshell.sleep(seconds)` 行为一致，单位为毫秒）。
- **使用场景**：精确毫秒级节拍控制，或等待全部异步定时任务结束后再退出脚本。

```lua
local left = 3
local id
id = qshell.timer.setInterval(function()
    qshell.log("倒计时: " .. left)
    left = left - 1
    if left == 0 then
        qshell.timer.clear(id)
    end
end, 500)

while qshell.timer.count() > 0 do
    qshell.timer.sleep(100) -- 每 100ms 检查一次并触发到期回调
end
qshell.log("全部定时任务已执行完毕")
```

---

## 7. HTTP 请求模块（`qshell.http`）

提供同步风格的 HTTP/HTTPS 请求能力，等待期间支持响应“停止脚本”并驱动定时器。所有接口统一返回响应表：

```lua
{
    status  = 200,      -- HTTP 状态码；网络错误、超时或中断时为 -1
    body    = "...",    -- 响应体原始字符串
    headers = { ... },  -- 响应头键值对表
    error   = ""        -- 成功为空字符串 ""；失败时为错误描述
}
```

可选 `options` 表支持字段：

| 字段 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `timeout` | number | `30000` | 请求超时时间（毫秒） |
| `contentType` | string | `"application/json"` | `Content-Type` 请求头（`postForm` 强制为表单类型） |
| `headers` | table | `{}` | 自定义请求头键值对，如 `{ ["Authorization"] = "Bearer xxx" }` |

### `qshell.http.get(url, [options])`

发送 HTTP GET 请求。

- **使用场景**：测试前从内网配置中心/版本服务器拉取最新构建号、固件下载链接或测试配置；也可在设备上部署服务后做 HTTP 健康检查。

```lua
local resp = qshell.http.get("http://192.168.10.21:8080/health", {
    timeout = 5000,
    headers = { ["Accept"] = "application/json" }
})
if resp.status == 200 then
    qshell.log("服务健康检查通过: " .. resp.body)
else
    qshell.log("健康检查失败, status=" .. resp.status .. ", err=" .. resp.error)
end
```

---

### `qshell.http.post(url, body, [options])`

发送 HTTP POST 请求（默认 `Content-Type: application/json`）。

- **使用场景**：在压测异常、固件回归完成或设备宕机时，向企微/钉钉/飞书 Webhook 或内部测试管理平台推送结构化 JSON 通知。

```lua
local webhook = "https://open.example.com/robot/send?token=demo"
local payload = '{"msgtype":"text","text":{"content":"[QShell] 第 18 轮重启压测失败：未等到 console 提示符"}}'
local resp = qshell.http.post(webhook, payload, {
    timeout = 10000,
    headers = { ["X-Source"] = "qshell-lua" }
})
if resp.status ~= 200 then
    qshell.log("告警推送失败: " .. resp.error)
end
```

---

### `qshell.http.postForm(url, formData, [options])`

将 Lua 键值对表自动 URL 编码并以 `application/x-www-form-urlencoded` 格式发送 POST 请求。

- **使用场景**：对接传统表单接口（如内网测试平台登录、老式路由器/设备 Web 管理表单提交或工单上报）。

```lua
local resp = qshell.http.postForm("http://192.168.10.21/api/report", {
    device = "board-A01",
    case_name = "reboot_stress",
    result = "PASS",
    rounds = "50"
}, { timeout = 8000 })
qshell.log("表单上报状态码: " .. tostring(resp.status))
```

---

## 8. 独立串口模块（`qshell.serial`）

直接按系统串口路径打开并操控一个或多个硬件串口，**完全独立于主界面终端标签页**。若该串口已被主界面会话或其他软件占用，需先断开释放。脚本结束、出错或被停止时所有已打开串口会自动关闭。

### `qshell.serial.open(path, [options])`

打开串口并返回串口句柄对象 `port`（使用冒号 `:` 调用实例方法）；失败时抛出 Lua 错误，建议配合 `pcall` 捕获。

| 选项 | 默认值 | 可选值 |
| --- | --- | --- |
| `baudRate` | `115200` | 设备支持的正整数波特率 |
| `dataBits` | `8` | `5`、`6`、`7`、`8` |
| `parity` | `"none"` | `"none"`、`"even"`、`"odd"`、`"space"`、`"mark"` |
| `stopBits` | `1` | `1`、`1.5`、`2`（视平台/硬件驱动支持） |
| `flowControl` | `"none"` | `"none"`、`"hardware"`、`"software"` |

- **使用场景**：在终端主窗口持续盯住开发板调试串口的同时，由脚本在后台另开第二路串口控制程控电源、继电器板、红外发射器或外设传感器。

```lua
local ok, port = pcall(qshell.serial.open, "/dev/ttyUSB2", {
    baudRate = 9600,
    dataBits = 8,
    parity = "none",
    stopBits = 1
})
if not ok then
    qshell.log("打开串口失败: " .. tostring(port))
    return
end
```

---

### `port:writeText(text, [timeoutMs])` 与 `port:readText([maxBytes], [timeoutMs])`

- `writeText(text, [timeoutMs=1000]) -> int`：原样发送 Lua 字符串（不追加换行、保留 `\0`），返回写入字节数；超时/出错会关闭端口并抛错。
- `readText([maxBytes=4096], [timeoutMs=1000]) -> string`：等待首批数据最多 `timeoutMs` 毫秒（`0` 表示立即非阻塞读取），有数据即返回，超时无数据返回 `""`。
- **使用场景**：后台直接与第二台 Linux/AT 模组串口进行文本命令收发（例如读取 4G 模组 `AT+CSQ` 信号强度，或查询副板状态）。

```lua
local modem = qshell.serial.open("/dev/ttyUSB3", { baudRate = 115200 })
modem:writeText("AT+CSQ\r\n")
local reply = modem:readText(1024, 1000)
qshell.log("AT 响应: " .. reply)
modem:close()
```

---

### `port:writeBinary(data, [timeoutMs])` 与 `port:readBinary([maxBytes], [timeoutMs])`

- `writeBinary(data, [timeoutMs=1000]) -> int`：支持发送单个 `0–255` 整数、连续整数数组 `{ 0x41, 0x00, 0xFF }` 或 Lua 二进制字符串 `string.char(...)`。注意 `"C0"` 发送的是两个 ASCII 字符，发单字节需写 `0xC0`。
- `readBinary([maxBytes=4096], [timeoutMs=1000]) -> table`：返回 `0–255` 的 1 起始整数数组；超时无数据返回空表 `{}`。与 `readText` 共享底层接收缓冲区。
- **使用场景**：驱动串口红外遥控器、Modbus RTU 设备、程控继电器开关电源等二进制帧通信。

```lua
local ir = qshell.serial.open("/dev/ttyUSB0", { baudRate = 9600 })
ir:writeBinary(0xC0) -- 发送单字节红外电源按键码

local rx = ir:readBinary(64, 300)
if #rx > 0 then
    local hex = {}
    for i, b in ipairs(rx) do
        hex[i] = string.format("%02X", b)
    end
    qshell.log("收到十六进制应答: " .. table.concat(hex, " "))
end
ir:close()
```

---

### `port:isOpen()` 与 `port:close()`

- `isOpen()`：判断端口当前是否仍处于打开状态。
- `close()`：主动释放串口，可安全重复调用。
- **使用场景**：在复杂异常分支或 `finally` 清理函数中安全释放串口，避免残留占用。

```lua
if port:isOpen() then
    port:close()
end
```

---

## 9. 端到端综合实战案例

### 实战 1：开发板循环重启压测 + 自动提取 IP + ADB 拉取日志

**场景**：同时编排一个串口会话（控制开发板重启与抓日志）和一个本地 Shell 会话（通过 `adb` 连接并把日志拉回 PC）。

```lua
qshell.setLogFile("reboot_stress.log", false)
qshell.log("QShell 版本: " .. qshell.getVersionStr())

assert(qshell.session.open("ttyUSB0 (开发板)"), "打开串口会话失败")
qshell.sleep(1)
qshell.screen.sendText("su\r")
qshell.screen.sendText("setprop persist.auto.logd.enable 1\r")

assert(qshell.session.open("Local Bash"), "打开本地 Shell 失败")
qshell.sleep(1)
qshell.screen.sendText("mkdir -p ~/reboot_log && cd ~/reboot_log\r")

for i = 1, 10 do
    qshell.log("===== 开始第 " .. i .. " 轮重启 =====")
    assert(qshell.session.switchToTab("ttyUSB0 (开发板)"))
    qshell.screen.sendText("reboot\r")
    qshell.sleep(3)

    if not qshell.screen.waitForStrings({ "console:/ $", "console:/ #" }, 40) then
        qshell.log("第 " .. i .. " 轮开机超时！")
        qshell.showMessage("第 " .. i .. " 轮开机超时，测试中止。")
        return
    end

    qshell.screen.sendText("su\r")
    qshell.sleep(0.5)
    qshell.screen.sendText("echo 0 > /proc/sys/kernel/printk\r")
    qshell.screen.sendText("start adbd\r")
    qshell.screen.sendText("logcat > /data/reboot" .. i .. ".log &\r")
    qshell.screen.sendText("dmesg -w > /data/dmesg" .. i .. ".log &\r")
    qshell.sleep(20)

    qshell.screen.sendText("pkill logcat; pkill dmesg\r")
    qshell.sleep(1)
    qshell.screen.clear()
    qshell.screen.sendText("ifconfig eth0\r")
    qshell.sleep(1)

    local screen = qshell.screen.getScreenText()
    local ip = screen:match("inet%s+addr:([%d%.]+)") or screen:match("inet%s+([%d%.]+)")
    assert(ip, "第 " .. i .. " 轮未能解析到设备 IP")
    qshell.log("设备 IP: " .. ip)

    assert(qshell.session.switchToTab("Local Bash"))
    qshell.screen.sendText("adb connect " .. ip .. " && adb root\r")
    qshell.sleep(2)
    qshell.screen.sendText("adb pull /data/reboot" .. i .. ".log ~/reboot_log/\r")
    qshell.screen.sendText("adb pull /data/dmesg" .. i .. ".log ~/reboot_log/\r")
    qshell.sleep(2)
    qshell.screen.sendText("adb disconnect\r")
    qshell.sleep(1)
end

qshell.log("10 轮重启压测全部完成")
qshell.showMessage("重启压测全部完成！")
```

### 实战 2：串口控制台 + 独立红外串口双设备协同开关机测试

**场景**：主终端实时显示被测电视/开发板的串口日志，脚本在后台通过 `qshell.serial` 打开第二路串口连接红外发射器，模拟遥控器循环执行「待机 → 开机 → 抓日志 → 拷入 U 盘」（完整模块化写法可参考仓库内置的 `scripts/lua/ir_reboot_test.lua` 与 `scripts/lua/common/ir.lua`）。

```lua
qshell.setLogFile("ir_power_cycle.log", false)
local ir = qshell.serial.open("/dev/ttyUSB2", { baudRate = 9600 })
local KEY_POWER = 0x40

local function isBoardAwake()
    qshell.screen.clear()
    qshell.screen.sendText("echo QSHELL_\"ALIVE\"\r")
    return qshell.screen.waitForString("QSHELL_ALIVE", 2)
end

for i = 1, 20 do
    local awake = isBoardAwake()
    ir:writeBinary(KEY_POWER) -- 发送红外电源键

    if awake then
        qshell.log("第 " .. i .. " 次：触发待机")
        qshell.sleep(25)
    else
        qshell.log("第 " .. i .. " 次：触发开机")
        qshell.sleep(6)
        if qshell.screen.waitForStrings({ "console:/", "shell@" }, 30) then
            qshell.log("第 " .. i .. " 次：开机成功")
        else
            qshell.log("第 " .. i .. " 次：开机超时！")
        end
    end
end

ir:close()
qshell.setLogFile("")
```

### 实战 3：无人值守巡检 + ZMODEM 回传日志 + HTTP 告警推送

**场景**：通过命令行启动，自动连接远端主机收集诊断日志，经 ZMODEM 静默下载到本地目录，并在发现异常时调用 HTTP Webhook 通知团队，最后返回标准退出码。

```lua
-- 运行：qshell --script nightly_check.lua -- prod-gateway /tmp/nightly-logs https://hook.example.com/alert
local sessionName = assert(arg[1], "缺少会话名")
local saveDir     = assert(arg[2], "缺少本地日志目录")
local webhookUrl  = arg[3]

qshell.setLogFile(saveDir .. "/runner.log", false)
assert(qshell.session.open(sessionName), "打开会话失败: " .. sessionName)
qshell.sleep(2)

-- 开启心跳防止长耗时诊断超时断线
local hb = qshell.timer.setInterval(function()
    qshell.log("巡检进行中...")
end, 15000)

qshell.screen.clear()
qshell.screen.sendText("journalctl -p err -n 50 --no-pager > /tmp/err_check.log && wc -l /tmp/err_check.log && echo CHECK_\"DONE\"\r")
local ok = qshell.screen.waitForString("CHECK_DONE", 60)
qshell.timer.clear(hb)

if not ok then
    qshell.log("巡检命令超时")
    qshell.exit(2)
end

-- 静默下载错误日志到本地
assert(qshell.zmodem.download(saveDir), "预设 ZMODEM 下载目录失败")
qshell.screen.sendText("sz /tmp/err_check.log\r")
assert(qshell.screen.waitForRegexp("[\\$#]\\s*$", 60), "ZMODEM 下载超时")
qshell.log("诊断日志已归档到 " .. saveDir)

local screen = qshell.screen.getScreenText()
local errLines = tonumber(screen:match("(%d+)%s+/tmp/err_check%.log")) or 0
if errLines > 0 and webhookUrl then
    local body = string.format('{"host":"%s","errorLines":%d,"savedTo":"%s"}',
                               sessionName, errLines, saveDir)
    local resp = qshell.http.post(webhookUrl, body, { timeout = 8000 })
    qshell.log("告警推送完成, HTTP status=" .. tostring(resp.status))
end

qshell.exit(0)
```
