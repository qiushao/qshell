# QShell 使用文档

欢迎使用 **QShell** —— 面向开发者与嵌入式/运维工程师的跨平台终端工作台（支持 Linux、macOS 与 Windows）。

使用文档分为两大部分：

- **[Quick Start 快速上手](./quick-start.md)**：涵盖安装启动、会话连接、分屏与主题、文件编辑、Git/SVN、文件传输、Lua 脚本与 MCP 的基础用法。
- **[Reference 功能参考手册](./reference/README.md)**：按模块详尽介绍每个功能的全部选项、快捷键、限制与实战案例。

## 功能参考导航

| 文档 | 内容概览 |
| --- | --- |
| [会话管理与工作区](./reference/sessions-and-workspace.md) | SSH、串口（文本 / 十六进制 `bin` 模式）、本地 Shell、分组与拖拽排序、多标签与嵌套分屏、全屏模式、主题与语言切换、配置导入导出 |
| [终端增强与命令效率](./reference/terminal-and-commands.md) | 终端查找、关键字自定义高亮、时间戳与自动/手动日志、Command Window、Button Bar、历史命令管理与全局前缀补全 |
| [目录浏览与内置代码编辑器](./reference/files-and-editor.md) | SSH SFTP / 本地 Shell / 文本串口目录树、剪贴板上传下载、终端与目录树互定位、12 种语言语法高亮、Tree-sitter 函数大纲与查找 |
| [Git 与 SVN 版本控制](./reference/git-and-svn.md) | 目录树与编辑器动态右键菜单、提交对话框、历史记录与路径筛选标红、选区追溯、Blame 注释列、并排差异视图 |
| [文件传输（ZMODEM / XMODEM / YMODEM）](./reference/file-transfer.md) | 自动握手识别与菜单入口、批量上传下载、BusyBox 兼容说明、Lua/MCP 无弹窗自动化预设 |
| [SSH X11 图形转发](./reference/x11-forwarding.md) | Linux / macOS 配置要点、Windows 内置便携 VcXsrv 零配置方案、D-Bus 会话与性能排查 |
| [Lua 自动化脚本参考](./reference/lua-scripting.md) | 启动参数与运行方式、7 大内置模块完整 API 参考，以及每个接口的使用场景与实战脚本案例 |
| [本地 MCP 终端控制协议](./reference/mcp.md) | 启用本地 MCP 端点、Codex / AI Agent 接入配置、安全机制、17 个工具说明与手动联调验证 |
| [qsession 后台会话保持工具](./reference/qsession.md) | Linux / macOS 轻量级后台会话保持、断连重连、100 KB 原始输出重放与终端原生滚动支持 |

> 如果你需要从源码编译、打包或参与功能开发，请前往 [开发文档](../dev/README.md)。
