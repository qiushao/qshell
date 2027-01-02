# QShell Quick Start 快速上手

本指南介绍 QShell 的安装、界面布局与各项核心功能的基础用法，帮助你快速上手日常开发与设备调试。

---

## 1. 安装与启动

从 [GitHub Releases](https://github.com/qiushao/qshell/releases) 下载对应平台的安装包：

- **Linux x86_64**：在下载目录中按发行版选择安装方式。
  - Ubuntu / Debian 执行 `sudo apt install ./qshell_*.deb`。
  - Fedora 45 执行 `sudo dnf install ./qshell-*.rpm`。
  - Arch Linux 执行 `sudo pacman -U ./qshell-*.pkg.tar.zst`。
  - 在带有图形桌面的 Linux 系统上，可免安装使用 AppImage。执行 `chmod +x qshell-*.AppImage`，再运行 `./qshell-*.AppImage`。
- **macOS**：打开 `.dmg` 镜像，将 `qshell.app` 拖入「应用程序」文件夹。
- **Windows**：双击 `qshell-<版本>-win64.msi`，按向导安装后从开始菜单启动 **QShell**。如需免安装，请解压 `qshell-<版本>-win64-portable.zip`，直接运行 `qshell.exe`。两种版本均内置 X11 运行时，无需额外安装 VcXsrv。

如需从源码编译，可查看 [源码编译与安装指南](../dev/build-and-install.md)。

---

## 2. 认识主界面

启动后，QShell 呈现经典、紧凑的终端工作台布局：

![QShell 主界面总览](../assets/main-overview.png)

界面由五个区域组成（均可在顶部 **视图** 菜单中按需显隐，重启后自动记忆）：

1. **顶部菜单栏与工具栏**：连接/断开、复制全部、复制选中、粘贴、终端查找、清屏、全局设置与全屏模式。
2. **左侧可折叠侧边栏**：支持点击图标在 **会话列表** 与 **文件目录树** 之间切换，也可折叠为窄边栏或自由拖拽宽度。
3. **中央多标签与分屏工作区**：同时管理多个 SSH、串口、本地 Shell、ADB 和 HDC 会话，标签图标实时指示连接状态。
4. **底部命令窗口（Command Window）**：适合输入较长或多行命令，`Enter` 发送、`Ctrl+Enter` 换行。
5. **底部快捷按钮栏（Button Bar）**：按分组管理高频命令，一键发送。

---

## 3. 创建并连接你的第一个会话

在左侧会话栏空白处或分组上右键，选择 **新建会话…**（或直接点击空工作区中的「新建会话…」按钮），QShell 支持五种协议。

### 3.1 连接 SSH 服务器

协议选择 **SSH**，填写主机、端口（默认 `22`）、用户名，并选择 **密码** 或 **公钥** 认证方式（密码与私钥口令均会加密保存）：

![SSH 会话配置](../assets/session-edit-ssh.png)

> 首次连接新主机时，QShell 会自动校验并记录主机指纹至 `~/.ssh/known_hosts`；如遇主机密钥变更会给出安全警告。

### 3.2 连接开发板或硬件串口

协议选择 **串口**，点击 **刷新** 识别当前可用端口，配置波特率（默认 `115200`）、数据位、校验位、停止位与流控：

![串口会话配置](../assets/session-edit-serial.png)

- **文本模式（默认）**：适合 Linux / Android / RTOS 串口控制台调试，支持目录树浏览、文本编辑和 X/Y/ZMODEM 传输。
- **十六进制（`bin`）模式**：适合裸协议帧或红外控制器调试，终端以 `41 00 FF` 形式收发原始字节，不附加换行。

### 3.3 打开本地 Shell

协议选择 **本地 Shell** 即可直接打开系统默认终端（Linux/macOS 使用 `$SHELL`，Windows 使用 PowerShell），同样享有命令补全、目录树、内置编辑器与 Git/SVN 集成能力。

### 3.4 连接 Android 设备

确保 QShell 能从系统 `PATH` 找到 `adb`。选择 **ADB** 协议后，可直接选择已连接的设备，或点击 **刷新** 查找局域网设备。填写会话名称并保存。选择标有 **局域网** 的设备后，双击会话即可自动连接并打开设备上的 Shell。首次使用无线调试时需先完成配对。

### 3.5 连接鸿蒙设备

将 DevEco Studio 或命令行工具中的 `hdc` 加入 `PATH`，在设备上开启调试并授权。新建会话时选择 **HDC**，可直接选择已连接的设备、点击 **刷新** 查找局域网设备，或输入无线调试的 `IP:端口`。保存后双击会话，点击左侧文件夹图标即可浏览设备文件。

> 更多分组拖拽排序、配置导入导出细节见 [会话管理与工作区](./reference/sessions-and-workspace.md)。

---

## 4. 多标签、自由分屏与界面主题

在日常开发中，经常需要一边看日志、一边敲命令，或者同时对照两台机器的输出：

1. **多标签管理**：双击左侧会话即可新建标签页；右键标签可 **重命名标签**，支持直接拖拽调整标签顺序。
2. **嵌套分屏**：右键标签页或终端区域，选择 **左右分屏** 或 **上下分屏**，会出现一个「空分屏」占位区；点击选中该区域后，双击左侧任意会话即可在分屏中打开。分屏可继续递归拆分。
3. **独立全屏模式**：按 `F11` 或点击右上角全屏图标，将当前标签（含其中的分屏布局）全屏展开；按 `Esc`、`F11` 或点击可自由拖拽位置的悬浮退出按钮返回主窗口。
4. **深色/暖色/浅色主题与语言切换**：
   - 在 **文件 → 设置 → 终端** 中切换 **跟随系统 / 浅色 / 深色 / 暖色** 四套界面主题，并搭配多种终端配色方案。
   - 在顶部 **语言 / 語言 / Language** 菜单中即时切换简体中文、繁體中文或 English，无需重连会话。

![深色主题与左右分屏](../assets/split-dark-theme.png)

---

## 5. 终端高效操作：补全、按钮栏、查找与高亮

### 5.1 全局历史命令与前缀补全

无论是直接在终端里敲命令，还是在底部 **命令窗口** 输入，QShell 都会自动共享并记录最近 **10,000** 条去重命令，输入时在光标附近弹出前缀补全候选：

- `↑` / `↓` 选中候选，`Enter` 填入输入框（再次按 `Enter` 发送）；未选候选时直接 `Enter` 发送。
- `Tab` 完整保留给远端 Shell 自身的补全，互不干扰。
- 按 `Ctrl+H`（或在命令窗口右键 **查看历史…**）打开历史管理弹窗，支持关键字搜索、分页浏览和批量删除误敲的命令：

![历史命令管理窗口](../assets/command-history.png)

### 5.2 快捷按钮栏（Button Bar）

将高频命令（如 `git status`、`echo 0 > /proc/sys/kernel/printk`、抓日志脚本）按分组配置在底部按钮栏中：

- 右键左侧分组下拉框可新建/重命名/排序分组。
- 右键按钮栏空白处即可添加命令按钮，支持在命令中使用 `\r` 发送回车。

### 5.3 查找、关键字高亮与日志保存

- **终端查找**：按 `Ctrl+F` 呼出底部查找栏（见上方深色分屏截图），快速定位报错信息。
- **关键字高亮**：在终端中选中 `ERROR`、`WARNING` 等关键字，右键 **高亮**，可一键随机分配高对比度背景色或自选颜色，持续滚动输出时异常一目了然。
- **终端时间戳与日志**：在 **设置 → 日志** 中可开启终端行时间戳与「新建会话自动保存日志」；也可随时在终端右键选择「仅保存后续日志」或「保存已有及后续日志」。

> 完整用法见 [终端增强与命令效率](./reference/terminal-and-commands.md)。

---

## 6. 目录树浏览与内置代码编辑器

连接 **SSH**、**本地 Shell**、**ADB**、**HDC** 或 **文本模式串口** 后，点击左侧边栏顶部的 **文件夹图标**，即可浏览对应主机的文件系统：

![侧边栏目录树浏览](../assets/file-tree.png)

### 常见操作

- **上传与下载（剪贴板直通）**：在目录树中按 `Ctrl+C` 复制远程文件，可直接 `Ctrl+V` 粘贴到本地桌面或文件管理器；反之在本地复制文件后，在目录树目标文件夹上按 `Ctrl+V` 即可上传（支持多选和整个目录递归复制）。
- **终端与目录树互定位**：
  - 目录树右键目录 → **在终端中打开**：自动向终端发送 `cd` 切换目录。
  - 终端右键（HDC 除外）→ **在文件中打开当前工作目录**：自动检测当前 Shell 所在路径并在侧边栏展开定位。
- **双击即编辑**：双击任意文本或代码文件，使用内置代码编辑器打开，按 `Ctrl+S` 直接写回原设备（SSH、ADB、HDC 与本地支持最大 **8 MiB**，文本串口支持最大 **200 KiB**）。

![内置代码编辑器与 Git Blame](../assets/code-editor.png)

内置编辑器专为改配置、看源码优化：

- 支持 **C / C++ / Java / JavaScript / Shell / JSON / XML / INI / CMakeLists.txt / Makefile / Android.mk / Android.bp** 等 12 种语法高亮。
- 按 `Ctrl+O` 打开基于 Tree-sitter 的 **函数大纲**，模糊搜索快速跳转函数定义。
- 按 `Ctrl+F` 打开增强查找（支持普通/转义/正则、统计次数与「查找全部」结果列表），支持 `Ctrl+D` 删行、`Alt+↑/↓` 移动行、`Ctrl+/` 切换注释，并自动保留原文件的编码、BOM 与混合换行符。

> 详细能力见 [目录浏览与内置代码编辑器](./reference/files-and-editor.md)。

---

## 7. Git 与 SVN 版本控制集成

在 **SSH** 或 **本地 Shell** 会话中，当你在目录树或代码编辑器里右键点击 Git 仓库或 SVN 工作副本内的文件/目录时，QShell 会自动检测仓库类型并显示对应的 **Git** 或 **SVN** 子菜单：

- **提交变更（Commit）**：勾选文件、实时预览与基准版本的并排差异、填写说明并按 `Ctrl+Enter` 提交。
- **查看历史记录与路径筛选**：按提交号、说明、作者、日期或 **变更文件路径** 过滤历史提交；匹配筛选条件的文件路径会自动 **标红高亮**，双击任意变更文件即可弹出差异窗口。

![Git 历史记录与路径筛选标红](../assets/git-history.png)

- **并排差异视图**：自带语法高亮、行内字符级差异、自动滚动定位到首处变更、`F7` / `Shift+F7` 逐处跳转，以及右侧滚动条上的绿/红/蓝变更标记：

![并排差异视图](../assets/git-diff.png)

- **行级追溯与选区历史**：在代码编辑器中右键可开启 **Git/SVN Blame** 注释列（点击某行提交信息即可查看完整提交变更），或选中一段代码右键 **查看所选内容的历史记录** 追溯该段代码的演进过程。

> 完整功能见 [Git 与 SVN 版本控制](./reference/git-and-svn.md)。

---

## 8. ZMODEM / XMODEM / YMODEM 文件传输

当远端设备（如跳板机或嵌入式板卡）不便使用 SFTP 时，可以直接在终端里通过串口或 SSH 传文件，本机无需安装 `lrzsz`：

- **ZMODEM（自动识别）**：
  - 上传：在远端输入 `rz`，QShell 自动弹出文件选择框，支持多文件批量上传。
  - 下载：在远端输入 `sz 文件名`，QShell 自动弹出保存目录选择框，同名文件自动编号不覆盖。
- **XMODEM / YMODEM**：
  - 在终端输入 `rx` / `busybox rx` / `sx` / `rb` / `sb` 会自动触发传输；也可通过顶部菜单 **文件 → 文件传输** 手动发起。

> 详见 [文件传输（ZMODEM / XMODEM / YMODEM）](./reference/file-transfer.md)。

---

## 9. 零配置 SSH X11 图形转发

通过 SSH 连接 Linux 开发机后，可直接运行 `meld`、`xclock`、`studio.sh` 等图形程序：

- **Windows**：QShell 已内置便携 VcXsrv，首次连接 SSH 自动解压并在后台静默拉起，**无需安装 XLaunch 或手动配置 `DISPLAY`**。
- **Linux / macOS**：自动复用本地 `DISPLAY` 与 `xauth` 认证（macOS 需先安装并启动 XQuartz）。

> 排错与进阶说明见 [SSH X11 图形转发](./reference/x11-forwarding.md)。

---

## 10. 进阶自动化：Lua 脚本与本地 MCP

### 10.1 内置 Lua 脚本自动化

面对重复性的压测、批量巡检、开发板重启抓日志等任务，可以编写 Lua 脚本并从 **脚本 → 运行 Lua 脚本…** 或命令行启动：

```bash
qshell --script scripts/lua/startup_args_test.lua -- "Local Bash" "uname -a" 2
```

一个 10 行脚本即可完成「打开会话 → 执行命令 → 等待输出 → 保存日志」：

```lua
qshell.setLogFile("inspect.log", false)
assert(qshell.session.open("build-ubuntu-01"), "打开会话失败")
qshell.sleep(1)
qshell.screen.sendText("uptime && df -h /\r")
if qshell.screen.waitForString("load average", 10) then
    qshell.log(qshell.screen.getScreenText())
end
qshell.setLogFile("")
```

> 全部 7 大模块 API 与真实场景案例请见 [Lua 自动化脚本参考](./reference/lua-scripting.md)。

### 10.2 本地 MCP 服务（对接 Codex 等 AI Agent）

打开 **文件 → 设置 → MCP**，勾选 **启用本地 MCP 服务** 并点击确定：

![MCP 本地服务设置](../assets/settings-mcp.png)

QShell 会在本机回环地址 `http://127.0.0.1:8765/mcp` 暴露 17 个受控终端工具（带 Bearer Token 鉴权），方便 Codex 等 AI 编程助手协助排查线上日志或调试开发板。

> 接入命令与安全模型见 [本地 MCP 终端控制协议](./reference/mcp.md)。

---

## 常用快捷键速查

| 场景 | 快捷键 | 功能 |
| --- | --- | --- |
| 终端编辑 | `Ctrl+Shift+C` / `Ctrl+Shift+V` | 复制选中文本 / 粘贴 |
| 终端编辑 | `Ctrl+Shift+A` / `Ctrl+Shift+X` | 复制全部 / 清屏 |
| 终端导航 | `Ctrl+F` / `F11` | 终端内查找 / 进入或退出全屏 |
| 命令窗口 | `Enter` / `Ctrl+Enter` | 发送命令 / 插入换行 |
| 命令窗口 | `Ctrl+↑` / `Ctrl+↓` / `Ctrl+H` | 翻看历史命令 / 打开历史管理窗口 |
| 代码编辑器 | `Ctrl+S` / `Ctrl+F` / `F3` / `Shift+F3` | 保存 / 查找 / 下一个 / 上一个 |
| 代码编辑器 | `Ctrl+O` / `Ctrl+D` / `Ctrl+/` | 函数大纲跳转 / 删除当前行 / 切换注释 |
| 代码编辑器 | `Alt+↑` / `Alt+↓` / `Ctrl+滚轮` | 上下移动当前行 / 缩放字号 |
| 差异视图 | `F7` / `Shift+F7` | 下一处变更 / 上一处变更 |
| 提交对话框 | `Ctrl+Enter` | 执行 Git / SVN 提交 |
