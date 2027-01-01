#ifndef QSHELL_BASE_TERMINAL_H
#define QSHELL_BASE_TERMINAL_H

#include "core/datatype.h"
#include "core/xymodem/XyModemCommandDetector.h"
#include "core/xymodem/XyModemTransfer.h"
#include "core/zmodem/ZmodemTransfer.h"
#include "qtermwidget.h"
#include <QColorDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QMenu>
#include <QStringList>
#include <QTimer>
#include <functional>

class QFileDialog;
class QFocusEvent;
class IPtyProcess;
class QLocalSocket;
class QProgressDialog;
class RemoteFileAccess;
class TerminalCommandCompletion;

class BaseTerminal : public QTermWidget {

    Q_OBJECT

public:
    explicit BaseTerminal(QWidget *parent);
    ~BaseTerminal() override;

    void startLocalShell();
    virtual void connect() = 0;
    virtual void disconnect() = 0;
    bool isConnect() const;
    [[nodiscard]] virtual bool isConnecting() const { return false; }
    bool sendBinaryData(const QByteArray &data);

    // 日志相关方法
    bool isLogging() const;
    QString logFilePath() const;
    QString getSessionName() const;
    void startAutoLogging();
    void populateFileTransferMenu(QMenu *menu);
    void cancelFileTransfers();
    bool prepareZmodemUpload(const QStringList &filePaths);
    bool prepareZmodemDownload(const QString &directoryPath);
    virtual RemoteFileAccess *remoteFileAccess() { return nullptr; }
    [[nodiscard]] virtual QByteArray changeDirectoryCommand(const QByteArray &directory) const;
    [[nodiscard]] virtual bool isFileAccessBusy() const { return false; }
    [[nodiscard]] bool isManualFileTransferBusy() const;

signals:
    void onSessionError(BaseTerminal *terminal);
    void sessionDetached(BaseTerminal *terminal);
    void sessionConnected(BaseTerminal *terminal);
    void loggingStateChanged(bool isLogging);
    void activated(BaseTerminal *terminal);
    void splitRequested(BaseTerminal *terminal, Qt::Orientation orientation);
    void closeSplitRequested(BaseTerminal *terminal);
    void workingDirectoryResolved(const QByteArray &path, const QString &error = {});

protected:
    void startPtyProcess(const QString &program, const QStringList &arguments);
    void onDisplayOutput(const QString &line, const QString &timestamp);
    void onCopyAvailable(bool copyAvailable);
    virtual void receiveBackendData(const QByteArray &data);
    void displayTerminalData(const QByteArray &data);
    virtual void sendUserData(const QByteArray &data);
    virtual void writeToBackend(const QByteArray &data) = 0;
    [[nodiscard]] virtual bool isFileAccessInZmodemPhase() const { return false; }
    virtual QByteArray consumeFileAccessBackendData(const QByteArray &data) { return data; }
    bool beginAutomatedZmodemDownload(
            const QString &directory,
            qint64 maxFileBytes,
            std::function<void(qint64, qint64)> onProgress,
            std::function<void(bool, const QStringList &, const QString &)> onFinished);
    bool beginAutomatedZmodemUpload(
            const QString &filePath,
            std::function<void(qint64, qint64)> onProgress,
            std::function<void(bool, const QStringList &, const QString &)> onFinished);
    void cancelAutomatedZmodem();
    bool isBinarySerial() const;

    void changeEvent(QEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    [[nodiscard]] virtual bool canQueryWorkingDirectory() const { return false; }
    virtual void requestWorkingDirectory() {}
    virtual void addSessionContextActions(QMenu &menu);
    void contextMenuEvent(QContextMenuEvent *event) override;

private slots:
    void onToggleLogging(bool includeBufferedLogs);

private:
#if defined(Q_OS_UNIX)
    void moveToQsession();
    QString qsessionCommand_;
#endif
    void startLogging(const QString &filePath, bool includeBufferedLogs);
    void stopLogging();
    void writeToLog(const QString &line, const QString &timestamp);
    void onZmodemDetected(ZmodemTransfer::Direction direction);
    void onZmodemFileStarted(ZmodemTransfer::Direction direction,
                             const QString &fileName,
                             qint64 size,
                             int fileNumber,
                             int fileCount);
    void onZmodemFileProgress(ZmodemTransfer::Direction direction,
                              const QString &fileName,
                              qint64 transferred,
                              qint64 size);
    void closeZmodemProgress();
    void retranslateZmodemProgress();
    void startXyModemSend(XyModemTransfer::Protocol protocol);
    void startXyModemReceive(XyModemTransfer::Protocol protocol);
    QStringList selectXyModemSendFiles(
            XyModemTransfer::Protocol protocol);
    QString selectXyModemReceiveDestination(
            XyModemTransfer::Protocol protocol);
    bool executeXyModemFileDialog(QFileDialog *dialog);
    void beginPendingXyModemCommand(XyModemCommand command);
    void processPendingXyModemData(const QByteArray &data);
    void startPendingXyModemTransfer();
    void clearPendingXyModemCommand();
    void displayBackendData(const QByteArray &data);
    void handleTerminalOutputFromZmodem(const QByteArray &data);
    void finishAutomatedZmodem(bool ok, const QString &error);
    void onXyModemFileStarted(XyModemTransfer::Protocol protocol,
                              XyModemTransfer::Direction direction,
                              const QString &fileName,
                              qint64 size,
                              int fileNumber,
                              int fileCount);
    void onXyModemFileProgress(XyModemTransfer::Protocol protocol,
                               XyModemTransfer::Direction direction,
                               const QString &fileName,
                               qint64 transferred,
                               qint64 size);
    void closeXyModemProgress();

    // 高亮菜单相关方法
    void buildHighlightMenu(QMenu *parentMenu);
    static QColor generateRandomColor();

protected:
    SessionData sessionData_;
    QFont *font_ = nullptr;
    bool connect_ = false;
    IPtyProcess *localShell_ = nullptr;
#if defined(Q_OS_UNIX)
    QLocalSocket *qsession_ = nullptr;
    qint64 qsessionShellPid_ = 0;
#endif

private:
    // 日志相关成员
    bool logging_ = false;
    QFile *logFile_ = nullptr;
    QString logFilePath_;
    XyModemCommandDetector xyModemCommandDetector_;
    XyModemCommand pendingXyModemCommand_ =
            XyModemCommand::None;
    QTimer pendingXyModemTimer_;
    QByteArray pendingXyModemOutput_;
    QByteArray pendingXyModemProtocolData_;
    bool pendingXyModemDialogScheduled_ = false;
    QFileDialog *xyModemFileDialog_ = nullptr;
    XyModemTransfer *xyModemTransfer_ = nullptr;
    QProgressDialog *xyModemProgress_ = nullptr;
    QString xyModemDirectory_;
    ZmodemTransfer *zmodemTransfer_ = nullptr;
    QProgressDialog *zmodemProgress_ = nullptr;
    ZmodemTransfer::Direction zmodemProgressDirection_ = ZmodemTransfer::Direction::Download;
    QString zmodemProgressFileName_;
    int zmodemProgressFileNumber_ = 0;
    int zmodemProgressFileCount_ = 0;
    QString zmodemProgressRate_;
    QString zmodemProgressRemaining_;
    QElapsedTimer zmodemRateTimer_;
    qint64 zmodemRateTransferred_ = 0;
    QString zmodemDirectory_;
    QStringList pendingZmodemUploadPaths_;
    QString pendingZmodemDownloadDirectory_;
    struct AutomatedZmodemSession {
        bool active = false;
        ZmodemTransfer::Direction direction = ZmodemTransfer::Direction::Download;
        QString downloadDirectory;
        QStringList uploadPaths;
        QStringList receivedFiles;
        qint64 maxFileBytes = -1;
        QString forcedError;
        std::function<void(qint64, qint64)> onProgress;
        std::function<void(bool, const QStringList &, const QString &)> onFinished;
    };
    AutomatedZmodemSession automatedZmodem_;
    TerminalCommandCompletion *commandCompletion_ = nullptr;
    bool processingOutput_ = false;
};

#endif//QSHELL_BASE_TERMINAL_H
