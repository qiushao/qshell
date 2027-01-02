# QShell

跨平台的现代化终端工作台（类似 Xshell / SecureCRT / MobaXterm），支持 **Linux**、**macOS** 与 **Windows**。

支持 **SSH**、**串口（文本 / 十六进制 `bin` 模式）**、**本地 Shell**、**ADB** 和 **HDC**，并深度集成多标签嵌套分屏、统一目录树浏览、内置代码编辑器、Git / SVN 版本控制、X/Y/ZMODEM 文件传输、跨平台 SSH X11 转发、内置 Lua 5.4 脚本引擎以及本地 MCP 控制协议。

![QShell 主界面截图](./docs/assets/main-overview.png)

---

## 功能特性

### 会话与工作区
- **多协议支持**：SSH（密码 / 公钥认证、凭据加密存储、`known_hosts` 主机指纹校验）、串口（文本模式与十六进制 `bin` 原始字节收发模式）、本地 Shell（Unix PTY / Windows PowerShell ConPTY）、ADB 和 HDC（自动发现设备并打开交互式 Shell）。
- **分组会话管理与备份**：支持会话分组、拖拽排序与归组，以及完整配置的 JSON 导入与导出。
- **多标签与自由嵌套分屏**：支持标签重命名与拖拽排序、任意层级水平/垂直分屏、可折叠侧边栏，以及带可拖拽悬浮退出按钮的独立全屏模式（`F11`）。
- **多主题与多语言**：内置 **跟随系统 / 浅色 / 深色 / 暖色** 四套界面主题与多种终端配色方案；支持 **简体中文 / 繁體中文 / English** 即时切换，不中断现有会话。

### 终端增强与命令效率
- **终端查找与关键字高亮**：10,000 行滚动缓冲、`Ctrl+F` 终端内查找、自定义颜色关键字实时高亮、选中自动复制。
- **时间戳与日志保存**：支持显示终端行时间戳（`MM-dd hh:mm:ss`）、新建会话自动保存日志，以及随时手动录制「仅后续日志」或「已有及后续日志」。
- **命令窗口与快捷按钮栏**：底部多行 Command Window（`Enter` 发送、`Ctrl+Enter` 换行）与可分组的流式 Button Bar，一键下发高频命令。
- **全局历史命令与前缀补全**：终端直接输入与命令窗口共享最近 10,000 条去重历史（可配置上限），支持光标旁前缀补全弹窗（`Tab` 保留给 Shell 自身补全）与分页搜索/批量删除管理窗口（`Ctrl+H`）。

### 文件浏览、内置代码编辑器与版本控制
- **统一目录树浏览**：支持 **SSH（SFTP）**、**本地 Shell**、**ADB**、**HDC** 与 **文本模式串口** 的目录树浏览、新建/重命名/删除/属性查看、系统剪贴板无缝复制粘贴上传下载（支持递归目录）。支持从目录树切换终端目录，SSH、本地 Shell、ADB 和文本串口还可从终端定位当前目录。
- **内置代码与文本编辑器**：双击即编即存（SSH / ADB / HDC / 本地支持最大 8 MiB，串口支持最大 200 KiB）；支持 C/C++、Java、JavaScript、Shell、XML、JSON、INI、CMakeLists.txt、Makefile、Android.mk、Android.bp 等 **12 种语法高亮**；内置基于 Tree-sitter 的函数大纲跳转（`Ctrl+O`）、增强查找（普通/转义/正则/查找全部）、删行/移行/切换注释，并无损保留原文件编码、BOM 与混合换行符。
- **Git / SVN 深度集成**：在 SSH 与本地会话的目录树和编辑器中自动检测仓库类型并呈现右键菜单，支持提交、历史记录分页浏览、**按变更路径筛选并标红匹配路径**、选区历史追溯、Blame 行级注释列，以及自带语法高亮、字符级差异、首处定位与滚动条红绿蓝变更标记的并排差异视图。

### 文件传输、X11 转发与自动化
- **多协议文件传输**：内置 **ZMODEM**（自动识别 `rz`/`sz`、批量收发、临时文件校验提交）、**XMODEM / YMODEM**（支持 `rx`/`busybox rx`/`sx`/`rb`/`sb` 自动识别及菜单手动入口），本机无需安装 `lrzsz`。
- **零配置 SSH X11 转发**：Linux / macOS 自动对接本地 `DISPLAY` 与 `xauth`；Windows 内置便携 VcXsrv 免安装静默启动；内置独立 D-Bus 会话、DRI2/3 过滤与 X11 剪贴板防死锁机制。
- **内置 Lua 5.4 脚本引擎**：提供 `qshell`、`screen`、`session`、`zmodem`、`timer`、`http`、`serial` 共 7 大模块，支持命令行 `--script` 传参无人值守执行、最近脚本记录与安全中断。
- **本地 MCP 控制协议**：可选开启仅监听 `127.0.0.1` 的 Streamable HTTP MCP 服务端（Bearer Token 鉴权），暴露 17 个受控终端工具，支持一键对接 Codex 等 AI Agent。

---

## 文档导航

### 使用文档（[docs/user/](./docs/user/README.md)）

- **[Quick Start 快速上手](./docs/user/quick-start.md)**：从安装启动到会话连接、分屏、文件编辑、Git/SVN、文件传输、Lua 脚本与 MCP 的快速入门指南。
- **[Reference 功能参考手册](./docs/user/reference/README.md)**：
  - [会话管理与工作区](./docs/user/reference/sessions-and-workspace.md)
  - [终端增强与命令效率](./docs/user/reference/terminal-and-commands.md)
  - [目录浏览与内置代码编辑器](./docs/user/reference/files-and-editor.md)
  - [Git 与 SVN 版本控制](./docs/user/reference/git-and-svn.md)
  - [文件传输（ZMODEM / XMODEM / YMODEM）](./docs/user/reference/file-transfer.md)
  - [SSH X11 图形转发](./docs/user/reference/x11-forwarding.md)
  - [Lua 自动化脚本参考（含全接口场景与案例）](./docs/user/reference/lua-scripting.md)
  - [本地 MCP 终端控制协议](./docs/user/reference/mcp.md)
  - [qsession 后台会话保持工具](./docs/user/reference/qsession.md)

### 开发文档（[docs/dev/](./docs/dev/README.md)）

- **[源码编译、翻译与打包安装](./docs/dev/build-and-install.md)**：Linux / macOS / Windows 编译、翻译维护与打包指南。
- **[总体架构设计](./docs/dev/architecture.md)**：分层架构、核心类关系、线程模型与第三方依赖栈。
- **[各功能特性实现方案](./docs/dev/implementation/README.md)**：终端与 X11、统一文件访问与串口文件系统、代码编辑器与 Git/SVN、X/Y/ZMODEM 协议、Lua 与 MCP 引擎深入剖析。

---

## 安装与编译

- **直接安装**：前往 [GitHub Releases](https://github.com/qiushao/qshell/releases) 下载对应平台的安装包（Linux x86_64 `.AppImage`、`.deb`、`.rpm`、`.pkg.tar.zst` / macOS `.dmg` / Windows `.msi`）。Windows 也提供解压即用的 `-portable.zip` 便携版。
- **源码编译**：请参考 [源码编译、翻译与打包安装](./docs/dev/build-and-install.md)。

---

## 致谢

本项目引用、参考或集成了以下优秀的开源项目，在此表示感谢：

- [qtermwidget](https://gitee.com/QQxiaoming/qtermwidget)
- [libssh2](https://github.com/libssh2/libssh2)
- [ptyqt](https://github.com/kafeg/ptyqt)
- [utf8proc](https://github.com/JuliaStrings/utf8proc)
- [Lua](https://www.lua.org/) 与 [sol2](https://github.com/ThePhD/sol2)
- [Tree-sitter](https://tree-sitter.github.io/)
- [VcXsrv](https://github.com/marchaesen/vcxsrv) 与 [7-Zip (LZMA SDK)](https://www.7-zip.org/)
