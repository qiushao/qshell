# 源码编译、翻译与打包安装

QShell 基于 **C++17**、**Qt 6** 与 **CMake** 构建，所有核心第三方库（`libssh2`、`qtermwidget`、`ptyqt`、`lua`、`sol2`、`tree-sitter`、`utf8proc`）均已静态集成在 `third_party/` 目录中，无需手动单独拉取依赖子模块。

---

## 1. 获取源码与通用 CMake 选项

```bash
git clone https://github.com/qiushao/qshell.git
cd qshell
```

常用 CMake 配置变量：

| 变量 | 默认值 | 说明 |
| --- | --- | --- |
| `APP_VERSION` | `1.0.0` | 编译期注入的版本号宏，同时用于 CPack 产物命名 |
| `CMAKE_BUILD_TYPE` | — | 构建类型，发布构建建议设为 `Release` |
| `QSLOG_CLANG_TIDY_ENABLE` | `ON` | Linux 下默认启用 `clang-tidy` 静态分析（`third_party/` 与自动生成的翻译资源目标已显式豁免） |
| `QSHELL_BUNDLED_X11_DIR` | 空 | Windows 可选：包含已解压 `vcxsrv.exe` 的目录，编译后复制到 `<exe_dir>/x11` |
| `QSHELL_BUNDLED_X11_RUNTIME_DIR` | 空 | Windows 可选：包含 `7zr.exe` 与 `vcxsrv*.7z` 的便携目录，默认自动探测 `third_party/vcxsrv-runtime` 并复制到 `<exe_dir>/x11-runtime` |

所需 Qt 6 组件：`Core`、`Concurrent`、`Gui`、`Widgets`、`Network`、`SerialPort`、`Svg`、`LinguistTools`；构建阶段还会调用系统 `Python 3`（仅使用标准库，无需额外 pip 依赖）运行 `scripts/build-user-docs.py`，将 `docs/user/` 编译为离线静态 HTML 使用文档并随安装包一并分发。可选依赖 `ZLIB`（或 `Qt6::ZlibPrivate`），检测到时自动定义 `QSHELL_HAS_ZLIB` 以启用串口文件传输的 gzip 压缩加速。

---

## 2. Linux

### 2.1 Ubuntu 22.04 安装依赖

```bash
sudo apt install git cmake build-essential \
  qt6-base-dev libqt6serialport6-dev libqt6svg6-dev qt6-tools-dev qt6-tools-dev-tools \
  qt6-l10n-tools qt6-translations-l10n clang-tidy libgl1-mesa-dev libssl-dev zlib1g-dev xauth
```

### 2.2 本地编译与安装

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)" && sudo cmake --install build
```

请用普通用户编译，安装到系统目录时才使用 `sudo`。运行 `sudo make install` 可能以 root 身份重新生成文档和目标文件，导致后续普通用户编译时报权限错误。若只安装给当前用户，可将安装命令换成 `cmake --install build --prefix "$HOME/.local"`。

安装目标包括 `qshell` 和 `qsession`、桌面启动项、128×128 应用图标和离线文档。

### 2.3 一键编译并打包 DEB

```bash
./scripts/linux-build.sh [版本号]
```

不传版本号时自动取最新 git tag（无 tag 则回退为 `1.0.0`），构建完成后通过 CPack `DEB` 生成安装包（自动声明 Qt6 运行时依赖与推荐依赖 `xauth`）。

### 2.4 AppImage、RPM 与 Arch Linux 打包

各环境的依赖见 [Linux 工作流](../../.github/workflows/linux.yml)。在对应的 x86_64 系统上执行以下命令。

| 环境 | 命令 | 产物 |
| --- | --- | --- |
| Ubuntu 22.04 | `./scripts/appimage-build.sh build/qshell_1.2.3_amd64.deb` | 同目录下的 `.AppImage` |
| Fedora 45 | `./scripts/linux-build.sh 1.2.3 RPM` | `build-fedora/*.rpm` |
| Arch Linux（普通用户） | `./scripts/archlinux-build.sh` | 从当前提交生成 `build-archlinux/*.pkg.tar.zst` |

推送 `V1.2.3` 或 `v1.2.3` 格式的标签后，Linux 工作流将以上安装包和 DEB 上传到 GitHub Releases。Arch 脚本接收标签时会校验 GitHub 源码归档对应的提交，并额外生成含 `PKGBUILD` 和 `.SRCINFO` 的 `.src.tar.gz`。工作流不直接推送到 AUR。

---

## 3. macOS

### 3.1 环境准备

1. 安装 Xcode Command Line Tools：
   ```bash
   xcode-select --install
   ```
2. 通过 Homebrew 安装 CMake、Qt 6 与 OpenSSL 3：
   ```bash
   brew install cmake qt6 openssl@3
   export Qt6_DIR=$(brew --prefix qt6)
   ```
   > 常见 `Qt6_DIR` 路径：Apple Silicon 为 `/opt/homebrew/opt/qt`，Intel Mac 为 `/usr/local/opt/qt6`。

### 3.2 一键构建与 DMG 打包

```bash
./scripts/macos-build.sh
```

脚本会依次检查依赖、在缺少 `src/resources/images/qshell.icns` 时调用 `./scripts/macos-create-icon.sh`（使用 `sips` 和 `iconutil` 从 `qshell.png` 生成 16–1024px 图标集）、在 `build-macos/` 编译 Release 版本，并提示是否通过 CPack `DragNDrop`（UDZO 压缩）生成 `qshell-<version>-Darwin.dmg`。

### 3.3 手动构建与打包

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
cd build && cpack -G DragNDrop
```

### 3.4 可选：签名与公证（Notarization）

如需对外分发：

```bash
# 应用与镜像签名
codesign --force --deep --sign "Developer ID Application: YOUR_NAME" build/qshell.app
codesign --verify --verbose build/qshell.app
codesign --force --deep --sign "Developer ID Application: YOUR_NAME" build/qshell-*.dmg

# 公证与装订票据
xcrun notarytool submit build/qshell-*.dmg --keychain-profile "AC_PASSWORD" --wait
xcrun stapler staple build/qshell-*.dmg
```

---

## 4. Windows

### 4.1 环境准备

- **Visual Studio 2022**（含 C++ 桌面开发组件 / MSVC）
- **MSBuild 和 NuGet**：首次打包时，MSBuild 会从 NuGet 自动还原 WiX Toolset 和安装向导扩展，无需单独安装 WiX。`-BuildOnly` 跳过此步骤。
- **Qt 6 Online Installer**（MSVC 2022 64-bit 工具链，勾选 `Qt Serial Port`、`Qt SVG`、`Qt LinguistTools`），并将环境变量 `Qt6_DIR` 指向 Qt6 安装目录（例如 `C:\Qt\6.7.2\msvc2022_64`）。
- SSH 加密后端在 Windows 上自动切换为系统原生 **WinCNG**，无需外部 OpenSSL。

### 4.2 编译与打包脚本

在仓库根目录的 PowerShell 中执行：

```powershell
# 仅编译（不打包）
.\scripts\windows-build.ps1 -BuildOnly

# 编译并生成部署目录、MSI 安装包和便携 ZIP
.\scripts\windows-build.ps1 -Version "1.2.3"

# 可选：自定义便携 X11 运行时目录（默认自动使用 third_party/vcxsrv-runtime）
.\scripts\windows-build.ps1 -BundledX11RuntimeDir "C:\tools\vcxsrv-runtime"
```

脚本自动调用 `windeployqt` 收集 Qt DLL，并将离线文档、`x11-runtime/`（含 `7zr.exe` 与 `vcxsrv*.7z`）或 `x11/`（含 `vcxsrv.exe`）复制到部署目录（默认是 `deploy/`）。Release 打包时，若检测到 Visual Studio 的 x64 VC++ 运行库，脚本会将运行库 DLL 一并放入部署目录。两种发布包共用该目录的内容，输出到仓库根目录。

- `qshell-<version>-win64.msi`：面向所有用户安装，默认安装到 `Program Files\QShell`，并创建开始菜单快捷方式。
- `qshell-<version>-win64-portable.zip`：解压后直接运行 `qshell.exe`。

发布版本号使用 `主版本.次版本.修订号`（例如 `1.2.3`）。如带有预发布后缀，文件名会保留后缀，MSI 仅使用前三段数字判断升级顺序。

---

## 5. 界面翻译维护（i18n）

构建过程会使用 `Qt6::LinguistTools` 编译 `src/resources/i18n/qshell_{en,zh_CN,zh_TW}.ts`，并同时将 Qt 自身的 `qtbase_{en,zh_CN,zh_TW}.qm` 一并嵌入静态库 `qshell_i18n` 的 Qt 资源中，因此发布后**无需额外随包部署 `.qm` 文件**。

当你新增或修改了源码中的 `tr(...)` 界面文案后，运行以下命令提取并补齐三种语言：

```bash
lupdate src/ui src/core src/scriptengine src/main.cpp third_party/qtermwidget \
  -no-obsolete -locations none \
  -ts src/resources/i18n/qshell_en.ts \
      src/resources/i18n/qshell_zh_CN.ts \
      src/resources/i18n/qshell_zh_TW.ts
cmake --build build
```

翻译约定：

- 保留 `%1`、`%2` 等占位符、文件扩展名与协议标识。
- 用户自定义的会话名、分组名、命令、路径与终端输出不参与翻译。

---

## 6. 代码格式化与静态检查

- **统一格式化**：项目根目录提供 `.clang-format`（基于 LLVM 风格，4 空格缩进），修改代码后可执行：
  ```bash
  ./scripts/format.sh
  ```
- **静态分析与命名规范**：项目通过 `.clang-tidy` 强制执行命名规则：
  - 类名：`CamelCase`
  - 函数与局部变量：`camelBack`
  - 私有/保护成员变量：以 `_` 结尾（如 `mainWindow_`）
- 若需临时关闭 Linux 上的 `clang-tidy` 以加速迭代，可在配置时传入 `-DQSLOG_CLANG_TIDY_ENABLE=OFF`，提交前请务必重新开启并确保零告警通过。
