#ifndef QSHELL_X11_CLIPBOARD_H
#define QSHELL_X11_CLIPBOARD_H

#include <QClipboard>

namespace X11Clipboard {
inline const QString readerOption = QStringLiteral("--read-x11-clipboard");
QString readText(QClipboard::Mode mode);
int writeTextToStdout(const QString &selection);
}

#endif
