#ifndef QSHELL_SERIAL_FILE_ACCESS_H
#define QSHELL_SERIAL_FILE_ACCESS_H

#include "RemoteFileAccess.h"

#include <QByteArray>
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
    static constexpr qint64 compressionThresholdBytes = 16 * 1024;
    static constexpr qsizetype base64ChunkRawBytes = 576;
    static constexpr qsizetype printfChunkRawBytes = 128;

    struct Capabilities {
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
    [[nodiscard]] bool supportsFullFileManagement() const override { return false; }

    void listDirectory(quint64 requestId, const QByteArray &path) override;
    quint64 readFile(const QByteArray &path) override;
    quint64 writeFile(const QByteArray &path, const QByteArray &contents) override;
    void cancelRequest(quint64 requestId) override;

    [[nodiscard]] bool isBusy() const;
    [[nodiscard]] bool isInZmodemPhase() const;
    QByteArray consumeBackendData(const QByteArray &data);
    void notifyConnectionChanged(bool connected);

    [[nodiscard]] Capabilities capabilities() const { return caps_; }
    [[nodiscard]] RawChannelState rawChannelState() const { return rawChannelState_; }
    [[nodiscard]] QString lastReadMethod() const { return lastReadMethod_; }
    [[nodiscard]] QString lastWriteMethod() const { return lastWriteMethod_; }
    void setTimeoutScaleForTesting(double scale);

private:
    enum class Operation {
        List,
        Read,
        Write
    };

    enum class Step {
        Idle,
        ProbeLiveness,
        ProbeCapabilities,
        TestTransparency,
        ListDirectory,
        ReadStat,
        ReadZmodem,
        ReadBase64,
        ReadOd,
        ReadCat,
        WritePrepare,
        WriteZmodem,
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

    struct Request {
        Operation operation = Operation::List;
        quint64 id = 0;
        QByteArray path;
        QByteArray contents;
    };

    void enqueueRequest(const Request &request);
    void startNextRequest();
    void runAfterProbe();
    void beginProbeLiveness();
    void beginProbeCapabilities();
    void beginTransparencyTest();
    void beginListDirectory();
    void beginReadStat();
    void beginReadTransfer(ReadMethod method);
    void beginWritePrepare();
    void beginWriteTransfer(WriteMethod method);
    void sendNextWriteChunk();
    void beginWriteGunzip();
    void beginWriteVerify();
    void beginWriteVerifyReadback();
    void beginWriteCommit();
    void beginWriteCleanup(RemoteFileError errorCode, const QString &errorMessage);

    [[nodiscard]] ReadMethod selectReadMethod(bool allowZmodem, bool allowCat) const;
    [[nodiscard]] WriteMethod selectWriteMethod(bool allowZmodem) const;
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
    void finishActiveFile(const QByteArray &data, RemoteFileError errorCode, const QString &errorMessage, bool writable);
    void clearActiveState();
    void abortAllRequests(RemoteFileError errorCode, const QString &errorMessage);

    [[nodiscard]] static QByteArray buildAssignPathSnippet(const QByteArray &varName, const QByteArray &path);
    [[nodiscard]] static QByteArray encodePrintfOctal(const QByteArray &data);
    [[nodiscard]] static QByteArray rawTransparencyVector();
    [[nodiscard]] static QList<RemoteFileEntry> parseNulDirectoryRecords(const QByteArray &raw);
    [[nodiscard]] static bool hasControlOrBackslash(const QByteArray &name);

    Transport transport_;
    Capabilities caps_;
    RawChannelState rawChannelState_ = RawChannelState::Unknown;

    quint64 nextFileRequestId_ = 0;
    QQueue<Request> queue_;
    bool hasActive_ = false;
    Request active_;
    Step step_ = Step::Idle;
    Step stepAfterTransparency_ = Step::Idle;

    QTimer timeoutTimer_;
    int currentWatchdogMs_ = 5000;
    double timeoutScale_ = 1.0;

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
