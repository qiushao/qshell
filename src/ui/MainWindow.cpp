#include "MainWindow.h"
#include "InterfaceTheme.h"
#include "SettingDialog.h"
#include "TerminalDisplay.h"
#include "command/CommandButtonBar.h"
#include "core/ConfigManager.h"
#include "core/LanguageManager.h"
#include "core/RemoteFileAccess.h"
#include "mcp/McpHttpServer.h"
#include "scriptengine/LuaScriptEngine.h"
#include "scriptengine/ScriptRunner.h"
#include "session/CollapsibleDockWidget.h"
#include "session/SessionTabWidget.h"
#include "session/SessionTreeWidget.h"
#include "session/SftpTextEditor.h"
#include "ui/command/CommandWindow.h"
#include "ui/terminal/DeviceTerminal.h"
#include "ui/terminal/BaseTerminal.h"
#include "ui/terminal/LocalTerminal.h"
#include "ui/terminal/SSHTerminal.h"
#include "ui/terminal/SerialTerminal.h"
#include "ui/terminal/X11Clipboard.h"

#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QFontInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>
#include <functional>
#include <memory>
#include <utility>

#if defined(Q_OS_WIN)
#include <qt_windows.h>
#endif

namespace {

class DraggablePushButton final : public QPushButton {
public:
    using QPushButton::QPushButton;

    void setDragFinishedCallback(
            std::function<void(const QPoint &)> callback) {
        dragFinishedCallback_ = std::move(callback);
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            dragging_ = true;
            moved_ = false;
            dragStartGlobalPosition_ =
                    event->globalPosition().toPoint();
            dragStartButtonPosition_ = pos();
        }
        QPushButton::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (!dragging_ ||
            !(event->buttons() & Qt::LeftButton)) {
            QPushButton::mouseMoveEvent(event);
            return;
        }

        const QPoint offset =
                event->globalPosition().toPoint() -
                dragStartGlobalPosition_;
        if (!moved_ &&
            offset.manhattanLength() <
                    QApplication::startDragDistance()) {
            QPushButton::mouseMoveEvent(event);
            return;
        }

        moved_ = true;
        setDown(false);
        QWidget *container = parentWidget();
        if (container != nullptr) {
            const QRect bounds = container->contentsRect();
            const QPoint target =
                    dragStartButtonPosition_ + offset;
            const int maxX =
                    bounds.left() +
                    qMax(0, bounds.width() - width());
            const int maxY =
                    bounds.top() +
                    qMax(0, bounds.height() - height());
            move(qBound(bounds.left(), target.x(), maxX),
                 qBound(bounds.top(), target.y(), maxY));
            raise();
        }
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && dragging_) {
            dragging_ = false;
            if (moved_) {
                moved_ = false;
                setDown(false);
                if (dragFinishedCallback_) {
                    dragFinishedCallback_(pos());
                }
                event->accept();
                return;
            }
        }
        QPushButton::mouseReleaseEvent(event);
    }

private:
    bool dragging_ = false;
    bool moved_ = false;
    QPoint dragStartGlobalPosition_;
    QPoint dragStartButtonPosition_;
    std::function<void(const QPoint &)>
            dragFinishedCallback_;
};

constexpr auto fullscreenExitButtonPositionKey =
        "fullscreenExitButtonPosition";

void restoreFullscreenExitButtonPosition(
        QPushButton *button, QWidget *window) {
    if (button == nullptr || window == nullptr) {
        return;
    }

    const int maxX =
            qMax(0, window->width() - button->width());
    const int maxY =
            qMax(0, window->height() - button->height());
    QSettings settings;
    const QVariant savedPosition =
            settings.value(fullscreenExitButtonPositionKey);
    if (savedPosition.canConvert<QPointF>()) {
        const QPointF normalizedPosition =
                savedPosition.toPointF();
        button->move(
                qRound(qBound(0.0, normalizedPosition.x(), 1.0) *
                       maxX),
                qRound(qBound(0.0, normalizedPosition.y(), 1.0) *
                       maxY));
        return;
    }

    button->move(qMax(0, maxX - 20), qMin(20, maxY));
}

void saveFullscreenExitButtonPosition(
        const QPushButton *button, const QWidget *window) {
    if (button == nullptr || window == nullptr) {
        return;
    }

    const int maxX =
            qMax(0, window->width() - button->width());
    const int maxY =
            qMax(0, window->height() - button->height());
    const QPointF normalizedPosition(
            maxX == 0
                    ? 0.0
                    : static_cast<double>(button->x()) / maxX,
            maxY == 0
                    ? 0.0
                    : static_cast<double>(button->y()) / maxY);
    QSettings settings;
    settings.setValue(fullscreenExitButtonPositionKey,
                      normalizedPosition);
    settings.sync();
}

QList<BaseTerminal *> terminalsInWidget(QWidget *widget) {
    if (widget == nullptr) {
        return {};
    }

    QList<BaseTerminal *> terminals =
            widget->findChildren<BaseTerminal *>();
    if (auto *terminal = qobject_cast<BaseTerminal *>(widget)) {
        terminals.prepend(terminal);
    }
    return terminals;
}

BaseTerminal *firstTerminalInWidget(QWidget *widget) {
    const QList<BaseTerminal *> terminals = terminalsInWidget(widget);
    return terminals.isEmpty() ? nullptr : terminals.first();
}

BaseTerminal *activeTerminalInWidget(QWidget *widget) {
    const QList<BaseTerminal *> terminals = terminalsInWidget(widget);
    for (BaseTerminal *terminal: terminals) {
        if (terminal->property("activeSplitPane").toBool()) {
            return terminal;
        }
    }
    return terminals.isEmpty() ? nullptr : terminals.first();
}

bool containsTerminal(QWidget *widget, BaseTerminal *terminal) {
    return widget != nullptr && terminal != nullptr && (widget == terminal || widget->isAncestorOf(terminal));
}

bool containsWidget(QWidget *root, QWidget *widget) {
    return root != nullptr && widget != nullptr &&
           (root == widget || root->isAncestorOf(widget));
}

bool isEmptySplitPane(QWidget *widget) {
    return widget != nullptr &&
           widget->property("emptySplitPane").toBool();
}

QWidget *firstEmptySplitPaneInWidget(QWidget *widget) {
    if (isEmptySplitPane(widget)) {
        return widget;
    }
    if (widget == nullptr) {
        return nullptr;
    }

    const QList<QWidget *> children = widget->findChildren<QWidget *>();
    for (QWidget *child: children) {
        if (isEmptySplitPane(child)) {
            return child;
        }
    }
    return nullptr;
}

void disconnectTerminals(QWidget *widget) {
    const QList<BaseTerminal *> terminals = terminalsInWidget(widget);
    for (BaseTerminal *terminal: terminals) {
        terminal->disconnect();
    }
}

void setSplitActionsEnabled(QWidget *widget, bool enabled) {
    const QList<BaseTerminal *> terminals = terminalsInWidget(widget);
    for (BaseTerminal *terminal: terminals) {
        terminal->setProperty("splitActionsEnabled", enabled);
    }
}

QSplitter *createTerminalSplitter(Qt::Orientation orientation) {
    auto *splitter = new QSplitter(orientation);
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(5);
    splitter->setOpaqueResize(true);
    return splitter;
}

void setEqualSplitterSizes(QSplitter *splitter) {
    if (splitter == nullptr || splitter->count() == 0) {
        return;
    }

    int availableSize = 0;
    const QList<int> currentSizes = splitter->sizes();
    for (const int size: currentSizes) {
        availableSize += size;
    }
    if (availableSize <= 0) {
        const int extent =
                splitter->orientation() == Qt::Horizontal
                        ? splitter->width()
                        : splitter->height();
        availableSize =
                extent - splitter->handleWidth() *
                                 (splitter->count() - 1);
    }
    if (availableSize <= 0) {
        return;
    }

    QList<int> equalSizes;
    const int baseSize = availableSize / splitter->count();
    int remainingSize = availableSize;
    for (int index = 0; index < splitter->count(); ++index) {
        const int size =
                index == splitter->count() - 1
                        ? remainingSize
                        : baseSize;
        equalSizes.append(size);
        remainingSize -= size;
    }
    splitter->setSizes(equalSizes);
}

void syncFullscreenContentGeometry(QWidget *window,
                                   QWidget *content) {
    if (window == nullptr || content == nullptr) {
        return;
    }

    const QRect contentGeometry = window->contentsRect();
    if (QLayout *layout = window->layout()) {
        layout->setGeometry(contentGeometry);
        layout->activate();
    }
    content->setGeometry(contentGeometry);

    QList<QSplitter *> splitters =
            content->findChildren<QSplitter *>();
    if (auto *rootSplitter =
                qobject_cast<QSplitter *>(content)) {
        splitters.prepend(rootSplitter);
    }
    for (QSplitter *splitter: splitters) {
        splitter->refresh();
    }
}

QString findLocalDocsDir() {
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList candidates = {
            QDir(appDir).filePath(QStringLiteral("docs/index.html")),
            QDir(appDir).filePath(QStringLiteral("../share/qshell/docs/index.html")),
            QDir(appDir).filePath(QStringLiteral("../Resources/docs/index.html")),
    };
    candidates.append(QStandardPaths::locateAll(
            QStandardPaths::GenericDataLocation,
            QStringLiteral("qshell/docs/index.html")));

    for (const QString &candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.isFile()) {
            return info.dir().canonicalPath();
        }
    }
    return {};
}

QByteArray docsContentType(const QString &filePath) {
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    if (suffix == QStringLiteral("html") || suffix == QStringLiteral("htm")) {
        return QByteArrayLiteral("text/html; charset=utf-8");
    }
    if (suffix == QStringLiteral("css")) {
        return QByteArrayLiteral("text/css; charset=utf-8");
    }
    if (suffix == QStringLiteral("js")) {
        return QByteArrayLiteral("application/javascript; charset=utf-8");
    }
    if (suffix == QStringLiteral("png")) {
        return QByteArrayLiteral("image/png");
    }
    if (suffix == QStringLiteral("svg")) {
        return QByteArrayLiteral("image/svg+xml");
    }
    if (suffix == QStringLiteral("jpg") || suffix == QStringLiteral("jpeg")) {
        return QByteArrayLiteral("image/jpeg");
    }
    if (suffix == QStringLiteral("ico")) {
        return QByteArrayLiteral("image/x-icon");
    }
    return QByteArrayLiteral("application/octet-stream");
}

class LocalDocsServer final : public QObject {
public:
    explicit LocalDocsServer(QObject *parent = nullptr) : QObject(parent) {
        connect(&server_, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *socket = server_.nextPendingConnection()) {
                handleSocket(socket);
            }
        });
    }

    QUrl ensureServing(const QString &docsRoot) {
        if (docsRoot.isEmpty()) {
            return {};
        }
        docsRoot_ = docsRoot;
        if (!server_.isListening() && !server_.listen(QHostAddress::LocalHost, 0)) {
            return {};
        }
        return {QStringLiteral("http://127.0.0.1:%1/index.html").arg(server_.serverPort())};
    }

private:
    void handleSocket(QTcpSocket *socket) {
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        auto buffer = std::make_shared<QByteArray>();
        auto handled = std::make_shared<bool>(false);
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer, handled]() {
            if (*handled) {
                return;
            }
            buffer->append(socket->readAll());
            constexpr qsizetype maxHeaderBytes = 16 * 1024;
            const qsizetype headerEnd = buffer->indexOf("\r\n\r\n");
            if (headerEnd < 0) {
                if (buffer->size() > maxHeaderBytes) {
                    *handled = true;
                    writeResponse(socket, 400, "Bad Request", "text/plain; charset=utf-8", "Bad Request", false);
                }
                return;
            }
            *handled = true;
            serveRequest(socket, buffer->left(headerEnd));
        });
    }

    void serveRequest(QTcpSocket *socket, const QByteArray &headerBlock) const {
        const qsizetype lineEnd = headerBlock.indexOf("\r\n");
        const QByteArray requestLine = lineEnd >= 0 ? headerBlock.left(lineEnd) : headerBlock;
        const QList<QByteArray> parts = requestLine.split(' ');
        if (parts.size() < 2) {
            writeResponse(socket, 400, "Bad Request", "text/plain; charset=utf-8", "Bad Request", false);
            return;
        }

        const QByteArray &method = parts.at(0);
        const bool headOnly = (method == "HEAD");
        if (method != "GET" && !headOnly) {
            writeResponse(socket, 405, "Method Not Allowed", "text/plain; charset=utf-8", "Method Not Allowed", false);
            return;
        }

        QByteArray rawTarget = parts.at(1);
        const qsizetype queryPos = rawTarget.indexOf('?');
        if (queryPos >= 0) {
            rawTarget = rawTarget.left(queryPos);
        }
        QString relPath = QUrl::fromPercentEncoding(rawTarget);
        if (relPath.isEmpty() || relPath == QStringLiteral("/")) {
            relPath = QStringLiteral("/index.html");
        } else if (relPath.endsWith(QLatin1Char('/'))) {
            relPath += QStringLiteral("index.html");
        }

        if (!relPath.startsWith(QLatin1Char('/')) ||
            relPath.contains(QStringLiteral("..")) ||
            relPath.contains(QLatin1Char('\\')) ||
            relPath.contains(QChar('\0'))) {
            writeResponse(socket, 403, "Forbidden", "text/plain; charset=utf-8", "Forbidden", headOnly);
            return;
        }

        const QFileInfo fileInfo(docsRoot_ + relPath);
        const QString canonicalFile = fileInfo.canonicalFilePath();
        const QString rootPrefix = docsRoot_.endsWith(QLatin1Char('/'))
                                           ? docsRoot_
                                           : docsRoot_ + QLatin1Char('/');
        if (!fileInfo.isFile() || !canonicalFile.startsWith(rootPrefix)) {
            writeResponse(socket, 404, "Not Found", "text/plain; charset=utf-8", "Not Found", headOnly);
            return;
        }

        QFile file(canonicalFile);
        if (!file.open(QIODevice::ReadOnly)) {
            writeResponse(socket, 500, "Internal Server Error", "text/plain; charset=utf-8", "Failed to read file", headOnly);
            return;
        }
        const QByteArray body = file.readAll();
        writeResponse(socket, 200, "OK", docsContentType(canonicalFile), body, headOnly);
    }

    static void writeResponse(QTcpSocket *socket,
                              int statusCode,
                              const QByteArray &statusText,
                              const QByteArray &contentType,
                              const QByteArray &body,
                              bool headOnly) {
        QByteArray response;
        response += "HTTP/1.1 " + QByteArray::number(statusCode) + ' ' + statusText + "\r\n";
        response += "Content-Type: " + contentType + "\r\n";
        response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        response += "Cache-Control: no-cache\r\n";
        response += "Connection: close\r\n\r\n";
        if (!headOnly) {
            response += body;
        }
        socket->write(response);
        socket->disconnectFromHost();
    }

    QTcpServer server_;
    QString docsRoot_;
};

}// namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent) {
    setWindowState(Qt::WindowMaximized);
    setContextMenuPolicy(Qt::NoContextMenu);
    QIcon windowIcon(":/images/application.png");
    setWindowIcon(windowIcon);

    InterfaceTheme::apply(ConfigManager::instance()->globalSettings().interfaceTheme);
    connect(ConfigManager::instance(), &ConfigManager::interfaceThemeChanged, this,
            [](const QString &theme) {
                if (!InterfaceTheme::isApplying()) {
                    InterfaceTheme::apply(theme);
                }
            });
    initLuaEngine();
    initActions();
    initMenu();
    initToolbar();
    initSessionTree();
    initTableWidget();
    initCommandWindow();
    initButtonBar();
    restoreLayoutState();
    initMcpServer();

#if defined(Q_OS_WIN)
    qApp->installNativeEventFilter(this);
#endif
}

MainWindow::~MainWindow() {
    qDebug() << "~MainWindow";
#if defined(Q_OS_WIN)
    qApp->removeNativeEventFilter(this);
#endif
}

void MainWindow::initLuaEngine() {
    luaEngine_ = new LuaScriptEngine(this);
    QObject::connect(luaEngine_, &LuaScriptEngine::scriptFinished, this, [this]() {
        qDebug() << "Running script finished";
        stopScriptAction_->setEnabled(false);
        runLuaScriptAction_->setEnabled(true);
    });
    QObject::connect(luaEngine_, &LuaScriptEngine::scriptError, this, [this](const QString &error) {
        if (shuttingDown_) return;
        qDebug() << "Running script error";
        stopScriptAction_->setEnabled(false);
        runLuaScriptAction_->setEnabled(true);
        QMessageBox::warning(this, tr("脚本执行错误"), error);
    });
}

void MainWindow::initTableWidget() {
    tabWidget_ = new SessionTabWidget(this);
    tabWidget_->setTabsClosable(true);
    tabWidget_->setMovable(true);
    auto *workspace = new QStackedWidget(this);
    auto *empty = new QWidget(workspace);
    empty->setObjectName(QStringLiteral("emptyWorkspace"));
    auto *layout = new QVBoxLayout(empty);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(10);
    layout->addStretch();
    auto *mark = new QLabel(empty);
    InterfaceTheme::bind(mark, [mark, this](bool dark) {
        mark->setPixmap(InterfaceTheme::icon(QStringLiteral("settings_terminal"), dark)
                                .pixmap(QSize(48, 48), devicePixelRatioF()));
    });
    layout->addWidget(mark, 0, Qt::AlignHCenter);
    workspaceTitle_ = new QLabel(tr("No open sessions"), empty);
    workspaceTitle_->setObjectName(QStringLiteral("workspaceTitle"));
    auto titleFont = workspaceTitle_->font();
    titleFont.setPointSizeF(QFontInfo(titleFont).pointSizeF() * 1.5);
    workspaceTitle_->setFont(titleFont);
    layout->addWidget(workspaceTitle_, 0, Qt::AlignHCenter);
    workspaceHint_ = new QLabel(tr("Double-click a session in the sidebar to open it."), empty);
    workspaceHint_->setObjectName(QStringLiteral("workspaceHint"));
    workspaceHint_->setWordWrap(true);
    workspaceHint_->setAlignment(Qt::AlignCenter);
    layout->addWidget(workspaceHint_);
    layout->addSpacing(6);
    newSessionButton_ = new QPushButton(SessionTreeWidget::tr("New Session..."), empty);
    newSessionButton_->setObjectName(QStringLiteral("newSession"));
    connect(newSessionButton_, &QPushButton::clicked, sessionTree_, &SessionTreeWidget::createNewSession);
    layout->addWidget(newSessionButton_, 0, Qt::AlignHCenter);
    layout->addStretch();
    workspace->addWidget(empty);
    workspace->addWidget(tabWidget_);
    setCentralWidget(workspace);
    workspace->setCurrentWidget(empty);
    connect(tabWidget_->tabBar(), &QTabBar::currentChanged, workspace, [workspace, empty, this](int index) {
        workspace->setCurrentWidget(index < 0 ? empty : static_cast<QWidget *>(tabWidget_));
    });

    connect(tabWidget_, &QTabWidget::currentChanged, this, &MainWindow::onTabChanged);
    connect(tabWidget_, &QTabWidget::tabCloseRequested, this, &MainWindow::onTabCloseRequested);
    connect(tabWidget_, &SessionTabWidget::splitRequested,
            this, &MainWindow::onTabSplitRequested);
    connect(qApp, &QApplication::focusChanged,
            this, [this](QWidget *, QWidget *focusedWidget) {
                BaseTerminal *terminal =
                        terminalForWidget(focusedWidget);
                if (terminal != nullptr) {
                    onTerminalActivated(terminal);
                }
            });
}

void MainWindow::showEvent(QShowEvent *event) {
    QMainWindow::showEvent(event);
    if (firstShow_) {
        firstShow_ = false;
        if (QWindow *handle = windowHandle()) {
            connect(handle, &QWindow::screenChanged, this,
                    [this](QScreen *) { scheduleRestoreSessionDockWidth(); },
                    Qt::UniqueConnection);
        }
        QTimer::singleShot(100, this, &MainWindow::restoreLayoutState);
    } else {
        scheduleRestoreSessionDockWidth();
    }
}

bool MainWindow::runScriptAtStartup(const QString &scriptPath, const QStringList &scriptArgs) {
    if (scriptPath.isEmpty()) {
        qWarning() << "Startup script path is empty";
        return false;
    }

    if (!QFile::exists(scriptPath)) {
        qWarning() << "Startup script does not exist:" << scriptPath;
        return false;
    }

    runScript(scriptPath, scriptArgs);
    return true;
}

void MainWindow::onOpenSession(const QString &sessionId) {
    openSessionById(sessionId);
}

void MainWindow::onSessionDisconnected(BaseTerminal *terminal) {
    if (terminal == nullptr) {
        return;
    }

    terminal->disconnect();
    const int index = tabIndexForTerminal(terminal);
    if (index >= 0) {
        tabWidget_->setTabIcon(index, disconnectStateIcon_);
    }
    if (terminal == currentTab_) {
        setCurrentTerminal(terminal);
    }
}

void MainWindow::onSessionConnected(BaseTerminal *terminal) {
    const int index = tabIndexForTerminal(terminal);
    if (index >= 0) {
        tabWidget_->setTabIcon(index, connectStateIcon_);
    }
    if (terminal == currentTab_) {
        setCurrentTerminal(terminal);
    }
}

void MainWindow::initSessionTree() {
    sessionTree_ = new SessionTreeWidget(this);
    sessionDock_ = new CollapsibleDockWidget(sessionTree_, this);
    addDockWidget(Qt::LeftDockWidgetArea, sessionDock_);
    sessionDock_->setFeatures(QDockWidget::DockWidgetMovable);
    sessionDock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    sessionDock_->installEventFilter(this);

    sessionDockRestoreTimer_ = new QTimer(this);
    sessionDockRestoreTimer_->setSingleShot(true);
    connect(sessionDockRestoreTimer_, &QTimer::timeout,
            this, &MainWindow::restoreSessionDockWidth);
    connect(sessionDock_, &QDockWidget::topLevelChanged,
            this, [this](bool topLevel) {
                if (!topLevel) {
                    scheduleRestoreSessionDockWidth();
                }
            });
    connect(sessionDock_, &QDockWidget::dockLocationChanged,
            this, [this](Qt::DockWidgetArea) {
                scheduleRestoreSessionDockWidth();
            });

    connect(sessionTree_, &SessionTreeWidget::openSession,
            this, &MainWindow::onOpenSession);
}

void MainWindow::initCommandWindow() {
    commandWindowDock_ = new QDockWidget(tr("Command Window"), this);
    commandWindow_ = new CommandWindow(this);
    commandWindowDock_->setWidget(commandWindow_);
    commandWindowDock_->setFeatures(QDockWidget::NoDockWidgetFeatures);
    addDockWidget(Qt::BottomDockWidgetArea, commandWindowDock_);
    resizeDocks({commandWindowDock_}, {80}, Qt::Vertical);

    // 隐藏标题栏
    QWidget *titleBar = commandWindowDock_->titleBarWidget();
    auto *emptyWidget = new QWidget();
    commandWindowDock_->setTitleBarWidget(emptyWidget);
    delete titleBar;

    // 连接命令发送信号
    connect(commandWindow_, &CommandWindow::commandSend,
            this, &MainWindow::onCommandSend);
}

void MainWindow::initButtonBar() {
    commandButtonBar_ = new CommandButtonBar(this);
    commandButtonBar_->setMovable(false);
    addToolBar(Qt::BottomToolBarArea, commandButtonBar_);

    // 连接命令触发信号
    connect(commandButtonBar_, &CommandButtonBar::commandTriggered,
            this, [this](const QString &command) {
                onCommandSend(command);
                if (currentTab_) {
                    currentTab_->setFocus();
                }
            });
}

void MainWindow::initMcpServer() {
    mcpServer_ = new McpHttpServer(this, this);
    connect(ConfigManager::instance(), &ConfigManager::globalSettingsChanged,
            this, &MainWindow::syncMcpServer);
    syncMcpServer();
}

void MainWindow::syncMcpServer() {
    if (mcpServer_ == nullptr) {
        return;
    }

    GlobalSettings settings = ConfigManager::instance()->globalSettings();
    if (!settings.mcpEnabled) {
        mcpServer_->stop();
        return;
    }

    if (settings.mcpBearerToken.trimmed().isEmpty()) {
        settings.mcpBearerToken = ConfigManager::generateMcpBearerToken();
        ConfigManager::instance()->setGlobalSettings(settings);
        return;
    }

    QString errorMessage;
    if (!mcpServer_->start(settings.mcpPort, settings.mcpBearerToken, &errorMessage)) {
        qWarning() << "Failed to start MCP server:" << errorMessage;
        return;
    }

    qDebug() << "MCP server listening at" << mcpServer_->endpointUrl();
}

void MainWindow::restoreLayoutState() {
    auto config = ConfigManager::instance();
    auto layout = config->getWindowLayout();
    if (!layout.showToolBar) {
        toolBar_->hide();
        toggleToolbarAction_->setIcon(toggleOffIcon_);
    }

    if (!layout.showSessions) {
        sessionDock_->hide();
        toggleSessionManagerAction_->setIcon(toggleOffIcon_);
    }

    if (!layout.showCommandWindow) {
        commandWindowDock_->hide();
        toggleCommandWindowAction_->setIcon(toggleOffIcon_);
    }

    if (!layout.showCommandButton) {
        commandButtonBar_->hide();
        toggleCommandButtonAction_->setIcon(toggleOffIcon_);
    }

    applyPreferredSessionDockWidth(CollapsibleDockWidget::DEFAULT_WIDTH);
}

bool MainWindow::event(QEvent *event) {
    if (event->type() == QEvent::MouseButtonPress) {
        if (const auto *mouseEvent = dynamic_cast<const QMouseEvent *>(event);
            mouseEvent != nullptr && mouseEvent->button() == Qt::LeftButton &&
            isPointOnSessionDockSeparator(mouseEvent->position().toPoint())) {
            draggingSessionDockSeparator_ = true;
            sessionDockWidthBeforeDrag_ = sessionDock_->width();
            if (sessionDockRestoreTimer_ != nullptr) {
                sessionDockRestoreTimer_->stop();
            }
        }
    }

    const bool handled = QMainWindow::event(event);

    if (draggingSessionDockSeparator_) {
        if (event->type() == QEvent::MouseMove || event->type() == QEvent::MouseButtonRelease) {
            if (sessionDock_ != nullptr && sessionDock_->isVisible() &&
                !sessionDock_->isFloating() && !sessionDock_->isCollapsed() &&
                sessionDock_->width() != sessionDockWidthBeforeDrag_) {
                updatePreferredSessionDockWidth(sessionDock_->width());
                sessionDockWidthBeforeDrag_ = sessionDock_->width();
            }
        }
        if (event->type() == QEvent::WindowDeactivate || event->type() == QEvent::UngrabMouse) {
            draggingSessionDockSeparator_ = false;
        } else if (event->type() == QEvent::MouseButtonRelease) {
            if (const auto *mouseEvent = dynamic_cast<const QMouseEvent *>(event);
                mouseEvent != nullptr && mouseEvent->button() == Qt::LeftButton) {
                draggingSessionDockSeparator_ = false;
            }
        }
    } else if (event->type() == QEvent::LayoutRequest && !restoringSessionDockWidth_ &&
               sessionDock_ != nullptr && sessionDock_->isVisible() &&
               !sessionDock_->isFloating() && !sessionDock_->isCollapsed() &&
               sessionDock_->width() != preferredSessionDockWidth_) {
        scheduleRestoreSessionDockWidth();
    }

    return handled;
}

void MainWindow::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    if (!draggingSessionDockSeparator_) {
        scheduleRestoreSessionDockWidth();
    }
}

bool MainWindow::isPointOnSessionDockSeparator(const QPoint &pos) const {
    if (sessionDock_ == nullptr || !sessionDock_->isVisible() ||
        sessionDock_->isFloating() || sessionDock_->isCollapsed()) {
        return false;
    }
    const QRect dockRect = sessionDock_->geometry();
    if (pos.y() < dockRect.top() || pos.y() > dockRect.bottom()) {
        return false;
    }
    if (cursor().shape() == Qt::SplitHCursor) {
        return true;
    }
    const int separatorExtent =
            style() != nullptr ? style()->pixelMetric(QStyle::PM_DockWidgetSeparatorExtent, nullptr, this) : 4;
    const int margin = qMax(8, separatorExtent + 4);
    const Qt::DockWidgetArea area = dockWidgetArea(sessionDock_);
    if (area == Qt::LeftDockWidgetArea) {
        return qAbs(pos.x() - dockRect.right()) <= margin;
    }
    if (area == Qt::RightDockWidgetArea) {
        return qAbs(pos.x() - dockRect.left()) <= margin;
    }
    return false;
}

void MainWindow::updatePreferredSessionDockWidth(int width) {
    preferredSessionDockWidth_ =
            qBound(CollapsibleDockWidget::MIN_WIDTH, width, CollapsibleDockWidget::MAX_WIDTH);
    if (sessionDock_ != nullptr) {
        sessionDock_->setExpandedWidth(preferredSessionDockWidth_);
    }
    lastSessionDockRestoreAttempt_ = {};
}

void MainWindow::applyPreferredSessionDockWidth(int width) {
    updatePreferredSessionDockWidth(width);
    if (sessionDock_ == nullptr || sessionDock_->isCollapsed() || sessionDock_->isFloating()) {
        return;
    }
    const QScopedValueRollback<bool> guard(restoringSessionDockWidth_, true);
    resizeDocks({sessionDock_}, {preferredSessionDockWidth_}, Qt::Horizontal);
}

void MainWindow::scheduleRestoreSessionDockWidth() {
    if (sessionDockRestoreTimer_ == nullptr || draggingSessionDockSeparator_ ||
        restoringSessionDockWidth_ || sessionDock_ == nullptr ||
        sessionDock_->isCollapsed() || sessionDock_->isFloating() ||
        !sessionDock_->isVisible() || isMinimized()) {
        return;
    }
    if (!sessionDockRestoreTimer_->isActive()) {
        sessionDockRestoreTimer_->start(0);
    }
}

void MainWindow::restoreSessionDockWidth() {
    if (sessionDock_ == nullptr || draggingSessionDockSeparator_ ||
        restoringSessionDockWidth_ || !sessionDock_->isVisible() ||
        sessionDock_->isFloating() || sessionDock_->isCollapsed() || isMinimized()) {
        return;
    }
    if (sessionDock_->width() == preferredSessionDockWidth_) {
        lastSessionDockRestoreAttempt_ = {};
        return;
    }
    const int centralMinWidth =
            centralWidget() != nullptr
                    ? qMax(centralWidget()->minimumWidth(), centralWidget()->minimumSizeHint().width())
                    : 0;
    const SessionDockRestoreAttempt attempt{width(), centralMinWidth, preferredSessionDockWidth_};
    if (attempt == lastSessionDockRestoreAttempt_) {
        return;
    }
    lastSessionDockRestoreAttempt_ = attempt;
    const QScopedValueRollback<bool> guard(restoringSessionDockWidth_, true);
    resizeDocks({sessionDock_}, {preferredSessionDockWidth_}, Qt::Horizontal);
    if (sessionDock_->width() == preferredSessionDockWidth_) {
        lastSessionDockRestoreAttempt_ = {};
    }
}

void MainWindow::onTabChanged(int index) {
    if (index < 0) {
        setCurrentTerminal(nullptr);
        return;
    }

    QWidget *root = tabWidget_->widget(index);
    if (activeEmptySplitPane_ != nullptr) {
        if (containsWidget(root, activeEmptySplitPane_)) {
            setCurrentTerminal(nullptr);
            return;
        }
        setActiveEmptySplitPane(nullptr);
    }

    BaseTerminal *focusedTerminal =
            terminalForWidget(QApplication::focusWidget());
    if (!containsTerminal(root, focusedTerminal)) {
        focusedTerminal = activeTerminalInWidget(root);
    }
    setCurrentTerminal(focusedTerminal);
}

void MainWindow::onTabCloseRequested(int index) {
    if (index < 0 || index >= tabWidget_->count()) {
        return;
    }

    QWidget *widget = tabWidget_->widget(index);
    if (containsWidget(widget, activeEmptySplitPane_)) {
        setActiveEmptySplitPane(nullptr);
    }
    if (containsTerminal(widget, currentTab_)) {
        currentTab_ = nullptr;
    }
    disconnectTerminals(widget);
    tabWidget_->removeTab(index);
    delete widget;

    if (tabWidget_->count() == 0) {
        setCurrentTerminal(nullptr);
    } else {
        onTabChanged(tabWidget_->currentIndex());
    }
}

void MainWindow::onTabSplitRequested(int index,
                                     Qt::Orientation orientation) {
    if (index < 0 || index >= tabWidget_->count()) {
        return;
    }

    QWidget *root = tabWidget_->widget(index);
    BaseTerminal *terminal = currentTab_;
    if (!containsTerminal(root, terminal)) {
        terminal = activeTerminalInWidget(root);
    }
    onSplitRequested(terminal, orientation);
}

void MainWindow::onCommandSend(const QString &command) {
    sendTextToCurrent(command, true);
}

void MainWindow::initActions() {
    toggleOnIcon_ = InterfaceTheme::icon(QStringLiteral("toggle_on"));
    toggleOffIcon_ = InterfaceTheme::icon(QStringLiteral("toggle_off"));
    settingsAction_ = new QAction(tr("Setting"), this);
    connect(settingsAction_, &QAction::triggered, this, &MainWindow::onSettingsAction);

    importConfigAction_ = new QAction(tr("Import Config..."), this);
    connect(importConfigAction_, &QAction::triggered, this, &MainWindow::onImportConfigAction);

    exportConfigAction_ = new QAction(tr("Export Config..."), this);
    connect(exportConfigAction_, &QAction::triggered, this, &MainWindow::onExportConfigAction);

    connectAction_ = new QAction(tr("Connect"), this);
    connectAction_->setEnabled(false);
    connect(connectAction_, &QAction::triggered, this, &MainWindow::onConnectAction);

    disConnectAction_ = new QAction(tr("Disconnect"), this);
    disConnectAction_->setEnabled(false);
    connect(disConnectAction_, &QAction::triggered, this, &MainWindow::onDisconnectAction);

    exitAction_ = new QAction(InterfaceTheme::icon(QStringLiteral("exit")), tr("Exit"), this);
    connect(exitAction_, &QAction::triggered, this, &MainWindow::onExitAction);


    copySelectedAction_ = new QAction(tr("Copy Selected"), this);
    connect(copySelectedAction_, &QAction::triggered, this, &MainWindow::onCopySelectedAction);
    copySelectedAction_->setShortcut(QApplication::translate("MainWindow", "Ctrl+Shift+C", nullptr));

    copyAllAction_ = new QAction(tr("Copy All"), this);
    connect(copyAllAction_, &QAction::triggered, this, &MainWindow::onCopyAllAction);
    copyAllAction_->setShortcut(QApplication::translate("MainWindow", "Ctrl+Shift+A", nullptr));

    pasteAction_ = new QAction(tr("Paste"), this);
    connect(pasteAction_, &QAction::triggered, this, &MainWindow::onPasteAction);
    pasteAction_->setShortcut(QApplication::translate("MainWindow", "Ctrl+Shift+V", nullptr));

    findAction_ = new QAction(tr("Find"), this);
    connect(findAction_, &QAction::triggered, this, &MainWindow::onFindAction);
    findAction_->setShortcut(QApplication::translate("MainWindow", "Ctrl+F", nullptr));

    clearScreenAction_ = new QAction(tr("Clear Screen"), this);
    connect(clearScreenAction_, &QAction::triggered, this, &MainWindow::onClearScreenAction);
    clearScreenAction_->setShortcut(QApplication::translate("MainWindow", "Ctrl+Shift+X", nullptr));

    toggleToolbarAction_ = new QAction(toggleOnIcon_, tr("Toolbar"), this);
    connect(toggleToolbarAction_, &QAction::triggered, this, &MainWindow::onToggleToolbarAction);

    toggleSessionManagerAction_ = new QAction(toggleOnIcon_, tr("Session Manager"), this);
    connect(toggleSessionManagerAction_, &QAction::triggered, this, &MainWindow::onToggleSessionManagerAction);

    toggleCommandWindowAction_ = new QAction(toggleOnIcon_, tr("Command Window"), this);
    connect(toggleCommandWindowAction_, &QAction::triggered, this, &MainWindow::onToggleCommandWindowAction);

    toggleCommandButtonAction_ = new QAction(toggleOnIcon_, tr("Command Button"), this);
    connect(toggleCommandButtonAction_, &QAction::triggered, this, &MainWindow::onToggleCommandButtonAction);

    fullscreenAction_ = new QAction(tr("Fullscreen"), this);
    fullscreenAction_->setShortcut(QApplication::translate("MainWindow", "F11", nullptr));
    connect(fullscreenAction_, &QAction::triggered, this, &MainWindow::onFullscreenAction);

    // Script actions
    runLuaScriptAction_ = new QAction(tr("Run Lua Script..."), this);
    connect(runLuaScriptAction_, &QAction::triggered, this, &MainWindow::onRunLuaScriptAction);

    stopScriptAction_ = new QAction(tr("Stop Script"), this);
    stopScriptAction_->setEnabled(false);
    connect(stopScriptAction_, &QAction::triggered, this, &MainWindow::onStopScriptAction);

    // Help actions
    docAction_ = new QAction(tr("Documentation"), this);
    connect(docAction_, &QAction::triggered, this, &MainWindow::onDocAction);

    aboutAction_ = new QAction(tr("About"), this);
    connect(aboutAction_, &QAction::triggered, this, &MainWindow::onAboutAction);
}

void MainWindow::initMenu() {
    mainMenuBar_ = new QMenuBar(this);
    setMenuBar(mainMenuBar_);

    fileMenu_ = new QMenu(tr("File"), mainMenuBar_);
    mainMenuBar_->addAction(fileMenu_->menuAction());
    fileMenu_->addAction(settingsAction_);
    fileMenu_->addSeparator();
    fileMenu_->addAction(importConfigAction_);
    fileMenu_->addAction(exportConfigAction_);
    fileMenu_->addSeparator();
    fileMenu_->addAction(connectAction_);
    fileMenu_->addAction(disConnectAction_);
    fileTransferMenu_ = fileMenu_->addMenu(tr("文件传输"));
    fileMenu_->addSeparator();
    fileMenu_->addAction(exitAction_);
    connect(fileMenu_, &QMenu::aboutToShow,
            this, &MainWindow::updateFileTransferMenu);

    editMenu_ = new QMenu(tr("Edit"), mainMenuBar_);
    mainMenuBar_->addAction(editMenu_->menuAction());
    editMenu_->addAction(copySelectedAction_);
    editMenu_->addAction(copyAllAction_);
    editMenu_->addAction(pasteAction_);
    editMenu_->addAction(findAction_);
    editMenu_->addAction(clearScreenAction_);

    viewMenu_ = new QMenu(tr("View"), mainMenuBar_);
    mainMenuBar_->addAction(viewMenu_->menuAction());
    viewMenu_->addAction(toggleToolbarAction_);
    viewMenu_->addAction(toggleSessionManagerAction_);
    viewMenu_->addAction(toggleCommandWindowAction_);
    viewMenu_->addAction(toggleCommandButtonAction_);
    viewMenu_->addSeparator();
    viewMenu_->addAction(fullscreenAction_);

    // Script menu
    scriptMenu_ = new QMenu(tr("Script"), mainMenuBar_);
    mainMenuBar_->addAction(scriptMenu_->menuAction());
    scriptMenu_->addAction(runLuaScriptAction_);
    scriptMenu_->addAction(stopScriptAction_);
    scriptMenu_->addSeparator();
    recentScriptMenu_ = scriptMenu_->addMenu(tr("Recent Scripts"));
    loadRecentScripts();
    updateRecentScriptsMenu();

    languageMenu_ = mainMenuBar_->addMenu(tr("Language"));
    languageMenu_->setObjectName("languageMenu");
    auto *languageGroup = new QActionGroup(this);
    const QList<QPair<QString, QString>> languages = {
            {"zh_CN", QStringLiteral("简体中文")},
            {"zh_TW", QStringLiteral("繁體中文")},
            {"en", QStringLiteral("English")}};
    for (const auto &language : languages) {
        auto *action = languageMenu_->addAction(language.second);
        action->setData(language.first);
        action->setCheckable(true);
        action->setChecked(language.first == LanguageManager::instance()->language());
        languageGroup->addAction(action);
        connect(action, &QAction::triggered, this, [language]() {
            LanguageManager::instance()->setLanguage(language.first);
        });
    }

    helpMenu_ = new QMenu(tr("Help"), mainMenuBar_);
    mainMenuBar_->addAction(helpMenu_->menuAction());
    helpMenu_->addAction(docAction_);
    helpMenu_->addSeparator();
    helpMenu_->addAction(aboutAction_);
}

void MainWindow::retranslateUi() {
    workspaceTitle_->setText(tr("No open sessions"));
    workspaceHint_->setText(tr("Double-click a session in the sidebar to open it."));
    newSessionButton_->setText(SessionTreeWidget::tr("New Session..."));
    settingsAction_->setText(tr("Setting"));
    importConfigAction_->setText(tr("Import Config..."));
    exportConfigAction_->setText(tr("Export Config..."));
    connectAction_->setText(tr("Connect"));
    disConnectAction_->setText(tr("Disconnect"));
    exitAction_->setText(tr("Exit"));
    copySelectedAction_->setText(tr("Copy Selected"));
    copyAllAction_->setText(tr("Copy All"));
    pasteAction_->setText(tr("Paste"));
    findAction_->setText(tr("Find"));
    clearScreenAction_->setText(tr("Clear Screen"));
    toggleToolbarAction_->setText(tr("Toolbar"));
    toggleSessionManagerAction_->setText(tr("Session Manager"));
    toggleCommandWindowAction_->setText(tr("Command Window"));
    toggleCommandButtonAction_->setText(tr("Command Button"));
    fullscreenAction_->setText(tr("Fullscreen"));
    runLuaScriptAction_->setText(tr("Run Lua Script..."));
    stopScriptAction_->setText(tr("Stop Script"));
    docAction_->setText(tr("Documentation"));
    aboutAction_->setText(tr("About"));
    fileMenu_->setTitle(tr("File"));
    editMenu_->setTitle(tr("Edit"));
    viewMenu_->setTitle(tr("View"));
    scriptMenu_->setTitle(tr("Script"));
    helpMenu_->setTitle(tr("Help"));
    languageMenu_->setTitle(tr("Language"));
    recentScriptMenu_->setTitle(tr("Recent Scripts"));
    fileTransferMenu_->setTitle(tr("文件传输"));
    commandWindowDock_->setWindowTitle(tr("Command Window"));
    for (auto *action : languageMenu_->actions()) {
        action->setChecked(action->data().toString() == LanguageManager::instance()->language());
    }
    updateRecentScriptsMenu();
    updateFileTransferMenu();
    for (auto *label : findChildren<QLabel *>("emptySplitLabel")) {
        label->setText(tr("空分屏\n\n请选中此区域，然后从会话列表打开会话"));
    }
    if (fullscreenWindow_ != nullptr) {
        if (auto *button = fullscreenWindow_->findChild<QPushButton *>("exitFullscreenBtn")) {
            button->setToolTip(tr("Exit Fullscreen (Esc)"));
        }
    }
}

void MainWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::LanguageChange && commandWindowDock_ != nullptr) {
        retranslateUi();
    } else if (event->type() == QEvent::ApplicationPaletteChange) {
        InterfaceTheme::refreshSystemTheme();
    } else if (event->type() == QEvent::WindowStateChange ||
               event->type() == QEvent::ScreenChangeInternal ||
               event->type() == QEvent::StyleChange ||
               event->type() == QEvent::FontChange) {
        scheduleRestoreSessionDockWidth();
    }
}

void MainWindow::updateFileTransferMenu() {
    fileTransferMenu_->clear();
    fileTransferMenu_->setEnabled(currentTab_ != nullptr);
    if (currentTab_ != nullptr) {
        currentTab_->populateFileTransferMenu(fileTransferMenu_);
    }
}

void MainWindow::initToolbar() {
    toolBar_ = new QToolBar(this);
    toolBar_->setObjectName(QStringLiteral("sessionToolbar"));
    toolBar_->setIconSize(QSize(16, 16));
    toolBar_->setMovable(false);
    addToolBar(Qt::TopToolBarArea, toolBar_);
    toolBar_->addAction(connectAction_);
    toolBar_->addAction(disConnectAction_);
    toolBar_->addSeparator();
    toolBar_->addAction(copyAllAction_);
    toolBar_->addAction(copySelectedAction_);
    toolBar_->addAction(pasteAction_);
    toolBar_->addSeparator();
    toolBar_->addAction(findAction_);
    toolBar_->addAction(clearScreenAction_);
    // 添加弹性空白，将后面的控件推到右边
    auto *spacer = new QWidget(this);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolBar_->addWidget(spacer);
    toolBar_->addAction(settingsAction_);
    toolBar_->addAction(fullscreenAction_);
    InterfaceTheme::bind(toolBar_, [this](bool dark) {
        const auto icon = [dark](const QString &name) { return InterfaceTheme::icon(name, dark); };
        settingsAction_->setIcon(icon(QStringLiteral("setting")));
        connectAction_->setIcon(icon(QStringLiteral("connect")));
        disConnectAction_->setIcon(icon(QStringLiteral("disconnect")));
        exitAction_->setIcon(icon(QStringLiteral("exit")));
        copySelectedAction_->setIcon(icon(QStringLiteral("copy")));
        copyAllAction_->setIcon(icon(QStringLiteral("copy_all")));
        pasteAction_->setIcon(icon(QStringLiteral("paste")));
        findAction_->setIcon(icon(QStringLiteral("find")));
        clearScreenAction_->setIcon(icon(QStringLiteral("clear")));
        fullscreenAction_->setIcon(icon(QStringLiteral("fullscreen")));
        const auto previousToggleOn = toggleOnIcon_.cacheKey();
        toggleOnIcon_ = icon(QStringLiteral("toggle_on"));
        toggleOffIcon_ = icon(QStringLiteral("toggle_off"));
        for (auto *action : {toggleToolbarAction_, toggleSessionManagerAction_,
                             toggleCommandWindowAction_, toggleCommandButtonAction_}) {
            if (action != nullptr) {
                const bool on = action->icon().cacheKey() == previousToggleOn;
                action->setIcon(on ? toggleOnIcon_ : toggleOffIcon_);
            }
        }
        const auto previousConnected = connectStateIcon_.cacheKey();
        const auto previousConnecting = connectingStateIcon_.cacheKey();
        connectStateIcon_ = icon(QStringLiteral("connect_state"));
        disconnectStateIcon_ = icon(QStringLiteral("disconnect_state"));
        connectingStateIcon_ = icon(QStringLiteral("connecting_state"));
        const auto refreshedStateIcon = [&](const QIcon &old) {
            const auto key = old.cacheKey();
            if (key == previousConnected) return connectStateIcon_;
            if (key == previousConnecting) return connectingStateIcon_;
            return disconnectStateIcon_;
        };
        if (tabWidget_ != nullptr) {
            for (int i = 0; i < tabWidget_->count(); ++i) {
                tabWidget_->setTabIcon(i, refreshedStateIcon(tabWidget_->tabIcon(i)));
            }
        }
        if (fullscreenWidget_ != nullptr) {
            fullscreenWidget_->setProperty(
                    "tabIcon", refreshedStateIcon(fullscreenWidget_->property("tabIcon").value<QIcon>()));
        }
    });
}

void MainWindow::onSettingsAction() {
    SettingDialog settingDialog(this);
    settingDialog.exec();
}

void MainWindow::onImportConfigAction() {
    if (QMessageBox::question(this,
                              tr("Import Config"),
                              tr("Importing will overwrite current configuration. Continue?"),
                              QMessageBox::Yes | QMessageBox::No,
                              QMessageBox::No) != QMessageBox::Yes) {
        return;
    }

    const QString filePath = QFileDialog::getOpenFileName(this,
                                                          tr("Import Config"),
                                                          QString(),
                                                          tr("JSON Files (*.json);;All Files (*)"));
    if (filePath.isEmpty()) {
        return;
    }

    QString errorMessage;
    if (!ConfigManager::instance()->importConfig(filePath, &errorMessage)) {
        QMessageBox::critical(this,
                              tr("Import Failed"),
                              tr("Failed to import config.\n%1").arg(errorMessage));
        return;
    }

    const auto layout = ConfigManager::instance()->getWindowLayout();
    toolBar_->setVisible(layout.showToolBar);
    sessionDock_->setVisible(layout.showSessions);
    commandWindowDock_->setVisible(layout.showCommandWindow);
    commandButtonBar_->setVisible(layout.showCommandButton);
    toggleToolbarAction_->setIcon(layout.showToolBar ? toggleOnIcon_ : toggleOffIcon_);
    toggleSessionManagerAction_->setIcon(layout.showSessions ? toggleOnIcon_ : toggleOffIcon_);
    toggleCommandWindowAction_->setIcon(layout.showCommandWindow ? toggleOnIcon_ : toggleOffIcon_);
    toggleCommandButtonAction_->setIcon(layout.showCommandButton ? toggleOnIcon_ : toggleOffIcon_);
    applyPreferredSessionDockWidth(layout.sessionDockWidth > 0
                                           ? layout.sessionDockWidth
                                           : CollapsibleDockWidget::DEFAULT_WIDTH);
    resizeDocks({commandWindowDock_}, {layout.commandWindowHeight}, Qt::Vertical);

    QMessageBox::information(this,
                             tr("Import Success"),
                             tr("Configuration imported successfully."));
}

void MainWindow::onExportConfigAction() {
    const QString filePath = QFileDialog::getSaveFileName(this,
                                                          tr("Export Config"),
                                                          "qshell-config.json",
                                                          tr("JSON Files (*.json);;All Files (*)"));
    if (filePath.isEmpty()) {
        return;
    }

    QString errorMessage;
    if (!ConfigManager::instance()->exportConfig(filePath, &errorMessage)) {
        QMessageBox::critical(this,
                              tr("Export Failed"),
                              tr("Failed to export config.\n%1").arg(errorMessage));
        return;
    }

    QMessageBox::information(this,
                             tr("Export Success"),
                             tr("Configuration exported successfully."));
}

void MainWindow::onConnectAction() {
    if (currentTab_ == nullptr || currentTab_->isConnect() || currentTab_->isConnecting()) {
        return;
    }

    currentTab_->connect();
    setCurrentTerminal(currentTab_);
}

void MainWindow::onDisconnectAction() const {
    if (currentTab_ == nullptr || (!currentTab_->isConnect() && !currentTab_->isConnecting())) {
        return;
    }

    currentTab_->disconnect();
    if (!currentTab_->isConnect()) {
        connectAction_->setEnabled(true);
        disConnectAction_->setEnabled(false);
    }
    tabWidget_->setTabIcon(tabWidget_->currentIndex(), disconnectStateIcon_);
}

void MainWindow::onExitAction() {
    requestExit(0);
}

void MainWindow::closeEvent(QCloseEvent *event) {
    requestExit(0);
    event->setAccepted(shuttingDown_ && runningScripts_ == 0);
}

void MainWindow::requestExit(int code, const std::function<void(bool)> &onDecision) {
    if (shuttingDown_) {
        if (onDecision) onDecision(true);
        return;
    }
    // One request owns the save callbacks and the discard decisions until approval or cancellation.
    const bool firstRequest = !exitRequest_;
    if (firstRequest) {
        exitRequest_ = new QObject(this);
        exitCode_ = code;
    }
    if (onDecision) {
        connect(exitRequest_, &QObject::destroyed, this, [this, onDecision] { onDecision(shuttingDown_); });
    }
    if (firstRequest) continueExit();
}

void MainWindow::continueExit() {
    QList<QPointer<SftpTextEditor>> editors;
    const auto waitForSave = [this](SftpTextEditor *editor) {
        if (!editor->deferCloseIfSaving()) return;
        ++pendingSaves_;
        connect(editor, &SftpTextEditor::saveFinished, exitRequest_, [this](bool success) {
            if (!success) {
                pendingSaves_ = 0;
                delete std::exchange(exitRequest_, nullptr);
            } else if (--pendingSaves_ == 0) {
                QTimer::singleShot(0, exitRequest_, [this] { continueExit(); });
            }
        }, Qt::SingleShotConnection);
    };
    for (auto *window : QApplication::topLevelWidgets()) {
        auto *editor = qobject_cast<SftpTextEditor *>(window);
        if (!editor || !editor->isVisible()) continue;
        editors.append(editor);
        waitForSave(editor);
    }
    if (pendingSaves_ > 0) return;

    // Recheck all documents after each asynchronous save, including newly opened files.
    for (const auto &editor : editors) {
        if (!editor || editor->confirmClose(exitRequest_)) continue;
        waitForSave(editor);
        if (pendingSaves_ == 0) delete std::exchange(exitRequest_, nullptr);
        return;
    }

    shuttingDown_ = true;
    if (runningScripts_ > 0) {
        setEnabled(false);
        LuaScriptEngine::stopScript();
    }
    delete std::exchange(exitRequest_, nullptr);
    for (const auto &editor : editors) {
        if (editor) editor->accept();
    }
    if (runningScripts_ == 0) finishExit();
}

void MainWindow::finishExit() {
    const auto shutdownTerminals = [](QWidget *root) {
        for (auto *terminal : terminalsInWidget(root)) {
            terminal->cancelFileTransfers();
            terminal->disconnect();
        }
    };
    for (int i = 0; i < tabWidget_->count(); ++i) {
        shutdownTerminals(tabWidget_->widget(i));
    }
    if (isFullscreen_ && fullscreenWidget_ != nullptr) {
        shutdownTerminals(fullscreenWidget_);
    }
    QApplication::exit(exitCode_);
}

void MainWindow::onCopySelectedAction() {
    if (currentTab_ != nullptr) {
        currentTab_->copyClipboard();
    }
}

void MainWindow::onCopyAllAction() {
    if (currentTab_ == nullptr) {
        return;
    }
    currentTab_->setSelectionStart(0, 0);
    currentTab_->setSelectionEnd(currentTab_->screenLinesCount(), currentTab_->screenColumnsCount());
    currentTab_->copyClipboard();
}

void MainWindow::onPasteAction() {
    if (currentTab_ != nullptr) {
        currentTab_->pasteClipboard();
    }
}

void MainWindow::onFindAction() {
    if (currentTab_ != nullptr) {
        currentTab_->toggleShowSearchBar();
    }
}

void MainWindow::onClearScreenAction() {
    clearCurrentScreen();
}

void MainWindow::onToggleToolbarAction() {
    if (toolBar_->isHidden()) {
        toolBar_->show();
        toggleToolbarAction_->setIcon(toggleOnIcon_);
    } else {
        toolBar_->hide();
        toggleToolbarAction_->setIcon(toggleOffIcon_);
    }
    ConfigManager::instance()->showToolBar(!toolBar_->isHidden());
}

void MainWindow::onToggleSessionManagerAction() {
    if (sessionDock_->isHidden()) {
        sessionDock_->show();
        toggleSessionManagerAction_->setIcon(toggleOnIcon_);
    } else {
        sessionDock_->hide();
        toggleSessionManagerAction_->setIcon(toggleOffIcon_);
    }
    ConfigManager::instance()->showSessions(!sessionDock_->isHidden());
}

void MainWindow::onToggleCommandWindowAction() {
    if (commandWindowDock_->isHidden()) {
        commandWindowDock_->show();
        toggleCommandWindowAction_->setIcon(toggleOnIcon_);
    } else {
        commandWindowDock_->hide();
        toggleCommandWindowAction_->setIcon(toggleOffIcon_);
    }
    ConfigManager::instance()->showCommandWindow(!commandWindowDock_->isHidden());
}

void MainWindow::onToggleCommandButtonAction() {
    if (commandButtonBar_->isHidden()) {
        commandButtonBar_->show();
        toggleCommandButtonAction_->setIcon(toggleOnIcon_);
    } else {
        commandButtonBar_->hide();
        toggleCommandButtonAction_->setIcon(toggleOffIcon_);
    }
    ConfigManager::instance()->showCommandButton(!commandButtonBar_->isHidden());
}

BaseTerminal *MainWindow::terminalForWidget(QWidget *widget) {
    while (widget != nullptr) {
        if (auto *terminal = qobject_cast<BaseTerminal *>(widget)) {
            return terminal;
        }
        widget = widget->parentWidget();
    }
    return nullptr;
}

BaseTerminal *MainWindow::createTerminal(const SessionData &session,
                                         QWidget *parent) {
    if (session.protocolType == ProtocolType::ADB || session.protocolType == ProtocolType::HDC) {
        return new DeviceTerminal(session, parent);
    }
    if (session.protocolType == ProtocolType::Serial) {
        return new SerialTerminal(session, parent);
    }
    if (session.protocolType == ProtocolType::LocalShell) {
        return new LocalTerminal(session, parent);
    }
    if (session.protocolType == ProtocolType::SSH) {
        return new SSHTerminal(session, parent);
    }
    return nullptr;
}

QWidget *MainWindow::createEmptySplitPane() {
    auto *pane = new QFrame(this);
    pane->setProperty("emptySplitPane", true);
    pane->setProperty("selected", false);
    pane->setFocusPolicy(Qt::ClickFocus);
    pane->setContextMenuPolicy(Qt::CustomContextMenu);

    auto *layout = new QVBoxLayout(pane);
    layout->setContentsMargins(24, 24, 24, 24);
    auto *label = new QLabel(
            tr("空分屏\n\n请选中此区域，然后从会话列表打开会话"),
            pane);
    label->setAlignment(Qt::AlignCenter);
    label->setWordWrap(true);
    label->setAttribute(Qt::WA_TransparentForMouseEvents);
    label->setObjectName("emptySplitLabel");
    layout->addWidget(label);

    pane->installEventFilter(this);
    QObject::connect(
            pane, &QWidget::customContextMenuRequested,
            this, [this, pane](const QPoint &pos) {
                setActiveEmptySplitPane(pane);
                QMenu menu(pane);
                QAction *closeAction =
                        menu.addAction(tr("关闭当前分屏"));
                closeAction->setEnabled(!isFullscreen_);
                QObject::connect(
                        closeAction, &QAction::triggered,
                        this, [this, pane]() {
                            closeSplitPane(pane);
                        });
                menu.exec(pane->mapToGlobal(pos));
            });
    return pane;
}

void MainWindow::setupTerminal(BaseTerminal *terminal) {
    if (terminal == nullptr) {
        return;
    }

    auto *display = terminal->findChild<TerminalDisplay *>();
    display->installEventFilter(this);
    const auto platform = QGuiApplication::platformName();
    if (platform == QStringLiteral("xcb") || platform == QStringLiteral("windows") || platform == QStringLiteral("cocoa")) {
        display->setClipboardTextReader([this](QClipboard::Mode mode) {
            auto *clipboard = QApplication::clipboard();
            const bool owned = mode == QClipboard::Selection ? clipboard->ownsSelection() : clipboard->ownsClipboard();
            if (!owned) {
                const auto sessions = findChildren<SSHTerminal *>();
                for (const auto *session : sessions) {
                    if (session->hasX11Clients()) return X11Clipboard::readText(mode);
                }
            }
            return clipboard->text(mode);
        });
    }
    connect(terminal, &BaseTerminal::workingDirectoryResolved, this, [this, terminal](const QByteArray &path, const QString &error) {
        RemoteFileAccess *access = terminal->remoteFileAccess();
        if (currentTab_ != terminal || access == nullptr || !access->isAvailable()) return;
        if (path.isEmpty()) {
            const QString message = error.isEmpty()
                    ? tr("Could not determine the working directory of this terminal.")
                    : error;
            auto *box = new QMessageBox(QMessageBox::Warning, tr("Files"), message, QMessageBox::Ok, terminal);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
            return;
        }
        if (isFullscreen_) exitFullscreen();
        if (sessionDock_->isHidden()) onToggleSessionManagerAction();
        sessionDock_->openDirectory(path);
    });
    QObject::connect(terminal, &BaseTerminal::onSessionError,
                     this, &MainWindow::onSessionDisconnected);
    QObject::connect(terminal, &BaseTerminal::sessionDetached,
                     this, &MainWindow::onSessionDisconnected);
    QObject::connect(terminal, &BaseTerminal::sessionConnected,
                     this, &MainWindow::onSessionConnected);
    QObject::connect(terminal, &BaseTerminal::activated,
                     this, &MainWindow::onTerminalActivated);
    QObject::connect(terminal, &BaseTerminal::splitRequested,
                     this, &MainWindow::onSplitRequested);
    QObject::connect(terminal, &BaseTerminal::closeSplitRequested,
                     this, &MainWindow::onCloseSplitRequested);
}

void MainWindow::setCurrentTerminal(BaseTerminal *terminal) {
    currentTab_ = terminal;
    sessionDock_->setTerminal(terminal);

    const bool connected = terminal != nullptr && terminal->isConnect();
    const bool connecting = terminal != nullptr && terminal->isConnecting();
    connectAction_->setEnabled(terminal != nullptr && !connected && !connecting);
    disConnectAction_->setEnabled(connected || connecting);

    QWidget *root = tabRootForTerminal(terminal);
    if (root != nullptr) {
        const QList<BaseTerminal *> terminals = terminalsInWidget(root);
        for (BaseTerminal *candidate: terminals) {
            candidate->setProperty("activeSplitPane",
                                   candidate == terminal);
        }
    }

    const int index = root == nullptr ? -1 : tabWidget_->indexOf(root);
    if (index >= 0) {
        tabWidget_->setTabIcon(
                index,
                stateIcon(terminal));
    }
}

const QIcon &MainWindow::stateIcon(const BaseTerminal *terminal) const {
    if (terminal != nullptr && terminal->isConnect()) return connectStateIcon_;
    if (terminal != nullptr && terminal->isConnecting()) return connectingStateIcon_;
    return disconnectStateIcon_;
}

void MainWindow::setActiveEmptySplitPane(QWidget *pane) {
    if (pane != nullptr && !isEmptySplitPane(pane)) {
        return;
    }

    QWidget *previousPane = activeEmptySplitPane_;
    if (previousPane == pane) {
        if (pane != nullptr) {
            setCurrentTerminal(nullptr);
        }
        return;
    }

    auto refreshStyle = [](QWidget *widget, bool selected) {
        if (widget == nullptr) {
            return;
        }
        widget->setProperty("selected", selected);
        widget->style()->unpolish(widget);
        widget->style()->polish(widget);
        widget->update();
    };

    refreshStyle(previousPane, false);
    activeEmptySplitPane_ = pane;
    refreshStyle(pane, true);
    if (pane != nullptr) {
        const int index = tabIndexForWidget(pane);
        if (index >= 0 && tabWidget_->currentIndex() != index) {
            tabWidget_->setCurrentIndex(index);
        }
        setCurrentTerminal(nullptr);
    }
}

bool MainWindow::fillActiveEmptySplitPane(BaseTerminal *terminal) {
    QWidget *pane = activeEmptySplitPane_;
    if (terminal == nullptr || !isEmptySplitPane(pane)) {
        return false;
    }

    auto *splitter =
            qobject_cast<QSplitter *>(pane->parentWidget());
    if (splitter == nullptr) {
        const int tabIndex = tabIndexForWidget(pane);
        if (tabIndex < 0 || tabWidget_->widget(tabIndex) != pane) {
            return false;
        }

        QSignalBlocker blocker(tabWidget_);
        tabWidget_->removeTab(tabIndex);
        setActiveEmptySplitPane(nullptr);
        pane->deleteLater();
        tabWidget_->insertTab(
                tabIndex, terminal, disconnectStateIcon_,
                terminal->getSessionName());
        tabWidget_->setCurrentIndex(tabIndex);
        terminal->show();
        return true;
    }

    const int paneIndex = splitter->indexOf(pane);
    if (paneIndex < 0) {
        return false;
    }

    const QList<int> sizes = splitter->sizes();
    QWidget *replaced =
            splitter->replaceWidget(paneIndex, terminal);
    if (replaced != pane) {
        return false;
    }

    splitter->setStretchFactor(paneIndex, 1);
    splitter->setSizes(sizes);
    terminal->show();
    setActiveEmptySplitPane(nullptr);
    replaced->deleteLater();
    QTimer::singleShot(0, splitter, [splitter, sizes]() {
        splitter->setSizes(sizes);
    });
    return true;
}

QWidget *MainWindow::tabRootForWidget(QWidget *widget) const {
    while (widget != nullptr) {
        if (tabWidget_->indexOf(widget) >= 0) {
            return widget;
        }
        widget = widget->parentWidget();
    }
    return nullptr;
}

int MainWindow::tabIndexForWidget(QWidget *widget) const {
    QWidget *root = tabRootForWidget(widget);
    return root == nullptr ? -1 : tabWidget_->indexOf(root);
}

QWidget *MainWindow::tabRootForTerminal(BaseTerminal *terminal) const {
    return tabRootForWidget(terminal);
}

int MainWindow::tabIndexForTerminal(BaseTerminal *terminal) const {
    return tabIndexForWidget(terminal);
}

void MainWindow::onTerminalActivated(BaseTerminal *terminal) {
    if (terminal == nullptr) {
        return;
    }

    setActiveEmptySplitPane(nullptr);
    const int index = tabIndexForTerminal(terminal);
    if (index >= 0 && tabWidget_->currentIndex() != index) {
        tabWidget_->setCurrentIndex(index);
    }
    setCurrentTerminal(terminal);
}

void MainWindow::onSplitRequested(BaseTerminal *terminal,
                                  Qt::Orientation orientation) {
    if (terminal == nullptr || isFullscreen_) {
        return;
    }

    QWidget *root = tabRootForTerminal(terminal);
    const int tabIndex = root == nullptr ? -1 : tabWidget_->indexOf(root);
    if (tabIndex < 0) {
        return;
    }

    QWidget *emptyPane = createEmptySplitPane();
    QSplitter *splitter = createTerminalSplitter(orientation);
    auto *parentSplitter =
            qobject_cast<QSplitter *>(terminal->parentWidget());
    QList<int> parentSizes;
    int terminalIndex = -1;
    if (parentSplitter != nullptr) {
        parentSizes = parentSplitter->sizes();
        terminalIndex = parentSplitter->indexOf(terminal);
        if (terminalIndex < 0) {
            delete splitter;
            delete emptyPane;
            return;
        }
        QWidget *replaced =
                parentSplitter->replaceWidget(terminalIndex, splitter);
        if (replaced != terminal) {
            delete splitter;
            delete emptyPane;
            return;
        }
        splitter->addWidget(terminal);
    } else {
        const QString tabText = tabWidget_->tabText(tabIndex);
        const QIcon tabIcon = tabWidget_->tabIcon(tabIndex);
        QSignalBlocker blocker(tabWidget_);
        tabWidget_->removeTab(tabIndex);
        splitter->addWidget(terminal);
        tabWidget_->insertTab(tabIndex, splitter, tabIcon, tabText);
        tabWidget_->setCurrentIndex(tabIndex);
    }

    terminal->show();
    splitter->addWidget(emptyPane);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    setEqualSplitterSizes(splitter);
    if (parentSplitter != nullptr) {
        parentSplitter->setStretchFactor(terminalIndex, 1);
        parentSplitter->setSizes(parentSizes);
    }

    tabWidget_->setCurrentIndex(tabIndex);
    setActiveEmptySplitPane(emptyPane);
    emptyPane->setFocus(Qt::OtherFocusReason);
    QTimer::singleShot(0, splitter, [splitter]() {
        setEqualSplitterSizes(splitter);
    });

    if (parentSplitter != nullptr) {
        QTimer::singleShot(0, parentSplitter,
                           [parentSplitter, parentSizes]() {
                               parentSplitter->setSizes(parentSizes);
                           });
    }
}

void MainWindow::closeSplitPane(QWidget *pane) {
    if (pane == nullptr || isFullscreen_) {
        return;
    }

    auto *splitter =
            qobject_cast<QSplitter *>(pane->parentWidget());
    if (splitter == nullptr) {
        const int tabIndex = tabIndexForWidget(pane);
        if (isEmptySplitPane(pane) && tabIndex >= 0 &&
            tabWidget_->widget(tabIndex) == pane) {
            setActiveEmptySplitPane(nullptr);
            tabWidget_->removeTab(tabIndex);
            pane->deleteLater();
            if (tabWidget_->count() == 0) {
                setCurrentTerminal(nullptr);
            } else {
                onTabChanged(tabWidget_->currentIndex());
            }
        }
        return;
    }
    if (splitter->count() != 2) {
        return;
    }

    const int paneIndex = splitter->indexOf(pane);
    if (paneIndex < 0) {
        return;
    }
    QWidget *survivor =
            splitter->widget(paneIndex == 0 ? 1 : 0);
    if (survivor == nullptr || survivor == pane) {
        return;
    }

    if (containsWidget(pane, activeEmptySplitPane_)) {
        setActiveEmptySplitPane(nullptr);
    }
    if (auto *terminal = qobject_cast<BaseTerminal *>(pane)) {
        terminal->disconnect();
    }

    if (auto *parentSplitter =
                qobject_cast<QSplitter *>(splitter->parentWidget())) {
        const int splitterIndex = parentSplitter->indexOf(splitter);
        if (splitterIndex < 0) {
            return;
        }
        const QList<int> parentSizes = parentSplitter->sizes();
        survivor->setParent(nullptr);
        QWidget *replaced =
                parentSplitter->replaceWidget(splitterIndex, survivor);
        parentSplitter->setStretchFactor(splitterIndex, 1);
        parentSplitter->setSizes(parentSizes);
        survivor->show();
        if (replaced != nullptr) {
            replaced->deleteLater();
        }
        QTimer::singleShot(0, parentSplitter,
                           [parentSplitter, parentSizes]() {
                               parentSplitter->setSizes(parentSizes);
                           });
    } else {
        const int tabIndex = tabWidget_->indexOf(splitter);
        if (tabIndex < 0) {
            return;
        }

        const QString tabText = tabWidget_->tabText(tabIndex);
        const QIcon tabIcon = tabWidget_->tabIcon(tabIndex);
        QSignalBlocker blocker(tabWidget_);
        tabWidget_->removeTab(tabIndex);
        survivor->setParent(nullptr);
        splitter->deleteLater();
        tabWidget_->insertTab(tabIndex, survivor, tabIcon, tabText);
        tabWidget_->setCurrentIndex(tabIndex);
        survivor->show();
    }

    BaseTerminal *survivingTerminal =
            activeTerminalInWidget(survivor);
    if (survivingTerminal != nullptr) {
        setActiveEmptySplitPane(nullptr);
        setCurrentTerminal(survivingTerminal);
        survivingTerminal->setFocus();
        return;
    }

    QWidget *emptyPane =
            firstEmptySplitPaneInWidget(survivor);
    setCurrentTerminal(nullptr);
    setActiveEmptySplitPane(emptyPane);
    if (emptyPane != nullptr) {
        emptyPane->setFocus(Qt::OtherFocusReason);
    }
}

void MainWindow::onCloseSplitRequested(BaseTerminal *terminal) {
    closeSplitPane(terminal);
}

#if defined(Q_OS_WIN)
bool MainWindow::nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) {
    Q_UNUSED(eventType)
    Q_UNUSED(result)

    const auto *nativeMessage = static_cast<MSG *>(message);
    if ((nativeMessage->message != WM_KEYDOWN && nativeMessage->message != WM_KEYUP) ||
        nativeMessage->wParam != 'C') {
        return false;
    }

    const bool keyDownSeen = copyShortcutKeyDownSeen_;
    if (nativeMessage->message == WM_KEYUP) {
        copyShortcutKeyDownSeen_ = false;
    }

    const bool controlPressed = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shiftPressed = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool altPressed = (GetKeyState(VK_MENU) & 0x8000) != 0;
    const bool windowsPressed = (GetKeyState(VK_LWIN) & 0x8000) != 0 ||
                                (GetKeyState(VK_RWIN) & 0x8000) != 0;
    if (!controlPressed || !shiftPressed || altPressed || windowsPressed) {
        return false;
    }

    if (nativeMessage->message == WM_KEYDOWN) {
        copyShortcutKeyDownSeen_ = true;
        return false;
    }

    // A registered global hotkey can consume WM_KEYDOWN while still allowing
    // WM_KEYUP through. Copy on release only when that missing-down pattern is
    // observed; otherwise the regular QAction shortcut already handled it.
    if (keyDownSeen) {
        return false;
    }

    BaseTerminal *terminal = terminalForWidget(QApplication::focusWidget());
    if (terminal == nullptr) {
        terminal = currentTab_;
    }
    if (terminal == nullptr) {
        return false;
    }

    terminal->copyClipboard();
    return true;
}
#endif

bool MainWindow::eventFilter(QObject *watched, QEvent *event) {
    if (watched == sessionDock_ &&
        (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        if (!draggingSessionDockSeparator_ && !restoringSessionDockWidth_ &&
            sessionDock_->isVisible() && !sessionDock_->isFloating() &&
            !sessionDock_->isCollapsed()) {
            if (sessionDock_->width() == preferredSessionDockWidth_) {
                lastSessionDockRestoreAttempt_ = {};
            } else {
                scheduleRestoreSessionDockWidth();
            }
        }
    }

    auto *watchedWidget = qobject_cast<QWidget *>(watched);
    if (isEmptySplitPane(watchedWidget) &&
        (event->type() == QEvent::FocusIn ||
         event->type() == QEvent::MouseButtonPress)) {
        setActiveEmptySplitPane(watchedWidget);
        if (event->type() == QEvent::MouseButtonPress) {
            watchedWidget->setFocus(Qt::MouseFocusReason);
        }
    }

    if (isFullscreen_ && watched == fullscreenWindow_ &&
        event->type() == QEvent::Resize) {
        auto *exitButton =
                fullscreenWindow_->findChild<QPushButton *>(
                        "exitFullscreenBtn");
        restoreFullscreenExitButtonPosition(
                exitButton, fullscreenWindow_);
        if (exitButton != nullptr) {
            exitButton->raise();
        }
    }

    if (isFullscreen_ && event->type() == QEvent::KeyPress &&
        watchedWidget != nullptr && watchedWidget->window() == fullscreenWindow_) {
        const auto *keyEvent = dynamic_cast<QKeyEvent *>(event);
        if (keyEvent->modifiers() == Qt::NoModifier &&
            (keyEvent->key() == Qt::Key_Escape || keyEvent->key() == Qt::Key_F11)) {
            exitFullscreen();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::onFullscreenAction() {
    if (isFullscreen_) {
        exitFullscreen();
        return;
    }

    const int index = tabWidget_->currentIndex();
    QWidget *root =
            index < 0 ? nullptr : tabWidget_->widget(index);
    BaseTerminal *terminal = currentTab_;
    if (!containsTerminal(root, terminal)) {
        terminal = activeTerminalInWidget(root);
    }
    if (root == nullptr || terminal == nullptr) {
        return;
    }

    setActiveEmptySplitPane(nullptr);
    setCurrentTerminal(terminal);
    root->setProperty("tabIndex", index);
    root->setProperty("tabText", tabWidget_->tabText(index));
    root->setProperty("tabIcon", tabWidget_->tabIcon(index));
    setSplitActionsEnabled(root, false);

    {
        QSignalBlocker blocker(tabWidget_);
        tabWidget_->removeTab(index);
    }

    auto *fullscreenWindow =
            new QWidget(nullptr, Qt::Window);
    auto *fullscreenLayout =
            new QVBoxLayout(fullscreenWindow);
    fullscreenLayout->setContentsMargins(0, 0, 0, 0);
    fullscreenLayout->setSpacing(0);
    fullscreenLayout->addWidget(root);

    fullscreenWidget_ = root;
    fullscreenWindow_ = fullscreenWindow;
    isFullscreen_ = true;
    fullscreenWindow->installEventFilter(this);
    fullscreenWindow->showFullScreen();
    root->show();
    root->raise();
    syncFullscreenContentGeometry(
            fullscreenWindow, root);
    QTimer::singleShot(
            0, fullscreenWindow,
            [fullscreenWindow,
             fullscreenRoot = QPointer<QWidget>(root)]() {
                syncFullscreenContentGeometry(
                        fullscreenWindow, fullscreenRoot);
            });

    auto *exitBtn =
            new DraggablePushButton(fullscreenWindow);
    exitBtn->setObjectName("exitFullscreenBtn");
    exitBtn->setIcon(InterfaceTheme::icon(QStringLiteral("fullscreen"), true));
    exitBtn->setIconSize(QSize(24, 24));
    exitBtn->setFixedSize(40, 40);
    exitBtn->setToolTip(tr("Exit Fullscreen (Esc)"));
    exitBtn->setCursor(Qt::PointingHandCursor);
    exitBtn->setStyleSheet(
            "QPushButton {"
            "  background-color: rgba(60, 60, 60, 220);"
            "  border: 2px solid rgba(255, 255, 255, 100);"
            "  border-radius: 20px;"
            "}"
            "QPushButton:hover {"
            "  background-color: rgba(100, 100, 100, 240);"
            "}");
    restoreFullscreenExitButtonPosition(
            exitBtn, fullscreenWindow);
    exitBtn->show();
    exitBtn->raise();
    exitBtn->setDragFinishedCallback(
            [fullscreenWindow, exitBtn](const QPoint &) {
                saveFullscreenExitButtonPosition(
                        exitBtn, fullscreenWindow);
            });
    QTimer::singleShot(
            0, exitBtn,
            [fullscreenWindow, exitBtn]() {
                restoreFullscreenExitButtonPosition(
                        exitBtn, fullscreenWindow);
                exitBtn->raise();
            });
    connect(exitBtn, &QPushButton::clicked,
            this, &MainWindow::exitFullscreen);

    escShortcut_ = new QShortcut(
            QKeySequence(Qt::Key_Escape), fullscreenWindow);
    escShortcut_->setContext(Qt::WindowShortcut);
    connect(escShortcut_, &QShortcut::activated,
            this, &MainWindow::exitFullscreen);

    fullscreenShortcut_ = new QShortcut(
            QKeySequence(Qt::Key_F11), fullscreenWindow);
    fullscreenShortcut_->setContext(Qt::WindowShortcut);
    fullscreenShortcut_->setAutoRepeat(false);
    connect(fullscreenShortcut_, &QShortcut::activated,
            this, &MainWindow::exitFullscreen);

    terminal->setFocus();
}

void MainWindow::exitFullscreen() {
    if (!isFullscreen_ || fullscreenWidget_ == nullptr) {
        return;
    }

    QWidget *root = fullscreenWidget_;
    QWidget *fullscreenWindow = fullscreenWindow_;
    BaseTerminal *terminal = currentTab_;
    if (!containsTerminal(root, terminal)) {
        terminal = firstTerminalInWidget(root);
    }

    QWidget *buttonContainer =
            fullscreenWindow == nullptr
                    ? root
                    : fullscreenWindow;
    auto *exitButton =
            buttonContainer->findChild<QPushButton *>(
                    "exitFullscreenBtn");
    saveFullscreenExitButtonPosition(
            exitButton, buttonContainer);
    delete exitButton;
    delete escShortcut_;
    escShortcut_ = nullptr;
    delete fullscreenShortcut_;
    fullscreenShortcut_ = nullptr;

    int index = root->property("tabIndex").toInt();
    if (index > tabWidget_->count()) {
        index = tabWidget_->count();
    }
    const QString tabText = root->property("tabText").toString();
    const auto tabIcon = root->property("tabIcon").value<QIcon>();

    if (fullscreenWindow != nullptr) {
        fullscreenWindow->hide();
    }
    {
        QSignalBlocker blocker(tabWidget_);
        tabWidget_->insertTab(index, root, tabIcon, tabText);
        tabWidget_->setCurrentIndex(index);
    }
    delete fullscreenWindow;
    root->show();
    setSplitActionsEnabled(root, true);

    fullscreenWidget_ = nullptr;
    fullscreenWindow_ = nullptr;
    isFullscreen_ = false;
    setCurrentTerminal(terminal);
    if (terminal != nullptr) {
        terminal->setFocus();
    }
}

void MainWindow::onRunLuaScriptAction() {
    QString filePath = QFileDialog::getOpenFileName(
            this,
            tr("Select Lua Script"),
            QString(),
            tr("Lua Scripts (*.lua);;All Files (*)"));

    if (!filePath.isEmpty()) {
        runScript(filePath);
    }
}

void MainWindow::onStopScriptAction() {
    LuaScriptEngine::stopScript();
}

void MainWindow::onRecentScriptTriggered() {
    auto *action = qobject_cast<QAction *>(sender());
    if (action) {
        QString scriptPath = action->data().toString();
        if (QFile::exists(scriptPath)) {
            runScript(scriptPath);
        } else {
            // 文件不存在，弹窗询问用户是否从历史列表中移除
            auto result = QMessageBox::question(
                    this,
                    tr("Script Not Found"),
                    tr("The script file does not exist:\n%1\n\nDo you want to remove it from the recent list?")
                            .arg(scriptPath),
                    QMessageBox::Yes | QMessageBox::No,
                    QMessageBox::Yes);

            if (result == QMessageBox::Yes) {
                recentScripts_.removeAll(scriptPath);
                saveRecentScripts();
                updateRecentScriptsMenu();
            }
        }
    }
}


void MainWindow::runScript(const QString &scriptPath, const QStringList &scriptArgs) {
    if (shuttingDown_) return;
    qDebug() << "Running script:" << scriptPath;
    auto runner = new ScriptRunner(luaEngine_, scriptPath, scriptArgs);
    ++runningScripts_;
    connect(runner, &QThread::finished, this, [this] {
        --runningScripts_;
        if (shuttingDown_ && runningScripts_ == 0) finishExit();
    });
    connect(runner, &QThread::finished, runner, &QObject::deleteLater);
    // Reset before starting the worker so it cannot clear a subsequent exit request.
    LuaScriptEngine::resetStopRequest();
    runner->start();
    stopScriptAction_->setEnabled(true);
    runLuaScriptAction_->setEnabled(false);
    addRecentScript(scriptPath);
}

void MainWindow::addRecentScript(const QString &scriptPath) {
    // 移除已存在的相同路径
    recentScripts_.removeAll(scriptPath);

    // 添加到列表开头
    recentScripts_.prepend(scriptPath);

    // 限制最大数量
    while (recentScripts_.size() > MaxRecentScripts) {
        recentScripts_.removeLast();
    }

    saveRecentScripts();
    updateRecentScriptsMenu();
}

void MainWindow::loadRecentScripts() {
    QSettings settings;
    recentScripts_ = settings.value("recentScripts").toStringList();

    // 限制最大数量
    while (recentScripts_.size() > MaxRecentScripts) {
        recentScripts_.removeLast();
    }
}

void MainWindow::saveRecentScripts() {
    QSettings settings;
    settings.setValue("recentScripts", recentScripts_);
}

void MainWindow::updateRecentScriptsMenu() {
    recentScriptMenu_->clear();

    if (recentScripts_.isEmpty()) {
        QAction *emptyAction = recentScriptMenu_->addAction(tr("No Recent Scripts"));
        emptyAction->setEnabled(false);
        return;
    }

    for (int i = 0; i < recentScripts_.size(); ++i) {
        const QString &scriptPath = recentScripts_.at(i);
        QString displayName = QString("%1. %2").arg(i + 1).arg(scriptPath);

        QAction *action = recentScriptMenu_->addAction(displayName);
        action->setData(scriptPath);
        action->setToolTip(scriptPath);
        connect(action, &QAction::triggered, this, &MainWindow::onRecentScriptTriggered);
    }

    recentScriptMenu_->addSeparator();
    QAction *clearAction = recentScriptMenu_->addAction(tr("Clear Recent Scripts"));
    connect(clearAction, &QAction::triggered, this, [this]() {
        recentScripts_.clear();
        saveRecentScripts();
        updateRecentScriptsMenu();
    });
}


// 在文件末尾添加槽函数实现
void MainWindow::onDocAction() {
    const QString docsRoot = findLocalDocsDir();
    if (!docsRoot.isEmpty()) {
        static QPointer<LocalDocsServer> docsServer;
        if (docsServer.isNull()) {
            docsServer = new LocalDocsServer(qApp);
        }
        const QUrl localUrl = docsServer->ensureServing(docsRoot);
        if (localUrl.isValid()) {
            QDesktopServices::openUrl(localUrl);
            return;
        }
        QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(docsRoot).filePath(QStringLiteral("index.html"))));
        return;
    }

    QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/qiushao/qshell/blob/master/docs/user/README.md")));
}

void MainWindow::onAboutAction() {
    const QString repoUrl = QStringLiteral("https://github.com/qiushao/qshell");
    QMessageBox::about(this, tr("关于"),
                       tr("<h3>%1</h3>"
                          "<p>版本: %2</p>"
                          "<p>GitHub: <a href=\"%3\">%3</a></p>"
                          "<p>%4</p>")
                               .arg(QCoreApplication::applicationName(),
                                    QCoreApplication::applicationVersion(),
                                    repoUrl,
                                    QStringLiteral("Copyright © 2026 qiushao")));
}

void MainWindow::onSendKey(const QString &keyName) {
    sendKeyToCurrent(keyName);
}

bool MainWindow::sendKeyToCurrent(const QString &keyName) {
    // 按键名称到按键码的映射
    static const QMap<QString, int> keyMap = {
            {"Enter", Qt::Key_Return},
            {"Return", Qt::Key_Return},
            {"Tab", Qt::Key_Tab},
            {"Escape", Qt::Key_Escape},
            {"Esc", Qt::Key_Escape},
            {"Backspace", Qt::Key_Backspace},
            {"Delete", Qt::Key_Delete},
            {"Del", Qt::Key_Delete},
            {"Up", Qt::Key_Up},
            {"Down", Qt::Key_Down},
            {"Left", Qt::Key_Left},
            {"Right", Qt::Key_Right},
            {"Home", Qt::Key_Home},
            {"End", Qt::Key_End},
            {"PageUp", Qt::Key_PageUp},
            {"PageDown", Qt::Key_PageDown},
            {"Insert", Qt::Key_Insert},
            {"F1", Qt::Key_F1},
            {"F2", Qt::Key_F2},
            {"F3", Qt::Key_F3},
            {"F4", Qt::Key_F4},
            {"F5", Qt::Key_F5},
            {"F6", Qt::Key_F6},
            {"F7", Qt::Key_F7},
            {"F8", Qt::Key_F8},
            {"F9", Qt::Key_F9},
            {"F10", Qt::Key_F10},
            {"F11", Qt::Key_F11},
            {"F12", Qt::Key_F12},
    };

    // 处理组合键 (如 "Ctrl+C")
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;
    QString keyPart = keyName;

    if (keyName.contains("+")) {
        QStringList parts = keyName.split("+");
        keyPart = parts.last().trimmed();

        for (int i = 0; i < parts.size() - 1; ++i) {
            QString mod = parts[i].trimmed().toLower();
            if (mod == "ctrl") modifiers |= Qt::ControlModifier;
            if (mod == "alt") modifiers |= Qt::AltModifier;
            if (mod == "shift") modifiers |= Qt::ShiftModifier;
            if (mod == "meta") modifiers |= Qt::MetaModifier;
        }
    }

    int key = keyMap.value(keyPart, 0);

    // 如果不在映射表中，尝试作为单个字符处理
    if (key == 0 && keyPart.length() == 1) {
        key = keyPart.toUpper().at(0).unicode();
    }

    if (key != 0) {
        // 发送按键事件到终端控件
        if (currentTab_ && !currentTab_->isFileAccessBusy()) {
            QKeyEvent pressEvent(QEvent::KeyPress, key, modifiers);
            currentTab_->sendKeyEvent(&pressEvent);
            return true;
        }
    }
    return false;
}

QString MainWindow::getScreenText() const {
    if (currentTab_) {
        return currentTab_->getScreenText();
    }
    return "";
}

QString MainWindow::getLastLine() const {
    if (currentTab_) {
        return currentTab_->getLastLine();
    }
    return "";
}

bool MainWindow::openSessionById(const QString &sessionId) {
    const SessionData session =
            ConfigManager::instance()->sessionById(sessionId);
    BaseTerminal *terminal = createTerminal(session, this);
    if (terminal == nullptr) {
        qDebug() << "unknown session type!!";
        return false;
    }

    setupTerminal(terminal);
    const bool openedInSplitPane =
            fillActiveEmptySplitPane(terminal);
    if (!openedInSplitPane) {
        tabWidget_->addTab(
                terminal, connectStateIcon_, session.name);
        tabWidget_->setCurrentWidget(terminal);
    }
    setCurrentTerminal(terminal);
    terminal->setFocus();
    terminal->startAutoLogging();
    terminal->connect();
    setCurrentTerminal(terminal);
    qDebug() << "onOpenSession" << session.name
             << "openedInSplitPane" << openedInSplitPane;
    return true;
}

bool MainWindow::openSessionByName(const QString &sessionName) {
    auto session = ConfigManager::instance()->sessionByName(sessionName);
    if (session.id.isEmpty() || session.protocolType == ProtocolType::UNKNOWN) {
        return false;
    }
    return openSessionById(session.id);
}

int MainWindow::tabCount() const {
    return tabWidget_->count();
}

void MainWindow::nextTab() const {
    if (tabWidget_->count() < 2) {
        return;
    }

    const int currentIndex = tabWidget_->currentIndex();
    const int nextIndex = (currentIndex + 1) % tabWidget_->count();
    tabWidget_->setCurrentIndex(nextIndex);
}

bool MainWindow::switchToTab(const QString &tabName) const {
    auto tabCount = tabWidget_->count();
    if (tabCount == 0) {
        return false;
    }
    for (int i = 0; i < tabCount; i++) {
        auto title = tabWidget_->tabText(i);
        if (title == tabName) {
            tabWidget_->setCurrentIndex(i);
            return true;
        }
    }
    return false;
}

bool MainWindow::switchToTabIndex(int index) const {
    if (index < 0 || index >= tabWidget_->count()) {
        return false;
    }
    tabWidget_->setCurrentIndex(index);
    return true;
}

QString MainWindow::currentTabName() const {
    if (currentTab_ == nullptr) {
        return "";
    }

    const int index = tabIndexForTerminal(currentTab_);
    if (index >= 0) {
        return tabWidget_->tabText(index);
    }
    return currentTab_->getSessionName();
}

bool MainWindow::connectCurrentSession() {
    if (currentTab_ == nullptr) {
        return false;
    }
    if (!currentTab_->isConnect()) {
        onConnectAction();
    }
    return currentTab_ != nullptr && currentTab_->isConnect();
}

bool MainWindow::disconnectCurrentSession() const {
    if (currentTab_ == nullptr) {
        return false;
    }
    if (currentTab_->isConnect()) {
        onDisconnectAction();
    }
    return currentTab_ != nullptr && !currentTab_->isConnect();
}

bool MainWindow::sendTextToCurrent(QString text, bool interpretEscapes) {
    if (currentTab_ == nullptr || currentTab_->isFileAccessBusy()) {
        return false;
    }
    if (interpretEscapes) {
        text.replace(QString("\\r"), QString("\r"));
        text.replace(QString("\\n"), QString("\n"));
        text.replace(QString("\\t"), QString("\t"));
    }
    currentTab_->sendText(text);
    return true;
}

bool MainWindow::sendBinaryToCurrent(const QByteArray &data) {
    return currentTab_ != nullptr && currentTab_->sendBinaryData(data);
}

bool MainWindow::clearCurrentScreen() {
    if (currentTab_ == nullptr) {
        return false;
    }
    currentTab_->clear();
    return true;
}

bool MainWindow::prepareZmodemUpload(
        const QStringList &filePaths) {
    return currentTab_ != nullptr && currentTab_->prepareZmodemUpload(filePaths);
}

bool MainWindow::prepareZmodemDownload(
        const QString &directoryPath) {
    return currentTab_ != nullptr && currentTab_->prepareZmodemDownload(directoryPath);
}

BaseTerminal *MainWindow::getCurrentSession() const {
    return currentTab_;
}
