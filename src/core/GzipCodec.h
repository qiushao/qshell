#ifndef QSHELL_GZIP_CODEC_H
#define QSHELL_GZIP_CODEC_H

#include <QByteArray>
#include <QtGlobal>

namespace GzipCodec {

[[nodiscard]] bool isAvailable();

[[nodiscard]] bool compress(const QByteArray &plain, QByteArray *compressed);

[[nodiscard]] bool decompress(const QByteArray &compressed,
                              qint64 maxOutputBytes,
                              QByteArray *plain,
                              bool *exceededLimit = nullptr);

}// namespace GzipCodec

#endif// QSHELL_GZIP_CODEC_H
