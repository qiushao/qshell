#include "AdbTerminal.h"
#include "core/AdbFileAccess.h"
#include "iptyprocess.h"
#include <QHostAddress>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>

AdbTerminal::AdbTerminal(const SessionData &session, QWidget *parent)
    : BaseTerminal(parent), fileAccess_(new AdbFileAccess(session.adbSerial, this)) {
    sessionData_ = session;
}

AdbTerminal::~AdbTerminal() {
    disconnect();
}

void AdbTerminal::connect() {
    const QString program = QStandardPaths::findExecutable(QStringLiteral("adb"));
    if (program.isEmpty()) {
        displayTerminalData(tr("Could not find adb in PATH.").toUtf8() + "\r\n");
        return;
    }
    const QString &serial = sessionData_.adbSerial;
    if (serial.isEmpty()) {
        displayTerminalData(tr("Select an ADB device.").toUtf8() + "\r\n");
        return;
    }
    const auto colon = serial.lastIndexOf(':');
    if (colon < 0 || !serial.mid(colon + 1).toUShort() || QHostAddress(serial.left(colon)).isNull()) {
        startShell(program);
        return;
    }

    connection_ = new QProcess(this);
    connection_->setProcessChannelMode(QProcess::MergedChannels);
    QObject::connect(connection_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            displayTerminalData(connection_->errorString().toUtf8() + "\r\n");
            emit onSessionError(this);
        }
    });
    QObject::connect(connection_, &QProcess::finished, this, [this, program](int code, QProcess::ExitStatus status) {
        const auto output = connection_->readAll().trimmed();
        connection_->deleteLater();
        connection_ = nullptr;
        if (status != QProcess::NormalExit || code != 0 || !output.contains("connected to ")) {
            displayTerminalData((output.isEmpty() ? tr("ADB connection failed.").toUtf8() : output) + "\r\n");
            emit onSessionError(this);
            return;
        }
        startShell(program);
    });
    QTimer::singleShot(10000, connection_, &QProcess::kill);
    connection_->start(program, {"connect", serial});
}

void AdbTerminal::startShell(const QString &program) {
    // exec keeps this PID, so directory queries never need to write into the interactive shell.
    startPtyProcess(program, {"-s", sessionData_.adbSerial, "shell", "-tt", "echo QSHELL_PID:$$; exec sh -i"});
    if (!connect_) {
        displayTerminalData(tr("Failed to start adb.").toUtf8() + "\r\n");
        emit onSessionError(this);
        return;
    }

    // Defer teardown until the PTY has delivered its final output. Ignore exits from a previous connection.
    QPointer<QIODevice> notifier = localShell_->notifier();
    const auto finished = [this, notifier]() {
        if (notifier) emit sessionDetached(this);
    };
#if defined(Q_OS_UNIX)
    QObject::connect(qobject_cast<QProcess *>(notifier.data()), &QProcess::finished, this, finished, Qt::QueuedConnection);
#else
    QObject::connect(notifier, &QIODevice::aboutToClose, this, finished, Qt::QueuedConnection);
#endif
    fileAccess_->setAvailable(true);
    emit sessionConnected(this);
}

void AdbTerminal::disconnect() {
    if (connection_) {
        QObject::disconnect(connection_, nullptr, this, nullptr);
        connection_->kill();
        connection_->deleteLater();
        connection_ = nullptr;
    }
    connect_ = false;
    fileAccess_->setAvailable(false);
    shellPid_ = 0;
    startupLine_.clear();
    delete localShell_;
    localShell_ = nullptr;
}

RemoteFileAccess *AdbTerminal::remoteFileAccess() {
    return fileAccess_;
}

void AdbTerminal::receiveBackendData(const QByteArray &data) {
    if (shellPid_ != 0) return BaseTerminal::receiveBackendData(data);
    startupLine_.append(data);
    const auto end = startupLine_.indexOf('\n');
    if (end < 0 && startupLine_.size() < 64) return;
    const auto prefix = QByteArrayLiteral("QSHELL_PID:");
    shellPid_ = end > 0 && startupLine_.startsWith(prefix)
                        ? startupLine_.first(end).mid(prefix.size()).trimmed().toLongLong() : 0;
    if (shellPid_ > 0) startupLine_.remove(0, end + 1);
    else shellPid_ = -1;
    BaseTerminal::receiveBackendData(startupLine_);
    startupLine_.clear();
}

bool AdbTerminal::canQueryWorkingDirectory() const {
    return isConnect() && shellPid_ > 0;
}

void AdbTerminal::requestWorkingDirectory() {
    fileAccess_->queryWorkingDirectory(shellPid_, [this](const QByteArray &path) { emit workingDirectoryResolved(path); });
}

void AdbTerminal::writeToBackend(const QByteArray &data) {
    if (localShell_) localShell_->write(data);
}
