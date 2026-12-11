#include "GzipCodec.h"

#include <QScopeGuard>

#include <algorithm>
#include <array>
#include <limits>

#ifdef QSHELL_HAS_ZLIB
#include <zlib.h>
#ifdef compress
#undef compress
#endif
#endif

namespace GzipCodec {

bool isAvailable() {
#ifdef QSHELL_HAS_ZLIB
    return true;
#else
    return false;
#endif
}

bool compress(const QByteArray &plain, QByteArray *compressed) {
    if (compressed == nullptr) {
        return false;
    }
    compressed->clear();

#ifdef QSHELL_HAS_ZLIB
    z_stream stream{};
    constexpr int gzipWindowBits = 15 + 16;
    constexpr int defaultMemLevel = 8;
    if (deflateInit2(&stream,
                     Z_DEFAULT_COMPRESSION,
                     Z_DEFLATED,
                     gzipWindowBits,
                     defaultMemLevel,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
        return false;
    }
    const auto cleanup = qScopeGuard([&stream]() { deflateEnd(&stream); });

    if (static_cast<quint64>(plain.size()) > std::numeric_limits<uInt>::max()) {
        return false;
    }
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(plain.constData()));
    stream.avail_in = static_cast<uInt>(plain.size());

    std::array<char, 16384> buffer{};
    QByteArray result;
    int ret = Z_OK;
    do {
        stream.next_out = reinterpret_cast<Bytef *>(buffer.data());
        stream.avail_out = static_cast<uInt>(buffer.size());
        ret = deflate(&stream, Z_FINISH);
        if (ret != Z_OK && ret != Z_STREAM_END && ret != Z_BUF_ERROR) {
            return false;
        }
        const qsizetype produced =
                static_cast<qsizetype>(buffer.size()) - static_cast<qsizetype>(stream.avail_out);
        if (produced > 0) {
            result.append(buffer.data(), produced);
        }
    } while (ret != Z_STREAM_END);

    *compressed = std::move(result);
    return true;
#else
    Q_UNUSED(plain);
    return false;
#endif
}

bool decompress(const QByteArray &compressed,
                const qint64 maxOutputBytes,
                QByteArray *plain,
                bool *exceededLimit) {
    if (exceededLimit != nullptr) {
        *exceededLimit = false;
    }
    if (plain == nullptr || maxOutputBytes < 0 || compressed.isEmpty()) {
        return false;
    }
    plain->clear();

#ifdef QSHELL_HAS_ZLIB
    z_stream stream{};
    constexpr int gzipWindowBits = 15 + 16;
    if (inflateInit2(&stream, gzipWindowBits) != Z_OK) {
        return false;
    }
    const auto cleanup = qScopeGuard([&stream]() { inflateEnd(&stream); });

    if (static_cast<quint64>(compressed.size()) > std::numeric_limits<uInt>::max()) {
        return false;
    }
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.constData()));
    stream.avail_in = static_cast<uInt>(compressed.size());

    std::array<char, 16384> buffer{};
    QByteArray result;
    while (true) {
        stream.next_out = reinterpret_cast<Bytef *>(buffer.data());
        stream.avail_out = static_cast<uInt>(buffer.size());
        const int ret = inflate(&stream, Z_NO_FLUSH);
        const qsizetype produced =
                static_cast<qsizetype>(buffer.size()) - static_cast<qsizetype>(stream.avail_out);
        if (produced > 0) {
            if (static_cast<qint64>(result.size()) + produced > maxOutputBytes) {
                if (exceededLimit != nullptr) {
                    *exceededLimit = true;
                }
                return false;
            }
            result.append(buffer.data(), produced);
        }
        if (ret == Z_STREAM_END) {
            if (stream.avail_in != 0) {
                return false;
            }
            *plain = std::move(result);
            return true;
        }
        if (ret != Z_OK) {
            return false;
        }
    }
#else
    Q_UNUSED(compressed);
    Q_UNUSED(maxOutputBytes);
    return false;
#endif
}

}// namespace GzipCodec
