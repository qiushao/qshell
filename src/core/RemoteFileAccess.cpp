#include "RemoteFileAccess.h"

void RemoteFileAccess::cancelRequest(quint64 requestId) {
    Q_UNUSED(requestId);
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
