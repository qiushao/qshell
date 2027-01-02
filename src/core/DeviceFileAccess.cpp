#include "DeviceFileAccess.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QSharedPointer>
#include <QTemporaryFile>
#include <QTimer>
#include <QUuid>
#include <utility>

namespace {
QString quote(const QByteArray &path) {
    return "'" + QString::fromUtf8(path).replace("'", "'\\''") + "'";
}

QByteArray stagingPath(const QByteArray &path) {
    return path.left(path.lastIndexOf('/') + 1) + ".qshell-" + QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
}

// HDC shell is a text channel and does not propagate the remote exit status.
// Encode the script and result to preserve quoting, NUL separators and file bytes.
QStringList hdcShell(const QString &command) {
    const auto script = "(\n" + command.toUtf8() + "\n)\nprintf '\\nQSHELL_RC:%d' \"$?\"";
    return {"shell", "echo", QString::fromLatin1(script.toBase64()), "|", "base64", "-d", "|", "sh", "2>&1", "|", "base64"};
}

int decodeHdcResult(QByteArray &output) {
    const auto marker = QByteArrayLiteral("\nQSHELL_RC:");
    auto decoded = QByteArray::fromBase64(output);
    const auto end = decoded.lastIndexOf(marker);
    if (end < 0) return -1;
    bool ok = false;
    const int code = decoded.mid(end + marker.size()).toInt(&ok);
    if (!ok) return -1;
    decoded.truncate(end);
    output = std::move(decoded);
    return code;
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

DeviceFileAccess::DeviceFileAccess(QString target, bool hdc, QObject *parent)
    : RemoteFileAccess(parent), target_(std::move(target)), hdc_(hdc) {}

QStringList DeviceFileAccess::shell(const QString &command) const {
    return hdc_ ? hdcShell(command) : QStringList{"shell", "-T", command};
}

QStringList DeviceFileAccess::sendFile(const QString &local, const QByteArray &remote) const {
    return hdc_ ? QStringList{"file", "send", local, QString::fromUtf8(remote)}
                : QStringList{"push", local, QString::fromUtf8(remote)};
}

void DeviceFileAccess::setAvailable(bool available) {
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

void DeviceFileAccess::run(const QStringList &arguments, QObject *context, const ResultCallback &callback,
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
    const bool isShell = arguments.first() == "shell";
    const auto finish = [this, process, guard, callback, requestId, isShell](int code, QString error) {
        process->deleteLater();
        if (requestId && !requests_.remove(requestId)) return;
        if (!guard) return;
        auto output = process->readAllStandardOutput();
        if (hdc_ && code == 0) {
            if (isShell) code = decodeHdcResult(output);
            else if (output.contains("[Fail]") || !output.contains("FileTransfer finish")) code = -1;
        }
        if (code != 0 && error.isEmpty()) {
            error = QString::fromUtf8(hdc_ ? output : process->readAllStandardError()).trimmed();
            if (error.isEmpty()) error = tr("%1 process terminated abnormally.").arg(hdc_ ? "hdc" : "adb");
            if (hdc_) output.clear();
        }
        callback(output, error, code);
    };
    connect(process, &QProcess::errorOccurred, this, [process, finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(-1, process->errorString());
    });
    connect(process, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit ? code : -1, {});
    });
    if (context) connect(context, &QObject::destroyed, process, &QProcess::kill);
    if (isShell) QTimer::singleShot(30000, process, &QProcess::kill);
    if (hdc_) process->setProcessChannelMode(QProcess::MergedChannels);
    process->start(hdc_ ? "hdc" : "adb", QStringList{hdc_ ? "-t" : "-s", target_} + arguments);
    if (!input.isEmpty()) process->write(input);
    process->closeWriteChannel();
}

void DeviceFileAccess::cancelRequest(quint64 requestId) {
    if (auto *process = requests_.take(requestId)) process->kill();
}

void DeviceFileAccess::queryWorkingDirectory(qint64 pid, const std::function<void(QByteArray)> &callback) {
    run(shell("readlink /proc/" + QString::number(pid) + "/cwd"), this,
        [callback](QByteArray path, const QString &error, int) {
            if (path.endsWith('\n')) path.chop(1);
            callback(error.isEmpty() && path.startsWith('/') ? path : QByteArray());
        });
}

void DeviceFileAccess::listDirectory(quint64 requestId, const QByteArray &path) {
    // NUL-delimited names preserve whitespace and newlines. Follow directory links such as /sdcard.
    // Retail HarmonyOS devices can grant access to specific paths without allowing ls /.
    const auto command = "cd " + quote(path) + (hdc_ ? R"sh( || exit 1
if [ "$PWD" = / ] && [ ! -r . ]; then
    found=0
    for dir in /storage/media/100/local/files/Docs /data/local/tmp; do
        [ -d "$dir" ] && [ -r "$dir" ] && [ -x "$dir" ] || continue
        printf 'R%s\0' "$dir"
        found=1
    done
    [ "$found" = 0 ] || exit 0
fi
[ -r . ] || { echo "Permission denied: $PWD" >&2; exit 1; }
for name in * .[!.]* ..?*; do
    [ -e "$name" ] || [ -L "$name" ] || continue
    if [ -d "$name" ]; then printf 'D%s\0' "$name"; else printf 'F%s\0' "$name"; fi
done)sh" : R"( && find -L . -maxdepth 1 -mindepth 1 \( -type d -printf 'D%f\0' -o -printf 'F%f\0' \))");
    run(shell(command), this, [this, requestId, path](const QByteArray &output, const QString &error, int code) {
        QList<RemoteFileEntry> entries;
        for (const auto &record : output.split('\0')) {
            if (record.isEmpty()) continue;
            const auto name = record.mid(1);
            if (hdc_ && path == "/" && record.startsWith("R/")) {
                entries.append({name, true, true});
                continue;
            }
            if (name.isEmpty() || name == "." || name == ".." || name.contains('/') ||
                QString::fromUtf8(name).toUtf8() != name) continue;
            entries.append({name, record.startsWith('D')});
        }
        // SELinux may deny stat on individual entries even when the directory itself is readable.
        emit directoryListed(requestId, entries, code == 1 && !entries.isEmpty() ? QString() : error);
    });
}

quint64 DeviceFileAccess::readFile(const QByteArray &path) {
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

quint64 DeviceFileAccess::writeFile(const QByteArray &path, const QByteArray &contents) {
    if (contents.size() > maxEditorBytes()) return 0;
    const auto id = ++nextRequest_;
    if (hdc_) {
        // Unlike adb shell -T, hdc shell cannot consume binary stdin.
        auto local = QSharedPointer<QTemporaryFile>::create();
        if (!local->open() || local->write(contents) != contents.size() || !local->flush()) {
            QTimer::singleShot(0, this, [this, id, local]() {
                emit fileTransferred(id, {}, RemoteFileError::Other, local->errorString(), true);
            });
            return id;
        }
        local->close();
        const auto temp = stagingPath(path);
        run(sendFile(local->fileName(), temp), this,
            [this, id, local, path, temp, size = contents.size()](const QByteArray &, const QString &error, int) {
                const auto done = [this, id](const QString &result) {
                    emit fileTransferred(id, {}, result.isEmpty() ? RemoteFileError::None : RemoteFileError::Other, result, true);
                };
                if (!error.isEmpty()) {
                    modify("rm -f " + quote(temp), this, [done, error](const QString &) { done(error); });
                    return;
                }
                const auto command = "p=" + quote(path) + "; tmp=" + quote(temp) + "; size=" + QString::number(size) + R"sh(
trap 'rm -f "$tmp"' EXIT
[ -f "$p" ] && [ ! -L "$p" ] && [ -w "$p" ] &&
[ "$(stat -c %s "$tmp")" = "$size" ] &&
chmod "$(stat -c %a "$p")" "$tmp" && mv -fT "$tmp" "$p")sh";
                modify(command, this, done);
            }, {}, id);
        return id;
    }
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

void DeviceFileAccess::inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback) {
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

void DeviceFileAccess::modify(const QString &command, QObject *context, const FileOperationCallback &callback) {
    run(shell(command), context, [callback](const QByteArray &, const QString &error, int) { callback(error); });
}

void DeviceFileAccess::createDirectory(const QByteArray &path, QObject *context, const FileOperationCallback &callback) {
    modify("mkdir " + quote(path), context, callback);
}

void DeviceFileAccess::createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback) {
    modify("set -C; : > " + quote(path), context, callback);
}

void DeviceFileAccess::renamePath(const QByteArray &path, const QByteArray &destination, QObject *context,
                                  const FileOperationCallback &callback) {
    run(shell(moveNew(path, destination)), context,
        [callback, destination](const QByteArray &, const QString &error, int code) {
            callback(code == 42 ? alreadyExists(destination) : error);
        });
}

void DeviceFileAccess::deletePaths(const QList<QByteArray> &paths, QObject *context,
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

void DeviceFileAccess::downloadPaths(const QList<RemoteFileTransferItem> &items, QObject *context,
                                     const TransferProgressCallback &onProgress, const FileOperationCallback &callback) {
    transfer(items, 0, false, context, onProgress, callback);
}

void DeviceFileAccess::uploadPaths(const QList<RemoteFileTransferItem> &items, QObject *context,
                                   const TransferProgressCallback &onProgress, const FileOperationCallback &callback) {
    transfer(items, 0, true, context, onProgress, callback);
}

void DeviceFileAccess::transfer(const QList<RemoteFileTransferItem> &items, int index, bool upload, QObject *context,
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
        const auto remote = QString::fromUtf8(item.remotePath);
        run(hdc_ ? QStringList{"file", "recv", remote, item.localPath} : QStringList{"pull", remote, item.localPath}, context,
            [next](const QByteArray &, const QString &error, int) { next(error); });
        return;
    }
    const auto staging = stagingPath(item.remotePath);
    run(sendFile(item.localPath, staging), context,
        [this, context, staging, item, next](const QByteArray &, const QString &error, int) {
            const auto finish = [this, context, staging, next](const QString &result) {
                if (result.isEmpty()) return next({});
                modify("rm -rf " + quote(staging), context, [next, result](const QString &) { next(result); });
            };
            if (!error.isEmpty()) return finish(error);
            renamePath(staging, item.remotePath, context, finish);
        });
}
