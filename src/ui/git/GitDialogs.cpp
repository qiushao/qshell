#include "GitDialogs.h"
#include "GitDiffView.h"
#include "HistoryFileDelegate.h"
#include "ui/DialogLayout.h"
#include <QCoreApplication>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QSplitter>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <utility>

namespace {

void showInfoBox(QWidget *parent, const QString &title, const QString &message, bool error) {
    auto *box = new QMessageBox(error ? QMessageBox::Warning : QMessageBox::Information, title, {},
                                QMessageBox::Ok, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setTextFormat(Qt::PlainText);
    box->setText(message);
    box->open();
}

QString formatCommitSummaryHeader(const GitCommitInfo &commit) {
    QString text = QStringLiteral("%1 · %2 · %3\n%4")
                           .arg(commit.shortHash, commit.author, commit.date, commit.subject);
    if (!commit.body.isEmpty()) {
        text += QStringLiteral("\n\n") + commit.body;
    }
    return text;
}

QStringList collectRelativePaths(const QByteArray &repoRoot, const QList<QByteArray> &paths) {
    QStringList relPaths;
    for (const QByteArray &path : paths) {
        const QString rel = GitClient::relativePathInRepo(repoRoot, path);
        if (rel.isEmpty()) {
            // The repo root itself covers everything.
            return {};
        }
        if (!relPaths.contains(rel)) {
            relPaths.append(rel);
        }
    }
    return relPaths;
}

QString formatFileListLabel(const QString &badge, const QString &path, const QString &originalPath) {
    const QString prefix = badge.isEmpty() ? QString() : QStringLiteral("[%1] ").arg(badge);
    if (!originalPath.isEmpty()) {
        return QStringLiteral("%1%2 -> %3").arg(prefix, originalPath, path);
    }
    return prefix + path;
}

QString gitActionsTr(const char *source) {
    return QCoreApplication::translate("GitActions", source);
}

} // namespace

// ==================== GitDiffDialog ====================

GitDiffDialog::GitDiffDialog(QWidget *parent)
    : QDialog(parent, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                      Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint) {
    setAttribute(Qt::WA_DeleteOnClose);
    resize(1080, 680);
}

void GitDiffDialog::setupSingleLayout() {
    auto *body = DialogLayout::body(this, QMargins(12, 12, 12, 12));
    diffView_ = new GitDiffView(this);
    body->addWidget(diffView_, 1);
    auto *footer = DialogLayout::footer(this);
    footer->addStretch();
    auto *closeButton = new QPushButton(tr("Close"), this);
    closeButton->setAutoDefault(false);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(closeButton);
}

void GitDiffDialog::setupMultiLayout(bool withCommitHeader) {
    auto *body = DialogLayout::body(this, QMargins(12, 12, 12, 12));
    if (withCommitHeader) {
        commitHeader_ = new QLabel(this);
        commitHeader_->setWordWrap(true);
        commitHeader_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        body->addWidget(commitHeader_);
    }
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    fileList_ = new QListWidget(this);
    fileList_->setMinimumWidth(220);
    diffView_ = new GitDiffView(this);
    splitter->addWidget(fileList_);
    splitter->addWidget(diffView_);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({260, 800});
    body->addWidget(splitter, 1);

    auto *footer = DialogLayout::footer(this);
    footer->addStretch();
    auto *closeButton = new QPushButton(tr("Close"), this);
    closeButton->setAutoDefault(false);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(closeButton);
}

void GitDiffDialog::openDocument(const QString &title, const GitDiffDocument &document, QWidget *parent) {
    auto *dialog = new GitDiffDialog(parent);
    dialog->setWindowTitle(title);
    dialog->setupSingleLayout();
    dialog->diffView_->setDocument(document);
    dialog->show();
}

GitDiffDialog *GitDiffDialog::openAsync(const QString &title, QWidget *parent) {
    auto *dialog = new GitDiffDialog(parent);
    dialog->setWindowTitle(title);
    dialog->setupSingleLayout();
    dialog->diffView_->setLoading();
    dialog->show();
    return dialog;
}

void GitDiffDialog::setDocument(const GitDiffDocument &document) {
    if (diffView_ != nullptr) {
        diffView_->setDocument(document);
    }
}

void GitDiffDialog::setMessage(const QString &message) {
    if (diffView_ != nullptr) {
        diffView_->setMessage(message);
    }
}

void GitDiffDialog::openCommitFile(RemoteFileAccess *access,
                                   const QByteArray &repoRoot,
                                   const QString &commitHash,
                                   const QString &relativePath,
                                   QWidget *parent) {
    auto *dialog = openAsync(tr("Git Diff - %1 (%2)").arg(relativePath, commitHash.left(7)), parent);
    GitClient::fetchCommitFileDiff(
            access, repoRoot, commitHash, relativePath, dialog,
            [dialog](const GitDiffDocument &doc, const QString &error) {
                if (!error.isEmpty()) {
                    dialog->setMessage(error);
                    return;
                }
                dialog->setDocument(doc);
            });
}

void GitDiffDialog::openWorkingTreeFile(RemoteFileAccess *access,
                                        const QByteArray &repoRoot,
                                        const QString &relativePath,
                                        bool isUntracked,
                                        QWidget *parent) {
    auto *dialog = new GitDiffDialog(parent);
    dialog->access_ = access;
    dialog->repoRoot_ = repoRoot;
    dialog->setWindowTitle(tr("Git Diff - %1").arg(relativePath));
    dialog->setupSingleLayout();
    dialog->diffView_->setLoading();
    dialog->show();

    GitClient::fetchFileDiffAgainstHead(
            access, repoRoot, relativePath, isUntracked, dialog,
            [dialog](const GitDiffDocument &doc, const QString &error) {
                if (!error.isEmpty()) {
                    dialog->diffView_->setMessage(error);
                    return;
                }
                dialog->diffView_->setDocument(doc);
            });
}

void GitDiffDialog::openWorkingTreeFiles(RemoteFileAccess *access,
                                         const QByteArray &repoRoot,
                                         const QList<GitStatusEntry> &entries,
                                         const QString &title,
                                         QWidget *parent) {
    auto *dialog = new GitDiffDialog(parent);
    dialog->access_ = access;
    dialog->repoRoot_ = repoRoot;
    dialog->statusEntries_ = entries;
    dialog->setWindowTitle(title);
    dialog->setupMultiLayout(false);
    for (const GitStatusEntry &entry : entries) {
        auto *item = new QListWidgetItem(
                formatFileListLabel(entry.statusBadge(), entry.path, entry.originalPath), dialog->fileList_);
        item->setToolTip(entry.path);
    }
    connect(dialog->fileList_, &QListWidget::currentRowChanged, dialog, &GitDiffDialog::loadWorkingTreeFile);
    dialog->show();
    if (!entries.isEmpty()) {
        dialog->fileList_->setCurrentRow(0);
    }
}

GitDiffDialog *GitDiffDialog::openRevision(const QString &title, QWidget *parent) {
    auto *dialog = new GitDiffDialog(parent);
    dialog->setWindowTitle(title);
    dialog->setupMultiLayout(true);
    dialog->diffView_->setLoading();
    dialog->show();
    return dialog;
}

void GitDiffDialog::setRevision(const QString &header, const QList<GitCommitFile> &files,
                                const QString &preferredFile,
                                const std::function<void(const GitCommitFile &, const DiffCallback &)> &loadFile) {
    commitHeader_->setText(header);
    int selectedRow = 0;
    for (int i = 0; i < files.size(); ++i) {
        const auto &file = files.at(i);
        auto *item = new QListWidgetItem(formatFileListLabel(file.status, file.path, file.originalPath), fileList_);
        item->setToolTip(file.path);
        if (file.path == preferredFile) selectedRow = i;
    }
    if (files.isEmpty()) {
        diffView_->setMessage(tr("No file changes in this commit."));
        return;
    }
    connect(fileList_, &QListWidget::currentRowChanged, this, [this, files, loadFile](int row) {
        if (row < 0 || row >= files.size()) return;
        diffView_->setLoading();
        loadFile(files.at(row), [this, token = ++requestToken_](const GitDiffDocument &doc, const QString &error) {
            if (token != requestToken_) return;
            if (error.isEmpty()) setDocument(doc);
            else setMessage(error);
        });
    });
    fileList_->setCurrentRow(selectedRow);
}

void GitDiffDialog::openCommit(RemoteFileAccess *access,
                               const QByteArray &repoRoot,
                               const QString &commitHash,
                               const QString &preferredFile,
                               QWidget *parent) {
    auto *dialog = openRevision(tr("Git Commit - %1").arg(commitHash.left(7)), parent);
    dialog->commitHeader_->setText(tr("Loading commit %1…").arg(commitHash.left(7)));
    GitClient::fetchCommitDetails(
            access, repoRoot, commitHash, dialog,
            [dialog, preferredFile, access = QPointer(access), repoRoot, commitHash](
                    const GitCommitInfo &commit, const QList<GitCommitFile> &files, const QString &error) {
                if (!error.isEmpty()) {
                    dialog->commitHeader_->setText(error);
                    dialog->setMessage(error);
                    return;
                }
                dialog->setWindowTitle(tr("Git Commit - %1").arg(commit.shortHash));
                dialog->setRevision(formatCommitSummaryHeader(commit), files, preferredFile,
                                    [dialog, access, repoRoot, commitHash](const GitCommitFile &file,
                                                                          const DiffCallback &done) {
                                        GitClient::fetchCommitFileDiff(access, repoRoot, commitHash,
                                                                       file.path, dialog, done);
                                    });
            });
}

void GitDiffDialog::loadWorkingTreeFile(int row) {
    if (access_.isNull() || row < 0 || row >= statusEntries_.size()) {
        return;
    }
    const GitStatusEntry &entry = statusEntries_.at(row);
    const quint64 token = ++requestToken_;
    diffView_->setLoading();
    GitClient::fetchFileDiffAgainstHead(
            access_, repoRoot_, entry.path, entry.isUntracked(), this,
            [this, token](const GitDiffDocument &doc, const QString &error) {
                if (token != requestToken_) {
                    return;
                }
                if (!error.isEmpty()) {
                    diffView_->setMessage(error);
                    return;
                }
                diffView_->setDocument(doc);
            });
}

// ==================== GitHistoryDialog ====================

void GitHistoryDialog::openPathHistory(RemoteFileAccess *access,
                                       const QByteArray &repoRoot,
                                       const QString &relativePath,
                                       QWidget *parent) {
    auto *dialog = new GitHistoryDialog(access, repoRoot, relativePath, false, parent);
    dialog->show();
    dialog->loadCommits();
}

void GitHistoryDialog::openSelectionHistory(RemoteFileAccess *access,
                                            const QByteArray &repoRoot,
                                            const QString &relativePath,
                                            int startLine,
                                            int endLine,
                                            QWidget *parent) {
    auto *dialog = new GitHistoryDialog(access, repoRoot, relativePath, true, parent);
    dialog->selectionStart_ = startLine;
    dialog->selectionEnd_ = endLine;
    dialog->setWindowTitle(tr("Git History for Selection - %1 (%2-%3)")
                                   .arg(relativePath)
                                   .arg(startLine)
                                   .arg(endLine));
    dialog->show();
    dialog->loadCommits();
}

GitHistoryDialog::GitHistoryDialog(RemoteFileAccess *access,
                                   QByteArray repoRoot,
                                   QString relativePath,
                                   bool selectionMode,
                                   QWidget *parent)
    : QDialog(parent, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                      Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint),
      access_(access),
      repoRoot_(std::move(repoRoot)),
      relativePath_(std::move(relativePath)),
      selectionMode_(selectionMode) {
    setAttribute(Qt::WA_DeleteOnClose);
    resize(1120, 720);
    const QString targetName = relativePath_.isEmpty() ? QString::fromUtf8(repoRoot_) : relativePath_;
    setWindowTitle(tr("Git History - %1").arg(targetName));

    auto *body = DialogLayout::body(this, QMargins(12, 12, 12, 12));

    auto *topBar = new QHBoxLayout;
    topBar->setContentsMargins(0, 0, 0, 0);
    topBar->setSpacing(8);
    filterEdit_ = new QLineEdit(this);
    filterEdit_->setPlaceholderText(tr("Filter commits by hash, author, message, or path…"));
    filterEdit_->setClearButtonEnabled(true);
    topBar->addWidget(filterEdit_, 1);
    auto *refreshButton = new QPushButton(tr("Refresh"), this);
    refreshButton->setAutoDefault(false);
    topBar->addWidget(refreshButton);
    body->addLayout(topBar);

    auto *vSplitter = new QSplitter(Qt::Vertical, this);
    commitTree_ = new QTreeWidget(this);
    commitTree_->setRootIsDecorated(false);
    commitTree_->setAlternatingRowColors(true);
    commitTree_->setUniformRowHeights(true);
    commitTree_->setColumnCount(4);
    commitTree_->setHeaderLabels({tr("Commit"), tr("Message"), tr("Author"), tr("Date")});
    commitTree_->header()->setStretchLastSection(false);
    commitTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    commitTree_->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    commitTree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    commitTree_->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    vSplitter->addWidget(commitTree_);

    auto *detailContainer = new QWidget(this);
    auto *detailLayout = new QVBoxLayout(detailContainer);
    detailLayout->setContentsMargins(0, 6, 0, 0);
    detailLayout->setSpacing(6);
    commitDetails_ = new QLabel(detailContainer);
    commitDetails_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    commitDetails_->setWordWrap(true);
    commitDetails_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    detailLayout->addWidget(commitDetails_);

    if (!selectionMode_) {
        filesHeader_ = new QLabel(detailContainer);
        filesHeader_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        filesHeader_->setWordWrap(true);
        detailLayout->addWidget(filesHeader_);

        fileList_ = new QListWidget(detailContainer);
        fileList_->setItemDelegate(new HistoryFileDelegate(fileList_, filterEdit_, currentCommitFiles_));
        detailLayout->addWidget(fileList_, 1);
        connect(fileList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
            if (item != nullptr) {
                openCommitFileDiff(fileList_->row(item));
            }
        });
    } else {
        diffView_ = new GitDiffView(detailContainer);
        detailLayout->addWidget(diffView_, 1);
    }
    vSplitter->addWidget(detailContainer);
    vSplitter->setStretchFactor(0, 2);
    vSplitter->setStretchFactor(1, 3);
    vSplitter->setSizes({300, 360});
    body->addWidget(vSplitter, 1);

    auto *footer = DialogLayout::footer(this);
    footer->addStretch();
    auto *closeButton = new QPushButton(tr("Close"), this);
    closeButton->setAutoDefault(false);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(closeButton);

    filterTimer_ = new QTimer(this);
    filterTimer_->setSingleShot(true);
    connect(filterTimer_, &QTimer::timeout, this, &GitHistoryDialog::searchPaths);
    connect(filterEdit_, &QLineEdit::textChanged, this, [this]() {
        filterRow_ = 0;
        applyFilter();
        if (!selectionMode_) {
            filterTimer_->start(250);
        }
    });
    auto *scroll = commitTree_->verticalScrollBar();
    connect(scroll, &QScrollBar::valueChanged, this, [this, scroll]() {
        if (!selectionMode_ && filterEdit_->text().trimmed().isEmpty() &&
            scroll->maximum() - scroll->value() <= scroll->pageStep()) {
            loadNextPage();
        }
    }, Qt::QueuedConnection);
    connect(commitTree_, &QTreeWidget::currentItemChanged, this, [this]() { onCommitSelected(); });
    connect(refreshButton, &QPushButton::clicked, this, &GitHistoryDialog::loadCommits);
}

void GitHistoryDialog::showStatusMessage(const QString &message, bool loading) {
    if (diffView_ != nullptr) {
        if (loading) {
            diffView_->setLoading(message);
        } else {
            diffView_->setMessage(message);
        }
        return;
    }
    commitDetails_->setText(message);
    if (filesHeader_ != nullptr) {
        filesHeader_->clear();
    }
    if (fileList_ != nullptr) {
        fileList_->clear();
    }
}

void GitHistoryDialog::loadCommits() {
    if (access_.isNull()) {
        return;
    }
    const quint64 token = ++historyRequestToken_;
    revision_.clear();
    loadingPage_ = false;
    filterRow_ = 0;
    filterTimer_->stop();
    entries_.clear();
    currentCommitHash_.clear();
    currentCommitFiles_.clear();
    commitTree_->clear();
    commitDetails_->clear();
    if (filesHeader_ != nullptr) {
        filesHeader_->clear();
    }
    if (fileList_ != nullptr) {
        fileList_->clear();
    }
    showStatusMessage(selectionMode_ ? tr("Loading selection history…") : tr("Loading history…"), true);
    // Keep --skip offsets stable even if HEAD moves while loading.
    GitClient::fetchHistoryHead(access_, repoRoot_, this, [this, token](const QString &revision, const QString &error) {
        if (token != historyRequestToken_) {
            return;
        }
        if (!error.isEmpty()) {
            showStatusMessage(error);
        } else if (revision.isEmpty()) {
            showStatusMessage(tr("No commit history found."));
        } else {
            revision_ = revision;
            loadNextPage();
        }
    });
}

void GitHistoryDialog::loadNextPage() {
    if (loadingPage_ || revision_.isEmpty() || access_.isNull()) {
        return;
    }
    loadingPage_ = true;
    const int firstRow = commitTree_->topLevelItemCount();
    GitClient::fetchHistoryPage(
            access_, repoRoot_, revision_, relativePath_, selectionStart_, selectionEnd_, firstRow, this,
            [this, firstRow, token = historyRequestToken_](const QList<GitHistoryEntry> &page,
                                                         bool more, const QString &error) {
                if (token != historyRequestToken_) {
                    return;
                }
                loadingPage_ = false;
                if (!more) {
                    revision_.clear();
                }
                if (!error.isEmpty()) {
                    showStatusMessage(error);
                    return;
                }
                if (page.isEmpty()) {
                    if (firstRow == 0 || !commitTree_->currentItem()) {
                        showStatusMessage(selectionMode_ ? tr("No history found for the selected lines.")
                                                         : tr("No commit history found."));
                    }
                    return;
                }
                entries_.append(page);
                for (int i = firstRow; i < entries_.size(); ++i) {
                    const auto &commit = entries_.at(i).commit;
                    auto *item = new QTreeWidgetItem(
                            commitTree_, {commit.shortHash, commit.subject, commit.author, commit.date});
                    item->setData(0, Qt::UserRole, i);
                }
                applyFilter(firstRow);
                if (selectionMode_) {
                    loadNextPage();
                } else {
                    searchPaths();
                }
            });
}

void GitHistoryDialog::searchPaths() {
    const QString query = filterEdit_->text().trimmed();
    if (query.isEmpty() || entries_.isEmpty() || loadingPage_ || filterTimer_->isActive() || access_.isNull()) {
        return;
    }

    // Only inspect commits that didn't already match the visible columns.
    QStringList hashes;
    QList<int> rows;
    const int rowCount = commitTree_->topLevelItemCount();
    for (int i = filterRow_; i < rowCount && hashes.size() < 100; ++i) {
        if (commitTree_->topLevelItem(i)->isHidden()) {
            hashes << entries_.at(i).commit.hash;
            rows << i;
        }
    }
    if (hashes.isEmpty()) {
        filterRow_ = rowCount;
        if (!revision_.isEmpty()) {
            loadNextPage();
        } else if (!commitTree_->currentItem()) {
            showStatusMessage(tr("No commit history found."));
        }
        return;
    }

    loadingPage_ = true;
    GitClient::fetchHistoryFiles(access_, repoRoot_, hashes, this,
            [this, query, rows, start = filterRow_, token = historyRequestToken_](
                    const QList<GitHistoryEntry> &page, const QString &error) {
        if (token != historyRequestToken_) {
            return;
        }
        loadingPage_ = false;
        if (start == filterRow_ && query == filterEdit_->text().trimmed()) {
            if (!error.isEmpty()) {
                showStatusMessage(error);
                return;
            }
            for (qsizetype i = 0; i < page.size(); ++i) {
                if (HistoryFileDelegate::matches(page.at(i).files, query)) {
                    auto *item = commitTree_->topLevelItem(rows.at(i));
                    item->setHidden(false);
                    if (!commitTree_->currentItem()) {
                        commitTree_->setCurrentItem(item);
                    }
                }
            }
            filterRow_ = rows.at(page.size() - 1) + 1;
        }
        searchPaths();
    });
}

void GitHistoryDialog::applyFilter(int firstRow) {
    const QString query = filterEdit_->text().trimmed();
    QTreeWidgetItem *firstMatch = nullptr;
    for (int i = firstRow; i < commitTree_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = commitTree_->topLevelItem(i);
        const bool match = query.isEmpty() ||
                           item->text(0).contains(query, Qt::CaseInsensitive) ||
                           item->text(1).contains(query, Qt::CaseInsensitive) ||
                           item->text(2).contains(query, Qt::CaseInsensitive) ||
                           item->text(3).contains(query, Qt::CaseInsensitive) ||
                           HistoryFileDelegate::matches(entries_.at(i).files, query);
        item->setHidden(!match);
        if (match && firstMatch == nullptr) {
            firstMatch = item;
        }
    }
    if (firstMatch && (!commitTree_->currentItem() || commitTree_->currentItem()->isHidden())) {
        commitTree_->setCurrentItem(firstMatch);
    } else if (firstRow == 0 && firstMatch == nullptr && commitTree_->topLevelItemCount() > 0) {
        commitTree_->setCurrentItem(nullptr);
        currentCommitHash_.clear();
        currentCommitFiles_.clear();
        commitDetails_->clear();
        showStatusMessage(selectionMode_ ? tr("No commit history found.") : tr("Loading history…"));
    }
}

void GitHistoryDialog::updateCommitHeader(const GitCommitInfo &commit) {
    commitDetails_->setText(formatCommitSummaryHeader(commit));
}

void GitHistoryDialog::onCommitSelected() {
    QTreeWidgetItem *item = commitTree_->currentItem();
    if (item == nullptr) {
        return;
    }
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= entries_.size()) {
        return;
    }
    const auto &entry = entries_.at(idx);
    const auto &commit = entry.commit;
    updateCommitHeader(commit);
    if (selectionMode_) {
        const QString leftTitle = QStringLiteral("%1~1: %2").arg(commit.shortHash, relativePath_);
        const QString rightTitle = QStringLiteral("%1: %2").arg(commit.shortHash, relativePath_);
        diffView_->setDocument(
                GitClient::parseUnifiedDiff(entry.unifiedDiff.toUtf8(), leftTitle, rightTitle, relativePath_));
        return;
    }
    if (access_.isNull()) {
        return;
    }

    currentCommitHash_ = commit.hash;
    fileList_->clear();
    currentCommitFiles_.clear();
    filesHeader_->setText(tr("Loading changed files…"));
    GitClient::fetchHistoryFiles(access_, repoRoot_, {commit.hash}, this,
            [this, hash = commit.hash, token = historyRequestToken_](const QList<GitHistoryEntry> &page,
                                                                    const QString &error) {
        if (token != historyRequestToken_ || hash != currentCommitHash_) {
            return;
        }
        if (!error.isEmpty()) {
            filesHeader_->setText(error);
            return;
        }
        updateCommitHeader(page.first().commit);
        currentCommitFiles_ = page.first().files;
        for (const GitCommitFile &file : std::as_const(currentCommitFiles_)) {
            auto *fileItem = new QListWidgetItem(
                    formatFileListLabel(file.status, file.path, file.originalPath), fileList_);
            fileItem->setToolTip(file.path);
        }
        if (currentCommitFiles_.isEmpty()) {
            filesHeader_->setText(tr("No file changes in this commit."));
        } else {
            filesHeader_->setText(
                    tr("Changed files (%1) — double-click to view diff").arg(currentCommitFiles_.size()));
        }
    });
}

void GitHistoryDialog::openCommitFileDiff(int row) {
    if (access_.isNull() || currentCommitHash_.isEmpty() || row < 0 || row >= currentCommitFiles_.size()) {
        return;
    }
    const GitCommitFile &file = currentCommitFiles_.at(row);
    GitDiffDialog::openCommitFile(access_, repoRoot_, currentCommitHash_, file.path, this);
}

// ==================== GitCommitDialog ====================

GitCommitDialog::GitCommitDialog(RemoteFileAccess *access,
                                 QByteArray repoRoot,
                                 QStringList preselectPrefixes,
                                 QWidget *parent)
    : QDialog(parent, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                      Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint),
      access_(access),
      repoRoot_(std::move(repoRoot)),
      preselectPrefixes_(std::move(preselectPrefixes)) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Git Commit - %1").arg(QString::fromUtf8(repoRoot_)));
    resize(1080, 680);

    auto *body = DialogLayout::body(this, QMargins(12, 12, 12, 12));
    auto *splitter = new QSplitter(Qt::Horizontal, this);

    auto *leftPanel = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);

    auto *selectBar = new QHBoxLayout;
    selectBar->setContentsMargins(0, 0, 0, 0);
    selectBar->setSpacing(6);
    auto *selectAllButton = new QPushButton(tr("Select All"), leftPanel);
    selectAllButton->setAutoDefault(false);
    auto *selectNoneButton = new QPushButton(tr("Select None"), leftPanel);
    selectNoneButton->setAutoDefault(false);
    refreshButton_ = new QPushButton(tr("Refresh"), leftPanel);
    refreshButton_->setAutoDefault(false);
    selectBar->addWidget(selectAllButton);
    selectBar->addWidget(selectNoneButton);
    selectBar->addStretch();
    selectBar->addWidget(refreshButton_);
    leftLayout->addLayout(selectBar);

    fileList_ = new QListWidget(leftPanel);
    fileList_->setMinimumWidth(260);
    leftLayout->addWidget(fileList_, 1);

    diffView_ = new GitDiffView(this);
    splitter->addWidget(leftPanel);
    splitter->addWidget(diffView_);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({320, 740});
    body->addWidget(splitter, 1);

    auto *messageLabel = new QLabel(tr("Commit message:"), this);
    body->addWidget(messageLabel);
    messageEdit_ = new QPlainTextEdit(this);
    messageEdit_->setPlaceholderText(tr("Enter commit message…"));
    messageEdit_->setFixedHeight(96);
    body->addWidget(messageEdit_);

    auto *footer = DialogLayout::footer(this);
    statusLabel_ = new QLabel(tr("Loading changes…"), this);
    statusLabel_->setWordWrap(true);
    footer->addWidget(statusLabel_, 1);
    auto *cancelButton = new QPushButton(tr("Cancel"), this);
    cancelButton->setAutoDefault(false);
    commitButton_ = new QPushButton(tr("Commit"), this);
    commitButton_->setProperty("primary", true);
    commitButton_->setAutoDefault(false);
    commitButton_->setEnabled(false);
    footer->addWidget(cancelButton);
    footer->addWidget(commitButton_);

    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(commitButton_, &QPushButton::clicked, this, &GitCommitDialog::performCommit);
    connect(refreshButton_, &QPushButton::clicked, this, &GitCommitDialog::reloadStatus);
    connect(selectAllButton, &QPushButton::clicked, this, [this]() {
        for (int i = 0; i < fileList_->count(); ++i) {
            fileList_->item(i)->setCheckState(Qt::Checked);
        }
        updateCommitState();
    });
    connect(selectNoneButton, &QPushButton::clicked, this, [this]() {
        for (int i = 0; i < fileList_->count(); ++i) {
            fileList_->item(i)->setCheckState(Qt::Unchecked);
        }
        updateCommitState();
    });
    connect(fileList_, &QListWidget::currentRowChanged, this, [this]() { loadSelectedDiff(); });
    connect(fileList_, &QListWidget::itemChanged, this, [this]() { updateCommitState(); });
    connect(messageEdit_, &QPlainTextEdit::textChanged, this, &GitCommitDialog::updateCommitState);
    new QShortcut(Qt::CTRL | Qt::Key_Return, this, [this]() {
        if (commitButton_->isEnabled()) {
            performCommit();
        }
    });
    new QShortcut(Qt::CTRL | Qt::Key_Enter, this, [this]() {
        if (commitButton_->isEnabled()) {
            performCommit();
        }
    });

    reloadStatus();
}

bool GitCommitDialog::matchesPreselect(const QString &path) const {
    if (preselectPrefixes_.isEmpty()) {
        return true;
    }
    for (const QString &prefix : preselectPrefixes_) {
        if (prefix.isEmpty() || path == prefix || path.startsWith(prefix + QLatin1Char('/'))) {
            return true;
        }
    }
    return false;
}

void GitCommitDialog::reloadStatus() {
    if (access_.isNull() || busy_) {
        return;
    }
    busy_ = true;
    refreshButton_->setEnabled(false);
    statusLabel_->setText(tr("Loading changes…"));
    fileList_->clear();
    entries_.clear();
    diffView_->setLoading();
    updateCommitState();

    GitClient::fetchStatus(
            access_, repoRoot_, {}, this,
            [this](const QList<GitStatusEntry> &entries, const QString &error) {
                busy_ = false;
                refreshButton_->setEnabled(true);
                if (!error.isEmpty()) {
                    statusLabel_->setText(error);
                    diffView_->setMessage(error);
                    updateCommitState();
                    return;
                }
                entries_ = entries;
                fileList_->blockSignals(true);
                int firstCheckedRow = -1;
                for (int i = 0; i < entries_.size(); ++i) {
                    const GitStatusEntry &entry = entries_.at(i);
                    auto *item = new QListWidgetItem(
                            formatFileListLabel(entry.statusBadge(), entry.path, entry.originalPath), fileList_);
                    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                    const bool checked = matchesPreselect(entry.path);
                    item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
                    item->setToolTip(entry.path);
                    if (checked && firstCheckedRow < 0) {
                        firstCheckedRow = i;
                    }
                }
                fileList_->blockSignals(false);
                if (entries_.isEmpty()) {
                    statusLabel_->setText(tr("Nothing to commit, working tree clean."));
                    diffView_->setMessage(tr("No local changes."));
                } else {
                    fileList_->setCurrentRow(firstCheckedRow >= 0 ? firstCheckedRow : 0);
                }
                updateCommitState();
            });
}

void GitCommitDialog::loadSelectedDiff() {
    const int row = fileList_->currentRow();
    if (access_.isNull() || row < 0 || row >= entries_.size()) {
        return;
    }
    const GitStatusEntry &entry = entries_.at(row);
    const quint64 token = ++diffToken_;
    diffView_->setLoading();
    GitClient::fetchFileDiffAgainstHead(
            access_, repoRoot_, entry.path, entry.isUntracked(), this,
            [this, token](const GitDiffDocument &doc, const QString &error) {
                if (token != diffToken_) {
                    return;
                }
                if (!error.isEmpty()) {
                    diffView_->setMessage(error);
                    return;
                }
                diffView_->setDocument(doc);
            });
}

void GitCommitDialog::updateCommitState() {
    int checkedCount = 0;
    for (int i = 0; i < fileList_->count(); ++i) {
        if (fileList_->item(i)->checkState() == Qt::Checked) {
            ++checkedCount;
        }
    }
    const bool hasMessage = !messageEdit_->toPlainText().trimmed().isEmpty();
    commitButton_->setEnabled(!busy_ && !access_.isNull() && checkedCount > 0 && hasMessage);
    if (!busy_ && !entries_.isEmpty()) {
        statusLabel_->setText(tr("%1 of %2 file(s) selected for commit")
                                      .arg(checkedCount)
                                      .arg(entries_.size()));
    }
}

void GitCommitDialog::performCommit() {
    if (access_.isNull() || busy_) {
        return;
    }
    QStringList selectedPaths;
    for (int i = 0; i < fileList_->count() && i < entries_.size(); ++i) {
        if (fileList_->item(i)->checkState() == Qt::Checked) {
            selectedPaths.append(entries_.at(i).path);
            if (!entries_.at(i).originalPath.isEmpty()) {
                selectedPaths.append(entries_.at(i).originalPath);
            }
        }
    }
    selectedPaths.removeDuplicates();
    const QString message = messageEdit_->toPlainText().trimmed();
    if (selectedPaths.isEmpty() || message.isEmpty()) {
        return;
    }

    busy_ = true;
    refreshButton_->setEnabled(false);
    commitButton_->setEnabled(false);
    statusLabel_->setText(tr("Committing…"));

    GitClient::commitPaths(
            access_, repoRoot_, selectedPaths, message, this,
            [this](const QString &output, const QString &error) {
                busy_ = false;
                refreshButton_->setEnabled(true);
                if (!error.isEmpty()) {
                    statusLabel_->setText(error);
                    showInfoBox(this, tr("Git Commit"), error, true);
                    updateCommitState();
                    return;
                }
                emit committed();
                if (!output.isEmpty()) {
                    showInfoBox(parentWidget(), tr("Git Commit"), output, false);
                }
                accept();
            });
}

// ==================== GitActions ====================

namespace GitActions {

void showPathDiff(QWidget *parent,
                  RemoteFileAccess *access,
                  const QByteArray &path,
                  bool isDirectory) {
    if (access == nullptr || !access->supportsVersionControl()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(path, isDirectory);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, path, isDirectory](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git Diff"), error, true);
                    return;
                }
                const QString relPath = GitClient::relativePathInRepo(repoRoot, path);
                const QStringList filterPaths = relPath.isEmpty() ? QStringList{} : QStringList{relPath};
                GitClient::fetchStatus(
                        access, repoRoot, filterPaths, parent,
                        [parent, access, repoRoot, relPath, isDirectory](const QList<GitStatusEntry> &entries,
                                                                         const QString &statusError) {
                            if (!statusError.isEmpty()) {
                                showInfoBox(parent, gitActionsTr("Git Diff"), statusError, true);
                                return;
                            }
                            if (entries.isEmpty()) {
                                showInfoBox(parent, gitActionsTr("Git Diff"),
                                            gitActionsTr("No local changes found."), false);
                                return;
                            }
                            if (!isDirectory && entries.size() == 1) {
                                GitDiffDialog::openWorkingTreeFile(access, repoRoot, entries.first().path,
                                                                   entries.first().isUntracked(), parent);
                                return;
                            }
                            const QString title = gitActionsTr("Git Diff - %1")
                                                          .arg(relPath.isEmpty() ? QString::fromUtf8(repoRoot) : relPath);
                            GitDiffDialog::openWorkingTreeFiles(access, repoRoot, entries, title, parent);
                        });
            });
}

void showEditorDiff(QWidget *parent,
                    RemoteFileAccess *access,
                    const QByteArray &path,
                    const QString &currentEditorText,
                    bool hasUnsavedChanges) {
    if (!hasUnsavedChanges) {
        showPathDiff(parent, access, path, false);
        return;
    }
    if (access == nullptr || !access->supportsVersionControl()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(path, false);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, path, currentEditorText](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git Diff"), error, true);
                    return;
                }
                const QString relPath = GitClient::relativePathInRepo(repoRoot, path);
                if (relPath.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git Diff"), gitActionsTr("File is outside the Git repository."),
                                true);
                    return;
                }
                GitClient::fetchHeadFileContent(
                        access, repoRoot, relPath, parent,
                        [parent, relPath, currentEditorText](bool existsInHead,
                                                             const QString &headContent,
                                                             const QString &contentError) {
                            if (!contentError.isEmpty()) {
                                showInfoBox(parent, gitActionsTr("Git Diff"), contentError, true);
                                return;
                            }
                            const QString leftTitle = existsInHead ? QStringLiteral("HEAD: %1").arg(relPath)
                                                                   : gitActionsTr("(New file)");
                            const QString rightTitle = gitActionsTr("Editor (Unsaved): %1").arg(relPath);
                            const GitDiffDocument doc =
                                    GitClient::buildTextDiff(existsInHead ? headContent : QString(),
                                                             currentEditorText, leftTitle, rightTitle, relPath);
                            if (doc.addedLines == 0 && doc.deletedLines == 0) {
                                showInfoBox(parent, gitActionsTr("Git Diff"), gitActionsTr("No differences."), false);
                                return;
                            }
                            GitDiffDialog::openDocument(gitActionsTr("Git Diff - %1").arg(relPath), doc, parent);
                        });
            });
}

void showTreeHistory(QWidget *parent,
                     RemoteFileAccess *access,
                     const QByteArray &path,
                     bool isDirectory) {
    if (access == nullptr || !access->supportsVersionControl()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(path, isDirectory);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, path](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git History"), error, true);
                    return;
                }
                const QString relPath = GitClient::relativePathInRepo(repoRoot, path);
                GitHistoryDialog::openPathHistory(access, repoRoot, relPath, parent);
            });
}

void showSelectionHistory(QWidget *parent,
                          RemoteFileAccess *access,
                          const QByteArray &path,
                          int startLine,
                          int endLine) {
    if (access == nullptr || !access->supportsVersionControl()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(path, false);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, path, startLine, endLine](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git History"), error, true);
                    return;
                }
                const QString relPath = GitClient::relativePathInRepo(repoRoot, path);
                if (relPath.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git History"),
                                gitActionsTr("File is outside the Git repository."), true);
                    return;
                }
                GitHistoryDialog::openSelectionHistory(access, repoRoot, relPath, startLine, endLine, parent);
            });
}

void showCommitDetails(QWidget *parent,
                       RemoteFileAccess *access,
                       const QByteArray &filePath,
                       const QString &commitHash) {
    if (access == nullptr || !access->supportsVersionControl() || commitHash.isEmpty()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(filePath, false);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, filePath, commitHash](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git Commit"), error, true);
                    return;
                }
                const QString relPath = GitClient::relativePathInRepo(repoRoot, filePath);
                GitDiffDialog::openCommit(access, repoRoot, commitHash, relPath, parent);
            });
}

void openCommitDialog(QWidget *parent,
                      RemoteFileAccess *access,
                      const QList<QByteArray> &paths,
                      bool firstIsDirectory,
                      const std::function<void()> &onCommitted) {
    if (access == nullptr || !access->supportsVersionControl() || paths.isEmpty()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(paths.first(), firstIsDirectory);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, paths, onCommitted](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git Commit"), error, true);
                    return;
                }
                const QStringList prefixes = collectRelativePaths(repoRoot, paths);
                auto *dialog = new GitCommitDialog(access, repoRoot, prefixes, parent);
                if (onCommitted) {
                    QObject::connect(dialog, &GitCommitDialog::committed, parent, onCommitted);
                }
                dialog->show();
            });
}

} // namespace GitActions
