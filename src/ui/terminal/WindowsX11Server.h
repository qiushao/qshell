#ifndef QSHELL_WINDOWS_X11_SERVER_H
#define QSHELL_WINDOWS_X11_SERVER_H

#include <QByteArray>
#include <QFuture>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

class QProcess;

class WindowsX11Server : public QObject {
public:
    struct Display {
        quint16 port = 0;
        QString name;
        QByteArray cookie;
        QString error;

        int screen() const { return 0; }
        QString displayName() const { return name; }
        QByteArray authenticationProtocol() const { return QByteArrayLiteral("MIT-MAGIC-COOKIE-1"); }
        QByteArray authenticationCookie() const { return cookie; }
        QString lastError() const { return error; }
    };
    static QFuture<Display> prepare();

private:
    bool canForward();
    bool ensureRunning();
    QString host() const;
    QString displayName() const;
    WindowsX11Server() = default;
    WindowsX11Server(const WindowsX11Server &) = delete;
    WindowsX11Server &operator=(const WindowsX11Server &) = delete;

    QString findPackagedExecutable() const;
    QString installedExecutable() const;
    QString findBundledArchive() const;
    QString findBundledExtractor() const;
    QStringList packagedExecutableCandidates() const;
    QStringList runtimeDirectoryCandidates() const;
    QStringList launchArguments(const QString &executable, int displayNumber) const;
    QString installedServerDir() const;
    bool ensureBundledServerExtracted();
    bool createAuthorityFile(int displayNumber);
    bool startBundledServer(const QString &executable, int displayNumber);
    void shutdown();
    bool waitForPort(quint16 port, int timeoutMs) const;
    bool isPortOpen(quint16 port, int timeoutMs) const;
    quint16 portForDisplay(int displayNumber) const;

    QProcess *process_ = nullptr;
    int displayNumber_ = -1;
    quint16 port_ = 0;
    bool available_ = false;
    QByteArray authenticationCookie_;
    QString authorityFile_;
    QString lastError_;
};

#endif// QSHELL_WINDOWS_X11_SERVER_H
