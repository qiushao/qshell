#ifndef QSHELL_SFTP_TEXT_EDITOR_H
#define QSHELL_SFTP_TEXT_EDITOR_H

#include "core/RemoteFileAccess.h"
#include <QDialog>
#include <QPointer>

class QLabel;
class QMenu;
class PlainTextEditor;
class QPushButton;
class SSHTerminal;

class SftpTextEditor : public QDialog {
    Q_OBJECT
public:
    static void openFile(SSHTerminal *terminal, const QByteArray &path, bool showBlame = false);
    static void openFile(RemoteFileAccess *access, const QByteArray &path, bool showBlame = false);

protected:
    void reject() override;

private:
    SftpTextEditor(RemoteFileAccess *access, const QByteArray &path, bool showBlame);
    ~SftpTextEditor() override;
    void transferFinished(quint64 id,
                          const QByteArray &data,
                          RemoteFileError errorCode,
                          const QString &errorMessage,
                          bool writable);
    void onRequestProgress(quint64 id, const QString &stage, qint64 transferred, qint64 total);
    bool loadText(const QByteArray &data);
    void reload();
    void save();
    void updateSaveButton();
    void populateGitMenu(QMenu *menu);
    void toggleBlame();
    void loadBlame();
    void ensureBlameShown();
    [[nodiscard]] bool confirmUnsavedBeforeGitAction(const QString &actionTitle);
    [[nodiscard]] QString limitExceededText() const;

    QPointer<RemoteFileAccess> access_;
    QPointer<QObject> sessionIdentity_;
    QByteArray path_;
    qint64 maxEditorBytes_ = 0;
    quint64 request_ = 0;
    PlainTextEditor *editor_;
    QPushButton *save_;
    QLabel *status_;
    QByteArray encoding_;
    QByteArray bom_;
    QString newline_;
    bool loading_ = true;
    bool saving_ = false;
    bool closeAfterSave_ = false;
    bool unconfirmedSave_ = false;
    bool pendingBlame_ = false;
    quint64 blameRequestToken_ = 0;
};

#endif
