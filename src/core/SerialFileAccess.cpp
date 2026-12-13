#include "SerialFileAccess.h"
#include "GzipCodec.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QUuid>
#ifdef Q_OS_WIN
#include <QRegularExpression>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace {

constexpr int minProbeTimeoutMs = 3000;
constexpr int minCommandTimeoutMs = 5000;
constexpr int minStreamIdleTimeoutMs = 8000;
constexpr int maxStreamIdleTimeoutMs = 60000;
constexpr int cleanupTimeoutMs = 3000;
constexpr int closeRunnerTimeoutMs = 1500;
constexpr int writeStreamTickMs = 20;
constexpr qsizetype txPaceChunkBytes = 32;
constexpr qsizetype txPaceConservativeChunkBytes = 16;
constexpr int iuclcRecoveryDelayMs = 150;
constexpr qsizetype minWriteCompressionSavingsBytes = 128;
constexpr qint64 maxDirectoryPayloadBytes = 8 * 1024 * 1024;

QByteArray expandHexEncoderCommand(const QByteArray &value) {
    if (value == "hexdump") {
        return QByteArrayLiteral(R"(hexdump -v -e '16/1 "%02x "' -e '"\n"')");
    }
    if (value == "busybox hexdump") {
        return QByteArrayLiteral(R"(busybox hexdump -v -e '16/1 "%02x "' -e '"\n"')");
    }
    return value;
}

QByteArray randomHex(const int byteCount) {
    QByteArray raw(byteCount, '\0');
    for (int i = 0; i < byteCount; ++i) {
        raw[i] = static_cast<char>(QRandomGenerator::global()->bounded(256));
    }
    return raw.toHex();
}

QByteArray commandOrDefault(const QByteArray &cmd, const char *fallback) {
    return cmd.isEmpty() ? QByteArray(fallback) : cmd;
}

QByteArray buildResolveSymlinkSnippet(const SerialFileAccess::Capabilities &caps,
                                      const QByteArray &inVar,
                                      const QByteArray &outVar) {
    QByteArray snippet;
    snippet += outVar + "=\"$" + inVar + "\"; ";
    snippet += "if [ -L \"$" + inVar + "\" ]; then ";
    if (!caps.readlinkCmd.isEmpty()) {
        snippet += "_rl=$(" + caps.readlinkCmd + " -f -- \"$" + inVar + "\" 2>/dev/null; printf x); ";
        snippet += "_rl=${_rl%x}; _rl=${_rl%?}; [ -n \"$_rl\" ] && " + outVar + "=\"$_rl\"; ";
    } else {
        const QByteArray lsCmd = commandOrDefault(caps.lsCmd, "ls");
        snippet += "_i=0; while [ -L \"$" + outVar + "\" ] && [ $_i -lt 40 ]; do ";
        snippet += "_i=$((_i+1)); _ls=$(" + lsCmd + " -ld -- \"$" + outVar + "\" 2>/dev/null); ";
        snippet += R"(_tgt=${_ls#* -> }; [ "$_tgt" = "$_ls" ] && break; )";
        snippet += "case \"$_tgt\" in /*) " + outVar + "=\"$_tgt\";; ";
        snippet += "*) _bd=${" + outVar + "%/*}; [ -z \"$_bd\" ] && _bd=/; " + outVar + "=\"$_bd/$_tgt\";; esac; ";
        snippet += "done; ";
    }
    snippet += "fi";
    return snippet;
}

QByteArray buildFileSizeSnippet(const SerialFileAccess::Capabilities &caps,
                                const QByteArray &pathVar,
                                const QByteArray &outVar) {
    if (!caps.statCmd.isEmpty()) {
        return outVar + "=$(" + caps.statCmd + " -c '%s' -- \"$" + pathVar + "\" 2>/dev/null)";
    }
    const QByteArray wcCmd = commandOrDefault(caps.wcCmd, "wc");
    return outVar + "=$(" + wcCmd + " -c < \"$" + pathVar + "\" 2>/dev/null); set -- $" + outVar + "; " + outVar + "=$1";
}

QByteArray buildFileModeSnippet(const SerialFileAccess::Capabilities &caps,
                                const QByteArray &pathVar,
                                const QByteArray &outVar) {
    if (!caps.statCmd.isEmpty()) {
        return outVar + "=$(" + caps.statCmd + " -c '%a' -- \"$" + pathVar + "\" 2>/dev/null)";
    }
    const QByteArray lsCmd = commandOrDefault(caps.lsCmd, "ls");
    const QByteArray pfCmd = commandOrDefault(caps.printfCmd, "printf");
    QByteArray s;
    s += "_ls=$(" + lsCmd + " -ld -- \"$" + pathVar + "\" 2>/dev/null); _m=0; ";
    s += "case \"$_ls\" in ?r*) _m=$((_m+400));; esac; ";
    s += "case \"$_ls\" in ??w*) _m=$((_m+200));; esac; ";
    s += "case \"$_ls\" in ???x*) _m=$((_m+100));; ???s*) _m=$((_m+4100));; ???S*) _m=$((_m+4000));; esac; ";
    s += "case \"$_ls\" in ????r*) _m=$((_m+40));; esac; ";
    s += "case \"$_ls\" in ?????w*) _m=$((_m+20));; esac; ";
    s += "case \"$_ls\" in ??????x*) _m=$((_m+10));; ??????s*) _m=$((_m+2010));; ??????S*) _m=$((_m+2000));; esac; ";
    s += "case \"$_ls\" in ???????r*) _m=$((_m+4));; esac; ";
    s += "case \"$_ls\" in ????????w*) _m=$((_m+2));; esac; ";
    s += "case \"$_ls\" in ?????????x*) _m=$((_m+1));; ?????????t*) _m=$((_m+1001));; ?????????T*) _m=$((_m+1000));; esac; ";
    s += outVar + "=$(" + pfCmd + " '%04d' \"$_m\")";
    return s;
}

QByteArray buildEmitRealPathSnippet(const SerialFileAccess::Capabilities &caps,
                                    const QByteArray &markerA,
                                    const QByteArray &markerB,
                                    const QByteArray &pathVar) {
    const QByteArray pfCmd = commandOrDefault(caps.printfCmd, "printf");
    if (!caps.base64EncCmd.isEmpty()) {
        return "_rp=$(" + pfCmd + " '%s' \"$" + pathVar + "\" | " + caps.base64EncCmd +
               " 2>/dev/null | while IFS= read -r _l; do " + pfCmd + " '%s' \"$_l\"; done); " +
               pfCmd + " '\\n%s%s:REALB64:%s\\n' '" +
               markerA + "' '" + markerB + "' \"$_rp\"";
    }
    if (!caps.odCmd.isEmpty()) {
        return "_rp=$(" + pfCmd + " '%s' \"$" + pathVar + "\" | " + caps.odCmd +
               " 2>/dev/null | while IFS= read -r _l; do " + pfCmd + " '%s ' \"$_l\"; done); " +
               pfCmd + " '\\n%s%s:REALHEX:%s\\n' '" +
               markerA + "' '" + markerB + "' \"$_rp\"";
    }
    return pfCmd + " '\\n%s%s:REALRAW:%s\\n' '" + markerA + "' '" + markerB + "' \"$" + pathVar + "\"";
}

bool decodeHexBytes(const QByteArray &text, QByteArray *out) {
    if (out == nullptr) {
        return false;
    }
    QByteArray decoded;
    qsizetype i = 0;
    const qsizetype len = text.size();
    bool sawAny = false;
    while (i < len) {
        while (i < len && (text.at(i) == ' ' || text.at(i) == '\t' || text.at(i) == '\r')) {
            ++i;
        }
        if (i >= len) {
            break;
        }
        if (i + 1 >= len) {
            return false;
        }
        auto hexVal = [](const char ch) -> int {
            if (ch >= '0' && ch <= '9') {
                return ch - '0';
            }
            if (ch >= 'a' && ch <= 'f') {
                return 10 + (ch - 'a');
            }
            if (ch >= 'A' && ch <= 'F') {
                return 10 + (ch - 'A');
            }
            return -1;
        };
        const int hi = hexVal(text.at(i));
        const int lo = hexVal(text.at(i + 1));
        if (hi < 0 || lo < 0) {
            return false;
        }
        i += 2;
        if (i < len && text.at(i) != ' ' && text.at(i) != '\t' && text.at(i) != '\r') {
            return false;
        }
        decoded.append(static_cast<char>((hi << 4) | lo));
        sawAny = true;
    }
    if (!sawAny) {
        return false;
    }
    *out = std::move(decoded);
    return true;
}

bool isBase64Line(const QByteArray &line) {
    if (line.isEmpty()) {
        return false;
    }
    for (const char ch: line) {
        const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                        (ch >= '0' && ch <= '9') || ch == '+' || ch == '/' || ch == '=';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool isLikelyCorruptedBase64Line(const QByteArray &line) {
    if (line.isEmpty()) {
        return false;
    }
    qsizetype b64Count = 0;
    bool hasSpace = false;
    bool hasNonPrintable = false;
    for (const char ch: line) {
        const auto byte = static_cast<unsigned char>(ch);
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
            (byte >= '0' && byte <= '9') || byte == '+' || byte == '/' || byte == '=') {
            ++b64Count;
        } else if (byte == ' ' || byte == '\t') {
            hasSpace = true;
        } else if (byte < 0x20U || byte >= 0x7fU) {
            hasNonPrintable = true;
        }
    }
    if (hasNonPrintable) {
        return true;
    }
    return !hasSpace && line.size() >= 8 && b64Count * 4 >= line.size() * 3;
}

bool isLikelyCorruptedHexLine(const QByteArray &line) {
    if (line.isEmpty()) {
        return false;
    }
    qsizetype hexOrSpace = 0;
    for (const char ch: line) {
        const auto byte = static_cast<unsigned char>(ch);
        if ((byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f') ||
            (byte >= 'A' && byte <= 'F') || byte == ' ' || byte == '\t') {
            ++hexOrSpace;
        } else if (byte < 0x20U || byte >= 0x7fU) {
            return true;
        }
    }
    return line.size() >= 8 && hexOrSpace * 4 >= line.size() * 3;
}

bool isValidOctalMode(const QByteArray &mode) {
    if (mode.isEmpty() || mode.size() > 4) {
        return false;
    }
    for (const char ch: mode) {
        if (ch < '0' || ch > '7') {
            return false;
        }
    }
    return true;
}

bool validLocalName(const QByteArray &name) {
    const QString text = QString::fromUtf8(name);
    if (text.toUtf8() != name || name.isEmpty() || name == "." || name == ".." || name.contains('/')) {
        return false;
    }
#ifdef Q_OS_WIN
    static const QRegularExpression invalid(
            R"rx([<>:"/\\|?*\x00-\x1f]|[. ]$|^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$))rx",
            QRegularExpression::CaseInsensitiveOption);
    if (invalid.match(text).hasMatch()) {
        return false;
    }
#endif
    return true;
}

QByteArray joinRemotePath(const QByteArray &parent, const QByteArray &name) {
    return parent.endsWith('/') ? parent + name : parent + '/' + name;
}

QString formatSerialSizeLimit(const qint64 maxBytes) {
    const double mb = static_cast<double>(maxBytes) / (1024.0 * 1024.0);
    return QString::number(mb, 'f', mb >= 1.0 ? 0 : 1);
}

}// namespace

class SerialFileAccess::SerialTransferJob final : public QObject {
public:
    enum class Action { Delete, Download, Upload };

    SerialTransferJob(SerialFileAccess *access,
                      Action action,
                      RemoteFileAccess::TransferProgressCallback onProgress,
                      RemoteFileAccess::FileOperationCallback onFinished,
                      QObject *parent)
        : QObject(parent),
          access_(access),
          action_(action),
          onProgress_(std::move(onProgress)),
          onFinished_(std::move(onFinished)) {
        connect(access_, &RemoteFileAccess::directoryListed, this,
                [this](quint64 requestId, const QList<RemoteFileEntry> &entries, const QString &error, int) {
                    if (requestId == activeListRequestId_) {
                        activeListRequestId_ = 0;
                        handleListResult(entries, error);
                    }
                });
        connect(access_, &RemoteFileAccess::fileTransferred, this,
                [this](quint64 requestId,
                       const QByteArray &contents,
                       RemoteFileError errorCode,
                       const QString &errorMessage,
                       bool) {
                    if (requestId == activeTransferRequestId_) {
                        activeTransferRequestId_ = 0;
                        handleTransferResult(contents, errorCode, errorMessage);
                    }
                });
        connect(access_, &RemoteFileAccess::requestProgress, this,
                [this](quint64 requestId, const QString &stage, qint64 transferred, qint64 total) {
                    if ((requestId == activeTransferRequestId_ || requestId == activeListRequestId_) &&
                        onProgress_) {
                        onProgress_(stage, transferred, total);
                    }
                });
    }

    ~SerialTransferJob() override {
        if (access_ != nullptr && activeTransferRequestId_ != 0) {
            access_->cancelRequest(activeTransferRequestId_);
            activeTransferRequestId_ = 0;
        }
    }

    void startDelete(const QList<QByteArray> &paths) {
        deletePaths_ = paths;
        totalDeleteCount_ = paths.size();
        completedDeleteCount_ = 0;
        next();
    }

    void startTransfer(const QList<RemoteFileTransferItem> &items) {
        sources_ = items;
        next();
    }

private:
    enum class StepKind { Inspect, UploadItem, Rename, CleanupRemove };

    struct StepItem {
        StepKind kind = StepKind::Inspect;
        RemoteFileTransferItem item;
        QByteArray destination;
    };

    void finishNow(const QString &error) {
        if (finished_) {
            return;
        }
        finished_ = true;
        auto cb = std::move(onFinished_);
        deleteLater();
        if (cb) {
            cb(error);
        }
    }

    void fail(const QString &error) {
        if (error_.isEmpty()) {
            error_ = error;
        }
        sources_.clear();
        deletePaths_.clear();
        pending_.swap(cleanup_);
        cleanup_.clear();
        QTimer::singleShot(0, this, [this]() { next(); });
    }

    void next() {
        if (finished_ || access_ == nullptr) {
            return;
        }
        if (action_ == Action::Delete) {
            if (deletePaths_.isEmpty()) {
                finishNow(error_);
                return;
            }
            const QByteArray path = deletePaths_.takeFirst();
            if (onProgress_) {
                onProgress_(QCoreApplication::translate("SftpFileTree", "Deleting…"),
                            completedDeleteCount_, totalDeleteCount_);
            }
            access_->removeSinglePath(path, this, [this](const QString &error) {
                if (!error.isEmpty()) {
                    finishNow(error);
                    return;
                }
                ++completedDeleteCount_;
                if (onProgress_) {
                    onProgress_(QCoreApplication::translate("SftpFileTree", "Deleting…"),
                                completedDeleteCount_, totalDeleteCount_);
                }
                next();
            });
            return;
        }

        if (pending_.isEmpty()) {
            if (sources_.isEmpty()) {
                finishNow(error_);
                return;
            }
            const RemoteFileTransferItem item = sources_.takeFirst();
            if (action_ == Action::Upload) {
                beginUpload(item);
            } else {
                inspectForDownload(item);
            }
            return;
        }

        const StepItem step = pending_.takeFirst();
        switch (step.kind) {
            case StepKind::Inspect:
                inspectForDownload(step.item);
                break;
            case StepKind::UploadItem:
                uploadSingleItem(step.item);
                break;
            case StepKind::Rename:
                access_->renamePath(step.item.remotePath, step.destination, this, [this](const QString &error) {
                    if (!error.isEmpty()) {
                        fail(error);
                        return;
                    }
                    cleanup_.clear();
                    next();
                });
                break;
            case StepKind::CleanupRemove:
                access_->removeSinglePath(step.item.remotePath, this, [this](const QString &) {
                    next();
                });
                break;
        }
    }

    void inspectForDownload(const RemoteFileTransferItem &item) {
        access_->inspectPathInternal(
                item.remotePath, this,
                [this, item](bool exists, const QString &error, const RemoteFileInfo &info) {
                    if (!error.isEmpty()) {
                        fail(error);
                        return;
                    }
                    if (!exists) {
                        fail(QCoreApplication::translate("SerialFileAccess", "Path does not exist: %1")
                                     .arg(QString::fromUtf8(item.remotePath)));
                        return;
                    }
                    if (!info.hasType) {
                        fail(QCoreApplication::translate("SftpFileJob", "Unknown file type: %1")
                                     .arg(QString::fromUtf8(item.remotePath)));
                        return;
                    }
                    const QByteArray baseName = item.remotePath.mid(item.remotePath.lastIndexOf('/') + 1);
                    if (!validLocalName(baseName)) {
                        fail(QCoreApplication::translate("SftpFileJob", "Invalid local filename: %1")
                                     .arg(QString::fromUtf8(item.remotePath)));
                        return;
                    }
                    if (info.type == RemoteFileType::Directory) {
                        if (!QDir().mkdir(item.localPath)) {
                            fail(QCoreApplication::translate("SftpFileJob", "Cannot create directory: %1")
                                         .arg(item.localPath));
                            return;
                        }
                        listForDownload(item);
                        return;
                    }
                    if (info.type != RemoteFileType::File) {
                        fail(QCoreApplication::translate("SftpFileJob", "Cannot copy this file type: %1")
                                     .arg(QString::fromUtf8(item.remotePath)));
                        return;
                    }
                    if (info.hasSize && info.size > static_cast<quint64>(SerialFileAccess::maxSerialTransferBytes)) {
                        fail(QCoreApplication::translate(
                                     "SerialFileAccess",
                                     "File exceeds serial transfer limit (%1 MB): %2")
                                     .arg(formatSerialSizeLimit(SerialFileAccess::maxSerialTransferBytes),
                                          QString::fromUtf8(item.remotePath)));
                        return;
                    }
                    downloadSingleFile(item);
                });
    }

    void listForDownload(const RemoteFileTransferItem &item) {
        currentListItem_ = item;
        activeListRequestId_ = ++access_->nextFileRequestId_;
        access_->listDirectory(activeListRequestId_, item.remotePath);
    }

    void handleListResult(const QList<RemoteFileEntry> &entries, const QString &error) {
        if (!error.isEmpty()) {
            fail(error);
            return;
        }
        for (const auto &entry : entries) {
            const QByteArray childRemote = joinRemotePath(currentListItem_.remotePath, entry.name);
            const QString childLocal = QDir(currentListItem_.localPath).filePath(QString::fromUtf8(entry.name));
            pending_.prepend({StepKind::Inspect, {childRemote, childLocal}, {}});
        }
        next();
    }

    void downloadSingleFile(const RemoteFileTransferItem &item) {
        currentTransferItem_ = item;
        activeTransferRequestId_ = access_->readFileWithLimit(item.remotePath, SerialFileAccess::maxSerialTransferBytes);
    }

    void beginUpload(const RemoteFileTransferItem &item) {
        access_->inspectPathInternal(
                item.remotePath, this,
                [this, item](bool exists, const QString &error, const RemoteFileInfo &) {
                    if (exists) {
                        fail(QCoreApplication::translate("SftpFileJob", "Already exists: %1")
                                     .arg(QString::fromUtf8(item.remotePath)));
                        return;
                    }
                    if (!error.isEmpty()) {
                        fail(error);
                        return;
                    }
                    const QFileInfo localInfo(item.localPath);
                    if (localInfo.isSymLink() || localInfo.isJunction() || (!localInfo.isDir() && !localInfo.isFile())) {
                        fail(QCoreApplication::translate("SftpFileJob", "Cannot copy this file type: %1")
                                     .arg(item.localPath));
                        return;
                    }
                    if (!localInfo.isDir()) {
                        uploadSingleItem(item);
                        return;
                    }
                    const QByteArray parentPrefix = item.remotePath.first(item.remotePath.lastIndexOf('/') + 1);
                    const QByteArray temporary = parentPrefix + ".qshell-" +
                                                 QUuid::createUuid().toByteArray(QUuid::Id128);
                    pending_.append({StepKind::Rename, {temporary, {}}, item.remotePath});
                    uploadSingleItem({temporary, item.localPath}, true);
                });
    }

    void uploadSingleItem(const RemoteFileTransferItem &item, bool temporaryRoot = false) {
        const QFileInfo info(item.localPath);
        if (info.isSymLink() || info.isJunction() || (!info.isDir() && !info.isFile())) {
            fail(QCoreApplication::translate("SftpFileJob", "Cannot copy this file type: %1").arg(item.localPath));
            return;
        }
        if (info.isDir()) {
            if (!info.isReadable()
#ifdef Q_OS_UNIX
                || !info.isExecutable()
#endif
            ) {
                fail(QCoreApplication::translate("SftpFileJob", "Cannot read directory: %1").arg(item.localPath));
                return;
            }
            const auto children =
                    QDir(item.localPath).entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot);
            for (const auto &child : children) {
                pending_.prepend({StepKind::UploadItem,
                                  {joinRemotePath(item.remotePath, child.fileName().toUtf8()), child.filePath()},
                                  {}});
            }
            access_->createDirectory(item.remotePath, this, [this, temporaryRoot, path = item.remotePath](const QString &error) {
                if (!error.isEmpty()) {
                    fail(error);
                    return;
                }
                if (temporaryRoot) {
                    cleanup_.append({StepKind::CleanupRemove, {path, {}}, {}});
                }
                next();
            });
            return;
        }

        if (info.size() > SerialFileAccess::maxSerialTransferBytes) {
            fail(QCoreApplication::translate(
                         "SerialFileAccess",
                         "File exceeds serial transfer limit (%1 MB): %2")
                         .arg(formatSerialSizeLimit(SerialFileAccess::maxSerialTransferBytes), item.localPath));
            return;
        }
        QFile file(item.localPath);
        if (!file.open(QIODevice::ReadOnly)) {
            fail(file.errorString() + '\n' + item.localPath);
            return;
        }
        const QByteArray contents = file.read(SerialFileAccess::maxSerialTransferBytes + 1);
        if (file.error() != QFileDevice::NoError) {
            fail(file.errorString() + '\n' + item.localPath);
            return;
        }
        if (contents.size() > SerialFileAccess::maxSerialTransferBytes) {
            fail(QCoreApplication::translate(
                         "SerialFileAccess",
                         "File exceeds serial transfer limit (%1 MB): %2")
                         .arg(formatSerialSizeLimit(SerialFileAccess::maxSerialTransferBytes), item.localPath));
            return;
        }
        if (contents.isEmpty()) {
            access_->createFile(item.remotePath, this, [this](const QString &error) {
                if (!error.isEmpty()) {
                    fail(error);
                    return;
                }
                next();
            });
            return;
        }
        currentTransferItem_ = item;
        activeTransferRequestId_ = access_->enqueueWrite(item.remotePath, contents, true);
    }

    void handleTransferResult(const QByteArray &contents, RemoteFileError errorCode, const QString &errorMessage) {
        if (errorCode != RemoteFileError::None) {
            if (errorCode == RemoteFileError::FileTooLarge) {
                fail(QCoreApplication::translate(
                             "SerialFileAccess",
                             "File exceeds serial transfer limit (%1 MB): %2")
                             .arg(formatSerialSizeLimit(SerialFileAccess::maxSerialTransferBytes),
                                  QString::fromUtf8(currentTransferItem_.remotePath)));
            } else if (!errorMessage.isEmpty()) {
                fail(errorMessage);
            } else {
                fail(QCoreApplication::translate("SerialFileAccess", "Serial file transfer failed: %1")
                             .arg(QString::fromUtf8(currentTransferItem_.remotePath)));
            }
            return;
        }

        if (action_ == Action::Download) {
            QFile localFile(currentTransferItem_.localPath);
            if (!localFile.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
                fail(localFile.errorString() + '\n' + currentTransferItem_.localPath);
                return;
            }
            if (localFile.write(contents) != contents.size() || !localFile.flush()) {
                fail(localFile.errorString() + '\n' + currentTransferItem_.localPath);
                return;
            }
            localFile.close();
        }
        next();
    }

    QPointer<SerialFileAccess> access_;
    Action action_;
    RemoteFileAccess::TransferProgressCallback onProgress_;
    RemoteFileAccess::FileOperationCallback onFinished_;
    QList<QByteArray> deletePaths_;
    qint64 totalDeleteCount_ = 0;
    qint64 completedDeleteCount_ = 0;
    QList<RemoteFileTransferItem> sources_;
    QList<StepItem> pending_;
    QList<StepItem> cleanup_;
    RemoteFileTransferItem currentListItem_;
    RemoteFileTransferItem currentTransferItem_;
    quint64 activeListRequestId_ = 0;
    quint64 activeTransferRequestId_ = 0;
    QString error_;
    bool finished_ = false;
};

SerialFileAccess::SerialFileAccess(Transport transport, QObject *parent)
    : RemoteFileAccess(parent),
      transport_(std::move(transport)) {
    timeoutTimer_.setSingleShot(true);
    connect(&timeoutTimer_, &QTimer::timeout, this, &SerialFileAccess::onStepTimeout);
    writeStreamTimer_.setInterval(writeStreamTickMs);
    connect(&writeStreamTimer_, &QTimer::timeout, this, &SerialFileAccess::pumpWriteStream);
    connect(&txPaceTimer_, &QTimer::timeout, this, &SerialFileAccess::pumpTxPace);
}

SerialFileAccess::~SerialFileAccess() {
    timeoutTimer_.stop();
    writeStreamTimer_.stop();
    txPaceTimer_.stop();
    if (transport_.cancelZmodem) {
        transport_.cancelZmodem();
    }
    zmodemTempDir_.reset();
}

bool SerialFileAccess::isAvailable() const {
    return transport_.isConnected && transport_.isConnected();
}

QByteArray SerialFileAccess::initialRootPath() const {
    return QByteArrayLiteral("/");
}

qint64 SerialFileAccess::maxEditorBytes() const {
    return maxSerialEditorBytes;
}

QObject *SerialFileAccess::sessionIdentity() const {
    return transport_.sessionIdentity;
}

bool SerialFileAccess::isBusy() const {
    return hasActive_ || runnerState_ != RunnerState::Inactive;
}

bool SerialFileAccess::isInZmodemPhase() const {
    return hasActive_ && runnerState_ == RunnerState::Executing &&
           (step_ == Step::ReadZmodem || step_ == Step::WriteZmodem);
}

void SerialFileAccess::listDirectory(const quint64 requestId, const QByteArray &path) {
    if (!isAvailable()) {
        emit directoryListed(requestId, {}, tr("Serial port is disconnected."));
        return;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        emit directoryListed(requestId, {}, tr("Serial port is busy with another transfer."));
        return;
    }
    Request request;
    request.operation = Operation::List;
    request.id = requestId;
    request.path = path.isEmpty() ? QByteArrayLiteral("/") : path;
    enqueueRequest(request);
}

quint64 SerialFileAccess::readFile(const QByteArray &path) {
    return readFileWithLimit(path, maxSerialEditorBytes);
}

quint64 SerialFileAccess::readFileWithLimit(const QByteArray &path, const qint64 maxBytes) {
    const quint64 id = ++nextFileRequestId_;
    if (!isAvailable()) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::Disconnected,
                                 tr("Serial port is disconnected."), false);
        });
        return id;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::Busy,
                                 tr("Serial port is busy with another transfer."), false);
        });
        return id;
    }
    Request request;
    request.operation = Operation::Read;
    request.id = id;
    request.path = path;
    request.maxBytes = maxBytes;
    enqueueRequest(request);
    return id;
}

quint64 SerialFileAccess::writeFile(const QByteArray &path, const QByteArray &contents) {
    return enqueueWrite(path, contents, false);
}

quint64 SerialFileAccess::enqueueWrite(const QByteArray &path, const QByteArray &contents, bool createNew) {
    const quint64 id = ++nextFileRequestId_;
    if (!isAvailable()) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::Disconnected,
                                 tr("Serial port is disconnected."), false);
        });
        return id;
    }
    const qint64 maxBytes = createNew ? maxSerialTransferBytes : maxSerialEditorBytes;
    if (contents.size() > maxBytes) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::FileTooLarge, {}, false);
        });
        return id;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::Busy,
                                 tr("Serial port is busy with another transfer."), false);
        });
        return id;
    }
    Request request;
    request.operation = Operation::Write;
    request.id = id;
    request.path = path;
    request.contents = contents;
    request.maxBytes = maxBytes;
    request.createNew = createNew;
    enqueueRequest(request);
    return id;
}

void SerialFileAccess::inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback) {
    if (!callback) {
        return;
    }
    inspectPathInternal(path, context, [path, callback](bool exists, const QString &error, const RemoteFileInfo &info) {
        if (!error.isEmpty()) {
            callback(error, {});
            return;
        }
        if (!exists) {
            callback(tr("Path does not exist: %1").arg(QString::fromUtf8(path)), {});
            return;
        }
        callback({}, info);
    });
}

void SerialFileAccess::inspectPathInternal(const QByteArray &path,
                                           QObject *context,
                                           const InternalInspectCallback &callback) {
    if (!callback) {
        return;
    }
    const QPointer<QObject> guard(context);
    const bool hasContext = context != nullptr;
    if (!isAvailable()) {
        QTimer::singleShot(0, this, [this, guard, hasContext, callback]() {
            if (!hasContext || !guard.isNull()) {
                callback(false, tr("Serial port is disconnected."), {});
            }
        });
        return;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        QTimer::singleShot(0, this, [this, guard, hasContext, callback]() {
            if (!hasContext || !guard.isNull()) {
                callback(false, tr("Serial port is busy with another transfer."), {});
            }
        });
        return;
    }
    Request request;
    request.operation = Operation::Inspect;
    request.id = ++nextFileRequestId_;
    request.path = path;
    request.context = guard;
    request.hasContext = hasContext;
    request.inspectCallback = callback;
    enqueueRequest(request);
}

void SerialFileAccess::enqueueSimpleManagement(const Operation operation,
                                               const QByteArray &path,
                                               const QByteArray &destination,
                                               QObject *context,
                                               const FileOperationCallback &callback) {
    const QPointer<QObject> guard(context);
    const bool hasContext = context != nullptr;
    if (!isAvailable()) {
        if (callback) {
            QTimer::singleShot(0, this, [this, guard, hasContext, callback]() {
                if (!hasContext || !guard.isNull()) {
                    callback(tr("Serial port is disconnected."));
                }
            });
        }
        return;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        if (callback) {
            QTimer::singleShot(0, this, [this, guard, hasContext, callback]() {
                if (!hasContext || !guard.isNull()) {
                    callback(tr("Serial port is busy with another transfer."));
                }
            });
        }
        return;
    }
    if (operation == Operation::Remove && (path.isEmpty() || path == "/")) {
        if (callback) {
            QTimer::singleShot(0, this, [this, guard, hasContext, callback, path]() {
                if (!hasContext || !guard.isNull()) {
                    callback(tr("Cannot delete root directory: %1").arg(QString::fromUtf8(path)));
                }
            });
        }
        return;
    }
    Request request;
    request.operation = operation;
    request.id = ++nextFileRequestId_;
    request.path = path;
    request.destination = destination;
    request.context = guard;
    request.hasContext = hasContext;
    request.manageCallback = callback;
    enqueueRequest(request);
}

void SerialFileAccess::createDirectory(const QByteArray &path,
                                       QObject *context,
                                       const FileOperationCallback &callback) {
    enqueueSimpleManagement(Operation::Mkdir, path, {}, context, callback);
}

void SerialFileAccess::createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback) {
    enqueueSimpleManagement(Operation::CreateFile, path, {}, context, callback);
}

void SerialFileAccess::renamePath(const QByteArray &path,
                                  const QByteArray &destination,
                                  QObject *context,
                                  const FileOperationCallback &callback) {
    enqueueSimpleManagement(Operation::Rename, path, destination, context, callback);
}

void SerialFileAccess::removeSinglePath(const QByteArray &path,
                                        QObject *context,
                                        const FileOperationCallback &callback) {
    enqueueSimpleManagement(Operation::Remove, path, {}, context, callback);
}

void SerialFileAccess::deletePaths(const QList<QByteArray> &paths,
                                   QObject *context,
                                   const TransferProgressCallback &onProgress,
                                   const FileOperationCallback &callback) {
    if (!callback) {
        return;
    }
    if (!isAvailable()) {
        callback(tr("Serial port is disconnected."));
        return;
    }
    auto *job = new SerialTransferJob(
            this, SerialTransferJob::Action::Delete, onProgress, callback, context != nullptr ? context : this);
    job->startDelete(paths);
}

void SerialFileAccess::downloadPaths(const QList<RemoteFileTransferItem> &items,
                                     QObject *context,
                                     const TransferProgressCallback &onProgress,
                                     const FileOperationCallback &callback) {
    if (!callback) {
        return;
    }
    if (!isAvailable()) {
        callback(tr("Serial port is disconnected."));
        return;
    }
    auto *job = new SerialTransferJob(
            this, SerialTransferJob::Action::Download, onProgress, callback, context != nullptr ? context : this);
    job->startTransfer(items);
}

void SerialFileAccess::uploadPaths(const QList<RemoteFileTransferItem> &items,
                                   QObject *context,
                                   const TransferProgressCallback &onProgress,
                                   const FileOperationCallback &callback) {
    if (!callback) {
        return;
    }
    if (!isAvailable()) {
        callback(tr("Serial port is disconnected."));
        return;
    }
    auto *job = new SerialTransferJob(
            this, SerialTransferJob::Action::Upload, onProgress, callback, context != nullptr ? context : this);
    job->startTransfer(items);
}

void SerialFileAccess::queryWorkingDirectory() {
    if (!isAvailable()) {
        QTimer::singleShot(0, this, [this]() {
            emit workingDirectoryResolved({}, tr("Serial port is disconnected."));
        });
        return;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        QTimer::singleShot(0, this, [this]() {
            emit workingDirectoryResolved({}, tr("Serial port is busy with another transfer."));
        });
        return;
    }
    if (hasActive_ && active_.operation == Operation::QueryWorkingDirectory) {
        return;
    }
    for (const Request &queued : queue_) {
        if (queued.operation == Operation::QueryWorkingDirectory) {
            return;
        }
    }
    Request request;
    request.operation = Operation::QueryWorkingDirectory;
    enqueueRequest(request);
}

void SerialFileAccess::cancelRequest(const quint64 requestId) {
    for (qsizetype i = 0; i < queue_.size(); ++i) {
        const Operation op = queue_.at(i).operation;
        if ((op == Operation::Read || op == Operation::Write) && queue_.at(i).id == requestId) {
            queue_.removeAt(i);
            return;
        }
    }
    if (hasActive_ && (active_.operation == Operation::Read || active_.operation == Operation::Write) &&
        active_.id == requestId) {
        if (step_ == Step::WriteCommit || writeCommitInFlight_) {
            return;
        }
        // Keep the shell runner synchronized until the current remote command finishes.
        active_.cancelled = true;
        if (step_ == Step::WriteStream && !writeStreamFinishedSending_ && transport_.writeRaw && !marker_.isEmpty()) {
            writeStreamTimer_.stop();
            writeStreamFinishedSending_ = true;
            transport_.writeRaw('\n' + marker_ + QByteArrayLiteral(":EOF\n"));
        }
    }
}

void SerialFileAccess::notifyConnectionChanged(const bool connected) {
    if (!connected) {
        caps_ = Capabilities{};
        rawChannelState_ = RawChannelState::Unknown;
        if (pendingFinishKind_ != PendingFinishKind::None) {
            runnerState_ = RunnerState::Inactive;
            completeDeferredFinish();
        }
        if (hasActive_ && (step_ == Step::WriteCommit || writeCommitInFlight_)) {
            const quint64 commitId = active_.id;
            clearActiveState();
            emit fileTransferred(commitId, {}, RemoteFileError::UnconfirmedSave,
                                 tr("Save result unconfirmed; please reopen the file to verify."), true);
        }
        abortAllRequests(RemoteFileError::Disconnected, tr("Serial port disconnected."));
    }
    emit availabilityChanged();
}

void SerialFileAccess::enqueueRequest(const Request &request) {
    queue_.enqueue(request);
    if (!hasActive_) {
        startNextRequest();
    }
}

void SerialFileAccess::startNextRequest() {
    while (!hasActive_ && !queue_.isEmpty()) {
        if (!isAvailable()) {
            abortAllRequests(RemoteFileError::Disconnected, tr("Serial port is disconnected."));
            return;
        }
        if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
            const Request req = queue_.dequeue();
            const QString busyMsg = tr("Serial port is busy with another transfer.");
            if (req.operation == Operation::List) {
                emit directoryListed(req.id, {}, busyMsg);
            } else if (req.operation == Operation::QueryWorkingDirectory) {
                emit workingDirectoryResolved({}, busyMsg);
            } else if (req.operation == Operation::Inspect) {
                if ((!req.hasContext || !req.context.isNull()) && req.inspectCallback) {
                    req.inspectCallback(false, busyMsg, {});
                }
            } else if (req.operation == Operation::Mkdir || req.operation == Operation::CreateFile ||
                       req.operation == Operation::Rename || req.operation == Operation::Remove) {
                if ((!req.hasContext || !req.context.isNull()) && req.manageCallback) {
                    req.manageCallback(busyMsg);
                }
            } else {
                emit fileTransferred(req.id, {}, RemoteFileError::Busy, busyMsg, false);
            }
            continue;
        }

        Request nextReq = queue_.dequeue();
        if (nextReq.hasContext && nextReq.context.isNull()) {
            continue;
        }
        active_ = std::move(nextReq);
        hasActive_ = true;
        resolvedPath_.clear();
        resolvedWritable_ = false;
        remoteFileSize_ = 0;
        currentReadMethod_ = ReadMethod::None;
        readUsesGzip_ = false;
        readZmodemFallbackAllowed_ = true;
        readVerifyMode_ = false;
        currentWriteMethod_ = WriteMethod::None;
        writeUsesGzip_ = false;
        writeZmodemFallbackAllowed_ = true;
        writeWirePayload_.clear();
        writeExpectedSha256_.clear();
        remoteMode_.clear();
        remoteTempDir_.clear();
        remoteStagePath_.clear();
        remotePlainPath_.clear();
        writeChunkIndex_ = 0;
        writeChunkCount_ = 0;
        writeBytesSent_ = 0;
        writeChunkAcked_ = false;
        writeInlineCommit_ = false;
        writeCommitInFlight_ = false;
        writeStreamFinishedSending_ = false;
        writeStreamPayloadOffset_ = 0;
        writeStreamWireSent_ = 0;
        stepRetries_ = 0;
        listUsesGzip_ = false;
        pendingCleanupErrorCode_ = RemoteFileError::None;
        pendingCleanupErrorMessage_.clear();
        verifySizeText_.clear();
        verifyShaText_.clear();
        inspectInfo_ = RemoteFileInfo{};
        simpleManageResult_.clear();

        if (!caps_.listingProbed && !caps_.probed) {
            if (runnerState_ == RunnerState::Inactive) {
                beginProbeLiveness();
            } else {
                beginProbeCapabilities();
            }
        } else if (!caps_.probed && active_.operation != Operation::List &&
                   active_.operation != Operation::QueryWorkingDirectory) {
            beginProbeCapabilities();
        } else {
            runAfterProbe();
        }
        return;
    }
}

void SerialFileAccess::runAfterProbe() {
    if (!hasActive_) {
        return;
    }
    switch (active_.operation) {
        case Operation::List:
            beginListDirectory();
            break;
        case Operation::QueryWorkingDirectory:
            beginQueryWorkingDirectory();
            break;
        case Operation::Inspect:
            beginInspectPath();
            break;
        case Operation::Mkdir:
        case Operation::CreateFile:
        case Operation::Rename:
        case Operation::Remove:
            beginManageSimple();
            break;
        case Operation::Read:
            beginReadStat();
            break;
        case Operation::Write:
            beginWritePrepare();
            break;
    }
}

int SerialFileAccess::computeTimeoutMs(const qint64 expectedBytes, const int minMs, const int maxMs) const {
    const int baud = (transport_.baudRate && transport_.baudRate() > 0) ? transport_.baudRate() : 115200;
    const double bytesPerSec = std::max(30.0, static_cast<double>(baud) / 10.0);
    const double transferMs = (static_cast<double>(std::max<qint64>(0, expectedBytes)) * 1000.0) / bytesPerSec;
    const auto rawMs = static_cast<qint64>(std::ceil(static_cast<double>(minMs) + transferMs * 4.0));
    return static_cast<int>(std::clamp<qint64>(rawMs, minMs, maxMs));
}

void SerialFileAccess::generateMarker() {
    markerA_ = QByteArrayLiteral("QS") + randomHex(4);
    markerB_ = randomHex(4);
    marker_ = markerA_ + markerB_;
}

void SerialFileAccess::resetStepParser() {
    commandAttempts_ = 0;
    sawStart_ = false;
    payloadMode_ = PayloadMode::None;
    expectedRawBytes_ = 0;
    payloadOverflow_ = false;
    payloadCorrupt_ = false;
    rawEndDelimiter_.clear();
    base64Remainder_.clear();
    payloadBuffer_.clear();
}

void SerialFileAccess::resetWatchdog(const int timeoutMs) {
    currentWatchdogMs_ = timeoutMs;
    timeoutTimer_.start(timeoutMs);
}

void SerialFileAccess::stopTxPace() {
    txPaceTimer_.stop();
    txPaceBuffer_.clear();
    txPaceOffset_ = 0;
}

void SerialFileAccess::writePaced(const QByteArray &data, const bool conservative) {
    stopTxPace();
    if (data.isEmpty() || !transport_.writeRaw) {
        return;
    }
    txPaceBuffer_ = data;
    txPaceOffset_ = 0;
    txPaceChunkSize_ = conservative ? txPaceConservativeChunkBytes : txPaceChunkBytes;
    const int baud = (transport_.baudRate && transport_.baudRate() > 0) ? transport_.baudRate() : 115200;
    const double bytesPerSec = std::max(30.0, static_cast<double>(baud) / 10.0);
    const double rateFactor = conservative ? 0.45 : 0.70;
    const int tickMs = std::clamp(
            static_cast<int>(std::ceil((static_cast<double>(txPaceChunkSize_) * 1000.0) / (bytesPerSec * rateFactor))),
            3, 35);
    txPaceTimer_.setInterval(tickMs);
    pumpTxPace();
    if (txPaceOffset_ < txPaceBuffer_.size()) {
        txPaceTimer_.start();
    }
}

void SerialFileAccess::pumpTxPace() {
    if (!hasActive_ || !transport_.writeRaw || txPaceOffset_ >= txPaceBuffer_.size()) {
        stopTxPace();
        return;
    }
    const qsizetype chunkLen = std::min(txPaceChunkSize_, txPaceBuffer_.size() - txPaceOffset_);
    const QByteArray chunk = txPaceBuffer_.mid(txPaceOffset_, chunkLen);
    txPaceOffset_ += chunkLen;
    transport_.writeRaw(chunk);
    if (txPaceOffset_ >= txPaceBuffer_.size()) {
        stopTxPace();
    }
}

void SerialFileAccess::launchRunner() {
    stopTxPace();
    if (lastRunnerBye_.isValid()) {
        const qint64 elapsed = lastRunnerBye_.elapsed();
        constexpr qint64 postByeSettleMs = 50;
        if (elapsed < postByeSettleMs) {
            const int delayMs = static_cast<int>(postByeSettleMs - elapsed);
            runnerState_ = RunnerState::WaitStage1;
            runnerPendingCommand_ = true;
            resetWatchdog(computeTimeoutMs(256, minProbeTimeoutMs, 15000));
            QTimer::singleShot(delayMs, this, [this]() {
                if (hasActive_ && runnerState_ == RunnerState::WaitStage1 && runnerMarker_.isEmpty()) {
                    launchRunner();
                }
            });
            return;
        }
    }
    if (!runnerMarker_.isEmpty()) {
        prevRunnerMarker_ = runnerMarker_;
    }
    runnerMarkerA_ = QByteArrayLiteral("QR") + randomHex(2);
    runnerMarkerB_ = randomHex(2);
    runnerMarker_ = runnerMarkerA_ + runnerMarkerB_;
    runnerState_ = RunnerState::WaitStage1;
    runnerPendingCommand_ = true;
    stage2Command_.clear();
    sentCommandLines_.clear();
    // Silence subshell stderr and verify stage2 verbatim before eval so UART bit-slips cannot leak errors or execute corrupted code.
    if (!caps_.printfCmd.isEmpty()) {
        stage1Command_ = " (exec 2>/dev/null;_m=" + runnerMarkerA_ + "''" + runnerMarkerB_ +
                         ";echo $_m:1;IFS= read -r _c&&" + caps_.printfCmd +
                         R"sh( '\n%s:2:%s\n' $_m "$_c"&&read -r _a&&[ "$_a" = $_m ]&&eval "$_c"))sh";
    } else {
        stage1Command_ = " (exec 2>/dev/null;_m=" + runnerMarkerA_ + "''" + runnerMarkerB_ +
                         R"sh(;_p=printf;printf ''||_p='busybox printf';echo $_m:1;IFS= read -r _c&&$_p '\n%s:2:%s\n' $_m "$_c"&&read -r _a&&[ "$_a" = $_m ]&&eval "$_c"))sh";
    }
    resetWatchdog(computeTimeoutMs(256, minProbeTimeoutMs, 15000));
    writePaced(stage1Command_ + '\n', runnerStartAttempts_ > 0);
}

void SerialFileAccess::sendStage2() {
    runnerState_ = RunnerState::WaitStage2Check;
    QByteArray pfInit;
    if (!caps_.printfCmd.isEmpty()) {
        pfInit = "_pf='" + caps_.printfCmd + "';";
    } else {
        pfInit = R"sh(_pf=printf;printf ''||_pf='busybox printf';)sh";
    }
    const QByteArray shellInit =
            R"sh([ -n "${ZSH_VERSION:-}" ]&&emulate sh;[ -n "${BASH_VERSION:-}" ]&&shopt -u failglob;)sh";
    if (!caps_.sttyCmd.isEmpty()) {
        const QByteArray &sttyCmd = caps_.sttyCmd;
        stage2Command_ =
                shellInit + "_g=$(" + sttyCmd + " -g);trap '[ -n \"$_g\" ]&&" + sttyCmd +
                " \"$_g\"' 0;trap 'exit 130' 1 2 15;" + sttyCmd + " -echo;_m=" +
                runnerMarkerA_ + "''" + runnerMarkerB_ + ";" + pfInit +
                R"sh(while :;do _s=;echo;echo "$_m:SEND";while IFS= read -r _l&&[ -n "$_l" ];do _s=$_s$_l;done;[ "$_s" = Q ]&&break;$_pf '\n%s:CHK:%s\n' "$_m" "$_s";IFS= read -r _a||break;case "$_a" in "$_m") eval "$_s";[ -n "$_g" ]&&)sh" +
                sttyCmd +
                R"sh( -echo;;x)break;;*):;;esac;done;[ -n "$_g" ]&&)sh" +
                sttyCmd +
                R"sh( "$_g";trap - 0;echo;echo "$_m:BYE")sh";
    } else {
        // Never invoke unprobed or broken stty implementations (e.g. old toybox stty -echo corrupts c_iflag/IUCLC).
        stage2Command_ =
                shellInit + "trap 'exit 130' 1 2 15;_m=" + runnerMarkerA_ + "''" + runnerMarkerB_ + ";" + pfInit +
                R"sh(while :;do _s=;echo;echo "$_m:SEND";while IFS= read -r _l&&[ -n "$_l" ];do _s=$_s$_l;done;[ "$_s" = Q ]&&break;$_pf '\n%s:CHK:%s\n' "$_m" "$_s";IFS= read -r _a||break;case "$_a" in "$_m") eval "$_s";;x)break;;*):;;esac;done;echo;echo "$_m:BYE")sh";
    }
    resetWatchdog(computeTimeoutMs(stage2Command_.size() + 256, minProbeTimeoutMs, 15000));
    writePaced(stage2Command_ + '\n', runnerStartAttempts_ > 0);
}

void SerialFileAccess::sendCommandToRunner() {
    if (!transport_.writeRaw) {
        return;
    }
    runnerState_ = RunnerState::WaitCheck;
    runnerPendingCommand_ = false;
    sentCommandLines_.clear();
    QByteArray wire;
    wire.reserve(sentCommand_.size() + 32);
    constexpr qsizetype lineSize = 200;
    for (qsizetype i = 0; i < sentCommand_.size(); i += lineSize) {
        const QByteArray part = sentCommand_.mid(i, std::min(lineSize, sentCommand_.size() - i));
        sentCommandLines_.append(part);
        wire.append(part);
        wire.append('\n');
    }
    wire.append('\n');
    ++commandAttempts_;
    resetWatchdog(pendingCommandTimeoutMs_);
    if (wire.size() > txPaceChunkBytes || commandAttempts_ > 1) {
        writePaced(wire, commandAttempts_ > 1);
    } else {
        transport_.writeRaw(wire);
    }
}

void SerialFileAccess::closeRunner() {
    if (runnerState_ == RunnerState::Inactive) {
        completeDeferredFinish();
        return;
    }
    const bool alreadyReady = (runnerState_ == RunnerState::Ready);
    runnerState_ = RunnerState::Closing;
    runnerPendingCommand_ = false;
    resetWatchdog(closeRunnerTimeoutMs);
    if (alreadyReady && transport_.writeRaw) {
        transport_.writeRaw("Q\n\n");
    }
}

void SerialFileAccess::restartRunnerOrAbort(const QString &errorMessage, const bool sendCtrlC) {
    stopTxPace();
    if (runnerStartAttempts_ < 4) {
        ++runnerStartAttempts_;
        resetStepParser();
        runnerState_ = RunnerState::Inactive;
        if (sendCtrlC && transport_.writeRaw && isAvailable()) {
            transport_.writeRaw(QByteArrayLiteral("\x03\n"));
        }
        const int delayMs = sendCtrlC ? 120 : 50;
        QTimer::singleShot(delayMs, this, [this]() {
            if (hasActive_ && runnerState_ == RunnerState::Inactive) {
                launchRunner();
            }
        });
        return;
    }
    if (sendCtrlC && transport_.writeRaw && isAvailable()) {
        transport_.writeRaw(QByteArrayLiteral("\x03\n"));
    }
    runnerState_ = RunnerState::Inactive;
    abortAllRequests(RemoteFileError::Other, errorMessage);
}

void SerialFileAccess::sendCommand(const QByteArray &command, const int timeoutMs) {
    sentCommand_ = command;
    pendingCommandTimeoutMs_ = timeoutMs;
    commandAttempts_ = 0;
    if (!transport_.writeRaw) {
        return;
    }
    if (step_ == Step::ProbeLiveness) {
        resetWatchdog(timeoutMs);
        transport_.writeRaw(command + '\n');
        return;
    }
    if (runnerState_ == RunnerState::Inactive) {
        runnerStartAttempts_ = 0;
        launchRunner();
    } else if (runnerState_ == RunnerState::Ready) {
        sendCommandToRunner();
    } else {
        runnerPendingCommand_ = true;
        resetWatchdog(timeoutMs);
    }
}

void SerialFileAccess::beginProbeLiveness() {
    step_ = Step::ProbeLiveness;
    iuclcRecoveryAttempted_ = false;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Probing device shell…"), -1, -1);
    const QByteArray cmd = " echo '" + markerA_ + "''" + markerB_ + ":OK'";
    sendCommand(cmd, computeTimeoutMs(128, minProbeTimeoutMs, 20000));
}

void SerialFileAccess::beginProbeCapabilities() {
    step_ = Step::ProbeCapabilities;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Detecting device capabilities…"), -1, -1);

    const QByteArray gzVector =
            R"(\0037\0213\0010\0000\0000\0000\0000\0000\0002\0003\0313\0310\0004\0000\0254\0052\0223\0330\0002\0000\0000\0000)";
    QByteArray cmd = " (_m='" + markerA_ + "''" + markerB_ + "'; ";
    if (!caps_.listingProbed) {
        cmd += R"sh(_pf=''; for _c in printf 'busybox printf'; do case "$($_c '%b' '\0101\0102' 2>/dev/null)" in AB) _pf=$_c; break;; esac; done; )sh";
    } else {
        cmd += "_pf='" + commandOrDefault(caps_.printfCmd, "printf") + "'; ";
    }
    cmd += R"sh(_o(){ if [ -n "$_pf" ]; then $_pf '%s:%s\n' "$_m" "$1"; else echo "$_m:$1"; fi; }; echo; _o START; )sh";
    if (!caps_.listingProbed) {
        cmd += R"sh(_o "CAP:pf=$_pf"; [ -n "$_pf" ] || _pf=printf; )sh";
        cmd += R"sh(_v=''; for _c in base64 'busybox base64'; do case "$($_pf hi|$_c 2>/dev/null)" in *aGk=*) _v=$_c; break;; esac; done; _o "CAP:b64e=$_v"; )sh";
        cmd += R"sh(_v=''; for _c in 'od -A n -v -t x1' 'busybox od -A n -v -t x1'; do case "$($_pf AB|$_c 2>/dev/null)" in *41*42*) _v=$_c; break;; esac; done; )sh";
        cmd += R"sh(if [ -z "$_v" ]; then for _c in hexdump 'busybox hexdump'; do case "$($_pf AB|$_c -v -e '16/1 "%02x "' -e '"\n"' 2>/dev/null)" in *41*42*) _v=$_c; break;; esac; done; fi; _o "CAP:od=$_v"; )sh";
        cmd += R"sh(_v=''; for _c in 'gzip -c' 'busybox gzip -c'; do if $_pf hi|$_c >/dev/null 2>&1; then _v=$_c; break; fi; done; _o "CAP:gzc=$_v"; )sh";
        // Verify stty can restore -g BEFORE toggling -echo, and verify -echo does not mutate c_iflag (guards against toybox 0.7.6 stty bug).
        cmd += R"sh(_v=''; for _c in stty 'busybox stty'; do _g=$($_c -g 2>/dev/null) || continue; case "$_g" in *:*:*) ;; *) continue;; esac; $_c "$_g" 2>/dev/null || continue; [ "$($_c -g 2>/dev/null)" = "$_g" ] || continue; _i1=${_g%%:*}; $_c -echo 2>/dev/null; _g2=$($_c -g 2>/dev/null); $_c "$_g" 2>/dev/null; _g3=$($_c -g 2>/dev/null); if [ "${_g2%%:*}" = "$_i1" ] && [ "$_g3" = "$_g" ]; then _v=$_c; break; fi; done; _o "CAP:stty=$_v"; )sh";
    }
    if (active_.operation == Operation::List || active_.operation == Operation::QueryWorkingDirectory) {
        cmd += "_o END:0)";
        sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
        return;
    }
    cmd += "_bb=0; busybox --help >/dev/null 2>&1 && _bb=1; ";
    cmd += R"sh(_has(){ command -v "$1" >/dev/null 2>&1 || type "$1" >/dev/null 2>&1 || which "$1" >/dev/null 2>&1; }; )sh";
    cmd += R"sh(_f(){ if _has "$1"; then echo "$1"; elif [ $_bb = 1 ] && busybox "$1" --help >/dev/null 2>&1; then echo "busybox $1"; fi; }; )sh";
    cmd += R"sh(for _k in sz rz cat wc mv rm chmod mkdir ls; do _o "CAP:$_k=$(_f $_k)"; done; )sh";
    cmd += R"sh(_v=''; for _c in 'base64 -d' 'busybox base64 -d' 'base64 -D'; do case "$($_pf 'aGk=\n'|$_c 2>/dev/null)" in hi) _v=$_c; break;; esac; done; _o "CAP:b64d=$_v"; )sh";
    cmd += "_g='" + gzVector +
           R"sh('; _v=''; for _c in gunzip 'gzip -d' 'busybox gunzip' 'busybox gzip -d'; do case "$($_pf '%b' "$_g"|$_c 2>/dev/null)" in hi) _v=$_c; break;; esac; done; _o "CAP:gzd=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in sha256sum 'busybox sha256sum'; do case "$($_pf hi|$_c 2>/dev/null)" in 8f434346648f6b96*) _v=$_c; break;; esac; done; _o "CAP:sha=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in stat 'busybox stat'; do case "$($_c -c '%s %a' -- / 2>/dev/null)" in [0-9]*' '[0-7]*) _v=$_c; break;; esac; done; _o "CAP:stat=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in readlink 'busybox readlink'; do $_c -f -- / >/dev/null 2>&1 && { _v=$_c; break; }; done; _o "CAP:rl=$_v"; )sh";
    cmd += "_o END:0)";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 512, minCommandTimeoutMs, 30000));
}

void SerialFileAccess::beginTransparencyTest() {
    step_ = Step::TestTransparency;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Testing raw serial channel transparency…"), -1, -1);

    const QByteArray vector = rawTransparencyVector();
    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (" + pfCmd + R"( '\n%s%s:START\n%s%s:RAW:%d\n' ')" + markerA_ + "' '" + markerB_ +
                     "' '" + markerA_ + "' '" + markerB_ + "' " + QByteArray::number(vector.size()) + "; ";
    cmd += pfCmd + " '%b' '" + encodePrintfOctal(vector) + "'; ";
    cmd += pfCmd + " '\\n%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";

    maxPayloadBytes_ = vector.size() + 64;
    sendCommand(cmd, computeTimeoutMs(cmd.size() + vector.size() + 128, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::beginListDirectory() {
    if (caps_.base64EncCmd.isEmpty() && caps_.odCmd.isEmpty()) {
        if (rawChannelState_ == RawChannelState::Unknown) {
            stepAfterTransparency_ = Step::ListDirectory;
            beginTransparencyTest();
            return;
        }
        if (rawChannelState_ == RawChannelState::NotTransparent) {
            finishActiveList({}, tr("Cannot list directory losslessly: raw serial channel alters bytes and neither base64 nor od is available."));
            return;
        }
    }

    step_ = Step::ListDirectory;
    resetStepParser();
    generateMarker();
    maxPayloadBytes_ = maxDirectoryPayloadBytes;
    emit requestProgress(active_.id, tr("Listing directory…"), -1, -1);

    QByteArray encoder;
    bool rawMode = false;
    if (!caps_.base64EncCmd.isEmpty()) {
        encoder = caps_.base64EncCmd;
    } else if (!caps_.odCmd.isEmpty()) {
        encoder = caps_.odCmd;
    } else {
        rawMode = true;
    }
    listUsesGzip_ = !rawMode && GzipCodec::isAvailable() && !caps_.gzipCmd.isEmpty();

    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (_m='" + markerA_ + "''" + markerB_ +
                     R"sh('; _o(){ echo "$_m:$1"; }; echo; _o START; )sh";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_d"), active_.path, pfCmd) + "; _rc=0; ";
    cmd += R"sh(if [ ! -e "$_d" ]; then _o ERR:ENOENT; elif [ ! -d "$_d" ]; then _o ERR:ENOTDIR; elif [ ! -r "$_d" ] || [ ! -x "$_d" ]; then _o ERR:EACCES; else )sh";
    if (rawMode) {
        cmd += "_o RAWDELIM; ";
    } else if (!caps_.base64EncCmd.isEmpty()) {
        cmd += "_o DATA:b64; ";
    } else {
        cmd += "_o DATA:od; ";
    }
    // Some device shells run printf as an external program. Bound each argument
    // batch so large directories do not fork once per entry or exceed ARG_MAX.
    cmd += R"({ set --; _p="$_d"; [ "$_p" = "/" ] && _p=""; )";
    cmd += R"(for _e in "$_p"/* "$_p"/.*; do )";
    cmd += R"(_n=${_e##*/}; )";
    cmd += R"(case "$_n" in .|..) continue;; esac; )";
    cmd += R"([ ! -e "$_e" ] && [ ! -L "$_e" ] && continue; )";
    cmd += R"(if [ -d "$_e" ]; then _t=D; else _t=F; fi; )";
    cmd += R"(set -- "$@" "$_t$_n"; if [ "$#" -eq 64 ]; then )" + pfCmd + R"( '%s\0' "$@"; set --; fi; done; )";
    cmd += R"(if [ "$#" -gt 0 ]; then )" + pfCmd + R"( '%s\0' "$@"; fi; })";
    if (listUsesGzip_) {
        cmd += " | " + caps_.gzipCmd;
    }
    if (!rawMode) {
        cmd += " | " + encoder;
    }
    cmd += "; _rc=$?";
    if (rawMode) {
        cmd += "; echo; _o RAWEND";
    }
    cmd += R"sh(; fi; echo; _o "END:$_rc"))sh";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
}

void SerialFileAccess::beginQueryWorkingDirectory() {
    step_ = Step::QueryWorkingDirectory;
    resetStepParser();
    generateMarker();
    resolvedPath_.clear();

    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (_m='" + markerA_ + "''" + markerB_ +
                     R"sh('; _o(){ echo "$_m:$1"; }; echo; _o START; )sh";
    cmd += "_pwd=$(pwd -P 2>/dev/null || pwd; " + pfCmd + R"sh( x); _pwd=${_pwd%x}; _pwd=${_pwd%?}; )sh";
    cmd += R"sh(case "$_pwd" in /*) )sh";
    cmd += buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_pwd")) + "; ";
    cmd += R"sh(_o END:0;; *) _o END:1;; esac))sh";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::beginInspectPath() {
    step_ = Step::InspectPath;
    resetStepParser();
    generateMarker();
    inspectInfo_ = RemoteFileInfo{};

    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (_m='" + markerA_ + "''" + markerB_ +
                     R"sh('; _o(){ echo "$_m:$1"; }; echo; _o START; )sh";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_p"), active_.path, pfCmd) + "; ";
    cmd += R"sh(_t=''; if [ -L "$_p" ]; then _t=link; elif [ -d "$_p" ]; then _t=dir; elif [ -f "$_p" ]; then _t=file; elif [ -e "$_p" ]; then _t=other; fi; )sh";
    cmd += R"sh(if [ -z "$_t" ]; then _o ERR:ENOENT; else )sh";
    if (!caps_.statCmd.isEmpty()) {
        cmd += "_st=$(" + caps_.statCmd + R"sh( -c '%a:%s:%u:%g:%Y' -- "$_p" 2>/dev/null); )sh";
        cmd += R"sh(case "$_st" in [0-7]*:[0-9]*:[0-9]*:[0-9]*:[0-9]*) _o "INFO:$_t:$_st";; *) )sh";
        cmd += R"sh(_o "INFO:$_t"; )sh";
        cmd += buildFileModeSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_md")) + "; ";
        cmd += R"sh(_o "INFOMODE:$_md"; )sh";
        cmd += R"sh(if [ "$_t" = file ]; then )sh" +
               buildFileSizeSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_sz")) +
               R"sh(; _o "INFOSIZE:$_sz"; fi;; esac; )sh";
    } else {
        cmd += R"sh(_o "INFO:$_t"; )sh";
        cmd += buildFileModeSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_md")) + "; ";
        cmd += R"sh(_o "INFOMODE:$_md"; )sh";
        cmd += R"sh(if [ "$_t" = file ]; then )sh" +
               buildFileSizeSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_sz")) +
               R"sh(; _o "INFOSIZE:$_sz"; fi; )sh";
    }
    cmd += R"sh(fi; _o END:0))sh";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::beginManageSimple() {
    step_ = Step::ManageSimple;
    resetStepParser();
    generateMarker();
    simpleManageResult_.clear();

    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    const QByteArray mkdirCmd = commandOrDefault(caps_.mkdirCmd, "mkdir");
    const QByteArray mvCmd = commandOrDefault(caps_.mvCmd, "mv");
    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");

    QByteArray cmd = " (_m='" + markerA_ + "''" + markerB_ +
                     R"sh('; _o(){ echo "$_m:$1"; }; echo; _o START; )sh";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_p"), active_.path, pfCmd) + "; ";
    switch (active_.operation) {
        case Operation::Mkdir:
            cmd += R"sh(if [ -e "$_p" ] || [ -L "$_p" ]; then _o ERR:EEXIST; else )sh";
            cmd += mkdirCmd + R"sh( -- "$_p" 2>/dev/null && _o OK || _o ERR:FAIL; fi; )sh";
            break;
        case Operation::CreateFile:
            cmd += R"sh(if [ -e "$_p" ] || [ -L "$_p" ]; then _o ERR:EEXIST; else )sh";
            cmd += R"sh((set -C 2>/dev/null; : > "$_p") 2>/dev/null && _o OK || _o ERR:FAIL; fi; )sh";
            break;
        case Operation::Rename:
            cmd += buildAssignPathSnippet(QByteArrayLiteral("_d"), active_.destination, pfCmd) + "; ";
            cmd += R"sh(if [ ! -e "$_p" ] && [ ! -L "$_p" ]; then _o ERR:ENOENT; elif [ -e "$_d" ] || [ -L "$_d" ]; then _o ERR:EEXIST; else )sh";
            cmd += mvCmd + R"sh( -- "$_p" "$_d" 2>/dev/null && _o OK || _o ERR:FAIL; fi; )sh";
            break;
        case Operation::Remove:
            cmd += R"sh(if [ ! -e "$_p" ] && [ ! -L "$_p" ]; then _o ERR:ENOENT; else )sh";
            cmd += rmCmd + R"sh( -rf -- "$_p" 2>/dev/null; if [ ! -e "$_p" ] && [ ! -L "$_p" ]; then _o OK; else _o ERR:FAIL; fi; fi; )sh";
            break;
        default:
            cmd += R"sh(_o ERR:FAIL; )sh";
            break;
    }
    cmd += R"sh(_o END:0))sh";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 60000));
}

void SerialFileAccess::beginReadStat() {
    step_ = Step::ReadStat;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Checking file metadata…"), -1, -1);

    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (_m='" + markerA_ + "''" + markerB_ +
                     R"sh('; _o(){ echo "$_m:$1"; }; echo; _o START; )sh";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_p"), active_.path, pfCmd) + "; ";
    cmd += buildResolveSymlinkSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_real")) + "; ";
    cmd += R"sh(if [ ! -e "$_real" ]; then _o STAT:TYPE=missing; elif [ -d "$_real" ]; then _o STAT:TYPE=dir; elif [ -p "$_real" ]; then _o STAT:TYPE=fifo; elif [ -S "$_real" ]; then _o STAT:TYPE=socket; elif [ -b "$_real" ]; then _o STAT:TYPE=block; elif [ -c "$_real" ]; then _o STAT:TYPE=char; elif [ -f "$_real" ]; then )sh";
    cmd += "_r=0; [ -r \"$_real\" ] && _r=1; ";
    cmd += "_w=0; [ -w \"$_real\" ] && _w=1; ";
    cmd += buildFileSizeSnippet(caps_, QByteArrayLiteral("_real"), QByteArrayLiteral("_sz")) + "; ";
    cmd += R"sh(_o "STAT:TYPE=file:R=$_r:W=$_w:SIZE=$_sz"; )sh";
    cmd += "if [ -L \"$_p\" ]; then " + buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
    cmd += R"sh(else _o STAT:TYPE=other; fi; _o END:0))sh";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

SerialFileAccess::ReadMethod SerialFileAccess::selectReadMethod(const bool allowZmodem, const bool allowCat) const {
    if (allowZmodem && !caps_.szCmd.isEmpty() && transport_.beginZmodemDownload) {
        return ReadMethod::Zmodem;
    }
    if (!caps_.base64EncCmd.isEmpty()) {
        return ReadMethod::Base64;
    }
    if (!caps_.odCmd.isEmpty()) {
        return ReadMethod::Od;
    }
    if (allowCat && !caps_.catCmd.isEmpty()) {
        return ReadMethod::Cat;
    }
    return ReadMethod::None;
}

SerialFileAccess::WriteMethod SerialFileAccess::selectWriteMethod(const bool allowZmodem) const {
    if (allowZmodem && !caps_.rzCmd.isEmpty() && transport_.beginZmodemUpload) {
        return WriteMethod::Zmodem;
    }
    if (!caps_.base64DecCmd.isEmpty()) {
        return WriteMethod::Base64;
    }
    if (!caps_.printfCmd.isEmpty()) {
        return WriteMethod::Printf;
    }
    return WriteMethod::None;
}

bool SerialFileAccess::canUseStreamingWrite(const WriteMethod method) const {
    return (method == WriteMethod::Base64 || method == WriteMethod::Printf) && !caps_.sttyCmd.isEmpty();
}

bool SerialFileAccess::shouldCompressForRead(const qint64 originalSize) const {
    return !readVerifyMode_ && originalSize >= compressionThresholdBytes &&
           GzipCodec::isAvailable() && !caps_.gzipCmd.isEmpty();
}

bool SerialFileAccess::shouldCompressForWrite(const QByteArray &plain, QByteArray *compressed) const {
    if (plain.size() < writeCompressionThresholdBytes || !GzipCodec::isAvailable() || caps_.gunzipCmd.isEmpty()) {
        return false;
    }
    QByteArray gz;
    if (!GzipCodec::compress(plain, &gz)) {
        return false;
    }
    if (gz.size() + minWriteCompressionSavingsBytes >= plain.size()) {
        return false;
    }
    if (compressed != nullptr) {
        *compressed = std::move(gz);
    }
    return true;
}

void SerialFileAccess::beginReadTransfer(const ReadMethod requestedMethod) {
    ReadMethod method = requestedMethod;
    const QByteArray targetPath = readVerifyMode_ ? remotePlainPath_ : resolvedPath_;
    const qint64 origSize = readVerifyMode_ ? static_cast<qint64>(active_.contents.size()) : remoteFileSize_;
    const bool tryGzip = shouldCompressForRead(origSize);
    const QString stagePrefix = readVerifyMode_ ? tr("Verifying…") : tr("Loading…");

    if (method == ReadMethod::Zmodem) {
        // Avoid ZMODEM filename edge cases for control chars/backslashes unless compressed into a temp ASCII file.
        const qsizetype slashPos = targetPath.lastIndexOf('/');
        const QByteArray baseName = slashPos >= 0 ? targetPath.mid(slashPos + 1) : targetPath;
        bool useZmodem = tryGzip || !hasControlOrBackslash(baseName);
        if (useZmodem) {
            zmodemTempDir_ = std::make_unique<QTemporaryDir>();
            if (!zmodemTempDir_->isValid()) {
                zmodemTempDir_.reset();
                useZmodem = false;
            }
        }
        if (useZmodem) {
            zmodemStarted_ = false;
            zmodemCompleted_ = false;
            zmodemOk_ = false;
            zmodemFiles_.clear();
            zmodemError_.clear();
            zmodemShellDone_ = false;
            zmodemShellExitCode_ = -1;

            const bool started = transport_.beginZmodemDownload(
                    zmodemTempDir_->path(),
                    active_.maxBytes,
                    [this, stagePrefix](const qint64 transferred, const qint64 total) {
                        if (!hasActive_ || step_ != Step::ReadZmodem) {
                            return;
                        }
                        zmodemStarted_ = true;
                        resetWatchdog(computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
                        emit requestProgress(active_.id, stagePrefix, transferred, total);
                    },
                    [this](const bool ok, const QStringList &files, const QString &error) {
                        handleZmodemReadFinished(ok, files, error);
                    });
            if (!started) {
                zmodemTempDir_.reset();
                useZmodem = false;
            }
        }
        if (useZmodem) {
            currentReadMethod_ = ReadMethod::Zmodem;
            readUsesGzip_ = false;
            resetStepParser();
            generateMarker();
            maxPayloadBytes_ = active_.maxBytes;
            step_ = Step::ReadZmodem;
            emit requestProgress(active_.id, stagePrefix, 0, origSize);
            const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
            const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
            QByteArray cmd = " (" + pfCmd + " '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
            cmd += buildAssignPathSnippet(QByteArrayLiteral("_r"), targetPath, pfCmd) + "; _rc=1; _sent=0; ";
            if (tryGzip) {
                // Android and minimal consoles may have neither TMPDIR nor /tmp.
                const QByteArray mkdirCmd = commandOrDefault(caps_.mkdirCmd, "mkdir");
                cmd += R"(for _d in "${TMPDIR:-}" /tmp /data/local/tmp /var/tmp /dev/shm; do [ -d "$_d" ] || continue; )";
                cmd += "_td=\"$_d/.qshell_gz_" + randomHex(6) + "\"; ";
                cmd += mkdirCmd + R"( -m 700 -- "$_td" 2>/dev/null || continue; )";
                cmd += "trap '" + rmCmd + R"( -rf -- "$_td"' 0; _gz=$_td/payload.gz; )";
                cmd += "if " + caps_.gzipCmd + R"( < "$_r" > "$_gz" 2>/dev/null; then )";
                cmd += buildFileSizeSnippet(caps_, QByteArrayLiteral("_gz"), QByteArrayLiteral("_gs")) + "; ";
                cmd += R"(if [ -n "$_gs" ] && [ "$_gs" -lt )" + QByteArray::number(origSize) + " ]; then ";
                cmd += pfCmd + " '%s%s:ZMODE:gzip:%s\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_gs\"; ";
                cmd += caps_.szCmd + " -b -e \"$_gz\" 2>/dev/null; _rc=$?; ";
                cmd += "_sent=1; fi; break; else " + rmCmd + R"( -rf -- "$_td" 2>/dev/null; fi; done; )";
            }
            cmd += "if [ \"$_sent\" = 0 ]; then ";
            cmd += pfCmd + " '%s%s:ZMODE:raw:" + QByteArray::number(origSize) + "\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
            cmd += caps_.szCmd + " -b -e \"$_r\" 2>/dev/null; _rc=$?; fi; ";
            cmd += pfCmd + " '\\n%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";

            sendCommand(cmd, computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
            return;
        }
        method = selectReadMethod(false, true);
    }

    if (method == ReadMethod::None) {
        const QString error = tr("No supported file read tool is available on the device.");
        if (readVerifyMode_) {
            beginWriteCleanup(RemoteFileError::Other, tr("Cannot verify uploaded file before replacing target; save aborted."));
        } else {
            finishActiveFile({}, RemoteFileError::Other, error, resolvedWritable_);
        }
        return;
    }

    if (method == ReadMethod::Cat) {
        if (rawChannelState_ == RawChannelState::Unknown) {
            stepAfterTransparency_ = Step::ReadCat;
            beginTransparencyTest();
            return;
        }
        if (rawChannelState_ == RawChannelState::NotTransparent) {
            if (readVerifyMode_) {
                beginWriteCleanup(RemoteFileError::Other, tr("Cannot verify uploaded file before replacing target; save aborted."));
            } else {
                finishActiveFile({}, RemoteFileError::Other,
                                 tr("Cannot read file losslessly: the serial channel alters raw bytes (such as newline conversion) and neither sz, base64, nor od is available."),
                                 resolvedWritable_);
            }
            return;
        }
    }

    currentReadMethod_ = method;
    readUsesGzip_ = false;
    resetStepParser();
    generateMarker();
    maxPayloadBytes_ = active_.maxBytes;

    const QByteArray wcCmd = commandOrDefault(caps_.wcCmd, "wc");
    QByteArray encoder;
    QByteArray dataTag;
    if (method == ReadMethod::Base64) {
        step_ = Step::ReadBase64;
        encoder = caps_.base64EncCmd;
        dataTag = QByteArrayLiteral("b64");
    } else if (method == ReadMethod::Od) {
        step_ = Step::ReadOd;
        encoder = caps_.odCmd;
        dataTag = QByteArrayLiteral("od");
    } else {
        step_ = Step::ReadCat;
        encoder = caps_.catCmd;
        dataTag = QByteArrayLiteral("raw");
    }

    emit requestProgress(active_.id, stagePrefix, 0, origSize);

    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (" + pfCmd + " '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_r"), targetPath, pfCmd) + "; _rc=0; ";
    if (tryGzip) {
        cmd += "_gs=$(" + caps_.gzipCmd + " < \"$_r\" 2>/dev/null | " + wcCmd + " -c); set -- $_gs; _gs=$1; ";
        cmd += R"(if [ -n "$_gs" ] && [ "$_gs" -lt )" + QByteArray::number(origSize) + " ]; then ";
        if (method == ReadMethod::Cat) {
            cmd += pfCmd + " '%s%s:MODE:gzip:%s\\n%s%s:RAW:%s\\n' '" + markerA_ + "' '" + markerB_ +
                   "' \"$_gs\" '" + markerA_ + "' '" + markerB_ + "' \"$_gs\"; ";
            cmd += caps_.gzipCmd + " < \"$_r\" 2>/dev/null; _rc=$?; ";
        } else {
            cmd += pfCmd + " '%s%s:MODE:gzip:%s\\n%s%s:DATA:" + dataTag + "\\n' '" + markerA_ + "' '" + markerB_ +
                   "' \"$_gs\" '" + markerA_ + "' '" + markerB_ + "'; ";
            cmd += caps_.gzipCmd + " < \"$_r\" 2>/dev/null | " + encoder + "; _rc=$?; ";
        }
        cmd += "else ";
    }
    if (method == ReadMethod::Cat) {
        cmd += pfCmd + " '%s%s:MODE:raw:" + QByteArray::number(origSize) + "\\n%s%s:RAW:" +
               QByteArray::number(origSize) + "\\n' '" + markerA_ + "' '" + markerB_ +
               "' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += encoder + " < \"$_r\"; _rc=$?; ";
    } else {
        cmd += pfCmd + " '%s%s:MODE:raw:" + QByteArray::number(origSize) + "\\n%s%s:DATA:" + dataTag + "\\n' '" +
               markerA_ + "' '" + markerB_ + "' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += encoder + " < \"$_r\"; _rc=$?; ";
    }
    if (tryGzip) {
        cmd += "fi; ";
    }
    cmd += pfCmd + " '\\n%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";

    sendCommand(cmd, computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
}

void SerialFileAccess::beginWritePrepare() {
    currentWriteMethod_ = selectWriteMethod(writeZmodemFallbackAllowed_);
    if (currentWriteMethod_ == WriteMethod::None) {
        finishActiveFile({}, RemoteFileError::Other,
                         tr("No supported file write tool is available on the device."), true);
        return;
    }

    writeExpectedSha256_ = QCryptographicHash::hash(active_.contents, QCryptographicHash::Sha256).toHex();
    QByteArray compressed;
    if (shouldCompressForWrite(active_.contents, &compressed)) {
        writeUsesGzip_ = true;
        writeWirePayload_ = std::move(compressed);
    } else {
        writeUsesGzip_ = false;
        writeWirePayload_ = active_.contents;
    }

    if (currentWriteMethod_ == WriteMethod::Zmodem) {
        beginWriteTransfer(WriteMethod::Zmodem);
        return;
    }

    if (canUseStreamingWrite(currentWriteMethod_)) {
        beginWriteStream();
        return;
    }

    step_ = Step::WritePrepare;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Preparing to save…"), -1, -1);

    const QByteArray randSuffix = randomHex(6);
    const QByteArray mkdirCmd = commandOrDefault(caps_.mkdirCmd, "mkdir");
    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");

    QByteArray cmd = " (" + pfCmd + " '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_p"), active_.path, pfCmd) + "; ";
    if (active_.createNew) {
        cmd += R"sh(_real="$_p"; _dir=${_real%/*}; [ "$_dir" = "$_real" ] && _dir=.; [ -z "$_dir" ] && _dir=/; )sh";
        cmd += R"(if [ -e "$_real" ] || [ -L "$_real" ]; then )" + pfCmd + " '%s%s:PREP:ERR:EEXIST\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += "elif [ ! -d \"$_dir\" ]; then " + pfCmd + " '%s%s:PREP:ERR:ENOENT\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += "elif [ ! -w \"$_dir\" ]; then " + pfCmd + " '%s%s:PREP:ERR:EACCES\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += "else _mode=0644; ";
    } else {
        cmd += buildResolveSymlinkSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_real")) + "; ";
        cmd += "if [ ! -e \"$_real\" ]; then " + pfCmd + " '%s%s:PREP:ERR:ENOENT\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += "elif [ ! -f \"$_real\" ]; then " + pfCmd + " '%s%s:PREP:ERR:NOTREG\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += "elif [ ! -w \"$_real\" ]; then " + pfCmd + " '%s%s:PREP:ERR:EACCES\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += "else ";
        cmd += buildFileModeSnippet(caps_, QByteArrayLiteral("_real"), QByteArrayLiteral("_mode")) + "; ";
        cmd += "_dir=${_real%/*}; [ -z \"$_dir\" ] && _dir=/; ";
    }
    cmd += R"(_base="$_dir"; [ "$_base" = "/" ] && _base=''; )";

    const QByteArray stageSuffix = QByteArrayLiteral(".qshell_tmp_") + randSuffix;
    const QByteArray plainSuffix = QByteArrayLiteral(".qshell_out_") + randSuffix;
    const QByteArray rzDirSuffix = QByteArrayLiteral(".qshell_rz_") + randSuffix;

    if (currentWriteMethod_ == WriteMethod::Zmodem) {
        cmd += "_rzd=\"$_base/" + rzDirSuffix + "\"; ";
        cmd += "_out=\"$_base/" + plainSuffix + "\"; ";
        cmd += "if " + mkdirCmd + " -m 700 -- \"$_rzd\" 2>/dev/null; then ";
        if (writeUsesGzip_) {
            cmd += "if (: > \"$_out\") 2>/dev/null; then ";
            cmd += pfCmd + " '%s%s:PREP:OK:%s:" + rzDirSuffix + ":" + plainSuffix + "\\n' '" +
                   markerA_ + "' '" + markerB_ + "' \"$_mode\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
            cmd += "else " + rmCmd + " -rf -- \"$_rzd\" 2>/dev/null; ";
            cmd += pfCmd + " '%s%s:PREP:ERR:ETMP\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
        } else {
            cmd += pfCmd + " '%s%s:PREP:OK:%s:" + rzDirSuffix + ":\\n' '" +
                   markerA_ + "' '" + markerB_ + "' \"$_mode\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
        }
        cmd += "else " + pfCmd + " '%s%s:PREP:ERR:ETMP\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
    } else {
        cmd += "_stg=\"$_base/" + stageSuffix + "\"; ";
        cmd += "_out=\"$_base/" + plainSuffix + "\"; ";
        cmd += "if (: > \"$_stg\") 2>/dev/null; then ";
        if (writeUsesGzip_) {
            cmd += "if (: > \"$_out\") 2>/dev/null; then ";
            cmd += pfCmd + " '%s%s:PREP:OK:%s:" + stageSuffix + ":" + plainSuffix + "\\n' '" +
                   markerA_ + "' '" + markerB_ + "' \"$_mode\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
            cmd += "else " + rmCmd + " -f -- \"$_stg\" 2>/dev/null; ";
            cmd += pfCmd + " '%s%s:PREP:ERR:ETMP\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
        } else {
            cmd += pfCmd + " '%s%s:PREP:OK:%s:" + stageSuffix + ":\\n' '" +
                   markerA_ + "' '" + markerB_ + "' \"$_mode\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
        }
        cmd += "else " + pfCmd + " '%s%s:PREP:ERR:ETMP\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
    }

    cmd += "fi; " + pfCmd + " '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";
    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::beginWriteStream() {
    const QString gzipSuffix = writeUsesGzip_ ? QStringLiteral("+gzip") : QString();
    lastWriteMethod_ = (currentWriteMethod_ == WriteMethod::Base64 ? QStringLiteral("base64")
                                                                   : QStringLiteral("printf")) +
                       gzipSuffix;
    writeInlineCommit_ = !caps_.sha256Cmd.isEmpty();
    writeStreamFinishedSending_ = false;
    writeStreamPayloadOffset_ = 0;
    writeStreamWireSent_ = 0;
    writeBytesSent_ = 0;
    writeChunkAcked_ = false;

    step_ = Step::WriteStreamWaitReady;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Preparing to save…"), -1, -1);

    const QByteArray randSuffix = randomHex(6);
    const QByteArray plainSuffix = QByteArrayLiteral(".qshell_out_") + randSuffix;
    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
    const QByteArray chmodCmd = commandOrDefault(caps_.chmodCmd, "chmod");
    const QByteArray mvCmd = commandOrDefault(caps_.mvCmd, "mv");
    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    const QByteArray sttyCmd = caps_.sttyCmd;

    QByteArray cmd = " (exec 2>/dev/null; _mk='" + markerA_ + "''" + markerB_ +
                     "'; _w(){ " + pfCmd + R"( '%s:%s\n' "$_mk" "$1"; }; )" + pfCmd + R"( '\n'; _w START; )";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_p"), active_.path, pfCmd) + "; ";
    if (active_.createNew) {
        cmd += R"(_r="$_p"; _pd=${_r%/*}; [ "$_pd" = "$_r" ] && _pd=.; [ -z "$_pd" ] && _pd=/; )";
        cmd += R"(_e=''; if [ -e "$_r" ] || [ -L "$_r" ]; then _e=EEXIST; elif [ ! -d "$_pd" ]; then _e=ENOENT; elif [ ! -w "$_pd" ]; then _e=EACCES; fi; )";
        cmd += R"(if [ -n "$_e" ]; then _w "PREP:ERR:$_e"; else _md=0644; )";
    } else {
        cmd += buildResolveSymlinkSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_r")) + "; ";
        cmd += R"(_e=''; [ ! -e "$_r" ] && _e=ENOENT; [ -z "$_e" ] && [ ! -f "$_r" ] && _e=NOTREG; [ -z "$_e" ] && [ ! -w "$_r" ] && _e=EACCES; )";
        cmd += R"(if [ -n "$_e" ]; then _w "PREP:ERR:$_e"; else )";
        cmd += buildFileModeSnippet(caps_, QByteArrayLiteral("_r"), QByteArrayLiteral("_md")) + "; ";
    }
    cmd += R"(_d=${_r%/*}; [ "$_d" = "$_r" ] && _d=.; [ "$_d" = / ] && _d=''; _o="$_d/)" + plainSuffix + "\"; ";
    cmd += R"(if : > "$_o"; then )";
    cmd += "_st=$(" + sttyCmd + " -g); ";
    cmd += "trap '[ -n \"$_st\" ] && " + sttyCmd + R"( "$_st" 2>/dev/null; )" + rmCmd +
           R"( -f -- "$_o" 2>/dev/null' 0; trap 'exit 130' 1 2 15; trap '' PIPE; )";
    cmd += sttyCmd + " -echo icanon; ";
    cmd += sttyCmd + " -inlcr -igncr -icrnl -ixon -ixoff -istrip -inpck; ";
    cmd += sttyCmd + " -iuclc; _w READY; ";
    if (currentWriteMethod_ == WriteMethod::Base64) {
        cmd += R"({ while IFS= read -r _l; do [ "$_l" = "$_mk:EOF" ] && break; )" + pfCmd + R"( '%s\n' "$_l"; done; } | )";
        cmd += caps_.base64DecCmd;
        if (writeUsesGzip_) {
            cmd += " | " + caps_.gunzipCmd;
        }
        cmd += R"( > "$_o"; _rc=$?; )";
    } else {
        cmd += R"({ while IFS= read -r _l; do [ "$_l" = "$_mk:EOF" ] && break; )" + caps_.printfCmd +
               R"( '%b' "$_l"; done; })";
        if (writeUsesGzip_) {
            cmd += " | " + caps_.gunzipCmd;
        }
        cmd += R"( > "$_o"; _rc=$?; )";
    }
    cmd += "[ -n \"$_st\" ] && " + sttyCmd + " \"$_st\"; ";
    if (writeInlineCommit_) {
        cmd += buildFileSizeSnippet(caps_, QByteArrayLiteral("_o"), QByteArrayLiteral("_sz")) + "; ";
        cmd += "_sh=$(" + caps_.sha256Cmd + R"( "$_o"); set -- $_sh; _sh=$1; )";
        cmd += R"(if [ "$_rc" = 0 ] && [ "$_sz" = )" + QByteArray::number(active_.contents.size()) +
               R"( ] && [ "$_sh" = ')" + writeExpectedSha256_ + "' ]; then ";
        cmd += R"({ case "$_md" in [0-7]|[0-7][0-7]|[0-7][0-7][0-7]|[0-7][0-7][0-7][0-7]) )" +
               chmodCmd + R"( "$_md" -- "$_o";; esac; }; )";
        if (active_.createNew) {
            cmd += R"(if [ -e "$_r" ] || [ -L "$_r" ]; then )" + rmCmd + R"( -f -- "$_o"; _w COMMIT:ERR:EEXIST; else )" +
                   mvCmd + R"( -- "$_o" "$_r"; _mc=$?; if [ "$_mc" = 0 ]; then _w COMMIT:OK; else )" + rmCmd +
                   R"( -f -- "$_o"; _w "COMMIT:ERR:$_mc"; fi; fi; )";
        } else {
            cmd += mvCmd + R"( -f -- "$_o" "$_r"; _mc=$?; )";
            cmd += R"(if [ "$_mc" = 0 ]; then _w COMMIT:OK; else )" + rmCmd + R"( -f -- "$_o"; _w "COMMIT:ERR:$_mc"; fi; )";
        }
        cmd += "else " + rmCmd + R"( -f -- "$_o"; _w VERIFY:ERR; fi; )";
    } else {
        cmd += R"(if [ "$_rc" = 0 ]; then trap '[ -n "$_st" ] && )" + sttyCmd +
               R"( "$_st" 2>/dev/null' 0; _w "PREP:OK:$_md:)" + plainSuffix + ":\"; ";
        cmd += "if [ -L \"$_p\" ]; then " +
               buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_r")) + "; fi; ";
        cmd += "_w STREAM:OK; else " + rmCmd + R"( -f -- "$_o"; _w "STREAM:ERR:$_rc"; fi; )";
    }
    cmd += R"(else _w PREP:ERR:ETMP; fi; fi; _w END:0))";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::pumpWriteStream() {
    if (!hasActive_ || step_ != Step::WriteStream || writeStreamFinishedSending_) {
        writeStreamTimer_.stop();
        return;
    }

    const int baud = (transport_.baudRate && transport_.baudRate() > 0) ? transport_.baudRate() : 115200;
    const double bytesPerSec = std::max(30.0, (static_cast<double>(baud) / 10.0) * 0.85);
    const qint64 leadBytes = std::clamp<qint64>(static_cast<qint64>(bytesPerSec * 0.06), 256, 1024);
    const qint64 allowedWireBytes =
            static_cast<qint64>((static_cast<double>(writeStreamElapsed_.elapsed()) / 1000.0) * bytesPerSec) +
            leadBytes;
    const qsizetype rawPerLine = currentWriteMethod_ == WriteMethod::Base64 ? base64StreamLineRawBytes
                                                                            : printfStreamLineRawBytes;

    QByteArray batch;
    while (writeStreamPayloadOffset_ < writeWirePayload_.size() && writeStreamWireSent_ < allowedWireBytes) {
        const qsizetype chunkLen = std::min(rawPerLine, writeWirePayload_.size() - writeStreamPayloadOffset_);
        const QByteArray rawChunk = writeWirePayload_.mid(writeStreamPayloadOffset_, chunkLen);
        QByteArray encodedLine =
                currentWriteMethod_ == WriteMethod::Base64 ? rawChunk.toBase64() : encodePrintfOctal(rawChunk);
        encodedLine.append('\n');
        batch.append(encodedLine);
        writeStreamPayloadOffset_ += chunkLen;
        writeBytesSent_ = writeStreamPayloadOffset_;
        writeStreamWireSent_ += encodedLine.size();
    }

    if (writeStreamPayloadOffset_ >= writeWirePayload_.size()) {
        const QByteArray eofLine = marker_ + QByteArrayLiteral(":EOF\n");
        batch.append(eofLine);
        writeStreamWireSent_ += eofLine.size();
        writeStreamFinishedSending_ = true;
        writeStreamTimer_.stop();
    }

    if (!batch.isEmpty() && transport_.writeRaw) {
        transport_.writeRaw(batch);
    }

    emit requestProgress(active_.id, tr("Saving…"), writeBytesSent_, writeWirePayload_.size());

    if (writeStreamFinishedSending_) {
        resetWatchdog(computeTimeoutMs(leadBytes + 8192, minCommandTimeoutMs, 60000));
        if (writeInlineCommit_) {
            step_ = Step::WriteCommit;
            emit requestProgress(active_.id, tr("Verifying saved data…"), -1, -1);
        }
    } else {
        resetWatchdog(computeTimeoutMs(leadBytes + 4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
        if (!writeStreamTimer_.isActive()) {
            writeStreamTimer_.start();
        }
    }
}

void SerialFileAccess::beginWriteTransfer(const WriteMethod method) {
    currentWriteMethod_ = method;
    const QString gzipSuffix = writeUsesGzip_ ? QStringLiteral("+gzip") : QString();

    if (method == WriteMethod::Zmodem) {
        lastWriteMethod_ = QStringLiteral("zmodem") + gzipSuffix;
        writeInlineCommit_ = !caps_.sha256Cmd.isEmpty();
        writeCommitInFlight_ = false;
        writeChunkAcked_ = false;
        pendingCleanupErrorCode_ = RemoteFileError::None;
        pendingCleanupErrorMessage_.clear();

        zmodemTempDir_ = std::make_unique<QTemporaryDir>();
        if (!zmodemTempDir_->isValid()) {
            zmodemTempDir_.reset();
            writeZmodemFallbackAllowed_ = false;
            finishActiveFile({}, RemoteFileError::Other, tr("Cannot create local temporary directory."), true);
            return;
        }
        const QString uploadName = writeUsesGzip_ ? QStringLiteral("payload.gz") : QStringLiteral("payload.bin");
        const QString localPath = zmodemTempDir_->filePath(uploadName);
        QFile localFile(localPath);
        if (!localFile.open(QIODevice::WriteOnly) ||
            localFile.write(writeWirePayload_) != writeWirePayload_.size() ||
            !localFile.flush()) {
            zmodemTempDir_.reset();
            finishActiveFile({}, RemoteFileError::Other, tr("Cannot write temporary upload file."), true);
            return;
        }
        localFile.close();

        zmodemStarted_ = false;
        zmodemCompleted_ = false;
        zmodemOk_ = false;
        zmodemFiles_.clear();
        zmodemError_.clear();
        zmodemShellDone_ = false;
        zmodemShellExitCode_ = -1;

        const bool started = transport_.beginZmodemUpload(
                localPath,
                [this](const qint64 transferred, const qint64 total) {
                    if (!hasActive_ || step_ != Step::WriteZmodem) {
                        return;
                    }
                    zmodemStarted_ = true;
                    resetWatchdog(computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
                    emit requestProgress(active_.id, tr("Saving…"), transferred, total);
                },
                [this](const bool ok, const QStringList &files, const QString &error) {
                    handleZmodemWriteFinished(ok, files, error);
                });
        if (!started) {
            zmodemTempDir_.reset();
            writeZmodemFallbackAllowed_ = false;
            QTimer::singleShot(0, this, &SerialFileAccess::beginWritePrepare);
            return;
        }

        step_ = Step::WriteZmodem;
        resetStepParser();
        generateMarker();
        emit requestProgress(active_.id, tr("Saving…"), 0, writeWirePayload_.size());

        const QByteArray randSuffix = randomHex(6);
        const QByteArray rzDirSuffix = QByteArrayLiteral(".qshell_rz_") + randSuffix;
        const QByteArray plainSuffix = QByteArrayLiteral(".qshell_out_") + randSuffix;
        const QByteArray mkdirCmd = commandOrDefault(caps_.mkdirCmd, "mkdir");
        const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
        const QByteArray chmodCmd = commandOrDefault(caps_.chmodCmd, "chmod");
        const QByteArray mvCmd = commandOrDefault(caps_.mvCmd, "mv");

        const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");

        QByteArray cmd = " (exec 2>/dev/null; _mk='" + markerA_ + "''" + markerB_ +
                         R"sh('; _w(){ echo "$_mk:$1"; }; echo; _w START; )sh";
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_p"), active_.path, pfCmd) + "; ";
        if (active_.createNew) {
            cmd += R"sh(_rc=0; _r="$_p"; _pd=${_r%/*}; [ "$_pd" = "$_r" ] && _pd=.; [ -z "$_pd" ] && _pd=/; )sh";
            cmd += R"sh(_e=''; if [ -e "$_r" ] || [ -L "$_r" ]; then _e=EEXIST; elif [ ! -d "$_pd" ]; then _e=ENOENT; elif [ ! -w "$_pd" ]; then _e=EACCES; fi; )sh";
            cmd += R"sh(if [ -n "$_e" ]; then _w "PREP:ERR:$_e"; else _md=0644; )sh";
        } else {
            cmd += buildResolveSymlinkSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_r")) + "; ";
            cmd += R"sh(_rc=0; _e=''; [ ! -e "$_r" ] && _e=ENOENT; [ -z "$_e" ] && [ ! -f "$_r" ] && _e=NOTREG; [ -z "$_e" ] && [ ! -w "$_r" ] && _e=EACCES; )sh";
            cmd += R"sh(if [ -n "$_e" ]; then _w "PREP:ERR:$_e"; else )sh";
            cmd += buildFileModeSnippet(caps_, QByteArrayLiteral("_r"), QByteArrayLiteral("_md")) + "; ";
        }
        cmd += R"sh(_d=${_r%/*}; [ "$_d" = "$_r" ] && _d=.; [ "$_d" = / ] && _d=''; )sh";
        cmd += "_rzd=\"$_d/" + rzDirSuffix + "\"; _o=\"$_d/" + plainSuffix + "\"; ";
        cmd += "if " + mkdirCmd + R"sh( -m 700 -- "$_rzd"; then )sh";
        cmd += "trap '" + rmCmd + R"sh( -rf -- "$_rzd" "$_o"' 0; )sh";
        cmd += "if cd -- \"$_rzd\"; then " + caps_.rzCmd + " -b -e -y; _rc=$?; ";
        cmd += "if [ \"$_rc\" = 0 ]; then ";
        if (writeUsesGzip_) {
            cmd += caps_.gunzipCmd + R"sh( < "$_rzd/payload.gz" > "$_o"; _rc=$?; )sh";
            cmd += R"sh([ "$_rc" = 0 ] || _w GUNZIP:ERR; )sh";
        } else if (writeInlineCommit_) {
            cmd += R"sh(_o="$_rzd/payload.bin"; )sh";
        } else {
            cmd += mvCmd + R"sh( -f -- "$_rzd/payload.bin" "$_o"; _rc=$?; )sh";
        }
        cmd += "if [ \"$_rc\" = 0 ]; then ";
        if (writeInlineCommit_) {
            cmd += buildFileSizeSnippet(caps_, QByteArrayLiteral("_o"), QByteArrayLiteral("_sz")) + "; ";
            cmd += "_sh=$(" + caps_.sha256Cmd + R"( "$_o"); set -- $_sh; _sh=$1; )";
            cmd += R"(if [ "$_sz" = )" + QByteArray::number(active_.contents.size()) +
                   R"( ] && [ "$_sh" = ')" + writeExpectedSha256_ + "' ]; then ";
            cmd += R"({ case "$_md" in [0-7]|[0-7][0-7]|[0-7][0-7][0-7]|[0-7][0-7][0-7][0-7]) )" +
                   chmodCmd + R"( "$_md" -- "$_o";; esac; }; )";
            if (active_.createNew) {
                cmd += R"(if [ -e "$_r" ] || [ -L "$_r" ]; then _w COMMIT:ERR:EEXIST; else )" + mvCmd +
                       R"( -- "$_o" "$_r"; _mc=$?; if [ "$_mc" = 0 ]; then _w COMMIT:OK; else _w "COMMIT:ERR:$_mc"; fi; fi; )";
            } else {
                cmd += mvCmd + R"( -f -- "$_o" "$_r"; _mc=$?; )";
                cmd += R"(if [ "$_mc" = 0 ]; then _w COMMIT:OK; else _w "COMMIT:ERR:$_mc"; fi; )";
            }
            cmd += R"(else _w VERIFY:ERR; fi; )";
        } else {
            cmd += "trap '" + rmCmd + R"sh( -rf -- "$_rzd"' 0; )sh";
            cmd += R"sh(_w "PREP:OK:$_md:)sh" + plainSuffix + ":\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_r")) + "; fi; ";
            cmd += "_w STAGE:OK; ";
        }
        cmd += "fi; fi; else _rc=1; fi; else _w PREP:ERR:ETMP; fi; fi; echo; _w \"END:$_rc\")";

        sendCommand(cmd, computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
        return;
    }

    lastWriteMethod_ = (method == WriteMethod::Base64 ? QStringLiteral("base64") : QStringLiteral("printf")) + gzipSuffix;
    const qsizetype chunkRawSize = method == WriteMethod::Base64 ? base64ChunkRawBytes : printfChunkRawBytes;
    writeChunkIndex_ = 0;
    writeBytesSent_ = 0;
    writeChunkCount_ = writeWirePayload_.isEmpty()
                               ? 0
                               : (writeWirePayload_.size() + chunkRawSize - 1) / chunkRawSize;

    if (writeChunkCount_ == 0) {
        if (writeUsesGzip_) {
            beginWriteGunzip();
        } else {
            beginWriteVerify();
        }
        return;
    }

    step_ = Step::WriteChunk;
    sendNextWriteChunk();
}

void SerialFileAccess::sendNextWriteChunk() {
    const qsizetype chunkRawSize = currentWriteMethod_ == WriteMethod::Base64 ? base64ChunkRawBytes : printfChunkRawBytes;
    const qsizetype offset = writeChunkIndex_ * chunkRawSize;
    const QByteArray chunk = writeWirePayload_.mid(offset, chunkRawSize);

    resetStepParser();
    generateMarker();
    writeChunkAcked_ = false;
    emit requestProgress(active_.id, tr("Saving…"), writeBytesSent_, writeWirePayload_.size());

    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (" + pfCmd + " '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_t"), remoteStagePath_, pfCmd) + "; ";
    if (currentWriteMethod_ == WriteMethod::Base64) {
        cmd += pfCmd + " '%s\\n' '" + chunk.toBase64() + "' | " + caps_.base64DecCmd + " >> \"$_t\" && ";
    } else {
        cmd += caps_.printfCmd + " '%b' '" + encodePrintfOctal(chunk) + "' >> \"$_t\" && ";
    }
    cmd += pfCmd + " '%s%s:ACK:" + QByteArray::number(writeChunkIndex_) + "\\n' '" + markerA_ + "' '" + markerB_ + "' || ";
    cmd += pfCmd + " '%s%s:ERR:" + QByteArray::number(writeChunkIndex_) + "\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += pfCmd + " '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 128, minCommandTimeoutMs, 60000));
}

void SerialFileAccess::beginWriteGunzip() {
    step_ = Step::WriteGunzip;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Decompressing on device…"), -1, -1);

    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (" + pfCmd + " '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_s"), remoteStagePath_, pfCmd) + "; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_o"), remotePlainPath_, pfCmd) + "; ";
    cmd += caps_.gunzipCmd + R"( < "$_s" > "$_o" 2>/dev/null; _rc=$?; )";
    cmd += rmCmd + " -f -- \"$_s\" 2>/dev/null; ";
    cmd += pfCmd + " '%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 30000));
}

void SerialFileAccess::beginWriteVerify() {
    emit requestProgress(active_.id, tr("Verifying saved data…"), -1, -1);
    if (!caps_.sha256Cmd.isEmpty()) {
        step_ = Step::WriteVerifyHash;
        resetStepParser();
        generateMarker();
        verifySizeText_.clear();
        verifyShaText_.clear();

        const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
        QByteArray cmd = " (" + pfCmd + " '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_o"), remotePlainPath_, pfCmd) + "; ";
        cmd += buildFileSizeSnippet(caps_, QByteArrayLiteral("_o"), QByteArrayLiteral("_sz")) + "; ";
        cmd += "_sh=$(" + caps_.sha256Cmd + " \"$_o\" 2>/dev/null); set -- $_sh; _sh=$1; ";
        cmd += pfCmd + " '%s%s:VSIZE:%s\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_sz\"; ";
        cmd += pfCmd + " '%s%s:VSHA:%s\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_sh\"; ";
        cmd += pfCmd + " '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";
        sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
        return;
    }
    beginWriteVerifyReadback();
}

void SerialFileAccess::beginWriteVerifyReadback() {
    readVerifyMode_ = true;
    readZmodemFallbackAllowed_ = true;
    const ReadMethod method = selectReadMethod(true, true);
    if (method == ReadMethod::None) {
        readVerifyMode_ = false;
        beginWriteCleanup(RemoteFileError::Other,
                          tr("Cannot verify uploaded file before replacing target; save aborted."));
        return;
    }
    beginReadTransfer(method);
}

void SerialFileAccess::beginWriteCommit() {
    step_ = Step::WriteCommit;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Replacing target file…"), -1, -1);

    const QByteArray chmodCmd = commandOrDefault(caps_.chmodCmd, "chmod");
    const QByteArray mvCmd = commandOrDefault(caps_.mvCmd, "mv");
    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");

    QByteArray cmd = " (" + pfCmd + " '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_o"), remotePlainPath_, pfCmd) + "; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_r"), resolvedPath_, pfCmd) + "; ";
    if (isValidOctalMode(remoteMode_)) {
        cmd += chmodCmd + " " + remoteMode_ + " -- \"$_o\" 2>/dev/null; ";
    }
    if (active_.createNew) {
        cmd += R"(if [ -e "$_r" ] || [ -L "$_r" ]; then )" + rmCmd + R"( -f -- "$_o" 2>/dev/null; _rc=1; )";
        if (!remoteTempDir_.isEmpty()) {
            cmd += buildAssignPathSnippet(QByteArrayLiteral("_d"), remoteTempDir_, pfCmd) + "; " + rmCmd +
                   " -rf -- \"$_d\" 2>/dev/null; ";
        }
        cmd += pfCmd + " '%s%s:COMMIT:ERR:EEXIST\\n' '" + markerA_ + "' '" + markerB_ + "'; else ";
        cmd += mvCmd + R"( -- "$_o" "$_r" 2>/dev/null; _rc=$?; )";
        if (!remoteTempDir_.isEmpty()) {
            cmd += buildAssignPathSnippet(QByteArrayLiteral("_d"), remoteTempDir_, pfCmd) + "; " + rmCmd +
                   " -rf -- \"$_d\" 2>/dev/null; ";
        }
        cmd += "if [ \"$_rc\" = 0 ]; then " + pfCmd + " '%s%s:COMMIT:OK\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += "else " + pfCmd + " '%s%s:COMMIT:ERR:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\"; fi; fi; ";
    } else {
        cmd += mvCmd + R"( -f -- "$_o" "$_r" 2>/dev/null; _rc=$?; )";
        if (!remoteTempDir_.isEmpty()) {
            cmd += buildAssignPathSnippet(QByteArrayLiteral("_d"), remoteTempDir_, pfCmd) + "; " + rmCmd +
                   " -rf -- \"$_d\" 2>/dev/null; ";
        }
        cmd += "if [ \"$_rc\" = 0 ]; then " + pfCmd + " '%s%s:COMMIT:OK\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += "else " + pfCmd + " '%s%s:COMMIT:ERR:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\"; fi; ";
    }
    cmd += pfCmd + " '%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::beginWriteCleanup(const RemoteFileError errorCode, const QString &errorMessage) {
    if (!isAvailable() || (remoteStagePath_.isEmpty() && remotePlainPath_.isEmpty() && remoteTempDir_.isEmpty())) {
        finishActiveFile({}, errorCode, errorMessage, true);
        return;
    }
    pendingCleanupErrorCode_ = errorCode;
    pendingCleanupErrorMessage_ = errorMessage;
    step_ = Step::WriteCleanup;
    resetStepParser();
    generateMarker();

    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = " (" + pfCmd + " '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    if (!remoteStagePath_.isEmpty()) {
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_a"), remoteStagePath_, pfCmd) + "; " + rmCmd + " -f -- \"$_a\" 2>/dev/null; ";
    }
    if (!remotePlainPath_.isEmpty() && remotePlainPath_ != remoteStagePath_) {
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_b"), remotePlainPath_, pfCmd) + "; " + rmCmd + " -f -- \"$_b\" 2>/dev/null; ";
    }
    if (!remoteTempDir_.isEmpty()) {
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_c"), remoteTempDir_, pfCmd) + "; " + rmCmd + " -rf -- \"$_c\" 2>/dev/null; ";
    }
    cmd += pfCmd + " '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 128, cleanupTimeoutMs, 10000));
}

QByteArray SerialFileAccess::consumeBackendData(const QByteArray &data) {
    if ((!hasActive_ && runnerState_ == RunnerState::Inactive) || data.isEmpty()) {
        return data;
    }

    QByteArray passthrough;
    lineBuffer_.append(data);

    while ((hasActive_ || runnerState_ != RunnerState::Inactive) && !lineBuffer_.isEmpty()) {
        if (payloadMode_ == PayloadMode::RawFixed || payloadMode_ == PayloadMode::RawDelimited) {
            const qsizetype before = lineBuffer_.size();
            consumeRawBytes(&passthrough);
            if (lineBuffer_.size() == before) {
                break;
            }
            continue;
        }

        const qsizetype newlinePos = lineBuffer_.indexOf('\n');
        if (newlinePos < 0) {
            // Keep incomplete lines buffered; guard against runaway binary noise.
            if (lineBuffer_.size() > 64 * 1024 && !sawStart_) {
                passthrough.append(lineBuffer_);
                lineBuffer_.clear();
            }
            break;
        }

        const QByteArray rawLine = lineBuffer_.left(newlinePos + 1);
        lineBuffer_.remove(0, newlinePos + 1);
        handleLine(rawLine, &passthrough);
    }

    return passthrough;
}

bool SerialFileAccess::isCommandEchoLine(const QByteArray &trimmedLine) const {
    if (trimmedLine.isEmpty()) {
        return true;
    }
    if (!markerA_.isEmpty() && trimmedLine.contains(markerA_)) {
        return true;
    }
    if (!markerB_.isEmpty() && trimmedLine.contains(markerB_)) {
        return true;
    }
    if (!runnerMarkerA_.isEmpty() && trimmedLine.contains(runnerMarkerA_)) {
        return true;
    }
    if (!runnerMarkerB_.isEmpty() && trimmedLine.contains(runnerMarkerB_)) {
        return true;
    }
    if (runnerState_ != RunnerState::Executing) {
        if (trimmedLine == "Q" || trimmedLine == "r" || trimmedLine == "x" || trimmedLine == "^C") {
            return true;
        }
        if (sentCommandLines_.contains(trimmedLine)) {
            return true;
        }
        auto matchesWithSingleBitGlitch = [&](const QByteArray &source) -> bool {
            if (source.isEmpty() || trimmedLine.size() < 12) {
                return false;
            }
            const qsizetype sampleLen = std::min<qsizetype>(16, trimmedLine.size());
            if (source.contains(trimmedLine.left(sampleLen))) {
                return true;
            }
            if (source.contains(trimmedLine.right(sampleLen))) {
                return true;
            }
            if (trimmedLine.size() >= sampleLen * 2 &&
                source.contains(trimmedLine.mid((trimmedLine.size() - sampleLen) / 2, sampleLen))) {
                return true;
            }
            return false;
        };
        if (matchesWithSingleBitGlitch(sentCommand_)) {
            return true;
        }
        if (!stage1Command_.isEmpty() &&
            (trimmedLine.contains(stage1Command_.left(std::min<qsizetype>(stage1Command_.size(), 12))) ||
             trimmedLine.contains("IFS= read -r _c") || trimmedLine.contains(":2:%s") ||
             matchesWithSingleBitGlitch(stage1Command_) ||
             (trimmedLine.size() >= 6 && stage1Command_.contains(trimmedLine)))) {
            return true;
        }
        if (!stage2Command_.isEmpty() &&
            (trimmedLine.contains(stage2Command_.left(std::min<qsizetype>(stage2Command_.size(), 16))) ||
             trimmedLine.contains("while IFS= read -r _l") || trimmedLine.contains(":CHK:%s") ||
             trimmedLine.contains(":SEND") || trimmedLine.contains(":BYE") ||
             matchesWithSingleBitGlitch(stage2Command_) ||
             (trimmedLine.size() >= 6 && stage2Command_.contains(trimmedLine)))) {
            return true;
        }
    }
    if (trimmedLine.size() >= 8 && sentCommand_.contains(trimmedLine)) {
        return true;
    }
    // Interactive shell prompts often precede the echoed command on the same line (e.g. "$  (printf...").
    const qsizetype sentPrefixLen = std::min<qsizetype>(sentCommand_.size(), 16);
    if (sentPrefixLen >= 6 && trimmedLine.contains(sentCommand_.left(sentPrefixLen))) {
        return true;
    }
    if (step_ == Step::ProbeLiveness) {
        if (!markerA_.isEmpty() && trimmedLine.contains(markerA_.toLower())) {
            return true;
        }
        if (iuclcRecoveryAttempted_ && trimmedLine.contains("stty -iuclc")) {
            return true;
        }
    }
    return false;
}

void SerialFileAccess::handleLine(const QByteArray &rawLine, QByteArray *passthrough) {
    QByteArray line = rawLine;
    if (line.endsWith('\n')) {
        line.chop(1);
    }
    while (line.endsWith('\r')) {
        line.chop(1);
    }

    if (!prevRunnerMarker_.isEmpty()) {
        const QByteArray prevPrefix = prevRunnerMarker_ + ':';
        if (line.contains(prevPrefix)) {
            return;
        }
    }

    if (!runnerMarker_.isEmpty()) {
        const QByteArray runnerPrefix = runnerMarker_ + ':';
        const qsizetype runnerPos = line.indexOf(runnerPrefix);
        if (runnerPos >= 0) {
            if (runnerPos > 0) {
                const QByteArray prefix = line.left(runnerPos);
                if (!isCommandEchoLine(prefix)) {
                    passthrough->append(prefix);
                }
            }
            handleRunnerMessage(line.mid(runnerPos + runnerPrefix.size()));
            return;
        }
    }

    if (!marker_.isEmpty()) {
        const QByteArray markerPrefix = marker_ + ':';
        const qsizetype markerPos = line.indexOf(markerPrefix);
        if (markerPos >= 0) {
            if (markerPos > 0) {
                const QByteArray prefix = line.left(markerPos);
                if (!isCommandEchoLine(prefix)) {
                    passthrough->append(prefix);
                }
            }
            handleProtocolMessage(line.mid(markerPos + markerPrefix.size()));
            return;
        }
        if (step_ == Step::ProbeLiveness) {
            const QByteArray lowerOk = marker_.toLower() + QByteArrayLiteral(":ok");
            if (line.contains(lowerOk)) {
                if (!iuclcRecoveryAttempted_ && transport_.writeRaw) {
                    iuclcRecoveryAttempted_ = true;
                    resetWatchdog(computeTimeoutMs(256, minProbeTimeoutMs, 20000));
                    transport_.writeRaw(QByteArrayLiteral(" stty -iuclc 2>/dev/null; busybox stty -iuclc 2>/dev/null\n"));
                    QTimer::singleShot(iuclcRecoveryDelayMs, this, [this]() {
                        if (hasActive_ && step_ == Step::ProbeLiveness && transport_.writeRaw) {
                            transport_.writeRaw(sentCommand_ + '\n');
                        }
                    });
                } else {
                    abortAllRequests(RemoteFileError::Other,
                                     tr("Serial terminal maps uppercase input to lowercase (iuclc) and could not disable it."));
                }
                return;
            }
        }
    }

    if (!sawStart_) {
        if (!isCommandEchoLine(line)) {
            passthrough->append(rawLine);
        }
        return;
    }

    if (sawStart_ && ((!markerA_.isEmpty() && line.contains(markerA_)) ||
                      (!markerB_.isEmpty() && line.contains(markerB_)))) {
        payloadCorrupt_ = true;
        return;
    }

    if (payloadMode_ == PayloadMode::Base64) {
        if (line.isEmpty()) {
            return;
        }
        if (isBase64Line(line)) {
            appendBase64Line(line);
            return;
        }
        if (isLikelyCorruptedBase64Line(line)) {
            payloadCorrupt_ = true;
            return;
        }
        passthrough->append(rawLine);
        return;
    }

    if (payloadMode_ == PayloadMode::Od) {
        if (line.isEmpty()) {
            return;
        }
        if (appendOdLine(line)) {
            return;
        }
        if (isLikelyCorruptedHexLine(line)) {
            payloadCorrupt_ = true;
            return;
        }
        passthrough->append(rawLine);
        return;
    }

    // Guard against a bit-flip in DATA:b64 / DATA:od header causing encoded payload to dump into the terminal.
    if (payloadMode_ == PayloadMode::None &&
        (step_ == Step::ListDirectory || step_ == Step::ReadBase64 || step_ == Step::ReadOd)) {
        if (line.isEmpty()) {
            return;
        }
        if (isBase64Line(line) || isLikelyCorruptedBase64Line(line) || isLikelyCorruptedHexLine(line)) {
            payloadCorrupt_ = true;
            return;
        }
    }

    passthrough->append(rawLine);
}

bool SerialFileAccess::appendBase64Line(const QByteArray &line) {
    base64Remainder_.append(line);
    const qsizetype completeLen = (base64Remainder_.size() / 4) * 4;
    if (completeLen > 0) {
        const QByteArray encodedChunk = base64Remainder_.left(completeLen);
        base64Remainder_.remove(0, completeLen);
        const auto decoded = QByteArray::fromBase64Encoding(encodedChunk, QByteArray::AbortOnBase64DecodingErrors);
        if (decoded.decodingStatus != QByteArray::Base64DecodingStatus::Ok) {
            payloadCorrupt_ = true;
            return true;
        }
        if (static_cast<qint64>(payloadBuffer_.size()) + decoded.decoded.size() > maxPayloadBytes_) {
            payloadOverflow_ = true;
        } else {
            payloadBuffer_.append(decoded.decoded);
        }
        resetWatchdog(currentWatchdogMs_);
        if (step_ == Step::ReadBase64) {
            const qint64 total = expectedRawBytes_ > 0 ? expectedRawBytes_ : remoteFileSize_;
            emit requestProgress(active_.id, readVerifyMode_ ? tr("Verifying…") : tr("Loading…"),
                                 payloadBuffer_.size(), total);
        }
    }
    return true;
}

bool SerialFileAccess::appendOdLine(const QByteArray &line) {
    QByteArray decoded;
    if (!decodeHexBytes(line, &decoded)) {
        return false;
    }
    if (static_cast<qint64>(payloadBuffer_.size()) + decoded.size() > maxPayloadBytes_) {
        payloadOverflow_ = true;
    } else {
        payloadBuffer_.append(decoded);
    }
    resetWatchdog(currentWatchdogMs_);
    if (step_ == Step::ReadOd) {
        const qint64 total = expectedRawBytes_ > 0 ? expectedRawBytes_ : remoteFileSize_;
        emit requestProgress(active_.id, readVerifyMode_ ? tr("Verifying…") : tr("Loading…"),
                             payloadBuffer_.size(), total);
    }
    return true;
}

void SerialFileAccess::consumeRawBytes(QByteArray *passthrough) {
    Q_UNUSED(passthrough);
    if (payloadMode_ == PayloadMode::RawFixed) {
        const qint64 remaining = expectedRawBytes_ - static_cast<qint64>(payloadBuffer_.size());
        if (remaining > 0) {
            const qsizetype take = static_cast<qsizetype>(
                    std::min<qint64>(remaining, static_cast<qint64>(lineBuffer_.size())));
            payloadBuffer_.append(lineBuffer_.constData(), take);
            lineBuffer_.remove(0, take);
            resetWatchdog(currentWatchdogMs_);
            if (step_ == Step::ReadCat) {
                emit requestProgress(active_.id, readVerifyMode_ ? tr("Verifying…") : tr("Loading…"),
                                     payloadBuffer_.size(), expectedRawBytes_);
            }
            if (payloadBuffer_.contains(marker_ + ":END:")) {
                payloadCorrupt_ = true;
                payloadMode_ = PayloadMode::None;
                handleStepFinished(1);
                return;
            }
        }
        if (static_cast<qint64>(payloadBuffer_.size()) >= expectedRawBytes_) {
            payloadMode_ = PayloadMode::None;
        }
        return;
    }

    if (payloadMode_ == PayloadMode::RawDelimited) {
        const qsizetype endPos = lineBuffer_.indexOf(rawEndDelimiter_);
        if (endPos >= 0) {
            if (static_cast<qint64>(payloadBuffer_.size()) + endPos > maxPayloadBytes_) {
                payloadOverflow_ = true;
            } else {
                payloadBuffer_.append(lineBuffer_.constData(), endPos);
            }
            lineBuffer_.remove(0, endPos + rawEndDelimiter_.size());
            payloadMode_ = PayloadMode::None;
            resetWatchdog(currentWatchdogMs_);
            return;
        }
        const qsizetype keep = rawEndDelimiter_.size();
        if (lineBuffer_.size() > keep) {
            const qsizetype safeLen = lineBuffer_.size() - keep;
            if (static_cast<qint64>(payloadBuffer_.size()) + safeLen > maxPayloadBytes_) {
                payloadOverflow_ = true;
            } else {
                payloadBuffer_.append(lineBuffer_.constData(), safeLen);
            }
            lineBuffer_.remove(0, safeLen);
            resetWatchdog(currentWatchdogMs_);
        }
    }
}

void SerialFileAccess::handleRunnerMessage(const QByteArray &message) {
    resetWatchdog(currentWatchdogMs_);

    if (message == "1" && runnerState_ == RunnerState::WaitStage1) {
        sendStage2();
        return;
    }
    if (message.startsWith("2:") && runnerState_ == RunnerState::WaitStage2Check) {
        const QByteArrayView received = QByteArrayView(message).sliced(2);
        if (received == stage2Command_) {
            runnerState_ = RunnerState::WaitSend;
            resetWatchdog(computeTimeoutMs(256, minProbeTimeoutMs, 10000));
            if (transport_.writeRaw) {
                transport_.writeRaw(runnerMarker_ + '\n');
            }
        } else {
            if (transport_.writeRaw) {
                transport_.writeRaw("x\n");
            }
            restartRunnerOrAbort(tr("Serial runner failed its integrity check."), false);
        }
        return;
    }
    if (message == "SEND") {
        if (runnerState_ == RunnerState::Closing) {
            if (transport_.writeRaw) {
                transport_.writeRaw("Q\n\n");
            }
            resetWatchdog(closeRunnerTimeoutMs);
            return;
        }
        if (runnerState_ == RunnerState::Executing && !sawStart_) {
            // The runner marker ACK was corrupted on the wire, so stage2 skipped eval and looped back to SEND.
            if (commandAttempts_ < 5) {
                sendCommandToRunner();
            } else {
                if (transport_.writeRaw) {
                    transport_.writeRaw("Q\n\n");
                }
                restartRunnerOrAbort(tr("Serial command failed its integrity check."), false);
            }
            return;
        }
        if (runnerState_ == RunnerState::Executing && sawStart_) {
            // The remote command already finished and looped back to SEND, meaning its END marker was corrupted on RX.
            runnerState_ = RunnerState::Ready;
            if (step_ == Step::WriteCommit || writeCommitInFlight_) {
                const quint64 commitId = active_.id;
                clearActiveState();
                emit fileTransferred(commitId, {}, RemoteFileError::UnconfirmedSave,
                                     tr("Save result unconfirmed; please reopen the file to verify."), true);
                abortAllRequests(RemoteFileError::Other, tr("Serial command end marker was lost."));
                return;
            }
            payloadCorrupt_ = true;
            handleStepFinished(1);
            return;
        }
        if (runnerPendingCommand_) {
            sendCommandToRunner();
            return;
        }
        if (pendingFinishKind_ != PendingFinishKind::None) {
            runnerState_ = RunnerState::Closing;
            if (transport_.writeRaw) {
                transport_.writeRaw("Q\n\n");
            }
            resetWatchdog(closeRunnerTimeoutMs);
            return;
        }
        runnerState_ = RunnerState::Ready;
        return;
    }
    if (message.startsWith("CHK:") && runnerState_ == RunnerState::WaitCheck) {
        const QByteArrayView received = QByteArrayView(message).sliced(4);
        if (received == sentCommand_) {
            runnerState_ = RunnerState::Executing;
            resetWatchdog(pendingCommandTimeoutMs_);
            if (transport_.writeRaw) {
                transport_.writeRaw(runnerMarker_ + '\n');
            }
        } else if (received.isEmpty() && !sentCommand_.isEmpty()) {
            if (transport_.writeRaw) {
                transport_.writeRaw("x\n");
            }
            restartRunnerOrAbort(tr("Serial command failed its integrity check."), false);
        } else if (commandAttempts_ < 5) {
            runnerState_ = RunnerState::WaitSend;
            runnerPendingCommand_ = true;
            if (transport_.writeRaw) {
                transport_.writeRaw("r\n");
            }
        } else {
            if (transport_.writeRaw) {
                transport_.writeRaw("x\n");
            }
            runnerState_ = RunnerState::Inactive;
            abortAllRequests(RemoteFileError::Other, tr("Serial command failed its integrity check."));
        }
        return;
    }
    if (message == "BYE") {
        const RunnerState prevState = runnerState_;
        runnerState_ = RunnerState::Inactive;
        lastRunnerBye_.start();
        if (pendingFinishKind_ != PendingFinishKind::None) {
            completeDeferredFinish();
            return;
        }
        if (hasActive_ && prevState != RunnerState::Closing) {
            if (step_ == Step::WriteCommit || writeCommitInFlight_) {
                const quint64 commitId = active_.id;
                clearActiveState();
                emit fileTransferred(commitId, {}, RemoteFileError::UnconfirmedSave,
                                     tr("Save result unconfirmed; please reopen the file to verify."), true);
                abortAllRequests(RemoteFileError::Other, tr("Serial runner exited unexpectedly."));
                return;
            }
            const bool idempotentStep = step_ == Step::ProbeCapabilities || step_ == Step::TestTransparency ||
                                        step_ == Step::ListDirectory || step_ == Step::QueryWorkingDirectory ||
                                        step_ == Step::InspectPath || step_ == Step::ReadStat ||
                                        step_ == Step::ReadBase64 || step_ == Step::ReadOd || step_ == Step::ReadCat;
            if (!sawStart_ || idempotentStep) {
                restartRunnerOrAbort(tr("Serial runner exited unexpectedly."), false);
                return;
            }
            abortAllRequests(RemoteFileError::Other, tr("Serial runner exited unexpectedly."));
        }
        return;
    }
}

void SerialFileAccess::handleProtocolMessage(const QByteArray &message) {
    resetWatchdog(currentWatchdogMs_);

    if (step_ == Step::ProbeLiveness) {
        if (message == "OK") {
            beginProbeCapabilities();
        }
        return;
    }

    if (message == "START") {
        sawStart_ = true;
        return;
    }

    // Any valid protocol frame for the active marker proves the command started even if START was corrupted on RX.
    sawStart_ = true;

    if (message.startsWith("END:")) {
        // END and SEND can arrive together, before the next queued request starts.
        // Once END is received the previous command must never be retried.
        if (runnerState_ == RunnerState::Executing) {
            runnerState_ = RunnerState::WaitSend;
        }
        bool ok = false;
        const int exitCode = message.mid(4).toInt(&ok);
        handleStepFinished(ok ? exitCode : 1);
        return;
    }

    if (step_ == Step::ProbeCapabilities && message.startsWith("CAP:")) {
        const QByteArray pair = message.mid(4);
        const qsizetype eq = pair.indexOf('=');
        if (eq > 0) {
            const QByteArray key = pair.left(eq);
            const QByteArray val = pair.mid(eq + 1);
            if (key == "sz") {
                caps_.szCmd = val;
            } else if (key == "rz") {
                caps_.rzCmd = val;
            } else if (key == "b64e") {
                caps_.base64EncCmd = val;
            } else if (key == "b64d") {
                caps_.base64DecCmd = val;
            } else if (key == "od") {
                caps_.odCmd = expandHexEncoderCommand(val);
            } else if (key == "cat") {
                caps_.catCmd = val;
            } else if (key == "pf") {
                caps_.printfCmd = val;
            } else if (key == "gzc") {
                caps_.gzipCmd = val;
            } else if (key == "gzd") {
                caps_.gunzipCmd = val;
            } else if (key == "sha") {
                caps_.sha256Cmd = val;
            } else if (key == "stat") {
                caps_.statCmd = val;
            } else if (key == "rl") {
                caps_.readlinkCmd = val;
            } else if (key == "wc") {
                caps_.wcCmd = val;
            } else if (key == "mv") {
                caps_.mvCmd = val;
            } else if (key == "rm") {
                caps_.rmCmd = val;
            } else if (key == "chmod") {
                caps_.chmodCmd = val;
            } else if (key == "mkdir") {
                caps_.mkdirCmd = val;
            } else if (key == "ls") {
                caps_.lsCmd = val;
            } else if (key == "stty") {
                caps_.sttyCmd = val;
            }
        }
        return;
    }

    if (message.startsWith("RAW:")) {
        bool ok = false;
        const qint64 len = message.mid(4).toLongLong(&ok);
        if (!ok || len < 0 || len > maxPayloadBytes_) {
            payloadOverflow_ = true;
            return;
        }
        expectedRawBytes_ = len;
        payloadBuffer_.clear();
        payloadMode_ = len > 0 ? PayloadMode::RawFixed : PayloadMode::None;
        return;
    }

    if (message == "RAWDELIM") {
        payloadBuffer_.clear();
        rawEndDelimiter_ = '\n' + marker_ + ":RAWEND\n";
        payloadMode_ = PayloadMode::RawDelimited;
        return;
    }

    if (message == "DATA:b64") {
        payloadBuffer_.clear();
        base64Remainder_.clear();
        payloadMode_ = PayloadMode::Base64;
        return;
    }

    if (message == "DATA:od") {
        payloadBuffer_.clear();
        payloadMode_ = PayloadMode::Od;
        return;
    }

    if (message.startsWith("MODE:") || message.startsWith("ZMODE:")) {
        const QByteArray rest = message.mid(message.indexOf(':') + 1);
        const QList<QByteArray> parts = rest.split(':');
        if (parts.size() >= 2) {
            readUsesGzip_ = (parts.at(0) == "gzip");
            bool ok = false;
            const qint64 sz = parts.at(1).toLongLong(&ok);
            if (ok && sz >= 0) {
                expectedRawBytes_ = sz;
            }
        }
        return;
    }

    if (message.startsWith("REALB64:")) {
        resolvedPath_ = QByteArray::fromBase64(message.mid(8));
        return;
    }
    if (message.startsWith("REALHEX:")) {
        QByteArray decoded;
        if (decodeHexBytes(message.mid(8), &decoded)) {
            resolvedPath_ = decoded;
        }
        return;
    }
    if (message.startsWith("REALRAW:")) {
        resolvedPath_ = message.mid(8);
        return;
    }

    if (step_ == Step::ListDirectory && message.startsWith("ERR:")) {
        const QByteArray code = message.mid(4);
        if (code == "EACCES") {
            pendingCleanupErrorMessage_ = tr("Permission denied");
        } else if (code == "ENOENT") {
            pendingCleanupErrorMessage_ = tr("Directory does not exist.");
        } else if (code == "ENOTDIR") {
            pendingCleanupErrorMessage_ = tr("Not a directory.");
        } else {
            pendingCleanupErrorMessage_ = tr("Cannot read directory.");
        }
        return;
    }

    if (step_ == Step::InspectPath) {
        if (message == "ERR:ENOENT") {
            simpleManageResult_ = message;
            return;
        }
        if (message.startsWith("INFO:")) {
            const QList<QByteArray> parts = message.mid(5).split(':');
            if (!parts.isEmpty()) {
                inspectInfo_.hasType = true;
                const QByteArray &typeToken = parts.at(0);
                if (typeToken == "dir") {
                    inspectInfo_.type = RemoteFileType::Directory;
                } else if (typeToken == "file") {
                    inspectInfo_.type = RemoteFileType::File;
                } else if (typeToken == "link") {
                    inspectInfo_.type = RemoteFileType::Symlink;
                } else {
                    inspectInfo_.type = RemoteFileType::Other;
                }
            }
            if (parts.size() >= 6) {
                bool modeOk = false;
                const quint32 mode = parts.at(1).toUInt(&modeOk, 8);
                if (modeOk) {
                    inspectInfo_.hasPermissions = true;
                    inspectInfo_.permissions = mode & 07777U;
                }
                bool sizeOk = false;
                const quint64 size = parts.at(2).toULongLong(&sizeOk);
                if (sizeOk) {
                    inspectInfo_.hasSize = true;
                    inspectInfo_.size = size;
                }
                if (!parts.at(3).isEmpty() && !parts.at(4).isEmpty()) {
                    inspectInfo_.hasOwnerGroup = true;
                    inspectInfo_.owner = QString::fromLatin1(parts.at(3));
                    inspectInfo_.group = QString::fromLatin1(parts.at(4));
                }
                bool mtimeOk = false;
                const qint64 mtime = parts.at(5).toLongLong(&mtimeOk);
                if (mtimeOk) {
                    inspectInfo_.hasModifiedTime = true;
                    inspectInfo_.modifiedTimeSecs = mtime;
                }
            }
            return;
        }
        if (message.startsWith("INFOMODE:")) {
            const QByteArray modeText = message.mid(9).trimmed();
            bool ok = false;
            const quint32 mode = modeText.toUInt(&ok, 8);
            if (ok && isValidOctalMode(modeText)) {
                inspectInfo_.hasPermissions = true;
                inspectInfo_.permissions = mode & 07777U;
            }
            return;
        }
        if (message.startsWith("INFOSIZE:")) {
            bool ok = false;
            const quint64 size = message.mid(9).trimmed().toULongLong(&ok);
            if (ok) {
                inspectInfo_.hasSize = true;
                inspectInfo_.size = size;
            }
            return;
        }
        return;
    }

    if (step_ == Step::ManageSimple) {
        if (message == "OK" || message.startsWith("ERR:")) {
            simpleManageResult_ = message;
        }
        return;
    }

    if (step_ == Step::ReadStat && message.startsWith("STAT:")) {
        const QByteArray rest = message.mid(5);
        resolvedPath_ = active_.path;
        if (rest == "TYPE=missing") {
            pendingCleanupErrorCode_ = RemoteFileError::Other;
            pendingCleanupErrorMessage_ = tr("File does not exist.");
        } else if (rest.startsWith("TYPE=file:")) {
            const QList<QByteArray> parts = rest.split(':');
            bool readable = false;
            bool writable = false;
            qint64 size = -1;
            for (const QByteArray &part: parts) {
                if (part.startsWith("R=")) {
                    readable = (part.mid(2) == "1");
                } else if (part.startsWith("W=")) {
                    writable = (part.mid(2) == "1");
                } else if (part.startsWith("SIZE=")) {
                    bool ok = false;
                    const qint64 parsed = part.mid(5).toLongLong(&ok);
                    if (ok && parsed >= 0) {
                        size = parsed;
                    }
                }
            }
            resolvedWritable_ = writable;
            remoteFileSize_ = size;
            if (!readable) {
                pendingCleanupErrorCode_ = RemoteFileError::PermissionDenied;
                pendingCleanupErrorMessage_ = tr("Permission denied.");
            } else if (size < 0) {
                pendingCleanupErrorCode_ = RemoteFileError::Other;
                pendingCleanupErrorMessage_ = tr("Cannot determine file size.");
            } else if (size > active_.maxBytes) {
                pendingCleanupErrorCode_ = RemoteFileError::FileTooLarge;
            }
        } else {
            pendingCleanupErrorCode_ = RemoteFileError::NotRegularFile;
        }
        return;
    }

    if ((step_ == Step::WritePrepare || step_ == Step::WriteZmodem ||
         step_ == Step::WriteStreamWaitReady || step_ == Step::WriteStream) &&
        message.startsWith("PREP:")) {
        const QByteArray rest = message.mid(5);
        resolvedPath_ = active_.path;
        if (rest.startsWith("ERR:")) {
            const QByteArray code = rest.mid(4);
            if (code == "EEXIST") {
                pendingCleanupErrorCode_ = RemoteFileError::Other;
                pendingCleanupErrorMessage_ = QCoreApplication::translate("SftpFileJob", "Already exists: %1")
                                                      .arg(QString::fromUtf8(active_.path));
            } else if (code == "ENOENT") {
                pendingCleanupErrorCode_ = RemoteFileError::Other;
                pendingCleanupErrorMessage_ = active_.createNew
                                                      ? tr("Target directory does not exist.")
                                                      : tr("Target file no longer exists.");
            } else if (code == "NOTREG") {
                pendingCleanupErrorCode_ = RemoteFileError::NotRegularFile;
            } else if (code == "EACCES") {
                pendingCleanupErrorCode_ = RemoteFileError::PermissionDenied;
                pendingCleanupErrorMessage_ = active_.createNew
                                                      ? tr("Target directory is not writable.")
                                                      : tr("Target file is not writable.");
            } else if (code == "ETMP") {
                pendingCleanupErrorCode_ = RemoteFileError::PermissionDenied;
                pendingCleanupErrorMessage_ = tr("Cannot create temporary file in target directory.");
            } else {
                pendingCleanupErrorCode_ = RemoteFileError::Other;
                pendingCleanupErrorMessage_ = tr("Cannot prepare file for saving.");
            }
        } else if (rest.startsWith("OK:")) {
            const QList<QByteArray> parts = rest.mid(3).split(':');
            if (parts.size() >= 3) {
                remoteMode_ = parts.at(0);
                // Store suffixes temporarily; full paths are finalized in handleStepFinished once REAL* arrives.
                remoteStagePath_ = parts.at(1);
                remotePlainPath_ = parts.at(2);
            }
        }
        return;
    }

    if (step_ == Step::WriteStreamWaitReady && message == "READY") {
        step_ = Step::WriteStream;
        writeStreamElapsed_.start();
        pumpWriteStream();
        return;
    }

    if (step_ == Step::WriteStream) {
        if (message == "STREAM:OK") {
            writeChunkAcked_ = true;
        } else if (message.startsWith("STREAM:ERR:")) {
            writeChunkAcked_ = false;
        }
        return;
    }

    if (step_ == Step::WriteChunk) {
        if (message == "ACK:" + QByteArray::number(writeChunkIndex_)) {
            writeChunkAcked_ = true;
        } else if (message.startsWith("ERR:")) {
            writeChunkAcked_ = false;
        }
        return;
    }

    if (step_ == Step::WriteVerifyHash) {
        if (message.startsWith("VSIZE:")) {
            verifySizeText_ = message.mid(6).trimmed();
        } else if (message.startsWith("VSHA:")) {
            verifyShaText_ = message.mid(5).trimmed().toLower();
        }
        return;
    }

    if (step_ == Step::WriteCommit || step_ == Step::WriteZmodem) {
        if (message == "COMMIT:OK" || message == "STAGE:OK") {
            writeChunkAcked_ = true;
        } else if (message == "GUNZIP:ERR") {
            writeChunkAcked_ = false;
            pendingCleanupErrorCode_ = RemoteFileError::Other;
            pendingCleanupErrorMessage_ = tr("Device failed to decompress uploaded file.");
        } else if (message == "VERIFY:ERR") {
            writeChunkAcked_ = false;
            pendingCleanupErrorCode_ = RemoteFileError::Other;
            pendingCleanupErrorMessage_ =
                    tr("Uploaded file checksum mismatch; original file was not modified.");
        } else if (message == "COMMIT:ERR:EEXIST") {
            writeChunkAcked_ = false;
            pendingCleanupErrorCode_ = RemoteFileError::Other;
            pendingCleanupErrorMessage_ = QCoreApplication::translate("SftpFileJob", "Already exists: %1")
                                                  .arg(QString::fromUtf8(active_.path));
        } else if (message.startsWith("COMMIT:ERR:")) {
            writeChunkAcked_ = false;
            pendingCleanupErrorCode_ = RemoteFileError::Other;
            pendingCleanupErrorMessage_ = tr("Failed to replace target file on device.");
        }
        return;
    }
}

void SerialFileAccess::handleStepFinished(const int exitCode) {
    timeoutTimer_.stop();
    if (step_ == Step::ProbeCapabilities) {
        caps_.listingProbed = true;
        caps_.probed = active_.operation != Operation::List &&
                       active_.operation != Operation::QueryWorkingDirectory;
    }
    if (active_.cancelled && step_ != Step::ReadZmodem && step_ != Step::WriteZmodem) {
        finishActiveFile({}, RemoteFileError::None, {}, false);
        return;
    }

    switch (step_) {
        case Step::ProbeCapabilities:
            runAfterProbe();
            return;

        case Step::TestTransparency: {
            const bool exact = !payloadCorrupt_ && !payloadOverflow_ &&
                               payloadBuffer_ == rawTransparencyVector();
            rawChannelState_ = exact ? RawChannelState::Transparent : RawChannelState::NotTransparent;
            const Step next = stepAfterTransparency_;
            stepAfterTransparency_ = Step::Idle;
            if (next == Step::ListDirectory) {
                beginListDirectory();
            } else if (next == Step::ReadCat) {
                beginReadTransfer(ReadMethod::Cat);
            }
            return;
        }

        case Step::ListDirectory: {
            if (!pendingCleanupErrorMessage_.isEmpty()) {
                finishActiveList({}, pendingCleanupErrorMessage_);
                return;
            }
            if (!base64Remainder_.isEmpty()) {
                const auto decoded = QByteArray::fromBase64Encoding(
                        base64Remainder_, QByteArray::AbortOnBase64DecodingErrors);
                if (decoded.decodingStatus != QByteArray::Base64DecodingStatus::Ok) {
                    payloadCorrupt_ = true;
                } else {
                    payloadBuffer_.append(decoded.decoded);
                }
                base64Remainder_.clear();
            }
            QByteArray rawListing = payloadBuffer_;
            bool decompressFailed = false;
            if (listUsesGzip_ && !payloadOverflow_ && !payloadCorrupt_ && exitCode == 0) {
                bool exceeded = false;
                QByteArray decompressed;
                if (!GzipCodec::decompress(payloadBuffer_, maxDirectoryPayloadBytes, &decompressed, &exceeded)) {
                    if (exceeded) {
                        payloadOverflow_ = true;
                    } else {
                        decompressFailed = true;
                    }
                } else {
                    rawListing = std::move(decompressed);
                }
            }
            QList<RemoteFileEntry> entries;
            if (exitCode != 0 || payloadOverflow_ || payloadCorrupt_ || decompressFailed ||
                !parseNulDirectoryRecords(rawListing, entries)) {
                if (!payloadOverflow_ && stepRetries_ < 3) {
                    ++stepRetries_;
                    beginListDirectory();
                    return;
                }
                finishActiveList({}, tr("Failed to parse directory listing from device."));
                return;
            }
            finishActiveList(entries, {});
            return;
        }

        case Step::QueryWorkingDirectory: {
            if (exitCode == 0 && resolvedPath_.startsWith('/')) {
                finishActiveWorkingDirectory(resolvedPath_, {});
            } else {
                finishActiveWorkingDirectory(
                        {}, tr("Could not determine the working directory of this serial terminal."));
            }
            return;
        }

        case Step::InspectPath:
            if (exitCode != 0 || (!inspectInfo_.hasType && simpleManageResult_ != "ERR:ENOENT")) {
                finishActiveManage(tr("Failed to inspect path on device."));
            } else {
                finishActiveManage({});
            }
            return;

        case Step::ManageSimple: {
            if (simpleManageResult_ == "OK") {
                finishActiveManage({});
                return;
            }
            const QByteArray targetPath =
                    active_.operation == Operation::Rename ? active_.destination : active_.path;
            const QString targetText = QString::fromUtf8(targetPath);
            QString err;
            if (simpleManageResult_ == "ERR:EEXIST") {
                err = QCoreApplication::translate("SftpFileJob", "Already exists: %1").arg(targetText);
            } else if (simpleManageResult_ == "ERR:ENOENT") {
                err = tr("Path does not exist: %1").arg(QString::fromUtf8(active_.path));
            } else if (active_.operation == Operation::Mkdir) {
                err = QCoreApplication::translate("SftpFileJob", "Cannot create directory: %1").arg(targetText);
            } else if (active_.operation == Operation::CreateFile) {
                err = tr("Cannot create file: %1").arg(targetText);
            } else if (active_.operation == Operation::Rename) {
                err = tr("Cannot rename to %1").arg(targetText);
            } else if (active_.operation == Operation::Remove) {
                err = tr("Cannot delete %1").arg(targetText);
            } else {
                err = tr("Serial file operation failed.");
            }
            finishActiveManage(err);
            return;
        }

        case Step::ReadStat:
            if (pendingCleanupErrorCode_ != RemoteFileError::None) {
                finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, resolvedWritable_);
                return;
            }
            if (resolvedPath_.isEmpty()) {
                resolvedPath_ = active_.path;
            }
            beginReadTransfer(selectReadMethod(readZmodemFallbackAllowed_, true));
            return;

        case Step::ReadZmodem:
            zmodemShellDone_ = true;
            zmodemShellExitCode_ = exitCode;
            tryCompleteZmodemRead();
            return;

        case Step::ReadBase64:
        case Step::ReadOd:
        case Step::ReadCat: {
            if (step_ == Step::ReadBase64 && !base64Remainder_.isEmpty()) {
                const auto decoded = QByteArray::fromBase64Encoding(
                        base64Remainder_, QByteArray::AbortOnBase64DecodingErrors);
                if (decoded.decodingStatus != QByteArray::Base64DecodingStatus::Ok) {
                    payloadCorrupt_ = true;
                } else if (static_cast<qint64>(payloadBuffer_.size()) + decoded.decoded.size() > maxPayloadBytes_) {
                    payloadOverflow_ = true;
                } else {
                    payloadBuffer_.append(decoded.decoded);
                }
                base64Remainder_.clear();
            }
            if (payloadOverflow_) {
                if (readVerifyMode_) {
                    readVerifyMode_ = false;
                    beginWriteCleanup(RemoteFileError::Other,
                                      tr("Uploaded file verification failed; original file was not modified."));
                } else {
                    finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
                }
                return;
            }
            const bool sizeMismatch =
                    (step_ == Step::ReadCat && static_cast<qint64>(payloadBuffer_.size()) != expectedRawBytes_) ||
                    (!readUsesGzip_ && expectedRawBytes_ >= 0 &&
                     static_cast<qint64>(payloadBuffer_.size()) != expectedRawBytes_);
            if (payloadCorrupt_ || exitCode != 0 || sizeMismatch) {
                if (step_ != Step::ReadCat && stepRetries_ < 3) {
                    ++stepRetries_;
                    beginReadTransfer(currentReadMethod_);
                    return;
                }
                const QString msg = step_ == Step::ReadCat
                                            ? tr("Cannot read file losslessly: incomplete data or byte modification detected.")
                                            : tr("Failed to read file data from device.");
                if (readVerifyMode_) {
                    readVerifyMode_ = false;
                    beginWriteCleanup(RemoteFileError::Other,
                                      tr("Uploaded file verification failed; original file was not modified."));
                } else {
                    finishActiveFile({}, RemoteFileError::Other, msg, resolvedWritable_);
                }
                return;
            }

            QByteArray plain = payloadBuffer_;
            if (readUsesGzip_) {
                bool exceeded = false;
                QByteArray decompressed;
                if (!GzipCodec::decompress(payloadBuffer_, active_.maxBytes, &decompressed, &exceeded)) {
                    if (!exceeded && step_ != Step::ReadCat && stepRetries_ < 1) {
                        ++stepRetries_;
                        beginReadTransfer(currentReadMethod_);
                        return;
                    }
                    if (readVerifyMode_) {
                        readVerifyMode_ = false;
                        beginWriteCleanup(RemoteFileError::Other,
                                          tr("Uploaded file verification failed; original file was not modified."));
                    } else if (exceeded) {
                        finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
                    } else {
                        finishActiveFile({}, RemoteFileError::Other,
                                         tr("Failed to decompress file data from device."), resolvedWritable_);
                    }
                    return;
                }
                plain = std::move(decompressed);
            }
            if (plain.size() > active_.maxBytes) {
                finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
                return;
            }

            if (readVerifyMode_) {
                readVerifyMode_ = false;
                if (plain == active_.contents) {
                    beginWriteCommit();
                } else {
                    beginWriteCleanup(RemoteFileError::Other,
                                      tr("Uploaded file verification failed; original file was not modified."));
                }
                return;
            }

            const QString methodName = step_ == Step::ReadBase64
                                               ? QStringLiteral("base64")
                                               : (step_ == Step::ReadOd ? QStringLiteral("od") : QStringLiteral("cat"));
            lastReadMethod_ = methodName + (readUsesGzip_ ? QStringLiteral("+gzip") : QString());
            finishActiveFile(plain, RemoteFileError::None, {}, resolvedWritable_);
            return;
        }

        case Step::WritePrepare: {
            if (pendingCleanupErrorCode_ != RemoteFileError::None) {
                finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, true);
                return;
            }
            if (resolvedPath_.isEmpty()) {
                resolvedPath_ = active_.path;
            }
            if (remoteStagePath_.isEmpty()) {
                finishActiveFile({}, RemoteFileError::Other,
                                 tr("Failed to prepare temporary file on device."), true);
                return;
            }
            const qsizetype slash = resolvedPath_.lastIndexOf('/');
            const QByteArray dirPrefix = slash <= 0 ? QByteArrayLiteral("/") : resolvedPath_.left(slash + 1);
            const QByteArray firstSuffix = remoteStagePath_;
            const QByteArray secondSuffix = remotePlainPath_;
            if (currentWriteMethod_ == WriteMethod::Zmodem) {
                remoteTempDir_ = dirPrefix + firstSuffix;
                const QByteArray uploadedName = writeUsesGzip_ ? QByteArrayLiteral("/payload.gz")
                                                               : QByteArrayLiteral("/payload.bin");
                remoteStagePath_ = remoteTempDir_ + uploadedName;
                remotePlainPath_ = writeUsesGzip_ ? (dirPrefix + secondSuffix) : remoteStagePath_;
            } else {
                remoteTempDir_.clear();
                remoteStagePath_ = dirPrefix + firstSuffix;
                remotePlainPath_ = writeUsesGzip_ ? (dirPrefix + secondSuffix) : remoteStagePath_;
            }
            beginWriteTransfer(currentWriteMethod_);
            return;
        }

        case Step::WriteZmodem:
            zmodemShellDone_ = true;
            zmodemShellExitCode_ = exitCode;
            tryCompleteZmodemWrite();
            return;

        case Step::WriteStreamWaitReady:
            if (pendingCleanupErrorCode_ != RemoteFileError::None) {
                finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, true);
            } else {
                finishActiveFile({}, RemoteFileError::Other,
                                 tr("Failed to prepare temporary file on device."), true);
            }
            return;

        case Step::WriteStream: {
            writeStreamTimer_.stop();
            if (!writeChunkAcked_ || remoteStagePath_.isEmpty()) {
                finishActiveFile({}, RemoteFileError::Other,
                                 tr("Device failed to write uploaded file."), true);
                return;
            }
            if (resolvedPath_.isEmpty()) {
                resolvedPath_ = active_.path;
            }
            const qsizetype slash = resolvedPath_.lastIndexOf('/');
            const QByteArray dirPrefix = slash <= 0 ? QByteArrayLiteral("/") : resolvedPath_.left(slash + 1);
            remotePlainPath_ = dirPrefix + remoteStagePath_;
            remoteStagePath_.clear();
            remoteTempDir_.clear();
            beginWriteVerifyReadback();
            return;
        }

        case Step::WriteChunk: {
            if (!writeChunkAcked_) {
                beginWriteCleanup(RemoteFileError::Other,
                                  tr("Device failed to write file chunk %1.").arg(writeChunkIndex_ + 1));
                return;
            }
            const qsizetype chunkRawSize = currentWriteMethod_ == WriteMethod::Base64
                                                   ? base64ChunkRawBytes
                                                   : printfChunkRawBytes;
            writeBytesSent_ = std::min(writeWirePayload_.size(), (writeChunkIndex_ + 1) * chunkRawSize);
            ++writeChunkIndex_;
            if (writeChunkIndex_ < writeChunkCount_) {
                sendNextWriteChunk();
            } else if (writeUsesGzip_) {
                beginWriteGunzip();
            } else {
                beginWriteVerify();
            }
            return;
        }

        case Step::WriteGunzip:
            if (exitCode != 0) {
                beginWriteCleanup(RemoteFileError::Other, tr("Device failed to decompress uploaded file."));
                return;
            }
            beginWriteVerify();
            return;

        case Step::WriteVerifyHash: {
            bool sizeOk = false;
            const qint64 verifiedSize = verifySizeText_.toLongLong(&sizeOk);
            if (!sizeOk || verifiedSize != active_.contents.size() || verifyShaText_ != writeExpectedSha256_) {
                beginWriteCleanup(RemoteFileError::Other,
                                  tr("Uploaded file checksum mismatch; original file was not modified."));
                return;
            }
            beginWriteCommit();
            return;
        }

        case Step::WriteCommit:
            if (writeChunkAcked_ && exitCode == 0) {
                finishActiveFile({}, RemoteFileError::None, {}, true);
            } else if (writeInlineCommit_) {
                const QString msg = pendingCleanupErrorMessage_.isEmpty()
                                            ? tr("Failed to replace target file on device.")
                                            : pendingCleanupErrorMessage_;
                finishActiveFile({}, RemoteFileError::Other, msg, true);
            } else {
                beginWriteCleanup(RemoteFileError::Other, tr("Failed to replace target file on device."));
            }
            return;

        case Step::WriteCleanup:
            finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, true);
            return;

        case Step::Idle:
        case Step::ProbeLiveness:
        case Step::WriteVerifyReadback:
            return;
    }
}

void SerialFileAccess::handleZmodemReadFinished(const bool ok, const QStringList &files, const QString &error) {
    if (!hasActive_ || step_ != Step::ReadZmodem) {
        return;
    }
    zmodemStarted_ = true;
    zmodemCompleted_ = true;
    zmodemOk_ = ok;
    zmodemFiles_ = files;
    zmodemError_ = error;
    resetWatchdog(computeTimeoutMs(256, minCommandTimeoutMs, 15000));
    tryCompleteZmodemRead();
}

void SerialFileAccess::tryCompleteZmodemRead() {
    if (!hasActive_ || step_ != Step::ReadZmodem) {
        return;
    }
    if (!zmodemStarted_ && zmodemShellDone_) {
        // sz failed before any ZMODEM transfer started -> fall back to next transport.
        if (transport_.cancelZmodem) {
            transport_.cancelZmodem();
        }
        zmodemTempDir_.reset();
        readZmodemFallbackAllowed_ = false;
        beginReadTransfer(selectReadMethod(false, true));
        return;
    }
    if (!zmodemCompleted_ || !zmodemShellDone_) {
        return;
    }

    auto tempDir = std::move(zmodemTempDir_);
    if (!zmodemOk_ || zmodemShellExitCode_ != 0 || zmodemFiles_.size() != 1) {
        const QString msg = !zmodemError_.isEmpty()
                                    ? zmodemError_
                                    : tr("ZMODEM file download failed.");
        const RemoteFileError code = msg.contains(QStringLiteral("limit"), Qt::CaseInsensitive)
                                             ? RemoteFileError::FileTooLarge
                                             : RemoteFileError::Other;
        if (readVerifyMode_) {
            readVerifyMode_ = false;
            beginWriteCleanup(RemoteFileError::Other,
                              tr("Uploaded file verification failed; original file was not modified."));
        } else {
            finishActiveFile({}, code, msg, resolvedWritable_);
        }
        return;
    }

    QFile received(zmodemFiles_.first());
    if (!received.open(QIODevice::ReadOnly)) {
        if (readVerifyMode_) {
            readVerifyMode_ = false;
            beginWriteCleanup(RemoteFileError::Other, tr("Cannot read downloaded verification file."));
        } else {
            finishActiveFile({}, RemoteFileError::Other, tr("Cannot open downloaded file."), resolvedWritable_);
        }
        return;
    }
    if (received.size() > active_.maxBytes) {
        if (readVerifyMode_) {
            readVerifyMode_ = false;
            beginWriteCleanup(RemoteFileError::Other,
                              tr("Uploaded file verification failed; original file was not modified."));
        } else {
            finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
        }
        return;
    }
    const QByteArray raw = received.readAll();
    received.close();
    tempDir.reset();

    QByteArray plain = raw;
    if (readUsesGzip_) {
        bool exceeded = false;
        QByteArray decompressed;
        if (!GzipCodec::decompress(raw, active_.maxBytes, &decompressed, &exceeded)) {
            if (readVerifyMode_) {
                readVerifyMode_ = false;
                beginWriteCleanup(RemoteFileError::Other,
                                  tr("Uploaded file verification failed; original file was not modified."));
            } else if (exceeded) {
                finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
            } else {
                finishActiveFile({}, RemoteFileError::Other,
                                 tr("Failed to decompress file data from device."), resolvedWritable_);
            }
            return;
        }
        plain = std::move(decompressed);
    }

    if (readVerifyMode_) {
        readVerifyMode_ = false;
        if (plain == active_.contents) {
            beginWriteCommit();
        } else {
            beginWriteCleanup(RemoteFileError::Other,
                              tr("Uploaded file verification failed; original file was not modified."));
        }
        return;
    }

    lastReadMethod_ = QStringLiteral("zmodem") + (readUsesGzip_ ? QStringLiteral("+gzip") : QString());
    finishActiveFile(plain, RemoteFileError::None, {}, resolvedWritable_);
}

void SerialFileAccess::handleZmodemWriteFinished(const bool ok, const QStringList &files, const QString &error) {
    if (!hasActive_ || step_ != Step::WriteZmodem) {
        return;
    }
    zmodemStarted_ = true;
    zmodemCompleted_ = true;
    zmodemOk_ = ok;
    zmodemFiles_ = files;
    zmodemError_ = error;
    if (ok && writeInlineCommit_) {
        writeCommitInFlight_ = true;
        emit requestProgress(active_.id, tr("Verifying saved data…"), -1, -1);
    }
    resetWatchdog(computeTimeoutMs(256, minCommandTimeoutMs, 15000));
    tryCompleteZmodemWrite();
}

void SerialFileAccess::tryCompleteZmodemWrite() {
    if (!hasActive_ || step_ != Step::WriteZmodem) {
        return;
    }
    if (pendingCleanupErrorCode_ != RemoteFileError::None && !zmodemStarted_ && zmodemShellDone_) {
        if (transport_.cancelZmodem) {
            transport_.cancelZmodem();
        }
        zmodemTempDir_.reset();
        finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, true);
        return;
    }
    if (!zmodemStarted_ && zmodemShellDone_) {
        // rz failed before starting ZMODEM -> device trap cleaned rz dir; fall back to Base64/printf.
        if (transport_.cancelZmodem) {
            transport_.cancelZmodem();
        }
        zmodemTempDir_.reset();
        writeZmodemFallbackAllowed_ = false;
        remoteTempDir_.clear();
        remoteStagePath_.clear();
        remotePlainPath_.clear();
        beginWritePrepare();
        return;
    }
    if (!zmodemCompleted_ || !zmodemShellDone_) {
        return;
    }

    zmodemTempDir_.reset();
    writeCommitInFlight_ = false;
    if (active_.cancelled) {
        finishActiveFile({}, RemoteFileError::None, {}, true);
        return;
    }
    if (writeInlineCommit_) {
        if (zmodemOk_ && writeChunkAcked_ && zmodemShellExitCode_ == 0) {
            finishActiveFile({}, RemoteFileError::None, {}, true);
            return;
        }
        const QString msg = !pendingCleanupErrorMessage_.isEmpty()
                                    ? pendingCleanupErrorMessage_
                                    : (!zmodemError_.isEmpty() ? zmodemError_
                                                               : tr("ZMODEM file upload failed."));
        finishActiveFile({}, RemoteFileError::Other, msg, true);
        return;
    }

    if (!zmodemOk_ || zmodemShellExitCode_ != 0 || !writeChunkAcked_ || remoteStagePath_.isEmpty()) {
        const QString msg = !pendingCleanupErrorMessage_.isEmpty()
                                    ? pendingCleanupErrorMessage_
                                    : (!zmodemError_.isEmpty() ? zmodemError_
                                                               : tr("ZMODEM file upload failed."));
        finishActiveFile({}, RemoteFileError::Other, msg, true);
        return;
    }

    if (resolvedPath_.isEmpty()) {
        resolvedPath_ = active_.path;
    }
    const qsizetype slash = resolvedPath_.lastIndexOf('/');
    const QByteArray dirPrefix = slash <= 0 ? QByteArrayLiteral("/") : resolvedPath_.left(slash + 1);
    remotePlainPath_ = dirPrefix + remoteStagePath_;
    remoteStagePath_.clear();
    remoteTempDir_.clear();
    beginWriteVerifyReadback();
}

void SerialFileAccess::onStepTimeout() {
    if (runnerState_ == RunnerState::Closing && pendingFinishKind_ != PendingFinishKind::None) {
        runnerState_ = RunnerState::Inactive;
        completeDeferredFinish();
        return;
    }
    if (!hasActive_) {
        runnerState_ = RunnerState::Inactive;
        return;
    }
    if (runnerState_ == RunnerState::WaitStage2Check || runnerState_ == RunnerState::WaitSend ||
        runnerState_ == RunnerState::WaitCheck) {
        restartRunnerOrAbort(tr("Serial file operation timed out."), true);
        return;
    }
    if (runnerState_ == RunnerState::WaitStage1) {
        if (caps_.listingProbed) {
            restartRunnerOrAbort(tr("Serial file operation timed out."), true);
        } else {
            abortAllRequests(RemoteFileError::Other,
                             tr("Device shell did not respond. Please log in and return to an idle shell prompt, then retry."));
        }
        return;
    }
    if (step_ == Step::ProbeLiveness) {
        abortAllRequests(RemoteFileError::Other,
                         tr("Device shell did not respond. Please log in and return to an idle shell prompt, then retry."));
        return;
    }
    if (step_ == Step::WriteCommit || writeCommitInFlight_) {
        const quint64 commitId = active_.id;
        clearActiveState();
        emit fileTransferred(commitId, {}, RemoteFileError::UnconfirmedSave,
                             tr("Save result unconfirmed; please reopen the file to verify."), true);
        abortAllRequests(RemoteFileError::Other, tr("Serial operation timed out."));
        return;
    }
    if (runnerState_ == RunnerState::Executing && !sawStart_) {
        restartRunnerOrAbort(tr("Serial file operation timed out."), true);
        return;
    }
    if (step_ == Step::WriteCleanup) {
        finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, true);
        return;
    }
    abortAllRequests(RemoteFileError::Other, tr("Serial file operation timed out."));
}

void SerialFileAccess::completeDeferredFinish() {
    const PendingFinishKind kind = pendingFinishKind_;
    if (kind == PendingFinishKind::Manage) {
        const QString error = std::move(pendingFinishErrorMessage_);
        completeManagement(error);
        return;
    }
    const quint64 id = pendingFinishId_;
    const QList<RemoteFileEntry> entries = std::move(pendingFinishEntries_);
    const QByteArray data = std::move(pendingFinishData_);
    const RemoteFileError errorCode = pendingFinishErrorCode_;
    const QString errorMessage = std::move(pendingFinishErrorMessage_);
    const bool writable = pendingFinishWritable_;
    const bool cancelled = pendingFinishCancelled_;

    pendingFinishKind_ = PendingFinishKind::None;
    pendingFinishId_ = 0;
    pendingFinishEntries_.clear();
    pendingFinishData_.clear();
    pendingFinishErrorCode_ = RemoteFileError::None;
    pendingFinishErrorMessage_.clear();
    pendingFinishWritable_ = false;
    pendingFinishCancelled_ = false;

    clearActiveState();
    if (kind == PendingFinishKind::List) {
        emit directoryListed(id, entries, errorMessage);
    } else if (kind == PendingFinishKind::WorkingDirectory) {
        emit workingDirectoryResolved(data, errorMessage);
    } else if (kind == PendingFinishKind::File && !cancelled) {
        emit fileTransferred(id, data, errorCode, errorMessage, writable);
    }
    QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
}

void SerialFileAccess::finishActiveList(const QList<RemoteFileEntry> &entries, const QString &error) {
    if (!hasActive_) {
        return;
    }
    if (runnerState_ == RunnerState::Inactive) {
        const quint64 id = active_.id;
        clearActiveState();
        emit directoryListed(id, entries, error);
        QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
        return;
    }
    if (!queue_.isEmpty()) {
        const quint64 id = active_.id;
        hasActive_ = false;
        active_ = Request{};
        step_ = Step::Idle;
        stepAfterTransparency_ = Step::Idle;
        resetStepParser();
        markerA_.clear();
        markerB_.clear();
        marker_.clear();
        emit directoryListed(id, entries, error);
        QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
        return;
    }
    pendingFinishKind_ = PendingFinishKind::List;
    pendingFinishId_ = active_.id;
    pendingFinishEntries_ = entries;
    pendingFinishErrorMessage_ = error;
    pendingFinishCancelled_ = false;
    step_ = Step::Idle;
    resetStepParser();
    markerA_.clear();
    markerB_.clear();
    marker_.clear();
    closeRunner();
}

void SerialFileAccess::finishActiveWorkingDirectory(const QByteArray &path, const QString &error) {
    if (!hasActive_) {
        return;
    }
    if (runnerState_ == RunnerState::Inactive) {
        clearActiveState();
        emit workingDirectoryResolved(path, error);
        QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
        return;
    }
    if (!queue_.isEmpty()) {
        hasActive_ = false;
        active_ = Request{};
        step_ = Step::Idle;
        stepAfterTransparency_ = Step::Idle;
        resetStepParser();
        markerA_.clear();
        markerB_.clear();
        marker_.clear();
        emit workingDirectoryResolved(path, error);
        QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
        return;
    }
    pendingFinishKind_ = PendingFinishKind::WorkingDirectory;
    pendingFinishData_ = path;
    pendingFinishErrorMessage_ = error;
    pendingFinishCancelled_ = false;
    step_ = Step::Idle;
    resetStepParser();
    markerA_.clear();
    markerB_.clear();
    marker_.clear();
    closeRunner();
}

void SerialFileAccess::finishActiveFile(const QByteArray &data,
                                        const RemoteFileError errorCode,
                                        const QString &errorMessage,
                                        const bool writable) {
    if (!hasActive_) {
        return;
    }
    if (runnerState_ == RunnerState::Inactive) {
        const quint64 id = active_.id;
        const bool cancelled = active_.cancelled;
        clearActiveState();
        if (!cancelled) {
            emit fileTransferred(id, data, errorCode, errorMessage, writable);
        }
        QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
        return;
    }
    if (!queue_.isEmpty()) {
        const quint64 id = active_.id;
        const bool cancelled = active_.cancelled;
        timeoutTimer_.stop();
        writeStreamTimer_.stop();
        zmodemTempDir_.reset();
        hasActive_ = false;
        active_ = Request{};
        step_ = Step::Idle;
        stepAfterTransparency_ = Step::Idle;
        resetStepParser();
        markerA_.clear();
        markerB_.clear();
        marker_.clear();
        readVerifyMode_ = false;
        writeInlineCommit_ = false;
        writeCommitInFlight_ = false;
        writeStreamFinishedSending_ = false;
        writeStreamPayloadOffset_ = 0;
        writeStreamWireSent_ = 0;
        zmodemStarted_ = false;
        zmodemCompleted_ = false;
        zmodemOk_ = false;
        zmodemFiles_.clear();
        zmodemError_.clear();
        zmodemShellDone_ = false;
        zmodemShellExitCode_ = -1;
        if (!cancelled) {
            emit fileTransferred(id, data, errorCode, errorMessage, writable);
        }
        QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
        return;
    }
    pendingFinishKind_ = PendingFinishKind::File;
    pendingFinishId_ = active_.id;
    pendingFinishData_ = data;
    pendingFinishErrorCode_ = errorCode;
    pendingFinishErrorMessage_ = errorMessage;
    pendingFinishWritable_ = writable;
    pendingFinishCancelled_ = active_.cancelled;
    step_ = Step::Idle;
    resetStepParser();
    markerA_.clear();
    markerB_.clear();
    marker_.clear();
    writeCommitInFlight_ = false;
    closeRunner();
}

void SerialFileAccess::finishActiveManage(const QString &error) {
    if (!hasActive_) {
        return;
    }
    step_ = Step::Idle;
    resetStepParser();
    markerA_.clear();
    markerB_.clear();
    marker_.clear();
    if (runnerState_ != RunnerState::Inactive && queue_.isEmpty()) {
        pendingFinishKind_ = PendingFinishKind::Manage;
        pendingFinishErrorMessage_ = error;
        closeRunner();
        return;
    }
    completeManagement(error);
}

void SerialFileAccess::completeManagement(const QString &error) {
    // Keep the result alive across clearActiveState() and callbacks that start the next request.
    const Request request = std::move(active_);
    const RemoteFileInfo info = std::move(inspectInfo_);
    if (runnerState_ == RunnerState::Inactive) {
        clearActiveState();
    } else {
        hasActive_ = false;
        active_ = Request{};
    }
    if (!request.hasContext || request.context) {
        if (request.inspectCallback) {
            request.inspectCallback(info.hasType, error, info);
        } else if (request.manageCallback) {
            request.manageCallback(error);
        }
    }
    QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
}

void SerialFileAccess::clearActiveState() {
    timeoutTimer_.stop();
    writeStreamTimer_.stop();
    stopTxPace();
    if (transport_.cancelZmodem && (step_ == Step::ReadZmodem || step_ == Step::WriteZmodem)) {
        transport_.cancelZmodem();
    }
    zmodemTempDir_.reset();
    hasActive_ = false;
    active_ = Request{};
    step_ = Step::Idle;
    stepAfterTransparency_ = Step::Idle;
    runnerState_ = RunnerState::Inactive;
    if (!runnerMarker_.isEmpty()) {
        prevRunnerMarker_ = runnerMarker_;
    }
    runnerMarkerA_.clear();
    runnerMarkerB_.clear();
    runnerMarker_.clear();
    stage1Command_.clear();
    stage2Command_.clear();
    sentCommandLines_.clear();
    runnerStartAttempts_ = 0;
    runnerPendingCommand_ = false;
    iuclcRecoveryAttempted_ = false;
    stepRetries_ = 0;
    listUsesGzip_ = false;
    pendingFinishKind_ = PendingFinishKind::None;
    pendingFinishId_ = 0;
    pendingFinishEntries_.clear();
    pendingFinishData_.clear();
    pendingFinishErrorCode_ = RemoteFileError::None;
    pendingFinishErrorMessage_.clear();
    pendingFinishWritable_ = false;
    pendingFinishCancelled_ = false;
    inspectInfo_ = RemoteFileInfo{};
    simpleManageResult_.clear();
    resetStepParser();
    lineBuffer_.clear();
    sentCommand_.clear();
    markerA_.clear();
    markerB_.clear();
    marker_.clear();
    readVerifyMode_ = false;
    writeInlineCommit_ = false;
    writeCommitInFlight_ = false;
    writeStreamFinishedSending_ = false;
    writeStreamPayloadOffset_ = 0;
    writeStreamWireSent_ = 0;
    zmodemStarted_ = false;
    zmodemCompleted_ = false;
    zmodemOk_ = false;
    zmodemFiles_.clear();
    zmodemError_.clear();
    zmodemShellDone_ = false;
    zmodemShellExitCode_ = -1;
}

void SerialFileAccess::abortAllRequests(const RemoteFileError errorCode, const QString &errorMessage) {
    if (transport_.writeRaw && isAvailable()) {
        if (runnerState_ == RunnerState::Ready) {
            transport_.writeRaw("Q\n\n");
        } else if (runnerState_ == RunnerState::WaitCheck) {
            transport_.writeRaw("\nx\n");
        } else if (runnerState_ != RunnerState::Inactive && runnerState_ != RunnerState::Closing) {
            transport_.writeRaw("\x03\n");
        }
    }
    QList<Request> aborted;
    if (hasActive_) {
        aborted.append(active_);
        clearActiveState();
    }
    while (!queue_.isEmpty()) {
        aborted.append(queue_.dequeue());
    }
    for (const Request &req: aborted) {
        if (req.cancelled) {
            continue;
        }
        if (req.operation == Operation::List) {
            emit directoryListed(req.id, {}, errorMessage);
        } else if (req.operation == Operation::QueryWorkingDirectory) {
            emit workingDirectoryResolved({}, errorMessage);
        } else if (req.operation == Operation::Inspect) {
            if ((!req.hasContext || !req.context.isNull()) && req.inspectCallback) {
                req.inspectCallback(false, errorMessage, {});
            }
        } else if (req.operation == Operation::Mkdir || req.operation == Operation::CreateFile ||
                   req.operation == Operation::Rename || req.operation == Operation::Remove) {
            if ((!req.hasContext || !req.context.isNull()) && req.manageCallback) {
                req.manageCallback(errorMessage);
            }
        } else {
            emit fileTransferred(req.id, {}, errorCode, errorMessage, false);
        }
    }
}

QByteArray SerialFileAccess::buildAssignPathSnippet(const QByteArray &varName,
                                                    const QByteArray &path,
                                                    const QByteArray &printfCmd) {
    bool simpleAscii = !path.isEmpty();
    for (const char ch: path) {
        const auto byte = static_cast<unsigned char>(ch);
        const bool safe = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
                          (byte >= '0' && byte <= '9') || byte == '/' || byte == '.' ||
                          byte == '_' || byte == '-';
        if (!safe) {
            simpleAscii = false;
            break;
        }
    }
    if (simpleAscii) {
        return varName + "='" + path + '\'';
    }
    // Use printf '%b' with a sentinel suffix so POSIX command substitution preserves trailing newlines.
    QByteArray escaped;
    escaped.reserve(path.size() * 4);
    for (const char ch: path) {
        const auto byte = static_cast<unsigned char>(ch);
        const bool safe = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
                          (byte >= '0' && byte <= '9') || byte == '/' || byte == '.' ||
                          byte == '_' || byte == '-';
        if (safe) {
            escaped.append(ch);
        } else {
            char buf[6];
            std::snprintf(buf, sizeof(buf), "\\0%03o", static_cast<unsigned int>(byte));
            escaped.append(buf, 5);
        }
    }
    const QByteArray pfCmd = commandOrDefault(printfCmd, "printf");
    return varName + "=$(" + pfCmd + " '%b' '" + escaped + "x'); " + varName + "=${" + varName + "%x}";
}

QByteArray SerialFileAccess::encodePrintfOctal(const QByteArray &data) {
    QByteArray out;
    out.reserve(data.size() * 5);
    for (const char ch: data) {
        const auto byte = static_cast<unsigned char>(ch);
        char buf[6];
        std::snprintf(buf, sizeof(buf), "\\0%03o", static_cast<unsigned int>(byte));
        out.append(buf, 5);
    }
    return out;
}

QByteArray SerialFileAccess::rawTransparencyVector() {
    // Covers LF, CRLF, CR, NUL, control bytes (XON/XOFF/CAN/ESC/DEL/TAB), gzip magic (1F 8B), and high bytes.
    static const QByteArray vector = QByteArray::fromHex(
            "410a420d0a430d44000103040708091113181a1b1f8b7f809bc3e4feff5a");
    return vector;
}

bool SerialFileAccess::parseNulDirectoryRecords(const QByteArray &raw, QList<RemoteFileEntry> &entries) {
    qsizetype pos = 0;
    while (pos < raw.size()) {
        const qsizetype nul = raw.indexOf('\0', pos);
        if (nul <= pos + 1) return false;
        const char type = raw.at(pos);
        const QByteArray name = raw.mid(pos + 1, nul - pos - 1);
        if ((type != 'D' && type != 'F') || name == "." || name == ".." || name.contains('/')) return false;
        entries.append({name, type == 'D'});
        pos = nul + 1;
    }
    return true;
}

bool SerialFileAccess::hasControlOrBackslash(const QByteArray &name) {
    for (const char ch: name) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20U || byte == 0x7fU || byte == '\\') {
            return true;
        }
    }
    return false;
}
