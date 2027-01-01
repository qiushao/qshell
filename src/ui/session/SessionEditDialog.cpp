#include "SessionEditDialog.h"
#include "ui/DialogLayout.h"
#include "core/AdbDiscovery.h"
#include "core/ConfigManager.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QLineEdit>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QPushButton>
#include <QGroupBox>
#include <QLabel>
#include <QFileDialog>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QSerialPortInfo>
#include <QAbstractItemView>
#include <QProcess>
#include <QTimer>

SessionEditDialog::SessionEditDialog(QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(tr("Session Properties"));
    setupUI();
}

void SessionEditDialog::setupUI() {
    auto* mainLayout = DialogLayout::body(this);

    // 通用设置区域
    mainLayout->addWidget(createGeneralSection());

    auto *local = new QLabel(tr("No additional settings required for Local Shell."), this);
    local->setWordWrap(true);
    auto *ssh = createSSHSection();
    auto *serial = createSerialSection();
    auto *adb = createAdbSection();
    mainLayout->addWidget(local);
    mainLayout->addWidget(ssh);
    mainLayout->addWidget(serial);
    mainLayout->addWidget(adb);
    const auto showProtocol = [this, local, ssh, serial, adb]() {
        const auto type = static_cast<ProtocolType>(protocolCombo_->currentData().toInt());
        local->setVisible(type == ProtocolType::LocalShell);
        ssh->setVisible(type == ProtocolType::SSH);
        serial->setVisible(type == ProtocolType::Serial);
        adb->setVisible(type == ProtocolType::ADB);
        setMinimumWidth(type == ProtocolType::ADB ? 600 : 450);
        if (type == ProtocolType::ADB) refreshAdbDevices();
        if (isVisible()) {
            resize(width(), sizeHint().height());
        }
    };
    connect(protocolCombo_, &QComboBox::currentIndexChanged, this, showProtocol);
    showProtocol();
    mainLayout->addStretch();

    // 按钮
    auto* buttonBox = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttonBox, &QDialogButtonBox::accepted, this, [this]() {
        if (nameEdit_->text().trimmed().isEmpty()) {
            QMessageBox::warning(this, tr("Validation Error"),
                               tr("Session name cannot be empty."));
            return;
        }
        if (protocolCombo_->currentData().toInt() == static_cast<int>(ProtocolType::ADB) &&
            adbDeviceCombo_->currentData().toString().isEmpty()) {
            QMessageBox::warning(this, tr("Validation Error"), tr("Select an ADB device."));
            return;
        }
        accept();
    });
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    buttonBox->button(QDialogButtonBox::Ok)->setProperty("primary", true);
    DialogLayout::footer(this)->addWidget(buttonBox);
}

QWidget* SessionEditDialog::createGeneralSection() {
    auto* groupBox = new QGroupBox(tr("General"), this);
    auto* layout = DialogLayout::form(groupBox);

    nameEdit_ = new QLineEdit(groupBox);
    layout->addRow(tr("Name:"), nameEdit_);

    groupCombo_ = new QComboBox(groupBox);
    groupCombo_->addItem(tr("(No Group)"), QString());
    auto groups = ConfigManager::instance()->groups();
    for (const auto& group : groups) {
        groupCombo_->addItem(group.name, group.id);
    }
    layout->addRow(tr("Group:"), groupCombo_);

    protocolCombo_ = new QComboBox(groupBox);
    protocolCombo_->addItem(tr("Local Shell"), static_cast<int>(ProtocolType::LocalShell));
    protocolCombo_->addItem(tr("SSH"), static_cast<int>(ProtocolType::SSH));
    protocolCombo_->addItem(tr("Serial"), static_cast<int>(ProtocolType::Serial));
    protocolCombo_->addItem(QStringLiteral("ADB"), static_cast<int>(ProtocolType::ADB));
    layout->addRow(tr("Protocol:"), protocolCombo_);

    return groupBox;
}

QWidget* SessionEditDialog::createSSHSection() {
    auto* groupBox = new QGroupBox(tr("SSH Settings"), this);
    auto* layout = DialogLayout::form(groupBox);

    hostEdit_ = new QLineEdit(groupBox);
    layout->addRow(tr("Host:"), hostEdit_);

    portSpin_ = new QSpinBox(groupBox);
    portSpin_->setRange(1, 65535);
    portSpin_->setValue(22);
    layout->addRow(tr("Port:"), portSpin_);

    usernameEdit_ = new QLineEdit(groupBox);
    layout->addRow(tr("Username:"), usernameEdit_);

    authMethodCombo_ = new QComboBox(groupBox);
    authMethodCombo_->addItem(tr("Password"), static_cast<int>(SSHAuthMethod::Password));
    authMethodCombo_->addItem(tr("Public Key"), static_cast<int>(SSHAuthMethod::PublicKey));
    layout->addRow(tr("Auth Method:"), authMethodCombo_);

    passwordEdit_ = new QLineEdit(groupBox);
    passwordEdit_->setEchoMode(QLineEdit::Password);
    layout->addRow(tr("Password:"), passwordEdit_);

    auto *keyField = new QWidget(groupBox);
    auto *keyRow = new QHBoxLayout(keyField);
    keyRow->setContentsMargins(0, 0, 0, 0);
    keyPathEdit_ = new QLineEdit(keyField);
    auto *browseKeyBtn = new QPushButton(tr("Browse..."), keyField);
    connect(browseKeyBtn, &QPushButton::clicked, this, &SessionEditDialog::onBrowseKeyPath);
    keyRow->addWidget(keyPathEdit_, 1);
    keyRow->addWidget(browseKeyBtn);
    layout->addRow(tr("Private Key:"), keyField);
    keyField->setFocusProxy(keyPathEdit_);

    passphraseEdit_ = new QLineEdit(groupBox);
    passphraseEdit_->setEchoMode(QLineEdit::Password);
    layout->addRow(tr("Passphrase:"), passphraseEdit_);

    const auto showAuthFields = [this, layout, keyField]() {
        const bool useKey = authMethodCombo_->currentData().toInt() == static_cast<int>(SSHAuthMethod::PublicKey);
        for (QWidget *field : {static_cast<QWidget *>(passwordEdit_), keyField, static_cast<QWidget *>(passphraseEdit_)}) {
            const bool visible = field == passwordEdit_ ? !useKey : useKey;
            field->setVisible(visible);
            layout->labelForField(field)->setVisible(visible);
        }
        if (isVisible()) resize(width(), sizeHint().height());
    };
    connect(authMethodCombo_, &QComboBox::currentIndexChanged, this, showAuthFields);
    showAuthFields();

    return groupBox;
}

static QList<qint32> standardBaudRates() {
    return {
        1200, 2400, 4800, 9600, 19200, 38400,
        57600, 115200, 230400, 460800, 921600
    };
}

QWidget* SessionEditDialog::createSerialSection() {
    auto* groupBox = new QGroupBox(tr("Serial Settings"), this);
    auto* layout = DialogLayout::form(groupBox);

    auto* portLayout = new QHBoxLayout();
    portNameCombo_ = new QComboBox(groupBox);
    portNameCombo_->setEditable(true);
    auto* refreshBtn = new QPushButton(tr("Refresh"), groupBox);
    connect(refreshBtn, &QPushButton::clicked, this, &SessionEditDialog::onRefreshPorts);
    portLayout->addWidget(portNameCombo_, 1);
    portLayout->addWidget(refreshBtn);
    layout->addRow(tr("Port:"), portLayout);

    baudRateCombo_ = new QComboBox(groupBox);
    baudRateCombo_->setEditable(true);
    for (auto rate : standardBaudRates()) {
        baudRateCombo_->addItem(QString::number(rate), rate);
    }
    baudRateCombo_->setCurrentText("115200");
    layout->addRow(tr("Baud Rate:"), baudRateCombo_);

    dataBitsCombo_ = new QComboBox(groupBox);
    dataBitsCombo_->addItem("5", 5);
    dataBitsCombo_->addItem("6", 6);
    dataBitsCombo_->addItem("7", 7);
    dataBitsCombo_->addItem("8", 8);
    dataBitsCombo_->setCurrentIndex(3);
    layout->addRow(tr("Data Bits:"), dataBitsCombo_);

    parityCombo_ = new QComboBox(groupBox);
    parityCombo_->addItem(tr("None"), static_cast<int>(Parity::None));
    parityCombo_->addItem(tr("Even"), static_cast<int>(Parity::Even));
    parityCombo_->addItem(tr("Odd"), static_cast<int>(Parity::Odd));
    parityCombo_->addItem(tr("Space"), static_cast<int>(Parity::Space));
    parityCombo_->addItem(tr("Mark"), static_cast<int>(Parity::Mark));
    layout->addRow(tr("Parity:"), parityCombo_);

    stopBitsCombo_ = new QComboBox(groupBox);
    stopBitsCombo_->addItem("1", static_cast<int>(StopBits::One));
    stopBitsCombo_->addItem("1.5", static_cast<int>(StopBits::OneAndHalf));
    stopBitsCombo_->addItem("2", static_cast<int>(StopBits::Two));
    layout->addRow(tr("Stop Bits:"), stopBitsCombo_);

    flowControlCombo_ = new QComboBox(groupBox);
    flowControlCombo_->addItem(tr("None"), static_cast<int>(FlowControl::None));
    flowControlCombo_->addItem(tr("Hardware (RTS/CTS)"), static_cast<int>(FlowControl::Hardware));
    flowControlCombo_->addItem(tr("Software (XON/XOFF)"), static_cast<int>(FlowControl::Software));
    layout->addRow(tr("Flow Control:"), flowControlCombo_);

    serialDataModeCombo_ = new QComboBox(groupBox);
    serialDataModeCombo_->setObjectName("serialDataMode");
    serialDataModeCombo_->addItem(tr("Text"), static_cast<int>(SerialDataMode::Text));
    serialDataModeCombo_->addItem(tr("Hexadecimal (bin)"), static_cast<int>(SerialDataMode::Bin));
    serialDataModeCombo_->setToolTip(tr("bin: display and enter hexadecimal bytes, e.g. 41 00 FF."));
    layout->addRow(tr("Data Mode:"), serialDataModeCombo_);

    // 初始化串口列表
    onRefreshPorts();

    return groupBox;
}

QWidget* SessionEditDialog::createAdbSection() {
    auto* groupBox = new QGroupBox(tr("ADB Settings"), this);
    auto* layout = DialogLayout::form(groupBox);
    auto* row = new QHBoxLayout();
    adbDeviceCombo_ = new QComboBox(groupBox);
    auto* refresh = new QPushButton(tr("Refresh"), groupBox);
    row->addWidget(adbDeviceCombo_, 1);
    row->addWidget(refresh);
    layout->addRow(tr("Device:"), row);

    adbDiscovery_ = new AdbDiscovery(this);
    connect(adbDiscovery_, &AdbDiscovery::servicesChanged, this, [this]() { updateAdbDevices(); });
    adbDevices_ = new QProcess(this);
    auto* timeout = new QTimer(adbDevices_);
    timeout->setSingleShot(true);
    connect(adbDevices_, &QProcess::started, timeout, [timeout]() { timeout->start(5000); });
    connect(timeout, &QTimer::timeout, adbDevices_, &QProcess::kill);
    connect(adbDevices_, &QProcess::finished, timeout, &QTimer::stop);
    connect(refresh, &QPushButton::clicked, this, &SessionEditDialog::refreshAdbDevices);
    connect(adbDevices_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            adbDeviceList_.clear();
            updateAdbDevices(tr("Could not find adb in PATH."));
        }
    });
    connect(adbDevices_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (code != 0 || status != QProcess::NormalExit) {
            adbDeviceList_.clear();
            updateAdbDevices(tr("Failed to list ADB devices."));
            return;
        }
        adbDeviceList_ = QString::fromUtf8(adbDevices_->readAllStandardOutput());
        adbDiscovery_->refresh();
        updateAdbDevices();
    });
    auto* timer = new QTimer(groupBox);
    connect(timer, &QTimer::timeout, this, [this]() {
        if (adbDeviceCombo_->isVisible()) refreshAdbDevices();
    });
    timer->start(2000);
    return groupBox;
}

void SessionEditDialog::refreshAdbDevices() const {
    if (adbDevices_->state() != QProcess::NotRunning || adbDeviceCombo_->view()->isVisible()) return;
    adbDevices_->start(QStringLiteral("adb"), {"devices", "-l"});
}

void SessionEditDialog::updateAdbDevices(const QString& error) const {
    if (adbDeviceCombo_->view()->isVisible()) return;
    const QString selected = adbDeviceCombo_->currentData().toString();
    adbDeviceCombo_->clear();
    for (const auto& line : adbDeviceList_.split('\n')) {
        const auto fields = line.simplified().split(' ');
        if (fields.size() < 2 || fields.at(1) != "device") continue;
        const QString& serial = fields.first();
        QString label = serial;
        for (const auto& field : fields) {
            if (field.startsWith("model:")) {
                label = QStringLiteral("%1 (%2)").arg(field.mid(6), serial);
                break;
            }
        }
        adbDeviceCombo_->addItem(label, serial);
    }
    if (error.isEmpty()) {
        const auto& services = adbDiscovery_->services();
        for (auto it = services.cbegin(); it != services.cend(); ++it) {
            const QString& name = it.value().name;
            if (adbDeviceCombo_->findData(it.key()) >= 0 || adbDeviceCombo_->findData(name) >= 0 ||
                adbDeviceCombo_->findData(name + '.') >= 0) continue;
            const auto label = tr("LAN: %1 (%2)").arg(it.key(), name.section("._adb", 0, 0));
            adbDeviceCombo_->addItem(label, it.key());
        }
    }
    adbDeviceCombo_->setPlaceholderText(error.isEmpty() ? tr("No authorized ADB devices found.") : error);
    adbDeviceCombo_->setToolTip(error);
    if (!selected.isEmpty() && adbDeviceCombo_->findData(selected) < 0) {
        adbDeviceCombo_->addItem(tr("%1 (unavailable)").arg(selected), selected);
    }
    adbDeviceCombo_->setCurrentIndex(selected.isEmpty() ? 0 : adbDeviceCombo_->findData(selected));
}

void SessionEditDialog::onBrowseKeyPath() {
    QString path = QFileDialog::getOpenFileName(this, tr("Select Private Key"),
                                                QString(),
                                                tr("All Files (*)"));
    if (!path.isEmpty()) {
        keyPathEdit_->setText(path);
    }
}

void SessionEditDialog::onRefreshPorts() {
    portNameCombo_->clear();
    auto ports = QSerialPortInfo::availablePorts();
    for (const auto& port : ports) {
        portNameCombo_->addItem(port.portName(), port.portName());
    }
}

void SessionEditDialog::setSessionData(const SessionData& data) {
    sessionData_ = data;

    nameEdit_->setText(data.name);

    int groupIndex = groupCombo_->findData(data.groupId);
    groupCombo_->setCurrentIndex(groupIndex >= 0 ? groupIndex : 0);

    adbDeviceCombo_->clear();
    if (!data.adbSerial.isEmpty()) adbDeviceCombo_->addItem(data.adbSerial, data.adbSerial);
    int protocolIndex = protocolCombo_->findData(static_cast<int>(data.protocolType));
    protocolCombo_->setCurrentIndex(protocolIndex >= 0 ? protocolIndex : 0);

    // SSH
    hostEdit_->setText(data.sshConfig.host);
    portSpin_->setValue(data.sshConfig.port);
    usernameEdit_->setText(data.sshConfig.username);
    authMethodCombo_->setCurrentIndex(static_cast<int>(data.sshConfig.authMethod));
    passwordEdit_->setText(data.sshConfig.password);
    keyPathEdit_->setText(data.sshConfig.privateKeyPath);
    passphraseEdit_->setText(data.sshConfig.passphrase);

    // Serial
    int portIndex = portNameCombo_->findData(data.serialConfig.portName);
    if (portIndex >= 0) {
        portNameCombo_->setCurrentIndex(portIndex);
    } else {
        portNameCombo_->setCurrentText(data.serialConfig.portName);
    }
    baudRateCombo_->setCurrentText(QString::number(data.serialConfig.baudRate));
    dataBitsCombo_->setCurrentIndex(dataBitsCombo_->findData(static_cast<int>(data.serialConfig.dataBits)));
    parityCombo_->setCurrentIndex(parityCombo_->findData(static_cast<int>(data.serialConfig.parity)));
    stopBitsCombo_->setCurrentIndex(stopBitsCombo_->findData(static_cast<int>(data.serialConfig.stopBits)));
    flowControlCombo_->setCurrentIndex(flowControlCombo_->findData(static_cast<int>(data.serialConfig.flowControl)));
    serialDataModeCombo_->setCurrentIndex(serialDataModeCombo_->findData(static_cast<int>(data.serialConfig.dataMode)));
}

SessionData SessionEditDialog::sessionData() const {
    SessionData data = sessionData_;

    data.name = nameEdit_->text().trimmed();
    data.groupId = groupCombo_->currentData().toString();
    data.protocolType = static_cast<ProtocolType>(protocolCombo_->currentData().toInt());
    if (data.protocolType == ProtocolType::ADB) data.adbSerial = adbDeviceCombo_->currentData().toString();

    // SSH
    data.sshConfig.host = hostEdit_->text().trimmed();
    data.sshConfig.port = portSpin_->value();
    data.sshConfig.username = usernameEdit_->text();
    data.sshConfig.authMethod = static_cast<SSHAuthMethod>(authMethodCombo_->currentData().toInt());
    data.sshConfig.password = passwordEdit_->text();
    data.sshConfig.privateKeyPath = keyPathEdit_->text();
    data.sshConfig.passphrase = passphraseEdit_->text();

    // Serial
    data.serialConfig.portName = portNameCombo_->currentData().toString();
    if (data.serialConfig.portName.isEmpty()) {
        data.serialConfig.portName = portNameCombo_->currentText();
    }
    data.serialConfig.baudRate = baudRateCombo_->currentText().toInt();
    data.serialConfig.dataBits = static_cast<DataBits>(dataBitsCombo_->currentData().toInt());
    data.serialConfig.parity = static_cast<Parity>(parityCombo_->currentData().toInt());
    data.serialConfig.stopBits = static_cast<StopBits>(stopBitsCombo_->currentData().toInt());
    data.serialConfig.flowControl = static_cast<FlowControl>(flowControlCombo_->currentData().toInt());
    data.serialConfig.dataMode = static_cast<SerialDataMode>(serialDataModeCombo_->currentData().toInt());

    return data;
}

void SessionEditDialog::setGroupId(const QString& groupId) {
    int index = groupCombo_->findData(groupId);
    if (index >= 0) {
        groupCombo_->setCurrentIndex(index);
    }
}
