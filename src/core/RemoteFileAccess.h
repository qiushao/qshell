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

    [[nodiscard]] virtual bool isAvailable() const = 0;
    [[nodiscard]] virtual QByteArray initialRootPath() const = 0;
    [[nodiscard]] virtual qint64 maxEditorBytes() const = 0;
    [[nodiscard]] virtual QObject *sessionIdentity() const = 0;
    [[nodiscard]] virtual bool supportsFullFileManagement() const { return false; }
    [[nodiscard]] virtual bool supportsVersionControl() const { return false; }

    virtual void listDirectory(quint64 requestId, const QByteArray &path) = 0;
    virtual quint64 readFile(const QByteArray &path) = 0;
    virtual quint64 writeFile(const QByteArray &path, const QByteArray &contents) = 0;
    virtual void cancelRequest(quint64 requestId);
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
