#include "core/ConfigManager.h"
#include "ui/MainWindow.h"
#include "ui/command/CommandButtonBar.h"
#include "ui/command/CommandWindow.h"
#include "ui/terminal/BaseTerminal.h"

#include <QApplication>
#include <QComboBox>
#include <QDebug>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextEdit>
#include <cstdlib>

namespace {
void require(bool condition, const char *message) {
    if (!condition) {
        qCritical() << message;
        std::exit(1);
    }
}
}

int main(int argc, char *argv[]) {
    QTemporaryDir storage;
    require(storage.isValid(), "cannot create isolated storage");
    qputenv("XDG_CONFIG_HOME", storage.path().toUtf8());
    qputenv("XDG_DATA_HOME", storage.path().toUtf8());
    Q_INIT_RESOURCE(qtermwidget);
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("qshell-quick-button-focus-test");
    QCoreApplication::setApplicationName("qshell-quick-button-focus-test");

    auto *config = ConfigManager::instance();
    ButtonGroup group;
    group.id = "focus-test-group";
    group.name = "Focus test";
    config->addButtonGroup(group);
    QuickButton button;
    button.id = "focus-test-button";
    button.groupId = group.id;
    button.name = "Quick command";
    button.command = "echo quick-button-focus-test\\r";
    config->addQuickButton(button);

    MainWindow window;
    auto *bar = window.findChild<CommandButtonBar *>();
    require(bar != nullptr, "missing quick button bar");
    bar->show();
    window.show();
    window.activateWindow();
    QApplication::processEvents();
    auto *quickButton = bar->findChild<QPushButton *>();
    require(quickButton != nullptr, "missing quick button");
    quickButton->click(); // No active session must also be safe.

    for (int i = 0; i < 2; ++i) {
        SessionData session;
        session.id = QString("focus-test-session-%1").arg(i);
        session.name = session.id;
        session.protocolType = ProtocolType::LocalShell;
        config->addSession(session);
        require(window.openSessionById(session.id), "cannot open terminal");
        auto *terminal = window.getCurrentSession();
        QApplication::processEvents();
        quickButton->setFocus(Qt::MouseFocusReason);
        require(quickButton->hasFocus(), "button did not receive focus before click");
        quickButton->click();
        QApplication::processEvents();
        require(terminal->hasFocus(), "quick button did not return focus to the active terminal");

        auto *command = window.findChild<CommandWindow *>();
        auto *editor = qobject_cast<QTextEdit *>(command->widget());
        editor->setFocus();
        command->commandSend("echo command-editor-focus-test\r");
        QApplication::processEvents();
        require(editor->hasFocus(), "command editor lost focus after sending a command");
    }

    // Verify single-row alignment and multi-row wrapping/shrinking geometry.
    window.resize(640, 480);
    QApplication::processEvents();
    auto *groupCombo = bar->findChild<QComboBox *>("commandGroupCombo");
    require(groupCombo != nullptr, "missing command group selector");
    const int singleRowBarHeight = bar->height();
    require(groupCombo->height() == quickButton->height(),
            "group selector and quick button heights should match");

    ButtonGroup wrapGroup;
    wrapGroup.id = "wrap-test-group";
    wrapGroup.name = "Wrap test";
    config->addButtonGroup(wrapGroup);
    for (int i = 0; i < 12; ++i) {
        QuickButton qb;
        qb.id = QString("wrap-button-%1").arg(i);
        qb.groupId = wrapGroup.id;
        qb.name = QString("Command Action %1").arg(i);
        qb.command = QString("echo %1\r").arg(i);
        config->addQuickButton(qb);
    }
    const int wrapIndex = groupCombo->findData(wrapGroup.id);
    require(wrapIndex >= 0, "wrap group not added to selector");
    groupCombo->setCurrentIndex(wrapIndex);
    QApplication::processEvents();
    QApplication::processEvents();
    const int multiRowBarHeight = bar->height();
    require(multiRowBarHeight > singleRowBarHeight,
            "multi-row quick buttons did not expand bar height");
    const QList<QPushButton *> wrappedButtons = bar->findChildren<QPushButton *>();
    require(wrappedButtons.size() == 12, "unexpected number of wrapped quick buttons");
    const QPoint comboTop = groupCombo->mapTo(bar, QPoint(0, 0));
    const QPoint firstButtonTop = wrappedButtons.first()->mapTo(bar, QPoint(0, 0));
    require(comboTop.y() == firstButtonTop.y(),
            "group selector should stay top-aligned with first row of buttons");
    const QPoint lastButtonBottom =
            wrappedButtons.last()->mapTo(bar, QPoint(0, wrappedButtons.last()->height()));
    require(lastButtonBottom.y() <= bar->height(),
            "last wrapped quick button was clipped by bar height");

    if (qEnvironmentVariableIsSet("QSHELL_QUICK_BUTTON_SCREENSHOT")) {
        window.grab().save(qEnvironmentVariable("QSHELL_QUICK_BUTTON_SCREENSHOT"));
    }

    const int singleIndex = groupCombo->findData(group.id);
    require(singleIndex >= 0, "original group missing from selector");
    groupCombo->setCurrentIndex(singleIndex);
    QApplication::processEvents();
    QApplication::processEvents();
    require(bar->height() == singleRowBarHeight,
            "bar height did not shrink back after returning to single-row group");

    for (auto *terminal : window.findChildren<BaseTerminal *>()) {
        terminal->disconnect();
    }
    qInfo() << "Quick button and command editor focus checks passed";
    return 0;
}
