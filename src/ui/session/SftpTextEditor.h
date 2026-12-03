#ifndef QSHELL_SFTP_TEXT_EDITOR_H
#define QSHELL_SFTP_TEXT_EDITOR_H

#include <QDialog>
#include <QPointer>

class QLabel;
class PlainTextEditor;
class QPushButton;
class SSHTerminal;

class SftpTextEditor : public QDialog {
    Q_OBJECT
public:
    static void openFile(SSHTerminal *terminal, const QByteArray &path);

protected:
    void reject() override;

private:
    SftpTextEditor(SSHTerminal *terminal, const QByteArray &path);
    void transferFinished(quint64 id, const QByteArray &data, int error, bool writable);
    bool loadText(const QByteArray &data);
    void save();
    void updateSaveButton();

    QPointer<SSHTerminal> terminal_;
    QByteArray path_;
    quint64 request_;
    PlainTextEditor *editor_;
    QPushButton *save_;
    QLabel *status_;
    QByteArray encoding_;
    QByteArray bom_;
    QString newline_;
    bool saving_ = false;
    bool closeAfterSave_ = false;
};

#endif
