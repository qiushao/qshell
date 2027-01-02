#ifndef QSHELL_REMOTE_FILE_ACCESS_H
#define QSHELL_REMOTE_FILE_ACCESS_H

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>

struct RemoteFileEntry {
    QByteArray name;
    bool directory = false;
    bool isRoot = false; // An absolute directory exposed when its parents cannot be listed.
};

enum class RemoteFileType {
    File,
    Directory,
    Symlink,
    Other
};

struct RemoteFileInfo {
    bool hasType = false;
    RemoteFileType type = RemoteFileType::Other;
    bool hasPermissions = false;
    quint32 permissions = 0;
    bool hasSize = false;
    quint64 size = 0;
    bool hasOwnerGroup = false;
    QString owner;
    QString group;
    bool hasModifiedTime = false;
    qint64 modifiedTimeSecs = 0;
};

struct RemoteFileTransferItem {
    QByteArray remotePath;
    QString localPath;
};

enum class Vcs { Git, Svn };

struct RemoteCommandResult {
    int exitCode = -1;
    QByteArray standardOutput;
    QByteArray standardError;
    QString transportError;
    bool standardOutputTruncated = false;
};

enum class RemoteFileError {
    None,
    FileTooLarge,
    NotRegularFile,
    PermissionDenied,
    Disconnected,
    Busy,
    UnconfirmedSave,
    Other
};

class RemoteFileAccess : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~RemoteFileAccess() override = default;

    using FileOperationCallback = std::function<void(const QString &error)>;
    using InspectCallback = std::function<void(const QString &error, const RemoteFileInfo &info)>;
    using TransferProgressCallback = std::function<void(const QString &stage, qint64 transferred, qint64 total)>;

    [[nodiscard]] virtual bool isAvailable() const = 0;
    [[nodiscard]] virtual QByteArray initialRootPath() const = 0;
    [[nodiscard]] virtual qint64 maxEditorBytes() const = 0;
    [[nodiscard]] virtual QObject *sessionIdentity() const = 0;
    [[nodiscard]] virtual bool supportsFullFileManagement() const { return false; }
    [[nodiscard]] virtual bool isLocalFileSystem() const { return false; }
    [[nodiscard]] virtual bool supportsVersionControl() const { return false; }

    virtual void listDirectory(quint64 requestId, const QByteArray &path) = 0;
    virtual quint64 readFile(const QByteArray &path) = 0;
    virtual quint64 writeFile(const QByteArray &path, const QByteArray &contents) = 0;
    virtual void cancelRequest(quint64 requestId);
    virtual void inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback);
    virtual void createDirectory(const QByteArray &path, QObject *context, const FileOperationCallback &callback);
    virtual void createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback);
    virtual void renamePath(const QByteArray &path,
                            const QByteArray &destination,
                            QObject *context,
                            const FileOperationCallback &callback);
    virtual void deletePaths(const QList<QByteArray> &paths,
                             QObject *context,
                             const TransferProgressCallback &onProgress,
                             const FileOperationCallback &callback);
    virtual void downloadPaths(const QList<RemoteFileTransferItem> &items,
                               QObject *context,
                               const TransferProgressCallback &onProgress,
                               const FileOperationCallback &callback);
    virtual void uploadPaths(const QList<RemoteFileTransferItem> &items,
                             QObject *context,
                             const TransferProgressCallback &onProgress,
                             const FileOperationCallback &callback);
    void executeGitCommand(const QByteArray &workingDirectory,
                           const QStringList &arguments,
                           QObject *context,
                           const std::function<void(const RemoteCommandResult &)> &callback) {
        executeVcsCommand(Vcs::Git, workingDirectory, arguments, context, callback);
    }
    virtual void executeVcsCommand(Vcs vcs,
                                   const QByteArray &workingDirectory,
                                   const QStringList &arguments,
                                   QObject *context,
                                   const std::function<void(const RemoteCommandResult &)> &callback);

signals:
    void availabilityChanged();
    void directoryListed(quint64 requestId,
                         const QList<RemoteFileEntry> &entries,
                         const QString &error,
                         int rawErrorCode = 0);
    void fileTransferred(quint64 requestId,
                         const QByteArray &contents,
                         RemoteFileError errorCode,
                         const QString &errorMessage,
                         bool writable);
    void requestProgress(quint64 requestId,
                         const QString &stage,
                         qint64 transferred,
                         qint64 total);
};

#endif// QSHELL_REMOTE_FILE_ACCESS_H
