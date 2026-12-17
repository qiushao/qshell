# ZMODEM / XMODEM / YMODEM 文件传输协议实现方案

QShell 在 `src/core/zmodem/` 与 `src/core/xymodem/` 中独立实现了三大经典终端文件传输协议，完全不依赖宿主机的 `lrzsz`，统一接入 `BaseTerminal` 的输入输出管线，同时支持 SSH、文本串口和本地 Shell。

---

## 1. 整体接入方式

`BaseTerminal::receiveBackendData()` 在将后端原始字节送往 `QTermWidget` 渲染之前，按优先级依次经过以下拦截检查：

1. 若当前存在活动的 `SerialFileAccess` 协议帧或自动化 ZMODEM 传输，先交其处理。
2. 若当前存在活动的 `ZmodemTransfer` 或 `XyModemTransfer`，将原始字节直接喂给对应协议状态机，不进入终端显示与日志。
3. 空闲状态下：
   - 扫描 ZMODEM 握手前导帧（`ZRQINIT` / `ZRINIT`），命中则自动拉起 `ZmodemTransfer`。
   - 同时由 `XyModemCommandDetector` 监控用户提交的命令行与随后远端输出，识别 `rx` / `busybox rx` / `sx` / `rb` / `sb` 握手上下文。

用户按 `Ctrl+C` 或点击进度弹窗的取消按钮时，协议状态机向后端发送协议规范的取消序列（CAN 字节串），并释放传输状态恢复正常终端交互。

---

## 2. ZMODEM 协议实现

源码：`src/core/zmodem/ZmodemProtocol.{h,cpp}`, `src/core/zmodem/ZmodemTransfer.{h,cpp}`

### 2.1 帧编解码（`ZmodemProtocol`）

- 支持完整三种 ZMODEM 帧头格式：
  - **Hex 帧**（`ZPAD ZPAD ZDLE ZHEX` + 16 位 CRC）
  - **Binary16 帧**（`ZPAD ZDLE ZBIN` + CRC-16）
  - **Binary32 帧**（`ZPAD ZDLE ZBIN32` + CRC-32）
- 完整实现 ZDLE（`0x18`）控制字符转义与反转义、子包结束符（`ZCRCE`、`ZCRCG`、`ZCRCQ`、`ZCRCW`）处理及 CRC-16 / CRC-32 查表校验。
- 遵循标准 32 位偏移字段定义（单文件最大 `4 GiB`）。

### 2.2 传输状态机与安全落盘（`ZmodemTransfer`）

- **双向批量传输**：支持单次会话连续发送/接收多个文件，逐文件传递文件名、大小、修改时间元数据，校验失败触发 `ZRPOS` 重传。
- **原子落盘与防覆盖**：下载文件先写入目标目录下的临时文件，全部数据接收并通过最终 CRC 校验与 `ZEOF` 确认后才重命名为目标文件；若目标路径已存在同名文件，自动追加序号避免覆盖。中断或出错时自动清理临时文件。
- **进度与取消**：向 `BaseTerminal` 汇报当前文件字节数、总大小、实时速率与预计剩余时间（ETA），驱动非模态 `QProgressDialog`。
- **一次性自动化预设**：
  - `BaseTerminal::prepareZmodemUpload(paths)` 与 `prepareZmodemDownload(dir)` 供 Lua（`qshell.zmodem.*`）、MCP（`qshell_zmodem_*`）以及 `SerialFileAccess` 内部调用。
  - 下一次方向匹配的 ZMODEM 握手到达时直接消费该预设、跳过文件/目录选择弹窗；完成、取消、超时或断线时立即清空预设，确保后续人工交互不受影响。

---

## 3. XMODEM / YMODEM 协议实现

源码：`src/core/xymodem/XyModemProtocol.{h,cpp}`, `XyModemTransfer.{h,cpp}`, `XyModemCommandDetector.{h,cpp}`

### 3.1 协议编码与块传输（`XyModemProtocol` / `XyModemTransfer`）

- **块格式**：同时支持 128 字节标准块（`SOH = 0x01`）与 1024 字节扩展块（`STX = 0x02`），携带 1 字节块号及补码校验。
- **校验协商**：
  - XMODEM 发送端按远端启动字符自动适配 Checksum（`NAK`）或 CRC-16（`'C'`），采用兼容性最高的 128 字节块。
  - XMODEM 接收端优先发送 `'C'` 请求 CRC-16，超时无应答时自动回退发送 `NAK` 切换为 Checksum，并按首字节动态接收 128 B 或 1024 B 块；收尾按传统惯例剔除末块末尾 `0x1A` 填充字节。
  - YMODEM 批处理支持 0 号元数据块（携带文件名与十进制文件长度，允许精确截断末块填充）与空 0 号结束块，下载同样先写临时文件并在 CRC-16 校验通过后按不覆盖重命名提交。
- **容错机制**：支持坏块 `NAK` 重传、重复块号幂等 `ACK`、超时中止以及双向 `CAN` 取消。

### 3.2 命令上下文自动识别器（`XyModemCommandDetector`）

由于 XMODEM/YMODEM 握手仅依赖单字符 `'C'` 或 `NAK`，脱离上下文极易与正常终端输出误判，因此引入专门的命令上下文检测器：

1. **输入监听**：追踪用户在终端输入/粘贴并回车提交的命令行，识别裸命令、带绝对/相对路径的 `rx`、`sx`、`rb`、`sb`，以及 `busybox rx` / `/bin/busybox rx`。
2. **启动确认**：
   - 对于 `rx` / `rb`（本地向远端发送）：等待远端发出有效接收握手字符（`'C'` / `NAK`）确认远端命令已真实就绪后，再弹出本地文件选择窗。
   - 对于 `sx` / `sb`（本地从远端接收）：短暂等待窗口期，过滤远端返回的「command not found」「applet not found」等常见报错，确认未立即失败后再弹出保存窗口并发送启动握手。
3. **兜底入口**：通过别名或脚本间接触发时，用户始终可通过顶部 **文件 → 文件传输** 菜单手动发起或取消 X/YMODEM 传输。
