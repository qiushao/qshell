#ifndef SESSIONDIALOG_H
#define SESSIONDIALOG_H

#include "core/datatype.h"
#include <QDialog>

class QLineEdit;
class QComboBox;
class QSpinBox;
class QCheckBox;
class QGroupBox;
class QProcess;
class AdbDiscovery;

class SessionEditDialog : public QDialog {
    Q_OBJECT

public:
    explicit SessionEditDialog(QWidget* parent = nullptr);

    void setSessionData(const SessionData& data);
    SessionData sessionData() const;
    void setGroupId(const QString& groupId);

private slots:
    void onBrowseKeyPath();
    void onRefreshPorts();

private:
    void setupUI();
    QWidget* createGeneralSection();
    QWidget* createSSHSection();
    QWidget* createSerialSection();
    QWidget* createAdbSection();
    void refreshAdbDevices() const;
    void updateAdbDevices(const QString& error = {}) const;
    QWidget* createHdcSection();
    void refreshHdcDevices(bool discover = true) const;
    void updateHdcDevices(const QString& output) const;

    SessionData sessionData_;

    // 通用
    QLineEdit* nameEdit_ = nullptr;
    QComboBox* groupCombo_ = nullptr;
    QComboBox* protocolCombo_ = nullptr;

    // 协议参数区域

    // SSH
    QLineEdit* hostEdit_ = nullptr;
    QSpinBox* portSpin_ = nullptr;
    QLineEdit* usernameEdit_ = nullptr;
    QComboBox* authMethodCombo_ = nullptr;
    QLineEdit* passwordEdit_ = nullptr;
    QLineEdit* keyPathEdit_ = nullptr;
    QLineEdit* passphraseEdit_ = nullptr;

    // 串口
    QComboBox* portNameCombo_ = nullptr;
    QComboBox* baudRateCombo_ = nullptr;
    QComboBox* dataBitsCombo_ = nullptr;
    QComboBox* parityCombo_ = nullptr;
    QComboBox* stopBitsCombo_ = nullptr;
    QComboBox* flowControlCombo_ = nullptr;
    QComboBox* serialDataModeCombo_ = nullptr;

    QComboBox* adbDeviceCombo_ = nullptr;
    QProcess* adbDevices_ = nullptr;
    AdbDiscovery* adbDiscovery_ = nullptr;
    QString adbDeviceList_;
    QComboBox* hdcDeviceCombo_ = nullptr;
    QProcess* hdcDevices_ = nullptr;
    QProcess* hdcDiscover_ = nullptr;
};

#endif // SESSIONDIALOG_H
