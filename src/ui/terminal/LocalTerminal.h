#ifndef QSHELL_LOCAL_TERMINAL_H
#define QSHELL_LOCAL_TERMINAL_H

#include "BaseTerminal.h"


class LocalTerminal : public BaseTerminal {
public:
    explicit LocalTerminal(const SessionData &session, QWidget *parent);
    ~LocalTerminal() override;
    void connect() override;
    void disconnect() override;
    RemoteFileAccess *remoteFileAccess() override { return fileAccess_; }
#if defined(Q_OS_WIN)
    [[nodiscard]] QByteArray changeDirectoryCommand(const QByteArray &directory) const override;
#endif

protected:
    [[nodiscard]] bool canQueryWorkingDirectory() const override;
    void requestWorkingDirectory() override;
    void writeToBackend(const QByteArray &data) override;

private:
    RemoteFileAccess *fileAccess_;
};


#endif//QSHELL_LOCAL_TERMINAL_H
