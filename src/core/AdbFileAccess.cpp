#include "AdbFileAccess.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QUuid>
#include <utility>

namespace {
QString quote(const QByteArray &path) {
    return "'" + QString::fromUtf8(path).replace("'", "'\\''") + "'";
}

QStringList shell(const QString &command) {
    return {"shell", "-T", command};
}

QString alreadyExists(const QByteArray &path) {
    return QCoreApplication::translate("SftpFileJob", "Already exists: %1").arg(QString::fromUtf8(path));
}

// Toybox mv -n returns success even if the destination already exists.
QString moveNew(const QByteArray &source, const QByteArray &destination) {
    const auto from = quote(source);
    return "mv -nT " + from + " " + quote(destination) +
           " && { if [ -e " + from + " ] || [ -L " + from + " ]; then exit 42; fi; }";
}
} // namespace

AdbFileAccess::AdbFileAccess(QString serial, QObject *parent) : RemoteFileAccess(parent), serial_(std::move(serial)) {}

void AdbFileAccess::setAvailable(bool available) {
    if (available_ == available) return;
    available_ = available;
    if (!available) {
        requests_.clear();
        for (auto *process : findChildren<QProcess *>()) {
            process->disconnect(this);
            process->kill();
            process->deleteLater();
        }
    }
    emit availabilityChanged();
}

void AdbFileAccess::run(const QStringList &arguments, QObject *context, const ResultCallback &callback,
                        const QByteArray &input, quint64 requestId) {
    if (!available_) {
        QTimer::singleShot(0, context ? context : this, [callback]() {
            callback({}, tr("Session is disconnected."), -1);
        });
        return;
    }
    auto *process = new QProcess(this);
    if (requestId) requests_.insert(requestId, process);
    const QPointer<QObject> guard(context ? context : this);
    const auto finish = [this, process, guard, callback, requestId](int code, const QString &error) {
        process->deleteLater();
        if (requestId && !requests_.remove(requestId)) return;
        if (guard) callback(process->readAllStandardOutput(), error, code);
    };
    connect(process, &QProcess::errorOccurred, this, [process, finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(-1, process->errorString());
    });
    connect(process, &QProcess::finished, this, [process, finish](int code, QProcess::ExitStatus status) {
        if (status != QProcess::NormalExit) code = -1;
        QString error;
        if (code != 0) {
            error = QString::fromUtf8(process->readAllStandardError()).trimmed();
            if (error.isEmpty()) error = tr("%1 process terminated abnormally.").arg("adb");
        }
        finish(code, error);
    });
    if (context) connect(context, &QObject::destroyed, process, &QProcess::kill);
    if (arguments.first() == "shell") QTimer::singleShot(30000, process, &QProcess::kill);
    process->start("adb", QStringList{"-s", serial_} + arguments);
    if (!input.isEmpty()) process->write(input);
    process->closeWriteChannel();
}

void AdbFileAccess::cancelRequest(quint64 requestId) {
    if (auto *process = requests_.take(requestId)) process->kill();
}

void AdbFileAccess::queryWorkingDirectory(qint64 pid, const std::function<void(QByteArray)> &callback) {
    run(shell("readlink /proc/" + QString::number(pid) + "/cwd"), this,
        [callback](QByteArray path, const QString &error, int) {
            if (path.endsWith('\n')) path.chop(1);
            callback(error.isEmpty() && path.startsWith('/') ? path : QByteArray());
        });
}

void AdbFileAccess::listDirectory(quint64 requestId, const QByteArray &path) {
    // NUL-delimited names preserve whitespace and newlines. Follow directory links such as /sdcard.
    const auto command = "cd " + quote(path) +
            R"( && find -L . -maxdepth 1 -mindepth 1 \( -type d -printf 'D%f\0' -o -printf 'F%f\0' \))";
    run(shell(command), this, [this, requestId](const QByteArray &output, const QString &error, int code) {
        QList<RemoteFileEntry> entries;
        for (const auto &record : output.split('\0')) {
            if (record.isEmpty()) continue;
            const auto name = record.mid(1);
            if (name.isEmpty() || name == "." || name == ".." || name.contains('/') ||
                QString::fromUtf8(name).toUtf8() != name) continue;
            entries.append({name, record.startsWith('D')});
        }
        // SELinux may deny stat on individual entries even when the directory itself is readable.
        emit directoryListed(requestId, entries, code == 1 && !entries.isEmpty() ? QString() : error);
    });
}

quint64 AdbFileAccess::readFile(const QByteArray &path) {
    const auto id = ++nextRequest_;
    const auto command = "p=" + quote(path) + "; limit=" + QString::number(maxEditorBytes()) + R"sh(
[ -f "$p" ] || exit 41
size=$(stat -Lc %s "$p") || exit 1
[ "$size" -le "$limit" ] || exit 43
if [ -w "$p" ] && [ ! -L "$p" ] && [ -w "${p%/*}/" ]; then printf W; else printf R; fi
head -c $((limit+1)) "$p")sh";
    run(shell(command), this, [this, id](const QByteArray &data, const QString &error, int code) {
        if (code == 41) emit fileTransferred(id, {}, RemoteFileError::NotRegularFile, {}, false);
        else if (code == 43 || data.size() > maxEditorBytes() + 1)
            emit fileTransferred(id, {}, RemoteFileError::FileTooLarge, {}, false);
        else if (!error.isEmpty() || data.isEmpty()) emit fileTransferred(id, {}, RemoteFileError::Other, error, false);
        else emit fileTransferred(id, data.mid(1), RemoteFileError::None, {}, data.startsWith('W'));
    }, {}, id);
    return id;
}

quint64 AdbFileAccess::writeFile(const QByteArray &path, const QByteArray &contents) {
    if (contents.size() > maxEditorBytes()) return 0;
    const auto id = ++nextRequest_;
    // Publish only a complete file, including when the client disconnects partway through stdin.
    const auto command = "p=" + quote(path) + "; size=" + QString::number(contents.size()) + R"sh(
[ -f "$p" ] && [ ! -L "$p" ] && [ -w "$p" ] || exit 1
tmp=$(mktemp "${p%/*}/.qshell-XXXXXXXX") || exit 1
trap 'rm -f "$tmp"' EXIT
cat > "$tmp" && [ "$(stat -c %s "$tmp")" = "$size" ] &&
chmod "$(stat -c %a "$p")" "$tmp" && mv -fT "$tmp" "$p")sh";
    run(shell(command), this, [this, id](const QByteArray &, const QString &error, int) {
        emit fileTransferred(id, {}, error.isEmpty() ? RemoteFileError::None : RemoteFileError::Other, error, true);
    }, contents, id);
    return id;
}

void AdbFileAccess::inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback) {
    run(shell("stat -c '%f %s %u %g %Y' " + quote(path)), context,
        [callback](const QByteArray &data, const QString &error, int) {
            RemoteFileInfo info;
            const auto fields = data.trimmed().split(' ');
            if (error.isEmpty() && fields.size() == 5) {
                const auto mode = fields[0].toUInt(nullptr, 16);
                info.hasType = info.hasSize = info.hasPermissions = info.hasOwnerGroup = info.hasModifiedTime = true;
                switch (mode & 0170000U) {
                    case 0100000: info.type = RemoteFileType::File; break;
                    case 0040000: info.type = RemoteFileType::Directory; break;
                    case 0120000: info.type = RemoteFileType::Symlink; break;
                    default: info.type = RemoteFileType::Other; break;
                }
                info.permissions = mode & 07777U;
                info.size = fields[1].toULongLong();
                info.owner = QString::fromUtf8(fields[2]);
                info.group = QString::fromUtf8(fields[3]);
                info.modifiedTimeSecs = fields[4].toLongLong();
            }
            callback(error, info);
        });
}

void AdbFileAccess::modify(const QString &command, QObject *context, const FileOperationCallback &callback) {
    run(shell(command), context, [callback](const QByteArray &, const QString &error, int) { callback(error); });
}

void AdbFileAccess::createDirectory(const QByteArray &path, QObject *context, const FileOperationCallback &callback) {
    modify("mkdir " + quote(path), context, callback);
}

void AdbFileAccess::createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback) {
    modify("set -C; : > " + quote(path), context, callback);
}

void AdbFileAccess::renamePath(const QByteArray &path, const QByteArray &destination, QObject *context,
                               const FileOperationCallback &callback) {
    run(shell(moveNew(path, destination)), context,
        [callback, destination](const QByteArray &, const QString &error, int code) {
            callback(code == 42 ? alreadyExists(destination) : error);
        });
}

void AdbFileAccess::deletePaths(const QList<QByteArray> &paths, QObject *context,
                                const TransferProgressCallback &, const FileOperationCallback &callback) {
    QStringList names;
    for (const auto &path : paths) {
        const auto name = QString::fromUtf8(path);
        if (!path.startsWith('/') || QDir::cleanPath(name) == "/" || path.split('/').contains("..")) {
            callback(tr("Cannot delete root directory: %1").arg(name));
            return;
        }
        names.append(quote(path));
    }
    modify("rm -r " + names.join(' '), context, callback);
}

void AdbFileAccess::downloadPaths(const QList<RemoteFileTransferItem> &items, QObject *context,
                                  const TransferProgressCallback &onProgress, const FileOperationCallback &callback) {
    transfer(items, 0, false, context, onProgress, callback);
}

void AdbFileAccess::uploadPaths(const QList<RemoteFileTransferItem> &items, QObject *context,
                                const TransferProgressCallback &onProgress, const FileOperationCallback &callback) {
    transfer(items, 0, true, context, onProgress, callback);
}

void AdbFileAccess::transfer(const QList<RemoteFileTransferItem> &items, int index, bool upload, QObject *context,
                             const TransferProgressCallback &onProgress, const FileOperationCallback &callback) {
    if (onProgress) onProgress({}, index, items.size());
    if (index == items.size()) {
        callback({});
        return;
    }
    const auto &item = items.at(index);
    const auto next = [this, items, index, upload, context, onProgress, callback](const QString &error) {
        if (!error.isEmpty()) callback(error);
        else transfer(items, index + 1, upload, context, onProgress, callback);
    };
    if (!upload) {
        if (QFileInfo::exists(item.localPath)) return callback(alreadyExists(item.localPath.toUtf8()));
        run({"pull", QString::fromUtf8(item.remotePath), item.localPath}, context,
            [next](const QByteArray &, const QString &error, int) { next(error); });
        return;
    }
    const auto staging = item.remotePath.left(item.remotePath.lastIndexOf('/') + 1) +
                         ".qshell-" + QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
    run({"push", item.localPath, QString::fromUtf8(staging)}, context,
        [this, context, staging, item, next](const QByteArray &, const QString &error, int) {
            const auto finish = [this, context, staging, next](const QString &result) {
                if (result.isEmpty()) return next({});
                modify("rm -rf " + quote(staging), context, [next, result](const QString &) { next(result); });
            };
            if (!error.isEmpty()) return finish(error);
            renamePath(staging, item.remotePath, context, finish);
        });
}
