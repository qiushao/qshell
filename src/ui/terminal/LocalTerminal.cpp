#include "LocalTerminal.h"

#include "core/RemoteFileAccess.h"
#include "iptyprocess.h"
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QSaveFile>
#include <QtConcurrentRun>
#include <filesystem>

namespace {
constexpr qint64 editorLimit = 8 * 1024 * 1024;

struct TransferResult {
    RemoteFileError error = RemoteFileError::None;
    QString message;
    QByteArray contents;
    bool writable = false;
};

template<typename Result, typename Callback>
void onFinished(QObject *context, const QFuture<Result> &future, Callback callback) {
    auto *watcher = new QFutureWatcher<Result>(context);
    QObject::connect(watcher, &QFutureWatcherBase::finished, context, [watcher, callback] {
        watcher->deleteLater();
        callback(watcher->result());
    });
    watcher->setFuture(future);
}

class LocalFileAccess final : public RemoteFileAccess {
public:
    explicit LocalFileAccess(LocalTerminal *terminal) : RemoteFileAccess(terminal), terminal_(terminal) {}

    [[nodiscard]] bool isAvailable() const override { return terminal_->isConnect(); }
    [[nodiscard]] QByteArray initialRootPath() const override { return QDir::homePath().toUtf8(); }
    [[nodiscard]] qint64 maxEditorBytes() const override { return editorLimit; }
    [[nodiscard]] QObject *sessionIdentity() const override { return terminal_; }

    void listDirectory(quint64 requestId, const QByteArray &path) override {
        struct Listing {
            QList<RemoteFileEntry> entries;
            QString error;
        };
        auto future = QtConcurrent::run([path] {
            Listing result;
            std::error_code error;
            std::filesystem::directory_iterator it(QDir(QString::fromUtf8(path)).filesystemPath(), error), end;
            for (; !error && it != end; it.increment(error)) {
                const QFileInfo info(it->path());
                result.entries.append({info.fileName().toUtf8(), info.isDir()});
            }
            if (error) result.error = QString::fromLocal8Bit(error.message());
            return result;
        });
        onFinished(this, future, [this, requestId](const Listing &result) {
            emit directoryListed(requestId, result.entries, result.error);
        });
    }

    quint64 readFile(const QByteArray &path) override {
        return reportTransfer(QtConcurrent::run([path]() -> TransferResult {
            const QFileInfo info(QString::fromUtf8(path));
            if (!info.isFile()) return {RemoteFileError::NotRegularFile};
            if (info.size() > editorLimit) return {RemoteFileError::FileTooLarge};
            QFile file(info.filePath());
            if (!file.open(QIODevice::ReadOnly)) return {RemoteFileError::Other, file.errorString()};
            const auto contents = file.read(editorLimit + 1);
            if (file.error() != QFileDevice::NoError) return {RemoteFileError::Other, file.errorString()};
            if (contents.size() > editorLimit) return {RemoteFileError::FileTooLarge};
            return {RemoteFileError::None, {}, contents, info.isWritable()};
        }));
    }

    quint64 writeFile(const QByteArray &path, const QByteArray &contents) override {
        return reportTransfer(QtConcurrent::run([path, contents]() -> TransferResult {
            const QFileInfo info(QString::fromUtf8(path));
            if (!info.isFile()) return {RemoteFileError::NotRegularFile};
            if (contents.size() > editorLimit) return {RemoteFileError::FileTooLarge};
            QSaveFile file(info.filePath());
            if (!file.open(QIODevice::WriteOnly) || file.write(contents) != contents.size() || !file.commit())
                return {RemoteFileError::Other, file.errorString()};
            return {};
        }));
    }

private:
    quint64 reportTransfer(const QFuture<TransferResult> &future) {
        const auto id = ++nextRequest_;
        onFinished(this, future, [this, id](const TransferResult &result) {
            emit fileTransferred(id, result.contents, result.error, result.message, result.writable);
        });
        return id;
    }

    LocalTerminal *terminal_;
    quint64 nextRequest_ = 0;
};
}

LocalTerminal::LocalTerminal(const SessionData &session, QWidget *parent)
    : BaseTerminal(parent), fileAccess_(new LocalFileAccess(this)) {
    sessionData_ = session;
}

LocalTerminal::~LocalTerminal() = default;

void LocalTerminal::connect() {
    startLocalShell();
    emit fileAccess_->availabilityChanged();
}

void LocalTerminal::disconnect() {
    if (localShell_) {
        delete localShell_;
        localShell_ = nullptr;
    }
    connect_ = false;
    emit fileAccess_->availabilityChanged();
}

void LocalTerminal::writeToBackend(const QByteArray &data) {
    if (localShell_) {
        localShell_->write(data);
    }
}
