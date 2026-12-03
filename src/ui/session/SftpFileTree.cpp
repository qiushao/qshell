#include "SftpFileTree.h"
#include "ui/terminal/SSHTerminal.h"
#include <QEvent>
#include <QAction>
#include <QStyle>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

namespace {
enum ItemRole { PathRole = Qt::UserRole, RequestRole, ErrorRole };

}

SftpFileTree::SftpFileTree(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    tree_ = new QTreeWidget(this);
    tree_->setHeaderHidden(true);
    tree_->setUniformRowHeights(true);
    layout->addWidget(tree_);

    tree_->setContextMenuPolicy(Qt::ActionsContextMenu);
    showHiddenAction_ = new QAction(tr("Show hidden files"), tree_);
    tree_->addAction(showHiddenAction_);
    showHiddenAction_->setCheckable(true);
    connect(showHiddenAction_, &QAction::toggled, this, [this](bool show) {
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            if ((*it)->parent() && (*it)->text(0).startsWith('.')) (*it)->setHidden(!show);
        }
    });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item) {
        if (item->childIndicatorPolicy() == QTreeWidgetItem::DontShowIndicator && item->data(0, PathRole).isValid())
            emit openFile(item->data(0, PathRole).toByteArray());
    });
    connect(tree_, &QTreeWidget::itemExpanded, this, &SftpFileTree::requestDirectory);
}

void SftpFileTree::setRootPath(const QByteArray &path) {
    pending_.clear();
    tree_->clear();
    rootPath_ = path;
    if (path.isEmpty()) return;

    auto *root = new QTreeWidgetItem(tree_, {QString::fromUtf8(path)});
    root->setIcon(0, style()->standardIcon(QStyle::SP_DirIcon));
    root->setData(0, PathRole, path);
    root->setToolTip(0, root->text(0));
    root->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    root->setExpanded(true);
}

void SftpFileTree::requestDirectory(QTreeWidgetItem *item) {
    pending_.remove(item->data(0, RequestRole).toULongLong());
    const quint64 request = ++nextRequest_;
    item->setData(0, RequestRole, request);
    pending_.insert(request, tree_->indexFromItem(item));
    emit listDirectory(request, item->data(0, PathRole).toByteArray());
}

QString SftpFileTree::errorText(int error) {
    if (error == LIBSSH2_FX_PERMISSION_DENIED) return tr("Permission denied");
    return tr("Cannot read directory (error %1)").arg(error);
}

void SftpFileTree::directoryListed(quint64 requestId, const QList<SftpEntry> &entries, int error) {
    // Deleting an ancestor invalidates its persistent indexes, even when a
    // different item with the same path has since appeared in the tree.
    auto *parent = tree_->itemFromIndex(pending_.take(requestId));
    if (!parent) return;

    QHash<QByteArray, QTreeWidgetItem *> existing;
    for (int i = parent->childCount() - 1; i >= 0; --i) {
        auto *child = parent->child(i);
        if (child->data(0, ErrorRole).isValid()) {
            delete child;
        } else {
            existing.insert(child->data(0, PathRole).toByteArray(), child);
        }
    }
    if (error) {
        auto *message = new QTreeWidgetItem(parent, {errorText(error)});
        message->setData(0, ErrorRole, error);
        return;
    }

    QByteArray prefix = parent->data(0, PathRole).toByteArray();
    if (!prefix.endsWith('/')) prefix += '/';
    QList<QTreeWidgetItem *> added;
    const auto folderIcon = style()->standardIcon(QStyle::SP_DirIcon);
    const auto fileIcon = style()->standardIcon(QStyle::SP_FileIcon);
    for (const auto &entry : entries) {
        const auto path = prefix + entry.name;
        auto *child = existing.take(path);
        const auto indicator = entry.directory ? QTreeWidgetItem::ShowIndicator : QTreeWidgetItem::DontShowIndicator;
        if (child && child->childIndicatorPolicy() == indicator) continue;
        delete child;
        child = new QTreeWidgetItem({QString::fromUtf8(entry.name)});
        child->setIcon(0, entry.directory ? folderIcon : fileIcon);
        child->setData(0, PathRole, path);
        child->setChildIndicatorPolicy(indicator);
        added.append(child);
    }
    qDeleteAll(existing);
    parent->addChildren(added);
    if (!showHiddenAction_->isChecked()) {
        for (auto *child : added) {
            if (child->text(0).startsWith('.')) child->setHidden(true);
        }
    }
}

void SftpFileTree::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        showHiddenAction_->setText(tr("Show hidden files"));
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            const auto error = (*it)->data(0, ErrorRole);
            if (error.isValid()) (*it)->setText(0, errorText(error.toInt()));
        }
    }
}
