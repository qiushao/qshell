# 内置代码编辑器与 Git / SVN 版本控制实现方案

本文说明内置代码编辑器的编码/换行保护、语法高亮与 Tree-sitter 函数大纲实现，以及 Git / SVN 版本控制与统一差异视图的设计架构。

---

## 1. 内置代码编辑器架构

核心源码：`src/ui/session/SftpTextEditor.{h,cpp}`, `PlainTextEditor.{h,cpp}`, `CodeHighlighter.{h,cpp}`, `EditorFunctionOutline.{h,cpp}`, `EditorFunctionDialog.{h,cpp}`, `EditorFindDialog.{h,cpp}`

### 1.1 实例管理与文本无损编解码（`SftpTextEditor`）

- **按 `(sessionIdentity, path)` 单例复用**：静态映射记录已打开的编辑器窗口，重复打开同一会话的同一文件仅前置激活已有窗口。
- **编码与二进制保护（`loadText` / `save`）**：
  1. 优先用 `QStringConverter::encodingForData()` 识别 UTF-8 / UTF-16LE / UTF-16BE / UTF-32LE / UTF-32BE 的 BOM。
  2. 无 BOM 时通过 MIME 与控制字符检测排除二进制文件（仅放行 `\t`、`\n`、`\r`、`\f`），依次尝试 `UTF-8` → `GB18030` → `ISO-8859-1` 并验证无损往返解码。
  3. **混合换行逐行保真**：利用 `QTextBlockUserData`（`LineEnding`）为每一行记录原始行尾（`\r\n`、`\r`、`\n` 或 `\u2029`）。保存时按行还原原始行尾、前置原始 BOM，并校验无损重编码成功后再调用 `RemoteFileAccess::writeFile()`。

### 1.2 编辑控件与 12 种语言语法高亮（`PlainTextEditor` / `CodeHighlighter`）

- `PlainTextEditor` 基于 `QPlainTextEdit`，集成两个自绘左侧边栏区域：
  - 行号列（可开关）
  - Blame 注释列（`blameArea_`，用于 Git/SVN 行级追溯，支持提交交替着色、悬停联动高亮与点击事件）
- 支持 `Ctrl+D` 删行、`Alt+↑/↓` 移动行（同步迁移 `LineEnding` 数据）、`Ctrl+/` 按语言切换行注释（跳过首行 `#!`）以及 `Ctrl+滚轮` 动态缩放字号。
- `CodeHighlighter`（继承 `QSyntaxHighlighter`）支持通过 `QMap<int, EditorLanguage>` 按行区间指定不同语言——这使它不仅用于单文件编辑器，也能直接服务于**多文件并排差异视图**，同时内置深色/浅色两套语义调色板并随 `InterfaceTheme` 自动重绘。

### 1.3 基于 Tree-sitter 的异步函数大纲（`EditorFunctionOutline`）

- `third_party/tree-sitter` 静态编译 C11 运行时及 5 套语法（`c`、`cpp`、`java`、`javascript`、`bash`），零网络依赖、构建期无需额外 parser generator。
- 打开 `EditorFunctionDialog`（`Ctrl+O`）时，在 `QtConcurrent::run` 中异步执行 `editorFunctionOutline()` 遍历语法树提取函数签名与行号，避免大文件阻塞 UI。
- 对话框支持不区分大小写的子序列模糊过滤，回车或双击后调用 `PlainTextEditor` 居中定位。

### 1.4 增强查找对话框（`EditorFindDialog`）

- 支持普通、扩展转义（`\n`/`\r`/`\t`/`\0`/`\\`）、正则（含 Dot-matches-newline）三种模式，以及区分大小写、全字匹配、循环查找、选区内查找。
- 维护 100 条查找历史；**查找全部** 将所有命中行填充到 `QListView`，点击即可居中跳转。

---

## 2. Git 与 SVN 版本控制实现

核心源码：`src/ui/session/VcsMenus.h`, `src/ui/git/GitClient.{h,cpp}`, `GitDialogs.{h,cpp}`, `GitDiffView.{h,cpp}`, `HistoryFileDelegate.h`, `src/ui/svn/SvnActions.{h,cpp}`

### 2.1 动态仓库检测与命令复用

- 所有 VCS 操作统一经 `RemoteFileAccess::executeVcsCommand()` 在本地（`QProcess`）或远端 SSH（非阻塞 Exec 通道）异步执行，因此本地 Shell 与 SSH 共享 100% 同一套解析与 UI 代码。
- `VcsMenus.h` 在目录树或编辑器弹出右键菜单前，异步探测 `git rev-parse` 与 `svn status --depth empty`，按实际检测结果动态插入对应子菜单，避免非仓库路径显示冗余菜单项。

### 2.2 Git 与 SVN 关键能力实现

- **Git（`GitClient` + `GitDialogs`）**：
  - 提交：`git status --porcelain=v1 -z -uall` 解析状态，支持 NUL 分隔路径防转义歧义；提交时组合 `git add -A` + `git commit --only` 仅提交勾选文件。
  - 历史记录（`GitHistoryDialog`）：锁定初始 `HEAD`，用 `git log --no-patch` 获取前 100 条摘要，滚动接近末尾时按每页 1,000 条续载。选中提交后用 `git log --no-walk=unsorted --name-status` 读取正文和变更文件。筛选时先匹配列表字段，再分批检查其余提交的变更路径，继续加载后续页直到搜索完毕。
  - 选区历史：调用 `git log -L <start>,<end>:<path>`（每页 100 条）并在弹窗内嵌 `GitDiffView`。
  - 未保存编辑器的差异对比：若编辑器有未保存修改，通过 `git show HEAD:<path>` 取得基准全文后，在客户端使用 `GitClient::buildTextDiff()`（基于 LCS 算法）计算内存差异。
- **SVN（`SvnActions`）**：
  - 统一复用 `GitDiffDialog`、`GitDiffView` 与 `HistoryFileDelegate`，实现与 Git 完全一致的交互体验。
  - `Show History` 按每页 100 条修订加载 `svn log --verbose --xml`；`Blame` 解析 `svn blame --xml`。
  - `Show History for Selection`：先将未保存选区映射回 `BASE` 行号，再基于 `svn log --diff -x -U0` 的 hunk 偏移量逐修订向后追踪该段代码的历史位置与差异。

### 2.3 历史路径筛选标红与共享并排差异视图

- **路径筛选与标红（`HistoryFileDelegate.h`）**：历史窗口的过滤框同时匹配哈希/修订号、提交说明、作者、日期与变更路径；文件列表通过自定义 `QStyledItemDelegate` 对命中过滤词的路径文本使用红色高亮渲染，双击文件弹出独立 `GitDiffDialog` 避免主界面拥挤。
- **统一并排差异视图（`GitDiffView`）**：
  - 双 `QPlainTextEdit` 左右同步垂直与水平滚动条，完整上下文（`-U999999`，超 16 MiB Exec 上限时自动降级为默认上下文）。
  - 挂载 `CodeHighlighter` 为左右窗格分别按文件扩展名着色；修改行先绘行级底色，再叠加行内字符级增删片段高亮。
  - 加载完毕自动定位至首个变更块，维护变更索引表支持 `F7` / `Shift+F7` 跳转。
  - 自定义 `GitInternal::DiffScrollBar` 在右侧滚动条槽上按行号比例直接绘制绿色（新增）、红色（删除）、蓝色（修改）变更标记，便于快速俯瞰整份文件修改分布。
