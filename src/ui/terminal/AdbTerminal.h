#ifndef QSHELL_ADB_TERMINAL_H
#define QSHELL_ADB_TERMINAL_H

#include "BaseTerminal.h"

class QProcess;

class AdbTerminal : public BaseTerminal {
    Q_OBJECT
public:
    explicit AdbTerminal(const SessionData &session, QWidget *parent);
    ~AdbTerminal() override;
    void connect() override;
    void disconnect() override;
    [[nodiscard]] bool isConnecting() const override { return connection_ != nullptr; }

protected:
    void writeToBackend(const QByteArray &data) override;

private:
    void startShell(const QString &program);
    QProcess *connection_ = nullptr;
};

#endif // QSHELL_ADB_TERMINAL_H
