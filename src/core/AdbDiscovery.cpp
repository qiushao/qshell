#include "AdbDiscovery.h"
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QRandomGenerator>
#include <QtEndian>
#include <algorithm>

namespace {
constexpr quint16 mdnsPort = 5353;
constexpr int dnsHeaderSize = 12;

// A compressed DNS name can point back to labels earlier in the packet.
QByteArray readName(QByteArrayView packet, qsizetype &offset) {
    QByteArray name;
    qsizetype pos = offset;
    bool jumped = false;
    for (int steps = 0; steps < 64 && pos < packet.size(); ++steps) {
        const auto length = static_cast<quint8>(packet[pos++]);
        if (length == 0) {
            if (!jumped) offset = pos;
            return name;
        }
        if ((length & 0xc0) == 0xc0 && pos < packet.size()) {
            if (!jumped) offset = pos + 1;
            jumped = true;
            const int target = ((length & 0x3f) << 8) | static_cast<quint8>(packet[pos]);
            if (target >= pos - 1) return {};
            pos = target;
            continue;
        }
        if (length > 63 || pos + length > packet.size() || name.size() + length > 254) return {};
        if (!name.isEmpty()) name.append('.');
        name.append(packet.data() + pos, length);
        pos += length;
    }
    return {};
}

struct AdbService {
    QString name;
    quint16 port = 0;
    quint32 ttl = 0;
};

AdbService parseReply(QByteArrayView packet, quint16 queryId) {
    if (packet.size() < dnsHeaderSize) return {};
    const auto word = [packet](qsizetype pos) { return qFromBigEndian<quint16>(packet.data() + pos); };
    if (word(0) != queryId || (word(2) & 0xf80f) != 0x8000) return {};

    qsizetype pos = dnsHeaderSize;
    for (int i = 0; i < word(4); ++i) {
        if (readName(packet, pos).isEmpty() || pos + 4 > packet.size()) return {};
        pos += 4;
    }
    const int records = word(6) + word(8) + word(10);
    for (int i = 0; i < records; ++i) {
        const auto name = readName(packet, pos);
        if (name.isEmpty() || pos + 10 > packet.size()) return {};
        const int length = word(pos + 8);
        if (pos + 10 + length > packet.size()) return {};
        // The SRV record carries the connection port. Never offer the separate pairing service.
        if (word(pos) == 33 && (word(pos + 2) & 0x7fff) == 1 && length >= 7 &&
            (name.endsWith("._adb._tcp.local") || name.endsWith("._adb-tls-connect._tcp.local"))) {
            const auto ttl = qFromBigEndian<quint32>(packet.data() + pos + 4);
            return {QString::fromUtf8(name.chopped(6)), word(pos + 14), ttl};
        }
        pos += 10 + length;
    }
    return {};
}
} // namespace

AdbDiscovery::AdbDiscovery(QObject *parent) : QObject(parent) {
    clock_.start();
    connect(&socket_, &QUdpSocket::readyRead, this, [this]() {
        bool changed = false;
        while (socket_.hasPendingDatagrams()) {
            const auto reply = socket_.receiveDatagram();
            if (reply.senderPort() != mdnsPort) continue;
            const auto service = parseReply(reply.data(), queryId_);
            if (!service.port) continue;
            const QString address = reply.senderAddress().toString() + ':' + QString::number(service.port);
            if (service.ttl == 0) {
                changed |= services_.remove(address) > 0;
                continue;
            }
            auto &entry = services_[address];
            changed |= entry.name != service.name;
            entry = {service.name, clock_.elapsed() + 1000 * qMin(service.ttl, 10U)};
        }
        if (changed) emit servicesChanged();
    });
}

void AdbDiscovery::refresh() {
    const auto now = clock_.elapsed();
    services_.removeIf([now](auto it) { return it.value().expires <= now; });
    if (socket_.state() == QAbstractSocket::UnconnectedState && !socket_.bind(QHostAddress::AnyIPv4, 0)) return;

    // A one-shot query from an ephemeral port requests unicast replies, even with a system mDNS daemon.
    queryId_ = static_cast<quint16>(QRandomGenerator::global()->generate());
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!flags.testFlag(QNetworkInterface::IsRunning) || !flags.testFlag(QNetworkInterface::CanMulticast) ||
            flags.testFlag(QNetworkInterface::IsLoopBack)) continue;
        const auto addresses = iface.addressEntries();
        if (std::none_of(addresses.cbegin(), addresses.cend(), [](const auto &entry) {
                return entry.ip().protocol() == QAbstractSocket::IPv4Protocol;
            })) continue;
        socket_.setMulticastInterface(iface);
        for (const QByteArray &type : {QByteArray("_adb"), QByteArray("_adb-tls-connect")}) {
            QByteArray query(dnsHeaderSize, '\0');
            qToBigEndian(queryId_, query.data());
            query[5] = 1;
            query.append(static_cast<char>(type.size())).append(type);
            query.append(QByteArrayLiteral("\x04_tcp\x05local\0\0\x0c\0\x01")); // PTR, class IN
            socket_.writeDatagram(query, QHostAddress(QStringLiteral("224.0.0.251")), mdnsPort);
        }
    }
}
