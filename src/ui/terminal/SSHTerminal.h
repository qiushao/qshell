#ifndef QSHELL_SSH_TERMINAL_H
#define QSHELL_SSH_TERMINAL_H

#include "BaseTerminal.h"
#include "core/RemoteFileAccess.h"
#include "core/datatype.h"
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QHostAddress>
#include <QHostInfo>
#include <QSocketNotifier>

#include "SshSocket.h"
#include "X11RequestFilter.h"
#include <libssh2_sftp.h>
#include <QQueue>
#include <QPointer>
#include <QSharedPointer>
#include <functional>
#include <vector>
#ifdef Q_OS_WIN
#include "WindowsX11Server.h"
#else
#include "UnixX11Display.h"
#endif

using SftpEntry = RemoteFileEntry;
class QTimer;

class SSHTerminal : public BaseTerminal {
    Q_OBJECT
public:
    explicit SSHTerminal(const SessionData &session, QWidget *parent = nullptr);
    ~SSHTerminal() override;
    void connect() override;
    void disconnect() override;
    [[nodiscard]] bool isConnecting() const override { return connecting_; }
    RemoteFileAccess *remoteFileAccess() override;
    bool hasX11Clients() const { return !x11Chans_.empty(); }
    const QByteArray &sftpHome() const { return sftpHome_; }
    void listDirectory(quint64 requestId, const QByteArray &path);

    enum class Operation { List, Read, Write, Inspect, Mkdir, Create, Rename, Unlink, Rmdir, Download, Upload };
    using FileResult = std::function<void(int, const QList<SftpEntry> &, const LIBSSH2_SFTP_ATTRIBUTES &)>;
    void manageFile(Operation operation, const QByteArray &path, QObject *context, FileResult result,
                    const QByteArray &destination = {}, const QSharedPointer<QFile> &localFile = {});
    using CommandResult = std::function<void(const RemoteCommandResult &)>;
    void executeCommand(const QByteArray &command, QObject *context, const CommandResult &result);
    static constexpr int localIoError = -1002;

    quint64 readFile(const QByteArray &path);
    quint64 writeFile(const QByteArray &path, const QByteArray &contents);
    static constexpr int fileTooLarge = -1000;
    static constexpr int notRegularFile = -1001;
    static constexpr int maxEditorBytes = 8 * 1024 * 1024;

signals:
    void fileTransferred(quint64 requestId, const QByteArray &contents, int error, bool writable);
    void sftpHomeChanged();
    void directoryListed(quint64 requestId, const QList<SftpEntry> &entries, int error);

protected:
    [[nodiscard]] bool canQueryWorkingDirectory() const override;
    void requestWorkingDirectory() override;
    void writeToBackend(const QByteArray &data) override;

private:
    bool createSocket();
    void onHostResolved(const QHostInfo &info);
    void connectNextAddress();
    void onTcpConnectFinished(bool timedOut);
    void finishConnect();
    void abortConnecting();
    void startHandshake();
    void pumpConnect();
    void failConnect(const QString &message);
    bool verifyHostKey();
    void prepareX11();
    void useDefaultShell();

    static QString getKnownHostsPath();
    void cleanup();
    void resizePty(int cols, int rows);
    void syncPtySize();
    void flushPendingResize();
    void readAvailableData();

private slots:
    void onSocketReadyRead();
    void onSocketWritable();

private:
    void flushPendingWrite();
    void scheduleIoPump();
    void scheduleBufferedReads(bool sftpPumped = false);
    void watchSessionWrite();
    void pumpWorkingDirectory();
    enum class DirectoryQuery { Idle, Open, Exec, Read, Close };
    DirectoryQuery directoryQuery_ = DirectoryQuery::Idle;
    LIBSSH2_CHANNEL *directoryChannel_ = nullptr;
    QByteArray directoryOutput_;

    void pumpExec();
    void finishExec(const QString &transportError = {});
    void clearExec(const QString &transportError);
    struct ExecRequest {
        QByteArray command;
        QPointer<QObject> context;
        bool hasContext = false;
        CommandResult result;
        bool stdoutTruncated = false;
    };
    enum class ExecState { Idle, Open, Exec, Read, Close, WaitClosed, Free };
    ExecState execState_ = ExecState::Idle;
    LIBSSH2_CHANNEL *execChannel_ = nullptr;
    QQueue<ExecRequest> execRequests_;
    QByteArray execStdout_;
    QByteArray execStderr_;
    QString execTransportError_;
    int execExitCode_ = -1;

    void pumpSftp();
    struct SftpRequest {
        Operation operation;
        quint64 id;
        QByteArray path;
        QByteArray contents;
        bool writable = false;
        QByteArray destination;
        QSharedPointer<QFile> localFile;
        QPointer<QObject> context;
        FileResult result;
    };
    void enqueueSftp(const SftpRequest &request);
    void finishSftp(int error);
    int sftpError(int rc) const;
    void closeSftp();

    enum class SftpState { Disabled, Init, ResolveHome, Idle, Dispatch, Stat, OpenForEdit, Open, List, Read, CloseProbe,
                           CreateTemp, Write, SetMode, Close, Rename, StandardRename, RemoveTemp };
    SftpState sftpState_ = SftpState::Disabled;
    LIBSSH2_SFTP *sftp_ = nullptr;
    LIBSSH2_SFTP_HANDLE *sftpHandle_ = nullptr;
    QByteArray sftpHome_;
    QQueue<SftpRequest> sftpRequests_;
    quint64 nextFileRequest_ = 0;
    QList<SftpEntry> entries_;
    int transferError_ = 0;
    qsizetype written_ = 0;
    QByteArray tempPath_;
    LIBSSH2_SFTP_ATTRIBUTES fileAttrs_{};
    RemoteFileAccess *fileAccess_ = nullptr;

private:
    struct X11Forward {
        LIBSSH2_CHANNEL *chan = nullptr;
        libssh2_socket_t xsock = LIBSSH2_INVALID_SOCKET;
        QSocketNotifier *notifier = nullptr;
        QSocketNotifier *writable = nullptr;
        QByteArray toLocal;
        X11RequestFilter requestFilter;
        QByteArray toRemote;
        // Keep the arguments of an EAGAIN write stable while new data queues.
        QByteArray remoteWrite;
        bool waitingForWindow = false;
        bool remoteEof = false;
        bool closed = false;
    };

    static void x11Callback(LIBSSH2_SESSION *session,
                            LIBSSH2_CHANNEL *channel,
                            const char *shost, int sport,
                            void **abstract);
    void queueNewX11Channel(LIBSSH2_CHANNEL *chan);
    void drainPendingX11Channels();
    void handleNewX11Channel(LIBSSH2_CHANNEL *chan);
    void pumpRemoteX11();
    static void flushX11ToLocal(X11Forward *xf);
    void flushX11ToRemote(X11Forward *xf);
    static void closeX11Forward(X11Forward *xf);
    void purgeClosedX11Forwards();

private:
    libssh2_socket_t sock_ = LIBSSH2_INVALID_SOCKET;
    enum class ConnectStage { Handshake, PublicKey, Password, Open, Pty, X11, DbusExec, DbusRead, Free, Shell };
    ConnectStage connectStage_ = ConnectStage::Handshake;
    QByteArray startupOutput_;
    bool defaultShell_ = false;
    bool connecting_ = false;
    int hostLookupId_ = -1;
    QList<QHostAddress> pendingAddresses_;
    QSocketNotifier *connectNotifier_ = nullptr;
    QTimer *connectTimer_ = nullptr;
    LIBSSH2_SESSION *session_ = nullptr;
    LIBSSH2_CHANNEL *channel_ = nullptr;
    bool running_ = false;
    bool x11ForwardingEnabled_ = false;
    QSocketNotifier *readNotifier_ = nullptr;
    QSocketNotifier *writeNotifier_ = nullptr;
    QByteArray pendingWrite_;
    QByteArray activeWrite_;
    bool waitingForWriteWindow_ = false;
    bool ioPumpScheduled_ = false;
    QSize pendingPtySize_;
    QSize activePtySize_;

    std::vector<LIBSSH2_CHANNEL *> pendingX11Chans_;
    std::vector<X11Forward *> x11Chans_;
#ifdef Q_OS_WIN
    using X11Display = WindowsX11Server::Display;
#else
    using X11Display = UnixX11Display;
#endif
    X11Display x11Display_;
    QFutureWatcher<X11Display> *x11Watcher_ = nullptr;
};

#endif // QSHELL_SSH_TERMINAL_H
