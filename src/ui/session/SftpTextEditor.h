#ifndef QSHELL_SFTP_TEXT_EDITOR_H
#define QSHELL_SFTP_TEXT_EDITOR_H

#include "core/RemoteFileAccess.h"
#include <QDialog>
#include <QPointer>
#include <optional>

class QLabel;
class QMenu;
class PlainTextEditor;
class QPushButton;
class SSHTerminal;

class SftpTextEditor : public QDialog {
    Q_OBJECT
public:
    static void openFile(SSHTerminal *terminal, const QByteArray &path, std::optional<Vcs> blame = {});
    static void openFile(RemoteFileAccess *access, const QByteArray &path, std::optional<Vcs> blame = {});
    bool deferCloseIfSaving();
    bool confirmClose(QObject *exitRequest);

signals:
    void saveFinished(bool success);

protected:
    void reject() override;

private:
    SftpTextEditor(RemoteFileAccess *access, const QByteArray &path, std::optional<Vcs> blame);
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
    void populateVcsMenus(QMenu *menu);
    void closeBlame();
    void toggleBlame(Vcs vcs);
    void loadBlame();
    void ensureBlameShown(Vcs vcs);
    [[nodiscard]] bool confirmUnsaved(const QString &actionTitle, const QString &vcs);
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
    bool confirmingClose_ = false;
    bool closeAfterSave_ = false;
    QPointer<QObject> discardForExit_;
    bool unconfirmedSave_ = false;
    std::optional<Vcs> blame_;
    quint64 blameRequestToken_ = 0;
};

#endif
