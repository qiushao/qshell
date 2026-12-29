#include "SSHTerminal.h"
#include "qtermwidget.h"
#include "ui/session/SftpFileJob.h"
#include <QCoreApplication>
#include <QDebug>
#include <QMessageBox>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <QtConcurrentRun>
#include <utility>
#ifdef Q_CC_MSVC
#pragma comment(lib, "ws2_32.lib")
#endif

namespace {
constexpr int sshStepTimeoutMs = 30000;
constexpr qsizetype ioBatchBytes = 256 * 1024;
constexpr qsizetype sshPacketBytes = 32700;
constexpr qsizetype maxExecOutputBytes = 16 * 1024 * 1024;

QByteArray shellSingleQuote(const QByteArray &raw) {
    QByteArray escaped = raw;
    escaped.replace('\0', "");
    escaped.replace("'", "'\\''");
    return '\'' + escaped + '\'';
}

QByteArray temporarySibling(const QByteArray &path) {
    return path.first(path.lastIndexOf('/') + 1) + ".qshell-" + QUuid::createUuid().toByteArray(QUuid::Id128);
}

class SshFileAccess final : public RemoteFileAccess {
public:
    explicit SshFileAccess(SSHTerminal *terminal)
        : RemoteFileAccess(terminal), terminal_(terminal) {
        QObject::connect(terminal_, &SSHTerminal::sftpHomeChanged, this, [this]() {
            if (terminal_->sftpHome().isEmpty()) {
                writeRequests_.clear();
            }
            emit availabilityChanged();
        });
        QObject::connect(terminal_, &SSHTerminal::directoryListed, this,
                         [this](quint64 requestId, const QList<SftpEntry> &entries, int error) {
                             emit directoryListed(requestId, entries, {}, error);
                         });
        QObject::connect(terminal_, &SSHTerminal::fileTransferred, this,
                         [this](quint64 requestId, const QByteArray &contents, int error, bool writable) {
                             const bool wasWrite = writeRequests_.remove(requestId);
                             RemoteFileError code = RemoteFileError::None;
                             QString message;
                             if (error == SSHTerminal::fileTooLarge) {
                                 code = RemoteFileError::FileTooLarge;
                             } else if (error == SSHTerminal::notRegularFile) {
                                 code = RemoteFileError::NotRegularFile;
                             } else if (error != 0) {
                                 code = RemoteFileError::Other;
                                 message = (wasWrite
                                                    ? QCoreApplication::translate("SftpTextEditor",
                                                                                  "Cannot save file (SFTP error %1).")
                                                    : QCoreApplication::translate("SftpTextEditor",
                                                                                  "Cannot read file (SFTP error %1)."))
                                                   .arg(error);
                             }
                             emit fileTransferred(requestId, contents, code, message, writable);
                         });
    }

    [[nodiscard]] bool isAvailable() const override {
        return terminal_ != nullptr && !terminal_->sftpHome().isEmpty();
    }

    [[nodiscard]] QByteArray initialRootPath() const override {
        return terminal_ != nullptr ? terminal_->sftpHome() : QByteArray();
    }

    [[nodiscard]] qint64 maxEditorBytes() const override {
        return SSHTerminal::maxEditorBytes;
    }

    [[nodiscard]] QObject *sessionIdentity() const override {
        return terminal_;
    }

    [[nodiscard]] bool supportsFullFileManagement() const override {
        return true;
    }

    [[nodiscard]] bool supportsVersionControl() const override {
        return true;
    }

    void executeVcsCommand(Vcs vcs,
                           const QByteArray &workingDirectory,
                           const QStringList &arguments,
                           QObject *context,
                           const std::function<void(const RemoteCommandResult &)> &callback) override {
        if (!callback) {
            return;
        }
        if (terminal_ == nullptr || !terminal_->isConnect()) {
            RemoteCommandResult result;
            result.transportError = tr("SSH session is disconnected.");
            callback(result);
            return;
        }
        QByteArray command;
        if (!workingDirectory.isEmpty()) {
            command += "cd -- " + shellSingleQuote(workingDirectory) + " && ";
        }
        command += vcs == Vcs::Git ? "GIT_TERMINAL_PROMPT=0 git -c core.quotepath=false" : "svn --non-interactive";
        for (const QString &arg : arguments) {
            command += ' ';
            command += shellSingleQuote(arg.toUtf8());
        }
        terminal_->executeCommand(command, context, callback);
    }

    void listDirectory(quint64 requestId, const QByteArray &path) override {
        if (terminal_ != nullptr) {
            terminal_->listDirectory(requestId, path);
        }
    }

    quint64 readFile(const QByteArray &path) override {
        return terminal_ != nullptr ? terminal_->readFile(path) : 0;
    }

    quint64 writeFile(const QByteArray &path, const QByteArray &contents) override {
        if (terminal_ == nullptr) {
            return 0;
        }
        const quint64 id = terminal_->writeFile(path, contents);
        if (id != 0) {
            writeRequests_.insert(id);
        }
        return id;
    }

    void inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback) override {
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("SSH session is disconnected."), {});
            return;
        }
        terminal_->manageFile(SSHTerminal::Operation::Inspect, path, context != nullptr ? context : this,
                              [path, callback](int error, const auto &, const LIBSSH2_SFTP_ATTRIBUTES &attrs) {
                                  if (error != 0) {
                                      callback(QCoreApplication::translate("SftpFileTree", "%1 (SFTP error %2)")
                                                       .arg(QString::fromUtf8(path))
                                                       .arg(error),
                                               {});
                                      return;
                                  }
                                  RemoteFileInfo info;
                                  if ((attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) != 0U) {
                                      info.hasType = true;
                                      if (LIBSSH2_SFTP_S_ISDIR(attrs.permissions)) {
                                          info.type = RemoteFileType::Directory;
                                      } else if (LIBSSH2_SFTP_S_ISREG(attrs.permissions)) {
                                          info.type = RemoteFileType::File;
                                      } else if (LIBSSH2_SFTP_S_ISLNK(attrs.permissions)) {
                                          info.type = RemoteFileType::Symlink;
                                      } else {
                                          info.type = RemoteFileType::Other;
                                      }
                                      info.hasPermissions = true;
                                      info.permissions = static_cast<quint32>(attrs.permissions & 07777U);
                                  }
                                  if ((attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) != 0U) {
                                      info.hasSize = true;
                                      info.size = attrs.filesize;
                                  }
                                  if ((attrs.flags & LIBSSH2_SFTP_ATTR_UIDGID) != 0U) {
                                      info.hasOwnerGroup = true;
                                      info.owner = QString::number(attrs.uid);
                                      info.group = QString::number(attrs.gid);
                                  }
                                  if ((attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) != 0U) {
                                      info.hasModifiedTime = true;
                                      info.modifiedTimeSecs = static_cast<qint64>(attrs.mtime);
                                  }
                                  callback({}, info);
                              });
    }

    void createDirectory(const QByteArray &path, QObject *context, const FileOperationCallback &callback) override {
        runSimpleManagement(SSHTerminal::Operation::Mkdir, path, {}, context, callback);
    }

    void createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback) override {
        runSimpleManagement(SSHTerminal::Operation::Create, path, {}, context, callback);
    }

    void renamePath(const QByteArray &path,
                    const QByteArray &destination,
                    QObject *context,
                    const FileOperationCallback &callback) override {
        runSimpleManagement(SSHTerminal::Operation::Rename, path, destination, context, callback);
    }

    void deletePaths(const QList<QByteArray> &paths,
                     QObject *context,
                     const TransferProgressCallback &onProgress,
                     const FileOperationCallback &callback) override {
        Q_UNUSED(onProgress);
        QList<SftpFileJob::Item> items;
        items.reserve(paths.size());
        for (const QByteArray &path : paths) {
            items.append({path, {}});
        }
        startJob(SftpFileJob::Delete, items, context, callback);
    }

    void downloadPaths(const QList<RemoteFileTransferItem> &items,
                       QObject *context,
                       const TransferProgressCallback &onProgress,
                       const FileOperationCallback &callback) override {
        Q_UNUSED(onProgress);
        QList<SftpFileJob::Item> jobItems;
        jobItems.reserve(items.size());
        for (const auto &item : items) {
            jobItems.append({item.remotePath, item.localPath});
        }
        startJob(SftpFileJob::Download, jobItems, context, callback);
    }

    void uploadPaths(const QList<RemoteFileTransferItem> &items,
                     QObject *context,
                     const TransferProgressCallback &onProgress,
                     const FileOperationCallback &callback) override {
        Q_UNUSED(onProgress);
        QList<SftpFileJob::Item> jobItems;
        jobItems.reserve(items.size());
        for (const auto &item : items) {
            jobItems.append({item.remotePath, item.localPath});
        }
        startJob(SftpFileJob::Upload, jobItems, context, callback);
    }

private:
    void runSimpleManagement(SSHTerminal::Operation operation,
                             const QByteArray &path,
                             const QByteArray &destination,
                             QObject *context,
                             const FileOperationCallback &callback) {
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("SSH session is disconnected."));
            return;
        }
        const QByteArray errorPath = destination.isEmpty() ? path : destination;
        terminal_->manageFile(operation, path, context != nullptr ? context : this,
                              [errorPath, callback](int error, const auto &, const auto &) {
                                  if (error != 0) {
                                      callback(QCoreApplication::translate("SftpFileTree", "%1 (SFTP error %2)")
                                                       .arg(QString::fromUtf8(errorPath))
                                                       .arg(error));
                                      return;
                                  }
                                  callback({});
                              },
                              destination);
    }

    void startJob(SftpFileJob::Action action,
                  const QList<SftpFileJob::Item> &items,
                  QObject *context,
                  const FileOperationCallback &callback) {
        if (!callback) {
            return;
        }
        if (!isAvailable()) {
            callback(tr("SSH session is disconnected."));
            return;
        }
        auto *owner = context != nullptr ? context : this;
        auto *job = new SftpFileJob(owner);
        QObject::connect(job, &SftpFileJob::finished, owner, [job, callback](const QString &error) {
            job->deleteLater();
            callback(error);
        });
        job->start(terminal_, action, items);
    }

    SSHTerminal *terminal_;
    QSet<quint64> writeRequests_;
};
}

// ==================== SSHTerminal ====================

SSHTerminal::SSHTerminal(const SessionData &session, QWidget *parent)
    : BaseTerminal(parent) {

    sessionData_ = session;
#ifdef Q_OS_WIN
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);
#endif
    libssh2_init(0);

    // 终端大小改变时通知 SSH
    QObject::connect(this, &QTermWidget::termSizeChange, [this](int lines, int columns) {
        resizePty(columns, lines);
    });
    fileAccess_ = new SshFileAccess(this);

    connectTimer_ = new QTimer(this);
    connectTimer_->setSingleShot(true);
    QObject::connect(connectTimer_, &QTimer::timeout, this, [this]() {
        if (!session_) {
            onTcpConnectFinished(true);
        } else if (connectStage_ == ConnectStage::DbusRead) {
            useDefaultShell();
            pumpConnect();
        } else {
            failConnect(tr("SSH connection timed out."));
        }
    });
}

RemoteFileAccess *SSHTerminal::remoteFileAccess() {
    return fileAccess_;
}

SSHTerminal::~SSHTerminal() {
    disconnect();
    libssh2_exit();
#ifdef Q_OS_WIN
    WSACleanup();
#endif
}

void SSHTerminal::connect() {
    if (connecting_ || connect_) return;
    qDebug() << "Connecting to" << sessionData_.sshConfig.host;

    // DNS 解析与 TCP 连接均异步进行，避免主机不可达时阻塞 UI 线程
    connecting_ = true;
    // 对 IP 调用 lookupHost 会触发不必要的反向 DNS 查询。
    const QHostAddress address(sessionData_.sshConfig.host);
    if (address.protocol() == QAbstractSocket::IPv4Protocol) {
        pendingAddresses_ = {address};
        connectNextAddress();
        return;
    }
    hostLookupId_ = QHostInfo::lookupHost(sessionData_.sshConfig.host, this, &SSHTerminal::onHostResolved);
}

void SSHTerminal::onHostResolved(const QHostInfo &info) {
    if (info.lookupId() != hostLookupId_) return;
    hostLookupId_ = -1;
    pendingAddresses_.clear();
    for (const QHostAddress &address: info.addresses()) {
        if (address.protocol() == QAbstractSocket::IPv4Protocol) pendingAddresses_.append(address);
    }
    if (info.error() != QHostInfo::NoError || pendingAddresses_.isEmpty()) {
        connecting_ = false;
        QMessageBox::critical(this, tr("SSH Error"),
            tr("Failed to resolve hostname '%1'").arg(sessionData_.sshConfig.host));
        emit onSessionError(this);
        return;
    }
    connectNextAddress();
}

void SSHTerminal::connectNextAddress() {
    while (!pendingAddresses_.isEmpty()) {
        if (!createSocket()) { connecting_ = false; return; }

        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(sessionData_.sshConfig.port);
        addr.sin_addr.s_addr = htonl(pendingAddresses_.takeFirst().toIPv4Address());

        if (SshSocket::setNonBlocking(sock_)) {
            if (::connect(sock_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
                startHandshake();
                return;
            }
            if (SshSocket::connectInProgress(SshSocket::lastError())) {
                connectNotifier_ = new QSocketNotifier((qintptr)sock_, QSocketNotifier::Write, this);
                QObject::connect(connectNotifier_, &QSocketNotifier::activated,
                                 this, [this]() { onTcpConnectFinished(false); });
                connectTimer_->start(10000);
                return;
            }
        }
        SshSocket::close(sock_);
        sock_ = LIBSSH2_INVALID_SOCKET;
    }

    connecting_ = false;
    QMessageBox::critical(this, tr("SSH Error"),
        tr("Failed to connect to %1:%2")
            .arg(sessionData_.sshConfig.host)
            .arg(sessionData_.sshConfig.port));
    emit onSessionError(this);
}

void SSHTerminal::onTcpConnectFinished(bool timedOut) {
    connectTimer_->stop();
    connectNotifier_->setEnabled(false);
    connectNotifier_->deleteLater();
    connectNotifier_ = nullptr;

    int error = 0;
    socklen_t len = sizeof(error);
    if (!timedOut && getsockopt(sock_, SOL_SOCKET, SO_ERROR, (char *)&error, &len) == 0 && error == 0) {
        startHandshake();
        return;
    }
    SshSocket::close(sock_);
    sock_ = LIBSSH2_INVALID_SOCKET;
    connectNextAddress();
}

void SSHTerminal::abortConnecting() {
    if (connecting_ && session_) SshSocket::shutdown(sock_);
    connecting_ = false;
    defaultShell_ = false;
    startupOutput_.clear();
    if (x11Watcher_) {
        delete x11Watcher_;
        x11Watcher_ = nullptr;
    }
    if (hostLookupId_ != -1) {
        QHostInfo::abortHostLookup(hostLookupId_);
        hostLookupId_ = -1;
    }
    pendingAddresses_.clear();
    connectTimer_->stop();
    delete connectNotifier_;
    connectNotifier_ = nullptr;
}

void SSHTerminal::startHandshake() {
    pendingAddresses_.clear();
    qDebug() << "TCP connected to" << sessionData_.sshConfig.host;
    session_ = libssh2_session_init_ex(nullptr, nullptr, nullptr, this);
    if (!session_) {
        failConnect(tr("Failed to create SSH session"));
        return;
    }
    libssh2_session_set_blocking(session_, 0);
    libssh2_session_callback_set2(session_, LIBSSH2_CALLBACK_X11,
                                  reinterpret_cast<libssh2_cb_generic *>(x11Callback));

    readNotifier_ = new QSocketNotifier((qintptr)sock_, QSocketNotifier::Read, this);
    QObject::connect(readNotifier_, &QSocketNotifier::activated,
                     this, &SSHTerminal::onSocketReadyRead);
    writeNotifier_ = new QSocketNotifier((qintptr)sock_, QSocketNotifier::Write, this);
    QObject::connect(writeNotifier_, &QSocketNotifier::activated,
                     this, &SSHTerminal::onSocketWritable);

    connectStage_ = ConnectStage::Handshake;
    connectTimer_->start(sshStepTimeoutMs);
    pumpConnect();
}

void SSHTerminal::failConnect(const QString &message) {
    emit onSessionError(this);
    if (connecting_) disconnect();
    QMessageBox::critical(this, tr("SSH Error"), message);
}

void SSHTerminal::finishConnect() {
    connectTimer_->stop();
    connecting_ = false;
    running_ = true;
    connect_ = true;
    readNotifier_->setEnabled(true);
    if (!startupOutput_.isEmpty()) {
        receiveBackendData(startupOutput_);
        startupOutput_.clear();
    }

    QTimer::singleShot(0, this, &SSHTerminal::syncPtySize);
    QTimer::singleShot(100, this, &SSHTerminal::syncPtySize);

    sftpState_ = SftpState::Init;
    scheduleIoPump();
    qDebug() << "SSH connection established to" << sessionData_.name;
    emit sessionConnected(this);
}

void SSHTerminal::disconnect() {
    abortConnecting();
    running_ = false;
    connect_ = false;
    clearQSession();

    if (readNotifier_) {
        readNotifier_->setEnabled(false);
        readNotifier_->deleteLater();
        readNotifier_ = nullptr;
    }

    if (writeNotifier_) {
        writeNotifier_->setEnabled(false);
        writeNotifier_->deleteLater();
        writeNotifier_ = nullptr;
    }

    pendingWrite_.clear();
    activeWrite_.clear();

    cleanup();
    qDebug() << "SSH disconnected from" << sessionData_.name;
}


void SSHTerminal::onSocketReadyRead() {
    if (connecting_ && session_ && !x11Watcher_) {
        pumpConnect();
        return;
    }
    if (!running_ || !channel_) return;

    // Recompute write interest across ALL channels. A channel waiting for an
    // inbound window adjustment must not spin on an always-writable TCP socket.
    if (writeNotifier_) writeNotifier_->setEnabled(false);

    // 临时禁用通知，避免重入
    if (readNotifier_) {
        readNotifier_->setEnabled(false);
    }

    flushPendingResize();
    readAvailableData();   // 原有 shell 数据
    if (!running_ || !channel_) return;
    // Processing inbound data frees SSH flow-control credit, so retry any
    // queued outbound bytes here as well as on socket writability.
    flushPendingWrite();
    pumpRemoteX11();       // 远端→本地 累积与下发
    // 把本地积压（EAGAIN 时未写完）继续推送到远端
    for (auto *xf : x11Chans_) {
        if (!xf->closed) {
            flushX11ToRemote(xf);
        }
    }
    purgeClosedX11Forwards();
    pumpSftp();
    pumpWorkingDirectory();
    pumpExec();
    scheduleBufferedReads(true);

    // 重新启用通知
    if (readNotifier_ && running_) {
        readNotifier_->setEnabled(true);
    }
}

void SSHTerminal::scheduleIoPump() {
    if (!running_ || ioPumpScheduled_) return;
    ioPumpScheduled_ = true;
    QTimer::singleShot(0, this, [this]() {
        ioPumpScheduled_ = false;
        onSocketReadyRead();
    });
}

void SSHTerminal::scheduleBufferedReads(bool sftpPumped) {
    if (!running_ || !channel_) return;
    // libssh2_channel_write/read can consume packets for ANY channel. Those
    // packets no longer make the OS socket readable, so explicitly drain them.
    if (libssh2_poll_channel_read(channel_, 0) || libssh2_poll_channel_read(channel_, 1)
        || libssh2_channel_eof(channel_)
        || (waitingForWriteWindow_ && libssh2_channel_window_write(channel_) > 0)) {
        scheduleIoPump();
        return;
    }
    if (directoryQuery_ != DirectoryQuery::Idle &&
        (!sftpPumped || (directoryQuery_ == DirectoryQuery::Read &&
                        (libssh2_poll_channel_read(directoryChannel_, 0) || libssh2_channel_eof(directoryChannel_))))) {
        scheduleIoPump();
        return;
    }
    if (execState_ != ExecState::Idle &&
        (!sftpPumped || (execState_ == ExecState::Read && execChannel_ != nullptr &&
                         (libssh2_poll_channel_read(execChannel_, 0) ||
                          libssh2_poll_channel_read(execChannel_, 1) ||
                          libssh2_channel_eof(execChannel_))))) {
        scheduleIoPump();
        return;
    }
    // Shell/X11 writes outside the pump can also consume SFTP startup replies
    // and window adjustments, before an SFTP channel is available to poll.
    if (sftpState_ != SftpState::Idle && sftpState_ != SftpState::Disabled
        && (!sftpPumped || (sftp_ && libssh2_poll_channel_read(libssh2_sftp_get_channel(sftp_), 0)))) {
        scheduleIoPump();
        return;
    }
    for (auto *xf : x11Chans_) {
        if (!xf->closed
            && ((xf->waitingForWindow && libssh2_channel_window_write(xf->chan) > 0)
                || (!xf->remoteEof && xf->toLocal.size() < ioBatchBytes
                    && (libssh2_poll_channel_read(xf->chan, 0) || libssh2_channel_eof(xf->chan))))) {
            scheduleIoPump();
            return;
        }
    }
}

void SSHTerminal::watchSessionWrite() {
    if (writeNotifier_ && session_
        && (libssh2_session_block_directions(session_) & LIBSSH2_SESSION_BLOCK_OUTBOUND)) {
        writeNotifier_->setEnabled(true);
    }
}

bool SSHTerminal::canQueryWorkingDirectory() const {
    return !sftpHome_.isEmpty() && directoryQuery_ == DirectoryQuery::Idle;
}

void SSHTerminal::requestWorkingDirectory() {
    if (!canQueryWorkingDirectory()) {
        return;
    }
    directoryQuery_ = DirectoryQuery::Open;
    scheduleIoPump();
}

void SSHTerminal::pumpWorkingDirectory() {
    // Each QShell connection has one PTY. On OpenSSH its session leader and
    // this non-PTY exec channel are children of the same sshd process. Query
    // the foreground group without touching stdin (even inside an editor).
    static constexpr char command[] = R"(exec sh -c '
pid=$(ps -A -o ppid=,tpgid= | awk -v parent="$PPID" "$1")
case "$pid" in ""|*[!0-9]*) exit 1;; esac
if cd -P "/proc/$pid/cwd" 2>/dev/null; then
    printf "\000n%s\000" "$PWD"
else
    exec lsof -a -p "$pid" -d cwd -F0n
fi' sh '$1 == parent && $2 > 0 { pid=$2; n++ } END { if (n == 1) print pid }')";
    int rc = 0;
    while (directoryQuery_ != DirectoryQuery::Idle) {
        switch (directoryQuery_) {
        case DirectoryQuery::Idle: return;
        case DirectoryQuery::Open:
            directoryChannel_ = libssh2_channel_open_session(session_);
            if (!directoryChannel_) {
                rc = libssh2_session_last_errno(session_);
                break;
            }
            directoryQuery_ = DirectoryQuery::Exec;
            continue;
        case DirectoryQuery::Exec:
            rc = libssh2_channel_exec(directoryChannel_, command);
            if (rc != 0) break;
            directoryQuery_ = DirectoryQuery::Read;
            continue;
        case DirectoryQuery::Read: {
            char buffer[4096];
            rc = static_cast<int>(libssh2_channel_read(directoryChannel_, buffer, sizeof(buffer)));
            if (rc > 0 && directoryOutput_.size() + rc <= 65536) {
                directoryOutput_.append(buffer, rc);
                continue;
            }
            if (rc == 0 && !libssh2_channel_eof(directoryChannel_)) return;
            break;
        }
        case DirectoryQuery::Close:
            rc = libssh2_channel_free(directoryChannel_);
            if (rc == LIBSSH2_ERROR_EAGAIN) break;
            directoryChannel_ = nullptr;
            directoryQuery_ = DirectoryQuery::Idle;
            // lsof -F0 and the /proc branch both produce a NUL-delimited name field.
            const auto start = directoryOutput_.indexOf(QByteArrayLiteral("\0n/"));
            const auto end = start < 0 ? -1 : directoryOutput_.indexOf('\0', start + 2);
            const auto path = end < 0 ? QByteArray() : directoryOutput_.mid(start + 2, end - start - 2);
            directoryOutput_.clear();
            emit workingDirectoryResolved(path);
            return;
        }
        if (rc == LIBSSH2_ERROR_EAGAIN) {
            watchSessionWrite();
            return;
        }
        if (rc != 0) directoryOutput_.clear();
        if (!directoryChannel_) {
            directoryQuery_ = DirectoryQuery::Idle;
            emit workingDirectoryResolved({});
            return;
        }
        directoryQuery_ = DirectoryQuery::Close;
    }
}

void SSHTerminal::executeCommand(const QByteArray &command, QObject *context, const CommandResult &result) {
    if (!result) {
        return;
    }
    if (!running_ || session_ == nullptr) {
        RemoteCommandResult errorResult;
        errorResult.transportError = tr("SSH session is disconnected.");
        result(errorResult);
        return;
    }
    ExecRequest request;
    request.command = command;
    request.context = context;
    request.hasContext = context != nullptr;
    request.result = result;
    execRequests_.enqueue(request);
    scheduleIoPump();
}

void SSHTerminal::finishExec(const QString &transportError) {
    execState_ = ExecState::Idle;
    const QByteArray stdoutData = std::exchange(execStdout_, {});
    const QByteArray stderrData = std::exchange(execStderr_, {});
    const int exitCode = std::exchange(execExitCode_, -1);
    execTransportError_.clear();
    if (execRequests_.isEmpty()) {
        return;
    }
    const ExecRequest request = execRequests_.dequeue();
    if (request.result && (!request.hasContext || !request.context.isNull())) {
        RemoteCommandResult result;
        result.exitCode = exitCode;
        result.standardOutput = stdoutData;
        result.standardOutputTruncated = request.stdoutTruncated;
        result.standardError = stderrData;
        result.transportError = transportError;
        request.result(result);
    }
}

void SSHTerminal::clearExec(const QString &transportError) {
    execState_ = ExecState::Idle;
    execStdout_.clear();
    execStderr_.clear();
    execTransportError_.clear();
    execExitCode_ = -1;
    if (execChannel_ != nullptr) {
        libssh2_channel_free(execChannel_);
        execChannel_ = nullptr;
    }
    auto pending = std::exchange(execRequests_, {});
    while (!pending.isEmpty()) {
        const ExecRequest request = pending.dequeue();
        if (request.result && (!request.hasContext || !request.context.isNull())) {
            RemoteCommandResult result;
            result.transportError = transportError;
            request.result(result);
        }
    }
}

void SSHTerminal::pumpExec() {
    while (running_ && session_ != nullptr && (!execRequests_.isEmpty() || execState_ != ExecState::Idle)) {
        switch (execState_) {
        case ExecState::Idle: {
            while (!execRequests_.isEmpty() && execRequests_.head().hasContext &&
                   execRequests_.head().context.isNull()) {
                execRequests_.dequeue();
            }
            if (execRequests_.isEmpty()) {
                return;
            }
            execStdout_.clear();
            execStderr_.clear();
            execTransportError_.clear();
            execExitCode_ = -1;
            execState_ = ExecState::Open;
            continue;
        }
        case ExecState::Open: {
            execChannel_ = libssh2_channel_open_session(session_);
            if (execChannel_ == nullptr) {
                const int rc = libssh2_session_last_errno(session_);
                if (rc == LIBSSH2_ERROR_EAGAIN) {
                    watchSessionWrite();
                    return;
                }
                finishExec(tr("Failed to open SSH exec channel."));
                continue;
            }
            execState_ = ExecState::Exec;
            continue;
        }
        case ExecState::Exec: {
            const int rc = libssh2_channel_exec(execChannel_, execRequests_.head().command.constData());
            if (rc == LIBSSH2_ERROR_EAGAIN) {
                watchSessionWrite();
                return;
            }
            if (rc != 0) {
                execTransportError_ = tr("Failed to execute remote command.");
                execState_ = ExecState::Free;
                continue;
            }
            execState_ = ExecState::Read;
            continue;
        }
        case ExecState::Read: {
            char buffer[16384];
            qsizetype totalRead = 0;
            bool hitLimit = false;
            while (totalRead < ioBatchBytes) {
                const ssize_t count = libssh2_channel_read(execChannel_, buffer, sizeof(buffer));
                if (count > 0) {
                    totalRead += count;
                    const qsizetype remaining = maxExecOutputBytes - execStdout_.size();
                    if (count > remaining) {
                        execRequests_.head().stdoutTruncated = true;
                    }
                    if (remaining > 0) {
                        execStdout_.append(buffer, static_cast<qsizetype>(qMin<ssize_t>(count, remaining)));
                    }
                    continue;
                }
                if (count == LIBSSH2_ERROR_EAGAIN) {
                    watchSessionWrite();
                    break;
                }
                if (count < 0) {
                    execTransportError_ = tr("Failed to read remote command output.");
                    execState_ = ExecState::Free;
                    break;
                }
                break;
            }
            if (execState_ != ExecState::Read) {
                continue;
            }
            if (totalRead >= ioBatchBytes) {
                hitLimit = true;
            }
            totalRead = 0;
            while (totalRead < ioBatchBytes) {
                const ssize_t count = libssh2_channel_read_stderr(execChannel_, buffer, sizeof(buffer));
                if (count > 0) {
                    totalRead += count;
                    const qsizetype remaining = maxExecOutputBytes - execStderr_.size();
                    if (remaining > 0) {
                        execStderr_.append(buffer, static_cast<qsizetype>(qMin<ssize_t>(count, remaining)));
                    }
                    continue;
                }
                if (count == LIBSSH2_ERROR_EAGAIN) {
                    watchSessionWrite();
                    break;
                }
                if (count < 0) {
                    execTransportError_ = tr("Failed to read remote command output.");
                    execState_ = ExecState::Free;
                    break;
                }
                break;
            }
            if (execState_ != ExecState::Read) {
                continue;
            }
            if (totalRead >= ioBatchBytes) {
                hitLimit = true;
            }
            if (libssh2_channel_eof(execChannel_) != 0 &&
                !libssh2_poll_channel_read(execChannel_, 0) &&
                !libssh2_poll_channel_read(execChannel_, 1)) {
                execState_ = ExecState::Close;
                continue;
            }
            if (hitLimit) {
                scheduleIoPump();
            }
            return;
        }
        case ExecState::Close: {
            const int rc = libssh2_channel_close(execChannel_);
            if (rc == LIBSSH2_ERROR_EAGAIN) {
                watchSessionWrite();
                return;
            }
            execState_ = ExecState::WaitClosed;
            continue;
        }
        case ExecState::WaitClosed: {
            const int rc = libssh2_channel_wait_closed(execChannel_);
            if (rc == LIBSSH2_ERROR_EAGAIN) {
                watchSessionWrite();
                return;
            }
            execExitCode_ = libssh2_channel_get_exit_status(execChannel_);
            execState_ = ExecState::Free;
            continue;
        }
        case ExecState::Free: {
            const int rc = libssh2_channel_free(execChannel_);
            if (rc == LIBSSH2_ERROR_EAGAIN) {
                watchSessionWrite();
                return;
            }
            execChannel_ = nullptr;
            finishExec(execTransportError_);
            continue;
        }
        }
    }
}

void SSHTerminal::listDirectory(quint64 requestId, const QByteArray &path) {
    enqueueSftp({Operation::List, requestId, path, {}});
}

quint64 SSHTerminal::readFile(const QByteArray &path) {
    enqueueSftp({Operation::Read, ++nextFileRequest_, path, {}});
    return nextFileRequest_;
}

quint64 SSHTerminal::writeFile(const QByteArray &path, const QByteArray &contents) {
    enqueueSftp({Operation::Write, ++nextFileRequest_, path, contents});
    return nextFileRequest_;
}

void SSHTerminal::manageFile(Operation operation, const QByteArray &path, QObject *context, FileResult result,
                             const QByteArray &destination, const QSharedPointer<QFile> &localFile) {
    SftpRequest request{operation, 0, path, {}};
    request.destination = destination;
    request.localFile = localFile;
    request.context = context;
    request.result = std::move(result);
    enqueueSftp(request);
}

void SSHTerminal::enqueueSftp(const SftpRequest &request) {
    if (sftpHome_.isEmpty()) return;
    sftpRequests_.enqueue(request);
    if (sftpState_ == SftpState::Idle)
        sftpState_ = SftpState::Dispatch;
    scheduleIoPump();
}

int SSHTerminal::sftpError(int rc) const {
    if (rc == LIBSSH2_ERROR_SFTP_PROTOCOL) {
        const auto status = libssh2_sftp_last_error(sftp_);
        if (status != LIBSSH2_FX_OK) return static_cast<int>(status);
    }
    return rc;
}

void SSHTerminal::finishSftp(int error) {
    const auto request = sftpRequests_.dequeue();
    const auto entries = std::exchange(entries_, {});
    transferError_ = 0;
    tempPath_.clear();
    written_ = 0;
    sftpState_ = SftpState::Idle;
    if (!sftpRequests_.isEmpty()) {
        sftpState_ = SftpState::Dispatch;
        scheduleIoPump();
    }
    if (request.result) {
        if (request.context) request.result(error, entries, fileAttrs_);
    } else if (request.operation == Operation::List) emit directoryListed(request.id, entries, error);
    else emit fileTransferred(request.id, request.operation == Operation::Read ? request.contents : QByteArray(), error, request.writable);
}

void SSHTerminal::pumpSftp() {
    // libssh2 shares operation state across handles, including retries after EAGAIN.
    char buffer[16384];
    for (int step = 0; step < 64; ++step) {
        int rc = 0;
        switch (sftpState_) {
        case SftpState::Disabled:
        case SftpState::Idle:
            return;
        case SftpState::Init:
            sftp_ = libssh2_sftp_init(session_);
            if (sftp_) {
                sftpState_ = SftpState::ResolveHome;
                continue;
            }
            rc = libssh2_session_last_errno(session_);
            break;
        case SftpState::ResolveHome:
            rc = libssh2_sftp_realpath(sftp_, ".", buffer, sizeof(buffer));
            if (rc > 0) {
                sftpHome_ = QByteArray(buffer, rc);
                sftpState_ = SftpState::Idle;
                emit sftpHomeChanged();
                return;
            }
            break;
        case SftpState::Dispatch: {
            const auto &request = sftpRequests_.head();
            if (request.result && !request.context) {
                finishSftp(0);
                return;
            }
            const auto *path = request.path.constData();
            switch (request.operation) {
            case Operation::Mkdir: rc = libssh2_sftp_mkdir(sftp_, path, 0777); break;
            case Operation::Unlink: rc = libssh2_sftp_unlink(sftp_, path); break;
            case Operation::Rmdir: rc = libssh2_sftp_rmdir(sftp_, path); break;
            case Operation::Rename:
                rc = libssh2_sftp_rename_ex(sftp_, path, request.path.size(), request.destination.constData(),
                                            request.destination.size(), 0);
                break;
            case Operation::Upload:
                tempPath_ = temporarySibling(request.path);
                sftpState_ = SftpState::CreateTemp;
                continue;
            case Operation::Create:
            case Operation::List:
                sftpState_ = SftpState::Open;
                continue;
            default:
                sftpState_ = SftpState::Stat;
                continue;
            }
            if (rc == 0) {
                finishSftp(0);
                return;
            }
            break;
        }
        case SftpState::Stat: {
            const auto &request = sftpRequests_.head();
            rc = libssh2_sftp_lstat(sftp_, request.path.constData(), &fileAttrs_);
            if (rc == 0) {
                if (request.operation == Operation::Inspect) {
                    finishSftp(0);
                    return;
                }
                if (!(fileAttrs_.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) || !LIBSSH2_SFTP_S_ISREG(fileAttrs_.permissions)) {
                    finishSftp(notRegularFile);
                    return;
                }
                if (request.operation == Operation::Read && (fileAttrs_.flags & LIBSSH2_SFTP_ATTR_SIZE)
                    && fileAttrs_.filesize > maxEditorBytes) {
                    finishSftp(fileTooLarge);
                    return;
                }
                sftpState_ = request.operation == Operation::Read ? SftpState::OpenForEdit : SftpState::Open;
                continue;
            }
            break;
        }
        case SftpState::OpenForEdit: {
            auto &request = sftpRequests_.head();
            sftpHandle_ = libssh2_sftp_open(sftp_, request.path.constData(), LIBSSH2_FXF_READ | LIBSSH2_FXF_WRITE, 0);
            if (sftpHandle_) {
                request.writable = true;
                sftpState_ = SftpState::Read;
                continue;
            }
            rc = libssh2_session_last_errno(session_);
            if (rc != LIBSSH2_ERROR_EAGAIN) {
                sftpState_ = SftpState::Open; // Try again with just read access.
                continue;
            }
            break;
        }
        case SftpState::Open: {
            const auto &request = sftpRequests_.head();
            const bool list = request.operation == Operation::List;
            // Check write access to the original before staging a replacement.
            auto flags = request.operation == Operation::Write ? LIBSSH2_FXF_WRITE : LIBSSH2_FXF_READ;
            if (request.operation == Operation::Create) flags = LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL;
            sftpHandle_ = libssh2_sftp_open_ex(sftp_, request.path.constData(), request.path.size(), list ? 0 : flags,
                                               0666, list ? LIBSSH2_SFTP_OPENDIR : LIBSSH2_SFTP_OPENFILE);
            if (sftpHandle_) {
                if (list) sftpState_ = SftpState::List;
                else if (request.operation == Operation::Create) sftpState_ = SftpState::Close;
                else if (request.operation == Operation::Write) sftpState_ = SftpState::CloseProbe;
                else sftpState_ = SftpState::Read;
                continue;
            }
            rc = libssh2_session_last_errno(session_);
            break;
        }
        case SftpState::List: {
            LIBSSH2_SFTP_ATTRIBUTES attrs{};
            rc = libssh2_sftp_readdir(sftpHandle_, buffer, sizeof(buffer), &attrs);
            if (rc > 0) {
                QByteArray name(buffer, rc);
                if (name != "." && name != ".." && !name.contains('/') && !name.contains('\0')) {
                    entries_.append({name, (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
                                           && LIBSSH2_SFTP_S_ISDIR(attrs.permissions)});
                }
                continue;
            }
            if (rc != LIBSSH2_ERROR_EAGAIN) {
                transferError_ = sftpError(rc);
                sftpState_ = SftpState::Close;
                continue;
            }
            break;
        }
        case SftpState::Read: {
            auto &request = sftpRequests_.head();
            auto &contents = request.contents;
            rc = static_cast<int>(libssh2_sftp_read(sftpHandle_, buffer, sizeof(buffer)));
            if (rc > 0 && request.localFile) {
                if (request.localFile->write(buffer, rc) == rc) continue;
                transferError_ = localIoError;
                sftpState_ = SftpState::Close;
                continue;
            }
            if (rc > 0 && contents.size() + rc <= maxEditorBytes) {
                contents.append(buffer, rc);
                continue;
            }
            if (rc != LIBSSH2_ERROR_EAGAIN) {
                transferError_ = rc > 0 ? fileTooLarge : sftpError(rc);
                sftpState_ = SftpState::Close;
                continue;
            }
            break;
        }
        case SftpState::CloseProbe:
            rc = libssh2_sftp_close(sftpHandle_);
            if (rc != LIBSSH2_ERROR_EAGAIN) sftpHandle_ = nullptr;
            if (rc == 0) {
                const auto &path = sftpRequests_.head().path;
                tempPath_ = temporarySibling(path);
                sftpState_ = SftpState::CreateTemp;
                continue;
            }
            break;
        case SftpState::CreateTemp:
            sftpHandle_ = libssh2_sftp_open(sftp_, tempPath_.constData(),
                                            LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL | LIBSSH2_FXF_WRITE, 0600);
            if (sftpHandle_) {
                sftpState_ = SftpState::Write;
                continue;
            }
            rc = libssh2_session_last_errno(session_);
            break;
        case SftpState::Write: {
            auto &request = sftpRequests_.head();
            auto &data = request.contents;
            if (request.operation == Operation::Upload && written_ == data.size()) {
                data.resize(ioBatchBytes);
                const auto count = request.localFile->read(data.data(), data.size());
                if (count <= 0) {
                    if (count < 0) transferError_ = localIoError;
                    sftpState_ = SftpState::Close;
                    continue;
                }
                data.resize(count);
                written_ = 0;
            }
            if (written_ == data.size()) {
                sftpState_ = SftpState::SetMode;
                continue;
            }
            const auto chunk = qMin(ioBatchBytes, data.size() - written_);
            rc = static_cast<int>(libssh2_sftp_write(sftpHandle_, data.constData() + written_, chunk));
            if (rc > 0) {
                written_ += rc;
                continue;
            }
            if (rc == 0) rc = LIBSSH2_ERROR_EAGAIN;
            break;
        }
        case SftpState::SetMode: {
            LIBSSH2_SFTP_ATTRIBUTES mode{};
            mode.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
            mode.permissions = fileAttrs_.permissions & 0777;
            rc = libssh2_sftp_fsetstat(sftpHandle_, &mode);
            if (rc == 0) {
                sftpState_ = SftpState::Close;
                continue;
            }
            break;
        }
        case SftpState::Close:
            rc = libssh2_sftp_close_handle(sftpHandle_);
            if (rc != LIBSSH2_ERROR_EAGAIN) {
                sftpHandle_ = nullptr;
                if (!transferError_) transferError_ = sftpError(rc);
                const auto operation = sftpRequests_.head().operation;
                if (operation == Operation::Upload) {
                    sftpState_ = transferError_ ? SftpState::RemoveTemp : SftpState::StandardRename;
                    continue;
                }
                if (operation == Operation::Write) {
                    sftpState_ = transferError_ ? SftpState::RemoveTemp : SftpState::Rename;
                    continue;
                }
                finishSftp(transferError_);
                return;
            }
            break;
        case SftpState::Rename:
        case SftpState::StandardRename: {
            const auto &path = sftpRequests_.head().path;
            if (sftpState_ == SftpState::Rename) {
                rc = libssh2_sftp_posix_rename(sftp_, tempPath_.constData(), path.constData());
                if (rc == LIBSSH2_FX_OP_UNSUPPORTED) {
                    sftpState_ = SftpState::StandardRename;
                    continue;
                }
            } else if (sftpRequests_.head().operation == Operation::Upload) {
                rc = libssh2_sftp_rename_ex(sftp_, tempPath_.constData(), tempPath_.size(), path.constData(), path.size(), 0);
            } else {
                rc = libssh2_sftp_rename(sftp_, tempPath_.constData(), path.constData());
            }
            if (rc == 0) {
                finishSftp(0);
                return;
            }
            if (rc != LIBSSH2_ERROR_EAGAIN) {
                transferError_ = sftpError(rc);
                sftpState_ = SftpState::RemoveTemp;
                continue;
            }
            break;
        }
        case SftpState::RemoveTemp:
            rc = libssh2_sftp_unlink(sftp_, tempPath_.constData());
            if (rc != LIBSSH2_ERROR_EAGAIN) {
                finishSftp(transferError_);
                return;
            }
            break;
        }
        if (rc == LIBSSH2_ERROR_EAGAIN) {
            watchSessionWrite();
        } else if (sftpState_ == SftpState::Write || sftpState_ == SftpState::SetMode) {
            transferError_ = sftpError(rc);
            sftpState_ = SftpState::Close;
            continue;
        } else if (!sftpRequests_.isEmpty()) {
            finishSftp(sftpError(rc));
        } else {
            qWarning() << "Cannot initialize SFTP browsing:" << rc;
            sftpState_ = SftpState::Disabled;
        }
        return;
    }
    scheduleIoPump();
}

void SSHTerminal::closeSftp() {
    sftpState_ = SftpState::Disabled;
    sftpRequests_.clear();
    tempPath_.clear();
    written_ = 0;
    entries_.clear();
    transferError_ = 0;
    if (!sftpHome_.isEmpty()) {
        sftpHome_.clear();
        emit sftpHomeChanged();
    }
    if (sftpHandle_) {
        if (libssh2_sftp_close_handle(sftpHandle_) == LIBSSH2_ERROR_EAGAIN) {
            // The whole SSH connection is being discarded. Abort pending I/O
            // so libssh2 can release the handle without waiting on the peer.
            SshSocket::shutdown(sock_);
            libssh2_sftp_close_handle(sftpHandle_);
        }
        sftpHandle_ = nullptr;
    }
    if (sftp_) {
        if (libssh2_sftp_shutdown(sftp_) == LIBSSH2_ERROR_EAGAIN) {
            SshSocket::shutdown(sock_);
            libssh2_sftp_shutdown(sftp_);
        }
        sftp_ = nullptr;
    }
}

void SSHTerminal::readAvailableData() {
    if (!channel_ || !running_) return;

    char buffer[65536];  // 增大缓冲区

    // 循环读取所有可用数据
    qsizetype totalRead = 0;
    while (running_ && totalRead < ioBatchBytes) {
        // 读取标准输出
        ssize_t bytesRead = libssh2_channel_read(channel_, buffer, sizeof(buffer));

        if (bytesRead > 0) {
            totalRead += bytesRead;
            receiveBackendData(QByteArray(buffer,
                                          static_cast<int>(bytesRead)));
            continue;  // 继续尝试读取更多数据
        } else if (bytesRead == LIBSSH2_ERROR_EAGAIN) {
            watchSessionWrite();
            // 没有更多数据可读
            break;
        } else if (bytesRead < 0) {
            if (!libssh2_channel_eof(channel_)) {
                emit onSessionError(this);
                disconnect();
                QMessageBox::critical(this, tr("SSH Error"), tr("Read error"));
                return;
            }
            break;
        }

        // bytesRead == 0
        break;
    }

    // 读取标准错误
    totalRead = 0;
    while (running_ && totalRead < ioBatchBytes) {
        ssize_t bytesRead = libssh2_channel_read_stderr(channel_, buffer, sizeof(buffer));

        if (bytesRead > 0) {
            totalRead += bytesRead;
            receiveBackendData(QByteArray(buffer,
                                          static_cast<int>(bytesRead)));
            continue;
        } else if (bytesRead == LIBSSH2_ERROR_EAGAIN || bytesRead <= 0) {
            if (bytesRead == LIBSSH2_ERROR_EAGAIN) watchSessionWrite();
            break;
        }
    }

    // 检查连接是否关闭
    if (channel_ && libssh2_channel_eof(channel_)
        && !libssh2_poll_channel_read(channel_, 0) && !libssh2_poll_channel_read(channel_, 1)) {
        emit onSessionError(this);
        disconnect();
        QMessageBox::information(this, tr("SSH"), tr("Connection closed by remote host"));
    }
}

QString SSHTerminal::getKnownHostsPath() {
    QString homePath = QDir::homePath();
    QString sshDir = homePath + "/.ssh";

    QDir dir(sshDir);
    if (!dir.exists()) {
        dir.mkpath(sshDir);
    }

    return sshDir + "/known_hosts";
}

bool SSHTerminal::createSocket() {
    sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock_ == LIBSSH2_INVALID_SOCKET) {
        QMessageBox::critical(this, tr("SSH Error"),
            tr("Failed to create socket: %1").arg(SshSocket::lastError()));
        emit onSessionError(this);
        return false;
    }

    // 设置 socket 超时
#ifdef Q_OS_WIN
    DWORD timeout = 30000;
#else
    timeval timeout {30, 0};
#endif
    setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    setsockopt(sock_, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));

    SshSocket::suppressSigPipe(sock_);

    // 禁用 Nagle 算法，减少延迟
    int flag = 1;
    setsockopt(sock_, IPPROTO_TCP, TCP_NODELAY, (const char*)&flag, sizeof(flag));

    return true;
}

bool SSHTerminal::verifyHostKey() {
    LIBSSH2_KNOWNHOSTS *knownHosts = libssh2_knownhost_init(session_);
    if (!knownHosts) {
        qWarning() << "Failed to init known_hosts, continuing anyway";
        return true;
    }

    QString knownHostsPath = getKnownHostsPath();

    libssh2_knownhost_readfile(knownHosts, knownHostsPath.toUtf8().constData(),
                                LIBSSH2_KNOWNHOST_FILE_OPENSSH);

    size_t keyLen = 0;
    int keyType = 0;
    const char *key = libssh2_session_hostkey(session_, &keyLen, &keyType);

    if (!key) {
        libssh2_knownhost_free(knownHosts);
        failConnect(tr("Failed to get host key"));
        return false;
    }

    const char *fingerprint = libssh2_hostkey_hash(session_, LIBSSH2_HOSTKEY_HASH_SHA256);
    QString fingerprintStr;
    if (fingerprint) {
        QByteArray fp(fingerprint, 32);
        fingerprintStr = fp.toBase64();
        qDebug() << "Host fingerprint (SHA256):" << fingerprintStr;
    }

    int typeFlag = LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW;

    switch (keyType) {
        case LIBSSH2_HOSTKEY_TYPE_RSA:
            typeFlag |= LIBSSH2_KNOWNHOST_KEY_SSHRSA;
            break;
        case LIBSSH2_HOSTKEY_TYPE_DSS:
            typeFlag |= LIBSSH2_KNOWNHOST_KEY_SSHDSS;
            break;
#ifdef LIBSSH2_HOSTKEY_TYPE_ECDSA_256
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:
            typeFlag |= LIBSSH2_KNOWNHOST_KEY_ECDSA_256;
            break;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:
            typeFlag |= LIBSSH2_KNOWNHOST_KEY_ECDSA_384;
            break;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:
            typeFlag |= LIBSSH2_KNOWNHOST_KEY_ECDSA_521;
            break;
#endif
#ifdef LIBSSH2_HOSTKEY_TYPE_ED25519
        case LIBSSH2_HOSTKEY_TYPE_ED25519:
            typeFlag |= LIBSSH2_KNOWNHOST_KEY_ED25519;
            break;
#endif
        default:
            typeFlag |= LIBSSH2_KNOWNHOST_KEY_UNKNOWN;
            break;
    }

    struct libssh2_knownhost *host = nullptr;
    int checkResult = libssh2_knownhost_checkp(
        knownHosts,
        sessionData_.sshConfig.host.toUtf8().constData(),
        sessionData_.sshConfig.port,
        key, keyLen,
        typeFlag,
        &host
    );

    QString error;

    switch (checkResult) {
        case LIBSSH2_KNOWNHOST_CHECK_MATCH:
            qDebug() << "Host key verified";
            break;

        case LIBSSH2_KNOWNHOST_CHECK_NOTFOUND: {
            qDebug() << "New host, adding to known_hosts";

            int addResult = libssh2_knownhost_addc(
                knownHosts,
                sessionData_.sshConfig.host.toUtf8().constData(),
                nullptr, key, keyLen,
                nullptr, 0, typeFlag, nullptr
            );

            if (addResult == 0) {
                libssh2_knownhost_writefile(knownHosts, knownHostsPath.toUtf8().constData(),
                                            LIBSSH2_KNOWNHOST_FILE_OPENSSH);
                qDebug() << "Host key saved to" << knownHostsPath;
            }
            break;
        }

        case LIBSSH2_KNOWNHOST_CHECK_MISMATCH:
            error = tr("WARNING: HOST KEY MISMATCH!\n\n"
                   "The host key for '%1' has changed.\n"
                   "This could indicate a man-in-the-middle attack.\n\n"
                   "Fingerprint: %2\n\n"
                   "Remove the old entry from:\n%3")
                    .arg(sessionData_.sshConfig.host)
                    .arg(fingerprintStr)
                    .arg(knownHostsPath);
            break;

        default:
            qWarning() << "Known host check returned:" << checkResult;
            break;
    }

    // Error handlers may disconnect and free session_, which owns knownHosts.
    libssh2_knownhost_free(knownHosts);
    if (!error.isEmpty()) failConnect(error);
    return error.isEmpty();
}

void SSHTerminal::prepareX11() {
    // 本地 X11 探测可能等待外部进程。取消连接时只销毁 watcher，任务不持有终端。
    connectTimer_->stop();
    x11Watcher_ = new QFutureWatcher<X11Display>(this);
    QObject::connect(x11Watcher_, &QFutureWatcherBase::finished, this, [this]() {
        x11Display_ = x11Watcher_->result();
        x11Watcher_->deleteLater();
        x11Watcher_ = nullptr;
        connectStage_ = ConnectStage::X11;
        connectTimer_->start(sshStepTimeoutMs);
        pumpConnect();
    });
#ifdef Q_OS_WIN
    x11Watcher_->setFuture(WindowsX11Server::prepare());
#else
    x11Watcher_->setFuture(QtConcurrent::run([]() {
        UnixX11Display display;
        display.prepare();
        return display;
    }));
#endif
}

void SSHTerminal::useDefaultShell() {
    // 已请求 exec 的通道不能再请求 shell，需要重新打开通道。
    qDebug() << "Private D-Bus session unavailable; starting the default SSH shell";
    startupOutput_.clear();
    defaultShell_ = true;
    connectStage_ = ConnectStage::Free;
    connectTimer_->start(sshStepTimeoutMs);
}

void SSHTerminal::pumpConnect() {
    readNotifier_->setEnabled(false);
    writeNotifier_->setEnabled(false);
    const auto &config = sessionData_.sshConfig;
    const auto waitForSocket = [this](int rc) {
        if (rc != LIBSSH2_ERROR_EAGAIN) return false;
        const int directions = libssh2_session_block_directions(session_);
        readNotifier_->setEnabled(directions == 0 || (directions & LIBSSH2_SESSION_BLOCK_INBOUND));
        writeNotifier_->setEnabled(directions & LIBSSH2_SESSION_BLOCK_OUTBOUND);
        return true;
    };
    const auto lastError = [this]() {
        char *message = nullptr;
        libssh2_session_last_error(session_, &message, nullptr, 0);
        return message ? QString::fromUtf8(message) : QStringLiteral("Unknown");
    };

    while (connecting_) {
        int rc = 0;
        switch (connectStage_) {
        case ConnectStage::Handshake:
            rc = libssh2_session_handshake(session_, sock_);
            if (waitForSocket(rc)) return;
            if (rc != 0) return failConnect(tr("SSH handshake failed: %1").arg(lastError()));
            qDebug() << "SSH handshake completed";
            connectTimer_->stop();
            if (!verifyHostKey()) return;
            connectStage_ = !config.privateKeyPath.isEmpty() && QFile::exists(config.privateKeyPath)
                                ? ConnectStage::PublicKey : ConnectStage::Password;
            break;

        case ConnectStage::PublicKey: {
            const QString pubKeyPath = config.privateKeyPath + ".pub";
            rc = libssh2_userauth_publickey_fromfile(
                session_, config.username.toUtf8().constData(),
                QFile::exists(pubKeyPath) ? pubKeyPath.toUtf8().constData() : nullptr,
                config.privateKeyPath.toUtf8().constData(),
                config.passphrase.isEmpty() ? nullptr : config.passphrase.toUtf8().constData());
            if (waitForSocket(rc)) return;
            if (rc == 0) {
                qDebug() << "Public key authentication successful";
                connectStage_ = ConnectStage::Open;
            } else {
                qDebug() << "Public key authentication failed";
                connectStage_ = ConnectStage::Password;
            }
            break;
        }
        case ConnectStage::Password:
            rc = config.password.isEmpty() ? LIBSSH2_ERROR_AUTHENTICATION_FAILED
                                          : libssh2_userauth_password(session_, config.username.toUtf8().constData(),
                                                                      config.password.toUtf8().constData());
            if (waitForSocket(rc)) return;
            if (rc != 0) {
                return failConnect(tr("Authentication failed for user '%1'").arg(config.username));
            }
            qDebug() << "Password authentication successful";
            connectStage_ = ConnectStage::Open;
            break;

        case ConnectStage::Open:
            channel_ = libssh2_channel_open_session(session_);
            if (!channel_) {
                if (waitForSocket(libssh2_session_last_errno(session_))) return;
                return failConnect(tr("Failed to open channel: %1").arg(lastError()));
            }
            connectStage_ = ConnectStage::Pty;
            break;

        case ConnectStage::Pty: {
            static constexpr char term[] = "xterm-256color";
            rc = libssh2_channel_request_pty_ex(channel_, term, sizeof(term) - 1, nullptr, 0,
                                                screenColumnsCount(), screenLinesCount(), 0, 0);
            if (waitForSocket(rc)) return;
            if (rc != 0) return failConnect(tr("Failed to request PTY"));
            if (!defaultShell_) return prepareX11();
            connectStage_ = ConnectStage::X11;
            break;
        }
        case ConnectStage::X11: {
            const QByteArray protocol = x11Display_.authenticationProtocol();
            const QByteArray cookie = x11Display_.authenticationCookie();
            if (!x11Display_.lastError().isEmpty()) {
                qWarning() << "Local X11 server unavailable; continuing SSH session without X11:"
                           << x11Display_.lastError();
                connectStage_ = ConnectStage::Shell;
                break;
            }
            rc = cookie.isEmpty() ? libssh2_channel_x11_req(channel_, 0)
                                   : libssh2_channel_x11_req_ex(channel_, 0, protocol.constData(),
                                                               cookie.constData(), x11Display_.screen());
            if (waitForSocket(rc)) return;
            x11ForwardingEnabled_ = rc == 0;
            if (x11ForwardingEnabled_) {
                qDebug() << "X11 forwarding requested; local X server is ready on" << x11Display_.displayName();
            } else {
                qWarning() << "SSH server denied X11 forwarding; continuing without X11, error" << rc << lastError();
            }
            connectStage_ = x11ForwardingEnabled_ && !defaultShell_ ? ConnectStage::DbusExec : ConnectStage::Shell;
            break;
        }
        case ConnectStage::DbusExec: {
            // Keep sshd's shell as the PTY session leader. On hangup it receives SIGHUP
            // while dbus-run-session can still reap the login shell and stop its bus.
            static constexpr char command[] = R"(dbus-run-session -- sh -c 'test -n "$DISPLAY" && test -x "$SHELL" && printf "\000" && exec "$SHELL" -l'; exit)";
            rc = libssh2_channel_exec(channel_, command);
            if (waitForSocket(rc)) return;
            if (rc != 0) {
                useDefaultShell();
            } else {
                connectStage_ = ConnectStage::DbusRead;
            }
            break;
        }
        case ConnectStage::DbusRead: {
            // SSH accepting "exec" does not mean the bus started. Wait for the child's marker.
            char buffer[1024];
            const auto count = libssh2_channel_read(channel_, buffer, sizeof(buffer));
            if (waitForSocket(static_cast<int>(count))) return;
            if (count > 0) {
                startupOutput_.append(buffer, count);
                const auto marker = startupOutput_.indexOf('\0');
                if (marker >= 0) {
                    startupOutput_.remove(marker, 1);
                    return finishConnect();
                }
                if (startupOutput_.size() < sshPacketBytes) continue;
            }
            useDefaultShell();
            break;
        }
        case ConnectStage::Free:
            rc = libssh2_channel_free(channel_);
            if (waitForSocket(rc)) return;
            channel_ = nullptr;
            connectStage_ = ConnectStage::Open;
            break;

        case ConnectStage::Shell:
            rc = libssh2_channel_shell(channel_);
            if (waitForSocket(rc)) return;
            if (rc != 0) return failConnect(tr("Failed to start shell"));
            qDebug() << "SSH channel opened";
            return finishConnect();
        }
        // 只在切换阶段时重置超时，EAGAIN 重试不延长等待。
        connectTimer_->start(connectStage_ == ConnectStage::DbusRead ? 3000 : sshStepTimeoutMs);
    }
}

void SSHTerminal::writeToBackend(const QByteArray &data) {
    if (!channel_ || !running_ || data.isEmpty()) return;

    // Keep incoming input separate from a write awaiting an EAGAIN retry.
    // Retry on the direction requested by libssh2 without re-entering Qt.
    pendingWrite_.append(data);
    flushPendingWrite();
    scheduleBufferedReads();
}

void SSHTerminal::flushPendingWrite() {
    if (!channel_ || !running_) return;
    waitingForWriteWindow_ = false;

    qsizetype totalWritten = 0;
    while (!activeWrite_.isEmpty() || !pendingWrite_.isEmpty()) {
        if (totalWritten >= ioBatchBytes) {
            scheduleIoPump();
            return;
        }
        if (activeWrite_.isEmpty()) {
            activeWrite_ = pendingWrite_.left(sshPacketBytes);
            pendingWrite_.remove(0, activeWrite_.size());
        }
        const ssize_t written = libssh2_channel_write(
                channel_, activeWrite_.constData(), activeWrite_.size());

        if (written == LIBSSH2_ERROR_EAGAIN || written == 0) {
            waitingForWriteWindow_ = libssh2_channel_window_write(channel_) == 0;
            watchSessionWrite();
            return;
        }

        if (written < 0) {
            pendingWrite_.clear();
            activeWrite_.clear();
            emit onSessionError(this);
            return;
        }

        activeWrite_.remove(0, static_cast<int>(written));
        totalWritten += written;
    }
}

void SSHTerminal::onSocketWritable() {
    onSocketReadyRead();
}

void SSHTerminal::resizePty(int cols, int rows) {
    if (!running_ || !channel_) return;

    if (cols <= 0) {
        cols = 80;
    }
    if (rows <= 0) {
        rows = 24;
    }

    pendingPtySize_ = QSize(cols, rows);
    flushPendingResize();
    scheduleBufferedReads();
}

void SSHTerminal::flushPendingResize() {
    if (!channel_) return;
    while (activePtySize_.isValid() || pendingPtySize_.isValid()) {
        if (!activePtySize_.isValid()) {
            activePtySize_ = pendingPtySize_;
            pendingPtySize_ = QSize();
        }
        const int rc = libssh2_channel_request_pty_size(channel_, activePtySize_.width(), activePtySize_.height());
        if (rc == LIBSSH2_ERROR_EAGAIN) {
            watchSessionWrite();
            return;
        }
        if (rc != 0) {
            qWarning() << "Failed to resize SSH PTY to" << activePtySize_ << "error" << rc;
        }
        activePtySize_ = QSize();
    }
}

void SSHTerminal::syncPtySize() {
    resizePty(screenColumnsCount(), screenLinesCount());
}

// ====== X11 ======

void SSHTerminal::x11Callback(LIBSSH2_SESSION*,
                              LIBSSH2_CHANNEL* channel,
                              const char*, int,
                              void **abstract)
{
    auto *self = static_cast<SSHTerminal*>(*abstract);
    if (self) self->queueNewX11Channel(channel);
}

void SSHTerminal::queueNewX11Channel(LIBSSH2_CHANNEL *chan)
{
    if (!chan) return;

    pendingX11Chans_.push_back(chan);
    QTimer::singleShot(0, this, &SSHTerminal::drainPendingX11Channels);
}

void SSHTerminal::drainPendingX11Channels()
{
    std::vector<LIBSSH2_CHANNEL *> pending;
    pending.swap(pendingX11Chans_);

    for (LIBSSH2_CHANNEL *chan: pending) {
        if (running_ && channel_) {
            handleNewX11Channel(chan);
        } else {
            libssh2_channel_free(chan);
        }
    }
}

void SSHTerminal::handleNewX11Channel(LIBSSH2_CHANNEL *chan)
{
    const auto &x11Server = x11Display_;
    if (!x11ForwardingEnabled_) {
        libssh2_channel_free(chan);
        qWarning() << "Rejected X11 channel because no local X11 server is available";
        return;
    }

    // Bridge the SSH X11 child channel to the selected local X server.
#ifdef Q_OS_WIN
    libssh2_socket_t xsock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (xsock == LIBSSH2_INVALID_SOCKET) {
        libssh2_channel_free(chan);
        return;
    }

    // X11 mixes short requests, flushes and synchronous replies. Nagle on this
    // loopback hop can delay a request behind the previous request's TCP ACK.
    const int noDelay = 1;
    if (setsockopt(xsock, IPPROTO_TCP, TCP_NODELAY,
                   reinterpret_cast<const char *>(&noDelay), sizeof(noDelay)) != 0) {
        qWarning() << "Failed to disable Nagle on X11 socket:" << SshSocket::lastError();
    }

    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(x11Server.port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1

    if (::connect(xsock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        SshSocket::close(xsock);
        libssh2_channel_free(chan);
        qWarning() << "Failed to connect to local X server on" << x11Server.displayName();
        return;
    }

#else
    const libssh2_socket_t xsock = x11Server.connectSocket();
    if (xsock == LIBSSH2_INVALID_SOCKET) {
        libssh2_channel_free(chan);
        qWarning() << "Failed to connect to local X server at" << x11Server.displayName();
        return;
    }
#endif

    SshSocket::suppressSigPipe(xsock);
    if (!SshSocket::setNonBlocking(xsock)) {
        SshSocket::close(xsock);
        libssh2_channel_free(chan);
        return;
    }

    auto *xf = new X11Forward;
    xf->chan  = chan;
    xf->xsock = xsock;

    // 本地 -> 远端：读就绪，从 xsock 读，存入 toRemote，再 flush
    xf->notifier = new QSocketNotifier((qintptr)xsock, QSocketNotifier::Read, this);
    QObject::connect(xf->notifier, &QSocketNotifier::activated,
                     this, [this, xf](qintptr){
        char buf[16384];
        while (xf->toRemote.size() < ioBatchBytes) {
            const int capacity = int(qMin(qsizetype(sizeof(buf)), ioBatchBytes - xf->toRemote.size()));
            auto n = recv(xf->xsock, buf, capacity, 0);
            if (n > 0) {
                xf->toRemote.append(buf, n);
            } else if (n == 0) {
                closeX11Forward(xf);
                break;
            } else {
                int err = SshSocket::lastError();
                if (SshSocket::wouldBlock(err)) break;
                closeX11Forward(xf);
                break;
            }
        }
        if (!xf->closed) {
            flushX11ToRemote(xf);
        }
        purgeClosedX11Forwards();
        scheduleBufferedReads();
    });

    // 远端 -> 本地：写就绪（当 send() 返回 EWOULDBLOCK 时启用）
    xf->writable = new QSocketNotifier((qintptr)xsock, QSocketNotifier::Write, this);
    xf->writable->setEnabled(false);
    QObject::connect(xf->writable, &QSocketNotifier::activated,
                     this, [this, xf](qintptr){
        if (!xf->closed) {
            flushX11ToLocal(xf);
        }
        purgeClosedX11Forwards();
        // There may be SSH channel data buffered while the local server was
        // blocked, even though the SSH socket itself is no longer readable.
        scheduleIoPump();
    });

    x11Chans_.push_back(xf);
    qDebug() << "X11 channel bridged to local display" << x11Server.displayName();
    pumpRemoteX11();
    scheduleBufferedReads();
}

void SSHTerminal::pumpRemoteX11()
{
    char buf[16384];

    for (auto *xf : x11Chans_) {
        if (xf->closed) continue;

        // 远端可读 -> 累积到 toLocal
        qsizetype totalRead = 0;
        while (!xf->remoteEof && totalRead < ioBatchBytes && xf->toLocal.size() < ioBatchBytes) {
            const auto capacity = qMin(qsizetype(sizeof(buf)), ioBatchBytes - xf->toLocal.size());
            ssize_t r = libssh2_channel_read(xf->chan, buf, size_t(capacity));
            if (r > 0) {
                xf->toLocal.append(xf->requestFilter.filter(buf, qsizetype(r)));
                totalRead += r;
                // Deliver promptly instead of waiting for all remote drawing
                // traffic to stop before giving the local X server any data.
                flushX11ToLocal(xf);
                if (xf->closed) break;
                continue;
            } else if (r == LIBSSH2_ERROR_EAGAIN) {
                watchSessionWrite();
                break;
            } else if (r == 0) {
                // Zero is not an error. Drain final bytes before closing EOF.
                xf->remoteEof = libssh2_channel_eof(xf->chan) != 0;
                break;
            } else {
                closeX11Forward(xf);
                break;
            }
        }

        flushX11ToLocal(xf);
        if (!xf->closed && totalRead >= ioBatchBytes) scheduleIoPump();
    }
}

void SSHTerminal::flushX11ToLocal(X11Forward *xf)
{
    if (!xf || xf->closed) return;

    while (!xf->toLocal.isEmpty()) {
        auto w = send(xf->xsock, xf->toLocal.constData(), xf->toLocal.size(), SshSocket::sendFlags);
        if (w > 0) {
            xf->toLocal.remove(0, w);
        } else if (w == 0) {
            closeX11Forward(xf);
            break;
        } else {
            int err = SshSocket::lastError();
            if (SshSocket::wouldBlock(err)) {
                if (xf->writable) xf->writable->setEnabled(true);
                break;
            }
            closeX11Forward(xf);
            break;
        }
    }
    if (!xf->closed && xf->toLocal.isEmpty() && xf->writable) {
        xf->writable->setEnabled(false);
    }
    if (!xf->closed && xf->remoteEof && xf->toLocal.isEmpty()) {
        closeX11Forward(xf);
    }
}

void SSHTerminal::flushX11ToRemote(X11Forward *xf)
{
    if (!xf || xf->closed) return;
    xf->waitingForWindow = false;

    qsizetype totalWritten = 0;
    while (!xf->remoteWrite.isEmpty() || !xf->toRemote.isEmpty()) {
        if (totalWritten >= ioBatchBytes) {
            scheduleIoPump();
            break;
        }
        if (xf->remoteWrite.isEmpty()) {
            xf->remoteWrite = xf->toRemote.left(sshPacketBytes);
            xf->toRemote.remove(0, xf->remoteWrite.size());
        }
        const ssize_t w = libssh2_channel_write(xf->chan, xf->remoteWrite.constData(), xf->remoteWrite.size());
        if (w > 0) {
            xf->remoteWrite.remove(0, w);
            totalWritten += w;
            continue;
        } else if (w == LIBSSH2_ERROR_EAGAIN || w == 0) {
            xf->waitingForWindow = libssh2_channel_window_write(xf->chan) == 0;
            watchSessionWrite();
            break;
        } else {
            closeX11Forward(xf);
            break;
        }
    }
    if (!xf->closed && xf->notifier) {
        xf->notifier->setEnabled(xf->toRemote.size() < ioBatchBytes);
    }
}

void SSHTerminal::closeX11Forward(X11Forward *xf)
{
    if (!xf || xf->closed) return;

    xf->closed = true;

    if (xf->notifier) {
        xf->notifier->setEnabled(false);
        xf->notifier->deleteLater();
        xf->notifier = nullptr;
    }

    if (xf->writable) {
        xf->writable->setEnabled(false);
        xf->writable->deleteLater();
        xf->writable = nullptr;
    }

    if (xf->chan) {
        libssh2_channel_send_eof(xf->chan);
        libssh2_channel_free(xf->chan);
        xf->chan = nullptr;
    }

    if (xf->xsock != LIBSSH2_INVALID_SOCKET) {
        SshSocket::close(xf->xsock);
        xf->xsock = LIBSSH2_INVALID_SOCKET;
    }

    xf->toLocal.clear();
    xf->toRemote.clear();
    xf->remoteWrite.clear();
}

void SSHTerminal::purgeClosedX11Forwards()
{
    for (auto it = x11Chans_.begin(); it != x11Chans_.end();) {
        X11Forward *xf = *it;
        if (!xf->closed) {
            ++it;
            continue;
        }

        delete xf;
        it = x11Chans_.erase(it);
    }
}

void SSHTerminal::cleanup() {
    running_ = false;
    clearExec(tr("SSH session is disconnected."));
    directoryQuery_ = DirectoryQuery::Idle;
    directoryOutput_.clear();
    if (directoryChannel_) {
        libssh2_channel_free(directoryChannel_);
        directoryChannel_ = nullptr;
    }
    closeSftp();
    pendingWrite_.clear();
    activeWrite_.clear();
    waitingForWriteWindow_ = false;
    pendingPtySize_ = QSize();
    activePtySize_ = QSize();

    for (LIBSSH2_CHANNEL *chan: pendingX11Chans_) {
        libssh2_channel_free(chan);
    }
    pendingX11Chans_.clear();

    // 关闭 X11 子通道与本地 socket
    for (auto *xf : x11Chans_) {
        closeX11Forward(xf);
        delete xf;
    }
    x11Chans_.clear();
    x11ForwardingEnabled_ = false;

    if (channel_) {
        libssh2_channel_send_eof(channel_);
        libssh2_channel_close(channel_);
        libssh2_channel_free(channel_);
        channel_ = nullptr;
    }

    if (session_) {
        libssh2_session_disconnect(session_, "Normal shutdown");
        if (libssh2_session_free(session_) == LIBSSH2_ERROR_EAGAIN) {
            SshSocket::shutdown(sock_);
            libssh2_session_free(session_);
        }
        session_ = nullptr;
    }

    if (sock_ != LIBSSH2_INVALID_SOCKET) {
        SshSocket::close(sock_);
        sock_ = LIBSSH2_INVALID_SOCKET;
    }
}
