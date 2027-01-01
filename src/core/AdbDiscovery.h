#ifndef QSHELL_ADB_DISCOVERY_H
#define QSHELL_ADB_DISCOVERY_H

#include <QElapsedTimer>
#include <QMap>
#include <QUdpSocket>

class AdbDiscovery : public QObject {
    Q_OBJECT
public:
    explicit AdbDiscovery(QObject *parent);
    void refresh();

    struct Service {
        QString name;
        qint64 expires;
    };
    const QMap<QString, Service> &services() const { return services_; }

signals:
    void servicesChanged();

private:
    QUdpSocket socket_;
    QElapsedTimer clock_;
    QMap<QString, Service> services_;
    quint16 queryId_ = 0;
};

#endif // QSHELL_ADB_DISCOVERY_H
