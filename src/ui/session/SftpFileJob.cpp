#include "SftpFileJob.h"

#include <QTimer>
#include <QUuid>
#ifdef Q_OS_WIN
#include <QRegularExpression>
#endif

namespace {
bool validLocalName(const QByteArray &name) {
    const auto text = QString::fromUtf8(name);
    if (text.toUtf8() != name || name.isEmpty() || name == "." || name == ".." || name.contains('/')) return false;
#ifdef Q_OS_WIN
    static const QRegularExpression invalid(R"rx([<>:"/\\|?*\x00-\x1f]|[. ]$|^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$))rx",
                                             QRegularExpression::CaseInsensitiveOption);
    if (invalid.match(text).hasMatch()) return false;
#endif
    return true;
}
}

void SftpFileJob::start(SSHTerminal *terminal, Action action, const QList<Item> &items) {
    terminal_ = terminal;
    action_ = action;
    sources_ = items;
    next();
}

void SftpFileJob::beginUpload(const Item &item) {
    // Avoid transferring an entire tree just to discover a name collision.
    // Exclusive publication still protects against files created during upload.
    terminal_->manageFile(Operation::Inspect, item.remote, this, [this, item](int error, const auto &, const auto &) {
        if (!error) return fail(tr("Already exists: %1").arg(QString::fromUtf8(item.remote)));
        if (error != LIBSSH2_FX_NO_SUCH_FILE && error != LIBSSH2_FX_NO_SUCH_PATH)
            return remoteError(item.remote, error);
        if (!QFileInfo(item.local).isDir()) return upload(item);
        const auto temporary = item.remote.first(item.remote.lastIndexOf('/') + 1) + ".qshell-" +
                               QUuid::createUuid().toByteArray(QUuid::Id128);
        pending_.append({{temporary, {}}, Operation::Rename, item.remote});
        upload({temporary, item.local});
    });
}

void SftpFileJob::next() {
    if (pending_.isEmpty()) {
        if (sources_.isEmpty()) return emit finished(error_);
        const auto item = sources_.takeFirst();
        if (action_ == Upload) return beginUpload(item);
        return inspect(item);
    }
    const auto step = pending_.takeFirst();
    switch (step.operation) {
    case Operation::Upload: upload(step.item); break;
    case Operation::Inspect: inspect(step.item); break;
    case Operation::List: list(step.item); break;
    default: command(step); break;
    }
}

void SftpFileJob::fail(const QString &error) {
    error_ = error;
    sources_.clear();
    pending_.swap(cleanup_);
    cleanup_.clear();
    QTimer::singleShot(0, this, &SftpFileJob::next);
}

void SftpFileJob::remoteError(const QByteArray &path, int error) {
    fail(tr("%1 (SFTP error %2)").arg(QString::fromUtf8(path)).arg(error));
}

void SftpFileJob::upload(const Item &item) {
    const QFileInfo info(item.local);
    if (info.isSymLink() || info.isJunction() || (!info.isDir() && !info.isFile())) {
        fail(tr("Cannot copy this file type: %1").arg(item.local));
        return;
    }
    if (info.isDir()) {
        if (!info.isReadable()
#ifdef Q_OS_UNIX
            || !info.isExecutable()
#endif
        ) {
            fail(tr("Cannot read directory: %1").arg(item.local));
            return;
        }
        const auto children = QDir(item.local).entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot);
        for (const auto &child : children)
            pending_.prepend({{item.remote + '/' + child.fileName().toUtf8(), child.filePath()}, Operation::Upload, {}});
        command({item, Operation::Mkdir, {}});
        return;
    }
    auto file = QSharedPointer<QFile>::create(item.local);
    if (!file->open(QIODevice::ReadOnly)) {
        fail(file->errorString() + "\n" + item.local);
        return;
    }
    command({item, Operation::Upload, {}}, file);
}

void SftpFileJob::inspect(const Item &item) {
    terminal_->manageFile(Operation::Inspect, item.remote, this, [this, item](int error, const auto &, const auto &attrs) {
        if (error) return remoteError(item.remote, error);
        if (!(attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
            return fail(tr("Unknown file type: %1").arg(QString::fromUtf8(item.remote)));
        }
        const bool dir = LIBSSH2_SFTP_S_ISDIR(attrs.permissions);
        if (action_ == Delete) {
            if (dir) pending_.prepend({item, Operation::Rmdir, {}});
            pending_.prepend({item, dir ? Operation::List : Operation::Unlink, {}});
            return next();
        }
        if (!validLocalName(item.remote.mid(item.remote.lastIndexOf('/') + 1))) {
            return fail(tr("Invalid local filename: %1").arg(QString::fromUtf8(item.remote)));
        }
        if (dir) {
            if (!QDir().mkdir(item.local)) return fail(tr("Cannot create directory: %1").arg(item.local));
            return list(item);
        }
        if (!LIBSSH2_SFTP_S_ISREG(attrs.permissions))
            return fail(tr("Cannot copy this file type: %1").arg(QString::fromUtf8(item.remote)));
        auto file = QSharedPointer<QFile>::create(item.local);
        if (!file->open(QIODevice::WriteOnly | QIODevice::NewOnly)) return fail(file->errorString() + "\n" + item.local);
        command({item, Operation::Download, {}}, file);
    });
}

void SftpFileJob::list(const Item &item) {
    terminal_->manageFile(Operation::List, item.remote, this, [this, item](int error, const auto &entries, const auto &) {
        if (error) return remoteError(item.remote, error);
        for (const auto &entry : entries) {
            const auto local = action_ == Delete ? QString() : QDir(item.local).filePath(QString::fromUtf8(entry.name));
            pending_.prepend({{item.remote + '/' + entry.name, local}, Operation::Inspect, {}});
        }
        next();
    });
}

void SftpFileJob::command(const Step &step, const QSharedPointer<QFile> &file) {
    terminal_->manageFile(step.operation, step.item.remote, this, [this, step, file](int error, const auto &, const auto &) {
        if (!error_.isEmpty()) return next(); // Best-effort cleanup of our unpublished directory.
        if (error == SSHTerminal::localIoError && file) return fail(file->errorString() + "\n" + file->fileName());
        if (error) return remoteError(step.destination.isEmpty() ? step.item.remote : step.destination, error);
        if (step.operation == Operation::Download) {
            if (!file->flush()) return fail(file->errorString() + "\n" + file->fileName());
            file->close();
        }
        if (step.operation == Operation::Mkdir) cleanup_.prepend({step.item, Operation::Rmdir, {}});
        if (step.operation == Operation::Upload && !cleanup_.isEmpty()) cleanup_.prepend({step.item, Operation::Unlink, {}});
        if (step.operation == Operation::Rename) cleanup_.clear();
        next();
    }, step.destination, file);
}
