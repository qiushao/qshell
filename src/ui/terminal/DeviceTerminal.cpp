#include "DeviceTerminal.h"
#include "core/DeviceFileAccess.h"
#include "iptyprocess.h"
#include <QHostAddress>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>

DeviceTerminal::DeviceTerminal(const SessionData &session, QWidget *parent)
    : BaseTerminal(parent), hdc_(session.protocolType == ProtocolType::HDC),
      target_(hdc_ ? session.hdcConnectKey : session.adbSerial),
      fileAccess_(new DeviceFileAccess(target_, hdc_, this)) {
    sessionData_ = session;
}

DeviceTerminal::~DeviceTerminal() {
    disconnect();
}

void DeviceTerminal::connect() {
    const QString program = QStandardPaths::findExecutable(hdc_ ? QStringLiteral("hdc") : QStringLiteral("adb"));
    if (program.isEmpty()) {
        displayTerminalData((hdc_ ? tr("Could not find hdc in PATH.") : tr("Could not find adb in PATH.")).toUtf8() + "\r\n");
        return;
    }
    if (target_.isEmpty()) {
        displayTerminalData((hdc_ ? tr("Select an HDC device.") : tr("Select an ADB device.")).toUtf8() + "\r\n");
        return;
    }
    const auto colon = target_.lastIndexOf(':');
    if (colon < 0 || !target_.mid(colon + 1).toUShort() || QHostAddress(target_.left(colon)).isNull()) {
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
        const bool connected = hdc_ ? output.contains("Connect OK") || output.contains("Target is connected")
                                    : output.contains("connected to ");
        if (status != QProcess::NormalExit || code != 0 || !connected) {
            const auto error = hdc_ ? tr("HDC connection failed.") : tr("ADB connection failed.");
            displayTerminalData((output.isEmpty() ? error.toUtf8() : output) + "\r\n");
            emit onSessionError(this);
            return;
        }
        startShell(program);
    });
    QTimer::singleShot(10000, connection_, &QProcess::kill);
    connection_->start(program, {hdc_ ? "tconn" : "connect", target_});
}

void DeviceTerminal::startShell(const QString &program) {
    if (hdc_) {
        startPtyProcess(program, {"-t", target_, "shell"});
    } else {
        // exec keeps this PID, so directory queries never need to write into the interactive shell.
        startPtyProcess(program, {"-s", target_, "shell", "-tt", "echo QSHELL_PID:$$; exec sh -i"});
    }
    if (!connect_) {
        displayTerminalData((hdc_ ? tr("Failed to start hdc.") : tr("Failed to start adb.")).toUtf8() + "\r\n");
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
    // HDC interprets input as client commands until the remote shell starts responding.
    if (hdc_) {
        connect_ = false;
        return;
    }
    fileAccess_->setAvailable(true);
    emit sessionConnected(this);
}

void DeviceTerminal::disconnect() {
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

RemoteFileAccess *DeviceTerminal::remoteFileAccess() {
    return fileAccess_;
}

void DeviceTerminal::receiveBackendData(const QByteArray &data) {
    if (hdc_ && !connect_) {
        BaseTerminal::receiveBackendData(data);
        if (data.isEmpty() || data.startsWith("[Fail]")) return;
        connect_ = true;
        fileAccess_->setAvailable(true);
        emit sessionConnected(this);
        return;
    }
    if (hdc_ || shellPid_ != 0) return BaseTerminal::receiveBackendData(data);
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

bool DeviceTerminal::canQueryWorkingDirectory() const {
    return isConnect() && shellPid_ > 0;
}

void DeviceTerminal::requestWorkingDirectory() {
    fileAccess_->queryWorkingDirectory(shellPid_, [this](const QByteArray &path) { emit workingDirectoryResolved(path); });
}

void DeviceTerminal::writeToBackend(const QByteArray &data) {
    if (connect_ && localShell_) localShell_->write(data);
}
