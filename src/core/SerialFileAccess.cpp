#include "SerialFileAccess.h"
#include "GzipCodec.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace {

constexpr int minProbeTimeoutMs = 3000;
constexpr int minCommandTimeoutMs = 5000;
constexpr int minStreamIdleTimeoutMs = 8000;
constexpr int maxStreamIdleTimeoutMs = 60000;
constexpr int cleanupTimeoutMs = 3000;
constexpr qint64 maxDirectoryPayloadBytes = 8 * 1024 * 1024;

QByteArray randomHex(const int byteCount) {
    QByteArray raw(byteCount, '\0');
    for (int i = 0; i < byteCount; ++i) {
        raw[i] = static_cast<char>(QRandomGenerator::global()->bounded(256));
    }
    return raw.toHex();
}

QByteArray commandOrDefault(const QByteArray &cmd, const char *fallback) {
    return cmd.isEmpty() ? QByteArray(fallback) : cmd;
}

QByteArray buildResolveSymlinkSnippet(const SerialFileAccess::Capabilities &caps,
                                      const QByteArray &inVar,
                                      const QByteArray &outVar) {
    QByteArray snippet;
    snippet += outVar + "=\"$" + inVar + "\"; ";
    snippet += "if [ -L \"$" + inVar + "\" ]; then ";
    if (!caps.readlinkCmd.isEmpty()) {
        snippet += "_rl=$(" + caps.readlinkCmd + " -f -- \"$" + inVar + "\" 2>/dev/null; printf x); ";
        snippet += "_rl=${_rl%x}; _rl=${_rl%?}; [ -n \"$_rl\" ] && " + outVar + "=\"$_rl\"; ";
    } else {
        const QByteArray lsCmd = commandOrDefault(caps.lsCmd, "ls");
        snippet += "_i=0; while [ -L \"$" + outVar + "\" ] && [ $_i -lt 40 ]; do ";
        snippet += "_i=$((_i+1)); _ls=$(" + lsCmd + " -ld -- \"$" + outVar + "\" 2>/dev/null); ";
        snippet += R"(_tgt=${_ls#* -> }; [ "$_tgt" = "$_ls" ] && break; )";
        snippet += "case \"$_tgt\" in /*) " + outVar + "=\"$_tgt\";; ";
        snippet += "*) _bd=${" + outVar + "%/*}; [ -z \"$_bd\" ] && _bd=/; " + outVar + "=\"$_bd/$_tgt\";; esac; ";
        snippet += "done; ";
    }
    snippet += "fi";
    return snippet;
}

QByteArray buildFileSizeSnippet(const SerialFileAccess::Capabilities &caps,
                                const QByteArray &pathVar,
                                const QByteArray &outVar) {
    if (!caps.statCmd.isEmpty()) {
        return outVar + "=$(" + caps.statCmd + " -c '%s' -- \"$" + pathVar + "\" 2>/dev/null)";
    }
    const QByteArray wcCmd = commandOrDefault(caps.wcCmd, "wc");
    return outVar + "=$(" + wcCmd + " -c < \"$" + pathVar + "\" 2>/dev/null); set -- $" + outVar + "; " + outVar + "=$1";
}

QByteArray buildFileModeSnippet(const SerialFileAccess::Capabilities &caps,
                                const QByteArray &pathVar,
                                const QByteArray &outVar) {
    if (!caps.statCmd.isEmpty()) {
        return outVar + "=$(" + caps.statCmd + " -c '%a' -- \"$" + pathVar + "\" 2>/dev/null)";
    }
    const QByteArray lsCmd = commandOrDefault(caps.lsCmd, "ls");
    QByteArray s;
    s += "_ls=$(" + lsCmd + " -ld -- \"$" + pathVar + "\" 2>/dev/null); _m=0; ";
    s += "case \"$_ls\" in ?r*) _m=$((_m+400));; esac; ";
    s += "case \"$_ls\" in ??w*) _m=$((_m+200));; esac; ";
    s += "case \"$_ls\" in ???x*) _m=$((_m+100));; ???s*) _m=$((_m+4100));; ???S*) _m=$((_m+4000));; esac; ";
    s += "case \"$_ls\" in ????r*) _m=$((_m+40));; esac; ";
    s += "case \"$_ls\" in ?????w*) _m=$((_m+20));; esac; ";
    s += "case \"$_ls\" in ??????x*) _m=$((_m+10));; ??????s*) _m=$((_m+2010));; ??????S*) _m=$((_m+2000));; esac; ";
    s += "case \"$_ls\" in ???????r*) _m=$((_m+4));; esac; ";
    s += "case \"$_ls\" in ????????w*) _m=$((_m+2));; esac; ";
    s += "case \"$_ls\" in ?????????x*) _m=$((_m+1));; ?????????t*) _m=$((_m+1001));; ?????????T*) _m=$((_m+1000));; esac; ";
    s += outVar + "=$(printf '%04d' \"$_m\")";
    return s;
}

QByteArray buildEmitRealPathSnippet(const SerialFileAccess::Capabilities &caps,
                                    const QByteArray &markerA,
                                    const QByteArray &markerB,
                                    const QByteArray &pathVar) {
    if (!caps.base64EncCmd.isEmpty()) {
        return "_rp=$(printf '%s' \"$" + pathVar + "\" | " + caps.base64EncCmd +
               " 2>/dev/null | while IFS= read -r _l; do printf '%s' \"$_l\"; done); "
               "printf '\\n%s%s:REALB64:%s\\n' '" +
               markerA + "' '" + markerB + "' \"$_rp\"";
    }
    if (!caps.odCmd.isEmpty()) {
        return "_rp=$(printf '%s' \"$" + pathVar + "\" | " + caps.odCmd +
               " 2>/dev/null | while IFS= read -r _l; do printf '%s ' \"$_l\"; done); "
               "printf '\\n%s%s:REALHEX:%s\\n' '" +
               markerA + "' '" + markerB + "' \"$_rp\"";
    }
    return "printf '\\n%s%s:REALRAW:%s\\n' '" + markerA + "' '" + markerB + "' \"$" + pathVar + "\"";
}

bool decodeHexBytes(const QByteArray &text, QByteArray *out) {
    if (out == nullptr) {
        return false;
    }
    QByteArray decoded;
    qsizetype i = 0;
    const qsizetype len = text.size();
    bool sawAny = false;
    while (i < len) {
        while (i < len && (text.at(i) == ' ' || text.at(i) == '\t' || text.at(i) == '\r')) {
            ++i;
        }
        if (i >= len) {
            break;
        }
        if (i + 1 >= len) {
            return false;
        }
        auto hexVal = [](const char ch) -> int {
            if (ch >= '0' && ch <= '9') {
                return ch - '0';
            }
            if (ch >= 'a' && ch <= 'f') {
                return 10 + (ch - 'a');
            }
            if (ch >= 'A' && ch <= 'F') {
                return 10 + (ch - 'A');
            }
            return -1;
        };
        const int hi = hexVal(text.at(i));
        const int lo = hexVal(text.at(i + 1));
        if (hi < 0 || lo < 0) {
            return false;
        }
        i += 2;
        if (i < len && text.at(i) != ' ' && text.at(i) != '\t' && text.at(i) != '\r') {
            return false;
        }
        decoded.append(static_cast<char>((hi << 4) | lo));
        sawAny = true;
    }
    if (!sawAny) {
        return false;
    }
    *out = std::move(decoded);
    return true;
}

bool isBase64Line(const QByteArray &line) {
    if (line.isEmpty()) {
        return false;
    }
    for (const char ch: line) {
        const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                        (ch >= '0' && ch <= '9') || ch == '+' || ch == '/' || ch == '=';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool isValidOctalMode(const QByteArray &mode) {
    if (mode.isEmpty() || mode.size() > 4) {
        return false;
    }
    for (const char ch: mode) {
        if (ch < '0' || ch > '7') {
            return false;
        }
    }
    return true;
}

}// namespace

SerialFileAccess::SerialFileAccess(Transport transport, QObject *parent)
    : RemoteFileAccess(parent),
      transport_(std::move(transport)) {
    timeoutTimer_.setSingleShot(true);
    connect(&timeoutTimer_, &QTimer::timeout, this, &SerialFileAccess::onStepTimeout);
}

SerialFileAccess::~SerialFileAccess() {
    timeoutTimer_.stop();
    if (transport_.cancelZmodem) {
        transport_.cancelZmodem();
    }
    zmodemTempDir_.reset();
}

bool SerialFileAccess::isAvailable() const {
    return transport_.isConnected && transport_.isConnected();
}

QByteArray SerialFileAccess::initialRootPath() const {
    return QByteArrayLiteral("/");
}

qint64 SerialFileAccess::maxEditorBytes() const {
    return maxSerialEditorBytes;
}

QObject *SerialFileAccess::sessionIdentity() const {
    return transport_.sessionIdentity;
}

bool SerialFileAccess::isBusy() const {
    return hasActive_;
}

bool SerialFileAccess::isInZmodemPhase() const {
    return hasActive_ && (step_ == Step::ReadZmodem || step_ == Step::WriteZmodem);
}

void SerialFileAccess::setTimeoutScaleForTesting(const double scale) {
    timeoutScale_ = std::max(0.01, scale);
}

void SerialFileAccess::listDirectory(const quint64 requestId, const QByteArray &path) {
    if (!isAvailable()) {
        emit directoryListed(requestId, {}, tr("Serial port is disconnected."));
        return;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        emit directoryListed(requestId, {}, tr("Serial port is busy with another transfer."));
        return;
    }
    Request request;
    request.operation = Operation::List;
    request.id = requestId;
    request.path = path.isEmpty() ? QByteArrayLiteral("/") : path;
    enqueueRequest(request);
}

quint64 SerialFileAccess::readFile(const QByteArray &path) {
    const quint64 id = ++nextFileRequestId_;
    if (!isAvailable()) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::Disconnected,
                                 tr("Serial port is disconnected."), false);
        });
        return id;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::Busy,
                                 tr("Serial port is busy with another transfer."), false);
        });
        return id;
    }
    Request request;
    request.operation = Operation::Read;
    request.id = id;
    request.path = path;
    enqueueRequest(request);
    return id;
}

quint64 SerialFileAccess::writeFile(const QByteArray &path, const QByteArray &contents) {
    const quint64 id = ++nextFileRequestId_;
    if (!isAvailable()) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::Disconnected,
                                 tr("Serial port is disconnected."), false);
        });
        return id;
    }
    if (contents.size() > maxSerialEditorBytes) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::FileTooLarge, {}, false);
        });
        return id;
    }
    if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
        QTimer::singleShot(0, this, [this, id]() {
            emit fileTransferred(id, {}, RemoteFileError::Busy,
                                 tr("Serial port is busy with another transfer."), false);
        });
        return id;
    }
    Request request;
    request.operation = Operation::Write;
    request.id = id;
    request.path = path;
    request.contents = contents;
    enqueueRequest(request);
    return id;
}

void SerialFileAccess::cancelRequest(const quint64 requestId) {
    for (qsizetype i = 0; i < queue_.size(); ++i) {
        if (queue_.at(i).id == requestId) {
            queue_.removeAt(i);
            return;
        }
    }
    if (hasActive_ && active_.id == requestId) {
        if (step_ == Step::WriteCommit) {
            return;
        }
        clearActiveState();
        QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
    }
}

void SerialFileAccess::notifyConnectionChanged(const bool connected) {
    if (!connected) {
        caps_ = Capabilities{};
        rawChannelState_ = RawChannelState::Unknown;
        if (hasActive_ && step_ == Step::WriteCommit) {
            const quint64 commitId = active_.id;
            clearActiveState();
            emit fileTransferred(commitId, {}, RemoteFileError::UnconfirmedSave,
                                 tr("Save result unconfirmed; please reopen the file to verify."), true);
        }
        abortAllRequests(RemoteFileError::Disconnected, tr("Serial port disconnected."));
    }
    emit availabilityChanged();
}

void SerialFileAccess::enqueueRequest(const Request &request) {
    queue_.enqueue(request);
    if (!hasActive_) {
        startNextRequest();
    }
}

void SerialFileAccess::startNextRequest() {
    while (!hasActive_ && !queue_.isEmpty()) {
        if (!isAvailable()) {
            abortAllRequests(RemoteFileError::Disconnected, tr("Serial port is disconnected."));
            return;
        }
        if (transport_.isManualTransferBusy && transport_.isManualTransferBusy()) {
            const Request req = queue_.dequeue();
            if (req.operation == Operation::List) {
                emit directoryListed(req.id, {}, tr("Serial port is busy with another transfer."));
            } else {
                emit fileTransferred(req.id, {}, RemoteFileError::Busy,
                                     tr("Serial port is busy with another transfer."), false);
            }
            continue;
        }

        active_ = queue_.dequeue();
        hasActive_ = true;
        resolvedPath_.clear();
        resolvedWritable_ = false;
        remoteFileSize_ = 0;
        currentReadMethod_ = ReadMethod::None;
        readUsesGzip_ = false;
        readZmodemFallbackAllowed_ = true;
        readVerifyMode_ = false;
        currentWriteMethod_ = WriteMethod::None;
        writeUsesGzip_ = false;
        writeZmodemFallbackAllowed_ = true;
        writeWirePayload_.clear();
        writeExpectedSha256_.clear();
        remoteMode_.clear();
        remoteTempDir_.clear();
        remoteStagePath_.clear();
        remotePlainPath_.clear();
        writeChunkIndex_ = 0;
        writeChunkCount_ = 0;
        writeBytesSent_ = 0;
        writeChunkAcked_ = false;
        pendingCleanupErrorCode_ = RemoteFileError::None;
        pendingCleanupErrorMessage_.clear();
        verifySizeText_.clear();
        verifyShaText_.clear();

        if (!caps_.probed) {
            beginProbeLiveness();
        } else {
            runAfterProbe();
        }
        return;
    }
}

void SerialFileAccess::runAfterProbe() {
    if (!hasActive_) {
        return;
    }
    switch (active_.operation) {
        case Operation::List:
            beginListDirectory();
            break;
        case Operation::Read:
            beginReadStat();
            break;
        case Operation::Write:
            beginWritePrepare();
            break;
    }
}

int SerialFileAccess::computeTimeoutMs(const qint64 expectedBytes, const int minMs, const int maxMs) const {
    const int baud = (transport_.baudRate && transport_.baudRate() > 0) ? transport_.baudRate() : 115200;
    const double bytesPerSec = std::max(30.0, static_cast<double>(baud) / 10.0);
    const double transferMs = (static_cast<double>(std::max<qint64>(0, expectedBytes)) * 1000.0) / bytesPerSec;
    const auto rawMs = static_cast<qint64>(std::ceil(static_cast<double>(minMs) + transferMs * 4.0));
    const int bounded = static_cast<int>(std::clamp<qint64>(rawMs, minMs, maxMs));
    return std::max(100, static_cast<int>(std::lround(static_cast<double>(bounded) * timeoutScale_)));
}

void SerialFileAccess::generateMarker() {
    markerA_ = QByteArrayLiteral("QS") + randomHex(4);
    markerB_ = randomHex(4);
    marker_ = markerA_ + markerB_;
}

void SerialFileAccess::resetStepParser() {
    sawStart_ = false;
    payloadMode_ = PayloadMode::None;
    expectedRawBytes_ = 0;
    payloadOverflow_ = false;
    payloadCorrupt_ = false;
    rawEndDelimiter_.clear();
    lineBuffer_.clear();
    base64Remainder_.clear();
    payloadBuffer_.clear();
}

void SerialFileAccess::resetWatchdog(const int timeoutMs) {
    currentWatchdogMs_ = timeoutMs;
    timeoutTimer_.start(timeoutMs);
}

void SerialFileAccess::sendCommand(const QByteArray &command, const int timeoutMs) {
    sentCommand_ = command;
    resetWatchdog(timeoutMs);
    if (transport_.writeRaw) {
        transport_.writeRaw(command + '\n');
    }
}

void SerialFileAccess::beginProbeLiveness() {
    step_ = Step::ProbeLiveness;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Probing device shell…"), -1, -1);
    const QByteArray cmd = " printf '\\n%s%s:OK\\n' '" + markerA_ + "' '" + markerB_ + "'";
    sendCommand(cmd, computeTimeoutMs(256, minProbeTimeoutMs, 20000));
}

void SerialFileAccess::beginProbeCapabilities() {
    step_ = Step::ProbeCapabilities;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Detecting device capabilities…"), -1, -1);

    // Compact POSIX/BusyBox capability probe inside a subshell (< 1800 bytes to stay well below TTY MAX_CANON).
    const QByteArray gzVector =
            R"(\0037\0213\0010\0000\0000\0000\0000\0000\0002\0003\0313\0310\0004\0000\0254\0052\0223\0330\0002\0000\0000\0000)";
    QByteArray cmd = " (_a='" + markerA_ + "'; _b='" + markerB_ +
                     R"sh('; _o(){ printf '%s%s:%s\n' "$_a" "$_b" "$1"; }; printf '\n'; _o START; )sh";
    cmd += "_bb=0; command -v busybox >/dev/null 2>&1 && _bb=1; ";
    cmd += R"sh(_f(){ if command -v "$1" >/dev/null 2>&1; then printf '%s' "$1"; elif [ $_bb = 1 ] && busybox "$1" --help >/dev/null 2>&1; then printf 'busybox %s' "$1"; fi; }; )sh";
    cmd += R"sh(for _k in sz rz cat wc mv rm chmod mkdir ls; do _o "CAP:$_k=$(_f $_k)"; done; )sh";
    cmd += R"sh(_v=''; for _c in base64 'busybox base64'; do case "$(printf hi|$_c 2>/dev/null)" in *aGk=*) _v=$_c; break;; esac; done; _o "CAP:b64e=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in 'base64 -d' 'busybox base64 -d'; do case "$(printf 'aGk=\n'|$_c 2>/dev/null)" in hi) _v=$_c; break;; esac; done; _o "CAP:b64d=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in 'od -A n -v -t x1' 'busybox od -A n -v -t x1'; do case "$(printf AB|$_c 2>/dev/null)" in *41*42*) _v=$_c; break;; esac; done; _o "CAP:od=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in printf 'busybox printf'; do case "$($_c '%b' '\0101\0102' 2>/dev/null)" in AB) _v=$_c; break;; esac; done; _o "CAP:pf=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in 'gzip -c' 'busybox gzip -c'; do if printf hi|$_c >/dev/null 2>&1; then _v=$_c; break; fi; done; _o "CAP:gzc=$_v"; )sh";
    cmd += "_g='" + gzVector +
           R"sh('; _v=''; for _c in gunzip 'gzip -d' 'busybox gunzip' 'busybox gzip -d'; do case "$(printf '%b' "$_g"|$_c 2>/dev/null)" in hi) _v=$_c; break;; esac; done; _o "CAP:gzd=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in sha256sum 'busybox sha256sum'; do case "$(printf hi|$_c 2>/dev/null)" in 8f434346648f6b96*) _v=$_c; break;; esac; done; _o "CAP:sha=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in stat 'busybox stat'; do $_c -c '%s %a' / >/dev/null 2>&1 && { _v=$_c; break; }; done; _o "CAP:stat=$_v"; )sh";
    cmd += R"sh(_v=''; for _c in readlink 'busybox readlink'; do $_c -f / >/dev/null 2>&1 && { _v=$_c; break; }; done; _o "CAP:rl=$_v"; )sh";
    cmd += "_o END:0)";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 512, minCommandTimeoutMs, 30000));
}

void SerialFileAccess::beginTransparencyTest() {
    step_ = Step::TestTransparency;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Testing raw serial channel transparency…"), -1, -1);

    const QByteArray vector = rawTransparencyVector();
    const QByteArray pfCmd = commandOrDefault(caps_.printfCmd, "printf");
    QByteArray cmd = R"( (printf '\n%s%s:START\n%s%s:RAW:%d\n' ')" + markerA_ + "' '" + markerB_ +
                     "' '" + markerA_ + "' '" + markerB_ + "' " + QByteArray::number(vector.size()) + "; ";
    cmd += pfCmd + " '%b' '" + encodePrintfOctal(vector) + "'; ";
    cmd += "printf '\\n%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";

    maxPayloadBytes_ = vector.size() + 64;
    sendCommand(cmd, computeTimeoutMs(cmd.size() + vector.size() + 128, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::beginListDirectory() {
    if (caps_.base64EncCmd.isEmpty() && caps_.odCmd.isEmpty()) {
        if (rawChannelState_ == RawChannelState::Unknown) {
            stepAfterTransparency_ = Step::ListDirectory;
            beginTransparencyTest();
            return;
        }
        if (rawChannelState_ == RawChannelState::NotTransparent) {
            finishActiveList({}, tr("Cannot list directory losslessly: raw serial channel alters bytes and neither base64 nor od is available."));
            return;
        }
    }

    step_ = Step::ListDirectory;
    resetStepParser();
    generateMarker();
    maxPayloadBytes_ = maxDirectoryPayloadBytes;
    emit requestProgress(active_.id, tr("Listing directory…"), -1, -1);

    QByteArray encoder;
    bool rawMode = false;
    if (!caps_.base64EncCmd.isEmpty()) {
        encoder = caps_.base64EncCmd;
    } else if (!caps_.odCmd.isEmpty()) {
        encoder = caps_.odCmd;
    } else {
        rawMode = true;
    }

    QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_d"), active_.path) + "; ";
    cmd += R"(if [ ! -e "$_d" ]; then printf '%s%s:ERR:ENOENT\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ ! -d "$_d" ]; then printf '%s%s:ERR:ENOTDIR\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ ! -r "$_d" ] || [ ! -x "$_d" ]; then printf '%s%s:ERR:EACCES\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += "else ";
    if (rawMode) {
        cmd += "printf '%s%s:RAWDELIM\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    } else if (!caps_.base64EncCmd.isEmpty()) {
        cmd += "printf '%s%s:DATA:b64\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    } else {
        cmd += "printf '%s%s:DATA:od\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    }
    cmd += R"({ _p="$_d"; [ "$_p" = "/" ] && _p=""; )";
    cmd += R"(for _e in "$_p"/* "$_p"/.*; do )";
    cmd += R"(_n=${_e#"$_p"/}; )";
    cmd += R"(case "$_n" in .|..) continue;; esac; )";
    cmd += R"([ ! -e "$_e" ] && [ ! -L "$_e" ] && continue; )";
    cmd += R"(if [ -d "$_e" ]; then _t=D; else _t=F; fi; )";
    cmd += R"(printf '%s%s\0' "$_t" "$_n"; done; })";
    if (!rawMode) {
        cmd += " | " + encoder;
    }
    if (rawMode) {
        cmd += "; printf '\\n%s%s:RAWEND\\n' '" + markerA_ + "' '" + markerB_ + "'";
    }
    cmd += "; fi; ";
    cmd += "printf '\\n%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
}

void SerialFileAccess::beginReadStat() {
    step_ = Step::ReadStat;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Checking file metadata…"), -1, -1);

    QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_p"), active_.path) + "; ";
    cmd += buildResolveSymlinkSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_real")) + "; ";
    cmd += R"(if [ ! -e "$_real" ]; then printf '%s%s:STAT:TYPE=missing\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ -d "$_real" ]; then printf '%s%s:STAT:TYPE=dir\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ -p "$_real" ]; then printf '%s%s:STAT:TYPE=fifo\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ -S "$_real" ]; then printf '%s%s:STAT:TYPE=socket\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ -b "$_real" ]; then printf '%s%s:STAT:TYPE=block\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ -c "$_real" ]; then printf '%s%s:STAT:TYPE=char\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += "elif [ -f \"$_real\" ]; then ";
    cmd += "_r=0; [ -r \"$_real\" ] && _r=1; ";
    cmd += "_w=0; [ -w \"$_real\" ] && _w=1; ";
    cmd += buildFileSizeSnippet(caps_, QByteArrayLiteral("_real"), QByteArrayLiteral("_sz")) + "; ";
    cmd += "printf '%s%s:STAT:TYPE=file:R=%s:W=%s:SIZE=%s\\n' '" + markerA_ + "' '" + markerB_ + R"(' "$_r" "$_w" "$_sz"; )";
    cmd += "if [ -L \"$_p\" ]; then " + buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
    cmd += "else printf '%s%s:STAT:TYPE=other\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
    cmd += "printf '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

SerialFileAccess::ReadMethod SerialFileAccess::selectReadMethod(const bool allowZmodem, const bool allowCat) const {
    if (allowZmodem && !caps_.szCmd.isEmpty() && transport_.beginZmodemDownload) {
        return ReadMethod::Zmodem;
    }
    if (!caps_.base64EncCmd.isEmpty()) {
        return ReadMethod::Base64;
    }
    if (!caps_.odCmd.isEmpty()) {
        return ReadMethod::Od;
    }
    if (allowCat && !caps_.catCmd.isEmpty()) {
        return ReadMethod::Cat;
    }
    return ReadMethod::None;
}

SerialFileAccess::WriteMethod SerialFileAccess::selectWriteMethod(const bool allowZmodem) const {
    if (allowZmodem && !caps_.rzCmd.isEmpty() && transport_.beginZmodemUpload) {
        return WriteMethod::Zmodem;
    }
    if (!caps_.base64DecCmd.isEmpty()) {
        return WriteMethod::Base64;
    }
    if (!caps_.printfCmd.isEmpty()) {
        return WriteMethod::Printf;
    }
    return WriteMethod::None;
}

bool SerialFileAccess::shouldCompressForRead(const qint64 originalSize) const {
    return !readVerifyMode_ && originalSize >= compressionThresholdBytes &&
           GzipCodec::isAvailable() && !caps_.gzipCmd.isEmpty();
}

bool SerialFileAccess::shouldCompressForWrite(const QByteArray &plain, QByteArray *compressed) const {
    if (plain.size() < compressionThresholdBytes || !GzipCodec::isAvailable() || caps_.gunzipCmd.isEmpty()) {
        return false;
    }
    QByteArray gz;
    if (!GzipCodec::compress(plain, &gz)) {
        return false;
    }
    if (gz.size() >= plain.size()) {
        return false;
    }
    if (compressed != nullptr) {
        *compressed = std::move(gz);
    }
    return true;
}

void SerialFileAccess::beginReadTransfer(const ReadMethod requestedMethod) {
    ReadMethod method = requestedMethod;
    const QByteArray targetPath = readVerifyMode_ ? remotePlainPath_ : resolvedPath_;
    const qint64 origSize = readVerifyMode_ ? static_cast<qint64>(active_.contents.size()) : remoteFileSize_;
    const bool tryGzip = shouldCompressForRead(origSize);
    const QString stagePrefix = readVerifyMode_ ? tr("Verifying…") : tr("Loading…");

    if (method == ReadMethod::Zmodem) {
        // Avoid ZMODEM filename edge cases for control chars/backslashes unless compressed into a temp ASCII file.
        const qsizetype slashPos = targetPath.lastIndexOf('/');
        const QByteArray baseName = slashPos >= 0 ? targetPath.mid(slashPos + 1) : targetPath;
        bool useZmodem = tryGzip || !hasControlOrBackslash(baseName);
        if (useZmodem) {
            zmodemTempDir_ = std::make_unique<QTemporaryDir>();
            if (!zmodemTempDir_->isValid()) {
                zmodemTempDir_.reset();
                useZmodem = false;
            }
        }
        if (useZmodem) {
            zmodemStarted_ = false;
            zmodemCompleted_ = false;
            zmodemOk_ = false;
            zmodemFiles_.clear();
            zmodemError_.clear();
            zmodemShellDone_ = false;
            zmodemShellExitCode_ = -1;

            const bool started = transport_.beginZmodemDownload(
                    zmodemTempDir_->path(),
                    maxSerialEditorBytes,
                    [this, stagePrefix](const qint64 transferred, const qint64 total) {
                        if (!hasActive_ || step_ != Step::ReadZmodem) {
                            return;
                        }
                        zmodemStarted_ = true;
                        resetWatchdog(computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
                        emit requestProgress(active_.id, stagePrefix, transferred, total);
                    },
                    [this](const bool ok, const QStringList &files, const QString &error) {
                        handleZmodemReadFinished(ok, files, error);
                    });
            if (!started) {
                zmodemTempDir_.reset();
                useZmodem = false;
            }
        }
        if (useZmodem) {
            currentReadMethod_ = ReadMethod::Zmodem;
            readUsesGzip_ = false;
            resetStepParser();
            generateMarker();
            maxPayloadBytes_ = maxSerialEditorBytes;
            step_ = Step::ReadZmodem;
            emit requestProgress(active_.id, stagePrefix, 0, origSize);
            const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
            QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
            cmd += buildAssignPathSnippet(QByteArrayLiteral("_r"), targetPath) + "; _rc=1; _sent=0; ";
            if (tryGzip) {
                const QByteArray gzTmp = QByteArrayLiteral("/tmp/.qshell_gz_") + randomHex(6);
                cmd += "_gz='" + gzTmp + "'; ";
                cmd += "if " + caps_.gzipCmd + R"( < "$_r" > "$_gz" 2>/dev/null; then )";
                cmd += buildFileSizeSnippet(caps_, QByteArrayLiteral("_gz"), QByteArrayLiteral("_gs")) + "; ";
                cmd += R"(if [ -n "$_gs" ] && [ "$_gs" -lt )" + QByteArray::number(origSize) + " ]; then ";
                cmd += "printf '%s%s:ZMODE:gzip:%s\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_gs\"; ";
                cmd += caps_.szCmd + " -b -e \"$_gz\" 2>/dev/null; _rc=$?; ";
                cmd += rmCmd + " -f -- \"$_gz\" 2>/dev/null; _sent=1; ";
                cmd += "else " + rmCmd + " -f -- \"$_gz\" 2>/dev/null; fi; fi; ";
            }
            cmd += "if [ \"$_sent\" = 0 ]; then ";
            cmd += "printf '%s%s:ZMODE:raw:" + QByteArray::number(origSize) + "\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
            cmd += caps_.szCmd + " -b -e \"$_r\" 2>/dev/null; _rc=$?; fi; ";
            cmd += "printf '\\n%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";

            sendCommand(cmd, computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
            return;
        }
        method = selectReadMethod(false, true);
    }

    if (method == ReadMethod::None) {
        const QString error = tr("No supported file read tool is available on the device.");
        if (readVerifyMode_) {
            beginWriteCleanup(RemoteFileError::Other, tr("Cannot verify uploaded file before replacing target; save aborted."));
        } else {
            finishActiveFile({}, RemoteFileError::Other, error, resolvedWritable_);
        }
        return;
    }

    if (method == ReadMethod::Cat) {
        if (rawChannelState_ == RawChannelState::Unknown) {
            stepAfterTransparency_ = Step::ReadCat;
            beginTransparencyTest();
            return;
        }
        if (rawChannelState_ == RawChannelState::NotTransparent) {
            if (readVerifyMode_) {
                beginWriteCleanup(RemoteFileError::Other, tr("Cannot verify uploaded file before replacing target; save aborted."));
            } else {
                finishActiveFile({}, RemoteFileError::Other,
                                 tr("Cannot read file losslessly: the serial channel alters raw bytes (such as newline conversion) and neither sz, base64, nor od is available."),
                                 resolvedWritable_);
            }
            return;
        }
    }

    currentReadMethod_ = method;
    readUsesGzip_ = false;
    resetStepParser();
    generateMarker();
    maxPayloadBytes_ = maxSerialEditorBytes;

    const QByteArray wcCmd = commandOrDefault(caps_.wcCmd, "wc");
    QByteArray encoder;
    QByteArray dataTag;
    if (method == ReadMethod::Base64) {
        step_ = Step::ReadBase64;
        encoder = caps_.base64EncCmd;
        dataTag = QByteArrayLiteral("b64");
    } else if (method == ReadMethod::Od) {
        step_ = Step::ReadOd;
        encoder = caps_.odCmd;
        dataTag = QByteArrayLiteral("od");
    } else {
        step_ = Step::ReadCat;
        encoder = caps_.catCmd;
        dataTag = QByteArrayLiteral("raw");
    }

    emit requestProgress(active_.id, stagePrefix, 0, origSize);

    QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_r"), targetPath) + "; _rc=0; ";
    if (tryGzip) {
        cmd += "_gs=$(" + caps_.gzipCmd + " < \"$_r\" 2>/dev/null | " + wcCmd + " -c); set -- $_gs; _gs=$1; ";
        cmd += R"(if [ -n "$_gs" ] && [ "$_gs" -lt )" + QByteArray::number(origSize) + " ]; then ";
        if (method == ReadMethod::Cat) {
            cmd += "printf '%s%s:MODE:gzip:%s\\n%s%s:RAW:%s\\n' '" + markerA_ + "' '" + markerB_ +
                   "' \"$_gs\" '" + markerA_ + "' '" + markerB_ + "' \"$_gs\"; ";
            cmd += caps_.gzipCmd + " < \"$_r\" 2>/dev/null; _rc=$?; ";
        } else {
            cmd += "printf '%s%s:MODE:gzip:%s\\n%s%s:DATA:" + dataTag + "\\n' '" + markerA_ + "' '" + markerB_ +
                   "' \"$_gs\" '" + markerA_ + "' '" + markerB_ + "'; ";
            cmd += caps_.gzipCmd + " < \"$_r\" 2>/dev/null | " + encoder + "; _rc=$?; ";
        }
        cmd += "else ";
    }
    if (method == ReadMethod::Cat) {
        cmd += "printf '%s%s:MODE:raw:" + QByteArray::number(origSize) + "\\n%s%s:RAW:" +
               QByteArray::number(origSize) + "\\n' '" + markerA_ + "' '" + markerB_ +
               "' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += encoder + " < \"$_r\"; _rc=$?; ";
    } else {
        cmd += "printf '%s%s:MODE:raw:" + QByteArray::number(origSize) + "\\n%s%s:DATA:" + dataTag + "\\n' '" +
               markerA_ + "' '" + markerB_ + "' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += encoder + " < \"$_r\"; _rc=$?; ";
    }
    if (tryGzip) {
        cmd += "fi; ";
    }
    cmd += "printf '\\n%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";

    sendCommand(cmd, computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
}

void SerialFileAccess::beginWritePrepare() {
    currentWriteMethod_ = selectWriteMethod(writeZmodemFallbackAllowed_);
    if (currentWriteMethod_ == WriteMethod::None) {
        finishActiveFile({}, RemoteFileError::Other,
                         tr("No supported file write tool is available on the device."), true);
        return;
    }

    writeExpectedSha256_ = QCryptographicHash::hash(active_.contents, QCryptographicHash::Sha256).toHex();
    QByteArray compressed;
    if (shouldCompressForWrite(active_.contents, &compressed)) {
        writeUsesGzip_ = true;
        writeWirePayload_ = std::move(compressed);
    } else {
        writeUsesGzip_ = false;
        writeWirePayload_ = active_.contents;
    }

    step_ = Step::WritePrepare;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Preparing to save…"), -1, -1);

    const QByteArray randSuffix = randomHex(6);
    const QByteArray mkdirCmd = commandOrDefault(caps_.mkdirCmd, "mkdir");
    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");

    QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_p"), active_.path) + "; ";
    cmd += buildResolveSymlinkSnippet(caps_, QByteArrayLiteral("_p"), QByteArrayLiteral("_real")) + "; ";
    cmd += R"(if [ ! -e "$_real" ]; then printf '%s%s:PREP:ERR:ENOENT\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ ! -f "$_real" ]; then printf '%s%s:PREP:ERR:NOTREG\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += R"(elif [ ! -w "$_real" ]; then printf '%s%s:PREP:ERR:EACCES\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += "else ";
    cmd += buildFileModeSnippet(caps_, QByteArrayLiteral("_real"), QByteArrayLiteral("_mode")) + "; ";
    cmd += "_dir=${_real%/*}; [ -z \"$_dir\" ] && _dir=/; ";
    cmd += R"(_base="$_dir"; [ "$_base" = "/" ] && _base=''; )";

    const QByteArray stageSuffix = QByteArrayLiteral(".qshell_tmp_") + randSuffix;
    const QByteArray plainSuffix = QByteArrayLiteral(".qshell_out_") + randSuffix;
    const QByteArray rzDirSuffix = QByteArrayLiteral(".qshell_rz_") + randSuffix;

    if (currentWriteMethod_ == WriteMethod::Zmodem) {
        cmd += "_rzd=\"$_base/" + rzDirSuffix + "\"; ";
        cmd += "_out=\"$_base/" + plainSuffix + "\"; ";
        cmd += "if " + mkdirCmd + " -m 700 -- \"$_rzd\" 2>/dev/null; then ";
        if (writeUsesGzip_) {
            cmd += "if (: > \"$_out\") 2>/dev/null; then ";
            cmd += "printf '%s%s:PREP:OK:%s:" + rzDirSuffix + ":" + plainSuffix + "\\n' '" +
                   markerA_ + "' '" + markerB_ + "' \"$_mode\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
            cmd += "else " + rmCmd + " -rf -- \"$_rzd\" 2>/dev/null; ";
            cmd += "printf '%s%s:PREP:ERR:ETMP\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
        } else {
            cmd += "printf '%s%s:PREP:OK:%s:" + rzDirSuffix + ":\\n' '" +
                   markerA_ + "' '" + markerB_ + "' \"$_mode\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
        }
        cmd += "else printf '%s%s:PREP:ERR:ETMP\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
    } else {
        cmd += "_stg=\"$_base/" + stageSuffix + "\"; ";
        cmd += "_out=\"$_base/" + plainSuffix + "\"; ";
        cmd += "if (: > \"$_stg\") 2>/dev/null; then ";
        if (writeUsesGzip_) {
            cmd += "if (: > \"$_out\") 2>/dev/null; then ";
            cmd += "printf '%s%s:PREP:OK:%s:" + stageSuffix + ":" + plainSuffix + "\\n' '" +
                   markerA_ + "' '" + markerB_ + "' \"$_mode\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
            cmd += "else " + rmCmd + " -f -- \"$_stg\" 2>/dev/null; ";
            cmd += "printf '%s%s:PREP:ERR:ETMP\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
        } else {
            cmd += "printf '%s%s:PREP:OK:%s:" + stageSuffix + ":\\n' '" +
                   markerA_ + "' '" + markerB_ + "' \"$_mode\"; ";
            cmd += "if [ -L \"$_p\" ]; then " +
                   buildEmitRealPathSnippet(caps_, markerA_, markerB_, QByteArrayLiteral("_real")) + "; fi; ";
        }
        cmd += "else printf '%s%s:PREP:ERR:ETMP\\n' '" + markerA_ + "' '" + markerB_ + "'; fi; ";
    }

    cmd += "fi; printf '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";
    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::beginWriteTransfer(const WriteMethod method) {
    currentWriteMethod_ = method;
    const QString gzipSuffix = writeUsesGzip_ ? QStringLiteral("+gzip") : QString();

    if (method == WriteMethod::Zmodem) {
        lastWriteMethod_ = QStringLiteral("zmodem") + gzipSuffix;
        zmodemTempDir_ = std::make_unique<QTemporaryDir>();
        if (!zmodemTempDir_->isValid()) {
            zmodemTempDir_.reset();
            writeZmodemFallbackAllowed_ = false;
            beginWriteCleanup(RemoteFileError::Other, tr("Cannot create local temporary directory."));
            return;
        }
        const QString uploadName = writeUsesGzip_ ? QStringLiteral("payload.gz") : QStringLiteral("payload.bin");
        const QString localPath = zmodemTempDir_->filePath(uploadName);
        QFile localFile(localPath);
        if (!localFile.open(QIODevice::WriteOnly) ||
            localFile.write(writeWirePayload_) != writeWirePayload_.size() ||
            !localFile.flush()) {
            zmodemTempDir_.reset();
            beginWriteCleanup(RemoteFileError::Other, tr("Cannot write temporary upload file."));
            return;
        }
        localFile.close();

        zmodemStarted_ = false;
        zmodemCompleted_ = false;
        zmodemOk_ = false;
        zmodemFiles_.clear();
        zmodemError_.clear();
        zmodemShellDone_ = false;
        zmodemShellExitCode_ = -1;

        const bool started = transport_.beginZmodemUpload(
                localPath,
                [this](const qint64 transferred, const qint64 total) {
                    if (!hasActive_ || step_ != Step::WriteZmodem) {
                        return;
                    }
                    zmodemStarted_ = true;
                    resetWatchdog(computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
                    emit requestProgress(active_.id, tr("Saving…"), transferred, total);
                },
                [this](const bool ok, const QStringList &files, const QString &error) {
                    handleZmodemWriteFinished(ok, files, error);
                });
        if (!started) {
            zmodemTempDir_.reset();
            writeZmodemFallbackAllowed_ = false;
            QTimer::singleShot(0, this, &SerialFileAccess::beginWritePrepare);
            return;
        }

        step_ = Step::WriteZmodem;
        resetStepParser();
        generateMarker();
        emit requestProgress(active_.id, tr("Saving…"), 0, writeWirePayload_.size());

        QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_d"), remoteTempDir_) + "; ";
        cmd += "cd -- \"$_d\" && " + caps_.rzCmd + " -b -e -y 2>/dev/null; _rc=$?; ";
        cmd += "printf '\\n%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";
        sendCommand(cmd, computeTimeoutMs(4096, minStreamIdleTimeoutMs, maxStreamIdleTimeoutMs));
        return;
    }

    lastWriteMethod_ = (method == WriteMethod::Base64 ? QStringLiteral("base64") : QStringLiteral("printf")) + gzipSuffix;
    const qsizetype chunkRawSize = method == WriteMethod::Base64 ? base64ChunkRawBytes : printfChunkRawBytes;
    writeChunkIndex_ = 0;
    writeBytesSent_ = 0;
    writeChunkCount_ = writeWirePayload_.isEmpty()
                               ? 0
                               : (writeWirePayload_.size() + chunkRawSize - 1) / chunkRawSize;

    if (writeChunkCount_ == 0) {
        if (writeUsesGzip_) {
            beginWriteGunzip();
        } else {
            beginWriteVerify();
        }
        return;
    }

    step_ = Step::WriteChunk;
    sendNextWriteChunk();
}

void SerialFileAccess::sendNextWriteChunk() {
    const qsizetype chunkRawSize = currentWriteMethod_ == WriteMethod::Base64 ? base64ChunkRawBytes : printfChunkRawBytes;
    const qsizetype offset = writeChunkIndex_ * chunkRawSize;
    const QByteArray chunk = writeWirePayload_.mid(offset, chunkRawSize);

    resetStepParser();
    generateMarker();
    writeChunkAcked_ = false;
    emit requestProgress(active_.id, tr("Saving…"), writeBytesSent_, writeWirePayload_.size());

    QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_t"), remoteStagePath_) + "; ";
    if (currentWriteMethod_ == WriteMethod::Base64) {
        cmd += "printf '%s\\n' '" + chunk.toBase64() + "' | " + caps_.base64DecCmd + " >> \"$_t\" && ";
    } else {
        cmd += caps_.printfCmd + " '%b' '" + encodePrintfOctal(chunk) + "' >> \"$_t\" && ";
    }
    cmd += "printf '%s%s:ACK:" + QByteArray::number(writeChunkIndex_) + "\\n' '" + markerA_ + "' '" + markerB_ + "' || ";
    cmd += "printf '%s%s:ERR:" + QByteArray::number(writeChunkIndex_) + "\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += "printf '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 128, minCommandTimeoutMs, 60000));
}

void SerialFileAccess::beginWriteGunzip() {
    step_ = Step::WriteGunzip;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Decompressing on device…"), -1, -1);

    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
    QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_s"), remoteStagePath_) + "; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_o"), remotePlainPath_) + "; ";
    cmd += caps_.gunzipCmd + R"( < "$_s" > "$_o" 2>/dev/null; _rc=$?; )";
    cmd += rmCmd + " -f -- \"$_s\" 2>/dev/null; ";
    cmd += "printf '%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 30000));
}

void SerialFileAccess::beginWriteVerify() {
    emit requestProgress(active_.id, tr("Verifying saved data…"), -1, -1);
    if (!caps_.sha256Cmd.isEmpty()) {
        step_ = Step::WriteVerifyHash;
        resetStepParser();
        generateMarker();
        verifySizeText_.clear();
        verifyShaText_.clear();

        QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_o"), remotePlainPath_) + "; ";
        cmd += buildFileSizeSnippet(caps_, QByteArrayLiteral("_o"), QByteArrayLiteral("_sz")) + "; ";
        cmd += "_sh=$(" + caps_.sha256Cmd + " \"$_o\" 2>/dev/null); set -- $_sh; _sh=$1; ";
        cmd += "printf '%s%s:VSIZE:%s\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_sz\"; ";
        cmd += "printf '%s%s:VSHA:%s\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_sh\"; ";
        cmd += "printf '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";
        sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
        return;
    }
    beginWriteVerifyReadback();
}

void SerialFileAccess::beginWriteVerifyReadback() {
    readVerifyMode_ = true;
    readZmodemFallbackAllowed_ = true;
    const ReadMethod method = selectReadMethod(true, true);
    if (method == ReadMethod::None) {
        readVerifyMode_ = false;
        beginWriteCleanup(RemoteFileError::Other,
                          tr("Cannot verify uploaded file before replacing target; save aborted."));
        return;
    }
    beginReadTransfer(method);
}

void SerialFileAccess::beginWriteCommit() {
    step_ = Step::WriteCommit;
    resetStepParser();
    generateMarker();
    emit requestProgress(active_.id, tr("Replacing target file…"), -1, -1);

    const QByteArray chmodCmd = commandOrDefault(caps_.chmodCmd, "chmod");
    const QByteArray mvCmd = commandOrDefault(caps_.mvCmd, "mv");
    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");

    QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_o"), remotePlainPath_) + "; ";
    cmd += buildAssignPathSnippet(QByteArrayLiteral("_r"), resolvedPath_) + "; ";
    if (isValidOctalMode(remoteMode_)) {
        cmd += chmodCmd + " " + remoteMode_ + " -- \"$_o\" 2>/dev/null && ";
    }
    cmd += mvCmd + R"( -f -- "$_o" "$_r" 2>/dev/null; _rc=$?; )";
    if (!remoteTempDir_.isEmpty()) {
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_d"), remoteTempDir_) + "; " + rmCmd + " -rf -- \"$_d\" 2>/dev/null; ";
    }
    cmd += R"(if [ "$_rc" = 0 ]; then printf '%s%s:COMMIT:OK\n' ')" + markerA_ + "' '" + markerB_ + "'; ";
    cmd += "else printf '%s%s:COMMIT:ERR:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\"; fi; ";
    cmd += "printf '%s%s:END:%d\\n' '" + markerA_ + "' '" + markerB_ + "' \"$_rc\")";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 256, minCommandTimeoutMs, 20000));
}

void SerialFileAccess::beginWriteCleanup(const RemoteFileError errorCode, const QString &errorMessage) {
    if (!isAvailable() || (remoteStagePath_.isEmpty() && remotePlainPath_.isEmpty() && remoteTempDir_.isEmpty())) {
        finishActiveFile({}, errorCode, errorMessage, true);
        return;
    }
    pendingCleanupErrorCode_ = errorCode;
    pendingCleanupErrorMessage_ = errorMessage;
    step_ = Step::WriteCleanup;
    resetStepParser();
    generateMarker();

    const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
    QByteArray cmd = " (printf '\\n%s%s:START\\n' '" + markerA_ + "' '" + markerB_ + "'; ";
    if (!remoteStagePath_.isEmpty()) {
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_a"), remoteStagePath_) + "; " + rmCmd + " -f -- \"$_a\" 2>/dev/null; ";
    }
    if (!remotePlainPath_.isEmpty() && remotePlainPath_ != remoteStagePath_) {
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_b"), remotePlainPath_) + "; " + rmCmd + " -f -- \"$_b\" 2>/dev/null; ";
    }
    if (!remoteTempDir_.isEmpty()) {
        cmd += buildAssignPathSnippet(QByteArrayLiteral("_c"), remoteTempDir_) + "; " + rmCmd + " -rf -- \"$_c\" 2>/dev/null; ";
    }
    cmd += "printf '%s%s:END:0\\n' '" + markerA_ + "' '" + markerB_ + "')";

    sendCommand(cmd, computeTimeoutMs(cmd.size() + 128, cleanupTimeoutMs, 10000));
}

QByteArray SerialFileAccess::consumeBackendData(const QByteArray &data) {
    if (!hasActive_ || data.isEmpty()) {
        return data;
    }

    QByteArray passthrough;
    lineBuffer_.append(data);

    while (hasActive_ && !lineBuffer_.isEmpty()) {
        if (payloadMode_ == PayloadMode::RawFixed || payloadMode_ == PayloadMode::RawDelimited) {
            const qsizetype before = lineBuffer_.size();
            consumeRawBytes(&passthrough);
            if (lineBuffer_.size() == before) {
                break;
            }
            continue;
        }

        const qsizetype newlinePos = lineBuffer_.indexOf('\n');
        if (newlinePos < 0) {
            // Keep incomplete lines buffered; guard against runaway binary noise.
            if (lineBuffer_.size() > 64 * 1024 && !sawStart_) {
                passthrough.append(lineBuffer_);
                lineBuffer_.clear();
            }
            break;
        }

        const QByteArray rawLine = lineBuffer_.left(newlinePos + 1);
        lineBuffer_.remove(0, newlinePos + 1);
        handleLine(rawLine, &passthrough);
    }

    return passthrough;
}

bool SerialFileAccess::isCommandEchoLine(const QByteArray &trimmedLine) const {
    if (trimmedLine.isEmpty()) {
        return true;
    }
    if (!markerA_.isEmpty() && trimmedLine.contains(markerA_)) {
        return true;
    }
    if (!markerB_.isEmpty() && trimmedLine.contains(markerB_)) {
        return true;
    }
    if (trimmedLine.size() >= 8 && sentCommand_.contains(trimmedLine)) {
        return true;
    }
    // Interactive shell prompts often precede the echoed command on the same line (e.g. "$  (printf...").
    const qsizetype sentPrefixLen = std::min<qsizetype>(sentCommand_.size(), 16);
    if (sentPrefixLen >= 6 && trimmedLine.contains(sentCommand_.left(sentPrefixLen))) {
        return true;
    }
    return false;
}

void SerialFileAccess::handleLine(const QByteArray &rawLine, QByteArray *passthrough) {
    QByteArray line = rawLine;
    if (line.endsWith('\n')) {
        line.chop(1);
    }
    if (line.endsWith('\r')) {
        line.chop(1);
    }

    const QByteArray markerPrefix = marker_ + ':';
    const qsizetype markerPos = line.indexOf(markerPrefix);
    if (markerPos >= 0) {
        if (markerPos > 0) {
            const QByteArray prefix = line.left(markerPos);
            if (!isCommandEchoLine(prefix)) {
                passthrough->append(prefix);
            }
        }
        handleProtocolMessage(line.mid(markerPos + markerPrefix.size()));
        return;
    }

    if (!sawStart_) {
        if (!isCommandEchoLine(line)) {
            passthrough->append(rawLine);
        }
        return;
    }

    if (payloadMode_ == PayloadMode::Base64) {
        if (line.isEmpty()) {
            return;
        }
        if (isBase64Line(line)) {
            appendBase64Line(line);
            return;
        }
        passthrough->append(rawLine);
        return;
    }

    if (payloadMode_ == PayloadMode::Od) {
        if (line.isEmpty()) {
            return;
        }
        if (appendOdLine(line)) {
            return;
        }
        passthrough->append(rawLine);
        return;
    }

    passthrough->append(rawLine);
}

bool SerialFileAccess::appendBase64Line(const QByteArray &line) {
    base64Remainder_.append(line);
    const qsizetype completeLen = (base64Remainder_.size() / 4) * 4;
    if (completeLen > 0) {
        const QByteArray encodedChunk = base64Remainder_.left(completeLen);
        base64Remainder_.remove(0, completeLen);
        const auto decoded = QByteArray::fromBase64Encoding(encodedChunk, QByteArray::AbortOnBase64DecodingErrors);
        if (decoded.decodingStatus != QByteArray::Base64DecodingStatus::Ok) {
            payloadCorrupt_ = true;
            return true;
        }
        if (static_cast<qint64>(payloadBuffer_.size()) + decoded.decoded.size() > maxPayloadBytes_) {
            payloadOverflow_ = true;
        } else {
            payloadBuffer_.append(decoded.decoded);
        }
        resetWatchdog(currentWatchdogMs_);
        if (step_ == Step::ReadBase64) {
            const qint64 total = expectedRawBytes_ > 0 ? expectedRawBytes_ : remoteFileSize_;
            emit requestProgress(active_.id, readVerifyMode_ ? tr("Verifying…") : tr("Loading…"),
                                 payloadBuffer_.size(), total);
        }
    }
    return true;
}

bool SerialFileAccess::appendOdLine(const QByteArray &line) {
    QByteArray decoded;
    if (!decodeHexBytes(line, &decoded)) {
        return false;
    }
    if (static_cast<qint64>(payloadBuffer_.size()) + decoded.size() > maxPayloadBytes_) {
        payloadOverflow_ = true;
    } else {
        payloadBuffer_.append(decoded);
    }
    resetWatchdog(currentWatchdogMs_);
    if (step_ == Step::ReadOd) {
        const qint64 total = expectedRawBytes_ > 0 ? expectedRawBytes_ : remoteFileSize_;
        emit requestProgress(active_.id, readVerifyMode_ ? tr("Verifying…") : tr("Loading…"),
                             payloadBuffer_.size(), total);
    }
    return true;
}

void SerialFileAccess::consumeRawBytes(QByteArray *passthrough) {
    Q_UNUSED(passthrough);
    if (payloadMode_ == PayloadMode::RawFixed) {
        const qint64 remaining = expectedRawBytes_ - static_cast<qint64>(payloadBuffer_.size());
        if (remaining > 0) {
            const qsizetype take = static_cast<qsizetype>(
                    std::min<qint64>(remaining, static_cast<qint64>(lineBuffer_.size())));
            payloadBuffer_.append(lineBuffer_.constData(), take);
            lineBuffer_.remove(0, take);
            resetWatchdog(currentWatchdogMs_);
            if (step_ == Step::ReadCat) {
                emit requestProgress(active_.id, readVerifyMode_ ? tr("Verifying…") : tr("Loading…"),
                                     payloadBuffer_.size(), expectedRawBytes_);
            }
            if (payloadBuffer_.contains(marker_ + ":END:")) {
                payloadCorrupt_ = true;
                payloadMode_ = PayloadMode::None;
                handleStepFinished(1);
                return;
            }
        }
        if (static_cast<qint64>(payloadBuffer_.size()) >= expectedRawBytes_) {
            payloadMode_ = PayloadMode::None;
        }
        return;
    }

    if (payloadMode_ == PayloadMode::RawDelimited) {
        const qsizetype endPos = lineBuffer_.indexOf(rawEndDelimiter_);
        if (endPos >= 0) {
            if (static_cast<qint64>(payloadBuffer_.size()) + endPos > maxPayloadBytes_) {
                payloadOverflow_ = true;
            } else {
                payloadBuffer_.append(lineBuffer_.constData(), endPos);
            }
            lineBuffer_.remove(0, endPos + rawEndDelimiter_.size());
            payloadMode_ = PayloadMode::None;
            resetWatchdog(currentWatchdogMs_);
            return;
        }
        const qsizetype keep = rawEndDelimiter_.size();
        if (lineBuffer_.size() > keep) {
            const qsizetype safeLen = lineBuffer_.size() - keep;
            if (static_cast<qint64>(payloadBuffer_.size()) + safeLen > maxPayloadBytes_) {
                payloadOverflow_ = true;
            } else {
                payloadBuffer_.append(lineBuffer_.constData(), safeLen);
            }
            lineBuffer_.remove(0, safeLen);
            resetWatchdog(currentWatchdogMs_);
        }
    }
}

void SerialFileAccess::handleProtocolMessage(const QByteArray &message) {
    resetWatchdog(currentWatchdogMs_);

    if (step_ == Step::ProbeLiveness) {
        if (message == "OK") {
            beginProbeCapabilities();
        }
        return;
    }

    if (message == "START") {
        sawStart_ = true;
        return;
    }

    if (message.startsWith("END:")) {
        bool ok = false;
        const int exitCode = message.mid(4).toInt(&ok);
        handleStepFinished(ok ? exitCode : 1);
        return;
    }

    if (step_ == Step::ProbeCapabilities && message.startsWith("CAP:")) {
        const QByteArray pair = message.mid(4);
        const qsizetype eq = pair.indexOf('=');
        if (eq > 0) {
            const QByteArray key = pair.left(eq);
            const QByteArray val = pair.mid(eq + 1);
            if (key == "sz") {
                caps_.szCmd = val;
            } else if (key == "rz") {
                caps_.rzCmd = val;
            } else if (key == "b64e") {
                caps_.base64EncCmd = val;
            } else if (key == "b64d") {
                caps_.base64DecCmd = val;
            } else if (key == "od") {
                caps_.odCmd = val;
            } else if (key == "cat") {
                caps_.catCmd = val;
            } else if (key == "pf") {
                caps_.printfCmd = val;
            } else if (key == "gzc") {
                caps_.gzipCmd = val;
            } else if (key == "gzd") {
                caps_.gunzipCmd = val;
            } else if (key == "sha") {
                caps_.sha256Cmd = val;
            } else if (key == "stat") {
                caps_.statCmd = val;
            } else if (key == "rl") {
                caps_.readlinkCmd = val;
            } else if (key == "wc") {
                caps_.wcCmd = val;
            } else if (key == "mv") {
                caps_.mvCmd = val;
            } else if (key == "rm") {
                caps_.rmCmd = val;
            } else if (key == "chmod") {
                caps_.chmodCmd = val;
            } else if (key == "mkdir") {
                caps_.mkdirCmd = val;
            } else if (key == "ls") {
                caps_.lsCmd = val;
            }
        }
        return;
    }

    if (message.startsWith("RAW:")) {
        bool ok = false;
        const qint64 len = message.mid(4).toLongLong(&ok);
        if (!ok || len < 0 || len > maxPayloadBytes_) {
            payloadOverflow_ = true;
            return;
        }
        expectedRawBytes_ = len;
        payloadBuffer_.clear();
        payloadMode_ = len > 0 ? PayloadMode::RawFixed : PayloadMode::None;
        return;
    }

    if (message == "RAWDELIM") {
        payloadBuffer_.clear();
        rawEndDelimiter_ = '\n' + marker_ + ":RAWEND\n";
        payloadMode_ = PayloadMode::RawDelimited;
        return;
    }

    if (message == "DATA:b64") {
        payloadBuffer_.clear();
        base64Remainder_.clear();
        payloadMode_ = PayloadMode::Base64;
        return;
    }

    if (message == "DATA:od") {
        payloadBuffer_.clear();
        payloadMode_ = PayloadMode::Od;
        return;
    }

    if (message.startsWith("MODE:") || message.startsWith("ZMODE:")) {
        const QByteArray rest = message.mid(message.indexOf(':') + 1);
        const QList<QByteArray> parts = rest.split(':');
        if (parts.size() >= 2) {
            readUsesGzip_ = (parts.at(0) == "gzip");
            bool ok = false;
            const qint64 sz = parts.at(1).toLongLong(&ok);
            if (ok && sz >= 0) {
                expectedRawBytes_ = sz;
            }
        }
        return;
    }

    if (message.startsWith("REALB64:")) {
        resolvedPath_ = QByteArray::fromBase64(message.mid(8));
        return;
    }
    if (message.startsWith("REALHEX:")) {
        QByteArray decoded;
        if (decodeHexBytes(message.mid(8), &decoded)) {
            resolvedPath_ = decoded;
        }
        return;
    }
    if (message.startsWith("REALRAW:")) {
        resolvedPath_ = message.mid(8);
        return;
    }

    if (step_ == Step::ListDirectory && message.startsWith("ERR:")) {
        const QByteArray code = message.mid(4);
        if (code == "EACCES") {
            pendingCleanupErrorMessage_ = tr("Permission denied");
        } else if (code == "ENOENT") {
            pendingCleanupErrorMessage_ = tr("Directory does not exist.");
        } else if (code == "ENOTDIR") {
            pendingCleanupErrorMessage_ = tr("Not a directory.");
        } else {
            pendingCleanupErrorMessage_ = tr("Cannot read directory.");
        }
        return;
    }

    if (step_ == Step::ReadStat && message.startsWith("STAT:")) {
        const QByteArray rest = message.mid(5);
        resolvedPath_ = active_.path;
        if (rest == "TYPE=missing") {
            pendingCleanupErrorCode_ = RemoteFileError::Other;
            pendingCleanupErrorMessage_ = tr("File does not exist.");
        } else if (rest.startsWith("TYPE=file:")) {
            const QList<QByteArray> parts = rest.split(':');
            bool readable = false;
            bool writable = false;
            qint64 size = -1;
            for (const QByteArray &part: parts) {
                if (part.startsWith("R=")) {
                    readable = (part.mid(2) == "1");
                } else if (part.startsWith("W=")) {
                    writable = (part.mid(2) == "1");
                } else if (part.startsWith("SIZE=")) {
                    bool ok = false;
                    const qint64 parsed = part.mid(5).toLongLong(&ok);
                    if (ok && parsed >= 0) {
                        size = parsed;
                    }
                }
            }
            resolvedWritable_ = writable;
            remoteFileSize_ = size;
            if (!readable) {
                pendingCleanupErrorCode_ = RemoteFileError::PermissionDenied;
                pendingCleanupErrorMessage_ = tr("Permission denied.");
            } else if (size < 0) {
                pendingCleanupErrorCode_ = RemoteFileError::Other;
                pendingCleanupErrorMessage_ = tr("Cannot determine file size.");
            } else if (size > maxSerialEditorBytes) {
                pendingCleanupErrorCode_ = RemoteFileError::FileTooLarge;
            }
        } else {
            pendingCleanupErrorCode_ = RemoteFileError::NotRegularFile;
        }
        return;
    }

    if (step_ == Step::WritePrepare && message.startsWith("PREP:")) {
        const QByteArray rest = message.mid(5);
        resolvedPath_ = active_.path;
        if (rest.startsWith("ERR:")) {
            const QByteArray code = rest.mid(4);
            if (code == "ENOENT") {
                pendingCleanupErrorCode_ = RemoteFileError::Other;
                pendingCleanupErrorMessage_ = tr("Target file no longer exists.");
            } else if (code == "NOTREG") {
                pendingCleanupErrorCode_ = RemoteFileError::NotRegularFile;
            } else if (code == "EACCES") {
                pendingCleanupErrorCode_ = RemoteFileError::PermissionDenied;
                pendingCleanupErrorMessage_ = tr("Target file is not writable.");
            } else if (code == "ETMP") {
                pendingCleanupErrorCode_ = RemoteFileError::PermissionDenied;
                pendingCleanupErrorMessage_ = tr("Cannot create temporary file in target directory.");
            } else {
                pendingCleanupErrorCode_ = RemoteFileError::Other;
                pendingCleanupErrorMessage_ = tr("Cannot prepare file for saving.");
            }
        } else if (rest.startsWith("OK:")) {
            const QList<QByteArray> parts = rest.mid(3).split(':');
            if (parts.size() >= 3) {
                remoteMode_ = parts.at(0);
                // Store suffixes temporarily; full paths are finalized in handleStepFinished once REAL* arrives.
                remoteStagePath_ = parts.at(1);
                remotePlainPath_ = parts.at(2);
            }
        }
        return;
    }

    if (step_ == Step::WriteChunk) {
        if (message == "ACK:" + QByteArray::number(writeChunkIndex_)) {
            writeChunkAcked_ = true;
        } else if (message.startsWith("ERR:")) {
            writeChunkAcked_ = false;
        }
        return;
    }

    if (step_ == Step::WriteVerifyHash) {
        if (message.startsWith("VSIZE:")) {
            verifySizeText_ = message.mid(6).trimmed();
        } else if (message.startsWith("VSHA:")) {
            verifyShaText_ = message.mid(5).trimmed().toLower();
        }
        return;
    }

    if (step_ == Step::WriteCommit) {
        if (message == "COMMIT:OK") {
            writeChunkAcked_ = true;
        } else if (message.startsWith("COMMIT:ERR:")) {
            writeChunkAcked_ = false;
        }
        return;
    }
}

void SerialFileAccess::handleStepFinished(const int exitCode) {
    timeoutTimer_.stop();

    switch (step_) {
        case Step::ProbeCapabilities:
            caps_.probed = true;
            runAfterProbe();
            return;

        case Step::TestTransparency: {
            const bool exact = !payloadCorrupt_ && !payloadOverflow_ &&
                               payloadBuffer_ == rawTransparencyVector();
            rawChannelState_ = exact ? RawChannelState::Transparent : RawChannelState::NotTransparent;
            const Step next = stepAfterTransparency_;
            stepAfterTransparency_ = Step::Idle;
            if (next == Step::ListDirectory) {
                beginListDirectory();
            } else if (next == Step::ReadCat) {
                beginReadTransfer(ReadMethod::Cat);
            }
            return;
        }

        case Step::ListDirectory: {
            if (!pendingCleanupErrorMessage_.isEmpty()) {
                finishActiveList({}, pendingCleanupErrorMessage_);
                return;
            }
            if (!base64Remainder_.isEmpty()) {
                const auto decoded = QByteArray::fromBase64Encoding(
                        base64Remainder_, QByteArray::AbortOnBase64DecodingErrors);
                if (decoded.decodingStatus != QByteArray::Base64DecodingStatus::Ok) {
                    payloadCorrupt_ = true;
                } else {
                    payloadBuffer_.append(decoded.decoded);
                }
                base64Remainder_.clear();
            }
            if (payloadOverflow_ || payloadCorrupt_) {
                finishActiveList({}, tr("Failed to parse directory listing from device."));
                return;
            }
            finishActiveList(parseNulDirectoryRecords(payloadBuffer_), {});
            return;
        }

        case Step::ReadStat:
            if (pendingCleanupErrorCode_ != RemoteFileError::None) {
                finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, resolvedWritable_);
                return;
            }
            if (resolvedPath_.isEmpty()) {
                resolvedPath_ = active_.path;
            }
            beginReadTransfer(selectReadMethod(readZmodemFallbackAllowed_, true));
            return;

        case Step::ReadZmodem:
            zmodemShellDone_ = true;
            zmodemShellExitCode_ = exitCode;
            tryCompleteZmodemRead();
            return;

        case Step::ReadBase64:
        case Step::ReadOd:
        case Step::ReadCat: {
            if (step_ == Step::ReadBase64 && !base64Remainder_.isEmpty()) {
                const auto decoded = QByteArray::fromBase64Encoding(
                        base64Remainder_, QByteArray::AbortOnBase64DecodingErrors);
                if (decoded.decodingStatus != QByteArray::Base64DecodingStatus::Ok) {
                    payloadCorrupt_ = true;
                } else if (static_cast<qint64>(payloadBuffer_.size()) + decoded.decoded.size() > maxPayloadBytes_) {
                    payloadOverflow_ = true;
                } else {
                    payloadBuffer_.append(decoded.decoded);
                }
                base64Remainder_.clear();
            }
            if (payloadOverflow_) {
                if (readVerifyMode_) {
                    readVerifyMode_ = false;
                    beginWriteCleanup(RemoteFileError::Other,
                                      tr("Uploaded file verification failed; original file was not modified."));
                } else {
                    finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
                }
                return;
            }
            if (payloadCorrupt_ || exitCode != 0 ||
                (step_ == Step::ReadCat && static_cast<qint64>(payloadBuffer_.size()) != expectedRawBytes_) ||
                (!readUsesGzip_ && expectedRawBytes_ >= 0 &&
                 static_cast<qint64>(payloadBuffer_.size()) != expectedRawBytes_ &&
                 (step_ == Step::ReadCat || readVerifyMode_))) {
                const QString msg = step_ == Step::ReadCat
                                            ? tr("Cannot read file losslessly: incomplete data or byte modification detected.")
                                            : tr("Failed to read file data from device.");
                if (readVerifyMode_) {
                    readVerifyMode_ = false;
                    beginWriteCleanup(RemoteFileError::Other,
                                      tr("Uploaded file verification failed; original file was not modified."));
                } else {
                    finishActiveFile({}, RemoteFileError::Other, msg, resolvedWritable_);
                }
                return;
            }

            QByteArray plain = payloadBuffer_;
            if (readUsesGzip_) {
                bool exceeded = false;
                QByteArray decompressed;
                if (!GzipCodec::decompress(payloadBuffer_, maxSerialEditorBytes, &decompressed, &exceeded)) {
                    if (readVerifyMode_) {
                        readVerifyMode_ = false;
                        beginWriteCleanup(RemoteFileError::Other,
                                          tr("Uploaded file verification failed; original file was not modified."));
                    } else if (exceeded) {
                        finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
                    } else {
                        finishActiveFile({}, RemoteFileError::Other,
                                         tr("Failed to decompress file data from device."), resolvedWritable_);
                    }
                    return;
                }
                plain = std::move(decompressed);
            }
            if (plain.size() > maxSerialEditorBytes) {
                finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
                return;
            }

            if (readVerifyMode_) {
                readVerifyMode_ = false;
                if (plain == active_.contents) {
                    beginWriteCommit();
                } else {
                    beginWriteCleanup(RemoteFileError::Other,
                                      tr("Uploaded file verification failed; original file was not modified."));
                }
                return;
            }

            const QString methodName = step_ == Step::ReadBase64
                                               ? QStringLiteral("base64")
                                               : (step_ == Step::ReadOd ? QStringLiteral("od") : QStringLiteral("cat"));
            lastReadMethod_ = methodName + (readUsesGzip_ ? QStringLiteral("+gzip") : QString());
            finishActiveFile(plain, RemoteFileError::None, {}, resolvedWritable_);
            return;
        }

        case Step::WritePrepare: {
            if (pendingCleanupErrorCode_ != RemoteFileError::None) {
                finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, true);
                return;
            }
            if (resolvedPath_.isEmpty()) {
                resolvedPath_ = active_.path;
            }
            if (remoteStagePath_.isEmpty()) {
                finishActiveFile({}, RemoteFileError::Other,
                                 tr("Failed to prepare temporary file on device."), true);
                return;
            }
            const qsizetype slash = resolvedPath_.lastIndexOf('/');
            const QByteArray dirPrefix = slash <= 0 ? QByteArrayLiteral("/") : resolvedPath_.left(slash + 1);
            const QByteArray firstSuffix = remoteStagePath_;
            const QByteArray secondSuffix = remotePlainPath_;
            if (currentWriteMethod_ == WriteMethod::Zmodem) {
                remoteTempDir_ = dirPrefix + firstSuffix;
                const QByteArray uploadedName = writeUsesGzip_ ? QByteArrayLiteral("/payload.gz")
                                                               : QByteArrayLiteral("/payload.bin");
                remoteStagePath_ = remoteTempDir_ + uploadedName;
                remotePlainPath_ = writeUsesGzip_ ? (dirPrefix + secondSuffix) : remoteStagePath_;
            } else {
                remoteTempDir_.clear();
                remoteStagePath_ = dirPrefix + firstSuffix;
                remotePlainPath_ = writeUsesGzip_ ? (dirPrefix + secondSuffix) : remoteStagePath_;
            }
            beginWriteTransfer(currentWriteMethod_);
            return;
        }

        case Step::WriteZmodem:
            zmodemShellDone_ = true;
            zmodemShellExitCode_ = exitCode;
            tryCompleteZmodemWrite();
            return;

        case Step::WriteChunk: {
            if (!writeChunkAcked_) {
                beginWriteCleanup(RemoteFileError::Other,
                                  tr("Device failed to write file chunk %1.").arg(writeChunkIndex_ + 1));
                return;
            }
            const qsizetype chunkRawSize = currentWriteMethod_ == WriteMethod::Base64
                                                   ? base64ChunkRawBytes
                                                   : printfChunkRawBytes;
            writeBytesSent_ = std::min(writeWirePayload_.size(), (writeChunkIndex_ + 1) * chunkRawSize);
            ++writeChunkIndex_;
            if (writeChunkIndex_ < writeChunkCount_) {
                sendNextWriteChunk();
            } else if (writeUsesGzip_) {
                beginWriteGunzip();
            } else {
                beginWriteVerify();
            }
            return;
        }

        case Step::WriteGunzip:
            if (exitCode != 0) {
                beginWriteCleanup(RemoteFileError::Other, tr("Device failed to decompress uploaded file."));
                return;
            }
            beginWriteVerify();
            return;

        case Step::WriteVerifyHash: {
            bool sizeOk = false;
            const qint64 verifiedSize = verifySizeText_.toLongLong(&sizeOk);
            if (!sizeOk || verifiedSize != active_.contents.size() || verifyShaText_ != writeExpectedSha256_) {
                beginWriteCleanup(RemoteFileError::Other,
                                  tr("Uploaded file checksum mismatch; original file was not modified."));
                return;
            }
            beginWriteCommit();
            return;
        }

        case Step::WriteCommit:
            if (writeChunkAcked_ && exitCode == 0) {
                finishActiveFile({}, RemoteFileError::None, {}, true);
            } else {
                beginWriteCleanup(RemoteFileError::Other, tr("Failed to replace target file on device."));
            }
            return;

        case Step::WriteCleanup:
            finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, true);
            return;

        case Step::Idle:
        case Step::ProbeLiveness:
        case Step::WriteVerifyReadback:
            return;
    }
}

void SerialFileAccess::handleZmodemReadFinished(const bool ok, const QStringList &files, const QString &error) {
    if (!hasActive_ || step_ != Step::ReadZmodem) {
        return;
    }
    zmodemStarted_ = true;
    zmodemCompleted_ = true;
    zmodemOk_ = ok;
    zmodemFiles_ = files;
    zmodemError_ = error;
    resetWatchdog(computeTimeoutMs(256, minCommandTimeoutMs, 15000));
    tryCompleteZmodemRead();
}

void SerialFileAccess::tryCompleteZmodemRead() {
    if (!hasActive_ || step_ != Step::ReadZmodem) {
        return;
    }
    if (!zmodemStarted_ && zmodemShellDone_) {
        // sz failed before any ZMODEM transfer started -> fall back to next transport.
        if (transport_.cancelZmodem) {
            transport_.cancelZmodem();
        }
        zmodemTempDir_.reset();
        readZmodemFallbackAllowed_ = false;
        beginReadTransfer(selectReadMethod(false, true));
        return;
    }
    if (!zmodemCompleted_ || !zmodemShellDone_) {
        return;
    }

    auto tempDir = std::move(zmodemTempDir_);
    if (!zmodemOk_ || zmodemShellExitCode_ != 0 || zmodemFiles_.size() != 1) {
        const QString msg = !zmodemError_.isEmpty()
                                    ? zmodemError_
                                    : tr("ZMODEM file download failed.");
        const RemoteFileError code = msg.contains(QStringLiteral("limit"), Qt::CaseInsensitive)
                                             ? RemoteFileError::FileTooLarge
                                             : RemoteFileError::Other;
        if (readVerifyMode_) {
            readVerifyMode_ = false;
            beginWriteCleanup(RemoteFileError::Other,
                              tr("Uploaded file verification failed; original file was not modified."));
        } else {
            finishActiveFile({}, code, msg, resolvedWritable_);
        }
        return;
    }

    QFile received(zmodemFiles_.first());
    if (!received.open(QIODevice::ReadOnly)) {
        if (readVerifyMode_) {
            readVerifyMode_ = false;
            beginWriteCleanup(RemoteFileError::Other, tr("Cannot read downloaded verification file."));
        } else {
            finishActiveFile({}, RemoteFileError::Other, tr("Cannot open downloaded file."), resolvedWritable_);
        }
        return;
    }
    if (received.size() > maxSerialEditorBytes) {
        if (readVerifyMode_) {
            readVerifyMode_ = false;
            beginWriteCleanup(RemoteFileError::Other,
                              tr("Uploaded file verification failed; original file was not modified."));
        } else {
            finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
        }
        return;
    }
    const QByteArray raw = received.readAll();
    received.close();
    tempDir.reset();

    QByteArray plain = raw;
    if (readUsesGzip_) {
        bool exceeded = false;
        QByteArray decompressed;
        if (!GzipCodec::decompress(raw, maxSerialEditorBytes, &decompressed, &exceeded)) {
            if (readVerifyMode_) {
                readVerifyMode_ = false;
                beginWriteCleanup(RemoteFileError::Other,
                                  tr("Uploaded file verification failed; original file was not modified."));
            } else if (exceeded) {
                finishActiveFile({}, RemoteFileError::FileTooLarge, {}, resolvedWritable_);
            } else {
                finishActiveFile({}, RemoteFileError::Other,
                                 tr("Failed to decompress file data from device."), resolvedWritable_);
            }
            return;
        }
        plain = std::move(decompressed);
    }

    if (readVerifyMode_) {
        readVerifyMode_ = false;
        if (plain == active_.contents) {
            beginWriteCommit();
        } else {
            beginWriteCleanup(RemoteFileError::Other,
                              tr("Uploaded file verification failed; original file was not modified."));
        }
        return;
    }

    lastReadMethod_ = QStringLiteral("zmodem") + (readUsesGzip_ ? QStringLiteral("+gzip") : QString());
    finishActiveFile(plain, RemoteFileError::None, {}, resolvedWritable_);
}

void SerialFileAccess::handleZmodemWriteFinished(const bool ok, const QStringList &files, const QString &error) {
    if (!hasActive_ || step_ != Step::WriteZmodem) {
        return;
    }
    zmodemStarted_ = true;
    zmodemCompleted_ = true;
    zmodemOk_ = ok;
    zmodemFiles_ = files;
    zmodemError_ = error;
    resetWatchdog(computeTimeoutMs(256, minCommandTimeoutMs, 15000));
    tryCompleteZmodemWrite();
}

void SerialFileAccess::tryCompleteZmodemWrite() {
    if (!hasActive_ || step_ != Step::WriteZmodem) {
        return;
    }
    if (!zmodemStarted_ && zmodemShellDone_) {
        // rz failed before starting ZMODEM -> clean up rz dir and fall back to Base64/printf.
        if (transport_.cancelZmodem) {
            transport_.cancelZmodem();
        }
        zmodemTempDir_.reset();
        writeZmodemFallbackAllowed_ = false;
        const QByteArray rmCmd = commandOrDefault(caps_.rmCmd, "rm");
        if (!remoteTempDir_.isEmpty() && transport_.writeRaw) {
            // Remove unused rz staging directory on device as part of next prepare.
            QByteArray cleanup = " (" + buildAssignPathSnippet(QByteArrayLiteral("_d"), remoteTempDir_) + "; " +
                                 rmCmd + " -rf -- \"$_d\" 2>/dev/null";
            if (!remotePlainPath_.isEmpty() && remotePlainPath_ != remoteStagePath_) {
                cleanup += "; " + buildAssignPathSnippet(QByteArrayLiteral("_p"), remotePlainPath_) + "; " +
                           rmCmd + " -f -- \"$_p\" 2>/dev/null";
            }
            cleanup += ")\n";
            transport_.writeRaw(cleanup);
        }
        remoteTempDir_.clear();
        remoteStagePath_.clear();
        remotePlainPath_.clear();
        beginWritePrepare();
        return;
    }
    if (!zmodemCompleted_ || !zmodemShellDone_) {
        return;
    }

    zmodemTempDir_.reset();
    if (!zmodemOk_ || zmodemShellExitCode_ != 0) {
        const QString msg = !zmodemError_.isEmpty()
                                    ? zmodemError_
                                    : tr("ZMODEM file upload failed.");
        beginWriteCleanup(RemoteFileError::Other, msg);
        return;
    }

    if (writeUsesGzip_) {
        beginWriteGunzip();
    } else {
        beginWriteVerify();
    }
}

void SerialFileAccess::onStepTimeout() {
    if (!hasActive_) {
        return;
    }
    if (step_ == Step::ProbeLiveness) {
        abortAllRequests(RemoteFileError::Other,
                         tr("Device shell did not respond. Please log in and return to an idle shell prompt, then retry."));
        return;
    }
    if (step_ == Step::WriteCommit) {
        const quint64 commitId = active_.id;
        clearActiveState();
        emit fileTransferred(commitId, {}, RemoteFileError::UnconfirmedSave,
                             tr("Save result unconfirmed; please reopen the file to verify."), true);
        abortAllRequests(RemoteFileError::Other, tr("Serial operation timed out."));
        return;
    }
    if (step_ == Step::WriteCleanup) {
        finishActiveFile({}, pendingCleanupErrorCode_, pendingCleanupErrorMessage_, true);
        return;
    }
    abortAllRequests(RemoteFileError::Other, tr("Serial file operation timed out."));
}

void SerialFileAccess::finishActiveList(const QList<RemoteFileEntry> &entries, const QString &error) {
    if (!hasActive_) {
        return;
    }
    const quint64 id = active_.id;
    clearActiveState();
    emit directoryListed(id, entries, error);
    QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
}

void SerialFileAccess::finishActiveFile(const QByteArray &data,
                                        const RemoteFileError errorCode,
                                        const QString &errorMessage,
                                        const bool writable) {
    if (!hasActive_) {
        return;
    }
    const quint64 id = active_.id;
    clearActiveState();
    emit fileTransferred(id, data, errorCode, errorMessage, writable);
    QTimer::singleShot(0, this, &SerialFileAccess::startNextRequest);
}

void SerialFileAccess::clearActiveState() {
    timeoutTimer_.stop();
    if (transport_.cancelZmodem && (step_ == Step::ReadZmodem || step_ == Step::WriteZmodem)) {
        transport_.cancelZmodem();
    }
    zmodemTempDir_.reset();
    hasActive_ = false;
    active_ = Request{};
    step_ = Step::Idle;
    stepAfterTransparency_ = Step::Idle;
    resetStepParser();
    sentCommand_.clear();
    markerA_.clear();
    markerB_.clear();
    marker_.clear();
    readVerifyMode_ = false;
    zmodemStarted_ = false;
    zmodemCompleted_ = false;
    zmodemOk_ = false;
    zmodemFiles_.clear();
    zmodemError_.clear();
    zmodemShellDone_ = false;
    zmodemShellExitCode_ = -1;
}

void SerialFileAccess::abortAllRequests(const RemoteFileError errorCode, const QString &errorMessage) {
    QList<Request> aborted;
    if (hasActive_) {
        aborted.append(active_);
        clearActiveState();
    }
    while (!queue_.isEmpty()) {
        aborted.append(queue_.dequeue());
    }
    for (const Request &req: aborted) {
        if (req.operation == Operation::List) {
            emit directoryListed(req.id, {}, errorMessage);
        } else {
            emit fileTransferred(req.id, {}, errorCode, errorMessage, false);
        }
    }
}

QByteArray SerialFileAccess::buildAssignPathSnippet(const QByteArray &varName, const QByteArray &path) {
    bool simpleAscii = !path.isEmpty();
    for (const char ch: path) {
        const auto byte = static_cast<unsigned char>(ch);
        const bool safe = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
                          (byte >= '0' && byte <= '9') || byte == '/' || byte == '.' ||
                          byte == '_' || byte == '-';
        if (!safe) {
            simpleAscii = false;
            break;
        }
    }
    if (simpleAscii) {
        return varName + "='" + path + '\'';
    }
    // Use printf '%b' with a sentinel suffix so POSIX command substitution preserves trailing newlines.
    QByteArray escaped;
    escaped.reserve(path.size() * 4);
    for (const char ch: path) {
        const auto byte = static_cast<unsigned char>(ch);
        const bool safe = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
                          (byte >= '0' && byte <= '9') || byte == '/' || byte == '.' ||
                          byte == '_' || byte == '-';
        if (safe) {
            escaped.append(ch);
        } else {
            char buf[6];
            std::snprintf(buf, sizeof(buf), "\\0%03o", static_cast<unsigned int>(byte));
            escaped.append(buf, 5);
        }
    }
    return varName + "=$(printf '%b' '" + escaped + "x'); " + varName + "=${" + varName + "%x}";
}

QByteArray SerialFileAccess::encodePrintfOctal(const QByteArray &data) {
    QByteArray out;
    out.reserve(data.size() * 5);
    for (const char ch: data) {
        const auto byte = static_cast<unsigned char>(ch);
        char buf[6];
        std::snprintf(buf, sizeof(buf), "\\0%03o", static_cast<unsigned int>(byte));
        out.append(buf, 5);
    }
    return out;
}

QByteArray SerialFileAccess::rawTransparencyVector() {
    // Covers LF, CRLF, CR, NUL, control bytes (XON/XOFF/CAN/ESC/DEL/TAB), gzip magic (1F 8B), and high bytes.
    static const QByteArray vector = QByteArray::fromHex(
            "410a420d0a430d44000103040708091113181a1b1f8b7f809bc3e4feff5a");
    return vector;
}

QList<RemoteFileEntry> SerialFileAccess::parseNulDirectoryRecords(const QByteArray &raw) {
    QList<RemoteFileEntry> entries;
    qsizetype pos = 0;
    while (pos < raw.size()) {
        const qsizetype nul = raw.indexOf('\0', pos);
        if (nul < 0) {
            break;
        }
        if (nul > pos + 1) {
            const char type = raw.at(pos);
            const QByteArray name = raw.mid(pos + 1, nul - pos - 1);
            if (!name.isEmpty() && name != "." && name != ".." && !name.contains('/')) {
                entries.append({name, type == 'D'});
            }
        }
        pos = nul + 1;
    }
    return entries;
}

bool SerialFileAccess::hasControlOrBackslash(const QByteArray &name) {
    for (const char ch: name) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20U || byte == 0x7fU || byte == '\\') {
            return true;
        }
    }
    return false;
}
