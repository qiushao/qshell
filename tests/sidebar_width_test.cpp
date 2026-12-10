#include "core/ConfigManager.h"
#include "ui/MainWindow.h"
#include "ui/session/CollapsibleDockWidget.h"
#include "ui/terminal/BaseTerminal.h"

#include <QApplication>
#include <QDebug>
#include <QEvent>
#include <QEventLoop>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdlib>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        qCritical() << message;
        std::exit(1);
    }
}

void pump(int ms = 50) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

void dragSessionDockSeparator(MainWindow &window, CollapsibleDockWidget *dock, int targetWidth) {
    const int separatorX =
            (dock->geometry().right() + window.centralWidget()->geometry().left()) / 2;
    const int separatorY = dock->geometry().center().y();
    const QPointF startPos(separatorX, separatorY);
    const QPointF endPos(targetWidth, separatorY);

    QHoverEvent hover(QEvent::HoverMove, startPos, window.mapToGlobal(startPos.toPoint()), startPos);
    QApplication::sendEvent(&window, &hover);
    pump(20);

    QMouseEvent press(QEvent::MouseButtonPress, startPos, window.mapToGlobal(startPos.toPoint()),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &press);
    pump(20);

    QMouseEvent move(QEvent::MouseMove, endPos, window.mapToGlobal(endPos.toPoint()),
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &move);
    pump(20);

    QMouseEvent release(QEvent::MouseButtonRelease, endPos, window.mapToGlobal(endPos.toPoint()),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &release);
    pump(40);
}

} // namespace

int main(int argc, char *argv[]) {
    QTemporaryDir storage;
    require(storage.isValid(), "cannot create isolated storage");
    qputenv("XDG_CONFIG_HOME", storage.path().toUtf8());
    qputenv("XDG_DATA_HOME", storage.path().toUtf8());
    Q_INIT_RESOURCE(qtermwidget);

    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("qshell-sidebar-width-test");
    QCoreApplication::setApplicationName("qshell-sidebar-width-test");

    MainWindow window;
    window.setWindowState(Qt::WindowNoState);
    window.resize(1920, 1080);
    window.show();
    pump(200);

    auto *dock = window.findChild<CollapsibleDockWidget *>();
    require(dock != nullptr, "missing session dock");
    require(dock->width() == CollapsibleDockWidget::DEFAULT_WIDTH,
            "initial session dock width should be default 300");

    // 1. Simulate screensaver / DPMS transient window shrink and wake restore.
    window.resize(351, 600);
    pump(60);
    require(dock->width() < CollapsibleDockWidget::DEFAULT_WIDTH,
            "narrow window should temporarily squeeze session dock");

    window.resize(1920, 1080);
    pump(80);
    require(dock->width() == CollapsibleDockWidget::DEFAULT_WIDTH,
            "session dock width did not restore after transient shrink");

    // 2. Partial squeeze (480px) followed by full restore.
    window.resize(480, 600);
    pump(60);
    require(dock->width() < CollapsibleDockWidget::DEFAULT_WIDTH,
            "480px window should squeeze session dock");
    window.resize(1920, 1080);
    pump(80);
    require(dock->width() == CollapsibleDockWidget::DEFAULT_WIDTH,
            "session dock width did not restore after partial squeeze");

    // 3. Explicit user drag via separator updates preferred width and survives shrink/restore.
    dragSessionDockSeparator(window, dock, 220);
    const int userWidth = dock->width();
    require(userWidth >= 210 && userWidth <= 230,
            "user separator drag did not resize session dock as expected");

    window.resize(351, 600);
    pump(60);
    require(dock->width() < userWidth,
            "narrow window should squeeze user-resized session dock");

    window.resize(1920, 1080);
    pump(80);
    require(dock->width() == userWidth,
            "session dock did not restore to user-dragged width after shrink");

    // 4. Collapsed dock stays collapsed across shrink/restore and expands to preferred width.
    auto *collapseButton = dock->findChild<QPushButton *>("collapseSidebar");
    require(collapseButton != nullptr, "missing collapse sidebar button");
    collapseButton->click();
    pump(60);
    require(dock->isCollapsed() && dock->width() == CollapsibleDockWidget::COLLAPSED_WIDTH,
            "session dock did not collapse");

    window.resize(351, 600);
    pump(60);
    window.resize(1920, 1080);
    pump(80);
    require(dock->isCollapsed() && dock->width() == CollapsibleDockWidget::COLLAPSED_WIDTH,
            "collapsed session dock should stay collapsed across window resize");

    collapseButton->click();
    pump(100);
    require(!dock->isCollapsed() && dock->width() == userWidth,
            "expanding session dock did not restore preferred user width");

    // 5. Search bar squeeze on narrow window restores when search bar closes.
    SessionData local;
    local.id = "sidebar-width-local";
    local.name = "Local";
    local.protocolType = ProtocolType::LocalShell;
    ConfigManager::instance()->addSession(local);
    require(window.openSessionById(local.id), "failed to open local session");
    pump(120);

    dragSessionDockSeparator(window, dock, 300);
    const int restoredUserWidth = dock->width();
    require(restoredUserWidth >= 290 && restoredUserWidth <= 310,
            "failed to drag session dock back near 300");

    window.resize(520, 600);
    pump(60);
    if (auto *terminal = window.getCurrentSession()) {
        terminal->toggleShowSearchBar();
        pump(80);
        require(dock->width() < restoredUserWidth,
                "search bar on narrow window should squeeze session dock");
        terminal->toggleShowSearchBar();
        pump(80);
        require(dock->width() == restoredUserWidth,
                "session dock did not restore after closing search bar");
    }

    for (auto *terminal : window.findChildren<BaseTerminal *>()) {
        terminal->disconnect();
    }
    qInfo() << "Sidebar width preservation checks passed";
    return 0;
}
