#ifndef QSHELL_SFTP_FILE_TREE_H
#define QSHELL_SFTP_FILE_TREE_H

#include <QHash>
#include <QPersistentModelIndex>
#include <QWidget>

class QAction;
class QTreeWidget;
class QTreeWidgetItem;
struct SftpEntry;

class SftpFileTree : public QWidget {
    Q_OBJECT
public:
    explicit SftpFileTree(QWidget *parent = nullptr);
    bool hasRoot() const { return !rootPath_.isEmpty(); }
    void setRootPath(const QByteArray &path);
    void directoryListed(quint64 requestId, const QList<SftpEntry> &entries, int error);

signals:
    void openFile(const QByteArray &path);
    void listDirectory(quint64 requestId, const QByteArray &path);

protected:
    void changeEvent(QEvent *event) override;

private:
    void requestDirectory(QTreeWidgetItem *item);
    static QString errorText(int error);

    QAction *showHiddenAction_;
    QTreeWidget *tree_;
    QByteArray rootPath_;
    quint64 nextRequest_ = 0;
    QHash<quint64, QPersistentModelIndex> pending_;
};

#endif
