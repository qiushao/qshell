#ifndef QSHELL_SFTP_FILE_JOB_H
#define QSHELL_SFTP_FILE_JOB_H

#include "ui/terminal/SSHTerminal.h"

class SftpFileJob : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    enum Action { Upload, Download, Delete };
    struct Item {
        QByteArray remote;
        QString local;
    };
    void start(SSHTerminal *terminal, Action action, const QList<Item> &items);

signals:
    void finished(const QString &error);

private:
    using Operation = SSHTerminal::Operation;
    struct Step {
        Item item;
        Operation operation;
        QByteArray destination;
    };
    void next();
    void beginUpload(const Item &item);
    void upload(const Item &item);
    void inspect(const Item &item);
    void list(const Item &item);
    void command(const Step &step, const QSharedPointer<QFile> &file = {});
    void fail(const QString &error);
    void remoteError(const QByteArray &path, int error);

    SSHTerminal *terminal_;
    Action action_;
    QList<Item> sources_;
    QList<Step> pending_;
    QList<Step> cleanup_;
    QString error_;
};

#endif
