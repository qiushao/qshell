#ifndef QSHELL_DEVICE_FILE_ACCESS_H
#define QSHELL_DEVICE_FILE_ACCESS_H

#include "RemoteFileAccess.h"
#include <QHash>

class QProcess;

class DeviceFileAccess final : public RemoteFileAccess {
public:
    DeviceFileAccess(QString target, bool hdc, QObject *parent);
    void setAvailable(bool available);
    [[nodiscard]] bool isAvailable() const override { return available_; }
    [[nodiscard]] QByteArray initialRootPath() const override { return "/"; }
    [[nodiscard]] qint64 maxEditorBytes() const override { return 8 * 1024 * 1024; }
    [[nodiscard]] QObject *sessionIdentity() const override { return parent(); }
    [[nodiscard]] bool supportsFullFileManagement() const override { return true; }

    void queryWorkingDirectory(qint64 pid, const std::function<void(QByteArray)> &callback);
    void listDirectory(quint64 requestId, const QByteArray &path) override;
    quint64 readFile(const QByteArray &path) override;
    quint64 writeFile(const QByteArray &path, const QByteArray &contents) override;
    void cancelRequest(quint64 requestId) override;
    void inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback) override;
    void createDirectory(const QByteArray &path, QObject *context, const FileOperationCallback &callback) override;
    void createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback) override;
    void renamePath(const QByteArray &path, const QByteArray &destination, QObject *context,
                    const FileOperationCallback &callback) override;
    void deletePaths(const QList<QByteArray> &paths, QObject *context, const TransferProgressCallback &onProgress,
                     const FileOperationCallback &callback) override;
    void downloadPaths(const QList<RemoteFileTransferItem> &items, QObject *context,
                       const TransferProgressCallback &onProgress, const FileOperationCallback &callback) override;
    void uploadPaths(const QList<RemoteFileTransferItem> &items, QObject *context,
                     const TransferProgressCallback &onProgress, const FileOperationCallback &callback) override;

private:
    [[nodiscard]] QStringList shell(const QString &command) const;
    [[nodiscard]] QStringList sendFile(const QString &local, const QByteArray &remote) const;
    using ResultCallback = std::function<void(const QByteArray &, const QString &, int)>;
    void run(const QStringList &arguments, QObject *context, const ResultCallback &callback,
             const QByteArray &input = {}, quint64 requestId = 0);
    void modify(const QString &command, QObject *context, const FileOperationCallback &callback);
    void transfer(const QList<RemoteFileTransferItem> &items, int index, bool upload, QObject *context,
                  const TransferProgressCallback &onProgress, const FileOperationCallback &callback);

    const QString target_;
    const bool hdc_;
    bool available_ = false;
    quint64 nextRequest_ = 0;
    QHash<quint64, QProcess *> requests_;
};

#endif // QSHELL_DEVICE_FILE_ACCESS_H
