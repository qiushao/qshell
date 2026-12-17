# QShell 开发文档

本目录面向希望从源码编译 QShell、理解系统内部设计或参与二次开发的工程师。

## 文档导航

| 文档 | 说明 |
| --- | --- |
| [源码编译、翻译与打包安装](./build-and-install.md) | Linux / macOS / Windows 环境依赖、CMake 构建选项、界面翻译更新（`lupdate`）、代码格式与 `clang-tidy`、DEB / DMG / ZIP 打包流程 |
| [总体架构设计](./architecture.md) | 分层架构、代码目录组织、核心类关系、线程与事件模型、数据持久化、主题/国际化机制与第三方依赖栈 |
| [各功能特性实现方案](./implementation/README.md) | 深入核心子系统的工程实现细节 |

## 实现方案专题

- [终端核心、多协议后端与 X11 转发](./implementation/terminal-and-protocols.md)
- [统一文件访问（`RemoteFileAccess`）与串口文件系统](./implementation/file-access-and-serial-fs.md)
- [内置代码编辑器与 Git / SVN 版本控制](./implementation/editor-and-vcs.md)
- [ZMODEM / XMODEM / YMODEM 文件传输协议](./implementation/file-transfer-protocols.md)
- [Lua 脚本引擎与本地 MCP 服务](./implementation/automation-lua-and-mcp.md)

> 日常使用说明与功能参数请参考 [使用文档](../user/README.md)。
