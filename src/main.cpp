#include <QApplication>
#include <QByteArray>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QTimer>
#include <QtGlobal>
#include "ui/MainWindow.h"
#include "core/ConfigManager.h"
#include "core/LanguageManager.h"
#include "ui/terminal/X11Clipboard.h"

#ifdef _WIN32
#include <windows.h>
#include <cstdio>
#endif

extern "C" {
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
}
#include <sol/sol.hpp>

static void showConsole(bool show)
{
#ifdef _WIN32
    if (show)
    {
        AllocConsole();

        // 把 stdout / stderr 重定向到控制台（这样 printf / std::cout / qDebug 都能看到）
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
        SetConsoleTitleW(L"Debug Console");
    }
    else
    {
        FreeConsole();
    }
#endif
}

static void normalizeDbusSessionAddress()
{
#ifdef Q_OS_LINUX
    // 启动器可能传入裸 socket 路径，D-Bus 客户端（如 Firefox）需要 unix:path= 前缀
    const QByteArray address = qgetenv("DBUS_SESSION_BUS_ADDRESS");
    if (address.startsWith('/')) {
        qputenv("DBUS_SESSION_BUS_ADDRESS",
                "unix:path=" + address.toPercentEncoding("/\\*", "~"));
    }
#endif
}

int main(int argc, char *argv[])
{
    normalizeDbusSessionAddress();
    Q_INIT_RESOURCE(qtermwidget);
    QApplication a(argc, argv);
    const auto arguments = QCoreApplication::arguments();
    if (arguments.size() == 3 && arguments.at(1) == X11Clipboard::readerOption) {
        return X11Clipboard::writeTextToStdout(arguments.at(2));
    }

    // 设置应用信息
    QCoreApplication::setApplicationName("qshell");
    QCoreApplication::setApplicationVersion(APP_VERSION);
    QCoreApplication::setOrganizationName("qiushao");
    QCoreApplication::setOrganizationDomain("https://github.com/qiushao/qshell");
    LanguageManager::instance();
    showConsole(ConfigManager::instance()->globalSettings().debug);

    // 读取版本信息
    QString version = QCoreApplication::applicationVersion();
    qDebug() << "Version:" << version;

    QCommandLineParser parser;
    parser.setApplicationDescription("QShell Terminal Emulator");
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption scriptOption(
        QStringList() << "script",
        "Execute Lua script on startup.",
        "path"
    );
    parser.addOption(scriptOption);
    parser.addPositionalArgument("script-args",
                                 "Arguments passed to Lua script (use `--` before args).");
    parser.process(a);

    const QString startupScriptPath = parser.value(scriptOption).trimmed();
    const QStringList startupScriptArgs = parser.positionalArguments();

    MainWindow w;
    w.show();

    if (!startupScriptPath.isEmpty()) {
        QTimer::singleShot(0, &w, [startupScriptPath, startupScriptArgs, &w]() {
            w.runScriptAtStartup(startupScriptPath, startupScriptArgs);
        });
    }

    return QApplication::exec();
}
