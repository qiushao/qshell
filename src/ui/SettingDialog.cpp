#include "SettingDialog.h"
#include "core/ConfigManager.h"
#include "core/McpShellEnvironment.h"
#include "qtermwidget.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFontInfo>
#include <QFormLayout>
#include <QIntValidator>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <limits>

SettingDialog::SettingDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Settings"));
    initWidgets();
    fillColorScheme();
    const auto config = ConfigManager::instance();
    const GlobalSettings settings = config->globalSettings();
    interfaceThemeEdit_->setCurrentIndex(interfaceThemeEdit_->findData(settings.classicTheme));
    fontFamilyEdit_->setCurrentText(settings.fontFamily);
    fontSizeEdit_->setText(QString::number(settings.fontSize));
    colorSchemeEdit_->setCurrentText(settings.colorScheme);
    copyOnSelectCheckBox_->setChecked(settings.copyOnSelect);
    commandHistoryCompletionCheckBox_->setChecked(settings.commandHistoryCompletion);
    commandHistorySizeSpinBox_->setValue(settings.commandHistorySize);
    debugCheckBox_->setChecked(settings.debug);
    terminalTimestampCheckBox_->setChecked(settings.terminalTimestamp);
    autoSaveLogDirectoryEdit_->setText(settings.autoSaveLogDirectory);
    autoSaveLogCheckBox_->setChecked(settings.autoSaveLog);
    mcpPortEdit_->setText(QString::number(settings.mcpPort));
    mcpBearerTokenEdit_->setText(settings.mcpBearerToken);
    mcpEnabledCheckBox_->setChecked(settings.mcpEnabled);
}

SettingDialog::~SettingDialog() = default;

void SettingDialog::buildModernLayout(QVBoxLayout *layout, QHBoxLayout *directoryRow, QHBoxLayout *tokenRow) {
    resize(780, 520);
    setStyleSheet(QStringLiteral(R"(
        QWidget#sidebar, QFrame#settingsCard { background: palette(base); }
        QWidget#sidebar { border-right: 1px solid palette(midlight); }
        QListWidget#navigation { border: none; background: transparent; }
        QListWidget#navigation::item { padding: 9px 8px; margin: 2px 0; border-left: 3px solid transparent; border-radius: 5px; }
        QListWidget#navigation::item:hover { background: palette(alternate-base); }
        QListWidget#navigation::item:selected { background: palette(alternate-base); border-left-color: palette(highlight); color: palette(text); }
        QFrame#settingsCard { border: 1px solid palette(midlight); border-radius: 8px; }
        QWidget#settingsFooter { background: palette(base); border-top: 1px solid palette(midlight); }
        QWidget#settingsFooter QPushButton {
            min-width: 64px; min-height: 30px; padding: 0 8px; border-radius: 4px;
            background: palette(button); border: 1px solid palette(midlight);
        }
        QWidget#settingsFooter QPushButton:focus { border-color: palette(highlight); }
        QWidget#settingsFooter QPushButton#settingsOk {
            background: palette(highlight); color: palette(highlighted-text);
            border-color: palette(highlight);
        }
        QWidget#settingsFooter QPushButton:pressed { background: palette(midlight); color: palette(button-text); }
    )"));

    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *body = new QHBoxLayout;
    body->setSpacing(0);
    layout->addLayout(body, 1);

    auto *sidebar = new QWidget(this);
    sidebar->setObjectName(QStringLiteral("sidebar"));
    auto *sideLayout = new QVBoxLayout(sidebar);
    sideLayout->setContentsMargins(12, 22, 12, 16);
    sideLayout->setSpacing(16);
    auto *title = new QLabel(windowTitle(), sidebar);
    QFont headingFont = title->font();
    headingFont.setPointSizeF(QFontInfo(headingFont).pointSizeF() * 1.4);
    headingFont.setBold(true);
    title->setFont(headingFont);
    title->setIndent(10);
    sideLayout->addWidget(title);
    auto *navigation = new QListWidget(sidebar);
    navigation->setObjectName(QStringLiteral("navigation"));
    navigation->setIconSize(QSize(20, 20));
    navigation->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sideLayout->addWidget(navigation);
    body->addWidget(sidebar);

    auto *pages = new QStackedWidget(this);
    body->addWidget(pages, 1);
    const auto addPage = [&](const QString &name, const QString &icon) {
        new QListWidgetItem(QIcon(icon), name, navigation);
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *page = new QWidget;
        auto *content = new QVBoxLayout(page);
        content->setAlignment(Qt::AlignTop);
        content->setContentsMargins(24, 22, 24, 22);
        content->setSpacing(14);
        auto *heading = new QLabel(name, page);
        heading->setFont(headingFont);
        content->addWidget(heading);
        scroll->setWidget(page);
        pages->addWidget(scroll);
        return content;
    };
    const auto addGroup = [](QVBoxLayout *page, const QString &name) {
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("settingsCard"));
        auto *form = new QFormLayout(card);
        form->setContentsMargins(18, 14, 18, 16);
        form->setHorizontalSpacing(20);
        form->setVerticalSpacing(10);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        auto *heading = new QLabel(name, card);
        auto font = heading->font();
        font.setBold(true);
        heading->setFont(font);
        form->addRow(heading);
        page->addWidget(card);
        return form;
    };

    auto *terminal = addPage(tr("Terminal"), QStringLiteral(":/images/settings_terminal.png"));
    auto *appearance = addGroup(terminal, tr("Appearance"));
    appearance->addRow(tr("Interface Theme:"), interfaceThemeEdit_);
    fontFamilyEdit_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    appearance->addRow(tr("Font Family:"), fontFamilyEdit_);
    fontSizeEdit_->setMaximumWidth(100);
    appearance->addRow(tr("Font Size:"), fontSizeEdit_);
    appearance->addRow(tr("Color Scheme:"), colorSchemeEdit_);

    auto *input = addGroup(terminal, tr("Input and clipboard"));
    input->addRow(copyOnSelectCheckBox_);
    input->addRow(commandHistoryCompletionCheckBox_);
    input->addRow(tr("Command History Size:"), commandHistorySizeSpinBox_);

    auto *logging = addPage(tr("Logging"), QStringLiteral(":/images/settings_log.png"));
    auto *output = addGroup(logging, tr("Session output"));
    output->addRow(terminalTimestampCheckBox_);
    output->addRow(autoSaveLogCheckBox_);
    output->addRow(tr("Log Directory:"), directoryRow);
    addGroup(logging, tr("Diagnostics"))->addRow(debugCheckBox_);

    auto *mcp = addPage(tr("MCP"), QStringLiteral(":/images/settings_endpoint.png"));
    auto *endpoint = addGroup(mcp, tr("Local endpoint"));
    endpoint->addRow(mcpEnabledCheckBox_);
    mcpPortEdit_->setMaximumWidth(100);
    endpoint->addRow(tr("MCP Port:"), mcpPortEdit_);
    endpoint->addRow(tr("MCP Token:"), tokenRow);

    sidebar->setFixedWidth(qMax(156, navigation->sizeHintForColumn(0) + 32));
    connect(navigation, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex);
    navigation->setCurrentRow(0);
}

void SettingDialog::buildClassicLayout(QVBoxLayout *layout, QHBoxLayout *directoryRow, QHBoxLayout *tokenRow) {
    auto *form = new QFormLayout;
    layout->addLayout(form);
    form->addRow(tr("Interface Theme:"), interfaceThemeEdit_);
    form->addRow(tr("Font Family:"), fontFamilyEdit_);
    form->addRow(tr("Font Size:"), fontSizeEdit_);
    form->addRow(tr("Color Scheme:"), colorSchemeEdit_);
    for (auto *box : {copyOnSelectCheckBox_, commandHistoryCompletionCheckBox_, debugCheckBox_,
                      terminalTimestampCheckBox_, autoSaveLogCheckBox_, mcpEnabledCheckBox_}) {
        box->setAccessibleName(box->text());
        box->setText(QString());
    }
    form->addRow(tr("Copy on Select:"), copyOnSelectCheckBox_);
    auto *history = new QHBoxLayout;
    history->addWidget(commandHistoryCompletionCheckBox_);
    history->addWidget(new QLabel(tr("Command History Size:")));
    history->addWidget(commandHistorySizeSpinBox_);
    form->addRow(tr("Command History Completion:"), history);
    form->addRow(tr("Enable debug"), debugCheckBox_);
    form->addRow(tr("Terminal Timestamp:"), terminalTimestampCheckBox_);
    directoryRow->insertWidget(0, new QLabel(tr("Log Directory:")));
    directoryRow->insertWidget(0, autoSaveLogCheckBox_);
    form->addRow(tr("Auto Save Log:"), directoryRow);
    auto *endpoint = new QHBoxLayout;
    endpoint->addWidget(mcpEnabledCheckBox_);
    endpoint->addWidget(new QLabel(tr("MCP Port:")));
    endpoint->addWidget(mcpPortEdit_, 1);
    form->addRow(tr("Enable MCP:"), endpoint);
    mcpBearerTokenEdit_->setMinimumWidth(420);
    form->addRow(tr("MCP Token:"), tokenRow);
}

void SettingDialog::initWidgets() {
    interfaceThemeEdit_ = new QComboBox;
    interfaceThemeEdit_->setObjectName(QStringLiteral("interfaceTheme"));
    interfaceThemeEdit_->addItem(tr("Modern"), false);
    interfaceThemeEdit_->addItem(tr("Classic"), true);
    fontFamilyEdit_ = new QFontComboBox;
    fontSizeEdit_ = new QLineEdit;
    colorSchemeEdit_ = new QComboBox;

    copyOnSelectCheckBox_ = new QCheckBox(tr("Copy selected text to clipboard"));
    copyOnSelectCheckBox_->setToolTip(tr("Automatically copy selected text to clipboard"));
    commandHistoryCompletionCheckBox_ = new QCheckBox(tr("Suggest commands from history"));
    commandHistoryCompletionCheckBox_->setToolTip(tr("Show command history suggestions in terminals and the command input box"));
    commandHistorySizeSpinBox_ = new QSpinBox;
    commandHistorySizeSpinBox_->setObjectName(QStringLiteral("commandHistorySize"));
    commandHistorySizeSpinBox_->setRange(1, std::numeric_limits<int>::max());
    commandHistorySizeSpinBox_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    commandHistorySizeSpinBox_->setToolTip(tr("Maximum number of commands to keep. The oldest commands are removed when the limit is exceeded."));

    terminalTimestampCheckBox_ = new QCheckBox(tr("Show terminal timestamps"));
    terminalTimestampCheckBox_->setToolTip(
            tr("Show timestamps beside terminal output lines for all sessions (MM-dd hh:mm:ss). "
               "Saved logs use the same timestamps."));
    autoSaveLogCheckBox_ = new QCheckBox(tr("Save logs for new sessions"));
    autoSaveLogCheckBox_->setToolTip(tr("Automatically save logs for newly opened sessions"));
    autoSaveLogDirectoryEdit_ = new QLineEdit;
    autoSaveLogDirectoryEdit_->setAccessibleName(tr("Log Directory:"));
    autoSaveLogDirectoryEdit_->setReadOnly(true);
    auto *browse = new QPushButton(tr("Browse..."));
    auto *directoryRow = new QHBoxLayout;
    directoryRow->setSpacing(8);
    directoryRow->addWidget(autoSaveLogDirectoryEdit_, 1);
    directoryRow->addWidget(browse);

    debugCheckBox_ = new QCheckBox(tr("Enable debug log console"));

    mcpEnabledCheckBox_ = new QCheckBox(tr("Enable local MCP server"));
    mcpEnabledCheckBox_->setToolTip(tr("Enable local MCP control endpoint on 127.0.0.1"));
    mcpPortEdit_ = new QLineEdit;
    mcpPortEdit_->setValidator(new QIntValidator(1, 65535, mcpPortEdit_));
    mcpBearerTokenEdit_ = new QLineEdit;
    mcpBearerTokenEdit_->setAccessibleName(tr("MCP Token:"));
    mcpBearerTokenEdit_->setReadOnly(true);
    auto *regenerate = new QPushButton(tr("Regenerate"));
    auto *tokenRow = new QHBoxLayout;
    tokenRow->setSpacing(8);
    tokenRow->addWidget(mcpBearerTokenEdit_, 1);
    tokenRow->addWidget(regenerate);

    const bool classic = ConfigManager::instance()->globalSettings().classicTheme;
    auto *layout = new QVBoxLayout(this);
    if (classic) buildClassicLayout(layout, directoryRow, tokenRow);
    else buildModernLayout(layout, directoryRow, tokenRow);

    auto *footer = new QWidget(this);
    footer->setObjectName(QStringLiteral("settingsFooter"));
    auto *actions = new QHBoxLayout(footer);
    if (classic) actions->setContentsMargins(0, 0, 0, 0);
    else actions->setContentsMargins(16, 12, 24, 12);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("OK"));
    buttons->button(QDialogButtonBox::Ok)->setObjectName(QStringLiteral("settingsOk"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    actions->addWidget(buttons);
    layout->addWidget(footer);
    buttons->button(QDialogButtonBox::Ok)->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingDialog::onOK);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    const auto selectAutoSaveLogDirectory = [this]() {
        const QString currentDirectory = autoSaveLogDirectoryEdit_->text().isEmpty()
                                                 ? QDir::homePath()
                                                 : autoSaveLogDirectoryEdit_->text();
        const QString directory = QFileDialog::getExistingDirectory(
                this, tr("Select Log Directory"), currentDirectory);
        if (!directory.isEmpty()) {
            autoSaveLogDirectoryEdit_->setText(directory);
        }
    };
    QObject::connect(browse, &QPushButton::clicked,
                     this, selectAutoSaveLogDirectory);
    QObject::connect(autoSaveLogCheckBox_, &QCheckBox::toggled, this,
                     [this, browse, selectAutoSaveLogDirectory](bool enabled) {
                         autoSaveLogDirectoryEdit_->setEnabled(enabled);
                         browse->setEnabled(enabled);
                         if (enabled && autoSaveLogDirectoryEdit_->text().isEmpty()) {
                             selectAutoSaveLogDirectory();
                             if (autoSaveLogDirectoryEdit_->text().isEmpty()) {
                                 autoSaveLogCheckBox_->setChecked(false);
                             }
                         }
                     });
    autoSaveLogDirectoryEdit_->setEnabled(false);
    browse->setEnabled(false);
    QObject::connect(regenerate, &QPushButton::clicked, this, [this]() {
        mcpBearerTokenEdit_->setText(ConfigManager::generateMcpBearerToken());
    });
    QObject::connect(mcpEnabledCheckBox_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (enabled && mcpBearerTokenEdit_->text().isEmpty()) {
            mcpBearerTokenEdit_->setText(ConfigManager::generateMcpBearerToken());
        }
    });
}

void SettingDialog::fillColorScheme() {
    QStringList schemes = QTermWidget::availableColorSchemes();
    for (const QString &scheme: schemes) {
        colorSchemeEdit_->addItem(scheme, scheme);
    }
}

void SettingDialog::onOK() {
    GlobalSettings settings;
    settings.classicTheme = interfaceThemeEdit_->currentData().toBool();
    settings.fontFamily = fontFamilyEdit_->currentText();
    settings.fontSize = fontSizeEdit_->text().toInt();
    settings.colorScheme = colorSchemeEdit_->currentText();
    settings.copyOnSelect = copyOnSelectCheckBox_->isChecked();
    settings.commandHistoryCompletion = commandHistoryCompletionCheckBox_->isChecked();
    settings.commandHistorySize = commandHistorySizeSpinBox_->value();
    settings.debug = debugCheckBox_->isChecked();
    settings.terminalTimestamp = terminalTimestampCheckBox_->isChecked();
    settings.autoSaveLog = autoSaveLogCheckBox_->isChecked();
    settings.autoSaveLogDirectory = autoSaveLogDirectoryEdit_->text();
    settings.mcpEnabled = mcpEnabledCheckBox_->isChecked();
    settings.mcpPort = mcpPortEdit_->text().toInt();
    if (settings.mcpPort < 1 || settings.mcpPort > 65535) {
        settings.mcpPort = 8765;
    }
    settings.mcpBearerToken = mcpBearerTokenEdit_->text().trimmed();
    if (settings.mcpEnabled && settings.mcpBearerToken.isEmpty()) {
        settings.mcpBearerToken = ConfigManager::generateMcpBearerToken();
    }
#if defined(Q_OS_UNIX)
    if (settings.mcpEnabled) {
        QString errorMessage;
        if (!McpShellEnvironment::configure(settings.mcpBearerToken, &errorMessage)) {
            QMessageBox::warning(this, tr("MCP Environment Setup"), errorMessage);
        }
    }
#endif
    ConfigManager::instance()->setGlobalSettings(settings);
    close();
}
