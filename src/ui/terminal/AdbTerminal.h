#ifndef QSHELL_ADB_TERMINAL_H
#define QSHELL_ADB_TERMINAL_H

#include "BaseTerminal.h"

class QProcess;
class AdbFileAccess;

class AdbTerminal : public BaseTerminal {
    Q_OBJECT
public:
    explicit AdbTerminal(const SessionData &session, QWidget *parent);
    ~AdbTerminal() override;
    void connect() override;
    void disconnect() override;
    [[nodiscard]] bool isConnecting() const override { return connection_ != nullptr; }
    RemoteFileAccess *remoteFileAccess() override;

protected:
    [[nodiscard]] bool canQueryWorkingDirectory() const override;
    void requestWorkingDirectory() override;
    void receiveBackendData(const QByteArray &data) override;
    void writeToBackend(const QByteArray &data) override;

private:
    void startShell(const QString &program);
    QProcess *connection_ = nullptr;
    AdbFileAccess *fileAccess_;
    qint64 shellPid_ = 0;
    QByteArray startupLine_;
};

#endif // QSHELL_ADB_TERMINAL_H
