#ifndef QSHELL_MAINWINDOW_H
#define QSHELL_MAINWINDOW_H

#include <QIcon>
#include <QMainWindow>
#include <QPointer>
#include <QShortcut>
#include <QStringList>
#include <functional>
#if defined(Q_OS_WIN)
#include <QAbstractNativeEventFilter>
#endif

class QLabel;
class QPoint;
class QPushButton;
class QResizeEvent;
class QTimer;
class SessionTabWidget;
class SessionTreeWidget;
class CommandButtonBar;
class CommandWindow;
class BaseTerminal;
class CollapsibleDockWidget;
class LuaScriptEngine;
class McpHttpServer;
struct SessionData;

class MainWindow : public QMainWindow
#if defined(Q_OS_WIN)
    ,
                   public QAbstractNativeEventFilter
#endif
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    void showEvent(QShowEvent *event) override;
    bool runScriptAtStartup(const QString &scriptPath, const QStringList &scriptArgs = {});
    void requestExit(int code, const std::function<void(bool)> &onDecision = {});
    Q_INVOKABLE QString getScreenText() const;
    Q_INVOKABLE QString getLastLine() const;
    Q_INVOKABLE bool openSessionById(const QString &sessionId);
    Q_INVOKABLE bool openSessionByName(const QString &sessionName);
    Q_INVOKABLE int tabCount() const;
    Q_INVOKABLE void nextTab() const;
    Q_INVOKABLE bool switchToTab(const QString &tabName) const;
    Q_INVOKABLE bool switchToTabIndex(int index) const;
    Q_INVOKABLE QString currentTabName() const;
    Q_INVOKABLE bool connectCurrentSession();
    Q_INVOKABLE bool disconnectCurrentSession() const;
    Q_INVOKABLE bool sendTextToCurrent(QString text, bool interpretEscapes = true);
    Q_INVOKABLE bool sendBinaryToCurrent(const QByteArray &data);
    Q_INVOKABLE bool sendKeyToCurrent(const QString &keyName);
    Q_INVOKABLE bool clearCurrentScreen();
    Q_INVOKABLE bool prepareZmodemUpload(const QStringList &filePaths);
    Q_INVOKABLE bool prepareZmodemDownload(const QString &directoryPath);
    BaseTerminal *getCurrentSession() const;

private slots:
    void onOpenSession(const QString &sessionId);
    void onSessionDisconnected(BaseTerminal *terminal);
    void onSessionConnected(BaseTerminal *terminal);
    void onDisconnectAction() const;
    void onTabChanged(int index);
    void onTabCloseRequested(int index);
    void onTabSplitRequested(int index, Qt::Orientation orientation);
    void onTerminalActivated(BaseTerminal *terminal);
    void onSplitRequested(BaseTerminal *terminal, Qt::Orientation orientation);
    void onCloseSplitRequested(BaseTerminal *terminal);
    void onCommandSend(const QString &command);
    void onSendKey(const QString &keyName);

    void onSettingsAction();
    void onImportConfigAction();
    void onExportConfigAction();
    void onConnectAction();
    void onExitAction();

    void onCopySelectedAction();
    void onCopyAllAction();
    void onPasteAction();
    void onFindAction();
    void onClearScreenAction();

    void onToggleToolbarAction();
    void onToggleSessionManagerAction();
    void onToggleCommandWindowAction();
    void onToggleCommandButtonAction();

    void onFullscreenAction();

    // Script menu slots
    void onRunLuaScriptAction();
    static void onStopScriptAction();
    void onRecentScriptTriggered();

    // Help menu slots
    static void onDocAction();
    void onAboutAction();
    void syncMcpServer();

private:
    void closeEvent(QCloseEvent *event) override;
    void continueExit();
    void finishExit();
    bool event(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    void retranslateUi();
    void initLuaEngine();
    void initActions();
    void initMenu();
    void initToolbar();
    void initSessionTree();
    void initTableWidget();
    void initCommandWindow();
    void initButtonBar();
    void initMcpServer();
    void restoreLayoutState();
    [[nodiscard]] bool isPointOnSessionDockSeparator(const QPoint &pos) const;
    void updatePreferredSessionDockWidth(int width);
    void applyPreferredSessionDockWidth(int width);
    void scheduleRestoreSessionDockWidth();
    void restoreSessionDockWidth();
    void exitFullscreen();
    void updateFileTransferMenu();
    static BaseTerminal *createTerminal(const SessionData &session, QWidget *parent);
    QWidget *createEmptySplitPane();
    void setupTerminal(BaseTerminal *terminal);
    void setCurrentTerminal(BaseTerminal *terminal);
    void setActiveEmptySplitPane(QWidget *pane);
    bool fillActiveEmptySplitPane(BaseTerminal *terminal);
    void closeSplitPane(QWidget *pane);
    QWidget *tabRootForWidget(QWidget *widget) const;
    int tabIndexForWidget(QWidget *widget) const;
    QWidget *tabRootForTerminal(BaseTerminal *terminal) const;
    int tabIndexForTerminal(BaseTerminal *terminal) const;
    static BaseTerminal *terminalForWidget(QWidget *widget);

#if defined(Q_OS_WIN)
    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override;
    bool copyShortcutKeyDownSeen_ = false;
#endif

    void runScript(const QString &scriptPath, const QStringList &scriptArgs = {});
    void addRecentScript(const QString &scriptPath);
    void loadRecentScripts();
    void saveRecentScripts();
    void updateRecentScriptsMenu();

    bool eventFilter(QObject *watched, QEvent *event) override;

    QIcon connectStateIcon_;
    QIcon disconnectStateIcon_;
    QIcon connectingStateIcon_;
    [[nodiscard]] const QIcon &stateIcon(const BaseTerminal *terminal) const;

    QMenuBar *mainMenuBar_ = nullptr;
    QMenu *fileMenu_ = nullptr;
    QMenu *fileTransferMenu_ = nullptr;
    QMenu *editMenu_ = nullptr;
    QMenu *viewMenu_ = nullptr;
    QMenu *scriptMenu_ = nullptr;
    QMenu *helpMenu_ = nullptr;
    QMenu *languageMenu_ = nullptr;

    QToolBar *toolBar_ = nullptr;


    QIcon toggleOnIcon_;
    QIcon toggleOffIcon_;

    QAction *settingsAction_ = nullptr;
    QAction *importConfigAction_ = nullptr;
    QAction *exportConfigAction_ = nullptr;
    QAction *connectAction_ = nullptr;
    QAction *disConnectAction_ = nullptr;
    QAction *exitAction_ = nullptr;

    QAction *copySelectedAction_ = nullptr;
    QAction *copyAllAction_ = nullptr;
    QAction *pasteAction_ = nullptr;
    QAction *findAction_ = nullptr;
    QAction *clearScreenAction_ = nullptr;

    QAction *toggleToolbarAction_ = nullptr;
    QAction *toggleSessionManagerAction_ = nullptr;
    QAction *toggleCommandWindowAction_ = nullptr;
    QAction *toggleCommandButtonAction_ = nullptr;

    QAction *fullscreenAction_ = nullptr;

    // Script actions
    QAction *runLuaScriptAction_ = nullptr;
    QAction *stopScriptAction_ = nullptr;
    QMenu *recentScriptMenu_ = nullptr;
    QStringList recentScripts_;
    static constexpr int MaxRecentScripts = 10;

    // Help actions
    QAction *docAction_ = nullptr;
    QAction *aboutAction_ = nullptr;

    // session table
    BaseTerminal *currentTab_ = nullptr;
    QPointer<QWidget> activeEmptySplitPane_;
    SessionTabWidget *tabWidget_ = nullptr;
    QLabel *workspaceTitle_ = nullptr;
    QLabel *workspaceHint_ = nullptr;
    QPushButton *newSessionButton_ = nullptr;
    SessionTreeWidget *treeWidget_ = nullptr;

    // session manager
    struct SessionDockRestoreAttempt {
        int windowWidth = -1;
        int centralMinWidth = -1;
        int targetWidth = -1;
        [[nodiscard]] bool operator==(const SessionDockRestoreAttempt &other) const {
            return windowWidth == other.windowWidth &&
                   centralMinWidth == other.centralMinWidth &&
                   targetWidth == other.targetWidth;
        }
    };
    CollapsibleDockWidget *sessionDock_ = nullptr;
    SessionTreeWidget *sessionTree_ = nullptr;
    QTimer *sessionDockRestoreTimer_ = nullptr;
    int preferredSessionDockWidth_ = 300;
    int sessionDockWidthBeforeDrag_ = 0;
    bool draggingSessionDockSeparator_ = false;
    bool restoringSessionDockWidth_ = false;
    bool firstShow_ = true;
    SessionDockRestoreAttempt lastSessionDockRestoreAttempt_{};

    // command window
    QDockWidget *commandWindowDock_ = nullptr;
    CommandWindow *commandWindow_ = nullptr;

    // command button bar
    CommandButtonBar *commandButtonBar_ = nullptr;

    // full screen
    bool isFullscreen_ = false;
    QWidget *fullscreenWidget_ = nullptr;
    QWidget *fullscreenWindow_ = nullptr;
    QShortcut *escShortcut_ = nullptr;
    QShortcut *fullscreenShortcut_ = nullptr;

    LuaScriptEngine *luaEngine_ = nullptr;
    int runningScripts_ = 0;
    QObject *exitRequest_ = nullptr;
    int exitCode_ = 0;
    int pendingSaves_ = 0;
    bool shuttingDown_ = false;
    McpHttpServer *mcpServer_ = nullptr;
};

#endif// QSHELL_MAINWINDOW_H
