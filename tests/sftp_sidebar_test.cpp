#include "core/ConfigManager.h"
#include "ui/InterfaceTheme.h"
#include "ui/MainWindow.h"
#include "ui/session/CollapsibleDockWidget.h"
#include "ui/session/SessionTreeWidget.h"
#include "ui/session/SftpFileTree.h"
#include "ui/session/PlainTextEditor.h"
#include "ui/session/SftpTextEditor.h"
#include "ui/session/EditorFindDialog.h"
#include "ui/session/EditorFunctionDialog.h"
#include "ui/terminal/SSHTerminal.h"

#include <QApplication>
#include <QAction>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QListView>
#include <QListWidget>
#include <QScrollBar>
#include <QSet>
#include <QStackedWidget>
#include <QDeadlineTimer>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QLayout>
#include <QLabel>
#include <QLineEdit>
#include <QInputDialog>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QMessageBox>
#include <QPushButton>
#include <QStringConverter>
#include <QThread>
#include <QToolButton>
#include <QWheelEvent>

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

void checkWheelZoom() {
    PlainTextEditor editor(nullptr);
    auto font = editor.font();
    font.setPointSize(12);
    editor.setFont(font);
    editor.setPlainText(QStringLiteral(" \tX\n    X\n") + QStringLiteral("line\n").repeated(200));
    editor.show();
    QApplication::processEvents();
    auto *gutter = editor.findChild<QWidget *>("lineNumberArea");
    const int width = gutter->width();
    auto checkTab = [&] {
        QTextCursor tab(editor.document()->begin());
        tab.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, 2);
        QTextCursor spaces(editor.document()->begin().next());
        spaces.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, 4);
        require(editor.document()->begin().text() == " \tX" &&
                qAbs(editor.cursorRect(tab).x() - editor.cursorRect(spaces).x()) <= 1,
                "tab did not align to a four-space stop");
    };
    checkTab();
    auto wheel = [&](int delta, Qt::KeyboardModifiers modifiers) {
        const QPoint pos = editor.viewport()->rect().center();
        QWheelEvent event(pos, editor.viewport()->mapToGlobal(pos), {}, QPoint(0, delta),
                          Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
        QApplication::sendEvent(editor.viewport(), &event);
    };
    for (bool readOnly : {false, true}) {
        editor.setReadOnly(readOnly);
        wheel(240, Qt::ControlModifier);
        checkTab();
        require(editor.font().pointSizeF() == 14 && editor.document()->defaultFont().pointSizeF() == 14 &&
                gutter->width() > width, "Ctrl+wheel did not enlarge text and line numbers");
        wheel(-120, Qt::ControlModifier);
        wheel(-120, Qt::ControlModifier);
        checkTab();
        require(editor.font().pointSizeF() == 12 && gutter->width() == width, "Ctrl+wheel did not restore the font");
    }
    editor.verticalScrollBar()->setValue(0);
    wheel(-120, Qt::NoModifier);
    require(editor.verticalScrollBar()->value() > 0 && editor.font().pointSizeF() == 12 &&
            !editor.document()->isModified(), "wheel zoom affected scrolling or modified the file");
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
    files.directoryListed(id, {{"A", true}, {"C", true}, {".profile", false}}, 0);
    auto *a = child(root, "A");
    files.show();
    QApplication::processEvents();
    require(tree->rootIndex() == tree->indexFromItem(root) && tree->itemAt(QPoint(2, 2)) == a &&
            child(root, ".profile")->isHidden(), "login directory contents are not the visible top level");
    a->setExpanded(true);
    files.directoryListed(id, {{"B", true}, {"old", false}, {"removed", false}}, 0);
    const auto folderImage = InterfaceTheme::icon(QStringLiteral("category")).pixmap(16, 16).toImage();
    const auto fileImage = InterfaceTheme::icon(QStringLiteral("file")).pixmap(16, 16).toImage();
    const auto hidpiIcon = InterfaceTheme::icon(QStringLiteral("setting")).pixmap(QSize(16, 16), 2.0);
    require(hidpiIcon.size() == QSize(32, 32) && hidpiIcon.deviceIndependentSize() == QSizeF(16, 16),
            "scaled SVG icon applied DPR twice");
    require(!folderImage.isNull() && !fileImage.isNull() && folderImage != fileImage &&
            root->icon(0).pixmap(16, 16).toImage() == folderImage &&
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
    require(tree->contextMenuPolicy() == Qt::CustomContextMenu && action && action->isCheckable(),
            "missing hidden files context action");
    require(child(a, ".config")->isHidden() && child(a, ".profile")->isHidden(), "dot entries visible by default");
    action->trigger();
    require(!child(a, ".config")->isHidden() && !child(a, ".profile")->isHidden() &&
            !child(root, ".profile")->isHidden(), "dot entries still hidden");
    action->trigger();
    require(child(a, ".profile")->isHidden(), "dot file still visible");
    files.setRootPath("/");
    files.directoryListed(old, {{"late", false}}, 0);
    require(tree->topLevelItem(0)->childCount() == 0, "root change accepted an old reply");
    files.setRootPath("/home/user");
    files.openDirectory("/opt/project");
    require(!tree->rootIndex().isValid() && tree->currentItem()->text(0) == "/opt/project" && paths.last() == "/opt/project",
            "directory outside login home was not opened");
    files.openDirectory("/opt/project/private/work");
    files.directoryListed(id, {}, LIBSSH2_FX_PERMISSION_DENIED);
    require(tree->currentItem()->text(0) == "/opt/project/private/work" && paths.last() == "/opt/project/private/work",
            "unlistable ancestor prevented direct navigation");

}

QAbstractButton *button(QWidget *widget, const QString &caption) {
    for (auto *candidate : widget->findChildren<QAbstractButton *>())
        if (candidate->text() == caption) return candidate;
    qFatal("Cannot find button %s", qPrintable(caption));
}

void pressKey(QWidget *target, Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent press(QEvent::KeyPress, key, modifiers);
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers);
    QApplication::sendEvent(target, &release);
}

void clickItem(QTreeWidget *tree, QTreeWidgetItem *item, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    tree->scrollToItem(item);
    const QPointF pos = tree->visualItemRect(item).center();
    const QPointF globalPos = tree->viewport()->mapToGlobal(pos.toPoint());
    QMouseEvent press(QEvent::MouseButtonPress, pos, globalPos, Qt::LeftButton, Qt::LeftButton, modifiers);
    QApplication::sendEvent(tree->viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, globalPos, Qt::LeftButton, Qt::NoButton, modifiers);
    QApplication::sendEvent(tree->viewport(), &release);
}

void checkTreeSortingScrollAndMultiSelect() {
    SessionData session;
    session.id = session.name = "offline-ssh-tree";
    session.protocolType = ProtocolType::SSH;
    SSHTerminal terminal(session);
    SftpFileTree files(nullptr, &terminal);
    auto *tree = files.findChild<QTreeWidget *>();
    auto *status = files.findChild<QLabel *>();
    require(tree && status, "missing file tree widgets");

    quint64 id = 0;
    QObject::connect(&files, &SftpFileTree::listDirectory, [&](quint64 request, const QByteArray &) { id = request; });
    auto childNames = [](QTreeWidgetItem *parent) {
        QStringList names;
        for (int i = 0; i < parent->childCount(); ++i) names.append(parent->child(i)->text(0));
        return names;
    };

    // 1. Default case-insensitive lexicographical sorting by filename (initial listing and refresh).
    files.resize(160, 240);
    files.show();
    files.setRootPath("/login");
    auto *root = tree->topLevelItem(0);
    files.directoryListed(id, {{"z.txt", false}, {"B", true}, {"a.txt", false}, {".env", false}, {"a", false}, {"A", true}}, 0);
    require(childNames(root) == QStringList({".env", "A", "a", "a.txt", "B", "z.txt"}),
            "initial directory listing is not sorted case-insensitively");
    files.refreshRoot();
    files.directoryListed(id, {{"z.txt", false}, {"m", true}, {"A", true}, {"0.txt", false}, {"B", true}}, 0);
    require(childNames(root) == QStringList({"0.txt", "A", "B", "m", "z.txt"}),
            "refreshed directory listing lost case-insensitive lexicographical order");

    // 2. Horizontal scrollbar appears when deep nesting or long hidden filenames overflow width, and hides when collapsed.
    QApplication::processEvents();
    require(tree->horizontalScrollBarPolicy() == Qt::ScrollBarAsNeeded &&
            tree->horizontalScrollMode() == QAbstractItemView::ScrollPerPixel &&
            tree->textElideMode() == Qt::ElideNone, "horizontal scrolling configuration missing");
    require(tree->horizontalScrollBar()->maximum() == 0 && tree->columnWidth(0) >= tree->viewport()->width(),
            "unexpected horizontal scrollbar or narrow column for short items");

    auto *deep = child(root, "A");
    for (int depth = 0; depth < 10; ++depth) {
        deep->setExpanded(true);
        const QByteArray name = "level-" + QByteArray::number(depth);
        files.directoryListed(id, {{name, true}}, 0);
        deep = child(deep, QString::fromLatin1(name));
        require(deep, "missing deep level");
    }
    deep->setExpanded(true);
    files.directoryListed(id, {{"very-long-leaf-file-name.txt", false}}, 0);
    QApplication::processEvents();
    require(tree->horizontalScrollBar()->maximum() > 0 && tree->horizontalScrollBar()->isVisible(),
            "horizontal scrollbar did not appear for deeply nested directory");

    child(root, "A")->setExpanded(false);
    QApplication::processEvents();
    require(tree->horizontalScrollBar()->maximum() == 0,
            "horizontal scrollbar did not disappear after collapsing deep directory");

    // Long hidden filename updates horizontal scrollbar when toggled visible/hidden.
    files.refreshRoot();
    files.directoryListed(id, {{"A", true}, {"B", true}, {"C", true}, {".very-long-hidden-configuration-file-name-for-scroll-check", false}}, 0);
    QApplication::processEvents();
    require(tree->horizontalScrollBar()->maximum() == 0, "hidden long entry caused horizontal scrollbar");
    auto *showHidden = tree->actions().value(0);
    showHidden->trigger();
    QApplication::processEvents();
    require(tree->horizontalScrollBar()->maximum() > 0, "revealing long hidden entry did not show horizontal scrollbar");
    showHidden->trigger();
    QApplication::processEvents();
    require(tree->horizontalScrollBar()->maximum() == 0, "hiding long entry did not remove horizontal scrollbar");

    // 3. Ctrl + Left Click multi-selection, right-click preservation, multi-delete & ancestor deduplication.
    require(tree->selectionMode() == QAbstractItemView::ExtendedSelection, "multi-selection mode not enabled");
    files.activateWindow();
    tree->setFocus();
    waitFor([&] { return tree->hasFocus(); }, "tree did not gain focus for multi-select");
    auto *a = child(root, "A");
    auto *b = child(root, "B");
    auto *c = child(root, "C");
    clickItem(tree, a);
    require(tree->selectedItems().size() == 1 && a->isSelected(), "single click selection failed");
    clickItem(tree, c, Qt::ControlModifier);
    require(tree->selectedItems().size() == 2 && a->isSelected() && c->isSelected(),
            "Ctrl+LeftClick did not add item to selection");
    clickItem(tree, a, Qt::ControlModifier);
    require(tree->selectedItems().size() == 1 && !a->isSelected() && c->isSelected(),
            "Ctrl+LeftClick did not toggle off selected item");
    clickItem(tree, a, Qt::ControlModifier);
    require(tree->selectedItems().size() == 2 && a->isSelected() && c->isSelected(),
            "Ctrl+LeftClick did not re-select item");

    // Right-clicking one of the selected items keeps the multi-selection and disables single-only actions.
    tree->customContextMenuRequested(tree->visualItemRect(a).center());
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    require(menu, "multi-select context menu did not open");
    require(tree->selectedItems().size() == 2 && a->isSelected() && c->isSelected(),
            "right-clicking selected item cleared multi-selection");
    bool copyEnabled = false, deleteEnabled = false, renameEnabled = true, propsEnabled = true;
    for (auto *act : menu->actions()) {
        if (act->text() == "Copy") copyEnabled = act->isEnabled();
        if (act->text() == "Delete") deleteEnabled = act->isEnabled();
        if (act->text() == "Rename") renameEnabled = act->isEnabled();
        if (act->text() == "Properties") propsEnabled = act->isEnabled();
    }
    menu->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(copyEnabled && deleteEnabled && !renameEnabled && !propsEnabled,
            "multi-select context menu enabled/disabled wrong actions");

    // Delete shortcut on 2 selected items prompts with multi-item confirmation and lists their paths.
    auto message = [] { return qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); };
    files.activateWindow();
    tree->setFocus();
    pressKey(tree, Qt::Key_Delete);
    waitFor([&] { return message(); }, "Delete shortcut did not open multi-item confirmation");
    require(message()->text() == "Permanently delete 2 selected items and their contents?\n\n/login/A\n/login/C",
            "multi-item delete prompt did not list selected file paths");
    require(message()->textFormat() == Qt::PlainText, "multi-item delete prompt did not use plain text format");
    require(message()->detailedText().isEmpty(), "small multi-item delete prompt should not set detailed text");
    message()->button(QMessageBox::No)->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // Ancestor + descendant selected together deduplicates to the ancestor only.
    a->setExpanded(true);
    files.directoryListed(id, {{"child.txt", false}}, 0);
    auto *nested = child(a, "child.txt");
    require(nested, "missing nested child for ancestor deduplication test");
    files.activateWindow();
    tree->setFocus();
    clickItem(tree, a);
    clickItem(tree, nested, Qt::ControlModifier);
    require(tree->selectedItems().size() == 2 && a->isSelected() && nested->isSelected(),
            "could not select ancestor and descendant together");
    pressKey(tree, Qt::Key_Delete);
    waitFor([&] { return message(); }, "Delete on ancestor+descendant did not open confirmation");
    require(message()->text().contains("/login/A") && !message()->text().contains("selected items"),
            "ancestor + descendant selection was not deduplicated to single ancestor");
    require(message()->detailedText().isEmpty(), "single-item delete confirmation should not set detailed text");
    message()->button(QMessageBox::No)->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // Deleting more than 10 items truncates the visible path list and puts all paths in detailed text.
    b->setExpanded(true);
    QList<SftpEntry> manyEntries;
    QStringList expectedManyPaths;
    for (int i = 1; i <= 12; ++i) {
        const QString name = QString("item-%1.txt").arg(i, 2, 10, QLatin1Char('0'));
        manyEntries.append({name.toUtf8(), false});
        expectedManyPaths.append("/login/B/" + name);
    }
    files.directoryListed(id, manyEntries, 0);
    files.activateWindow();
    tree->setFocus();
    tree->clearSelection();
    for (int i = 0; i < b->childCount(); ++i) {
        b->child(i)->setSelected(true);
    }
    pressKey(tree, Qt::Key_Delete);
    waitFor([&] { return message(); }, "Delete on 12 items did not open confirmation");
    QStringList expectedLines{QStringLiteral("Permanently delete 12 selected items and their contents?"), {}};
    expectedLines.append(expectedManyPaths.mid(0, 10));
    expectedLines.append(QString::fromUtf8("… and 2 more"));
    require(message()->text() == expectedLines.join('\n'),
            "12-item delete prompt did not truncate visible path list");
    require(message()->detailedText() == expectedManyPaths.join('\n'),
            "12-item delete prompt did not include all paths in detailed text");
    message()->button(QMessageBox::No)->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // Ctrl+C on multi-selection starts copy job.
    files.activateWindow();
    tree->setFocus();
    clickItem(tree, a);
    clickItem(tree, b, Qt::ControlModifier);
    pressKey(tree, Qt::Key_C, Qt::ControlModifier);
    require(status->isVisible() && status->text().contains("Copying"), "Ctrl+C on multi-selection did not start copy job");
}

void checkTreeShortcuts() {
    SessionData session;
    session.id = session.name = "offline-ssh";
    session.protocolType = ProtocolType::SSH;
    SSHTerminal terminal(session);
    SftpFileTree files(nullptr, &terminal);
    auto *tree = files.findChild<QTreeWidget *>();
    auto *status = files.findChild<QLabel *>();
    require(tree && status, "missing file tree widgets");

    quint64 id = 0;
    QByteArray lastListedPath;
    QObject::connect(&files, &SftpFileTree::listDirectory, [&](quint64 request, const QByteArray &path) {
        id = request;
        lastListedPath = path;
    });
    auto populate = [&] {
        files.setRootPath("/login");
        auto *root = tree->topLevelItem(0);
        files.directoryListed(id, {{"A", true}, {".hidden", false}}, 0);
        auto *a = child(root, "A");
        a->setExpanded(true);
        files.directoryListed(id, {{"B", true}, {"old", false}}, 0);
        auto *b = child(a, "B");
        b->setExpanded(true);
        files.directoryListed(id, {}, LIBSSH2_FX_PERMISSION_DENIED);
        return root;
    };
    auto focusTree = [&] {
        files.show();
        files.activateWindow();
        tree->setFocus();
        waitFor([&] { return tree->hasFocus(); }, "offline file tree did not gain focus");
    };
    auto message = [] { return qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); };

    auto *root = populate();
    focusTree();

    // Verify context menu shortcut hints.
    const QPoint itemPos = tree->visualItemRect(child(root, "A")).center();
    tree->customContextMenuRequested(itemPos);
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    require(menu, "offline file context menu did not open");
    bool sawCopy = false, sawPaste = false, sawDelete = false;
    for (auto *act : menu->actions()) {
        if (act->text() == "Copy") sawCopy = act->shortcut() == QKeySequence(QKeySequence::Copy);
        if (act->text() == "Paste") sawPaste = act->shortcut() == QKeySequence(QKeySequence::Paste);
        if (act->text() == "Delete") sawDelete = act->shortcut() == QKeySequence(QKeySequence::Delete);
    }
    menu->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(sawCopy && sawPaste && sawDelete, "context menu missing Copy/Paste/Delete shortcut hints");

    // Context menu Refresh reloads the clicked directory, parent directory for files/errors, or root on blank space.
    auto triggerRefresh = [&](const QPoint &pos) {
        tree->customContextMenuRequested(pos);
        auto *ctx = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        require(ctx, "context menu did not open for Refresh");
        QAction *refreshAct = nullptr;
        for (auto *act : ctx->actions()) {
            if (act->text() == "Refresh") {
                refreshAct = act;
            }
        }
        require(refreshAct && refreshAct->isEnabled(), "Refresh action missing or disabled");
        ctx->close();
        refreshAct->trigger();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    auto *a = child(root, "A");
    auto *oldFile = child(a, "old");
    auto *errItem = child(child(a, "B"), "Permission denied");
    lastListedPath.clear();
    triggerRefresh(tree->visualItemRect(a).center());
    require(lastListedPath == "/login/A", "Refresh on directory did not reload that directory");
    lastListedPath.clear();
    triggerRefresh(tree->visualItemRect(oldFile).center());
    require(lastListedPath == "/login/A", "Refresh on file did not reload its parent directory");
    lastListedPath.clear();
    triggerRefresh(tree->visualItemRect(errItem).center());
    require(lastListedPath == "/login/A/B", "Refresh on error item did not retry its parent directory");
    const QPoint blankPos = tree->viewport()->rect().bottomLeft();
    require(!tree->itemAt(blankPos), "expected blank area at bottom-left of tree viewport");
    lastListedPath.clear();
    triggerRefresh(blankPos);
    require(lastListedPath == "/login", "Refresh on blank area did not reload root directory");

    // Ctrl+C on a file starts a copy job and does not fall through to QAbstractItemView text copy.
    focusTree();
    QApplication::clipboard()->setText("keep-text");
    tree->setCurrentItem(child(child(root, "A"), "old"));
    pressKey(tree, Qt::Key_C, Qt::ControlModifier);
    require(status->isVisible() && status->text().contains("Copying"), "Ctrl+C did not start SFTP copy job");
    require(QApplication::clipboard()->text() == "keep-text", "Ctrl+C fell through to QAbstractItemView text copy");

    // While a job is active, Delete and Paste shortcuts are ignored.
    pressKey(tree, Qt::Key_Delete);
    QApplication::processEvents();
    require(!message(), "Delete fired while an SFTP job was running");

    // Reset tree to clear active job; test Delete on file, directory, empty selection, hidden item, error item, and root.
    files.setRootPath({});
    root = populate();
    focusTree();

    // Empty selection: Ctrl+C and Delete do nothing.
    tree->clearSelection();
    QApplication::clipboard()->setText("still-kept");
    pressKey(tree, Qt::Key_C, Qt::ControlModifier);
    pressKey(tree, Qt::Key_Delete);
    QApplication::processEvents();
    require(!status->isVisible() && QApplication::clipboard()->text() == "still-kept" && !message(),
            "Ctrl+C or Delete acted with empty selection");

    // Error placeholder item: Ctrl+C, Ctrl+V, Delete all do nothing.
    auto *mime = new QMimeData;
    mime->setUrls({QUrl::fromLocalFile("/tmp/sample.txt")});
    QApplication::clipboard()->setMimeData(mime);
    tree->setCurrentItem(child(child(child(root, "A"), "B"), "Permission denied"));
    pressKey(tree, Qt::Key_C, Qt::ControlModifier);
    pressKey(tree, Qt::Key_V, Qt::ControlModifier);
    pressKey(tree, Qt::Key_Delete);
    QApplication::processEvents();
    require(!status->isVisible() && !message(), "shortcuts acted on an error placeholder item");

    // Delete on a selected file prompts with the exact remote path.
    tree->setCurrentItem(child(child(root, "A"), "old"));
    pressKey(tree, Qt::Key_Delete);
    waitFor([&] { return message(); }, "Delete shortcut on file did not open confirmation");
    require(message()->text().contains("/login/A/old"), "Delete confirmation had wrong file path");
    message()->button(QMessageBox::No)->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // Delete on a selected directory prompts with the directory path.
    focusTree();
    tree->setCurrentItem(child(root, "A"));
    pressKey(tree, Qt::Key_Delete);
    waitFor([&] { return message(); }, "Delete shortcut on directory did not open confirmation");
    require(message()->text().contains("/login/A"), "Delete confirmation had wrong directory path");
    message()->button(QMessageBox::No)->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // Ctrl+V with clipboard file URLs starts a paste job when a file, directory, or nothing (root) is selected.
    for (int mode : {0, 1, 2}) {
        files.setRootPath({});
        root = populate();
        focusTree();
        if (mode == 0) {
            tree->setCurrentItem(child(child(root, "A"), "old"));
        } else if (mode == 1) {
            tree->setCurrentItem(child(root, "A"));
        } else {
            tree->clearSelection();
        }
        pressKey(tree, Qt::Key_V, Qt::ControlModifier);
        require(status->isVisible() && status->text().contains("Pasting"), "Ctrl+V did not start SFTP paste job");
    }

    // Ctrl+V with non-file clipboard text does nothing.
    files.setRootPath({});
    root = populate();
    focusTree();
    QApplication::clipboard()->setText("plain-text");
    tree->setCurrentItem(child(root, "A"));
    pressKey(tree, Qt::Key_V, Qt::ControlModifier);
    require(!status->isVisible(), "Ctrl+V started paste job for non-file clipboard data");

    // Visible root (openAsRoot): Ctrl+C and Delete do nothing, Ctrl+V pastes into root.
    files.openDirectory("/opt/project");
    files.directoryListed(id, {{"entry", false}}, 0);
    focusTree();
    require(tree->currentItem() == tree->topLevelItem(0), "openDirectory did not select visible root");
    QApplication::clipboard()->setText("root-kept");
    pressKey(tree, Qt::Key_C, Qt::ControlModifier);
    pressKey(tree, Qt::Key_Delete);
    QApplication::processEvents();
    require(!status->isVisible() && !message() && QApplication::clipboard()->text() == "root-kept",
            "Ctrl+C or Delete acted on root directory");
    auto *rootMime = new QMimeData;
    rootMime->setUrls({QUrl::fromLocalFile("/tmp/sample.txt")});
    QApplication::clipboard()->setMimeData(rootMime);
    pressKey(tree, Qt::Key_V, Qt::ControlModifier);
    require(status->isVisible() && status->text().contains("Pasting"), "Ctrl+V on visible root did not start paste job");
    files.setRootPath({});

    // Focus outside the tree: Delete does not trigger.
    root = populate();
    focusTree();
    tree->setCurrentItem(child(root, "A"));
    QLineEdit other;
    other.show();
    other.activateWindow();
    other.setFocus();
    waitFor([&] { return other.hasFocus(); }, "other widget did not gain focus");
    pressKey(&other, Qt::Key_Delete);
    QApplication::processEvents();
    require(!message(), "Delete fired while another widget had focus");
}

void checkFunctionParsing() {
    auto check = [](EditorLanguage language, const QString &source, const QStringList &expected) {
        const auto functions = editorFunctionOutline(language, source);
        QStringList names;
        for (const auto &function : functions) {
            names.append(function.name);
            require(source.mid(function.position, function.name.size()) == function.name,
                    "tree-sitter position does not point to the function name in Qt text");
        }
        if (names != expected) qFatal("Expected functions [%s], found [%s]",
                                      qPrintable(expected.join(", ")), qPrintable(names.join(", ")));
    };
    check(EditorLanguage::C, "void (*callback)(int);\nint (*factory(void))(int);\nint run(int x) { return x; }",
          {"factory", "run"});
    check(EditorLanguage::Cpp,
          "struct Reader { Reader() : count{0} {} int operator()(int) const; int count; };\n"
          "auto Reader::operator()(int x) const -> int { return x; }",
          {"Reader", "operator()", "Reader::operator()"});
    check(EditorLanguage::Java, "record Entry(int id) { Entry { validate(id); } }", {"Entry"});
    check(EditorLanguage::JavaScript, QStringLiteral("const msg = '🌙中'; const 处理 = ({x}) => x;\n"
                                                     "const api = { *items() { yield 处理(); } };"),
          {QStringLiteral("处理"), "items"});
    check(EditorLanguage::Shell, "cat <<'END'\nphantom() { :; }\nEND\nactual() { :; }", {"actual"});
    check(EditorLanguage::PlainText, "int fake() {}", {});
}

void checkEditorShortcuts() {
    PlainTextEditor editor(nullptr);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    waitFor([&] { return editor.hasFocus(); }, "editor did not gain focus");
    auto select = [&](int anchor, int pos) {
        QTextCursor cursor(editor.document());
        cursor.setPosition(anchor);
        cursor.setPosition(pos, QTextCursor::KeepAnchor);
        editor.setTextCursor(cursor);
    };

    const QString original = "first\n  beta\n\tgamma\nlast";
    editor.setPlainText(original);
    editor.detectLanguage("test.cpp");
    select(20, 6); // Backwards selection ending at the start of "last".
    pressKey(&editor, Qt::Key_Up, Qt::AltModifier);
    require(editor.toPlainText() == "  beta\n\tgamma\nfirst\nlast" && editor.textCursor().position() == 0 &&
            editor.textCursor().anchor() == 14, "Alt+Up did not move the selected lines and cursor together");
    pressKey(&editor, Qt::Key_Up, Qt::AltModifier);
    editor.undo();
    require(editor.toPlainText() == original && !editor.document()->isModified(), "moving lines was not one undo step");
    select(8, 8);
    pressKey(&editor, Qt::Key_Down, Qt::AltModifier);
    require(editor.toPlainText() == "first\n\tgamma\n  beta\nlast" && editor.textCursor().positionInBlock() == 2,
            "Alt+Down did not preserve the cursor column");
    editor.undo();
    select(20, 6);
    pressKey(&editor, Qt::Key_Slash, Qt::ControlModifier);
    require(editor.toPlainText() == "first\n  // beta\n\t// gamma\nlast", "Ctrl+/ changed indentation or selection bounds");
    pressKey(&editor, Qt::Key_Slash, Qt::ControlModifier);
    require(editor.toPlainText() == original, "Ctrl+/ did not uncomment the same selection");
    editor.setReadOnly(true);
    pressKey(&editor, Qt::Key_Slash, Qt::ControlModifier);
    pressKey(&editor, Qt::Key_Down, Qt::AltModifier);
    require(editor.toPlainText() == original, "shortcuts modified a read-only file");

    editor.setReadOnly(false);
    editor.setPlainText("#!/bin/sh\n\n  prepare() { :; }\nfunction publish { :; }");
    editor.detectLanguage("startup");
    editor.selectAll();
    pressKey(&editor, Qt::Key_Slash, Qt::ControlModifier);
    require(editor.toPlainText() == "#!/bin/sh\n\n  # prepare() { :; }\n# function publish { :; }",
            "shell comment shortcut lost the shebang or blank line");
    editor.undo();
    require(!editor.document()->isModified(), "commenting several lines was not one undo step");

    auto outline = [&] {
        pressKey(&editor, Qt::Key_O, Qt::ControlModifier);
        auto *dialog = editor.findChild<EditorFunctionDialog *>();
        require(dialog && dialog->isVisible(), "Ctrl+O did not open the outline");
        waitFor([&] { return dialog->findChild<QListWidget *>()->count() > 0; }, "outline found no functions");
        return dialog;
    };
    select(0, 0);
    auto *dialog = outline();
    require(dialog->findChild<QListWidget *>()->count() == 2, "shell functions missing");
    pressKey(dialog->findChild<QLineEdit *>(), Qt::Key_Escape);
    require(editor.textCursor().blockNumber() == 0, "cancelling the outline moved the cursor");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    editor.setPlainText("/* ignored\nvoid fake() {} */\n"
                        "const char *s = \"void fake2() {}\";\nint Thing::readFile(\n int n) const\n"
                        "{ if (ready()) {} return n; }\nvoid resetFlags() {}\nvoid resetFlags(int) {}\n");
    editor.detectLanguage("test.cpp");
    editor.setReadOnly(true);
    editor.setFocus();
    waitFor([&] { return editor.hasFocus(); }, "outline did not return focus to the editor");
    dialog = outline();
    auto *list = dialog->findChild<QListWidget *>();
    auto *search = dialog->findChild<QLineEdit *>();
    require(list->count() == 3, "C++ outline included a comment, string or control statement, or missed a definition");
    search->setText("missing");
    require(!list->currentItem() && list->isHidden(), "empty fuzzy results still selectable");
    search->setText("RsF");
    require(list->item(0)->isHidden() && list->currentRow() == 1, "case-insensitive subsequence filtering failed");
    pressKey(search, Qt::Key_Down);
    pressKey(search, Qt::Key_Return);
    require(!dialog->isVisible() && editor.textCursor().blockNumber() == 7 && !editor.document()->isModified(),
            "keyboard selection did not jump to the chosen overload in a read-only file");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    for (const auto &path : {"example.js", "App.java"}) {
        const bool java = QString(path).endsWith(".java");
        editor.setPlainText(java ? "class App { void readFile() throws IOException {} }"
                                 : "const readFile = async (path) => path; function run() {}");
        editor.detectLanguage(path);
        waitFor([&] { return editor.hasFocus(); }, "focus lost after jumping to a function");
        dialog = outline();
        list = dialog->findChild<QListWidget *>();
        require(list->count() == (java ? 1 : 2) && list->item(0)->text().startsWith("readFile"),
                "Java method or JavaScript function missing from the outline");
        dialog->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
}

SftpTextEditor *openEditor(MainWindow &window, QTreeWidget *tree, QTreeWidgetItem *item) {
    tree->itemDoubleClicked(item, 0);
    for (auto *topLevel : QApplication::topLevelWidgets()) {
        auto *dialog = qobject_cast<SftpTextEditor *>(topLevel);
        if (dialog && dialog->isVisible() && dialog->windowTitle().contains(item->text(0))) {
            require(!dialog->isModal() && window.isEnabled(), "editor blocks the terminal window");
            return dialog;
        }
    }
    qFatal("double click did not open the editor");
}

void closeEditor(SftpTextEditor *dialog) {
    QPointer<SftpTextEditor> guard(dialog);
    dialog->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!guard, "editor did not close");
}

void checkReadOnly(MainWindow &window, QTreeWidget *tree, QTreeWidgetItem *item) {
    auto *dialog = openEditor(window, tree, item);
    auto *edit = dialog->findChild<QPlainTextEdit *>();
    waitFor([&] { return edit->toPlainText() == "view only"; }, "read-only file did not load");
    require(edit->isReadOnly() && dialog->windowTitle().contains("Read-only"), "file did not open in read-only mode");
    button(dialog, "Find text")->click();
    dialog->findChild<QLineEdit *>()->setText("view");
    button(dialog, "Next")->click();
    edit->copy();
    require(QApplication::clipboard()->text() == "view", "cannot search and copy read-only text");
    QKeyEvent key(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, "x");
    QApplication::sendEvent(edit, &key);
    require(edit->toPlainText() == "view only" && !button(dialog, "Save")->isEnabled(), "read-only editor accepted input");
    closeEditor(dialog);
}

void checkEditor(MainWindow &window, QTreeWidget *tree, QTreeWidgetItem *directory, const QString &fixture) {
    if (!QFileInfo(fixture + "/one/A/readonly.txt").isWritable())
        checkReadOnly(window, tree, child(directory, "readonly.txt"));

    auto checkHighlighting = [&](const QString &name, const QStringList &expected) {
        auto *config = openEditor(window, tree, child(directory, name));
        auto *document = config->findChild<QPlainTextEdit *>()->document();
        waitFor([&] { return !document->begin().layout()->formats().isEmpty(); }, "configuration file did not highlight");
        QStringList tokens;
        QSet<QRgb> colors;
        for (auto block = document->begin(); block.isValid(); block = block.next()) {
            for (const auto &range : block.layout()->formats()) {
                tokens.append(block.text().mid(range.start, range.length).trimmed());
                colors.insert(range.format.foreground().color().rgb());
            }
        }
        require(tokens == expected && colors.size() == 4 && !document->isModified(),
                qPrintable(name + " has incorrect highlighting: " + tokens.join(" | ")));
        closeEditor(config);
    };
    checkHighlighting("settings.INI", {"[network]", "url", "\"https://host/#part;two\"", "; endpoint", "# disabled", "mode", "auto"});
    checkHighlighting("settings.JSON", {R"("a\"b")", "\"true // text\"", "\"values\"", "-1.25e+3", "true", "false", "null"});

    auto *dialog = openEditor(window, tree, child(directory, "example.cpp"));
    auto *edit = dialog->findChild<QPlainTextEdit *>();
    waitFor([&] { return !edit->isReadOnly(); }, "text file did not open");
    require(edit->toPlainText() == "int a; /* comment\nends */ int b;\n", "wrong decoding or newlines");
    const auto first = edit->document()->begin();
    waitFor([&] { return first.layout()->formats().size() >= 2; }, "missing syntax highlighting");
    require(first.next().layout()->formats().size() >= 2, "lost multi-line comment highlighting");

    auto *area = edit->findChild<QWidget *>("lineNumberArea");
    require(area && area->isVisible() && area->geometry().right() < edit->viewport()->geometry().left(), "missing line numbers");
    require(dialog->windowFlags().testFlag(Qt::WindowMinimizeButtonHint) &&
            dialog->windowFlags().testFlag(Qt::WindowMaximizeButtonHint), "missing window controls");
    dialog->showMaximized();
    require(dialog->isMaximized(), "editor did not maximize");
    dialog->showMinimized();
    require(dialog->isMinimized(), "editor did not minimize");
    require(openEditor(window, tree, child(directory, "example.cpp")) == dialog && !dialog->isMinimized(),
            "reopening a minimized file did not restore its existing editor");
    dialog->showNormal();
    require(!dialog->isMaximized(), "editor did not restore");

    auto *find = dialog->findChild<EditorFindDialog *>();
    require(find && !find->isVisible(), "search was not initially hidden");
    dialog->activateWindow();
    edit->setFocus();
    waitFor([&] { return QApplication::activeWindow() == dialog; }, "editor did not gain focus");
    pressKey(edit, Qt::Key_F, Qt::ControlModifier);
    waitFor([&] { return find->isVisible() && QApplication::activeWindow() == find; }, "Ctrl+F did not open the search window");
    auto *search = find->findChild<QLineEdit *>();
    search->setText("int");
    for (int pos : {0, 26, 0}) {
        button(find, "Next")->click();
        require(edit->textCursor().selectionStart() == pos && edit->textCursor().selectedText() == "int", "find next/wrap failed");
    }
    pressKey(search, Qt::Key_F3, Qt::ShiftModifier);
    require(edit->textCursor().selectionStart() == 26, "Shift+F3 did not find previous");
    pressKey(search, Qt::Key_F3);
    require(edit->textCursor().selectionStart() == 0, "F3 did not find next");

    auto *results = find->findChild<QListView *>(QString(), Qt::FindDirectChildrenOnly);
    button(find, "Find all")->click();
    require(results->isVisible() && results->model()->rowCount() == 2, "missing search results");
    results->activated(results->model()->index(0, 0));
    require(edit->textCursor().selectionStart() == 0, "result did not jump to the selected match");
    find->close();
    button(dialog, "Find text")->click();
    require(search->text() == "int", "search did not prefill selected text");
    for (auto *box : find->findChildren<QCheckBox *>())
        if (box->text() == "In selection") box->setChecked(true);
    button(find, "Find all")->click();
    require(results->model()->rowCount() == 1, "search escaped its selected range");
    for (auto *box : find->findChildren<QCheckBox *>())
        if (box->text() == "In selection") box->setChecked(false);
    QComboBox *mode = nullptr;
    for (auto *combo : find->findChildren<QComboBox *>())
        if (!combo->isEditable()) mode = combo;
    require(mode, "missing search mode");
    mode->setCurrentText("Regular expression");
    search->setText("comment.*ends");
    for (auto *box : find->findChildren<QCheckBox *>())
        if (box->text() == "Dot matches newline") box->setChecked(true);
    button(find, "Next")->click();
    require(edit->textCursor().selectedText().contains(QChar::ParagraphSeparator), "multiline regex did not match");
    mode->setCurrentText("Extended (escape sequences)");
    search->setText("comment\\nends");
    button(find, "Count")->click();
    require(results->model()->rowCount() == 1, "extended search count failed");
    pressKey(search, Qt::Key_Escape);
    require(!find->isVisible() && dialog->isVisible(), "Esc did not dismiss just the search window");

    edit->moveCursor(QTextCursor::End);
    edit->insertPlainText(QString::fromUtf8("// 编辑\n"));
    const auto path = fixture + "/one/A/example.cpp";
    require(QFile::rename(path, path + ".moved"), "cannot move file before save");
    button(dialog, "Save")->click();
    waitFor([&] { return button(dialog, "Save")->isEnabled(); }, "write failure did not allow retry");
    require(edit->document()->isModified(), "write failure discarded changes");
    require(QFile::rename(path + ".moved", path), "cannot restore file before retry");
    button(dialog, "Save")->click();
    waitFor([&] { return !edit->document()->isModified(); }, "remote save failed");
    QFile saved(fixture + "/one/A/example.cpp");
    require(saved.open(QIODevice::ReadOnly), "cannot read saved fixture");
    const QByteArray expected = QByteArray::fromHex("fffe") + QByteArray(QStringEncoder(QStringConverter::Utf16LE)(
        QString::fromUtf8("int a; /* comment\r\nends */ int b;\r\n// 编辑\r\n")));
    require(saved.readAll() == expected && (saved.permissions() & QFile::ExeOwner), "remote bytes or permissions changed");
    closeEditor(dialog);

    dialog = openEditor(window, tree, child(directory, "startup"));
    edit = dialog->findChild<QPlainTextEdit *>();
    waitFor([&] { return !edit->isReadOnly(); }, "Latin-1 script did not open");
    require(edit->toPlainText() == QString::fromUtf8("#!/bin/sh\necho café\n"), "Latin-1 misdetected");
    waitFor([&] { return !edit->document()->begin().next().layout()->formats().isEmpty(); }, "shell shebang ignored");
    edit->moveCursor(QTextCursor::End);
    edit->insertPlainText(QString::fromUtf8("中文"));
    button(dialog, "Save")->click();
    require(button(dialog, "Save")->isEnabled() && edit->document()->isModified(), "lossy encoding was accepted");
    edit->undo();
    edit->insertPlainText("# end");
    edit->moveCursor(QTextCursor::Start);
    edit->moveCursor(QTextCursor::NextBlock);
    pressKey(edit, Qt::Key_Slash, Qt::ControlModifier);
    pressKey(edit, Qt::Key_Up, Qt::AltModifier);
    require(edit->document()->begin().text() == QString::fromUtf8("# echo café"), "loaded shell script ignored editor shortcuts");
    edit->undo();
    button(dialog, "Save")->click();
    waitFor([&] { return !edit->document()->isModified(); }, "Latin-1 save failed");
    QFile script(fixture + "/one/A/startup");
    require(script.open(QIODevice::ReadOnly) && script.readAll() == "#!/bin/sh\r\n# echo caf\xe9\n# end",
            "Latin-1 bytes or mixed endings changed");
    closeEditor(dialog);

    dialog = openEditor(window, tree, child(directory, "App.java"));
    edit = dialog->findChild<QPlainTextEdit *>();
    waitFor([&] { return !edit->document()->begin().layout()->formats().isEmpty(); }, "Java highlighting missing");
    edit->selectAll();
    edit->insertPlainText(QStringLiteral("class App { /* 🌙 */ void skip() {} void readFile() {} }"));
    pressKey(edit, Qt::Key_O, Qt::ControlModifier);
    auto *outline = dialog->findChild<EditorFunctionDialog *>();
    require(outline && outline->isVisible(), "remote editor did not open the function list");
    auto *filter = outline->findChild<QLineEdit *>();
    filter->setText("rF");
    auto *list = outline->findChild<QListWidget *>();
    waitFor([&] { return list->currentItem() && list->currentItem()->text().startsWith("readFile"); },
            "filter typed while parsing was lost");
    pressKey(filter, Qt::Key_Return);
    require(edit->textCursor().position() == edit->toPlainText().indexOf("readFile") && edit->document()->isModified(),
            "outline did not jump to the unsaved remote method");
    edit->selectAll();
    edit->textCursor().removeSelectedText();
    button(dialog, "Save")->click();
    waitFor([&] { return !edit->document()->isModified(); }, "saving an empty file failed");
    require(QFileInfo(fixture + "/one/A/App.java").size() == 0, "old contents remained after saving");
    closeEditor(dialog);

    dialog = openEditor(window, tree, child(directory, "large.txt"));
    edit = dialog->findChild<QPlainTextEdit *>();
    waitFor([&] { return !edit->isReadOnly(); }, "large read stalled");
    auto *largeArea = edit->findChild<QWidget *>("lineNumberArea");
    require(largeArea->width() >= 4 * edit->fontMetrics().horizontalAdvance('9'), "line number width did not grow");
    const auto firstPage = largeArea->grab().toImage();
    edit->verticalScrollBar()->setValue(1000);
    require(largeArea->grab().toImage() != firstPage, "line numbers did not scroll");
    const auto large = (QByteArray("abcdefgh").repeated(32) + '\n').repeated(2048);
    require(edit->toPlainText().toLatin1() == large, "large read lost data");
    edit->moveCursor(QTextCursor::End);
    edit->insertPlainText("end");
    button(dialog, "Save")->click();
    waitFor([&] { return !edit->document()->isModified(); }, "large write stalled");
    QFile largeFile(fixture + "/one/A/large.txt");
    require(largeFile.open(QIODevice::ReadOnly) && largeFile.readAll() == large + "end", "large write lost data");
    closeEditor(dialog);

    dialog = openEditor(window, tree, child(directory, "too-large"));
    waitFor([&] { return dialog->findChild<QLabel *>("fileStatus")->text().contains("MiB"); }, "oversized file accepted");
    closeEditor(dialog);

    dialog = openEditor(window, tree, child(directory, "binary"));
    waitFor([&] { return dialog->findChild<QLabel *>("fileStatus")->text().contains("Binary"); }, "binary data accepted");
    require(dialog->findChild<QPlainTextEdit *>()->isReadOnly() && !button(dialog, "Save")->isEnabled(), "binary is editable");
    closeEditor(dialog);
}

void checkFileMenu(QTreeWidget *tree, QTreeWidgetItem *parent, SSHTerminal *ssh, const QString &fixture) {
    auto run = [&](QTreeWidgetItem *item, const QString &name) {
        if (item) tree->scrollToItem(item);
        const auto position = item ? tree->visualItemRect(item).center() : tree->viewport()->rect().bottomLeft();
        require(tree->itemAt(position) == item, "incorrect context menu target");
        tree->customContextMenuRequested(position);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        require(menu, "file context menu did not open");
        QAction *chosen = nullptr;
        for (auto *action : menu->actions()) {
            require(action->text() != "Cut", "unexpected cut action");
            if (action->text() == "Copy") require(action->shortcut() == QKeySequence(QKeySequence::Copy), "missing copy shortcut hint");
            if (action->text() == "Paste") require(action->shortcut() == QKeySequence(QKeySequence::Paste), "missing paste shortcut hint");
            if (action->text() == "Delete") require(action->shortcut() == QKeySequence(QKeySequence::Delete), "missing delete shortcut hint");
            if (action->text() == name) chosen = action;
        }
        require(chosen && chosen->isEnabled(), qPrintable("unavailable action " + name));
        menu->close();
        chosen->trigger();
    };
    auto nameDialog = [&](const QString &name) {
        auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
        require(dialog, "name prompt missing");
        dialog->setTextValue(name);
        dialog->accept();
    };
    auto message = [&] {
        return qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    };
    auto read = [](const QString &path) {
        QFile file(path);
        require(file.open(QIODevice::ReadOnly), qPrintable("cannot read " + path));
        return file.readAll();
    };

    const QString folder = "menu's files";
    const QString remote = fixture + "/one/A/" + folder;
    run(nullptr, "Create file");
    nameDialog("home-entry");
    auto *home = tree->itemFromIndex(tree->rootIndex());
    waitFor([&] { return child(home, "home-entry"); }, "blank-area action did not create a file in the login directory");
    run(child(home, "home-entry"), "Rename");
    nameDialog("home-renamed");
    waitFor([&] { return child(home, "home-renamed"); }, "top-level entry could not be renamed");
    run(parent, "Create directory");
    nameDialog(folder);
    waitFor([&] { return child(parent, folder); }, "created directory not listed");
    auto *dir = child(parent, folder);
    run(dir, "Create file");
    nameDialog("empty");
    waitFor([&] { return child(dir, "empty"); }, "created file not listed");
    run(child(dir, "empty"), "Rename");
    nameDialog("renamed");
    waitFor([&] { return child(dir, "renamed") && !child(dir, "empty"); }, "renamed file not refreshed");
    run(child(dir, "renamed"), "Properties");
    waitFor([&] { return message(); }, "properties did not open");
    require(message()->text().contains(remote + "/renamed") && message()->text().contains("Size: 0 bytes")
            && message()->text().contains("Permissions:"), "missing file attributes");
    message()->accept();
    run(child(dir, "renamed"), "Open in terminal");
    require(ssh->sendBinaryData("pwd > terminal-cwd\r"), "cannot verify terminal cwd");
    waitFor([&] { return QFileInfo(remote + "/terminal-cwd").size() > 0; }, "terminal did not enter containing directory");
    require(read(remote + "/terminal-cwd").trimmed() == remote.toUtf8(), "incorrect terminal working directory");

    const QString local = fixture + "/local folder";
    require(QDir().mkpath(local + "/empty"), "cannot set up local source folder");
    const QByteArray binary = QByteArray("\0\xff", 2).repeated(4 * 1024 * 1024 + 1);
    QFile source(local + "/.binary");
    require(source.open(QIODevice::WriteOnly) && source.write(binary) == binary.size(), "cannot populate local source");
    source.close();
    auto *mime = new QMimeData;
    mime->setData("x-special/gnome-copied-files", "copy\n" + QUrl::fromLocalFile(local).toEncoded());
    QApplication::clipboard()->setMimeData(mime);
    run(child(dir, "renamed"), "Paste");
    waitFor([&] { return child(dir, "local folder"); }, "directory upload failed");
    const auto uploaded = remote + "/local folder";
    require(QFileInfo(uploaded + "/empty").isDir() && read(uploaded + "/.binary") == binary,
            "directory upload lost hidden, binary, or empty entries");
    run(child(dir, "local folder"), "Copy");
    waitFor([&] { return QApplication::clipboard()->mimeData()->hasUrls(); }, "remote copy did not publish local URLs");
    const auto cache = QApplication::clipboard()->mimeData()->urls().first().toLocalFile();
    require(QFileInfo(cache + "/empty").isDir() && read(cache + "/.binary") == binary, "clipboard download lost data");
    run(parent, "Paste");
    waitFor([&] { return child(parent, "local folder"); }, "remote to remote paste failed");
    require(read(fixture + "/one/A/local folder/.binary") == binary, "remote paste lost binary contents");
    run(dir, "Paste");
    waitFor([&] { return message(); }, "paste collision not reported");
    require(message()->text().contains("Already exists"), "missing name conflict explanation");
    message()->accept();
    require(read(uploaded + "/.binary") == binary &&
            QDir(remote).entryList({".qshell-*"}, QDir::AllEntries | QDir::Hidden).isEmpty(),
            "paste collision replaced existing file or leaked temporary directory");

    const auto unsupported = fixture + "/with-link";
    require(QDir().mkpath(unsupported + "/empty") && QFile::link(source.fileName(), unsupported + "/link"),
            "cannot prepare interrupted upload");
    auto *links = new QMimeData;
    links->setUrls({QUrl::fromLocalFile(unsupported)});
    QApplication::clipboard()->setMimeData(links);
    run(dir, "Paste");
    waitFor([&] { return message(); }, "unsupported source type was accepted");
    message()->accept();
    require(!QFileInfo::exists(remote + "/with-link") &&
            QDir(remote).entryList({".qshell-*"}, QDir::AllEntries | QDir::Hidden).isEmpty(),
            "failed paste leaked partial files");

    run(dir, "Delete");
    message()->button(QMessageBox::No)->click();
    require(QFileInfo(remote).isDir(), "cancel deleted directory");
    require(QFile::link(source.fileName(), remote + "/link"), "cannot create symlink fixture");
    run(dir, "Delete");
    message()->button(QMessageBox::Yes)->click();
    waitFor([&] { return !child(parent, folder); }, "recursive delete failed");
    require(!QFileInfo::exists(remote) && read(source.fileName()) == binary, "delete followed symlink or changed source");
}

void checkFileShortcuts(MainWindow &window, QTreeWidget *tree, QTreeWidgetItem *parent, SSHTerminal *ssh,
                        const QString &fixture) {
    auto message = [&] {
        return qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    };
    auto read = [](const QString &path) {
        QFile file(path);
        require(file.open(QIODevice::ReadOnly), qPrintable("cannot read " + path));
        return file.readAll();
    };
    auto focusTree = [&] {
        window.activateWindow();
        tree->setFocus();
        waitFor([&] { return tree->hasFocus(); }, "file tree did not gain focus");
    };

    const QString srcDir = fixture + "/one/A/shortcut-src";
    const QString dstDir = fixture + "/one/A/shortcut-dst";
    require(QDir().mkpath(srcDir) && QDir().mkpath(dstDir), "cannot prepare shortcut test directories");
    QFile note(srcDir + "/note.txt");
    require(note.open(QIODevice::WriteOnly) && note.write("shortcut-payload") == 16, "cannot create shortcut fixture file");
    note.close();
    QFile peer(dstDir + "/peer.txt");
    require(peer.open(QIODevice::WriteOnly) && peer.write("peer") == 4, "cannot create shortcut peer file");
    peer.close();

    reopen(parent);
    waitFor([&] { return child(parent, "shortcut-src") && child(parent, "shortcut-dst"); },
            "shortcut test directories not listed");
    auto *srcItem = child(parent, "shortcut-src");
    auto *dstItem = child(parent, "shortcut-dst");
    srcItem->setExpanded(true);
    dstItem->setExpanded(true);
    waitFor([&] { return child(srcItem, "note.txt") && child(dstItem, "peer.txt"); },
            "shortcut test files not listed");

    // Ctrl+C on a file copies it via SFTP to local clipboard URLs.
    focusTree();
    QApplication::clipboard()->setText("untouched");
    tree->setCurrentItem(child(srcItem, "note.txt"));
    pressKey(tree, Qt::Key_C, Qt::ControlModifier);
    waitFor([&] { return QApplication::clipboard()->mimeData()->hasUrls(); },
            "Ctrl+C in file tree did not copy remote file to clipboard");
    const auto copiedFile = QApplication::clipboard()->mimeData()->urls().first().toLocalFile();
    require(read(copiedFile) == "shortcut-payload", "Ctrl+C copied unexpected file contents");

    // Ctrl+V on a file pastes into its containing directory.
    tree->setCurrentItem(child(dstItem, "peer.txt"));
    pressKey(tree, Qt::Key_V, Qt::ControlModifier);
    waitFor([&] { return child(dstItem, "note.txt"); }, "Ctrl+V on file did not paste into containing directory");
    require(read(dstDir + "/note.txt") == "shortcut-payload", "Ctrl+V pasted wrong file contents");

    // Ctrl+V with no selected item pastes into the root login directory.
    auto *home = tree->itemFromIndex(tree->rootIndex());
    tree->clearSelection();
    pressKey(tree, Qt::Key_V, Qt::ControlModifier);
    waitFor([&] { return child(home, "note.txt"); }, "Ctrl+V with empty selection did not paste into root directory");
    require(read(fixture + "/one/note.txt") == "shortcut-payload", "Ctrl+V into root wrote wrong contents");

    // Ctrl+C and Delete do nothing when nothing is selected (and Ctrl+C does not overwrite clipboard text).
    QApplication::clipboard()->setText("keep-clipboard");
    tree->clearSelection();
    pressKey(tree, Qt::Key_C, Qt::ControlModifier);
    pressKey(tree, Qt::Key_Delete);
    QApplication::processEvents();
    require(QApplication::clipboard()->text() == "keep-clipboard", "Ctrl+C with empty selection altered clipboard");
    require(!message(), "Delete with empty selection opened confirmation dialog");

    // Delete on a selected file opens confirmation; No cancels, Yes deletes.
    tree->setCurrentItem(child(home, "note.txt"));
    pressKey(tree, Qt::Key_Delete);
    waitFor([&] { return message(); }, "Delete key did not open confirmation dialog");
    message()->button(QMessageBox::No)->click();
    QApplication::processEvents();
    require(QFileInfo::exists(fixture + "/one/note.txt"), "cancelling Delete shortcut removed file");
    focusTree();
    tree->setCurrentItem(child(home, "note.txt"));
    pressKey(tree, Qt::Key_Delete);
    waitFor([&] { return message(); }, "second Delete key did not open confirmation dialog");
    message()->button(QMessageBox::Yes)->click();
    waitFor([&] { return !child(home, "note.txt"); }, "Delete shortcut did not delete root file");
    require(!QFileInfo::exists(fixture + "/one/note.txt"), "deleted root file still exists");

    // Delete on a selected directory deletes it recursively, and focus outside tree does not trigger Delete.
    focusTree();
    tree->setCurrentItem(dstItem);
    ssh->setFocus();
    waitFor([&] { return ssh->hasFocus(); }, "terminal did not gain focus");
    pressKey(ssh, Qt::Key_Delete);
    QApplication::processEvents();
    require(!message() && QFileInfo(dstDir).isDir(), "Delete shortcut fired while terminal had focus");

    focusTree();
    for (const QString &name : {"shortcut-dst", "shortcut-src"}) {
        tree->setCurrentItem(child(parent, name));
        pressKey(tree, Qt::Key_Delete);
        waitFor([&] { return message(); }, "Delete shortcut on directory did not prompt");
        message()->button(QMessageBox::Yes)->click();
        waitFor([&] { return !child(parent, name); }, "Delete shortcut did not remove directory");
        focusTree();
    }
    require(!QFileInfo::exists(srcDir) && !QFileInfo::exists(dstDir), "shortcut test directories remained");
}

void checkOpenWorkingDirectory(SSHTerminal *ssh, CollapsibleDockWidget *dock, QTreeWidget *tree,
                               QTreeWidgetItem *parent, const QString &fixture) {
    const QString target = fixture + "/one/A/.cwd test/deep";
    require(QDir().mkpath(target), "cannot create working directory");
    require(ssh->sendBinaryData("cd '" + target.toUtf8() + "' && touch ready\r"), "cannot change shell directory");
    waitFor([&] { return QFileInfo::exists(target + "/ready"); }, "shell did not enter target directory");
    require(ssh->sendBinaryData("printf preserved"), "cannot enter partial command");

    button(dock->titleBarWidget(), "Sessions")->click();
    button(dock->titleBarWidget(), "")->click();
    dock->hide();
    QByteArray resolved;
    bool received = false;
    const auto connection = QObject::connect(ssh, &SSHTerminal::workingDirectoryResolved, [&](const QByteArray &path) {
        resolved = path;
        received = true;
    });
    QTimer::singleShot(0, ssh, [] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        require(menu, "SSH terminal context menu missing");
        for (auto *action : menu->actions()) {
            if (action->text() == "Open Current Working Directory in Files") {
                require(action->isEnabled(), "working directory action disabled");
                menu->close();
                action->trigger();
                return;
            }
        }
        qFatal("missing working directory action");
    });
    QContextMenuEvent event(QContextMenuEvent::Mouse, QPoint(10, 10), ssh->mapToGlobal(QPoint(10, 10)));
    QApplication::sendEvent(ssh, &event);
    waitFor([&] { return received; }, "SSH working directory query stalled");
    QObject::disconnect(connection);
    require(resolved == target.toUtf8(), qPrintable("unexpected SSH working directory: " + QString::fromUtf8(resolved)));
    waitFor([&] {
        require(tree->topLevelItem(0)->text(0) == fixture + "/one", "navigation discarded the login tree");
        auto *hidden = child(parent, ".cwd test");
        auto *deep = hidden ? child(hidden, "deep") : nullptr;
        return deep && tree->isVisible() && !hidden->isHidden() && tree->currentItem() == deep &&
               deep->isExpanded() && child(deep, "ready");
    }, "terminal action did not reveal the live working directory");
    require(ssh->sendBinaryData(" > preserved-input\r"), "cannot finish partial command");
    waitFor([&] { return QFileInfo(target + "/preserved-input").size() == 9; }, "directory query damaged terminal input");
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
    auto *pages = qobject_cast<QStackedWidget *>(dock->widget());
    auto *sessions = dock->findChild<SessionTreeWidget *>();
    auto *files = button(dock->titleBarWidget(), "Files");
    auto *sessionButton = button(dock->titleBarWidget(), "Sessions");
    for (auto *control : {sessionButton, files}) {
        auto *tool = qobject_cast<QToolButton *>(control);
        require(tool && !tool->icon().isNull() && tool->toolButtonStyle() == Qt::ToolButtonIconOnly &&
                tool->autoRaise() && tool->toolTip() == tool->text() && tool->accessibleName() == tool->text(),
                "sidebar view button is missing its toolbar icon or label");
    }
    require(!files->isEnabled() && sessionButton->isChecked(), "incorrect initial sidebar state");
    window.show();
    require(window.openSessionById("0"), "first SSH login failed");
    auto *ssh = qobject_cast<SSHTerminal *>(window.getCurrentSession());
    waitFor([&] { return files->isEnabled(); }, "SFTP initialization failed");
    auto *view = dock->findChild<SftpFileTree *>();
    auto *tree = view->findChild<QTreeWidget *>();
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
    checkFileMenu(tree, a, ssh, fixture);
    checkFileShortcuts(window, tree, a, ssh, fixture);
    checkOpenWorkingDirectory(ssh, dock, tree, a, fixture);
    checkEditor(window, tree, a, fixture);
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
    auto *arrow = button(dock->titleBarWidget(), "");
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

    tree->setCurrentItem(child(b, "added"));
    tree->verticalScrollBar()->setValue(128);
    const int scroll = tree->verticalScrollBar()->value();
    require(window.openSessionById("1"), "second SSH login failed");
    waitFor([&] { return files->isEnabled(); }, "second SFTP initialization failed");
    files->click();
    auto *secondTree = pages->currentWidget()->findChild<QTreeWidget *>();
    auto *secondRoot = secondTree->topLevelItem(0);
    waitFor([&] { return child(secondRoot, "second-server"); }, "second server missing");
    checkReadOnly(window, secondTree, child(secondRoot, "second-server"));
    QFile lateEntry(fixture + "/two/late-entry");
    require(lateEntry.open(QIODevice::WriteOnly), "cannot add file to second server");
    lateEntry.close();
    files->click();
    require(window.switchToTabIndex(0), "tab switch failed");
    root = tree->topLevelItem(0);
    waitFor([&] { return child(root, "bulk"); }, "first server missing after switching");
    require(!child(root, "second-server"), "previous server populated the active tree");

    a = child(root, "A");
    require(pages->currentWidget() == view && a && a->isExpanded(), "switching sessions collapsed the first directory");
    b = child(a, "B");
    require(b && b->isExpanded() && child(b, "added") && tree->currentItem() == child(b, "added") &&
            tree->verticalScrollBar()->value() == scroll, "switching sessions lost the nested tree state");
    waitFor([&] { return child(secondRoot, "late-entry"); }, "background listing did not update its own session");
    require(!child(root, "late-entry"), "background listing leaked into the active session");

    require(window.switchToTabIndex(1), "cannot return to second server");
    sessionButton->click();
    require(window.switchToTabIndex(0) && files->isChecked() && pages->currentWidget() == view,
            "second session's sidebar choice hid the first file tree");
    reopen(child(root, "bulk"));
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
    require(files->isEnabled() && files->isChecked() && pages->currentWidget() == view, "selecting SSH split did not restore Files");
    require(window.switchToTabIndex(1) && sessionButton->isChecked(), "second session lost its sidebar choice");
    files->click();
    ssh->disconnect();
    require(!tree->topLevelItemCount() && files->isChecked() && secondTree->isVisible(),
            "disconnecting an inactive session changed the active file tree");
    QPointer<SftpFileTree> firstView(view);
    window.findChild<QTabWidget *>()->tabCloseRequested(0);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!firstView && files->isEnabled() && secondTree->isVisible(), "closing a background session kept its tree or hid the active one");
    QTimer acknowledge;
    bool closed = false;
    QObject::connect(&acknowledge, &QTimer::timeout, [&] {
        if (auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
            require(!files->isEnabled() && !secondTree->topLevelItemCount(), "remote logout retained the old tree");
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
    require(files->isEnabled() && sessionButton->isChecked(), "incorrect local sidebar after SSH logout");
    files->click();
    require(pages->currentWidget()->findChild<QTreeWidget *>() != secondTree, "local tab reused the SSH tree");
    for (auto *terminal : window.findChildren<BaseTerminal *>()) terminal->disconnect();
}

void checkLocalFiles(const QTemporaryDir &home) {
    require(QDir(home.path()).mkdir("local folder"), "cannot create local fixture directory");
    QFile note(home.filePath("local folder/note.txt"));
    require(note.open(QIODevice::WriteOnly) && note.write("hello") == 5, "cannot create local fixture file");
    note.close();

    SessionData local;
    local.id = local.name = "local";
    local.protocolType = ProtocolType::LocalShell;
    ConfigManager::instance()->addSession(local);
    MainWindow window;
    window.show();
    require(window.openSessionById(local.id), "local tab failed");
    auto *dock = window.findChild<CollapsibleDockWidget *>();
    auto *pages = qobject_cast<QStackedWidget *>(dock->widget());
    auto *files = button(dock->titleBarWidget(), "Files");
    require(files->isEnabled(), "local Files button is disabled");
    files->click();
    auto *tree = pages->currentWidget()->findChild<QTreeWidget *>();
    require(tree && tree->topLevelItemCount() == 1, "missing local file tree");
    auto *root = tree->topLevelItem(0);
    require(root->text(0) == home.path(), "local tree did not start in the shell home");
    waitFor([&] { return child(root, "local folder"); }, "local home was not listed");
    auto *folder = child(root, "local folder");
    folder->setExpanded(true);
    waitFor([&] { return child(folder, "note.txt"); }, "local folder did not expand");
    auto *dialog = openEditor(window, tree, child(folder, "note.txt"));
    auto *edit = dialog->findChild<QPlainTextEdit *>();
    waitFor([&] { return edit->toPlainText() == "hello"; }, "local file did not open");
    edit->insertPlainText("new ");
    button(dialog, "Save")->click();
    waitFor([&] { return !edit->document()->isModified(); }, "local changes did not save");
    require(note.open(QIODevice::ReadOnly) && note.readAll() == "new hello", "incorrect local file contents");
    closeEditor(dialog);

    require(window.openSessionById(local.id) && !files->isChecked(), "new session inherited local tree state");
    require(window.switchToTabIndex(0) && files->isChecked() && tree->isVisible() && folder->isExpanded(),
            "returning to local session lost its expanded tree");
    require(QDir(home.path()).mkdir("new folder"), "cannot create local refresh fixture");
    files->click();
    waitFor([&] { return child(root, "new folder"); }, "refresh missed new local directory");
    require(window.disconnectCurrentSession() && !files->isEnabled() && !tree->topLevelItemCount(),
            "disconnected local session retained its tree");
    require(window.connectCurrentSession() && files->isEnabled(), "reconnected local Files unavailable");
    for (auto *terminal : window.findChildren<BaseTerminal *>()) terminal->disconnect();
}
}

int main(int argc, char **argv) {
    const bool localOnly = argc == 2 && QByteArray(argv[1]) == "--local";
    QTemporaryDir home;
    if (localOnly) {
        require(home.isValid(), "cannot isolate local shell home");
        const auto path = home.path().toUtf8();
        qputenv("HOME", path);
        qputenv("USERPROFILE", path);
        qputenv("XDG_CONFIG_HOME", path);
        qputenv("XDG_DATA_HOME", path);
#ifdef Q_OS_UNIX
        qputenv("SHELL", "/bin/sh");
#endif
    }
    Q_INIT_RESOURCE(qtermwidget);
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("qshell-tests");
    QCoreApplication::setApplicationName("sftp-sidebar");
    if (localOnly) {
        checkLocalFiles(home);
        return 0;
    }
    checkTree();
    checkTreeSortingScrollAndMultiSelect();
    checkTreeShortcuts();
    checkWheelZoom();
    checkFunctionParsing();
    checkEditorShortcuts();
    if (argc > 1) checkLive(QCoreApplication::arguments());
}
