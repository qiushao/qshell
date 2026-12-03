#include "core/ConfigManager.h"
#include "ui/MainWindow.h"
#include "ui/session/CollapsibleDockWidget.h"
#include "ui/session/SessionTreeWidget.h"
#include "ui/session/SftpFileTree.h"
#include "ui/terminal/SSHTerminal.h"

#include <QApplication>
#include <QAction>
#include <QDeadlineTimer>
#include <QLayout>
#include <QMessageBox>
#include <QPushButton>
#include <QStyle>
#include <QThread>

namespace {
void require(bool ok, const char *message) {
    if (!ok) qFatal("%s", message);
}

template<typename Predicate>
void waitFor(Predicate ready, const char *message) {
    QDeadlineTimer timeout(5000);
    while (!ready()) {
        require(!timeout.hasExpired(), message);
        QApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
}

QTreeWidgetItem *child(QTreeWidgetItem *item, const QString &name) {
    for (int i = 0; i < item->childCount(); ++i)
        if (item->child(i)->text(0) == name) return item->child(i);
    return nullptr;
}

void reopen(QTreeWidgetItem *item) {
    item->setExpanded(false);
    item->setExpanded(true);
}

void checkTree() {
    SftpFileTree files;
    auto *tree = files.findChild<QTreeWidget *>();
    QList<QByteArray> paths;
    quint64 id = 0;
    QObject::connect(&files, &SftpFileTree::listDirectory, [&](quint64 request, const QByteArray &path) {
        id = request;
        paths.append(path);
    });
    files.setRootPath("/login");
    auto *root = tree->topLevelItem(0);
    files.directoryListed(id, {{"A", true}, {"C", true}}, 0);
    auto *a = child(root, "A");
    a->setExpanded(true);
    files.directoryListed(id, {{"B", true}, {"old", false}, {"removed", false}}, 0);
    const auto folderImage = files.style()->standardIcon(QStyle::SP_DirIcon).pixmap(16, 16).toImage();
    const auto fileImage = files.style()->standardIcon(QStyle::SP_FileIcon).pixmap(16, 16).toImage();
    require(root->icon(0).pixmap(16, 16).toImage() == folderImage &&
            a->icon(0).pixmap(16, 16).toImage() == folderImage &&
            child(a, "old")->icon(0).pixmap(16, 16).toImage() == fileImage, "incorrect directory or file icon");
    require(paths == QList<QByteArray>{"/login", "/login/A"}, "eagerly read a nested or sibling directory");

    reopen(a);
    const auto old = id;
    reopen(a);
    require(id != old && paths.count("/login/A") == 3, "each expansion must issue a fresh request");
    files.directoryListed(old, {{"obsolete", false}}, 0);
    require(!child(a, "obsolete") && child(a, "old"), "stale result changed the tree");
    files.directoryListed(id, {{"B", true}, {"renamed", false}, {"added", false}}, 0);
    require(a->childCount() == 3 && child(a, "renamed") && child(a, "added"), "refresh lost additions or deletions");

    auto *b = child(a, "B");
    b->setExpanded(true);
    files.directoryListed(id, {}, 0);
    require(b->childCount() == 0 && b->childIndicatorPolicy() == QTreeWidgetItem::ShowIndicator,
            "empty directory lost its expansion arrow");
    reopen(b);
    files.directoryListed(id, {}, LIBSSH2_FX_PERMISSION_DENIED);
    require(child(b, "Permission denied"), "directory error missing");
    reopen(b);
    files.directoryListed(id, {{"new", false}}, 0);
    require(b->childCount() == 1 && child(b, "new"), "retry did not replace the error");
    reopen(a);
    files.directoryListed(id, {{"B", true}}, 0);
    require(child(a, "B") == b && b->isExpanded() && child(b, "new"), "parent refresh discarded a nested listing");
    reopen(b);
    const auto removed = id;
    reopen(a);
    files.directoryListed(id, {{"B", false}}, 0);
    files.directoryListed(removed, {{"late", false}}, 0);
    require(child(a, "B")->childCount() == 0, "reply reached a replacement node");
    require(child(a, "B")->icon(0).pixmap(16, 16).toImage() == fileImage, "replacement file retained folder icon");

    require(!files.findChild<QPushButton *>(), "parent button still present");
    reopen(a);
    files.directoryListed(id, {{".config", true}, {".profile", false}}, 0);
    auto *action = tree->actions().value(0);
    require(tree->contextMenuPolicy() == Qt::ActionsContextMenu && action && action->isCheckable(),
            "missing hidden files context action");
    require(child(a, ".config")->isHidden() && child(a, ".profile")->isHidden(), "dot entries visible by default");
    action->trigger();
    require(!child(a, ".config")->isHidden() && !child(a, ".profile")->isHidden(), "dot entries still hidden");
    action->trigger();
    require(child(a, ".profile")->isHidden(), "dot file still visible");
    files.setRootPath("/");
    files.directoryListed(old, {{"late", false}}, 0);
    require(tree->topLevelItem(0)->childCount() == 0, "root change accepted an old reply");
}

QPushButton *button(QWidget *widget, const QString &caption) {
    for (auto *candidate : widget->findChildren<QPushButton *>())
        if (candidate->text() == caption) return candidate;
    qFatal("Cannot find button %s", qPrintable(caption));
}

void checkLive(const QStringList &args) {
    const QString &fixture = args.at(1);
    auto *config = ConfigManager::instance();
    for (int i = 0; i < 2; ++i) {
        SessionData session;
        session.name = session.id = QString::number(i);
        session.protocolType = ProtocolType::SSH;
        session.sshConfig.host = "127.0.0.1";
        session.sshConfig.port = args.at(3 + i).toInt();
        session.sshConfig.username = args.at(2);
        session.sshConfig.privateKeyPath = fixture + "/client";
        config->addSession(session);
    }

    int completed = 0;
    MainWindow window;
    auto *dock = window.findChild<CollapsibleDockWidget *>();
    auto *view = dock->findChild<SftpFileTree *>();
    auto *tree = view->findChild<QTreeWidget *>();
    auto *sessions = dock->findChild<SessionTreeWidget *>();
    auto *files = button(dock, "Files");
    auto *sessionButton = button(dock, "Sessions");
    require(!files->isEnabled() && sessionButton->isChecked(), "incorrect initial sidebar state");
    window.show();
    require(window.openSessionById("0"), "first SSH login failed");
    auto *ssh = qobject_cast<SSHTerminal *>(window.getCurrentSession());
    waitFor([&] { return files->isEnabled(); }, "SFTP initialization failed");
    require(!tree->topLevelItemCount(), "listed home before opening Files");
    auto *selected = sessions->topLevelItem(0);
    selected->setExpanded(true);
    sessions->setCurrentItem(selected);
    files->click();
    auto *root = tree->topLevelItem(0);
    require(root->text(0) == fixture + "/one", "incorrect canonical login directory");
    waitFor([&] { return child(root, "A"); }, "login directory was not listed");
    auto *a = child(root, "A");
    a->setExpanded(true);
    waitFor([&] { return child(a, "B"); }, "cannot read A");
    require(QFile::rename(fixture + "/one/A/before", fixture + "/one/A/after"), "fixture rename failed");
    reopen(a);
    waitFor([&] { return child(a, "after"); }, "renamed file missing");
    require(!child(a, "before"), "deleted name remains");

    auto *b = child(a, "B");
    QObject::connect(ssh, &SSHTerminal::directoryListed, &window, [&] { ++completed; });
    b->setExpanded(true);
    waitFor([&] { return completed > 0; }, "empty directory did not finish");
    require(!b->childCount(), "empty directory has unexpected children");
    QFile added(fixture + "/one/A/B/added");
    require(added.open(QIODevice::WriteOnly), "cannot populate empty fixture");
    added.close();
    reopen(b);
    waitFor([&] { return child(b, "added"); }, "empty directory did not refresh");
    auto *c = child(root, "C");
    if (!QFileInfo(fixture + "/one/C").isReadable()) {
        c->setExpanded(true);
        waitFor([&] { return child(c, "Permission denied"); }, "SFTP permission error missing");
        require(QFile::setPermissions(fixture + "/one/C", QFile::ReadOwner | QFile::ExeOwner | QFile::WriteOwner),
                "cannot restore fixture permissions");
        reopen(c);
        waitFor([&] { return !c->childCount(); }, "permission retry failed");
    }

    auto *bulk = child(root, "bulk");
    bulk->setExpanded(true);
    require(ssh->sendBinaryData("printf '%s%s\\n' SFTP_ INTERACTIVE\r"), "shell input failed");
    waitFor([&] { return ssh->getScreenText().contains("SFTP_INTERACTIVE"); }, "terminal I/O stalled");
    waitFor([&] { return bulk->childCount() == 2048; }, "large listing stalled or lost entries");
    auto *arrow = button(dock, "");
    require(files->geometry().right() == dock->titleBarWidget()->layout()->contentsRect().right(),
            "sidebar buttons are not aligned to the right edge");
    arrow->click();
    require(files->isHidden() && sessionButton->isHidden() && !view->isVisible(),
            "collapsed dock still shows browser controls");
    arrow->click();
    require(files->isVisible() && files->isChecked(), "expanding dock lost active view");
    sessionButton->click();
    require(sessions->currentItem() == selected && selected->isExpanded(), "session tree state was lost");
    files->click();

    // Switch to another ready SSH tab with a request outstanding.
    require(window.openSessionById("1"), "second SSH login failed");
    waitFor([&] { return files->isEnabled(); }, "second SFTP initialization failed");
    files->click();
    root = tree->topLevelItem(0);
    waitFor([&] { return child(root, "second-server"); }, "second server missing");
    reopen(root);
    require(window.switchToTabIndex(0), "tab switch failed");
    root = tree->topLevelItem(0);
    waitFor([&] { return child(root, "bulk"); }, "first server missing after switching");
    require(!child(root, "second-server"), "previous server populated the active tree");

    child(root, "bulk")->setExpanded(true);
    QApplication::processEvents();
    require(window.disconnectCurrentSession(), "disconnect failed");
    require(!files->isEnabled() && sessionButton->isChecked() && !tree->topLevelItemCount(), "stale disconnected tree");
    require(window.connectCurrentSession(), "reconnect failed");
    waitFor([&] { return files->isEnabled(); }, "reconnected SFTP unavailable");
    files->click();
    root = tree->topLevelItem(0);
    waitFor([&] { return child(root, "bulk"); }, "reconnect lost root");
    require(!child(root, "bulk")->childCount(), "reconnect retained old descendants");

    ssh->splitRequested(ssh, Qt::Horizontal);
    require(!files->isEnabled() && sessionButton->isChecked(), "empty split kept Files enabled");
    ssh->activated(ssh);
    require(files->isEnabled(), "selecting SSH split did not restore Files");
    require(window.switchToTabIndex(1), "cannot select second server");
    files->click();
    QTimer acknowledge;
    bool closed = false;
    QObject::connect(&acknowledge, &QTimer::timeout, [&] {
        if (auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            require(!files->isEnabled() && !tree->topLevelItemCount(), "remote logout retained the old tree");
            dialog->accept();
            closed = true;
        }
    });
    acknowledge.start(5);
    require(window.sendBinaryToCurrent("exit\r"), "cannot log out of SSH");
    waitFor([&] { return closed; }, "remote logout was not detected");
    acknowledge.stop();

    SessionData local;
    local.id = local.name = "local";
    local.protocolType = ProtocolType::LocalShell;
    config->addSession(local);
    require(window.openSessionById(local.id), "local tab failed");
    require(!files->isEnabled() && sessionButton->isChecked(), "local tab offers remote files");
    for (auto *terminal : window.findChildren<BaseTerminal *>()) terminal->disconnect();
}
}

int main(int argc, char **argv) {
    Q_INIT_RESOURCE(qtermwidget);
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("qshell-tests");
    QCoreApplication::setApplicationName("sftp-sidebar");
    checkTree();
    if (argc > 1) checkLive(QCoreApplication::arguments());
}
