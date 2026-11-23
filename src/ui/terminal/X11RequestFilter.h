#ifndef QSHELL_X11_REQUEST_FILTER_H
#define QSHELL_X11_REQUEST_FILTER_H

#include <QByteArray>
#include <QtEndian>

// DRI2 needs the X server's DRM device and DRI3 passes local file descriptors.
// Neither works over SSH. Query an unregistered name of the same length so the
// X server generates the absent-extension reply with the original sequence number.
class X11RequestFilter {
public:
    QByteArray filter(const char *data, qsizetype size) {
        QByteArray output;
        while (size > 0) {
            if (remaining_ > 0) {
                const auto count = qsizetype(qMin(quint64(size), remaining_));
                output.append(data, count);
                data += count;
                size -= count;
                remaining_ -= quint64(count);
                continue;
            }
            const auto count = qMin(size, needed_ - header_.size());
            header_.append(data, count);
            data += count;
            size -= count;
            if (header_.size() < needed_) continue;

            quint64 packetSize = 0;
            if (setup_) {
                littleEndian_ = header_[0] == 'l';
                packetSize = 12 + padded(read<quint16>(6)) + padded(read<quint16>(8));
                setup_ = false;
            } else {
                const bool extended = read<quint16>(2) == 0;
                if (extended && header_.size() == 4) {
                    needed_ = 8;
                    continue;
                }
                packetSize = 4ULL * (extended ? read<quint32>(4) : read<quint16>(2));
                const qsizetype offset = extended ? 8 : 4;
                if (quint8(header_[0]) == 98 && packetSize >= quint64(offset + 8)) {
                    if (header_.size() < offset + 8) {
                        needed_ = offset + 8;
                        continue;
                    }
                    const auto name = header_.mid(offset + 4, 4);
                    if (read<quint16>(offset) == 4 && (name == "DRI2" || name == "DRI3")) {
                        header_.replace(offset + 4, 4, "----");
                    }
                }
            }
            remaining_ = packetSize > quint64(header_.size()) ? packetSize - quint64(header_.size()) : 0;
            output.append(header_);
            header_.clear();
            needed_ = 4;
        }
        return output;
    }

private:
    template<typename T>
    T read(qsizetype offset) const {
        return littleEndian_ ? qFromLittleEndian<T>(header_.constData() + offset)
                             : qFromBigEndian<T>(header_.constData() + offset);
    }
    static quint64 padded(quint16 size) { return (quint64(size) + 3) & ~quint64(3); }

    QByteArray header_;
    qsizetype needed_ = 12;
    quint64 remaining_ = 0;
    bool setup_ = true;
    bool littleEndian_ = true;
};

#endif
