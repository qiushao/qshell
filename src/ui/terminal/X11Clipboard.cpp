#include "X11Clipboard.h"

#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace X11Clipboard {
QString readText(QClipboard::Mode mode) {
    // Qt may synchronously wait for the selection owner. Let another process
    // make that request while our GUI thread forwards its X11 traffic over SSH.
    QProcess reader;
    QEventLoop loop;
    QObject::connect(&reader, &QProcess::finished, &loop, &QEventLoop::quit);
    QObject::connect(&reader, &QProcess::errorOccurred, &loop, &QEventLoop::quit);
    const QString selection = mode == QClipboard::Selection ? QStringLiteral("primary") : QStringLiteral("clipboard");
    reader.start(QCoreApplication::applicationFilePath(),
                 {QStringLiteral("-platform"), QGuiApplication::platformName(), readerOption, selection});
    if (reader.state() != QProcess::NotRunning) {
        // Keep subsequent keystrokes ordered after the paste.
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    }
    if (reader.state() != QProcess::NotRunning || reader.error() != QProcess::UnknownError ||
        reader.exitStatus() != QProcess::NormalExit || reader.exitCode() != 0) {
        qWarning() << "Failed to read the X11 clipboard:" << reader.errorString();
        return {};
    }
    return QString::fromUtf8(reader.readAllStandardOutput());
}

int writeTextToStdout(const QString &selection) {
    const auto mode = selection == QStringLiteral("primary") ? QClipboard::Selection : QClipboard::Clipboard;
#ifdef Q_OS_WIN
    _setmode(1, _O_BINARY);
#endif
    const QByteArray text = QGuiApplication::clipboard()->text(mode).toUtf8();
    QFile output;
    return output.open(1, QIODevice::WriteOnly) && output.write(text) == text.size() && output.flush() ? 0 : 1;
}
}
