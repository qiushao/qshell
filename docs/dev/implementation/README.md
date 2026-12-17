# 功能特性实现方案索引

本目录记录 QShell 各核心子系统的详细工程实现方案，帮助维护者快速定位源码入口、理解关键状态机和边界取舍。

| 实现方案文档 | 覆盖模块与核心代码 |
| --- | --- |
| [终端核心、多协议后端与 X11 转发](./terminal-and-protocols.md) | `BaseTerminal`、`LocalTerminal`、`SSHTerminal`（libssh2 事件泵）、`SerialTerminal`（text/bin）、`UnixX11Display` / `WindowsX11Server` / `X11RequestFilter` / `X11Clipboard`、`TerminalCommandCompletion`、嵌套分屏与全屏 |
| [统一文件访问与串口文件系统](./file-access-and-serial-fs.md) | `RemoteFileAccess`、`SshFileAccess` / `LocalFileAccess`、`SerialFileAccess`（设备探测、多级传输回退、Gzip 压缩、原子写回与防误码恢复）、`SftpFileTree`、`SftpFileJob` |
| [内置代码编辑器与 Git / SVN 版本控制](./editor-and-vcs.md) | `SftpTextEditor`、`PlainTextEditor`、`CodeHighlighter`、`EditorFunctionOutline`（Tree-sitter）、`EditorFindDialog`、`GitClient`、`GitDialogs`、`GitDiffView`、`SvnActions`、`VcsMenus.h` |
| [ZMODEM / XMODEM / YMODEM 文件传输](./file-transfer-protocols.md) | `ZmodemProtocol` / `ZmodemTransfer`、`XyModemProtocol` / `XyModemTransfer` / `XyModemCommandDetector` |
| [Lua 脚本引擎与本地 MCP 服务](./automation-lua-and-mcp.md) | `LuaScriptEngine`、`ScriptRunner`、7 个 Lua 模块、`McpHttpServer`、`McpToolRegistry`、`McpShellEnvironment` |
