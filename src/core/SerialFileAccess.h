#ifndef QSHELL_SERIAL_FILE_ACCESS_H
#define QSHELL_SERIAL_FILE_ACCESS_H

#include "RemoteFileAccess.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QPointer>
#include <QQueue>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#include <functional>
#include <memory>

class SerialFileAccess : public RemoteFileAccess {
    Q_OBJECT
public:
    static constexpr qint64 maxSerialEditorBytes = 200 * 1024;
    static constexpr qint64 maxSerialTransferBytes = 8 * 1024 * 1024;
    static constexpr qint64 compressionThresholdBytes = 16 * 1024;
    static constexpr qint64 writeCompressionThresholdBytes = 2 * 1024;
    static constexpr qsizetype base64ChunkRawBytes = 576;
    static constexpr qsizetype printfChunkRawBytes = 128;
    static constexpr qsizetype base64StreamLineRawBytes = 192;
    static constexpr qsizetype printfStreamLineRawBytes = 48;

    struct Capabilities {
        bool listingProbed = false;
        bool probed = false;
        QByteArray szCmd;
        QByteArray rzCmd;
        QByteArray base64EncCmd;
        QByteArray base64DecCmd;
        QByteArray odCmd;
        QByteArray catCmd;
        QByteArray printfCmd;
        QByteArray gzipCmd;
        QByteArray gunzipCmd;
        QByteArray sha256Cmd;
        QByteArray statCmd;
        QByteArray readlinkCmd;
        QByteArray wcCmd;
        QByteArray chmodCmd;
        QByteArray mvCmd;
        QByteArray rmCmd;
        QByteArray mkdirCmd;
        QByteArray lsCmd;
        QByteArray sttyCmd;
    };

    enum class RawChannelState {
        Unknown,
        Transparent,
        NotTransparent
    };

    struct Transport {
        QObject *sessionIdentity = nullptr;
        std::function<bool()> isConnected;
        std::function<int()> baudRate;
        std::function<bool()> isManualTransferBusy;
        std::function<void(const QByteArray &)> writeRaw;
        std::function<bool(const QString &directory,
                           qint64 maxFileBytes,
                           std::function<void(qint64, qint64)> onProgress,
                           std::function<void(bool, const QStringList &, const QString &)> onFinished)>
                beginZmodemDownload;
        std::function<bool(const QString &filePath,
                           std::function<void(qint64, qint64)> onProgress,
                           std::function<void(bool, const QStringList &, const QString &)> onFinished)>
                beginZmodemUpload;
        std::function<void()> cancelZmodem;
    };

    explicit SerialFileAccess(Transport transport, QObject *parent = nullptr);
    ~SerialFileAccess() override;

    [[nodiscard]] bool isAvailable() const override;
    [[nodiscard]] QByteArray initialRootPath() const override;
    [[nodiscard]] qint64 maxEditorBytes() const override;
    [[nodiscard]] QObject *sessionIdentity() const override;
    [[nodiscard]] bool supportsFullFileManagement() const override { return true; }

    void listDirectory(quint64 requestId, const QByteArray &path) override;
    quint64 readFile(const QByteArray &path) override;
    quint64 writeFile(const QByteArray &path, const QByteArray &contents) override;
    void cancelRequest(quint64 requestId) override;
    void inspectPath(const QByteArray &path, QObject *context, const InspectCallback &callback) override;
    void createDirectory(const QByteArray &path, QObject *context, const FileOperationCallback &callback) override;
    void createFile(const QByteArray &path, QObject *context, const FileOperationCallback &callback) override;
    void renamePath(const QByteArray &path,
                    const QByteArray &destination,
                    QObject *context,
                    const FileOperationCallback &callback) override;
    void deletePaths(const QList<QByteArray> &paths,
                     QObject *context,
                     const TransferProgressCallback &onProgress,
                     const FileOperationCallback &callback) override;
    void downloadPaths(const QList<RemoteFileTransferItem> &items,
                       QObject *context,
                       const TransferProgressCallback &onProgress,
                       const FileOperationCallback &callback) override;
    void uploadPaths(const QList<RemoteFileTransferItem> &items,
                     QObject *context,
                     const TransferProgressCallback &onProgress,
                     const FileOperationCallback &callback) override;
    void queryWorkingDirectory();

signals:
    void workingDirectoryResolved(const QByteArray &path, const QString &error);

public:

    [[nodiscard]] bool isBusy() const;
    [[nodiscard]] bool isInZmodemPhase() const;
    QByteArray consumeBackendData(const QByteArray &data);
    void notifyConnectionChanged(bool connected);

    [[nodiscard]] Capabilities capabilities() const { return caps_; }
    [[nodiscard]] RawChannelState rawChannelState() const { return rawChannelState_; }
    [[nodiscard]] QString lastReadMethod() const { return lastReadMethod_; }
    [[nodiscard]] QString lastWriteMethod() const { return lastWriteMethod_; }

private:
    class SerialTransferJob;
    using InternalInspectCallback =
            std::function<void(bool exists, const QString &error, const RemoteFileInfo &info)>;
    void inspectPathInternal(const QByteArray &path, QObject *context, const InternalInspectCallback &callback);
    void removeSinglePath(const QByteArray &path, QObject *context, const FileOperationCallback &callback);
    quint64 readFileWithLimit(const QByteArray &path, qint64 maxBytes);
    quint64 enqueueWrite(const QByteArray &path, const QByteArray &contents, bool createNew);

    enum class Operation {
        List,
        QueryWorkingDirectory,
        Read,
        Write,
        Inspect,
        Mkdir,
        CreateFile,
        Rename,
        Remove
    };

    enum class Step {
        Idle,
        ProbeLiveness,
        ProbeCapabilities,
        TestTransparency,
        ListDirectory,
        QueryWorkingDirectory,
        InspectPath,
        ManageSimple,
        ReadStat,
        ReadZmodem,
        ReadBase64,
        ReadOd,
        ReadCat,
        WritePrepare,
        WriteZmodem,
        WriteStreamWaitReady,
        WriteStream,
        WriteChunk,
        WriteGunzip,
        WriteVerifyHash,
        WriteVerifyReadback,
        WriteCommit,
        WriteCleanup
    };

    enum class PayloadMode {
        None,
        Base64,
        Od,
        RawFixed,
        RawDelimited
    };

    enum class ReadMethod {
        None,
        Zmodem,
        Base64,
        Od,
        Cat
    };

    enum class WriteMethod {
        None,
        Zmodem,
        Base64,
        Printf
    };

    enum class RunnerState {
        Inactive,
        WaitStage1,
        WaitStage2Check,
        WaitSend,
        Ready,
        WaitCheck,
        Executing,
        Closing
    };

    enum class PendingFinishKind {
        None,
        List,
        WorkingDirectory,
        File,
        Manage
    };

    struct Request {
        Operation operation = Operation::List;
        quint64 id = 0;
        QByteArray path;
        QByteArray destination;
        QByteArray contents;
        qint64 maxBytes = maxSerialEditorBytes;
        bool createNew = false;
        bool cancelled = false;
        QPointer<QObject> context;
        bool hasContext = false;
        InternalInspectCallback inspectCallback;
        FileOperationCallback manageCallback;
    };

    void enqueueRequest(const Request &request);
    void enqueueSimpleManagement(Operation operation,
                                 const QByteArray &path,
                                 const QByteArray &destination,
                                 QObject *context,
                                 const FileOperationCallback &callback);
    void startNextRequest();
    void runAfterProbe();
    void beginProbeLiveness();
    void beginProbeCapabilities();
    void beginTransparencyTest();
    void beginListDirectory();
    void beginQueryWorkingDirectory();
    void beginInspectPath();
    void beginManageSimple();
    void beginReadStat();
    void beginReadTransfer(ReadMethod method);
    void beginWritePrepare();
    void beginWriteStream();
    void pumpWriteStream();
    void beginWriteTransfer(WriteMethod method);
    void sendNextWriteChunk();
    void beginWriteGunzip();
    void beginWriteVerify();
    void beginWriteVerifyReadback();
    void beginWriteCommit();
    void beginWriteCleanup(RemoteFileError errorCode, const QString &errorMessage);

    void launchRunner();
    void sendStage2();
    void sendCommandToRunner();
    void closeRunner();
    void writePaced(const QByteArray &data, bool conservative = false);
    void pumpTxPace();
    void stopTxPace();
    void completeDeferredFinish();
    void handleRunnerMessage(const QByteArray &message);
    void restartRunnerOrAbort(const QString &errorMessage, bool sendCtrlC = false);

    [[nodiscard]] ReadMethod selectReadMethod(bool allowZmodem, bool allowCat) const;
    [[nodiscard]] WriteMethod selectWriteMethod(bool allowZmodem) const;
    [[nodiscard]] bool canUseStreamingWrite(WriteMethod method) const;
    [[nodiscard]] bool shouldCompressForRead(qint64 originalSize) const;
    [[nodiscard]] bool shouldCompressForWrite(const QByteArray &plain, QByteArray *compressed) const;
    [[nodiscard]] int computeTimeoutMs(qint64 expectedBytes, int minMs, int maxMs = 120000) const;

    void sendCommand(const QByteArray &command, int timeoutMs);
    void generateMarker();
    void resetStepParser();
    void resetWatchdog(int timeoutMs);
    void onStepTimeout();

    void handleLine(const QByteArray &rawLine, QByteArray *passthrough);
    void handleProtocolMessage(const QByteArray &message);
    void handleStepFinished(int exitCode);
    void handleZmodemReadFinished(bool ok, const QStringList &files, const QString &error);
    void handleZmodemWriteFinished(bool ok, const QStringList &files, const QString &error);
    void tryCompleteZmodemRead();
    void tryCompleteZmodemWrite();

    bool appendBase64Line(const QByteArray &line);
    bool appendOdLine(const QByteArray &line);
    void consumeRawBytes(QByteArray *passthrough);
    [[nodiscard]] bool isCommandEchoLine(const QByteArray &trimmedLine) const;

    void finishActiveList(const QList<RemoteFileEntry> &entries, const QString &error);
    void finishActiveWorkingDirectory(const QByteArray &path, const QString &error);
    void finishActiveFile(const QByteArray &data, RemoteFileError errorCode, const QString &errorMessage, bool writable);
    void finishActiveManage(const QString &error);
    void completeManagement(const QString &error);
    void clearActiveState();
    void abortAllRequests(RemoteFileError errorCode, const QString &errorMessage);

    [[nodiscard]] static QByteArray buildAssignPathSnippet(
            const QByteArray &varName,
            const QByteArray &path,
            const QByteArray &printfCmd = QByteArrayLiteral("printf"));
    [[nodiscard]] static QByteArray encodePrintfOctal(const QByteArray &data);
    [[nodiscard]] static QByteArray rawTransparencyVector();
    [[nodiscard]] static bool parseNulDirectoryRecords(const QByteArray &raw, QList<RemoteFileEntry> &entries);
    [[nodiscard]] static bool hasControlOrBackslash(const QByteArray &name);

    Transport transport_;
    Capabilities caps_;
    RawChannelState rawChannelState_ = RawChannelState::Unknown;

    // Directory requests originate in the tree and count upwards from one.
    quint64 nextFileRequestId_ = quint64{1} << 63;
    QQueue<Request> queue_;
    bool hasActive_ = false;
    Request active_;
    Step step_ = Step::Idle;
    Step stepAfterTransparency_ = Step::Idle;

    QTimer timeoutTimer_;
    int currentWatchdogMs_ = 5000;
    QTimer writeStreamTimer_;
    QElapsedTimer writeStreamElapsed_;
    QTimer txPaceTimer_;
    QByteArray txPaceBuffer_;
    qsizetype txPaceOffset_ = 0;
    qsizetype txPaceChunkSize_ = 32;
    QElapsedTimer lastRunnerBye_;
    bool iuclcRecoveryAttempted_ = false;

    // Session subshell runner state (reused across steps & queued requests)
    RunnerState runnerState_ = RunnerState::Inactive;
    QByteArray runnerMarkerA_;
    QByteArray runnerMarkerB_;
    QByteArray runnerMarker_;
    QByteArray prevRunnerMarker_;
    QByteArray stage1Command_;
    QByteArray stage2Command_;
    QByteArrayList sentCommandLines_;
    int runnerStartAttempts_ = 0;
    int commandAttempts_ = 0;
    int stepRetries_ = 0;
    bool runnerPendingCommand_ = false;
    int pendingCommandTimeoutMs_ = 5000;

    // Deferred request completion (waits for runner BYE when queue is empty)
    PendingFinishKind pendingFinishKind_ = PendingFinishKind::None;
    quint64 pendingFinishId_ = 0;
    QList<RemoteFileEntry> pendingFinishEntries_;
    QByteArray pendingFinishData_;
    RemoteFileError pendingFinishErrorCode_ = RemoteFileError::None;
    QString pendingFinishErrorMessage_;
    bool pendingFinishWritable_ = false;
    bool pendingFinishCancelled_ = false;

    // Inspect / simple management step state
    RemoteFileInfo inspectInfo_;
    QByteArray simpleManageResult_;

    // Framing & stream parser state for the current command
    QByteArray markerA_;
    QByteArray markerB_;
    QByteArray marker_;
    QByteArray sentCommand_;
    bool sawStart_ = false;
    PayloadMode payloadMode_ = PayloadMode::None;
    qint64 expectedRawBytes_ = 0;
    qint64 maxPayloadBytes_ = maxSerialEditorBytes;
    bool payloadOverflow_ = false;
    bool payloadCorrupt_ = false;
    bool listUsesGzip_ = false;
    QByteArray rawEndDelimiter_;
    QByteArray lineBuffer_;
    QByteArray base64Remainder_;
    QByteArray payloadBuffer_;

    // Read state
    QByteArray resolvedPath_;
    bool resolvedWritable_ = false;
    qint64 remoteFileSize_ = 0;
    ReadMethod currentReadMethod_ = ReadMethod::None;
    bool readUsesGzip_ = false;
    bool readZmodemFallbackAllowed_ = true;
    bool readVerifyMode_ = false;

    // Write state
    WriteMethod currentWriteMethod_ = WriteMethod::None;
    bool writeUsesGzip_ = false;
    bool writeZmodemFallbackAllowed_ = true;
    QByteArray writeWirePayload_;
    QByteArray writeExpectedSha256_;
    QByteArray remoteMode_;
    QByteArray remoteTempDir_;
    QByteArray remoteStagePath_;
    QByteArray remotePlainPath_;
    qsizetype writeChunkIndex_ = 0;
    qsizetype writeChunkCount_ = 0;
    qsizetype writeBytesSent_ = 0;
    bool writeChunkAcked_ = false;
    bool writeInlineCommit_ = false;
    bool writeCommitInFlight_ = false;
    bool writeStreamFinishedSending_ = false;
    qsizetype writeStreamPayloadOffset_ = 0;
    qint64 writeStreamWireSent_ = 0;
    RemoteFileError pendingCleanupErrorCode_ = RemoteFileError::None;
    QString pendingCleanupErrorMessage_;
    QByteArray verifySizeText_;
    QByteArray verifyShaText_;

    // ZMODEM sub-session state
    std::unique_ptr<QTemporaryDir> zmodemTempDir_;
    bool zmodemStarted_ = false;
    bool zmodemCompleted_ = false;
    bool zmodemOk_ = false;
    QStringList zmodemFiles_;
    QString zmodemError_;
    bool zmodemShellDone_ = false;
    int zmodemShellExitCode_ = -1;

    // Diagnostics / test inspection
    QString lastReadMethod_;
    QString lastWriteMethod_;
};

#endif// QSHELL_SERIAL_FILE_ACCESS_H
