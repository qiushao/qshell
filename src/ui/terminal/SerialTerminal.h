#ifndef QSHELL_SERIAL_TERMINAL_H
#define QSHELL_SERIAL_TERMINAL_H

#include "BaseTerminal.h"
#include "core/datatype.h"
#include <QtSerialPort/QSerialPort>

class QLineEdit;
class SerialFileAccess;

class SerialTerminal : public BaseTerminal {
    Q_OBJECT
public:
    explicit SerialTerminal(const SessionData &session, QWidget *parent);
    ~SerialTerminal() override;
    void connect() override;
    void disconnect() override;
    RemoteFileAccess *remoteFileAccess() override;
    [[nodiscard]] SerialFileAccess *serialFileAccess() const { return fileAccess_; }
    [[nodiscard]] bool isFileAccessBusy() const override;

protected:
    [[nodiscard]] bool canQueryWorkingDirectory() const override;
    void requestWorkingDirectory() override;
    void sendUserData(const QByteArray &data) override;
    void writeToBackend(const QByteArray &data) override;
    [[nodiscard]] bool isFileAccessInZmodemPhase() const override;
    QByteArray consumeFileAccessBackendData(const QByteArray &data) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

    void changeEvent(QEvent *event) override;

private:
    void handleError(QSerialPort::SerialPortError error);
    void sendBinaryInput();
    QSerialPort *serial_ = nullptr;
    QLineEdit *binaryInput_ = nullptr;
    SerialFileAccess *fileAccess_ = nullptr;
};


#endif //QSHELL_SERIAL_TERMINAL_H
