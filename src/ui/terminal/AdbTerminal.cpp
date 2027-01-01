#include "AdbTerminal.h"
#include "iptyprocess.h"
#include <QHostAddress>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>

AdbTerminal::AdbTerminal(const SessionData &session, QWidget *parent) : BaseTerminal(parent) {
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
    startPtyProcess(program, {"-s", sessionData_.adbSerial, "shell"});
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
    delete localShell_;
    localShell_ = nullptr;
}

void AdbTerminal::writeToBackend(const QByteArray &data) {
    if (localShell_) localShell_->write(data);
}
