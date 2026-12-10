#include "core/GzipCodec.h"
#include "core/RemoteFileAccess.h"
#include "core/SerialFileAccess.h"
#include "ui/session/CollapsibleDockWidget.h"
#include "ui/session/SftpFileTree.h"
#include "ui/session/SftpTextEditor.h"
#include "ui/terminal/SerialTerminal.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QToolButton>
#include <QTreeWidget>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <pty.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <functional>

namespace {

void require(const bool ok, const QString &message) {
    if (!ok) {
        qFatal("FAIL: %s", qPrintable(message));
    }
}

template<typename Predicate>
void waitFor(Predicate ready, const QString &message, const int timeoutMs = 15000) {
    QDeadlineTimer deadline(timeoutMs);
    while (!ready()) {
        require(!deadline.hasExpired(), message);
        QApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
}

void writeAll(const int fd, const QByteArray &data) {
    qsizetype offset = 0;
    while (offset < data.size()) {
        const ssize_t n = ::write(fd, data.constData() + offset, static_cast<size_t>(data.size() - offset));
        if (n > 0) {
            offset += n;
        } else if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
            QThread::msleep(1);
        } else {
            break;
        }
    }
}

QByteArray readDiskFile(const QString &path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), QStringLiteral("Cannot open disk file: %1").arg(path));
    return file.readAll();
}

void writeDiskFile(const QString &path, const QByteArray &data, const mode_t mode = 0644) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
            QStringLiteral("Cannot write disk file: %1").arg(path));
    require(file.write(data) == data.size(), QStringLiteral("Short write to disk file: %1").arg(path));
    file.close();
    require(::chmod(path.toUtf8().constData(), mode) == 0, QStringLiteral("chmod failed on %1").arg(path));
}

QString createToolBinDir(QTemporaryDir &dir, const QStringList &tools) {
    require(dir.isValid(), QStringLiteral("Cannot create temp bin dir"));
    for (const QString &tool: tools) {
        const QString source = QStandardPaths::findExecutable(tool);
        require(!source.isEmpty(), QStringLiteral("Required system tool not found: %1").arg(tool));
        const QString linkPath = dir.filePath(tool);
        require(::symlink(source.toUtf8().constData(), linkPath.toUtf8().constData()) == 0,
                QStringLiteral("Failed to symlink tool: %1").arg(tool));
    }
    return dir.path();
}

QString createBusyboxOnlyBinDir(QTemporaryDir &dir) {
    require(dir.isValid(), QStringLiteral("Cannot create busybox temp dir"));
    const QString bb = QStandardPaths::findExecutable(QStringLiteral("busybox"));
    require(!bb.isEmpty(), QStringLiteral("busybox not found"));
    require(::symlink(bb.toUtf8().constData(), dir.filePath(QStringLiteral("busybox")).toUtf8().constData()) == 0,
            QStringLiteral("Failed to symlink busybox"));
    require(::symlink(bb.toUtf8().constData(), dir.filePath(QStringLiteral("sh")).toUtf8().constData()) == 0,
            QStringLiteral("Failed to symlink sh -> busybox"));
    return dir.path();
}

class PtySerialTerminal : public SerialTerminal {
public:
    explicit PtySerialTerminal(const SessionData &session, QWidget *parent = nullptr)
        : SerialTerminal(session, parent) {}

    ~PtySerialTerminal() override {
        hide();
        stopPty();
    }

    void startShell(const QString &pathEnv,
                    const bool enableOnlcr = false,
                    const bool enableEcho = true,
                    const QString &program = QStringLiteral("/bin/sh"),
                    const QStringList &args = {}) {
        stopPty();
        int masterFd = -1;
        int slaveFd = -1;
        require(::openpty(&masterFd, &slaveFd, nullptr, nullptr, nullptr) == 0,
                QStringLiteral("openpty failed"));

        struct termios tio {};
        require(::tcgetattr(slaveFd, &tio) == 0, QStringLiteral("tcgetattr failed"));
        if (enableOnlcr) {
            tio.c_oflag |= (OPOST | ONLCR);
        } else {
            tio.c_oflag &= static_cast<tcflag_t>(~(OPOST | ONLCR));
        }
        if (enableEcho) {
            tio.c_lflag |= ECHO;
        } else {
            tio.c_lflag &= static_cast<tcflag_t>(~ECHO);
        }
        tio.c_iflag &= static_cast<tcflag_t>(~(IXON | IXOFF));
        require(::tcsetattr(slaveFd, TCSANOW, &tio) == 0, QStringLiteral("tcsetattr failed"));

        const pid_t pid = ::fork();
        require(pid >= 0, QStringLiteral("fork failed"));
        if (pid == 0) {
            ::close(masterFd);
            ::setsid();
            ::ioctl(slaveFd, TIOCSCTTY, 0);
            ::dup2(slaveFd, STDIN_FILENO);
            ::dup2(slaveFd, STDOUT_FILENO);
            ::dup2(slaveFd, STDERR_FILENO);
            if (slaveFd > STDERR_FILENO) {
                ::close(slaveFd);
            }
            ::setenv("PATH", pathEnv.toUtf8().constData(), 1);
            ::setenv("PS1", "$ ", 1);
            ::setenv("TERM", "dumb", 1);
            QList<QByteArray> argvBytes;
            argvBytes.append(program.toUtf8());
            for (const QString &arg: args) {
                argvBytes.append(arg.toUtf8());
            }
            std::vector<char *> argv;
            argv.reserve(static_cast<size_t>(argvBytes.size()) + 1);
            for (QByteArray &item: argvBytes) {
                argv.push_back(item.data());
            }
            argv.push_back(nullptr);
            ::execv(program.toUtf8().constData(), argv.data());
            ::_exit(127);
        }

        ::close(slaveFd);
        const int flags = ::fcntl(masterFd, F_GETFL, 0);
        ::fcntl(masterFd, F_SETFL, flags | O_NONBLOCK);
        masterFd_ = masterFd;
        childPid_ = pid;

        notifier_ = new QSocketNotifier(masterFd_, QSocketNotifier::Read, this);
        QObject::connect(notifier_, &QSocketNotifier::activated, this, [this]() {
            readFromPty();
        });

        connect_ = true;
        if (serialFileAccess() != nullptr) {
            serialFileAccess()->notifyConnectionChanged(true);
        }
        // Let the shell initialize and settle at prompt without sending any command.
        QThread::msleep(60);
        QApplication::processEvents(QEventLoop::AllEvents, 50);
    }

    void simulateDisconnect() {
        connect_ = false;
        if (serialFileAccess() != nullptr) {
            serialFileAccess()->notifyConnectionChanged(false);
        }
        stopPty();
    }

    void stopPty() {
        if (notifier_ != nullptr) {
            notifier_->setEnabled(false);
            delete notifier_;
            notifier_ = nullptr;
        }
        if (masterFd_ >= 0) {
            ::close(masterFd_);
            masterFd_ = -1;
        }
        if (childPid_ > 0) {
            ::kill(childPid_, SIGKILL);
            ::waitpid(childPid_, nullptr, 0);
            childPid_ = -1;
        }
    }

    void injectInbound(const QByteArray &data) {
        receiveBackendData(data);
    }

    std::function<bool(const QByteArray &)> onOutgoingHook;
    std::function<void(const QByteArray &)> onIncomingHook;
    QByteArray allSent;

protected:
    void writeToBackend(const QByteArray &data) override {
        allSent.append(data);
        if (onOutgoingHook && !onOutgoingHook(data)) {
            return;
        }
        if (masterFd_ >= 0 && !data.isEmpty()) {
            writeAll(masterFd_, data);
        }
    }

private:
    void readFromPty() {
        if (masterFd_ < 0) {
            return;
        }
        char buf[8192];
        while (masterFd_ >= 0) {
            const ssize_t n = ::read(masterFd_, buf, sizeof(buf));
            if (n > 0) {
                const QByteArray chunk(buf, static_cast<qsizetype>(n));
                if (onIncomingHook) {
                    onIncomingHook(chunk);
                }
                if (masterFd_ < 0) {
                    return;
                }
                receiveBackendData(chunk);
            } else {
                break;
            }
        }
    }

    int masterFd_ = -1;
    pid_t childPid_ = -1;
    QSocketNotifier *notifier_ = nullptr;
};

SessionData makeSerialSession(const QString &name,
                              const SerialDataMode mode = SerialDataMode::Text,
                              const int baudRate = 115200) {
    SessionData s;
    s.id = name;
    s.name = name;
    s.protocolType = ProtocolType::Serial;
    s.serialConfig.portName = QStringLiteral("/dev/null");
    s.serialConfig.baudRate = baudRate;
    s.serialConfig.dataMode = mode;
    return s;
}

struct ListResult {
    bool done = false;
    QList<RemoteFileEntry> entries;
    QString error;
};

ListResult syncList(RemoteFileAccess *access, const QByteArray &path, const quint64 reqId = 1) {
    ListResult res;
    auto conn = QObject::connect(
            access, &RemoteFileAccess::directoryListed,
            [&res, reqId](const quint64 id, const QList<RemoteFileEntry> &entries, const QString &error, int) {
                if (id == reqId) {
                    res.entries = entries;
                    res.error = error;
                    res.done = true;
                }
            });
    access->listDirectory(reqId, path);
    waitFor([&res]() { return res.done; }, QStringLiteral("listDirectory timed out for %1").arg(QString::fromUtf8(path)));
    QObject::disconnect(conn);
    return res;
}

struct FileResult {
    bool done = false;
    QByteArray data;
    RemoteFileError errorCode = RemoteFileError::None;
    QString errorMessage;
    bool writable = false;
};

FileResult syncRead(RemoteFileAccess *access, const QByteArray &path, const int timeoutMs = 20000) {
    FileResult res;
    quint64 reqId = 0;
    auto conn = QObject::connect(
            access, &RemoteFileAccess::fileTransferred,
            [&res, &reqId](const quint64 id, const QByteArray &data, const RemoteFileError code,
                           const QString &msg, const bool writable) {
                if (id == reqId) {
                    res.data = data;
                    res.errorCode = code;
                    res.errorMessage = msg;
                    res.writable = writable;
                    res.done = true;
                }
            });
    reqId = access->readFile(path);
    waitFor([&res]() { return res.done; }, QStringLiteral("readFile timed out for %1").arg(QString::fromUtf8(path)), timeoutMs);
    QObject::disconnect(conn);
    return res;
}

FileResult syncWrite(RemoteFileAccess *access, const QByteArray &path, const QByteArray &contents, const int timeoutMs = 25000) {
    FileResult res;
    quint64 reqId = 0;
    auto conn = QObject::connect(
            access, &RemoteFileAccess::fileTransferred,
            [&res, &reqId](const quint64 id, const QByteArray &data, const RemoteFileError code,
                           const QString &msg, const bool writable) {
                if (id == reqId) {
                    res.data = data;
                    res.errorCode = code;
                    res.errorMessage = msg;
                    res.writable = writable;
                    res.done = true;
                }
            });
    reqId = access->writeFile(path, contents);
    waitFor([&res]() { return res.done; }, QStringLiteral("writeFile timed out for %1").arg(QString::fromUtf8(path)), timeoutMs);
    QObject::disconnect(conn);
    return res;
}

QAbstractButton *findButtonByText(QWidget *widget, const QString &text) {
    for (auto *btn: widget->findChildren<QAbstractButton *>()) {
        if (btn->text() == text) {
            return btn;
        }
    }
    qFatal("Cannot find button: %s", qPrintable(text));
}

void testGzipCodec() {
    require(GzipCodec::isAvailable(), QStringLiteral("GzipCodec must be available on Linux"));
    const QByteArray sample = QByteArray("hello serial gzip world\n").repeated(1024);
    QByteArray gz;
    require(GzipCodec::compress(sample, &gz), QStringLiteral("Gzip compress failed"));
    require(gz.size() < sample.size(), QStringLiteral("Gzip did not shrink compressible input"));
    QByteArray plain;
    bool exceeded = false;
    require(GzipCodec::decompress(gz, sample.size(), &plain, &exceeded) && !exceeded && plain == sample,
            QStringLiteral("Gzip round-trip failed"));
    require(!GzipCodec::decompress(gz, sample.size() - 1, &plain, &exceeded) && exceeded,
            QStringLiteral("Gzip decompress did not enforce maxOutputBytes"));
}

void testLazyProbeAndSidebarAndBinaryMode() {
    QTemporaryDir workDir;
    require(workDir.isValid(), QStringLiteral("workDir invalid"));
    writeDiskFile(workDir.filePath(QStringLiteral("hello.txt")), "hello\n");
    writeDiskFile(workDir.filePath(QStringLiteral(".hidden")), "secret\n");

    auto *dummySessionTree = new QWidget;
    CollapsibleDockWidget dock(dummySessionTree);
    auto *filesBtn = findButtonByText(dock.titleBarWidget(), QStringLiteral("Files"));

    // Binary serial must disable Files and never send commands.
    PtySerialTerminal binTerm(makeSerialSession(QStringLiteral("bin-serial"), SerialDataMode::Bin));
    binTerm.startShell(QStringLiteral("/usr/bin:/bin"));
    dock.setTerminal(&binTerm);
    require(!filesBtn->isEnabled(), QStringLiteral("Binary serial must keep Files button disabled"));
    require(binTerm.allSent.isEmpty(), QStringLiteral("Binary serial must not send probe commands"));

    // Connected text serial enables Files, but MUST NOT send commands until clicked!
    PtySerialTerminal textTerm(makeSerialSession(QStringLiteral("text-serial"), SerialDataMode::Text));
    textTerm.startShell(QStringLiteral("/usr/bin:/bin"));
    dock.setTerminal(&textTerm);
    QApplication::processEvents();
    require(filesBtn->isEnabled(), QStringLiteral("Connected text serial must enable Files button"));
    require(textTerm.allSent.isEmpty(), QStringLiteral("Connecting text serial must not send probe commands"));

    // Switching sessions must not trigger probe either.
    dock.setTerminal(&binTerm);
    dock.setTerminal(&textTerm);
    QApplication::processEvents();
    require(textTerm.allSent.isEmpty(), QStringLiteral("Switching sessions must not trigger probe"));

    // First click on Files triggers probe and lists '/'.
    filesBtn->click();
    auto *fileTree = dock.findChild<SftpFileTree *>();
    require(fileTree != nullptr, QStringLiteral("SftpFileTree missing for serial session"));
    auto *treeWidget = fileTree->findChild<QTreeWidget *>();
    waitFor([treeWidget]() {
        auto *root = treeWidget->topLevelItem(0);
        return root != nullptr && root->childCount() > 0;
    },
            QStringLiteral("Clicking Files did not list root '/'"));
    require(!textTerm.allSent.isEmpty(), QStringLiteral("Clicking Files should have probed device"));

    // Context menu on serial tree must ONLY contain Refresh and Show hidden files.
    treeWidget->customContextMenuRequested(QPoint(5, 5));
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    require(menu != nullptr, QStringLiteral("Serial file context menu did not open"));
    QStringList actionTexts;
    for (QAction *act: menu->actions()) {
        if (!act->isSeparator()) {
            actionTexts.append(act->text());
        }
    }
    menu->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(actionTexts == QStringList({QStringLiteral("Refresh"), QStringLiteral("Show hidden files")}),
            QStringLiteral("Serial sidebar menu has unexpected actions: %1").arg(actionTexts.join(", ")));
}

void testProbeTimeoutWithoutInterruptingForeground() {
    PtySerialTerminal term(makeSerialSession(QStringLiteral("busy-foreground")));
    // Run `cat` (foreground program that echoes input back via PTY, NOT a shell!).
    term.startShell(QStringLiteral("/usr/bin:/bin"), false, true, QStringLiteral("/bin/cat"));
    term.serialFileAccess()->setTimeoutScaleForTesting(0.15);

    const ListResult res = syncList(term.remoteFileAccess(), QByteArrayLiteral("/"));
    require(!res.error.isEmpty(), QStringLiteral("Foreground app must not pass shell probe"));
    require(!term.allSent.contains('\x03'), QStringLiteral("Probe timeout must NOT send Ctrl+C to foreground app"));
}

void testBase64OdCatPrintfAndOnlcr() {
    QTemporaryDir workDir;
    require(workDir.isValid(), QStringLiteral("workDir invalid"));

    const QByteArray specialContent = "line1\r\nline2\n中文'\"\\0101\\no-final-nl";
    const QString specialPath = workDir.filePath(QStringLiteral("a'b\"c\\d 中文.txt"));
    const QString newlineNamePath = workDir.filePath(QStringLiteral("row1\nrow2.txt"));
    writeDiskFile(specialPath, specialContent, 0640);
    writeDiskFile(newlineNamePath, "newline filename content", 0644);

    // 1. Base64 path (no sz, no rz, no gzip)
    {
        QTemporaryDir binDir;
        const QString pathEnv = createToolBinDir(
                binDir, {"sh", "printf", "base64", "od", "cat", "wc", "mv", "rm", "chmod", "mkdir", "ls", "stat", "readlink", "sha256sum"});
        PtySerialTerminal term(makeSerialSession(QStringLiteral("base64-only")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);

        const ListResult list = syncList(term.remoteFileAccess(), workDir.path().toUtf8());
        require(list.error.isEmpty(), QStringLiteral("Base64 list failed: %1").arg(list.error));
        bool foundSpecial = false;
        bool foundNewline = false;
        for (const auto &entry: list.entries) {
            if (entry.name == QByteArray("a'b\"c\\d 中文.txt")) {
                foundSpecial = true;
            }
            if (entry.name == QByteArray("row1\nrow2.txt")) {
                foundNewline = true;
            }
        }
        require(foundSpecial && foundNewline, QStringLiteral("Base64 list missed special/newline filenames"));

        const FileResult readRes = syncRead(term.remoteFileAccess(), specialPath.toUtf8());
        require(readRes.errorCode == RemoteFileError::None && readRes.data == specialContent && readRes.writable,
                QStringLiteral("Base64 read mismatch"));
        require(term.serialFileAccess()->lastReadMethod() == QStringLiteral("base64"),
                QStringLiteral("Expected base64 read, got: %1").arg(term.serialFileAccess()->lastReadMethod()));

        const QByteArray updated = specialContent + "\nupdated via base64";
        const FileResult writeRes = syncWrite(term.remoteFileAccess(), specialPath.toUtf8(), updated);
        require(writeRes.errorCode == RemoteFileError::None,
                QStringLiteral("Base64 write failed: %1").arg(writeRes.errorMessage));
        require(term.serialFileAccess()->lastWriteMethod() == QStringLiteral("base64"),
                QStringLiteral("Expected base64 write, got: %1").arg(term.serialFileAccess()->lastWriteMethod()));
        require(readDiskFile(specialPath) == updated, QStringLiteral("Disk mismatch after base64 write"));
        struct stat st {};
        require(::stat(specialPath.toUtf8().constData(), &st) == 0 && (st.st_mode & 0777) == 0640,
                QStringLiteral("Mode not preserved after base64 write"));

        // Verify filename containing literal newline can be read & written byte-identically!
        const FileResult nlRead = syncRead(term.remoteFileAccess(), newlineNamePath.toUtf8());
        require(nlRead.errorCode == RemoteFileError::None && nlRead.data == "newline filename content",
                QStringLiteral("Newline filename read failed"));
        const FileResult nlWrite = syncWrite(term.remoteFileAccess(), newlineNamePath.toUtf8(), "nl-updated");
        require(nlWrite.errorCode == RemoteFileError::None && readDiskFile(newlineNamePath) == "nl-updated",
                QStringLiteral("Newline filename write failed"));
    }

    // 2. Minimal shell: NO sz, NO rz, NO base64, NO sha256sum, NO stat, NO readlink -> od + printf + od readback!
    {
        QTemporaryDir binDir;
        const QString pathEnv = createToolBinDir(
                binDir, {"sh", "printf", "od", "cat", "wc", "mv", "rm", "chmod", "mkdir", "ls"});
        PtySerialTerminal term(makeSerialSession(QStringLiteral("od-printf-minimal")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);

        const QString fpath = workDir.filePath(QStringLiteral("od_test.txt"));
        const QByteArray initial = "od initial\r\nline2\n\\0101 'quote' 中文";
        writeDiskFile(fpath, initial, 0750);

        const ListResult list = syncList(term.remoteFileAccess(), workDir.path().toUtf8());
        require(list.error.isEmpty() && !list.entries.isEmpty(),
                QStringLiteral("od list failed: %1").arg(list.error));

        const FileResult readRes = syncRead(term.remoteFileAccess(), fpath.toUtf8());
        require(readRes.errorCode == RemoteFileError::None && readRes.data == initial,
                QStringLiteral("od read mismatch"));
        require(term.serialFileAccess()->lastReadMethod() == QStringLiteral("od"),
                QStringLiteral("Expected od read, got: %1").arg(term.serialFileAccess()->lastReadMethod()));

        const QByteArray updated = "printf saved\nno-nl\r\n\\back\\slash'\"中文";
        const FileResult writeRes = syncWrite(term.remoteFileAccess(), fpath.toUtf8(), updated);
        require(writeRes.errorCode == RemoteFileError::None,
                QStringLiteral("printf write failed: %1").arg(writeRes.errorMessage));
        require(term.serialFileAccess()->lastWriteMethod() == QStringLiteral("printf"),
                QStringLiteral("Expected printf write, got: %1").arg(term.serialFileAccess()->lastWriteMethod()));
        require(readDiskFile(fpath) == updated, QStringLiteral("Disk mismatch after printf write"));
        struct stat st {};
        require(::stat(fpath.toUtf8().constData(), &st) == 0 && (st.st_mode & 0777) == 0750,
                QStringLiteral("Mode not preserved without stat (ls fallback)"));
    }

    // 3. Raw cat path (NO sz, NO rz, NO base64, NO od): transparent channel vs onlcr channel!
    {
        QTemporaryDir binDir;
        const QString pathEnv = createToolBinDir(
                binDir, {"sh", "printf", "cat", "wc", "mv", "rm", "chmod", "mkdir", "ls"});
        const QString fpath = workDir.filePath(QStringLiteral("cat_test.txt"));
        const QByteArray initial = "cat raw\nlf-only\r\ncrlf\n中文";
        writeDiskFile(fpath, initial, 0644);

        // 3a. Transparent 8-bit channel (-onlcr)
        PtySerialTerminal rawTerm(makeSerialSession(QStringLiteral("cat-transparent")));
        rawTerm.startShell(pathEnv, /*enableOnlcr=*/false, /*enableEcho=*/true);

        const ListResult list = syncList(rawTerm.remoteFileAccess(), workDir.path().toUtf8());
        require(list.error.isEmpty() && !list.entries.isEmpty(),
                QStringLiteral("raw list failed: %1").arg(list.error));
        require(rawTerm.serialFileAccess()->rawChannelState() == SerialFileAccess::RawChannelState::Transparent,
                QStringLiteral("Raw channel should be detected as transparent"));

        const FileResult readRes = syncRead(rawTerm.remoteFileAccess(), fpath.toUtf8());
        require(readRes.errorCode == RemoteFileError::None && readRes.data == initial,
                QStringLiteral("cat read mismatch: %1").arg(readRes.errorMessage));
        require(rawTerm.serialFileAccess()->lastReadMethod() == QStringLiteral("cat"),
                QStringLiteral("Expected cat read, got: %1").arg(rawTerm.serialFileAccess()->lastReadMethod()));

        const QByteArray updated = "updated via printf + cat readback\n";
        const FileResult writeRes = syncWrite(rawTerm.remoteFileAccess(), fpath.toUtf8(), updated);
        require(writeRes.errorCode == RemoteFileError::None && readDiskFile(fpath) == updated,
                QStringLiteral("printf+cat-readback write failed: %1").arg(writeRes.errorMessage));

        // 3b. Channel with onlcr enabled -> transparency test MUST fail, refusing lossy cat read and unverified save!
        PtySerialTerminal onlcrTerm(makeSerialSession(QStringLiteral("cat-onlcr")));
        onlcrTerm.startShell(pathEnv, /*enableOnlcr=*/true, /*enableEcho=*/true);
        const FileResult lossyRead = syncRead(onlcrTerm.remoteFileAccess(), fpath.toUtf8());
        require(lossyRead.errorCode != RemoteFileError::None,
                QStringLiteral("cat read must fail when onlcr corrupts newlines"));
        require(onlcrTerm.serialFileAccess()->rawChannelState() == SerialFileAccess::RawChannelState::NotTransparent,
                QStringLiteral("onlcr channel must be marked NotTransparent"));

        const FileResult unverifiedWrite = syncWrite(onlcrTerm.remoteFileAccess(), fpath.toUtf8(), "must not overwrite");
        require(unverifiedWrite.errorCode != RemoteFileError::None,
                QStringLiteral("Write must abort when neither sha256sum nor lossless readback is available"));
        require(readDiskFile(fpath) == updated,
                QStringLiteral("Original file was modified despite verification failure!"));
    }

    // 4. BusyBox-only environment (only busybox + sh symlink in PATH)
    {
        QTemporaryDir bbDir;
        const QString pathEnv = createBusyboxOnlyBinDir(bbDir);
        PtySerialTerminal bbTerm(makeSerialSession(QStringLiteral("busybox-only")));
        bbTerm.startShell(pathEnv, /*enableOnlcr=*/true);

        const QString fpath = workDir.filePath(QStringLiteral("bb_large.txt"));
        const QByteArray bigText = QByteArray("busybox compressed text line 0123456789\n").repeated(700);
        writeDiskFile(fpath, bigText, 0644);

        const FileResult r = syncRead(bbTerm.remoteFileAccess(), fpath.toUtf8());
        require(r.errorCode == RemoteFileError::None && r.data == bigText,
                QStringLiteral("BusyBox read failed: %1").arg(r.errorMessage));
        require(bbTerm.serialFileAccess()->lastReadMethod() == QStringLiteral("base64+gzip"),
                QStringLiteral("Expected busybox base64+gzip, got: %1").arg(bbTerm.serialFileAccess()->lastReadMethod()));
        require(bbTerm.serialFileAccess()->capabilities().base64EncCmd.startsWith("busybox "),
                QStringLiteral("Expected busybox base64 applet"));

        const QByteArray bigUpdated = QByteArray("busybox updated compressed line abcdef\n").repeated(700);
        const FileResult w = syncWrite(bbTerm.remoteFileAccess(), fpath.toUtf8(), bigUpdated);
        require(w.errorCode == RemoteFileError::None && readDiskFile(fpath) == bigUpdated,
                QStringLiteral("BusyBox write failed: %1").arg(w.errorMessage));
        require(bbTerm.serialFileAccess()->lastWriteMethod() == QStringLiteral("base64+gzip"),
                QStringLiteral("Expected busybox base64+gzip write, got: %1").arg(bbTerm.serialFileAccess()->lastWriteMethod()));
    }
}

void testZmodemGzipAndCombinations() {
    QTemporaryDir workDir;
    require(workDir.isValid(), QStringLiteral("workDir invalid"));

    const QString smallPath = workDir.filePath(QStringLiteral("small.txt"));
    const QString largePath = workDir.filePath(QStringLiteral("large.txt"));
    const QByteArray smallData = "small zmodem text\n";
    const QByteArray largeData = QByteArray("compressible zmodem payload line 0123456789abcdef\n").repeated(600);
    writeDiskFile(smallPath, smallData, 0644);
    writeDiskFile(largePath, largeData, 0644);

    // 1. Bidirectional sz + rz + gzip + gunzip (with onlcr enabled to verify ZMODEM handles real TTYs)
    {
        QTemporaryDir binDir;
        const QString pathEnv = createToolBinDir(
                binDir, {"sh", "printf", "sz", "rz", "base64", "od", "cat", "gzip", "gunzip", "wc", "mv", "rm", "chmod", "mkdir", "ls", "stat", "readlink", "sha256sum"});
        PtySerialTerminal term(makeSerialSession(QStringLiteral("zmodem-full")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);

        // Small file (< 16 KiB) -> zmodem without gzip
        const FileResult rSmall = syncRead(term.remoteFileAccess(), smallPath.toUtf8());
        require(rSmall.errorCode == RemoteFileError::None && rSmall.data == smallData,
                QStringLiteral("ZMODEM small read failed: %1").arg(rSmall.errorMessage));
        require(term.serialFileAccess()->lastReadMethod() == QStringLiteral("zmodem"),
                QStringLiteral("Expected zmodem for small file, got: %1").arg(term.serialFileAccess()->lastReadMethod()));

        const QByteArray smallUpdated = "small zmodem updated\n";
        const FileResult wSmall = syncWrite(term.remoteFileAccess(), smallPath.toUtf8(), smallUpdated);
        require(wSmall.errorCode == RemoteFileError::None && readDiskFile(smallPath) == smallUpdated,
                QStringLiteral("ZMODEM small write failed: %1").arg(wSmall.errorMessage));
        require(term.serialFileAccess()->lastWriteMethod() == QStringLiteral("zmodem"),
                QStringLiteral("Expected zmodem for small write, got: %1").arg(term.serialFileAccess()->lastWriteMethod()));

        // Large compressible file (>= 16 KiB) -> zmodem+gzip
        const FileResult rLarge = syncRead(term.remoteFileAccess(), largePath.toUtf8());
        require(rLarge.errorCode == RemoteFileError::None && rLarge.data == largeData,
                QStringLiteral("ZMODEM+gzip read failed: %1").arg(rLarge.errorMessage));
        require(term.serialFileAccess()->lastReadMethod() == QStringLiteral("zmodem+gzip"),
                QStringLiteral("Expected zmodem+gzip, got: %1").arg(term.serialFileAccess()->lastReadMethod()));

        const QByteArray largeUpdated = QByteArray("zmodem gzip updated content line xyz\n").repeated(700);
        const FileResult wLarge = syncWrite(term.remoteFileAccess(), largePath.toUtf8(), largeUpdated);
        require(wLarge.errorCode == RemoteFileError::None && readDiskFile(largePath) == largeUpdated,
                QStringLiteral("ZMODEM+gzip write failed: %1").arg(wLarge.errorMessage));
        require(term.serialFileAccess()->lastWriteMethod() == QStringLiteral("zmodem+gzip"),
                QStringLiteral("Expected zmodem+gzip write, got: %1").arg(term.serialFileAccess()->lastWriteMethod()));

        // Large incompressible file (>= 16 KiB) -> gzip output >= original, so must send raw zmodem!
        QByteArray incompressible;
        incompressible.reserve(20 * 1024);
        quint32 lcg = 0x12345678U;
        for (int i = 0; i < 20 * 1024; ++i) {
            lcg = lcg * 1664525U + 1013904223U;
            incompressible.append(static_cast<char>((lcg >> 24) & 0xffU));
        }
        const QString incompPath = workDir.filePath(QStringLiteral("incompressible.txt"));
        writeDiskFile(incompPath, incompressible, 0644);
        const FileResult rIncomp = syncRead(term.remoteFileAccess(), incompPath.toUtf8());
        require(rIncomp.errorCode == RemoteFileError::None && rIncomp.data == incompressible,
                QStringLiteral("Incompressible read failed"));
        require(term.serialFileAccess()->lastReadMethod() == QStringLiteral("zmodem"),
                QStringLiteral("Incompressible file should skip gzip, got: %1").arg(term.serialFileAccess()->lastReadMethod()));
        const FileResult wIncomp = syncWrite(term.remoteFileAccess(), incompPath.toUtf8(), incompressible);
        require(wIncomp.errorCode == RemoteFileError::None && readDiskFile(incompPath) == incompressible,
                QStringLiteral("Incompressible write failed"));
        require(term.serialFileAccess()->lastWriteMethod() == QStringLiteral("zmodem"),
                QStringLiteral("Incompressible write should skip gzip, got: %1").arg(term.serialFileAccess()->lastWriteMethod()));

        // Verify manual ZMODEM still works cleanly after automated ZMODEM!
        QTemporaryDir manualDir;
        require(manualDir.isValid(), QStringLiteral("manualDir invalid"));
        require(term.prepareZmodemDownload(manualDir.path()), QStringLiteral("prepareZmodemDownload failed after auto ZMODEM"));
        // While manual ZMODEM download is prepared, serial file access must report busy!
        const ListResult busyList = syncList(term.remoteFileAccess(), workDir.path().toUtf8());
        require(!busyList.error.isEmpty(), QStringLiteral("Serial file access must report busy while manual ZMODEM is pending"));
        // Trigger manual sz on the PTY -> should download into manualDir without any dialog!
        const QString manualSrc = workDir.filePath(QStringLiteral("manual_check.txt"));
        writeDiskFile(manualSrc, "manual zmodem ok\n");
        const QByteArray szCmd = "sz -b -e '" + manualSrc.toUtf8() + "'\n";
        term.sendBinaryData(szCmd);
        waitFor([&manualDir]() {
            return QFileInfo::exists(manualDir.filePath(QStringLiteral("manual_check.txt")));
        },
                QStringLiteral("Manual ZMODEM download did not succeed after automated ZMODEM"));
        require(readDiskFile(manualDir.filePath(QStringLiteral("manual_check.txt"))) == "manual zmodem ok\n",
                QStringLiteral("Manual ZMODEM file content mismatch"));
    }

    // 2. sz only (no rz, no base64, no gzip) -> read ZMODEM, write printf!
    {
        QTemporaryDir binDir;
        const QString pathEnv = createToolBinDir(
                binDir, {"sh", "printf", "sz", "od", "cat", "wc", "mv", "rm", "chmod", "mkdir", "ls", "stat", "sha256sum"});
        PtySerialTerminal term(makeSerialSession(QStringLiteral("sz-only")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);

        const FileResult r = syncRead(term.remoteFileAccess(), smallPath.toUtf8());
        require(r.errorCode == RemoteFileError::None && term.serialFileAccess()->lastReadMethod() == QStringLiteral("zmodem"),
                QStringLiteral("sz-only read should use zmodem"));
        const FileResult w = syncWrite(term.remoteFileAccess(), smallPath.toUtf8(), "sz-only printf write\n");
        require(w.errorCode == RemoteFileError::None && term.serialFileAccess()->lastWriteMethod() == QStringLiteral("printf"),
                QStringLiteral("sz-only write should fall back to printf"));
        require(readDiskFile(smallPath) == "sz-only printf write\n", QStringLiteral("sz-only disk mismatch"));
    }

    // 3. rz only (no sz, no gzip) -> read base64, write ZMODEM!
    {
        QTemporaryDir binDir;
        const QString pathEnv = createToolBinDir(
                binDir, {"sh", "printf", "rz", "base64", "cat", "wc", "mv", "rm", "chmod", "mkdir", "ls", "stat", "sha256sum"});
        PtySerialTerminal term(makeSerialSession(QStringLiteral("rz-only")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);

        const FileResult r = syncRead(term.remoteFileAccess(), smallPath.toUtf8());
        require(r.errorCode == RemoteFileError::None && term.serialFileAccess()->lastReadMethod() == QStringLiteral("base64"),
                QStringLiteral("rz-only read should use base64"));
        const FileResult w = syncWrite(term.remoteFileAccess(), smallPath.toUtf8(), "rz-only zmodem write\n");
        require(w.errorCode == RemoteFileError::None && term.serialFileAccess()->lastWriteMethod() == QStringLiteral("zmodem"),
                QStringLiteral("rz-only write should use zmodem"));
        require(readDiskFile(smallPath) == "rz-only zmodem write\n", QStringLiteral("rz-only disk mismatch"));
    }

    // 4. Broken sz/rz that exit non-zero BEFORE starting ZMODEM -> clean fallback to base64!
    {
        QTemporaryDir binDir;
        const QString pathEnv = createToolBinDir(
                binDir, {"sh", "printf", "base64", "cat", "wc", "mv", "rm", "chmod", "mkdir", "ls", "stat", "sha256sum"});
        writeDiskFile(binDir.filePath(QStringLiteral("sz")), "#!/bin/sh\nexit 1\n", 0755);
        writeDiskFile(binDir.filePath(QStringLiteral("rz")), "#!/bin/sh\nexit 1\n", 0755);
        PtySerialTerminal term(makeSerialSession(QStringLiteral("broken-zmodem-fallback")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);

        const FileResult r = syncRead(term.remoteFileAccess(), smallPath.toUtf8());
        require(r.errorCode == RemoteFileError::None && term.serialFileAccess()->lastReadMethod() == QStringLiteral("base64"),
                QStringLiteral("Broken sz before transfer must fall back to base64, got: %1 / %2")
                        .arg(term.serialFileAccess()->lastReadMethod(), r.errorMessage));
        const FileResult w = syncWrite(term.remoteFileAccess(), smallPath.toUtf8(), "fallback write ok\n");
        require(w.errorCode == RemoteFileError::None && term.serialFileAccess()->lastWriteMethod() == QStringLiteral("base64"),
                QStringLiteral("Broken rz before transfer must fall back to base64, got: %1 / %2")
                        .arg(term.serialFileAccess()->lastWriteMethod(), w.errorMessage));
        require(readDiskFile(smallPath) == "fallback write ok\n", QStringLiteral("Fallback write disk mismatch"));
    }
}

void testBoundariesSpecialTypesAndSymlinks() {
    QTemporaryDir workDir;
    require(workDir.isValid(), QStringLiteral("workDir invalid"));

    QTemporaryDir binDir;
    const QString pathEnv = createToolBinDir(
            binDir, {"sh", "printf", "base64", "od", "cat", "gzip", "gunzip", "wc", "mv", "rm", "chmod", "mkdir", "ls", "stat", "readlink", "sha256sum"});
    PtySerialTerminal term(makeSerialSession(QStringLiteral("boundaries")));
    term.startShell(pathEnv, /*enableOnlcr=*/true);

    // Empty file
    const QString emptyPath = workDir.filePath(QStringLiteral("empty.txt"));
    writeDiskFile(emptyPath, QByteArray());
    const FileResult emptyRead = syncRead(term.remoteFileAccess(), emptyPath.toUtf8());
    require(emptyRead.errorCode == RemoteFileError::None && emptyRead.data.isEmpty(), QStringLiteral("Empty file read failed"));
    const FileResult emptyWrite = syncWrite(term.remoteFileAccess(), emptyPath.toUtf8(), QByteArray());
    require(emptyWrite.errorCode == RemoteFileError::None && readDiskFile(emptyPath).isEmpty(), QStringLiteral("Empty file write failed"));

    // 204,799 / 204,800 / 204,801 bytes
    auto makeSizedText = [](const qsizetype size) {
        QByteArray data;
        data.reserve(size);
        const QByteArray line = "0123456789abcdef0123456789abcdef\n";
        while (data.size() + line.size() <= size) {
            data.append(line);
        }
        while (data.size() < size) {
            data.append('X');
        }
        return data;
    };

    for (const qsizetype sz: {qsizetype(204799), qsizetype(204800)}) {
        const QString path = workDir.filePath(QStringLiteral("size_%1.txt").arg(sz));
        const QByteArray payload = makeSizedText(sz);
        writeDiskFile(path, payload);
        const FileResult r = syncRead(term.remoteFileAccess(), path.toUtf8());
        require(r.errorCode == RemoteFileError::None && r.data == payload,
                QStringLiteral("Boundary size %1 read failed: %2").arg(sz).arg(r.errorMessage));
        QByteArray modified = payload;
        modified[0] = 'Z';
        modified[modified.size() - 1] = 'Q';
        const FileResult w = syncWrite(term.remoteFileAccess(), path.toUtf8(), modified);
        require(w.errorCode == RemoteFileError::None && readDiskFile(path) == modified,
                QStringLiteral("Boundary size %1 write failed: %2").arg(sz).arg(w.errorMessage));
    }

    const QString overPath = workDir.filePath(QStringLiteral("size_204801.txt"));
    writeDiskFile(overPath, makeSizedText(204801));
    const FileResult overRead = syncRead(term.remoteFileAccess(), overPath.toUtf8());
    require(overRead.errorCode == RemoteFileError::FileTooLarge && overRead.data.isEmpty(),
            QStringLiteral("204,801 bytes must fail with FileTooLarge without transferring body"));
    const FileResult overWrite = syncWrite(term.remoteFileAccess(), overPath.toUtf8(), makeSizedText(204801));
    require(overWrite.errorCode == RemoteFileError::FileTooLarge,
            QStringLiteral("Saving 204,801 bytes must fail on PC with FileTooLarge"));

    // Read-only file
    const QString roPath = workDir.filePath(QStringLiteral("readonly.txt"));
    writeDiskFile(roPath, "read only content\n", 0444);
    const FileResult roRead = syncRead(term.remoteFileAccess(), roPath.toUtf8());
    require(roRead.errorCode == RemoteFileError::None && roRead.data == "read only content\n",
            QStringLiteral("Read-only file must still be readable"));
    if (::geteuid() != 0) {
        require(!roRead.writable, QStringLiteral("Read-only file should report writable=false"));
    }

    // Directory and FIFO must not enter text reading (FIFO must NOT block!)
    const QString subDir = workDir.filePath(QStringLiteral("subdir"));
    require(QDir().mkdir(subDir), QStringLiteral("mkdir subdir failed"));
    const FileResult dirRead = syncRead(term.remoteFileAccess(), subDir.toUtf8());
    require(dirRead.errorCode == RemoteFileError::NotRegularFile, QStringLiteral("Directory must return NotRegularFile"));

    const QString fifoPath = workDir.filePath(QStringLiteral("pipe.fifo"));
    require(::mkfifo(fifoPath.toUtf8().constData(), 0644) == 0, QStringLiteral("mkfifo failed"));
    const FileResult fifoRead = syncRead(term.remoteFileAccess(), fifoPath.toUtf8());
    require(fifoRead.errorCode == RemoteFileError::NotRegularFile, QStringLiteral("FIFO must return NotRegularFile without blocking"));

    // Symlink -> target in another directory, preserve symlink & target mode!
    const QString targetDir = workDir.filePath(QStringLiteral("target_dir"));
    require(QDir().mkdir(targetDir), QStringLiteral("mkdir targetDir failed"));
    const QString realTarget = targetDir + QStringLiteral("/real.conf");
    const QString symPath = workDir.filePath(QStringLiteral("link.conf"));
    writeDiskFile(realTarget, "symlink original\n", 0750);
    require(::symlink(realTarget.toUtf8().constData(), symPath.toUtf8().constData()) == 0, QStringLiteral("symlink failed"));

    const FileResult symRead = syncRead(term.remoteFileAccess(), symPath.toUtf8());
    require(symRead.errorCode == RemoteFileError::None && symRead.data == "symlink original\n" && symRead.writable,
            QStringLiteral("Symlink read failed"));
    const FileResult symWrite = syncWrite(term.remoteFileAccess(), symPath.toUtf8(), "symlink updated\n");
    require(symWrite.errorCode == RemoteFileError::None, QStringLiteral("Symlink write failed: %1").arg(symWrite.errorMessage));
    struct stat linkSt {};
    require(::lstat(symPath.toUtf8().constData(), &linkSt) == 0 && S_ISLNK(linkSt.st_mode),
            QStringLiteral("Symlink itself must remain a symlink after save"));
    struct stat realSt {};
    require(::stat(realTarget.toUtf8().constData(), &realSt) == 0 && (realSt.st_mode & 0777) == 0750,
            QStringLiteral("Symlink target permissions not preserved"));
    require(readDiskFile(realTarget) == "symlink updated\n", QStringLiteral("Symlink target content not updated"));
}

void testFailureDisconnectsEditorAndInteractions() {
    QTemporaryDir workDir;
    require(workDir.isValid(), QStringLiteral("workDir invalid"));
    QTemporaryDir binDir;
    const QString pathEnv = createToolBinDir(
            binDir, {"sh", "printf", "base64", "od", "cat", "wc", "mv", "rm", "chmod", "mkdir", "ls", "stat", "readlink", "sha256sum"});

    const QString targetPath = workDir.filePath(QStringLiteral("target.txt"));
    const QByteArray original = QByteArray("original intact content\n").repeated(60);
    writeDiskFile(targetPath, original, 0644);

    // 1. Disconnect mid-upload: original file intact, editor keeps local edits.
    {
        PtySerialTerminal term(makeSerialSession(QStringLiteral("disc-upload")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);

        SftpTextEditor::openFile(term.remoteFileAccess(), targetPath.toUtf8());
        SftpTextEditor *editor = nullptr;
        waitFor([&editor]() {
            for (auto *w: QApplication::topLevelWidgets()) {
                if (auto *e = qobject_cast<SftpTextEditor *>(w); e != nullptr && e->isVisible()) {
                    editor = e;
                    return true;
                }
            }
            return false;
        },
                QStringLiteral("Editor did not open"));
        auto *edit = editor->findChild<QPlainTextEdit *>();
        waitFor([edit, &original]() { return edit->toPlainText().toUtf8() == original; },
                QStringLiteral("Editor did not load file"));

        edit->selectAll();
        edit->insertPlainText(QString::fromUtf8(QByteArray("modified chunked upload\n").repeated(80)));
        int chunkWrites = 0;
        term.onOutgoingHook = [&term, &chunkWrites](const QByteArray &data) {
            if (data.contains("base64 -d")) {
                ++chunkWrites;
                if (chunkWrites == 2) {
                    QTimer::singleShot(0, &term, [&term]() { term.simulateDisconnect(); });
                    return false;
                }
            }
            return true;
        };

        auto *saveBtn = findButtonByText(editor, QStringLiteral("Save"));
        saveBtn->click();
        auto *statusLabel = editor->findChild<QLabel *>(QStringLiteral("fileStatus"));
        waitFor([statusLabel]() { return statusLabel->text().contains(QStringLiteral("Disconnected")); },
                QStringLiteral("Editor did not show disconnected status on mid-upload disconnect"));
        require(edit->document()->isModified(), QStringLiteral("Editor lost modified state on mid-upload disconnect"));
        require(readDiskFile(targetPath) == original, QStringLiteral("Original file corrupted by mid-upload disconnect"));

        // Reconnecting and opening same file must create a fresh editor (not reuse disconnected window).
        term.onOutgoingHook = nullptr;
        term.startShell(pathEnv, /*enableOnlcr=*/true);
        SftpTextEditor::openFile(term.remoteFileAccess(), targetPath.toUtf8());
        int visibleEditors = 0;
        for (auto *w: QApplication::topLevelWidgets()) {
            if (auto *e = qobject_cast<SftpTextEditor *>(w); e != nullptr && e->isVisible()) {
                ++visibleEditors;
            }
        }
        require(visibleEditors == 2, QStringLiteral("Reconnected session should open a fresh editor window"));
        for (auto *w: QApplication::topLevelWidgets()) {
            if (auto *e = qobject_cast<SftpTextEditor *>(w)) {
                e->findChild<QPlainTextEdit *>()->document()->setModified(false);
                e->close();
            }
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // 2. Disconnect before rename (during verify step): original file intact, editor keeps modifications.
    {
        PtySerialTerminal term(makeSerialSession(QStringLiteral("disc-pre-commit")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);
        const FileResult loaded = syncRead(term.remoteFileAccess(), targetPath.toUtf8());
        require(loaded.errorCode == RemoteFileError::None, QStringLiteral("Initial read failed"));

        term.onOutgoingHook = [&term](const QByteArray &data) {
            if (data.contains("sha256sum")) {
                QTimer::singleShot(0, &term, [&term]() { term.simulateDisconnect(); });
                return false;
            }
            return true;
        };
        const FileResult res = syncWrite(term.remoteFileAccess(), targetPath.toUtf8(), "pre-commit aborted\n");
        require(res.errorCode == RemoteFileError::Disconnected, QStringLiteral("Expected Disconnected before rename"));
        require(readDiskFile(targetPath) == original, QStringLiteral("Original file modified before rename"));
    }

    // 3. Disconnect after rename command issued, before final confirm -> UnconfirmedSave!
    {
        PtySerialTerminal term(makeSerialSession(QStringLiteral("disc-unconfirmed")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);

        SftpTextEditor::openFile(term.remoteFileAccess(), targetPath.toUtf8());
        SftpTextEditor *editor = nullptr;
        waitFor([&editor]() {
            for (auto *w: QApplication::topLevelWidgets()) {
                if (auto *e = qobject_cast<SftpTextEditor *>(w); e != nullptr && e->isVisible()) {
                    editor = e;
                    return true;
                }
            }
            return false;
        },
                QStringLiteral("Editor did not open for unconfirmed test"));
        auto *edit = editor->findChild<QPlainTextEdit *>();
        waitFor([edit, &original]() { return edit->toPlainText().toUtf8() == original; },
                QStringLiteral("Editor did not load for unconfirmed test"));

        edit->selectAll();
        edit->insertPlainText(QStringLiteral("unconfirmed save content\n"));
        bool interceptedCommit = false;
        term.onOutgoingHook = [&term, &interceptedCommit](const QByteArray &data) {
            if (data.contains("COMMIT:OK")) {
                interceptedCommit = true;
                // Let the mv command go out (or drop right as commit is sent) and lose confirmation.
                QTimer::singleShot(0, &term, [&term]() { term.simulateDisconnect(); });
                return false;
            }
            return true;
        };

        findButtonByText(editor, QStringLiteral("Save"))->click();
        auto *statusLabel = editor->findChild<QLabel *>(QStringLiteral("fileStatus"));
        waitFor([statusLabel]() { return statusLabel->text().contains(QStringLiteral("unconfirmed")); },
                QStringLiteral("Editor did not display unconfirmed save message; got: %1").arg(statusLabel->text()));
        require(interceptedCommit && edit->document()->isModified(),
                QStringLiteral("Editor must preserve local modifications on unconfirmed save"));
        edit->document()->setModified(false);
        editor->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // 4. Interleaved ordinary device logs & input blocking while busy!
    {
        PtySerialTerminal term(makeSerialSession(QStringLiteral("logs-and-busy")));
        term.startShell(pathEnv, /*enableOnlcr=*/true);
        term.resize(800, 400);
        term.show();
        QApplication::processEvents();

        QStringList newLines;
        QObject::connect(&term, &QTermWidget::onNewLine, [&newLines](const QString &line) {
            newLines.append(line);
        });

        const QString secretFile = workDir.filePath(QStringLiteral("secret_body.txt"));
        const QByteArray secretText = "UNIQUE_FILE_PAYLOAD_SHOULD_NOT_LEAK\n";
        writeDiskFile(secretFile, secretText, 0644);

        // First probe & cache capabilities
        require(syncList(term.remoteFileAccess(), workDir.path().toUtf8()).error.isEmpty(),
                QStringLiteral("Initial list failed"));
        newLines.clear();

        bool injected = false;
        bool blockedSendCheck = false;
        term.onIncomingHook = [&term, &injected, &blockedSendCheck](const QByteArray &chunk) {
            if (!injected && term.isFileAccessBusy() && chunk.contains("DATA:b64")) {
                injected = true;
                // Attempt user/Lua sends while busy: must be blocked and NOT replayed later!
                blockedSendCheck = !term.sendBinaryData("SHOULD_NOT_BE_SENT\r");
                term.sendText(QStringLiteral("KEYBOARD_DROPPED\r"));
                // Inject an ordinary device kernel log mid-transfer!
                QTimer::singleShot(0, &term, [&term]() {
                    term.injectInbound("[ 12.34] eth0: link up\r\n");
                });
            }
        };

        const FileResult res = syncRead(term.remoteFileAccess(), secretFile.toUtf8());
        require(res.errorCode == RemoteFileError::None && res.data == secretText,
                QStringLiteral("Read failed with interleaved log"));
        require(injected && blockedSendCheck, QStringLiteral("Input was not blocked while serial file access was busy"));
        require(!term.allSent.contains("SHOULD_NOT_BE_SENT") && !term.allSent.contains("KEYBOARD_DROPPED"),
                QStringLiteral("Blocked input was sent or replayed!"));

        QApplication::processEvents();
        const QString screen = term.getScreenText();
        require(screen.contains(QStringLiteral("eth0: link up")),
                QStringLiteral("Ordinary interleaved device log did not display on screen"));
        require(!screen.contains(QStringLiteral("UNIQUE_FILE_PAYLOAD_SHOULD_NOT_LEAK")),
                QStringLiteral("File payload leaked onto terminal screen!"));
        for (const QString &line: newLines) {
            require(!line.contains(QStringLiteral("UNIQUE_FILE_PAYLOAD_SHOULD_NOT_LEAK")),
                    QStringLiteral("File payload leaked into onNewLine / Lua screen matching!"));
        }
    }

    // 5. Switch sidebar session while editor open -> Ctrl+S still saves to original serial device!
    {
        auto *dummySessionTree = new QWidget;
        CollapsibleDockWidget dock(dummySessionTree);
        PtySerialTerminal termA(makeSerialSession(QStringLiteral("serial-A")));
        PtySerialTerminal termB(makeSerialSession(QStringLiteral("serial-B")));
        termA.startShell(pathEnv, /*enableOnlcr=*/true);
        termB.startShell(pathEnv, /*enableOnlcr=*/true);

        const QString fileA = workDir.filePath(QStringLiteral("from_session_A.txt"));
        writeDiskFile(fileA, "from A initial\n");

        dock.setTerminal(&termA);
        SftpTextEditor::openFile(termA.remoteFileAccess(), fileA.toUtf8());
        SftpTextEditor *editor = nullptr;
        waitFor([&editor]() {
            for (auto *w: QApplication::topLevelWidgets()) {
                if (auto *e = qobject_cast<SftpTextEditor *>(w); e != nullptr && e->isVisible()) {
                    editor = e;
                    return true;
                }
            }
            return false;
        },
                QStringLiteral("Editor A did not open"));
        auto *edit = editor->findChild<QPlainTextEdit *>();
        waitFor([edit]() { return edit->toPlainText() == QStringLiteral("from A initial\n"); },
                QStringLiteral("Editor A did not load"));

        // Switch active terminal to B!
        dock.setTerminal(&termB);
        edit->selectAll();
        edit->insertPlainText(QStringLiteral("saved back to A after switching to B\n"));
        findButtonByText(editor, QStringLiteral("Save"))->click();
        waitFor([edit]() { return !edit->document()->isModified(); },
                QStringLiteral("Save after switching sessions did not complete"));
        require(readDiskFile(fileA) == "saved back to A after switching to B\n",
                QStringLiteral("File A was not saved back to original device"));
        require(termB.allSent.isEmpty(), QStringLiteral("Switching to B or saving A must not touch B"));
        editor->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // 6. Low-baud sustained transfer (simulated 2400 baud with paced chunks): watchdog resets on progress.
    {
        PtySerialTerminal lowBaud(makeSerialSession(QStringLiteral("low-baud"), SerialDataMode::Text, 2400));
        lowBaud.startShell(pathEnv, /*enableOnlcr=*/true);
        const QString slowFile = workDir.filePath(QStringLiteral("slow_2400.txt"));
        const QByteArray payload = QByteArray("low baud sustained chunk line\n").repeated(80);
        writeDiskFile(slowFile, payload);
        const FileResult r = syncRead(lowBaud.remoteFileAccess(), slowFile.toUtf8());
        require(r.errorCode == RemoteFileError::None && r.data == payload,
                QStringLiteral("Low-baud read failed: %1").arg(r.errorMessage));
        const FileResult w = syncWrite(lowBaud.remoteFileAccess(), slowFile.toUtf8(), payload + "ok\n");
        require(w.errorCode == RemoteFileError::None && readDiskFile(slowFile) == payload + "ok\n",
                QStringLiteral("Low-baud write failed: %1").arg(w.errorMessage));
    }
}

}// namespace

int main(int argc, char **argv) {
    Q_INIT_RESOURCE(qtermwidget);
    QApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    QApplication::setApplicationName(QStringLiteral("qshell-serial-file-access-test"));

    testGzipCodec();
    testLazyProbeAndSidebarAndBinaryMode();
    testProbeTimeoutWithoutInterruptingForeground();
    testBase64OdCatPrintfAndOnlcr();
    testZmodemGzipAndCombinations();
    testBoundariesSpecialTypesAndSymlinks();
    testFailureDisconnectsEditorAndInteractions();
    return 0;
}
