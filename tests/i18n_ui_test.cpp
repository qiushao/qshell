#include "core/CommandHistory.h"
#include "core/ConfigManager.h"
#include "core/LanguageManager.h"
#include "ui/MainWindow.h"
#include "ui/SettingDialog.h"
#include "ui/command/CommandButtonBar.h"
#include "ui/command/CommandHistoryDialog.h"
#include "ui/command/CommandWindow.h"
#include "ui/session/GroupEditDialog.h"
#include "ui/session/SessionEditDialog.h"
#include "ui/session/SessionTreeWidget.h"
#include "ui/terminal/BaseTerminal.h"
#include "ui/terminal/SerialTerminal.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialogButtonBox>
#include <QFile>
#include <QHoverEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMouseEvent>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QXmlStreamReader>
#include <cstdlib>
#include <functional>

namespace {
void require(bool condition, const char *message) {
    if (!condition) {
        qCritical() << message;
        std::exit(1);
    }
}

QStringList placeholders(const QString &text) {
    QStringList result;
    auto matches = QRegularExpression("%[1-9][0-9]*|%n").globalMatch(text);
    while (matches.hasNext()) {
        result.append(matches.next().captured());
    }
    result.sort();
    return result;
}

void verifyCatalog(const QString &language) {
    QFile file(QStringLiteral(QSHELL_TRANSLATION_DIR) + "/qshell_" + language + ".ts");
    require(file.open(QIODevice::ReadOnly), "cannot read translation catalog");
    QXmlStreamReader xml(&file);
    QString context;
    int messages = 0;
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement()) continue;
        if (xml.name() == u"name") context = xml.readElementText();
        if (xml.name() != u"message") continue;
        QString source;
        QString translation;
        while (xml.readNextStartElement()) {
            if (xml.name() == u"source") source = xml.readElementText();
            else if (xml.name() == u"translation") {
                require(!xml.attributes().hasAttribute("type"), "unfinished translation");
                translation = xml.readElementText();
            } else
                xml.skipCurrentElement();
        }
        require(!translation.isEmpty(), "empty translation");
        require(placeholders(source) == placeholders(translation), "translation changed placeholders");
        const QString actual = QCoreApplication::translate(context.toUtf8(), source.toUtf8());
        if (actual != translation) {
            qCritical() << language << context << source << actual << translation;
            require(false, "embedded translation does not match catalog");
        }
        ++messages;
    }
    require(!xml.hasError() && messages >= 342, "catalog is incomplete or invalid");
}

QStringList contextMenuTexts(QWidget *widget) {
    QStringList texts;
    QTimer::singleShot(0, widget, [&texts]() {
        auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        require(popup != nullptr, "context menu did not open");
        for (auto *action: popup->actions()) {
            texts.append(action->text());
        }
        popup->close();
    });
    QContextMenuEvent event(QContextMenuEvent::Mouse, QPoint(10, 10), widget->mapToGlobal(QPoint(10, 10)));
    QApplication::sendEvent(widget, &event);
    return texts;
}

bool hasLabel(const QWidget &widget, const QString &text) {
    for (const auto *label: widget.findChildren<QLabel *>()) {
        if (label->text() == text) return true;
    }
    return false;
}

void verifyNoHoverShift(QAbstractItemView *view, const QModelIndex &index, const char *label) {
    require(view != nullptr && index.isValid(), label);
    view->clearSelection();
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(view->viewport(), &leave);
    QApplication::processEvents();
    const QRect rect = view->visualRect(index);
    require(rect.width() > 20 && rect.height() > 8, label);

    auto measure = [&](const QImage &img) {
        const int bgX = std::min(rect.right() - 4, img.width() - 1);
        const QColor bg = img.pixelColor(bgX, rect.center().y());
        int firstX = -1;
        for (int x = rect.left(); x <= rect.right() && x < img.width(); ++x) {
            for (int y = rect.top() + 2; y <= rect.bottom() - 2 && y < img.height(); ++y) {
                if (img.pixelColor(x, y) != bg) {
                    firstX = x - rect.left();
                    return std::pair<QColor, int>{bg, firstX};
                }
            }
        }
        return std::pair<QColor, int>{bg, firstX};
    };

    const auto [normalBg, normalX] = measure(view->viewport()->grab().toImage());
    QEvent enter(QEvent::Enter);
    QApplication::sendEvent(view->viewport(), &enter);
    const QPoint center = rect.center();
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
    QHoverEvent hover(QEvent::HoverMove, center, center, QPointF(-1, -1));
#else
    QHoverEvent hover(QEvent::HoverMove, center, QPointF(-1, -1));
#endif
    QApplication::sendEvent(view->viewport(), &hover);
    QMouseEvent move(QEvent::MouseMove, center, view->viewport()->mapToGlobal(center),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &move);
    QApplication::processEvents();
    const auto [hoverBg, hoverX] = measure(view->viewport()->grab().toImage());
    QApplication::sendEvent(view->viewport(), &leave);
    QApplication::processEvents();

    require(normalX >= 0 && hoverX >= 0, label);
    require(hoverBg != normalBg, label);
    require(normalX == hoverX, label);
}

void verifySingleLayerSelection(QTreeWidget *tree, const QModelIndex &index, const char *label) {
    require(tree != nullptr && index.isValid(), label);
    tree->setCurrentIndex(index);
    tree->setFocus();
    QApplication::processEvents();
    const QRect rect = tree->visualRect(index);
    require(rect.width() > 20 && rect.height() > 8, label);
    const QImage img = tree->viewport()->grab().toImage();
    const int rightX = std::min(rect.right() - 4, img.width() - 1);
    const QColor rowBg = img.pixelColor(2, rect.center().y());
    const QColor textAreaTop = img.pixelColor(rightX, rect.top() + 1);
    const QColor textAreaMid = img.pixelColor(rightX, rect.center().y());
    const QColor textAreaBot = img.pixelColor(rightX, rect.bottom() - 1);
    require(rowBg == textAreaTop && rowBg == textAreaMid && rowBg == textAreaBot, label);
}
}// namespace

int main(int argc, char *argv[]) {
    QTemporaryDir storage;
    require(storage.isValid(), "cannot create isolated storage");
    // Child processes inherit the same isolated settings to test restart behavior.
    if (argc == 1) {
        qputenv("HOME", storage.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", storage.path().toUtf8());
        qputenv("XDG_DATA_HOME", storage.path().toUtf8());
    }
    Q_INIT_RESOURCE(qtermwidget);
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("qshell-i18n-test");
    QCoreApplication::setApplicationName("qshell-i18n-test");
    auto *languages = LanguageManager::instance();
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) == "--check-language") {
        require(languages->language() == QString::fromLocal8Bit(argv[2]), "language was not restored on restart");
        return 0;
    }
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == "--check-dark") {
        MainWindow window;
        SettingDialog settings(&window);
        auto *theme = settings.findChild<QComboBox *>("interfaceTheme");
        const bool darkPalette = QApplication::palette().color(QPalette::Window).lightness() <
                                 QApplication::palette().color(QPalette::WindowText).lightness();
        require(theme && theme->currentData().toString() == "dark" && !app.styleSheet().isEmpty() &&
                        app.styleSheet().contains("tab_close_dark.png") && darkPalette &&
                        settings.findChild<QListWidget *>("navigation") != nullptr,
                "restart did not restore the dark theme with unified modern layout");
        return 0;
    }
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == "--check-warm") {
        MainWindow window;
        SettingDialog settings(&window);
        auto *theme = settings.findChild<QComboBox *>("interfaceTheme");
        const QColor windowColor = QApplication::palette().color(QPalette::Window);
        const bool warmPalette = windowColor.lightness() >
                                         QApplication::palette().color(QPalette::WindowText).lightness() &&
                                 windowColor.red() > windowColor.blue();
        require(theme && theme->currentData().toString() == "warm" && !app.styleSheet().isEmpty() &&
                        app.styleSheet().contains("tab_close_warm.png") &&
                        !app.styleSheet().contains("tab_close_dark.png") && warmPalette &&
                        settings.findChild<QListWidget *>("navigation") != nullptr,
                "restart did not restore the warm theme with unified modern layout");
        return 0;
    }
    require(LanguageManager::languageForLocale(QLocale("zh_CN")) == "zh_CN", "simplified locale detection");
    require(LanguageManager::languageForLocale(QLocale("zh_SG")) == "zh_CN", "Singapore locale detection");
    require(LanguageManager::languageForLocale(QLocale("zh_TW")) == "zh_TW", "traditional locale detection");
    require(LanguageManager::languageForLocale(QLocale("zh_HK")) == "zh_TW", "Hong Kong locale detection");
    require(LanguageManager::languageForLocale(QLocale("de_DE")) == "en", "unsupported locale fallback");

    MainWindow window;
    window.show();
    auto *menu = window.findChild<QMenu *>("languageMenu");
    require(menu != nullptr && menu->actions().size() == 3, "missing top-level language menu");
    require(window.menuBar()->actions().contains(menu->menuAction()), "language menu is not in menu bar");
    auto *command = window.findChild<CommandWindow *>();
    auto *editor = qobject_cast<QTextEdit *>(command->widget());
    editor->setPlainText("echo keep this input 中文");
    SessionData session;
    session.id = "i18n-live-session";
    session.name = "用户会话 User Session";
    session.protocolType = ProtocolType::LocalShell;
    ConfigManager::instance()->addSession(session);
    require(window.openSessionById(session.id), "cannot open live tab");
    auto *terminal = window.getCurrentSession();
    require(terminal != nullptr && terminal->isConnect(), "live terminal was not connected");
    terminal->toggleShowSearchBar();

    SessionData binarySession;
    binarySession.protocolType = ProtocolType::Serial;
    binarySession.serialConfig.dataMode = SerialDataMode::Bin;
    SerialTerminal binaryTerminal(binarySession, nullptr);
    auto *binaryInput = binaryTerminal.findChild<QLineEdit *>();
    require(binaryInput != nullptr, "missing serial input");
    binaryInput->setText("41 00 FF");

    // Drive the real progress UI without starting a file transfer.
    auto *transfer = terminal->findChild<ZmodemTransfer *>();
    require(transfer != nullptr, "missing ZMODEM transfer object");
    transfer->fileStarted(ZmodemTransfer::Direction::Download, "file.dat", 1024, 1, 2);
    auto *progress = terminal->findChild<QProgressDialog *>();
    require(progress != nullptr, "missing transfer progress dialog");

    const QStringList codes = {"zh_CN", "zh_TW", "en", "zh_CN"};
    const QStringList fileNames = {"文件", "文件", "File", "文件"};
    const QStringList fontLabels = {"字体：", "字體：", "Font Family:", "字体："};
    const QStringList sessionTitles = {"会话属性", "會話屬性", "Session Properties", "会话属性"};
    const QStringList cancelLabels = {"取消", "取消", "Cancel", "取消"};
    for (int i = 0; i < codes.size(); ++i) {
        for (auto *action: menu->actions()) {
            if (action->data().toString() == codes[i]) action->trigger();
        }
        QApplication::processEvents();
        require(languages->language() == codes[i], "menu did not change language");
        int checked = 0;
        for (auto *action: menu->actions()) {
            if (action->isChecked()) {
                ++checked;
                require(action->data().toString() == codes[i], "wrong language checked");
            }
        }
        require(checked == 1, "language choices are not exclusive");
        require(window.menuBar()->actions().first()->text() == fileNames[i], "menu not retranslated");
        require(window.getCurrentSession() == terminal && terminal->isConnect() && window.tabCount() == 1,
                "language change replaced or disconnected live terminal");
        require(window.currentTabName() == session.name, "user session name was translated");
        require(editor->toPlainText() == "echo keep this input 中文", "command input lost on switch");
        require(editor->placeholderText() == CommandWindow::tr("Enter command here... (Press Enter to send, Ctrl+Enter for new line)"),
                "command placeholder not updated");
        require(binaryInput->text() == "41 00 FF" && binaryInput->placeholderText() ==
                                                             SerialTerminal::tr("Hex bytes, e.g. 41 00 FF (Enter to send)"),
                "serial input not retranslated in place");
        require(hasLabel(*terminal, QCoreApplication::translate("SearchBar", "Find:")), "terminal search bar not retranslated");
        auto *buttons = window.findChild<CommandButtonBar *>();
        require(buttons->findChild<QComboBox *>()->currentText() == CommandButtonBar::tr("(无分组)"),
                "command group placeholder not updated");
        require(progress->windowTitle() == BaseTerminal::tr("ZMODEM 文件传输") &&
                        progress->labelText().contains(BaseTerminal::tr("正在下载")) &&
                        progress->labelText().contains("file.dat"),
                "active transfer progress not retranslated");
        const auto terminalMenu = contextMenuTexts(terminal);
        require(terminalMenu.contains(BaseTerminal::tr("复制")) &&
                        terminalMenu.contains(BaseTerminal::tr("分屏")) &&
                        terminalMenu.contains(BaseTerminal::tr("保存日志")),
                "terminal context menu not translated");
        SettingDialog settings(&window);
        require(hasLabel(settings, fontLabels[i]), "settings labels not translated");
        require(settings.windowTitle() == SettingDialog::tr("Settings"), "settings title not translated");
        auto *historySize = settings.findChild<QSpinBox *>("commandHistorySize");
        require(historySize && historySize->value() == 10000 && historySize->minimum() == 1,
                "settings did not show the default history capacity and positive range");
        require(hasLabel(settings, SettingDialog::tr("Command History Size:")), "history capacity label not translated");
        SessionEditDialog properties(&window);
        require(properties.windowTitle() == sessionTitles[i], "session properties not translated");
        auto *box = properties.findChild<QDialogButtonBox *>();
        require(box && box->button(QDialogButtonBox::Cancel)->text() == cancelLabels[i], "Qt standard buttons not translated");
        GroupEditDialog group(&window);
        require(group.windowTitle() == GroupEditDialog::tr("Group Properties"), "group dialog not translated");
        CommandHistoryDialog history(&window);
        require(history.windowTitle() == CommandHistoryDialog::tr("Command History"), "history dialog not translated");
        verifyCatalog(codes[i]);
        QSettings().sync();
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--check-language", codes[i]});
        require(child.waitForFinished(5000) && child.exitCode() == 0, "restart did not restore selected language");
        if (qEnvironmentVariableIsSet("QSHELL_I18N_SCREENSHOTS")) {
            settings.show();
            QApplication::processEvents();
            window.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/main-" + codes[i] + ".png");
            settings.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/settings-" + codes[i] + ".png");
        }
    }
    const QString previous = languages->language();
    {
        const QPalette systemPalette = QApplication::palette();
        SettingDialog settings(&window);
        auto *theme = settings.findChild<QComboBox *>("interfaceTheme");
        require(theme && theme->currentData().toString() == "system" && !app.styleSheet().isEmpty() &&
                        !app.styleSheet().contains("{{") &&
                        settings.findChild<QListWidget *>("navigation") != nullptr,
                "system theme not selected by default");
        theme->setCurrentIndex(theme->findData("dark"));
        settings.findChild<QSpinBox *>("commandHistorySize")->setValue(12345);
        settings.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        auto *config = ConfigManager::instance();
        const bool darkPalette = QApplication::palette().color(QPalette::Window).lightness() <
                                 QApplication::palette().color(QPalette::WindowText).lightness();
        require(config->load() && config->globalSettings().commandHistorySize == 12345 &&
                        config->globalSettings().interfaceTheme == "dark" && !app.styleSheet().isEmpty() &&
                        !app.styleSheet().contains("{{") &&
                        app.styleSheet().contains("tab_close_dark.png") && darkPalette &&
                        QApplication::palette("QTextEdit").color(QPalette::Base).lightness() <
                                QApplication::palette("QTextEdit").color(QPalette::Text).lightness() &&
                        QApplication::palette("QPushButton").color(QPalette::Button).lightness() <
                                QApplication::palette("QPushButton").color(QPalette::ButtonText).lightness(),
                "settings did not persist history capacity or apply the dark theme");
        require(window.getCurrentSession() == terminal && terminal->isConnect() &&
                        editor->toPlainText() == "echo keep this input 中文", "theme change interrupted a live session");
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--check-dark"});
        require(child.waitForFinished(5000) && child.exitCode() == 0, "dark theme restart check failed");
        if (auto *sessionTree = window.findChild<SessionTreeWidget *>()) {
            verifySingleLayerSelection(sessionTree, sessionTree->model()->index(0, 0),
                                       "dark theme session tree selection drew a second inner background");
        }
        SettingDialog reopened(&window);
        require(reopened.findChild<QListWidget *>("navigation") != nullptr,
                "dark theme changed settings dialog layout");
        if (qEnvironmentVariableIsSet("QSHELL_I18N_SCREENSHOTS")) {
            ButtonGroup btnGroup;
            btnGroup.name = "常用命令";
            config->addButtonGroup(btnGroup);
            QuickButton qb1;
            qb1.groupId = btnGroup.id;
            qb1.name = "查看进程";
            qb1.command = "ps aux";
            config->addQuickButton(qb1);
            QuickButton qb2;
            qb2.groupId = btnGroup.id;
            qb2.name = "磁盘空间";
            qb2.command = "df -h";
            config->addQuickButton(qb2);
            reopened.show();
            SessionEditDialog sshDialog(&window);
            SessionData sshSample;
            sshSample.name = "Production Server";
            sshSample.protocolType = ProtocolType::SSH;
            sshSample.sshConfig.host = "192.168.1.10";
            sshSample.sshConfig.username = "root";
            sshSample.sshConfig.authMethod = SSHAuthMethod::PublicKey;
            sshDialog.setSessionData(sshSample);
            sshDialog.show();
            QApplication::processEvents();
            window.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/main-dark.png");
            reopened.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/settings-dark.png");
            sshDialog.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/session-dark.png");
            sshDialog.hide();
            reopened.hide();
        }
        auto *historySize = reopened.findChild<QSpinBox *>("commandHistorySize");
        require(historySize->value() == 12345, "settings dialog did not restore the configured history capacity");
        historySize->setValue(1);
        theme = reopened.findChild<QComboBox *>("interfaceTheme");
        theme->setCurrentIndex(theme->findData("light"));
        reopened.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Cancel)->click();
        require(config->globalSettings().commandHistorySize == 12345 &&
                        config->globalSettings().interfaceTheme == "dark" &&
                        QApplication::palette().color(QPalette::Window).lightness() <
                                QApplication::palette().color(QPalette::WindowText).lightness(),
                "cancelling settings changed the theme or history capacity");
        SettingDialog lightDialog(&window);
        theme = lightDialog.findChild<QComboBox *>("interfaceTheme");
        theme->setCurrentIndex(theme->findData("light"));
        lightDialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        require(config->globalSettings().interfaceTheme == "light" && !app.styleSheet().isEmpty() &&
                        !app.styleSheet().contains("{{") &&
                        !app.styleSheet().contains("tab_close_dark.png") &&
                        QApplication::palette().color(QPalette::Window).lightness() >
                                QApplication::palette().color(QPalette::WindowText).lightness() &&
                        QApplication::palette("QTextEdit").color(QPalette::Base).lightness() >
                                QApplication::palette("QTextEdit").color(QPalette::Text).lightness() &&
                        QApplication::palette("QPushButton").color(QPalette::Button).lightness() >
                                QApplication::palette("QPushButton").color(QPalette::ButtonText).lightness() &&
                        window.getCurrentSession() == terminal,
                "switching to the light theme failed");
        SettingDialog restore(&window);
        require(restore.findChild<QListWidget *>("navigation") != nullptr,
                "light theme changed settings dialog layout");
        {
            auto *sessionTree = window.findChild<SessionTreeWidget *>();
            SessionData secondSession;
            secondSession.id = "i18n-hover-session";
            secondSession.name = "Hover Check Session";
            secondSession.protocolType = ProtocolType::LocalShell;
            ConfigManager::instance()->addSession(secondSession);
            QApplication::processEvents();
            verifyNoHoverShift(sessionTree, sessionTree->model()->index(1, 0),
                               "session tree item shifted horizontally on hover");
            verifySingleLayerSelection(sessionTree, sessionTree->model()->index(0, 0),
                                       "light theme session tree selection drew a second inner background");

            auto *completionPopup = command->findChild<QListWidget *>("commandCompletionPopup");
            require(completionPopup != nullptr, "missing command completion popup");
            completionPopup->clear();
            completionPopup->addItems({"echo first", "echo second"});
            completionPopup->resize(260, 120);
            completionPopup->show();
            QApplication::processEvents();
            verifyNoHoverShift(completionPopup, completionPopup->model()->index(1, 0),
                               "command completion popup item shifted horizontally on hover");
            completionPopup->hide();

            CommandHistory::instance().add("echo history one");
            CommandHistory::instance().add("echo history two");
            CommandHistoryDialog historyDialog(&window);
            historyDialog.resize(360, 240);
            historyDialog.show();
            QApplication::processEvents();
            auto *historyList = historyDialog.findChild<QListWidget *>("commandHistoryList");
            verifyNoHoverShift(historyList, historyList->model()->index(1, 0),
                               "command history dialog item shifted horizontally on hover");
            historyDialog.hide();
        }
        if (qEnvironmentVariableIsSet("QSHELL_I18N_SCREENSHOTS")) {
            restore.show();
            SessionEditDialog sshDialog(&window);
            SessionData sshSample;
            sshSample.name = "Production Server";
            sshSample.protocolType = ProtocolType::SSH;
            sshSample.sshConfig.host = "192.168.1.10";
            sshSample.sshConfig.username = "root";
            sshSample.sshConfig.authMethod = SSHAuthMethod::PublicKey;
            sshDialog.setSessionData(sshSample);
            sshDialog.show();
            QApplication::processEvents();
            window.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/main-light.png");
            restore.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/settings-light.png");
            sshDialog.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/session-light.png");
            sshDialog.hide();
            restore.hide();
        }
        SettingDialog warmDialog(&window);
        theme = warmDialog.findChild<QComboBox *>("interfaceTheme");
        theme->setCurrentIndex(theme->findData("warm"));
        warmDialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        const QColor warmWindow = QApplication::palette().color(QPalette::Window);
        require(config->load() && config->globalSettings().interfaceTheme == "warm" &&
                        !app.styleSheet().isEmpty() && !app.styleSheet().contains("{{") &&
                        app.styleSheet().contains("tab_close_warm.png") &&
                        !app.styleSheet().contains("tab_close_dark.png") &&
                        warmWindow.lightness() > QApplication::palette().color(QPalette::WindowText).lightness() &&
                        warmWindow.red() > warmWindow.blue() &&
                        QApplication::palette("QTextEdit").color(QPalette::Base).lightness() >
                                QApplication::palette("QTextEdit").color(QPalette::Text).lightness() &&
                        QApplication::palette("QPushButton").color(QPalette::Button).lightness() >
                                QApplication::palette("QPushButton").color(QPalette::ButtonText).lightness() &&
                        window.getCurrentSession() == terminal,
                "switching to the warm theme failed");
        QProcess warmChild;
        warmChild.start(QCoreApplication::applicationFilePath(), {"--check-warm"});
        require(warmChild.waitForFinished(5000) && warmChild.exitCode() == 0, "warm theme restart check failed");
        if (auto *sessionTree = window.findChild<SessionTreeWidget *>()) {
            verifySingleLayerSelection(sessionTree, sessionTree->model()->index(0, 0),
                                       "warm theme session tree selection drew a second inner background");
        }
        if (qEnvironmentVariableIsSet("QSHELL_I18N_SCREENSHOTS")) {
            SettingDialog warmSettings(&window);
            warmSettings.show();
            SessionEditDialog sshDialog(&window);
            SessionData sshSample;
            sshSample.name = "Production Server";
            sshSample.protocolType = ProtocolType::SSH;
            sshSample.sshConfig.host = "192.168.1.10";
            sshSample.sshConfig.username = "root";
            sshSample.sshConfig.authMethod = SSHAuthMethod::PublicKey;
            sshDialog.setSessionData(sshSample);
            sshDialog.show();
            QApplication::processEvents();
            window.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/main-warm.png");
            warmSettings.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/settings-warm.png");
            sshDialog.grab().save(qEnvironmentVariable("QSHELL_I18N_SCREENSHOTS") + "/session-warm.png");
            sshDialog.hide();
            warmSettings.hide();
        }
        theme = restore.findChild<QComboBox *>("interfaceTheme");
        theme->setCurrentIndex(theme->findData("system"));
        restore.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        require(config->globalSettings().interfaceTheme == "system" && !app.styleSheet().isEmpty() &&
                        !app.styleSheet().contains("{{") &&
                        QApplication::palette().color(QPalette::Window) == systemPalette.color(QPalette::Window) &&
                        QApplication::palette("QPushButton").color(QPalette::Button) ==
                                systemPalette.color(QPalette::Button) &&
                        window.getCurrentSession() == terminal,
                "returning to the system theme failed");
    }
    require(!languages->setLanguage("unsupported") && languages->language() == previous,
            "invalid language changed state");
    terminal->disconnect();
    qInfo() << "All language catalogs, UI switching, live session preservation and restart checks passed";
    return 0;
}
