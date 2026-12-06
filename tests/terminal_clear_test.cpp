#include "qtermwidget.h"
#include "TerminalDisplay.h"

#include <QApplication>
#include <QDebug>
#include <QEventLoop>
#include <QScreen>
#include <QTimer>

namespace {
void settle() {
    // Terminal output is delivered in batches before the queued widget repaint.
    QEventLoop loop;
    QTimer::singleShot(100, &loop, &QEventLoop::quit);
    loop.exec();
}

QImage displayedImage(QTermWidget &terminal) {
    // QWidget::grab() would repaint first and hide stale backing-store pixels.
    return terminal.screen()->grabWindow(terminal.winId()).toImage();
}

bool verifyClear(QTermWidget &terminal) {
    const QImage blank = displayedImage(terminal);
    if (blank.isNull()) {
        qCritical() << "Could not capture the terminal";
        return false;
    }

    for (const QByteArray &clear : {QByteArray(), QByteArray("\033[2J\033[H"), QByteArray("\033[H\033[J")}) {
        // A full paint (e.g. exposing the window) can draw bold box strokes
        // beyond the grid cells that change during a subsequent clear.
        const QByteArray content = u8"\033[3;1H\033[1m││││││││\033[0m\033[H";
        terminal.recvData(content.constData(), static_cast<int>(content.size()));
        settle();
        terminal.findChild<TerminalDisplay *>()->repaint();
        if (displayedImage(terminal) == blank) {
            qCritical() << "Test drawing did not reach the terminal";
            return false;
        }
        if (clear.isEmpty())
            terminal.clear();
        else
            terminal.recvData(clear.constData(), static_cast<int>(clear.size()));
        settle();
        if (displayedImage(terminal) != blank) {
            qCritical() << "Clear left pixels on the terminal" << clear.toHex();
            return false;
        }
    }
    return true;
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    Q_INIT_RESOURCE(qtermwidget);
    QTermWidget terminal;
    terminal.setTerminalSizeHint(false);
    terminal.setBlinkingCursor(false);
    terminal.setBoldIntense(true);
    terminal.resize(423, 245);
    terminal.setColorScheme(QStringLiteral("Tango"));
    terminal.show();
    settle();
    const bool passed = verifyClear(terminal);
    terminal.hide();
    return passed ? 0 : 1;
}
