#ifndef QSHELL_SFTP_FILE_TREE_H
#define QSHELL_SFTP_FILE_TREE_H

#include "core/RemoteFileAccess.h"
#include <QHash>
#include <QPersistentModelIndex>
#include <QWidget>
#include <QPointer>
#include <functional>

class BaseTerminal;
class QAction;
class QLabel;
class SSHTerminal;
class SftpFileJob;
class QTreeWidget;
class QTreeWidgetItem;
using SftpEntry = RemoteFileEntry;

class SftpFileTree : public QWidget {
    Q_OBJECT
public:
    explicit SftpFileTree(QWidget *parent = nullptr, BaseTerminal *terminal = nullptr);
    SftpFileTree(QWidget *parent, RemoteFileAccess *access, BaseTerminal *terminal = nullptr);
    bool hasRoot() const { return !rootPath_.isEmpty(); }
    void openDirectory(const QByteArray &path);
    void setRootPath(const QByteArray &path, bool showRoot = false);
    void refreshRoot();
    void directoryListed(quint64 requestId, const QList<SftpEntry> &entries, int error);
    void onDirectoryListed(quint64 requestId, const QList<RemoteFileEntry> &entries, const QString &error, int rawErrorCode = 0);
    void onRequestProgress(quint64 requestId, const QString &stage, qint64 transferred, qint64 total);

signals:
    void openFile(const QByteArray &path);
    void listDirectory(quint64 requestId, const QByteArray &path);

protected:
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    SftpFileJob *beginJob(const QString &title, const QString &status, std::function<void(bool)> complete);
    void confirmDelete(const QList<QPersistentModelIndex> &indexes);
    void openInTerminal(const QByteArray &directory);
    void copy(const QList<QByteArray> &paths);
    void paste(const QByteArray &directory);
    QTreeWidgetItem *selectedItem() const;
    QList<QPersistentModelIndex> selectedEntries() const;
    void copySelected();
    void pasteSelected();
    void deleteSelected();
    void editName(const QPersistentModelIndex &index, const QString &title, bool rename, bool directory);
    void properties(const QByteArray &path);
    void showMenu(const QPoint &position);
    void refresh(const QByteArray &path);
    void showMessage(const QString &title, const QString &message, bool error);
    void openAsRoot(const QByteArray &path);
    void expandForNavigation(QTreeWidgetItem *item);
    void requestDirectory(QTreeWidgetItem *item);
    void updateIcons(bool dark);
    static QString errorText(int error);

    QPointer<RemoteFileAccess> access_;
    QPointer<BaseTerminal> sessionTerminal_;
    QPointer<SSHTerminal> terminal_;
    SftpFileJob *job_ = nullptr;
    QLabel *status_;
    quint64 clipboardRevision_ = 0;
    QAction *showHiddenAction_;
    QTreeWidget *tree_;
    QByteArray rootPath_;
    QByteArray revealPath_;
    QPersistentModelIndex revealParent_;
    quint64 nextRequest_ = 0;
    QHash<quint64, QPersistentModelIndex> pending_;
};

#endif
