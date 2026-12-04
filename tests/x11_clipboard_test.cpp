#include "ui/terminal/X11Clipboard.h"

#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QTimer>

namespace {
const QString sample = QStringLiteral("远端 Android Studio\r\nsecond line\n").repeated(8192);

int serveClipboard() {
    QGuiApplication::clipboard()->setText(sample);
    QGuiApplication::clipboard()->setText(QStringLiteral("primary"), QClipboard::Selection);
    QFile output;
    QFile input;
    if (!output.open(1, QIODevice::WriteOnly) || !input.open(0, QIODevice::ReadOnly)) return 1;
    output.write("ready\n");
    output.flush();
    // The owner cannot answer until the requesting application's event loop
    // delivers its message, just like a selection request forwarded over SSH.
    if (input.readLine() != "go\n") return 1;
    return QGuiApplication::exec();
}
}

int main(int argc, char *argv[]) {
    QGuiApplication app(argc, argv);
    const auto args = QCoreApplication::arguments();
    if (args.size() == 3 && args.at(1) == X11Clipboard::readerOption) {
        return X11Clipboard::writeTextToStdout(args.at(2));
    }
    if (args.contains(QStringLiteral("--owner"))) return serveClipboard();

    QProcess owner;
    owner.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--owner")});
    if (!owner.waitForReadyRead() || owner.readLine() != "ready\n") return 1;
    QTimer::singleShot(0, &owner, [&owner] { owner.write("go\n"); });
    const auto clipboard = X11Clipboard::readText(QClipboard::Clipboard);
    const auto primary = X11Clipboard::readText(QClipboard::Selection);
    owner.terminate();
    owner.waitForFinished();
    return clipboard == sample && primary == QStringLiteral("primary") ? 0 : 1;
}
