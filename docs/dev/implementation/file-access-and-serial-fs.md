# 统一文件访问与串口文件系统实现方案

本文介绍 QShell 的 `RemoteFileAccess` 统一抽象、目录树文件管理作业（`SftpFileTree` / `SftpFileJob`），以及面向 Linux / BusyBox 文本串口的目录浏览、文件传输与安全文本编辑完整实现方案。

---

## 1. `RemoteFileAccess` 统一接口抽象

源码：`src/core/RemoteFileAccess.{h,cpp}`

为了使侧边栏目录树（`SftpFileTree`）、内置编辑器（`SftpTextEditor`）以及 Git/SVN 模块无需感知底层连接类型，QShell 抽象了统一的异步接口 `RemoteFileAccess`：

- **能力声明**：
  - `isAvailable()`、`initialPath()`、`maxEditorBytes()`
  - `supportsFullFileManagement()`（SSH / Local / 文本串口均为 `true`）
  - `isLocalFileSystem()`（仅 Local 为 `true`）
  - `supportsVersionControl()`（SSH / Local 为 `true`，串口为 `false`）
- **统一异步操作**（均以递增 `requestId` 关联结果与进度信号）：
  - 目录与元数据：`listDirectory`、`inspectPath`
  - 文本编辑读写：`readFile`、`writeFile`
  - 文件管理：`createDirectory`、`createFile`、`renamePath`、`deletePaths`、`downloadPaths`、`uploadPaths`
  - 版本控制命令通道：`executeVcsCommand(Vcs, workDir, args, ...)`

三个协议实现对比：

| 实现类 | 所在文件 | 传输机制 | 初始目录 | 编辑器大小上限 | 文件传输上限 |
| --- | --- | --- | --- | --- | --- |
| `SshFileAccess` | `src/ui/terminal/SSHTerminal.cpp` | libssh2 SFTP + `SftpFileJob` + Exec 通道 | 远端 `realpath(".")` | `8 MiB` | 无硬限制（流式 SFTP） |
| `LocalFileAccess` | `src/ui/terminal/LocalTerminal.cpp` | `std::filesystem` + `QtConcurrent` + `QProcess` | `QDir::homePath()` | `8 MiB` | 无硬限制 |
| `SerialFileAccess` | `src/core/SerialFileAccess.cpp` | 持久化远端 POSIX 子 Shell + 多级传输回退 | `/` | `200 KiB`（204,800 B） | `8 MiB` |

---

## 2. 目录树与剪贴板传输实现（`SftpFileTree` / `SftpFileJob`）

源码：`src/ui/session/SftpFileTree.{h,cpp}`, `src/ui/session/SftpFileJob.{h,cpp}`

- **懒加载与独立状态**：每个终端会话在 `CollapsibleDockWidget` 中对应独立的 `SftpFileTree` 实例，展开目录时才发起 `listDirectory` 请求。
- **原始字节路径保留**：内部路径以 `QByteArray` 存储，仅在 UI 展示时转文本，完整兼容含空格、单引号、中文乃至特殊字符的文件名。
- **跨 OS 剪贴板上传与下载**：
  - **Copy（下载到剪贴板）**：调用 `downloadPaths` 将远程文件/目录下载至进程托管的 `QTemporaryDir`，并向系统剪贴板写入 `QMimeData`（同时包含 `text/uri-list` 与 `x-special/gnome-copied-files`），支持直接粘贴到桌面、文件管理器或其他 QShell 会话。多选时自动去除嵌套父子重复项。
  - **Paste（从剪贴板上传）**：读取剪贴板本地文件 URI，调用 `uploadPaths` 递归上传；目录上传先暂存到 `.qshell-<uuid>` 临时目录，完成后再原子重命名，避免中断留下不完整目录。
- **与终端双向目录定位**：
  - 树 → 终端：发送正确转义的 `cd '<dir>'\r`（Windows Local 发送 `Set-Location -LiteralPath '<dir>'\r`）。
  - 终端 → 树：`openDirectory(path)` 从当前根目录逐层异步展开至目标路径；若目标不在当前根下，则切换根路径直接打开。

---

## 3. 串口文件系统与文本编辑实现（`SerialFileAccess`）

源码：`src/core/SerialFileAccess.{h,cpp}`, `src/core/GzipCodec.{h,cpp}`

在没有网络、只有串口调试口的嵌入式 Linux / BusyBox 设备上，`SerialFileAccess` 无需在设备端预先部署任何专用守护进程，仅依赖标准 POSIX Shell 工具即可实现目录树浏览、复制粘贴（上限 `8 MiB`）与文本编辑（上限 `200 KiB`）。

### 3.1 懒探测与设备能力发现

- 打开串口看日志或切换会话时**不发送任何探测命令**；仅当用户首次点击目录树图标时才触发探测。
- 发送短 `printf` 指令，在设备执行期动态拼接本次请求的随机标记，借此区分“串口本地回显”与“Shell 真实执行结果”。探测超时则提示用户返回空闲 Shell 后重试，**绝不自动发送 `Ctrl+C` 中断用户前台程序**。
- 按方向探测可用工具（同时兼容独立命令与 `busybox <命令>`），探测结果仅在当前连接生命周期内缓存，探测范围覆盖：`sz`、`rz`、`base64`、`od`/`hexdump`、`cat`、`printf`、`gzip`/`gunzip`、`sha256sum`、`stat`、`readlink`、`wc`、`chmod`、`mv`、`rm`、`mkdir`、`ls`、`stty`。

### 3.2 多级传输通道优先级与回退

| 优先级 | 读取文件（设备 → PC） | 写入文件（PC → 设备） |
| --- | --- | --- |
| 1 | `sz`（复用 QShell 自动化 ZMODEM 接收） | `rz`（复用 QShell 自动化 ZMODEM 发送） |
| 2 | `base64` 编码，PC 解码 | PC 分块编码，设备 `base64 -d` 写入临时文件 |
| 3 | `od -A n -v -t x1` / `hexdump`，PC 还原字节 | PC 转八进制 `\0NNN`，设备 `printf '%b'` 追加 |
| 4 | 通过字节透明性校验后，用 `cat` 按已知长度直读 | — |

关键健壮性设计：

- **双向独立选择**：例如精简设备只有 `sz` 没有 `rz` 时，读取走 ZMODEM，保存自动走 `base64` 或 `printf`。
- **防误码与协议校验**：
  - 维护持久化子 Shell 状态机（`RunnerState` + `Step`），解析器支持单行拆分为多次 `readyRead` 以及单次包含多行，并能滤除穿插的普通设备内核打印。
  - `cat` 直读前先用已知字节序列验证 LF、CRLF、控制字节及高位字节的字节透明性，防止串口驱动换行转换（`onlcr`）导致数据静默损坏。
  - 目录枚举使用“类型 + 原始文件名”的 NUL 分隔记录，经可用通道（Base64 / od / 已验证原始通道）回传，兼容旧版 toybox / BusyBox 与非常规文件名。
- **可选 Gzip 压缩（`GzipCodec`）**：
  - 当编译启用 `QSHELL_HAS_ZLIB` 且设备端具备对应方向 `gzip`/`gunzip` 能力时，对达到阈值（`16 KiB`）且压缩后确实更小的文件自动启用标准 gzip 压缩传输，显著缩短低波特率串口耗时。

### 3.3 原子写回、完整性校验与异常恢复

1. **前置检查**：
   - 打开前检查类型（拒绝目录、FIFO、Socket、设备节点）、符号链接目标解析与原始字节数（文本编辑严格限制 `<= 204,800` 字节，防止大文件撑爆串口链路）。
   - 保存前在 PC 端按原编码/BOM/换行生成最终字节并再次检查大小上限。
2. **分块流控与确认**：
   - ZMODEM 路径在专用临时目录内自动执行 `rz`（使用内部预设目录，结束后立即清理，不污染用户手动 ZMODEM）。
   - `base64` / `printf` 路径根据设备 `stty` 能力与波特率做流式发送或分块带请求标记/块号确认（`base64` 单块载荷 `<= 576` B，`printf` 单块 `<= 128` B）。
3. **写前校验与原子替换**：
   - 如使用了 gzip，先在设备端解压至临时文件；随后优先校验字节数与 `sha256sum`，无 `sha256sum` 时通过已验证读取路径回读临时文件与 PC 原文逐字节比对。
   - 校验通过后恢复原文件权限，并在目标文件（或符号链接实际目标）所在目录内通过 `mv` 原子替换。
   - 替换前任何一步失败均清理临时文件并保证原文件完好；若替换命令已发出但最终确认丢失，编辑器提示「保存结果未确认，请重新打开文件核对」并保留本地修改，不盲目自动重试。
4. **超时与清理**：超时依据波特率、块大小和最近有效进度动态判定；完成、取消、超时或断线时一律释放请求队列并恢复终端正常输入。
