#include "LocalTerminal.h"

#include "core/RemoteFileAccess.h"
#include "iptyprocess.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QSharedPointer>
#include <QTemporaryDir>
#include <QtConcurrentRun>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#if defined(Q_OS_UNIX)
#include "QsessionProtocol.h"
#include <QLocalSocket>
#endif
#if defined(Q_OS_MACOS)
#include <libproc.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#elif defined(Q_OS_WIN)
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace {
constexpr qint64 editorLimit = 8 * 1024 * 1024;

std::filesystem::path toFilesystemPath(const QString &path) {
#if defined(Q_OS_WIN)
    return {path.toStdWString()};
#else
    return {QFile::encodeName(path).toStdString()};
#endif
}

QString fromFilesystemPath(const std::filesystem::path &path) {
#if defined(Q_OS_WIN)
    return QString::fromStdWString(path.native());
#else
    return QFile::decodeName(QByteArray::fromStdString(path.native()));
#endif
}

QString fsErrorString(const std::error_code &ec) {
    return QString::fromLocal8Bit(ec.message());
}

bool isRootLocalPath(const QByteArray &path) {
    if (path == "/") {
        return true;
    }
    return path.size() == 3 && std::isalpha(static_cast<unsigned char>(path.at(0))) != 0 &&
           path.at(1) == ':' && path.at(2) == '/';
}

QString copyLocalEntry(const QString &srcPath, const QString &destPath) {
    namespace fs = std::filesystem;
    const auto source = toFilesystemPath(srcPath);
    const auto destination = toFilesystemPath(destPath);
    const auto existsError = [&destPath]() {
        return QCoreApplication::translate("SftpFileJob", "Already exists: %1").arg(destPath);
    };
    const auto unsupported = [](const QString &path) {
        return QCoreApplication::translate("SftpFileJob", "Cannot copy this file type: %1").arg(path);
    };
    std::error_code ec;
    const auto failure = [&ec](const QString &path) {
        return QStringLiteral("%1: %2").arg(path, fsErrorString(ec));
    };
    if (fs::exists(fs::symlink_status(destination, ec))) return existsError();
    if (ec && ec != std::errc::no_such_file_or_directory) return failure(destPath);

    const auto status = fs::symlink_status(source, ec);
    if (ec) return failure(srcPath);
    if (fs::is_regular_file(status)) {
        QFile file(srcPath);
        if (!file.copy(destPath)) return QStringLiteral("%1: %2").arg(destPath, file.errorString());
        return {};
    }
    if (!fs::is_directory(status) || QFileInfo(srcPath).isJunction()) return unsupported(srcPath);

    // Check directory identity so aliases and case-insensitive paths cannot recurse into the copy.
    auto parent = fs::canonical(destination.parent_path(), ec);
    if (ec) return failure(destPath);
    while (true) {
        if (fs::equivalent(source, parent, ec)) {
            return QCoreApplication::translate("RemoteFileAccess", "Cannot copy directory into itself: %1").arg(srcPath);
        }
        if (ec) return failure(destPath);
        if (parent == parent.root_path()) break;
        parent = parent.parent_path();
    }

    // Publish the completed directory only after all entries have been copied.
    QTemporaryDir staging(QFileInfo(destPath).dir().filePath(QStringLiteral(".qshell-XXXXXX")));
    if (!staging.isValid()) return staging.errorString();
    const auto temp = toFilesystemPath(staging.filePath(QStringLiteral("contents")));
    if (!fs::create_directory(temp, ec)) return failure(destPath);
    fs::recursive_directory_iterator it(source, ec), end;
    while (!ec && it != end) {
        const auto &child = it->path();
        const auto target = temp / child.lexically_relative(source);
        const auto childStatus = it->symlink_status(ec);
        if (ec) return failure(fromFilesystemPath(child));
        if (fs::is_regular_file(childStatus)) {
            fs::copy_file(child, target, ec);
        } else if (fs::is_directory(childStatus) && !QFileInfo(fromFilesystemPath(child)).isJunction()) {
            fs::create_directory(target, ec);
        } else {
            return unsupported(fromFilesystemPath(child));
        }
        if (ec) return failure(fromFilesystemPath(child));
        it.increment(ec);
    }
    if (ec) return failure(srcPath);
    if (fs::exists(fs::symlink_status(destination, ec))) return existsError();
    if (ec && ec != std::errc::no_such_file_or_directory) return failure(destPath);
    fs::rename(temp, destination, ec);
    return ec ? failure(destPath) : QString();
}

struct TransferResult {
    RemoteFileError error = RemoteFileError::None;
    QString message;
    QByteArray contents;
    bool writable = false;
};

template<typename Result, typename Callback>
void onFinished(QObject *context, const QFuture<Result> &future, Callback callback) {
    auto *watcher = new QFutureWatcher<Result>(context);
    QObject::connect(watcher, &QFutureWatcherBase::finished, context, [watcher, callback] {
        watcher->deleteLater();
        callback(watcher->result());
    });
    watcher->setFuture(future);
}

class LocalFileAccess final : public RemoteFileAccess {
public:
    explicit LocalFileAccess(LocalTerminal *terminal) : RemoteFileAccess(terminal), terminal_(terminal) {}

    [[nodiscard]] bool isAvailable() const override { return terminal_->isConnect(); }
    [[nodiscard]] QByteArray initialRootPath() const override { return QDir::homePath().toUtf8(); }
    [[nodiscard]] qint64 maxEditorBytes() const override { return editorLimit; }
    [[nodiscard]] QObject *sessionIdentity() const override { return terminal_; }
    [[nodiscard]] bool supportsFullFileManagement() const override { return true; }
    [[nodiscard]] bool isLocalFileSystem() const override { return true; }
    [[nodiscard]] bool supportsVersionControl() const override { return true; }

    void executeVcsCommand(Vcs vcs,
                           const QByteArray &workingDirectory,
                           const QStringList &arguments,
                           QObject *context,
                           const std::function<void(const RemoteCommandResult &)> &callback) override {
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            RemoteCommandResult result;
            result.transportError = tr("Session is disconnected.");
            callback(result);
            return;
        }
        auto *process = new QProcess(this);
        if (!workingDirectory.isEmpty()) {
            process->setWorkingDirectory(QString::fromUtf8(workingDirectory));
        }
        const QString program = vcs == Vcs::Git ? QStringLiteral("git") : QStringLiteral("svn");
        QStringList fullArgs;
        if (vcs == Vcs::Git) {
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
            process->setProcessEnvironment(env);
            fullArgs = {QStringLiteral("-c"), QStringLiteral("core.quotepath=false")};
        } else {
            fullArgs = {QStringLiteral("--non-interactive")};
        }

        const QPointer<QObject> guard(context);
        const bool hasContext = context != nullptr;
        auto completed = QSharedPointer<bool>::create(false);
        auto finish = [process, guard, hasContext, completed, callback](const RemoteCommandResult &result) {
            if (*completed) {
                return;
            }
            *completed = true;
            process->deleteLater();
            if (!hasContext || !guard.isNull()) {
                callback(result);
            }
        };

        if (hasContext) {
            QObject::connect(context, &QObject::destroyed, process, [process, completed]() {
                if (!*completed && process->state() != QProcess::NotRunning) {
                    process->kill();
                }
            });
        }
        QObject::connect(process, &QProcess::finished, this,
                         [process, finish, program](int exitCode, QProcess::ExitStatus exitStatus) {
                             RemoteCommandResult result;
                             result.standardOutput = process->readAllStandardOutput();
                             result.standardError = process->readAllStandardError();
                             if (exitStatus == QProcess::NormalExit) {
                                 result.exitCode = exitCode;
                             } else {
                                 result.exitCode = -1;
                                 result.transportError = tr("%1 process terminated abnormally.").arg(program);
                             }
                             finish(result);
                         });
        QObject::connect(process, &QProcess::errorOccurred, this,
                         [process, finish, program](QProcess::ProcessError error) {
                             if (error == QProcess::FailedToStart) {
                                 RemoteCommandResult result;
                                 result.transportError = tr("Failed to start %1: %2").arg(program, process->errorString());
                                 finish(result);
                             }
                         });

        fullArgs.append(arguments);
        process->start(program, fullArgs);
    }

    void listDirectory(quint64 requestId, const QByteArray &path) override {
        struct Listing {
            QList<RemoteFileEntry> entries;
            QString error;
        };
        auto future = QtConcurrent::run([path] {
            Listing result;
            std::error_code error;
            std::filesystem::directory_iterator it(toFilesystemPath(QDir(QString::fromUtf8(path)).path()), error), end;
            for (; !error && it != end; it.increment(error)) {
                const QFileInfo info(fromFilesystemPath(it->path()));
                result.entries.append({info.fileName().toUtf8(), info.isDir()});
            }
            if (error) result.error = QString::fromLocal8Bit(error.message());
            return result;
        });
        onFinished(this, future, [this, requestId](const Listing &result) {
            emit directoryListed(requestId, result.entries, result.error);
        });
    }

    quint64 readFile(const QByteArray &path) override {
        return reportTransfer(QtConcurrent::run([path]() -> TransferResult {
            const QFileInfo info(QString::fromUtf8(path));
            if (!info.isFile()) return {RemoteFileError::NotRegularFile};
            if (info.size() > editorLimit) return {RemoteFileError::FileTooLarge};
            QFile file(info.filePath());
            if (!file.open(QIODevice::ReadOnly)) return {RemoteFileError::Other, file.errorString()};
            const auto contents = file.read(editorLimit + 1);
            if (file.error() != QFileDevice::NoError) return {RemoteFileError::Other, file.errorString()};
            if (contents.size() > editorLimit) return {RemoteFileError::FileTooLarge};
            return {RemoteFileError::None, {}, contents, info.isWritable()};
        }));
    }

    quint64 writeFile(const QByteArray &path, const QByteArray &contents) override {
        return reportTransfer(QtConcurrent::run([path, contents]() -> TransferResult {
            const QFileInfo info(QString::fromUtf8(path));
            if (!info.isFile()) return {RemoteFileError::NotRegularFile};
            if (contents.size() > editorLimit) return {RemoteFileError::FileTooLarge};
            QSaveFile file(info.filePath());
            if (!file.open(QIODevice::WriteOnly) || file.write(contents) != contents.size() || !file.commit())
                return {RemoteFileError::Other, file.errorString()};
            return {};
        }));
    }

    void inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback) override {
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("Session is disconnected."), {});
            return;
        }
        struct InspectResult {
            QString error;
            RemoteFileInfo info;
        };
        auto future = QtConcurrent::run([path]() -> InspectResult {
            InspectResult result;
            const QString pathText = QString::fromUtf8(path);
#if defined(Q_OS_WIN)
            std::error_code ec;
            const auto fsPath = toFilesystemPath(pathText);
            const auto status = std::filesystem::symlink_status(fsPath, ec);
            if (ec) {
                result.error = QStringLiteral("%1: %2").arg(pathText, fsErrorString(ec));
                return result;
            }
            result.info.hasType = true;
            if (std::filesystem::is_symlink(status)) {
                result.info.type = RemoteFileType::Symlink;
            } else if (std::filesystem::is_directory(status)) {
                result.info.type = RemoteFileType::Directory;
            } else if (std::filesystem::is_regular_file(status)) {
                result.info.type = RemoteFileType::File;
            } else {
                result.info.type = RemoteFileType::Other;
            }
            const QFileInfo fileInfo(pathText);
            if (result.info.type == RemoteFileType::File) {
                result.info.hasSize = true;
                result.info.size = static_cast<quint64>(std::max<qint64>(0, fileInfo.size()));
            }
            const QDateTime modified = fileInfo.lastModified();
            if (modified.isValid()) {
                result.info.hasModifiedTime = true;
                result.info.modifiedTimeSecs = modified.toSecsSinceEpoch();
            }
#else
            struct stat st {};
            const QByteArray nativePath = QFile::encodeName(pathText);
            if (::lstat(nativePath.constData(), &st) != 0) {
                const int err = errno;
                result.error = QStringLiteral("%1: %2").arg(pathText, QString::fromLocal8Bit(std::strerror(err)));
                return result;
            }
            result.info.hasType = true;
            if (S_ISDIR(st.st_mode)) {
                result.info.type = RemoteFileType::Directory;
            } else if (S_ISREG(st.st_mode)) {
                result.info.type = RemoteFileType::File;
            } else if (S_ISLNK(st.st_mode)) {
                result.info.type = RemoteFileType::Symlink;
            } else {
                result.info.type = RemoteFileType::Other;
            }
            result.info.hasPermissions = true;
            result.info.permissions = static_cast<quint32>(st.st_mode & 07777U);
            result.info.hasSize = true;
            result.info.size = static_cast<quint64>(std::max<off_t>(0, st.st_size));
            result.info.hasOwnerGroup = true;
            result.info.owner = QString::number(st.st_uid);
            result.info.group = QString::number(st.st_gid);
            result.info.hasModifiedTime = true;
            result.info.modifiedTimeSecs = static_cast<qint64>(st.st_mtime);
#endif
            return result;
        });
        onFinished(context != nullptr ? context : this, future, [callback](const InspectResult &result) {
            callback(result.error, result.info);
        });
    }

    void createDirectory(const QByteArray &path, QObject *context, const FileOperationCallback &callback) override {
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("Session is disconnected."));
            return;
        }
        auto future = QtConcurrent::run([path]() -> QString {
            const QString pathText = QString::fromUtf8(path);
            const auto fsPath = toFilesystemPath(pathText);
            std::error_code ec;
            const auto existing = std::filesystem::symlink_status(fsPath, ec);
            if (!ec && std::filesystem::exists(existing)) {
                return QCoreApplication::translate("SftpFileJob", "Already exists: %1").arg(pathText);
            }
            ec.clear();
            if (!std::filesystem::create_directory(fsPath, ec) || ec) {
                return QStringLiteral("%1: %2").arg(pathText, fsErrorString(ec));
            }
            return {};
        });
        onFinished(context != nullptr ? context : this, future, callback);
    }

    void createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback) override {
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("Session is disconnected."));
            return;
        }
        auto future = QtConcurrent::run([path]() -> QString {
            const QString pathText = QString::fromUtf8(path);
            const auto fsPath = toFilesystemPath(pathText);
            std::error_code ec;
            const auto existing = std::filesystem::symlink_status(fsPath, ec);
            if (!ec && std::filesystem::exists(existing)) {
                return QCoreApplication::translate("SftpFileJob", "Already exists: %1").arg(pathText);
            }
            QFile file(pathText);
            if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
                return QStringLiteral("%1: %2").arg(pathText, file.errorString());
            }
            return {};
        });
        onFinished(context != nullptr ? context : this, future, callback);
    }

    void renamePath(const QByteArray &path,
                    const QByteArray &destination,
                    QObject *context,
                    const FileOperationCallback &callback) override {
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("Session is disconnected."));
            return;
        }
        auto future = QtConcurrent::run([path, destination]() -> QString {
            const QString srcText = QString::fromUtf8(path);
            const QString dstText = QString::fromUtf8(destination);
            const auto srcFs = toFilesystemPath(srcText);
            const auto dstFs = toFilesystemPath(dstText);
            std::error_code ec;
            const auto dstStatus = std::filesystem::symlink_status(dstFs, ec);
            if (!ec && std::filesystem::exists(dstStatus)) {
                return QCoreApplication::translate("SftpFileJob", "Already exists: %1").arg(dstText);
            }
            ec.clear();
            std::filesystem::rename(srcFs, dstFs, ec);
            if (ec) {
                return QStringLiteral("%1: %2").arg(dstText, fsErrorString(ec));
            }
            return {};
        });
        onFinished(context != nullptr ? context : this, future, callback);
    }

    void deletePaths(const QList<QByteArray> &paths,
                     QObject *context,
                     const TransferProgressCallback &onProgress,
                     const FileOperationCallback &callback) override {
        Q_UNUSED(onProgress);
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("Session is disconnected."));
            return;
        }
        auto future = QtConcurrent::run([paths]() -> QString {
            for (const QByteArray &path : paths) {
                const QString pathText = QString::fromUtf8(path);
                if (isRootLocalPath(path)) {
                    return QCoreApplication::translate("RemoteFileAccess", "Cannot delete root directory: %1").arg(pathText);
                }
                const auto fsPath = toFilesystemPath(pathText);
                std::error_code ec;
                const auto status = std::filesystem::symlink_status(fsPath, ec);
                if (ec) {
                    return QStringLiteral("%1: %2").arg(pathText, fsErrorString(ec));
                }
                if (std::filesystem::is_directory(status) && !std::filesystem::is_symlink(status)) {
                    std::filesystem::remove_all(fsPath, ec);
                } else {
                    std::filesystem::remove(fsPath, ec);
                }
                if (ec) {
                    return QStringLiteral("%1: %2").arg(pathText, fsErrorString(ec));
                }
            }
            return {};
        });
        onFinished(context != nullptr ? context : this, future, callback);
    }

    void downloadPaths(const QList<RemoteFileTransferItem> &items,
                       QObject *context,
                       const TransferProgressCallback &onProgress,
                       const FileOperationCallback &callback) override {
        Q_UNUSED(onProgress);
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("Session is disconnected."));
            return;
        }
        auto future = QtConcurrent::run([items]() -> QString {
            for (const auto &item : items) {
                auto error = copyLocalEntry(QString::fromUtf8(item.remotePath), item.localPath);
                if (!error.isEmpty()) return error;
            }
            return {};
        });
        onFinished(context != nullptr ? context : this, future, callback);
    }

    void uploadPaths(const QList<RemoteFileTransferItem> &items,
                     QObject *context,
                     const TransferProgressCallback &onProgress,
                     const FileOperationCallback &callback) override {
        Q_UNUSED(onProgress);
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("Session is disconnected."));
            return;
        }
        auto future = QtConcurrent::run([items]() -> QString {
            for (const auto &item : items) {
                auto error = copyLocalEntry(item.localPath, QString::fromUtf8(item.remotePath));
                if (!error.isEmpty()) return error;
            }
            return {};
        });
        onFinished(context != nullptr ? context : this, future, callback);
    }

private:
    quint64 reportTransfer(const QFuture<TransferResult> &future) {
        const auto id = ++nextRequest_;
        onFinished(this, future, [this, id](const TransferResult &result) {
            emit fileTransferred(id, result.contents, result.error, result.message, result.writable);
        });
        return id;
    }

    LocalTerminal *terminal_;
    quint64 nextRequest_ = 0;
};

#if defined(Q_OS_LINUX)
qint64 readLinuxForegroundPid(const qint64 shellPid) {
    QFile statFile(QStringLiteral("/proc/%1/stat").arg(shellPid));
    if (!statFile.open(QIODevice::ReadOnly)) {
        return 0;
    }
    const QByteArray statLine = statFile.readAll();
    const qsizetype closeParen = statLine.lastIndexOf(')');
    if (closeParen < 0) {
        return 0;
    }
    const QList<QByteArray> fields = statLine.mid(closeParen + 1).simplified().split(' ');
    if (fields.size() <= 5) {
        return 0;
    }
    bool ok = false;
    const qint64 tpgid = fields.at(5).toLongLong(&ok);
    return (ok && tpgid > 0) ? tpgid : 0;
}

QByteArray readLinuxProcessCwd(const qint64 pid) {
    if (pid <= 0) {
        return {};
    }
    std::error_code ec;
    const auto linkPath = std::filesystem::path("/proc") / std::to_string(pid) / "cwd";
    const auto target = std::filesystem::read_symlink(linkPath, ec);
    if (ec || target.empty()) {
        return {};
    }
    if (!std::filesystem::is_directory(target, ec) || ec) {
        return {};
    }
    const QByteArray path(target.c_str());
    return path.startsWith('/') ? path : QByteArray();
}
#elif defined(Q_OS_MACOS)
QByteArray readMacProcessCwd(const pid_t pid) {
    if (pid <= 0) {
        return {};
    }
    proc_vnodepathinfo vpi{};
    const int size = proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &vpi, static_cast<int>(sizeof(vpi)));
    if (size != static_cast<int>(sizeof(vpi))) {
        return {};
    }
    const QByteArray path(vpi.pvi_cdir.vip_path);
    return path.startsWith('/') ? path : QByteArray();
}
#elif defined(Q_OS_WIN)
QByteArray normalizeWindowsDirectory(const QString &raw) {
    QString path = QDir::cleanPath(QDir::fromNativeSeparators(raw.trimmed()));
    if (path.size() >= 2 && path.at(1) == QLatin1Char(':')) {
        path[0] = path.at(0).toUpper();
    }
    if (path.isEmpty() || !QFileInfo(path).isDir()) {
        return {};
    }
    return path.toUtf8();
}

qint64 deepestChildPid(const IPtyProcess::pidTree_t &root) {
    const IPtyProcess::pidTree_t *current = &root;
    while (!current->children.isEmpty()) {
        current = &current->children.constLast();
    }
    return current->pidInfo.pid;
}

QByteArray readWindowsProcessCwd(const qint64 pid) {
    if (pid <= 0) {
        return {};
    }
    struct ProcessBasicInformation {
        void *reserved1;
        void *pebBaseAddress;
        void *reserved2[2];
        ULONG_PTR uniqueProcessId;
        void *reserved3;
    };
    struct UnicodeString {
        USHORT length;
        USHORT maximumLength;
        PWSTR buffer;
    };
    using NtQueryInformationProcessFn = LONG(NTAPI *)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) {
        return {};
    }
    auto *ntQuery = reinterpret_cast<NtQueryInformationProcessFn>(
            GetProcAddress(ntdll, "NtQueryInformationProcess"));
    if (ntQuery == nullptr) {
        return {};
    }
    const HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE,
                                       static_cast<DWORD>(pid));
    if (process == nullptr) {
        return {};
    }
    ProcessBasicInformation pbi{};
    ULONG returnedLength = 0;
    QByteArray result;
    if (ntQuery(process, 0, &pbi, sizeof(pbi), &returnedLength) == 0 && pbi.pebBaseAddress != nullptr) {
#if defined(_WIN64)
        constexpr uintptr_t pebProcessParametersOffset = 0x20;
        constexpr uintptr_t paramsCurrentDirOffset = 0x38;
#else
        constexpr uintptr_t pebProcessParametersOffset = 0x10;
        constexpr uintptr_t paramsCurrentDirOffset = 0x24;
#endif
        void *processParameters = nullptr;
        SIZE_T bytesRead = 0;
        if (ReadProcessMemory(process,
                              reinterpret_cast<const char *>(pbi.pebBaseAddress) + pebProcessParametersOffset,
                              &processParameters, sizeof(processParameters), &bytesRead) &&
            bytesRead == sizeof(processParameters) && processParameters != nullptr) {
            UnicodeString dosPath{};
            if (ReadProcessMemory(process,
                                  reinterpret_cast<const char *>(processParameters) + paramsCurrentDirOffset,
                                  &dosPath, sizeof(dosPath), &bytesRead) &&
                bytesRead == sizeof(dosPath) && dosPath.buffer != nullptr &&
                dosPath.length > 0 && dosPath.length <= 32768) {
                QString buffer(static_cast<qsizetype>(dosPath.length / sizeof(wchar_t)), Qt::Uninitialized);
                if (ReadProcessMemory(process, dosPath.buffer, buffer.data(), dosPath.length, &bytesRead) &&
                    bytesRead == dosPath.length) {
                    result = normalizeWindowsDirectory(buffer);
                }
            }
        }
    }
    CloseHandle(process);
    return result;
}

QByteArray readPowerShellPromptCwd(const QTermWidget *terminal) {
    auto extractFromLine = [](const QString &line) -> QByteArray {
        const QString trimmed = line.trimmed();
        if (!trimmed.startsWith(QStringLiteral("PS "))) {
            return {};
        }
        const qsizetype gt = trimmed.indexOf(QLatin1Char('>'), 3);
        if (gt <= 3) {
            return {};
        }
        return normalizeWindowsDirectory(trimmed.mid(3, gt - 3));
    };
    QByteArray cwd = extractFromLine(terminal->getLastLine());
    if (!cwd.isEmpty()) {
        return cwd;
    }
    const QStringList lines = terminal->getScreenText().split(QLatin1Char('\n'));
    for (qsizetype i = lines.size() - 1; i >= 0; --i) {
        if (lines.at(i).trimmed().isEmpty()) {
            continue;
        }
        return extractFromLine(lines.at(i));
    }
    return {};
}
#endif
}

LocalTerminal::LocalTerminal(const SessionData &session, QWidget *parent)
    : BaseTerminal(parent), fileAccess_(new LocalFileAccess(this)) {
    sessionData_ = session;
}

LocalTerminal::~LocalTerminal() = default;

void LocalTerminal::connect() {
    startLocalShell();
    emit fileAccess_->availabilityChanged();
}

void LocalTerminal::disconnect() {
#if defined(Q_OS_UNIX)
    if (qsession_) {
        QObject::disconnect(qsession_, nullptr, this, nullptr);
        QObject::disconnect(this, nullptr, qsession_, nullptr);
        qsession_->disconnectFromServer();
        qsession_->deleteLater();
        qsession_ = nullptr;
        qsessionShellPid_ = 0;
    }
#endif
    if (localShell_) {
        delete localShell_;
        localShell_ = nullptr;
    }
    connect_ = false;
    emit fileAccess_->availabilityChanged();
}

#if defined(Q_OS_WIN)
QByteArray LocalTerminal::changeDirectoryCommand(const QByteArray &directory) const {
    QByteArray quoted = QDir::toNativeSeparators(QString::fromUtf8(directory)).toUtf8();
    quoted.replace("'", "''");
    return "Set-Location -LiteralPath '" + quoted + "'\r";
}
#endif

bool LocalTerminal::canQueryWorkingDirectory() const {
#if defined(Q_OS_UNIX)
    if (qsession_) return qsessionShellPid_ > 0;
#endif
    return isConnect() && localShell_ != nullptr && localShell_->pid() > 0;
}

void LocalTerminal::requestWorkingDirectory() {
    if (!canQueryWorkingDirectory()) {
        emit workingDirectoryResolved({});
        return;
    }
#if defined(Q_OS_UNIX)
    const qint64 shellPid = qsession_ ? qsessionShellPid_ : localShell_->pid();
#else
    const qint64 shellPid = localShell_->pid();
#endif
    QByteArray cwd;
#if defined(Q_OS_LINUX)
    const qint64 fgPid = readLinuxForegroundPid(shellPid);
    cwd = readLinuxProcessCwd(fgPid);
    if (cwd.isEmpty()) {
        cwd = readLinuxProcessCwd(shellPid);
    }
#elif defined(Q_OS_MACOS)
    pid_t fgPid = 0;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(shellPid)};
    kinfo_proc kp{};
    size_t len = sizeof(kp);
    if (sysctl(mib, 4, &kp, &len, nullptr, 0) == 0 && len == sizeof(kp) && kp.kp_eproc.e_tpgid > 0) {
        fgPid = kp.kp_eproc.e_tpgid;
    }
    cwd = readMacProcessCwd(fgPid);
    if (cwd.isEmpty()) {
        cwd = readMacProcessCwd(static_cast<pid_t>(shellPid));
    }
#elif defined(Q_OS_WIN)
    const auto tree = localShell_->processInfoTree();
    const qint64 childPid = deepestChildPid(tree);
    if (childPid > 0 && childPid != shellPid) {
        cwd = readWindowsProcessCwd(childPid);
    }
    if (cwd.isEmpty()) {
        cwd = readPowerShellPromptCwd(this);
    }
    if (cwd.isEmpty()) {
        cwd = readWindowsProcessCwd(shellPid);
    }
#endif
    emit workingDirectoryResolved(cwd);
}

void LocalTerminal::writeToBackend(const QByteArray &data) {
    if (localShell_) {
        localShell_->write(data);
    }
#if defined(Q_OS_UNIX)
    if (qsession_) {
        for (qsizetype offset = 0; offset < data.size();) {
            const auto count = std::min<qsizetype>(data.size() - offset, QsessionProtocol::kMaxMessageBytes);
            const auto msg = QsessionProtocol::message(QsessionProtocol::MsgData, data.constData() + offset,
                                                       static_cast<uint32_t>(count));
            qsession_->write(msg.data(), static_cast<qint64>(msg.size()));
            offset += count;
        }
    }
#endif
}
