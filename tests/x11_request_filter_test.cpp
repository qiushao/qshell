#include "ui/terminal/X11RequestFilter.h"

#include <QDebug>
#include <cstdlib>

void require(bool condition, const char *message) {
    if (!condition) {
        qCritical() << message;
        std::exit(1);
    }
}

int main() {
    for (bool little : {true, false}) {
        auto word = [little](quint32 value, int bytes) {
            QByteArray result(bytes, '\0');
            for (int i = 0; i < bytes; ++i) result[little ? i : bytes - i - 1] = char(value >> (8 * i));
            return result;
        };
        // Authentication fields are padded separately and must not be inspected.
        const QByteArray setup = QByteArray(1, little ? 'l' : 'B') + '\0' + word(11, 2) + word(0, 2)
                                 + word(3, 2) + word(5, 2) + word(0, 2) + QByteArray("abc\0DRI3x\0\0\0", 12);
        auto query = [&](const QByteArray &name, bool extended) {
            return QByteArray("\x62\0", 2) + word(extended ? 0 : 3, 2)
                   + (extended ? word(4, 4) : QByteArray()) + word(4, 2) + word(0, 2) + name;
        };
        const QByteArray ordinary = QByteArray("\x12\0", 2) + word(4, 2) + query("DRI3", false);
        const QByteArray large = QByteArray("\x12\0\0\0", 4) + word(65538, 4) + QByteArray(262144, 'x');
        const QByteArray input = setup + query("DRI3", false) + ordinary + query("GLX ", false)
                                 + query("DRI2", false) + query("DRI4", false) + large
                                 + query("DRI2", true) + query("DRI3", true) + query("----", false);
        const QByteArray expected = setup + query("----", false) + ordinary + query("GLX ", false)
                                    + query("----", false) + query("DRI4", false) + large
                                    + query("----", true) + query("----", true) + query("----", false);
        for (int chunk : {1, 3, 4, 7, 12, 16384, int(input.size())}) {
            X11RequestFilter filter;
            QByteArray output;
            for (qsizetype offset = 0; offset < input.size(); offset += chunk) {
                output += filter.filter(input.constData() + offset, qMin(qsizetype(chunk), input.size() - offset));
            }
            require(output == expected, "fragmented X11 stream was corrupted or DRI2/DRI3 remained visible");
        }
    }
    qInfo() << "X11 DRI2/DRI3 filtering, byte orders, fragmentation and BIG-REQUESTS passed";
}
