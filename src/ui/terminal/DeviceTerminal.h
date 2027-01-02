#ifndef QSHELL_DEVICE_TERMINAL_H
#define QSHELL_DEVICE_TERMINAL_H

#include "BaseTerminal.h"

class QProcess;
class DeviceFileAccess;

class DeviceTerminal : public BaseTerminal {
    Q_OBJECT
public:
    explicit DeviceTerminal(const SessionData &session, QWidget *parent);
    ~DeviceTerminal() override;
    void connect() override;
    void disconnect() override;
    [[nodiscard]] bool isConnecting() const override { return connection_ || (hdc_ && localShell_ && !connect_); }
    RemoteFileAccess *remoteFileAccess() override;

protected:
    [[nodiscard]] bool canQueryWorkingDirectory() const override;
    void requestWorkingDirectory() override;
    void receiveBackendData(const QByteArray &data) override;
    void writeToBackend(const QByteArray &data) override;

private:
    void startShell(const QString &program);
    const bool hdc_;
    const QString target_;
    QProcess *connection_ = nullptr;
    DeviceFileAccess *fileAccess_;
    qint64 shellPid_ = 0;
    QByteArray startupLine_;
};

#endif // QSHELL_DEVICE_TERMINAL_H
