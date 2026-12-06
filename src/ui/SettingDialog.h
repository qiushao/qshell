#ifndef QSHELL_SETTINGDIALOG_H
#define QSHELL_SETTINGDIALOG_H

#include <QDialog>
#include <QLineEdit>
#include <QComboBox>
#include <QFontComboBox>
#include <QCheckBox>
#include <QSpinBox>

class QHBoxLayout;
class QVBoxLayout;

class SettingDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingDialog(QWidget *parent);
    ~SettingDialog() override;

private:
    void initWidgets();
    void buildModernLayout(QVBoxLayout *layout, QHBoxLayout *directoryRow, QHBoxLayout *tokenRow);
    void buildClassicLayout(QVBoxLayout *layout, QHBoxLayout *directoryRow, QHBoxLayout *tokenRow);
    void fillColorScheme();
    void onOK();

    QComboBox *interfaceThemeEdit_ = nullptr;
    QFontComboBox *fontFamilyEdit_ = nullptr;
    QLineEdit *fontSizeEdit_ = nullptr;
    QComboBox *colorSchemeEdit_ = nullptr;
    QCheckBox *copyOnSelectCheckBox_ = nullptr;
    QCheckBox *commandHistoryCompletionCheckBox_ = nullptr;
    QSpinBox *commandHistorySizeSpinBox_ = nullptr;
    QCheckBox *debugCheckBox_ = nullptr;
    QCheckBox *terminalTimestampCheckBox_ = nullptr;
    QCheckBox *autoSaveLogCheckBox_ = nullptr;
    QLineEdit *autoSaveLogDirectoryEdit_ = nullptr;
    QCheckBox *mcpEnabledCheckBox_ = nullptr;
    QLineEdit *mcpPortEdit_ = nullptr;
    QLineEdit *mcpBearerTokenEdit_ = nullptr;
};

#endif //QSHELL_SETTINGDIALOG_H
