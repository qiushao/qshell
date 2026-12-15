#include "SftpFileTree.h"
#include "SftpTextEditor.h"
#include "ui/git/GitDialogs.h"
#include "ui/svn/SvnActions.h"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QScreen>
#include <QTemporaryDir>
#include <QUrl>
#include <cctype>
#include "ui/InterfaceTheme.h"
#include "ui/terminal/SSHTerminal.h"
#include <QEvent>
#include <QAction>
#include <QHeaderView>
#include <QKeySequence>
#include <QSet>
#include <QShortcut>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

namespace {
constexpr auto gnomeFiles = "x-special/gnome-copied-files";

// A clipboard copy needs real local URLs for other applications. Keep the files
// alive while the clipboard or an in-flight QShell paste still references them.
class FileClipboardData : public QMimeData {
public:
    QSharedPointer<QTemporaryDir> directory;
};

void setClipboardFiles(const QStringList &paths, const QSharedPointer<QTemporaryDir> &directory = {}) {
    auto *mime = new FileClipboardData;
    mime->directory = directory;
    QList<QUrl> urls;
    QByteArrayList encoded{"copy"};
    for (const auto &path : paths) {
        const auto url = QUrl::fromLocalFile(path);
        urls.append(url);
        encoded.append(url.toEncoded());
    }
    mime->setUrls(urls);
    mime->setData(gnomeFiles, encoded.join('\n'));
    QApplication::clipboard()->setMimeData(mime);
}

QList<QUrl> clipboardFiles(const QMimeData *data) {
    if (!data) return {};
    auto urls = data->urls();
    if (urls.isEmpty() && data->hasFormat(gnomeFiles)) {
        auto lines = data->data(gnomeFiles).split('\n');
        const auto action = lines.takeFirst().trimmed();
        if (action != "copy" && action != "cut") return {};
        for (const auto &line : lines)
            if (!line.trimmed().isEmpty()) urls.append(QUrl::fromEncoded(line.trimmed()));
    }
    for (const auto &url : urls)
        if (!url.isLocalFile() || !QDir::isAbsolutePath(url.toLocalFile())) return {};
    return urls;
}

QByteArray childPath(const QByteArray &parent, const QByteArray &name) {
    return parent.endsWith('/') ? parent + name : parent + '/' + name;
}

bool isWindowsDriveRoot(const QByteArray &path) {
    return path.size() == 3 && std::isalpha(static_cast<unsigned char>(path.at(0))) != 0 &&
           path.at(1) == ':' && path.at(2) == '/';
}

bool isAbsoluteTreePath(const QByteArray &path) {
    if (path.startsWith('/')) return true;
    return path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path.at(0))) != 0 &&
           path.at(1) == ':' && path.at(2) == '/';
}

QByteArray normalizeTreePath(QByteArray path) {
    while (path.size() > 1 && path.endsWith('/') && !isWindowsDriveRoot(path)) {
        path.chop(1);
    }
    return path;
}

enum ItemRole { PathRole = Qt::UserRole, RequestRole, ErrorRole };

class FileTreeItem : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &other) const override {
        const int cmp = text(0).compare(other.text(0), Qt::CaseInsensitive);
        return cmp != 0 ? cmp < 0 : text(0) < other.text(0);
    }
};

}

SftpFileTree::SftpFileTree(QWidget *parent, BaseTerminal *terminal)
    : SftpFileTree(parent, terminal ? terminal->remoteFileAccess() : nullptr, terminal) {}

SftpFileTree::SftpFileTree(QWidget *parent, RemoteFileAccess *access, BaseTerminal *terminal)
    : QWidget(parent),
      access_(access),
      sessionTerminal_(terminal),
      isSsh_(qobject_cast<SSHTerminal *>(terminal) != nullptr) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("remoteFiles"));
    tree_->setIconSize(QSize(16, 16));
    tree_->setHeaderHidden(true);
    tree_->setUniformRowHeights(true);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setTextElideMode(Qt::ElideNone);
    tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    tree_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree_->viewport()->installEventFilter(this);
    layout->addWidget(tree_);

    status_ = new QLabel(this);
    status_->setWordWrap(true);
    status_->hide();
    layout->addWidget(status_);
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, [this] { ++clipboardRevision_; });
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, &SftpFileTree::showMenu);
    showHiddenAction_ = new QAction(tr("Show hidden files"), tree_);
    tree_->addAction(showHiddenAction_);
    showHiddenAction_->setCheckable(true);
    connect(showHiddenAction_, &QAction::toggled, this, [this](bool show) {
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            if ((*it)->parent() && (*it)->text(0).startsWith('.')) (*it)->setHidden(!show);
        }
        tree_->resizeColumnToContents(0);
    });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item) {
        if (item->data(0, ErrorRole).isValid() && item->parent()) {
            requestDirectory(item->parent());
            return;
        }
        if (item->childIndicatorPolicy() == QTreeWidgetItem::DontShowIndicator && item->data(0, PathRole).isValid())
            emit openFile(item->data(0, PathRole).toByteArray());
    });
    connect(tree_, &QTreeWidget::itemExpanded, this, &SftpFileTree::requestDirectory);
    new QShortcut(QKeySequence::Copy, tree_, [this] { copySelected(); }, Qt::WidgetShortcut);
    new QShortcut(QKeySequence::Paste, tree_, [this] { pasteSelected(); }, Qt::WidgetShortcut);
    new QShortcut(QKeySequence::Delete, tree_, [this] { deleteSelected(); }, Qt::WidgetShortcut);
    InterfaceTheme::bind(this, [this](bool dark) { updateIcons(dark); });
}

void SftpFileTree::updateIcons(bool dark) {
    const auto folderIcon = InterfaceTheme::icon(QStringLiteral("category"), dark);
    const auto fileIcon = InterfaceTheme::icon(QStringLiteral("file"), dark);
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        if ((*it)->data(0, ErrorRole).isValid()) continue;
        const bool directory = (*it)->childIndicatorPolicy() == QTreeWidgetItem::ShowIndicator;
        (*it)->setIcon(0, directory ? folderIcon : fileIcon);
    }
}

void SftpFileTree::setRootPath(const QByteArray &path, bool showRoot) {
    rootPath_ = path;
    if (rootPath_.isEmpty()) {
        delete jobGuard_;
        jobGuard_ = nullptr;
        delete rootGuard_;
        rootGuard_ = nullptr;
        status_->hide();
    } else {
        if (rootGuard_ == nullptr) {
            rootGuard_ = new QObject(this);
        }
        if (jobGuard_ == nullptr) {
            status_->hide();
        }
    }
    revealPath_.clear();
    revealParent_ = QPersistentModelIndex();
    pending_.clear();
    tree_->clear();
    if (rootPath_.isEmpty()) return;

    auto *root = new QTreeWidgetItem(tree_, {QString::fromUtf8(rootPath_)});
    root->setIcon(0, InterfaceTheme::icon(QStringLiteral("category")));
    root->setData(0, PathRole, rootPath_);
    root->setToolTip(0, root->text(0));
    root->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    tree_->setRootIndex(showRoot ? QModelIndex() : tree_->indexFromItem(root));
    root->setExpanded(true);
}

void SftpFileTree::refreshRoot() {
    if (auto *root = tree_->topLevelItem(0)) requestDirectory(root);
}

void SftpFileTree::openAsRoot(const QByteArray &path) {
    setRootPath(path, true);
    tree_->setCurrentItem(tree_->topLevelItem(0));
}

void SftpFileTree::openDirectory(const QByteArray &path) {
    const QByteArray normalized = normalizeTreePath(path);
    if (!isAbsoluteTreePath(normalized)) return;
    // Keep the login tree for its descendants. A directory outside the tree
    // (or reachable only by its exact path) can be opened as a new root.
    if (rootPath_.isEmpty() || (normalized != rootPath_ && !normalized.startsWith(childPath(rootPath_, {})))) {
        const auto home = access_ ? normalizeTreePath(access_->initialRootPath()) : QByteArray();
        if (home.isEmpty() || (normalized != home && !normalized.startsWith(childPath(home, {})))) return openAsRoot(normalized);
        setRootPath(home);
    }
    revealPath_ = normalized;
    expandForNavigation(tree_->topLevelItem(0));
}

void SftpFileTree::expandForNavigation(QTreeWidgetItem *item) {
    if (item->isHidden()) showHiddenAction_->setChecked(true);
    if (item->data(0, PathRole).toByteArray() == revealPath_) {
        revealPath_.clear();
        revealParent_ = QPersistentModelIndex();
        if (tree_->indexFromItem(item) == tree_->rootIndex()) {
            tree_->setCurrentItem(nullptr);
            tree_->scrollToTop();
        } else {
            tree_->setCurrentItem(item);
            tree_->scrollToItem(item);
        }
    } else {
        revealParent_ = tree_->indexFromItem(item);
    }
    if (!item->isExpanded()) item->setExpanded(true);
    else if (!pending_.contains(item->data(0, RequestRole).toULongLong())) requestDirectory(item);
}

void SftpFileTree::requestDirectory(QTreeWidgetItem *item) {
    const auto previous = item->data(0, RequestRole).toULongLong();
    if (!isSsh_ && pending_.contains(previous)) {
        return;
    }
    pending_.remove(previous);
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
    onDirectoryListed(requestId, entries, {}, error);
}

void SftpFileTree::onRequestProgress(quint64 requestId, const QString &stage, qint64 transferred, qint64 total) {
    if (jobGuard_ != nullptr || !pending_.contains(requestId)) {
        return;
    }
    if (stage.isEmpty()) {
        status_->hide();
        return;
    }
    if (total > 0 && transferred >= 0) {
        const int percent = static_cast<int>(qBound(qint64(0), (transferred * 100) / total, qint64(100)));
        status_->setText(QStringLiteral("%1 (%2%)").arg(stage).arg(percent));
    } else {
        status_->setText(stage);
    }
    status_->show();
}

void SftpFileTree::onDirectoryListed(quint64 requestId, const QList<RemoteFileEntry> &entries, const QString &error, int rawErrorCode) {
    // Deleting an ancestor invalidates its persistent indexes, even when a
    // different item with the same path has since appeared in the tree.
    auto *parent = tree_->itemFromIndex(pending_.take(requestId));
    if (pending_.isEmpty() && jobGuard_ == nullptr) {
        status_->hide();
    }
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
    const bool navigating = !revealPath_.isEmpty() && revealParent_ == tree_->indexFromItem(parent);
    if (rawErrorCode != 0 || !error.isEmpty()) {
        if (navigating) return openAsRoot(revealPath_);
        const QString text = !error.isEmpty() ? error : errorText(rawErrorCode);
        auto *message = new QTreeWidgetItem(parent, {text});
        message->setData(0, ErrorRole, rawErrorCode != 0 ? QVariant(rawErrorCode) : QVariant(text));
        return;
    }

    QByteArray prefix = parent->data(0, PathRole).toByteArray();
    if (!prefix.endsWith('/')) prefix += '/';
    QList<QTreeWidgetItem *> added;
    const auto folderIcon = InterfaceTheme::icon(QStringLiteral("category"));
    const auto fileIcon = InterfaceTheme::icon(QStringLiteral("file"));
    for (const auto &entry : entries) {
        const auto path = prefix + entry.name;
        auto *child = existing.take(path);
        const auto indicator = entry.directory ? QTreeWidgetItem::ShowIndicator : QTreeWidgetItem::DontShowIndicator;
        if (child && child->childIndicatorPolicy() == indicator) continue;
        delete child;
        child = new FileTreeItem({QString::fromUtf8(entry.name)});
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
    parent->sortChildren(0, Qt::AscendingOrder);
    if (navigating) {
        const auto nextSlash = revealPath_.indexOf('/', prefix.size());
        const auto nextPath = nextSlash < 0 ? revealPath_ : revealPath_.first(nextSlash);
        for (int i = 0; i < parent->childCount(); ++i) {
            auto *child = parent->child(i);
            if (child->data(0, PathRole).toByteArray() == nextPath &&
                child->childIndicatorPolicy() == QTreeWidgetItem::ShowIndicator) {
                expandForNavigation(child);
                return;
            }
        }
        openAsRoot(revealPath_);
    }
}

void SftpFileTree::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        showHiddenAction_->setText(tr("Show hidden files"));
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            const auto error = (*it)->data(0, ErrorRole);
            if (error.isValid() && error.typeId() == QMetaType::Int) (*it)->setText(0, errorText(error.toInt()));
        }
    }
}

bool SftpFileTree::eventFilter(QObject *watched, QEvent *event) {
    if (watched == tree_->viewport() && event->type() == QEvent::Resize) {
        const int width = tree_->viewport()->width();
        if (width > 0) tree_->header()->setMinimumSectionSize(width);
    }
    return QWidget::eventFilter(watched, event);
}

void SftpFileTree::showMessage(const QString &title, const QString &message, bool error) {
    auto *box = new QMessageBox(error ? QMessageBox::Warning : QMessageBox::Information, title, {},
                                QMessageBox::Ok, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setTextFormat(Qt::PlainText);
    box->setText(message);
    box->open();
}

void SftpFileTree::refresh(const QByteArray &path) {
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        if ((*it)->data(0, PathRole).toByteArray() == path) {
            // An earlier listing may have captured the directory before the mutation.
            pending_.remove((*it)->data(0, RequestRole).toULongLong());
            if ((*it)->isExpanded()) requestDirectory(*it);
            else (*it)->setExpanded(true);
            return;
        }
    }
}

bool SftpFileTree::canManageFiles() const {
    return access_ != nullptr && access_->supportsFullFileManagement() && access_->isAvailable();
}

QObject *SftpFileTree::beginJob(const QString &status) {
    jobGuard_ = new QObject(this);
    status_->setText(status);
    status_->show();
    return jobGuard_;
}

void SftpFileTree::updateJobStatus(const QString &fallbackStatus,
                                   const QString &stage,
                                   const qint64 transferred,
                                   const qint64 total) {
    if (jobGuard_ == nullptr) {
        return;
    }
    const QString label = stage.isEmpty() ? fallbackStatus : stage;
    if (total > 0 && transferred >= 0) {
        const int percent = static_cast<int>(qBound(qint64(0), (transferred * 100) / total, qint64(100)));
        status_->setText(QStringLiteral("%1 (%2%)").arg(label).arg(percent));
    } else {
        status_->setText(label);
    }
    status_->show();
}

void SftpFileTree::finishJob(const QString &title,
                             const QString &error,
                             const std::function<void(bool)> &complete) {
    if (jobGuard_ != nullptr) {
        jobGuard_->deleteLater();
        jobGuard_ = nullptr;
    }
    status_->hide();
    if (complete) {
        complete(error.isEmpty());
    }
    if (!error.isEmpty()) {
        showMessage(title, error, true);
    }
}

void SftpFileTree::copy(const QList<QByteArray> &paths) {
    if (paths.isEmpty() || !canManageFiles() || jobGuard_ != nullptr) {
        return;
    }
    if (access_->isLocalFileSystem()) {
        QStringList locals;
        for (const auto &path : paths) {
            const QString local = QString::fromUtf8(path);
            const QFileInfo info(local);
            if (!info.exists() && !info.isSymLink()) {
                showMessage(tr("Copy"), tr("Path does not exist: %1").arg(local), true);
                return;
            }
            locals.append(local);
        }
        setClipboardFiles(locals);
        return;
    }

    auto data = QSharedPointer<QTemporaryDir>::create();
    if (!data->isValid()) {
        showMessage(tr("Copy"), data->errorString(), true);
        return;
    }
    QList<RemoteFileTransferItem> items;
    QStringList locals;
    for (int i = 0; i < paths.size(); ++i) {
        const auto &path = paths.at(i);
        const QString name = QString::fromUtf8(path.mid(path.lastIndexOf('/') + 1));
        // Separate parent directories keep identical basenames independent.
        const QString bucket = data->filePath(QString::number(i));
        if (!QDir().mkdir(bucket)) {
            const auto error = QCoreApplication::translate("SftpFileJob", "Cannot create directory: %1").arg(bucket);
            showMessage(tr("Copy"), error, true);
            return;
        }
        const QString local = QDir(bucket).filePath(name);
        items.append({path, local});
        locals.append(local);
    }
    const auto revision = clipboardRevision_;
    const QString statusText = tr("Copying…");
    auto *guard = beginJob(statusText);
    access_->downloadPaths(
            items,
            guard,
            [this, statusText](const QString &stage, qint64 transferred, qint64 total) {
                updateJobStatus(statusText, stage, transferred, total);
            },
            [this, data, locals, revision](const QString &error) {
                finishJob(tr("Copy"), error, [this, data, locals, revision](bool ok) {
                    if (!ok || clipboardRevision_ != revision) {
                        return;
                    }
                    setClipboardFiles(locals, data);
                });
            });
}

void SftpFileTree::paste(const QByteArray &directory) {
    if (!canManageFiles() || jobGuard_ != nullptr) {
        return;
    }
    const auto *mime = QApplication::clipboard()->mimeData();
    const auto urls = clipboardFiles(mime);
    if (urls.isEmpty()) {
        return;
    }
    const auto *own = dynamic_cast<const FileClipboardData *>(mime);
    const auto cache = own != nullptr ? own->directory : QSharedPointer<QTemporaryDir>();
    QList<RemoteFileTransferItem> items;
    for (const auto &url : urls) {
        const auto local = QDir::cleanPath(url.toLocalFile());
        const auto name = QFileInfo(local).fileName().toUtf8();
        if (name.isEmpty() || name == "." || name == "..") {
            return;
        }
        items.append({childPath(directory, name), local});
    }
    const QString statusText = tr("Pasting…");
    auto *guard = beginJob(statusText);
    access_->uploadPaths(
            items,
            guard,
            [this, statusText](const QString &stage, qint64 transferred, qint64 total) {
                updateJobStatus(statusText, stage, transferred, total);
            },
            [this, cache, directory](const QString &error) {
                Q_UNUSED(cache);
                finishJob(tr("Paste"), error, [this, directory](bool) {
                    refresh(directory);
                });
            });
}

void SftpFileTree::editName(const QPersistentModelIndex &index, const QString &title, bool rename, bool directory) {
    auto *dialog = new QInputDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title);
    dialog->setLabelText(tr("Name"));
    if (rename) {
        dialog->setTextValue(index.data().toString());
    }
    connect(dialog, &QInputDialog::textValueSelected, this, [this, index, title, rename, directory](const QString &text) {
        if (!index.isValid() || !canManageFiles() || jobGuard_ != nullptr) {
            return;
        }
        const auto name = text.toUtf8();
        const bool invalidWindowsSeparator =
#ifdef Q_OS_WIN
                access_->isLocalFileSystem() && name.contains('\\');
#else
                false;
#endif
        if (name.isEmpty() || name == "." || name == ".." || name.contains('/') || name.contains('\0') ||
            invalidWindowsSeparator) {
            showMessage(title, tr("Enter a single file or directory name."), true);
            return;
        }
        const auto parent = (rename ? index.parent() : QModelIndex(index)).data(PathRole).toByteArray();
        const auto dest = childPath(parent, name);
        const auto path = rename ? index.data(PathRole).toByteArray() : dest;
        if (rename && dest == path) {
            return;
        }
        QObject *context = rootGuard_ != nullptr ? rootGuard_.data() : this;
        auto done = [this, title, parent](const QString &error) {
            if (!error.isEmpty()) {
                showMessage(title, error, true);
            }
            refresh(parent);
        };
        if (rename) {
            access_->renamePath(path, dest, context, done);
        } else if (directory) {
            access_->createDirectory(dest, context, done);
        } else {
            access_->createFile(dest, context, done);
        }
    });
    dialog->open();
}

void SftpFileTree::properties(const QByteArray &path) {
    if (!canManageFiles() || jobGuard_ != nullptr) {
        return;
    }
    QObject *context = rootGuard_ != nullptr ? rootGuard_.data() : this;
    access_->inspectPath(path, context, [this, path](const QString &error, const RemoteFileInfo &info) {
        if (!error.isEmpty()) {
            showMessage(tr("Properties"), error, true);
            return;
        }
        QStringList lines{tr("Path: %1").arg(QString::fromUtf8(path))};
        if (info.hasType) {
            QString type = tr("Other");
            if (info.type == RemoteFileType::Directory) {
                type = tr("Directory");
            } else if (info.type == RemoteFileType::File) {
                type = tr("File");
            } else if (info.type == RemoteFileType::Symlink) {
                type = tr("Symbolic link");
            }
            lines << tr("Type: %1").arg(type);
        }
        if (info.hasPermissions) {
            lines << tr("Permissions: %1").arg(info.permissions & 07777U, 4, 8, QLatin1Char('0'));
        }
        if (info.hasSize) {
            lines << tr("Size: %1 bytes").arg(info.size);
        }
        if (info.hasOwnerGroup) {
            lines << tr("Owner / group: %1 / %2").arg(info.owner, info.group);
        }
        if (info.hasModifiedTime) {
            lines << tr("Modified: %1")
                             .arg(QLocale().toString(QDateTime::fromSecsSinceEpoch(info.modifiedTimeSecs),
                                                     QLocale::ShortFormat));
        }
        showMessage(tr("Properties"), lines.join('\n'), false);
    });
}

void SftpFileTree::confirmDelete(const QList<QPersistentModelIndex> &indexes) {
    if (indexes.isEmpty()) {
        return;
    }
    QList<QByteArray> paths;
    paths.reserve(indexes.size());
    for (const auto &index : indexes) {
        paths.append(index.data(PathRole).toByteArray());
    }
    auto *box = new QMessageBox(QMessageBox::Question, tr("Delete"), {}, QMessageBox::Yes | QMessageBox::No, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setTextFormat(Qt::PlainText);
    if (paths.size() == 1) {
        box->setText(tr("Permanently delete %1 and its contents?").arg(QString::fromUtf8(paths.first())));
    } else {
        constexpr int maxVisibleDeletePaths = 10;
        QStringList displayPaths;
        displayPaths.reserve(paths.size());
        for (const auto &path : paths) {
            displayPaths.append(QString::fromUtf8(path));
        }
        displayPaths.sort();
        QStringList lines{tr("Permanently delete %1 selected items and their contents?").arg(paths.size()), {}};
        if (displayPaths.size() <= maxVisibleDeletePaths) {
            lines.append(displayPaths);
        } else {
            lines.append(displayPaths.mid(0, maxVisibleDeletePaths));
            lines.append(tr("… and %1 more").arg(displayPaths.size() - maxVisibleDeletePaths));
            box->setDetailedText(displayPaths.join('\n'));
        }
        box->setText(lines.join('\n'));
    }
    box->setDefaultButton(QMessageBox::No);
    connect(box, &QMessageBox::finished, this, [this, indexes, paths](int result) {
        if (result != QMessageBox::Yes || !canManageFiles() || jobGuard_ != nullptr) {
            return;
        }
        QList<QByteArray> targetPaths;
        QList<QByteArray> parents;
        for (int i = 0; i < indexes.size(); ++i) {
            if (!indexes.at(i).isValid()) {
                continue;
            }
            targetPaths.append(paths.at(i));
            const auto parent = indexes.at(i).parent().data(PathRole).toByteArray();
            if (!parent.isEmpty() && !parents.contains(parent)) {
                parents.append(parent);
            }
        }
        if (targetPaths.isEmpty()) {
            return;
        }
        const QString statusText = tr("Deleting…");
        auto *guard = beginJob(statusText);
        access_->deletePaths(
                targetPaths,
                guard,
                [this, statusText](const QString &stage, qint64 transferred, qint64 total) {
                    updateJobStatus(statusText, stage, transferred, total);
                },
                [this, parents](const QString &error) {
                    finishJob(tr("Delete"), error, [this, parents](bool) {
                        for (const auto &parent : parents) {
                            refresh(parent);
                        }
                    });
                });
    });
    box->open();
}

void SftpFileTree::openInTerminal(const QByteArray &directory) {
    if (!sessionTerminal_) return;
    for (unsigned char ch : directory) {
        if (ch < 32 || ch == 127)
            return showMessage(tr("Open in terminal"), tr("This path contains terminal control characters."), true);
    }
    if (!sessionTerminal_->sendBinaryData(sessionTerminal_->changeDirectoryCommand(directory)))
        return showMessage(tr("Open in terminal"), tr("The terminal is busy or disconnected."), true);
    sessionTerminal_->setFocus(Qt::OtherFocusReason);
}

QTreeWidgetItem *SftpFileTree::selectedItem() const {
    auto *item = tree_->currentItem();
    if (item && item->isSelected() && !item->isHidden()) return item;
    for (auto *candidate : tree_->selectedItems()) {
        if (!candidate->isHidden()) return candidate;
    }
    return tree_->topLevelItem(0);
}

QList<QPersistentModelIndex> SftpFileTree::selectedEntries() const {
    QList<QTreeWidgetItem *> items;
    for (auto *item : tree_->selectedItems()) {
        if (item->isHidden()) continue;
        const auto index = tree_->indexFromItem(item);
        if (!index.parent().isValid() || !index.data(PathRole).isValid()) continue;
        items.append(item);
    }
    const QSet<QTreeWidgetItem *> selectedSet(items.cbegin(), items.cend());
    QList<QPersistentModelIndex> result;
    for (auto *item : items) {
        bool nested = false;
        for (auto *ancestor = item->parent(); ancestor; ancestor = ancestor->parent()) {
            if (selectedSet.contains(ancestor)) {
                nested = true;
                break;
            }
        }
        if (!nested) result.append(QPersistentModelIndex(tree_->indexFromItem(item)));
    }
    return result;
}

void SftpFileTree::copySelected() {
    if (!canManageFiles() || jobGuard_) return;
    const auto entries = selectedEntries();
    if (entries.isEmpty()) return;
    QList<QByteArray> paths;
    paths.reserve(entries.size());
    for (const auto &index : entries) paths.append(index.data(PathRole).toByteArray());
    copy(paths);
}

void SftpFileTree::pasteSelected() {
    if (!canManageFiles() || jobGuard_) return;
    auto *item = selectedItem();
    const auto index = tree_->indexFromItem(item);
    if (!index.data(PathRole).isValid()) return;
    const auto dir = item && item->childIndicatorPolicy() == QTreeWidgetItem::ShowIndicator ? index : index.parent();
    if (!dir.data(PathRole).isValid()) return;
    paste(dir.data(PathRole).toByteArray());
}

void SftpFileTree::deleteSelected() {
    if (!canManageFiles() || jobGuard_) return;
    const auto entries = selectedEntries();
    if (entries.isEmpty()) return;
    confirmDelete(entries);
}

void SftpFileTree::showMenu(const QPoint &position) {
    auto *item = tree_->itemAt(position);
    if (!item) {
        item = tree_->topLevelItem(0);
        tree_->setCurrentItem(nullptr);
        tree_->clearSelection();
    } else if (!item->isSelected()) {
        auto *target = tree_->indexFromItem(item) == tree_->rootIndex() ? nullptr : item;
        if (target != nullptr) {
            tree_->setCurrentItem(target, 0, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        } else {
            tree_->setCurrentItem(nullptr);
            tree_->clearSelection();
        }
    }
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    const bool fullManagement = canManageFiles();
    const bool hasBackend = access_ != nullptr;
    const bool valid = hasBackend && index.data(PathRole).isValid();
    const auto entries = fullManagement ? selectedEntries() : QList<QPersistentModelIndex>();
    const bool entry = valid && index.parent().isValid();
    const bool single = entries.size() <= 1;
    const auto dir = item != nullptr && item->childIndicatorPolicy() == QTreeWidgetItem::ShowIndicator
                             ? index
                             : QPersistentModelIndex(index.parent());
    const auto path = index.data(PathRole).toByteArray();
    const auto directory = dir.data(PathRole).toByteArray();
    auto *menu = new QMenu(tree_);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto action = [&](const QString &text, bool enabled, auto callback, const QKeySequence &shortcut = {}) {
        auto *act = menu->addAction(text, this, [this, index, callback] {
            if (index.isValid() && access_ != nullptr && jobGuard_ == nullptr) {
                callback();
            }
        });
        if (!shortcut.isEmpty()) {
            act->setShortcut(shortcut);
            act->setShortcutContext(Qt::WidgetShortcut);
        }
        act->setEnabled(enabled && jobGuard_ == nullptr);
    };
    if (fullManagement) {
        action(tr("Copy"), !entries.isEmpty(), [this, entries] {
            QList<QByteArray> paths;
            for (const auto &itemIndex : entries) {
                if (itemIndex.isValid()) paths.append(itemIndex.data(PathRole).toByteArray());
            }
            copy(paths);
        }, QKeySequence::Copy);
        action(tr("Paste"), valid && !clipboardFiles(QApplication::clipboard()->mimeData()).isEmpty(),
               [this, directory] { paste(directory); }, QKeySequence::Paste);
        menu->addSeparator();
        action(tr("Create directory"), valid, [this, dir] { editName(dir, tr("Create directory"), false, true); });
        action(tr("Create file"), valid, [this, dir] { editName(dir, tr("Create file"), false, false); });
        action(tr("Rename"), entry && single, [this, index] { editName(index, tr("Rename"), true, false); });
        action(tr("Delete"), !entries.isEmpty(), [this, entries] {
            QList<QPersistentModelIndex> validEntries;
            for (const auto &itemIndex : entries) {
                if (itemIndex.isValid()) validEntries.append(itemIndex);
            }
            confirmDelete(validEntries);
        }, QKeySequence::Delete);
        menu->addSeparator();
        if (sessionTerminal_ != nullptr) {
            action(tr("Open in terminal"), valid && !directory.isEmpty(), [this, directory] { openInTerminal(directory); });
        }
        action(tr("Properties"), valid && single, [this, path] { properties(path); });
        menu->addSeparator();
    } else if (sessionTerminal_ != nullptr) {
        action(tr("Open in terminal"), valid && !directory.isEmpty(), [this, directory] { openInTerminal(directory); });
        menu->addSeparator();
    }
    if (valid && access_ != nullptr && access_->supportsVersionControl() && access_->isAvailable()) {
        const bool isDirectory = item != nullptr && item->childIndicatorPolicy() == QTreeWidgetItem::ShowIndicator;
        const auto selected = selectedEntries();
        QList<QByteArray> paths;
        bool firstGitIsDirectory = isDirectory;
        if (!selected.isEmpty()) {
            for (const auto &itemIndex : selected) {
                if (itemIndex.isValid()) {
                    if (paths.isEmpty()) {
                        auto *firstItem = tree_->itemFromIndex(itemIndex);
                        firstGitIsDirectory = firstItem != nullptr &&
                                              firstItem->childIndicatorPolicy() == QTreeWidgetItem::ShowIndicator;
                    }
                    paths.append(itemIndex.data(PathRole).toByteArray());
                }
            }
        } else if (!path.isEmpty()) {
            paths.append(path);
        }
        const bool hasPaths = !paths.isEmpty();
        const bool singleTarget = paths.size() == 1;
        const bool singleFile = singleTarget && !isDirectory && entry;
        auto *gitMenu = menu->addMenu(tr("Git"));
        auto vcsAction = [&](QMenu *submenu, const QString &text, bool enabled, auto callback) {
            auto *act = submenu->addAction(text, this, [this, callback] {
                if (access_ != nullptr && access_->supportsVersionControl() && access_->isAvailable() &&
                    jobGuard_ == nullptr) {
                    callback();
                }
            });
            act->setEnabled(enabled && jobGuard_ == nullptr);
        };
        vcsAction(gitMenu, tr("Commit…"), hasPaths, [this, paths, firstGitIsDirectory, directory]() {
            GitActions::openCommitDialog(this, access_, paths, firstGitIsDirectory, [this, directory]() {
                refresh(directory);
            });
        });
        vcsAction(gitMenu, tr("Add"), hasPaths, [this, paths, firstGitIsDirectory]() {
            GitActions::addPaths(this, access_, paths, firstGitIsDirectory);
        });
        vcsAction(gitMenu, tr("Rollback…"), hasPaths, [this, paths, firstGitIsDirectory, directory]() {
            GitActions::rollbackPaths(this, access_, paths, firstGitIsDirectory, [this, directory]() {
                refresh(directory);
            });
        });
        gitMenu->addSeparator();
        vcsAction(gitMenu, tr("Show Diff"), singleTarget, [this, path, isDirectory]() {
            GitActions::showPathDiff(this, access_, path, isDirectory);
        });
        vcsAction(gitMenu, tr("Show History"), singleTarget, [this, path, isDirectory]() {
            GitActions::showTreeHistory(this, access_, path, isDirectory);
        });
        vcsAction(gitMenu, tr("Annotate with Git Blame"), singleFile, [this, path]() {
            SftpTextEditor::openFile(access_, path, Vcs::Git);
        });

        auto *svnMenu = menu->addMenu(QStringLiteral("SVN"));
        auto refreshDirectory = [this, directory] { refresh(directory); };
        vcsAction(svnMenu, tr("Commit…"), hasPaths, [this, paths, refreshDirectory] {
            SvnActions::showChanges(this, access_, paths, SvnActions::ChangeAction::Commit, refreshDirectory);
        });
        vcsAction(svnMenu, tr("Add"), hasPaths, [this, paths] {
            SvnActions::addPaths(this, access_, paths);
        });
        vcsAction(svnMenu, tr("Rollback…"), hasPaths, [this, paths, refreshDirectory] {
            SvnActions::showChanges(this, access_, paths, SvnActions::ChangeAction::Revert, refreshDirectory);
        });
        svnMenu->addSeparator();
        vcsAction(svnMenu, tr("Show Diff"), singleTarget, [this, path] {
            SvnActions::showChanges(this, access_, {path}, SvnActions::ChangeAction::Diff);
        });
        vcsAction(svnMenu, tr("Show History"), singleTarget, [this, path] {
            SvnActions::showTreeHistory(this, access_, path);
        });
        vcsAction(svnMenu, tr("Annotate with SVN Blame"), singleFile, [this, path] {
            SftpTextEditor::openFile(access_, path, Vcs::Svn);
        });
        menu->addSeparator();

        gitMenu->menuAction()->setVisible(false);
        svnMenu->menuAction()->setVisible(false);
        auto showVcsMenu = [menu](QMenu *submenu) {
            submenu->menuAction()->setVisible(true);
            // Qt positions the popup before the asynchronous checks enlarge it.
            const int overflow = menu->geometry().bottom() - menu->screen()->availableGeometry().bottom();
            if (overflow > 0) menu->move(menu->x(), menu->y() - overflow);
        };
        GitClient::resolveRepoRoot(access_, directory, menu, [gitMenu, showVcsMenu](const QByteArray &root, const QString &) {
            if (!root.isEmpty()) showVcsMenu(gitMenu);
        });
        SvnActions::checkWorkingCopy(menu, access_, directory, [svnMenu, showVcsMenu](bool inWorkingCopy) {
            if (inWorkingCopy) showVcsMenu(svnMenu);
        });
    }
    action(tr("Refresh"), hasBackend && dir.data(PathRole).isValid(), [this, directory] { refresh(directory); });
    menu->addAction(showHiddenAction_);
    menu->popup(tree_->viewport()->mapToGlobal(position));
}
