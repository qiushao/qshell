#include "RemoteFileAccess.h"

void RemoteFileAccess::cancelRequest(quint64 requestId) {
    Q_UNUSED(requestId);
}

void RemoteFileAccess::inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback) {
    Q_UNUSED(path);
    Q_UNUSED(context);
    if (callback) {
        callback(tr("File management is not supported in this session."), {});
    }
}

void RemoteFileAccess::createDirectory(const QByteArray &path, QObject *context, const FileOperationCallback &callback) {
    Q_UNUSED(path);
    Q_UNUSED(context);
    if (callback) {
        callback(tr("File management is not supported in this session."));
    }
}

void RemoteFileAccess::createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback) {
    Q_UNUSED(path);
    Q_UNUSED(context);
    if (callback) {
        callback(tr("File management is not supported in this session."));
    }
}

void RemoteFileAccess::renamePath(const QByteArray &path,
                                  const QByteArray &destination,
                                  QObject *context,
                                  const FileOperationCallback &callback) {
    Q_UNUSED(path);
    Q_UNUSED(destination);
    Q_UNUSED(context);
    if (callback) {
        callback(tr("File management is not supported in this session."));
    }
}

void RemoteFileAccess::deletePaths(const QList<QByteArray> &paths,
                                   QObject *context,
                                   const TransferProgressCallback &onProgress,
                                   const FileOperationCallback &callback) {
    Q_UNUSED(paths);
    Q_UNUSED(context);
    Q_UNUSED(onProgress);
    if (callback) {
        callback(tr("File management is not supported in this session."));
    }
}

void RemoteFileAccess::downloadPaths(const QList<RemoteFileTransferItem> &items,
                                     QObject *context,
                                     const TransferProgressCallback &onProgress,
                                     const FileOperationCallback &callback) {
    Q_UNUSED(items);
    Q_UNUSED(context);
    Q_UNUSED(onProgress);
    if (callback) {
        callback(tr("File management is not supported in this session."));
    }
}

void RemoteFileAccess::uploadPaths(const QList<RemoteFileTransferItem> &items,
                                   QObject *context,
                                   const TransferProgressCallback &onProgress,
                                   const FileOperationCallback &callback) {
    Q_UNUSED(items);
    Q_UNUSED(context);
    Q_UNUSED(onProgress);
    if (callback) {
        callback(tr("File management is not supported in this session."));
    }
}

void RemoteFileAccess::executeVcsCommand(Vcs vcs,
                                         const QByteArray &workingDirectory,
                                         const QStringList &arguments,
                                         QObject *context,
                                         const std::function<void(const RemoteCommandResult &)> &callback) {
    Q_UNUSED(workingDirectory);
    Q_UNUSED(arguments);
    Q_UNUSED(context);
    if (callback) {
        RemoteCommandResult result;
        result.transportError = tr("%1 commands are not supported in this session.").arg(vcs == Vcs::Git ? "Git" : "SVN");
        callback(result);
    }
}
