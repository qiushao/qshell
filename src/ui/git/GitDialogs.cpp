#include "GitDialogs.h"
#include "GitDiffView.h"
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
#include <QShortcut>
#include <QSplitter>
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

void GitDiffDialog::openCommit(RemoteFileAccess *access,
                               const QByteArray &repoRoot,
                               const QString &commitHash,
                               const QString &preferredFile,
                               QWidget *parent) {
    auto *dialog = new GitDiffDialog(parent);
    dialog->access_ = access;
    dialog->repoRoot_ = repoRoot;
    dialog->commitHash_ = commitHash;
    dialog->setWindowTitle(tr("Git Commit - %1").arg(commitHash.left(7)));
    dialog->setupMultiLayout(true);
    dialog->commitHeader_->setText(tr("Loading commit %1…").arg(commitHash.left(7)));
    dialog->diffView_->setLoading();
    connect(dialog->fileList_, &QListWidget::currentRowChanged, dialog, &GitDiffDialog::loadCommitFile);
    dialog->show();

    GitClient::fetchCommitDetails(
            access, repoRoot, commitHash, dialog,
            [dialog, preferredFile](const GitCommitInfo &commit,
                                    const QList<GitCommitFile> &files,
                                    const QString &error) {
                if (!error.isEmpty()) {
                    dialog->commitHeader_->setText(error);
                    dialog->diffView_->setMessage(error);
                    return;
                }
                dialog->setWindowTitle(tr("Git Commit - %1").arg(commit.shortHash));
                dialog->commitHeader_->setText(formatCommitSummaryHeader(commit));
                dialog->commitFiles_ = files;
                dialog->fileList_->clear();
                int selectedRow = 0;
                for (int i = 0; i < files.size(); ++i) {
                    const GitCommitFile &file = files.at(i);
                    auto *item = new QListWidgetItem(
                            formatFileListLabel(file.status, file.path, file.originalPath), dialog->fileList_);
                    item->setToolTip(file.path);
                    if (!preferredFile.isEmpty() && file.path == preferredFile) {
                        selectedRow = i;
                    }
                }
                if (files.isEmpty()) {
                    dialog->diffView_->setMessage(tr("No file changes in this commit."));
                } else {
                    dialog->fileList_->setCurrentRow(selectedRow);
                }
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

void GitDiffDialog::loadCommitFile(int row) {
    if (access_.isNull() || row < 0 || row >= commitFiles_.size()) {
        return;
    }
    const GitCommitFile &file = commitFiles_.at(row);
    const quint64 token = ++requestToken_;
    diffView_->setLoading();
    GitClient::fetchCommitFileDiff(
            access_, repoRoot_, commitHash_, file.path, this,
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
                                       bool isDirectory,
                                       QWidget *parent) {
    auto *dialog = new GitHistoryDialog(access, repoRoot, relativePath, isDirectory, false, parent);
    dialog->show();
    dialog->loadPathCommits();
}

void GitHistoryDialog::openSelectionHistory(RemoteFileAccess *access,
                                            const QByteArray &repoRoot,
                                            const QString &relativePath,
                                            int startLine,
                                            int endLine,
                                            QWidget *parent) {
    auto *dialog = new GitHistoryDialog(access, repoRoot, relativePath, false, true, parent);
    dialog->selectionStart_ = startLine;
    dialog->selectionEnd_ = endLine;
    dialog->setWindowTitle(tr("Git History for Selection - %1 (%2-%3)")
                                   .arg(relativePath)
                                   .arg(startLine)
                                   .arg(endLine));
    dialog->show();
    dialog->loadSelectionCommits(startLine, endLine);
}

GitHistoryDialog::GitHistoryDialog(RemoteFileAccess *access,
                                   QByteArray repoRoot,
                                   QString relativePath,
                                   bool isDirectory,
                                   bool selectionMode,
                                   QWidget *parent)
    : QDialog(parent, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                      Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint),
      access_(access),
      repoRoot_(std::move(repoRoot)),
      relativePath_(std::move(relativePath)),
      isDirectory_(isDirectory),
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
    filterEdit_->setPlaceholderText(tr("Filter commits by hash, author, or message…"));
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
    commitDetails_->setWordWrap(true);
    commitDetails_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    detailLayout->addWidget(commitDetails_);

    diffView_ = new GitDiffView(detailContainer);
    if (isDirectory_ && !selectionMode_) {
        auto *hSplitter = new QSplitter(Qt::Horizontal, detailContainer);
        fileList_ = new QListWidget(hSplitter);
        fileList_->setMinimumWidth(220);
        hSplitter->addWidget(fileList_);
        hSplitter->addWidget(diffView_);
        hSplitter->setStretchFactor(0, 0);
        hSplitter->setStretchFactor(1, 1);
        hSplitter->setSizes({260, 820});
        detailLayout->addWidget(hSplitter, 1);
        connect(fileList_, &QListWidget::currentRowChanged, this, &GitHistoryDialog::onCommitFileSelected);
    } else {
        detailLayout->addWidget(diffView_, 1);
    }
    vSplitter->addWidget(detailContainer);
    vSplitter->setStretchFactor(0, 2);
    vSplitter->setStretchFactor(1, 3);
    vSplitter->setSizes({260, 400});
    body->addWidget(vSplitter, 1);

    auto *footer = DialogLayout::footer(this);
    footer->addStretch();
    auto *closeButton = new QPushButton(tr("Close"), this);
    closeButton->setAutoDefault(false);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(closeButton);

    connect(filterEdit_, &QLineEdit::textChanged, this, &GitHistoryDialog::applyFilter);
    connect(commitTree_, &QTreeWidget::currentItemChanged, this, [this]() { onCommitSelected(); });
    connect(refreshButton, &QPushButton::clicked, this, [this]() {
        if (selectionMode_) {
            loadSelectionCommits(selectionStart_, selectionEnd_);
        } else {
            loadPathCommits();
        }
    });
}

void GitHistoryDialog::loadPathCommits() {
    if (access_.isNull()) {
        return;
    }
    commitTree_->clear();
    commitDetails_->clear();
    if (fileList_ != nullptr) {
        fileList_->clear();
    }
    diffView_->setLoading(tr("Loading history…"));
    GitClient::fetchHistory(
            access_, repoRoot_, relativePath_, 200, this,
            [this](const QList<GitCommitInfo> &commits, const QString &error) {
                if (!error.isEmpty()) {
                    diffView_->setMessage(error);
                    return;
                }
                commits_ = commits;
                commitTree_->clear();
                for (int i = 0; i < commits_.size(); ++i) {
                    const GitCommitInfo &commit = commits_.at(i);
                    auto *item = new QTreeWidgetItem(
                            commitTree_, {commit.shortHash, commit.subject, commit.author, commit.date});
                    item->setData(0, Qt::UserRole, i);
                }
                applyFilter();
                if (commits_.isEmpty()) {
                    diffView_->setMessage(tr("No commit history found."));
                } else if (commitTree_->topLevelItemCount() > 0) {
                    commitTree_->setCurrentItem(commitTree_->topLevelItem(0));
                }
            });
}

void GitHistoryDialog::loadSelectionCommits(int startLine, int endLine) {
    if (access_.isNull()) {
        return;
    }
    commitTree_->clear();
    commitDetails_->clear();
    diffView_->setLoading(tr("Loading selection history…"));
    GitClient::fetchSelectionHistory(
            access_, repoRoot_, relativePath_, startLine, endLine, 100, this,
            [this](const QList<GitSelectionHistoryEntry> &entries, const QString &error) {
                if (!error.isEmpty()) {
                    diffView_->setMessage(error);
                    return;
                }
                selectionEntries_ = entries;
                commitTree_->clear();
                for (int i = 0; i < selectionEntries_.size(); ++i) {
                    const GitCommitInfo &commit = selectionEntries_.at(i).commit;
                    auto *item = new QTreeWidgetItem(
                            commitTree_, {commit.shortHash, commit.subject, commit.author, commit.date});
                    item->setData(0, Qt::UserRole, i);
                }
                applyFilter();
                if (selectionEntries_.isEmpty()) {
                    diffView_->setMessage(tr("No history found for the selected lines."));
                } else if (commitTree_->topLevelItemCount() > 0) {
                    commitTree_->setCurrentItem(commitTree_->topLevelItem(0));
                }
            });
}

void GitHistoryDialog::applyFilter() {
    const QString query = filterEdit_->text().trimmed();
    for (int i = 0; i < commitTree_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = commitTree_->topLevelItem(i);
        const bool match = query.isEmpty() ||
                           item->text(0).contains(query, Qt::CaseInsensitive) ||
                           item->text(1).contains(query, Qt::CaseInsensitive) ||
                           item->text(2).contains(query, Qt::CaseInsensitive) ||
                           item->text(3).contains(query, Qt::CaseInsensitive);
        item->setHidden(!match);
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
    if (selectionMode_) {
        if (idx < 0 || idx >= selectionEntries_.size()) {
            return;
        }
        const GitSelectionHistoryEntry &entry = selectionEntries_.at(idx);
        updateCommitHeader(entry.commit);
        const QString leftTitle = QStringLiteral("%1~1: %2").arg(entry.commit.shortHash, relativePath_);
        const QString rightTitle = QStringLiteral("%1: %2").arg(entry.commit.shortHash, relativePath_);
        diffView_->setDocument(GitClient::parseUnifiedDiff(entry.unifiedDiff.toUtf8(), leftTitle, rightTitle));
        return;
    }
    if (access_.isNull() || idx < 0 || idx >= commits_.size()) {
        return;
    }
    const GitCommitInfo &commit = commits_.at(idx);
    updateCommitHeader(commit);
    if (!isDirectory_) {
        const quint64 token = ++diffRequestToken_;
        diffView_->setLoading();
        GitClient::fetchCommitFileDiff(
                access_, repoRoot_, commit.hash, relativePath_, this,
                [this, token](const GitDiffDocument &doc, const QString &error) {
                    if (token != diffRequestToken_) {
                        return;
                    }
                    if (!error.isEmpty()) {
                        diffView_->setMessage(error);
                        return;
                    }
                    diffView_->setDocument(doc);
                });
        return;
    }

    const quint64 token = ++commitRequestToken_;
    currentCommitFiles_.clear();
    if (fileList_ != nullptr) {
        fileList_->clear();
    }
    diffView_->setLoading();
    GitClient::fetchCommitDetails(
            access_, repoRoot_, commit.hash, this,
            [this, token](const GitCommitInfo &loadedCommit,
                          const QList<GitCommitFile> &files,
                          const QString &error) {
                if (token != commitRequestToken_) {
                    return;
                }
                if (!error.isEmpty()) {
                    diffView_->setMessage(error);
                    return;
                }
                updateCommitHeader(loadedCommit);
                const QString dirPrefix = relativePath_.isEmpty() ? QString() : relativePath_ + QLatin1Char('/');
                QList<GitCommitFile> filtered;
                for (const GitCommitFile &file : files) {
                    if (dirPrefix.isEmpty() || file.path == relativePath_ || file.path.startsWith(dirPrefix)) {
                        filtered.append(file);
                    }
                }
                currentCommitFiles_ = filtered.isEmpty() ? files : filtered;
                fileList_->clear();
                for (const GitCommitFile &file : currentCommitFiles_) {
                    auto *fileItem = new QListWidgetItem(
                            formatFileListLabel(file.status, file.path, file.originalPath), fileList_);
                    fileItem->setToolTip(file.path);
                }
                if (currentCommitFiles_.isEmpty()) {
                    diffView_->setMessage(tr("No file changes in this commit."));
                } else {
                    fileList_->setCurrentRow(0);
                }
            });
}

void GitHistoryDialog::onCommitFileSelected(int row) {
    QTreeWidgetItem *commitItem = commitTree_->currentItem();
    if (access_.isNull() || commitItem == nullptr || row < 0 || row >= currentCommitFiles_.size()) {
        return;
    }
    const int commitIdx = commitItem->data(0, Qt::UserRole).toInt();
    if (commitIdx < 0 || commitIdx >= commits_.size()) {
        return;
    }
    const GitCommitInfo &commit = commits_.at(commitIdx);
    const GitCommitFile &file = currentCommitFiles_.at(row);
    const quint64 token = ++diffRequestToken_;
    diffView_->setLoading();
    GitClient::fetchCommitFileDiff(
            access_, repoRoot_, commit.hash, file.path, this,
            [this, token](const GitDiffDocument &doc, const QString &error) {
                if (token != diffRequestToken_) {
                    return;
                }
                if (!error.isEmpty()) {
                    diffView_->setMessage(error);
                    return;
                }
                diffView_->setDocument(doc);
            });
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
    if (access == nullptr || !access->supportsGit()) {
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
    if (access == nullptr || !access->supportsGit()) {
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
                                                             currentEditorText, leftTitle, rightTitle);
                            if (doc.addedLines == 0 && doc.deletedLines == 0) {
                                showInfoBox(parent, gitActionsTr("Git Diff"), gitActionsTr("No differences."), false);
                                return;
                            }
                            GitDiffDialog::openDocument(gitActionsTr("Git Diff - %1").arg(relPath), doc, parent);
                        });
            });
}

void showPathHistory(QWidget *parent,
                     RemoteFileAccess *access,
                     const QByteArray &path,
                     bool isDirectory) {
    if (access == nullptr || !access->supportsGit()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(path, isDirectory);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, path, isDirectory](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git History"), error, true);
                    return;
                }
                const QString relPath = GitClient::relativePathInRepo(repoRoot, path);
                GitHistoryDialog::openPathHistory(access, repoRoot, relPath, isDirectory || relPath.isEmpty(), parent);
            });
}

void showSelectionHistory(QWidget *parent,
                          RemoteFileAccess *access,
                          const QByteArray &path,
                          int startLine,
                          int endLine) {
    if (access == nullptr || !access->supportsGit()) {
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
    if (access == nullptr || !access->supportsGit() || commitHash.isEmpty()) {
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

void addPaths(QWidget *parent,
              RemoteFileAccess *access,
              const QList<QByteArray> &paths,
              bool firstIsDirectory,
              const std::function<void(const QString &statusText)> &onSuccess) {
    if (access == nullptr || !access->supportsGit() || paths.isEmpty()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(paths.first(), firstIsDirectory);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, paths, onSuccess](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git Add"), error, true);
                    return;
                }
                const QStringList relPaths = collectRelativePaths(repoRoot, paths);
                GitClient::stagePaths(access, repoRoot, relPaths, parent,
                                      [parent, onSuccess](const QString &stageError) {
                                          if (!stageError.isEmpty()) {
                                              showInfoBox(parent, gitActionsTr("Git Add"), stageError, true);
                                              return;
                                          }
                                          const QString msg = gitActionsTr("Added to Git index.");
                                          if (onSuccess) {
                                              onSuccess(msg);
                                          } else {
                                              showInfoBox(parent, gitActionsTr("Git Add"), msg, false);
                                          }
                                      });
            });
}

void openCommitDialog(QWidget *parent,
                      RemoteFileAccess *access,
                      const QList<QByteArray> &paths,
                      bool firstIsDirectory,
                      const std::function<void()> &onCommitted) {
    if (access == nullptr || !access->supportsGit() || paths.isEmpty()) {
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

void rollbackPaths(QWidget *parent,
                   RemoteFileAccess *access,
                   const QList<QByteArray> &paths,
                   bool firstIsDirectory,
                   const std::function<void()> &onRolledBack) {
    if (access == nullptr || !access->supportsGit() || paths.isEmpty()) {
        return;
    }
    const QByteArray workDir = GitClient::workingDirectoryForPath(paths.first(), firstIsDirectory);
    GitClient::resolveRepoRoot(
            access, workDir, parent,
            [parent, access, paths, onRolledBack](const QByteArray &repoRoot, const QString &error) {
                if (!error.isEmpty()) {
                    showInfoBox(parent, gitActionsTr("Git Rollback"), error, true);
                    return;
                }
                const QStringList relPaths = collectRelativePaths(repoRoot, paths);
                GitClient::fetchStatus(
                        access, repoRoot, relPaths, parent,
                        [parent, access, repoRoot, onRolledBack](const QList<GitStatusEntry> &entries,
                                                                 const QString &statusError) {
                            if (!statusError.isEmpty()) {
                                showInfoBox(parent, gitActionsTr("Git Rollback"), statusError, true);
                                return;
                            }
                            QList<GitStatusEntry> revertible;
                            for (const GitStatusEntry &entry : entries) {
                                if (!entry.isUntracked()) {
                                    revertible.append(entry);
                                }
                            }
                            if (revertible.isEmpty()) {
                                showInfoBox(parent, gitActionsTr("Git Rollback"),
                                            gitActionsTr("No tracked local changes to rollback."), false);
                                return;
                            }

                            auto *box = new QMessageBox(QMessageBox::Question, gitActionsTr("Git Rollback"), {},
                                                        QMessageBox::Yes | QMessageBox::No, parent);
                            box->setAttribute(Qt::WA_DeleteOnClose);
                            box->setTextFormat(Qt::PlainText);
                            box->setDefaultButton(QMessageBox::No);
                            if (revertible.size() == 1) {
                                box->setText(gitActionsTr("Discard local Git changes to %1?")
                                                     .arg(revertible.first().path));
                            } else {
                                constexpr int maxPreview = 10;
                                QStringList lines{
                                        gitActionsTr("Discard local Git changes to %1 files?").arg(revertible.size()),
                                        {}};
                                QStringList allPaths;
                                allPaths.reserve(revertible.size());
                                for (const GitStatusEntry &entry : revertible) {
                                    allPaths.append(formatFileListLabel(entry.statusBadge(), entry.path,
                                                                        entry.originalPath));
                                }
                                if (allPaths.size() <= maxPreview) {
                                    lines.append(allPaths);
                                } else {
                                    lines.append(allPaths.mid(0, maxPreview));
                                    lines.append(gitActionsTr("… and %1 more").arg(allPaths.size() - maxPreview));
                                    box->setDetailedText(allPaths.join(QLatin1Char('\n')));
                                }
                                box->setText(lines.join(QLatin1Char('\n')));
                            }
                            QObject::connect(box, &QMessageBox::finished, parent,
                                             [parent, access, repoRoot, revertible, onRolledBack](int result) {
                                                 if (result != QMessageBox::Yes) {
                                                     return;
                                                 }
                                                 GitClient::rollbackEntries(
                                                         access, repoRoot, revertible, parent,
                                                         [parent, onRolledBack](const QString &rollbackError) {
                                                             if (!rollbackError.isEmpty()) {
                                                                 showInfoBox(parent, gitActionsTr("Git Rollback"),
                                                                             rollbackError, true);
                                                                 return;
                                                             }
                                                             if (onRolledBack) {
                                                                 onRolledBack();
                                                             }
                                                         });
                                             });
                            box->open();
                        });
            });
}

} // namespace GitActions
