#include "RemoteFileAccess.h"

void RemoteFileAccess::cancelRequest(quint64 requestId) {
    Q_UNUSED(requestId);
}

void RemoteFileAccess::executeGitCommand(const QByteArray &workingDirectory,
                                         const QStringList &arguments,
                                         QObject *context,
                                         const std::function<void(const RemoteCommandResult &)> &callback) {
    Q_UNUSED(workingDirectory);
    Q_UNUSED(arguments);
    Q_UNUSED(context);
    if (callback) {
        RemoteCommandResult result;
        result.transportError = tr("Git commands are not supported in this session.");
        callback(result);
    }
}
