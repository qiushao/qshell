#include "SvnActions.h"
#include "ui/DialogLayout.h"
#include "ui/git/GitDialogs.h"
#include "ui/git/GitDiffView.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSplitter>
#include <QStringConverter>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QXmlStreamReader>
#include <utility>

namespace SvnActions {
namespace {

QString svnTr(const char *source) {
    return QCoreApplication::translate("SvnActions", source);
}

// A trailing empty peg revision disambiguates filenames containing '@'.
QString target(const QString &path) {
    return path.contains('@') ? path + '@' : path;
}

QStringList targets(const QList<QByteArray> &paths) {
    QStringList result;
    for (const auto &path : paths) {
        result.append(target(QString::fromUtf8(path)));
    }
    return result;
}

void run(QObject *context, RemoteFileAccess *access, const QStringList &args,
         const std::function<void(const QByteArray &, const QString &)> &done) {
    if (!access || !access->isAvailable()) {
        done({}, RemoteFileAccess::tr("Session is disconnected."));
        return;
    }
    auto complete = [context, access = QPointer(access), args, done](const RemoteCommandResult &result) {
        QString error = result.transportError;
        // svn status can return success with a warning for paths outside a working copy.
        if (error.isEmpty() && (result.exitCode != 0 || result.standardError.contains("W155007"))) {
            error = QString::fromUtf8(result.standardError).trimmed();
            if (error.isEmpty()) {
                error = svnTr("SVN command failed (exit code %1).").arg(result.exitCode);
            }
        }
        if (error.isEmpty() && result.standardOutputTruncated) {
            // A full-file diff can exceed the SSH output limit. Retry with SVN's default context.
            if (args.first() == "diff" && args.value(2) == "-x" && args.value(3) == "-U999999") {
                return run(context, access, args.mid(0, 2) + args.mid(4), done);
            }
            error = svnTr("SVN output is too large. Select a smaller scope.");
        }
        done(result.standardOutput, error);
    };
    access->executeVcsCommand(Vcs::Svn, {}, args, context, complete);
}

void notify(QWidget *parent, const QString &message, bool error = true) {
    auto *box = new QMessageBox(error ? QMessageBox::Warning : QMessageBox::Information,
                                QStringLiteral("SVN"), {}, QMessageBox::Ok, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setTextFormat(Qt::PlainText);
    box->setText(message);
    box->open();
}

GitDiffDocument parseDiff(const QByteArray &data, const QString &revision) {
    GitDiffDocument doc;
    doc.leftTitle = revision.isEmpty() ? QStringLiteral("BASE") : QString("r%1").arg(revision.toLongLong() - 1);
    doc.rightTitle = revision.isEmpty() ? svnTr("Working copy") : "r" + revision;
    doc.notice = svnTr("No differences.");
    // Each file has its own hunk numbering. Keep property-only and binary changes visible too.
    const auto parts = QString::fromUtf8(data).split("\nIndex: ");
    for (const auto &part : parts) {
        if (part.isEmpty()) continue;
        const QString name = part.section('\n', 0, 0).trimmed();
        const QString path = name.startsWith("Index: ") ? name.mid(7) : name;
        if (parts.size() == 1) {
            doc.leftTitle += ": " + path;
            doc.rightTitle += ": " + path;
        } else {
            doc.rows.append({GitDiffRow::Kind::HunkHeader, 0, 0, name, name});
        }
        const qsizetype properties = part.indexOf("\n________");
        const auto diff = GitClient::parseUnifiedDiff(part.left(properties).toUtf8(), {}, {}, path);
        if (!diff.rows.isEmpty()) doc.filePaths.insert(static_cast<int>(doc.rows.size()), path);
        doc.rows.append(diff.rows);
        doc.addedLines += diff.addedLines;
        doc.deletedLines += diff.deletedLines;
        if (diff.rows.isEmpty() || properties >= 0) {
            for (const auto &line : part.mid(qMax<qsizetype>(0, properties)).split('\n', Qt::SkipEmptyParts)) {
                doc.rows.append({GitDiffRow::Kind::Context, 0, 0, line, line});
            }
        }
    }
    return doc;
}

class ChangeDialog : public QDialog {
public:
    ChangeDialog(QWidget *parent, RemoteFileAccess *access, ChangeAction action,
                 std::function<void()> onSuccess)
        : QDialog(parent), access_(access), action_(action), onSuccess_(std::move(onSuccess)) {
        setAttribute(Qt::WA_DeleteOnClose);
        resize(1080, 680);
        auto *body = DialogLayout::body(this);
        auto *splitter = new QSplitter(this);
        files_ = new QListWidget(splitter);
        files_->setTextElideMode(Qt::ElideMiddle);
        diff_ = new GitDiffView(splitter);
        splitter->setSizes({300, 760});
        body->addWidget(splitter, 1);
        connect(files_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
            if (!item) return;
            diff_->setLoading();
            const auto path = item->data(Qt::UserRole).toString();
            // Local svn diff takes literal paths, without peg revisions.
            run(this, access_, {"diff", "--internal-diff", "-x", "-U999999", "--depth", "empty", "--", path},
                [this, token = ++request_](const QByteArray &output, const QString &error) {
                    if (token != request_) return;
                    if (error.isEmpty()) diff_->setDocument(parseDiff(output, {}));
                    else diff_->setMessage(error);
                });
        });
        auto *footer = DialogLayout::footer(this);
        footer->addStretch();
        auto *close = new QPushButton(svnTr("Close"), this);
        connect(close, &QPushButton::clicked, this, &QDialog::reject);
        footer->addWidget(close);
        if (action == ChangeAction::Diff) {
            setWindowTitle(svnTr("SVN Diff"));
            return;
        }
        if (action == ChangeAction::Commit) {
            setWindowTitle(svnTr("SVN Commit"));
            message_ = new QPlainTextEdit(this);
            message_->setMaximumHeight(110);
            message_->setPlaceholderText(svnTr("Commit message"));
            body->addWidget(message_);
            connect(message_, &QPlainTextEdit::textChanged, this, &ChangeDialog::updateButton);
        } else {
            setWindowTitle(svnTr("SVN Rollback"));
            body->addWidget(new QLabel(svnTr("Rollback will discard local changes to the checked paths."), this));
        }
        apply_ = new QPushButton(message_ ? svnTr("Commit") : svnTr("Rollback"), this);
        apply_->setAutoDefault(false);
        footer->addWidget(apply_);
        connect(apply_, &QPushButton::clicked, this, &ChangeDialog::apply);
    }

    void populate(const QByteArray &data) {
        QXmlStreamReader xml(data);
        QString path;
        QSet<QString> seen;
        while (!xml.atEnd()) {
            xml.readNext();
            if (!xml.isStartElement()) continue;
            if (xml.name() == u"entry") path = xml.attributes().value("path").toString();
            if (xml.name() != u"wc-status" || seen.contains(path)) continue;
            const auto attrs = xml.attributes();
            auto state = attrs.value("item").toString();
            if (state == "unversioned" || state == "external" || state == "ignored") continue;
            if (state == "normal" || state == "none") {
                state = attrs.value("props").toString();
                if (state == "normal" || state == "none") continue;
            }
            seen.insert(path);
            auto *item = new QListWidgetItem(QString("[%1] %2").arg(state, path), files_);
            item->setData(Qt::UserRole, path);
            item->setToolTip(path);
            if (state == "added") item->setData(Qt::UserRole + 1, true);
            if (apply_) item->setCheckState(Qt::Checked);
        }
        if (xml.hasError() || files_->count() == 0) {
            notify(parentWidget(), xml.hasError() ? xml.errorString() : svnTr("No versioned changes. Use Add for new files."), xml.hasError());
            deleteLater();
            return;
        }
        if (apply_) {
            connect(files_, &QListWidget::itemChanged, this, &ChangeDialog::updateButton);
            updateButton();
        }
        if (action_ == ChangeAction::Diff && files_->count() == 1) {
            files_->hide();
            setWindowTitle(svnTr("SVN Diff") + " - " + files_->item(0)->toolTip());
        }
        files_->setCurrentRow(0);
        show();
    }

private:
    [[nodiscard]] QStringList checkedPaths() const {
        QStringList paths;
        for (int i = 0; i < files_->count(); ++i) {
            auto *item = files_->item(i);
            if (item->checkState() != Qt::Checked) continue;
            const auto path = target(item->data(Qt::UserRole).toString());
            // For added directories, SVN must unschedule children before their parent.
            if (action_ == ChangeAction::Revert && item->data(Qt::UserRole + 1).toBool()) paths.prepend(path);
            else paths.append(path);
        }
        return paths;
    }

    void updateButton() {
        apply_->setEnabled((!message_ || !message_->toPlainText().trimmed().isEmpty()) && !checkedPaths().isEmpty());
    }

    void reject() override {
        if (isEnabled()) QDialog::reject();
    }

    void apply() {
        const auto paths = checkedPaths();
        QStringList args;
        if (action_ == ChangeAction::Commit) {
            args = {"commit", "-m", message_->toPlainText().trimmed()};
        } else {
            if (QMessageBox::question(this, windowTitle(), svnTr("Discard changes to %1 checked paths?").arg(paths.size()),
                                      QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            args = {"revert"};
        }
        args << "--depth" << "empty" << "--" << paths;
        setEnabled(false);
        run(this, access_, args, [this](const QByteArray &output, const QString &error) {
            setEnabled(true);
            if (!error.isEmpty()) {
                notify(this, error);
                return;
            }
            if (onSuccess_) onSuccess_();
            if (action_ == ChangeAction::Commit && !output.trimmed().isEmpty()) {
                notify(parentWidget(), QString::fromUtf8(output).trimmed().section('\n', -1), false);
            }
            accept();
        });
    }

    QPointer<RemoteFileAccess> access_;
    ChangeAction action_;
    std::function<void()> onSuccess_;
    QListWidget *files_;
    GitDiffView *diff_;
    QPlainTextEdit *message_ = nullptr;
    QPushButton *apply_ = nullptr;
    quint64 request_ = 0;
};

struct Revision {
    QString number;
    QString author;
    QString date;
    QString message;
    QList<GitCommitFile> paths;
};

Revision readRevision(QXmlStreamReader &xml) {
    Revision rev;
    rev.number = xml.attributes().value("revision").toString();
    while (xml.readNextStartElement()) {
        if (xml.name() == u"author") {
            rev.author = xml.readElementText();
        } else if (xml.name() == u"date") {
            rev.date = QDateTime::fromString(xml.readElementText(), Qt::ISODate).toLocalTime().toString("yyyy-MM-dd HH:mm:ss");
        } else if (xml.name() == u"msg") {
            rev.message = xml.readElementText();
        } else if (xml.name() == u"paths") {
            while (xml.readNextStartElement()) {
                if (xml.name() == u"path") {
                    const auto attrs = xml.attributes();
                    GitCommitFile changed;
                    changed.status = attrs.value("action").toString();
                    changed.originalPath = attrs.value("copyfrom-path").toString();
                    if (!changed.originalPath.isEmpty() && attrs.hasAttribute("copyfrom-rev")) {
                        changed.originalPath += '@' + attrs.value("copyfrom-rev").toString();
                    }
                    changed.path = xml.readElementText();
                    if (!changed.path.isEmpty()) {
                        rev.paths.append(std::move(changed));
                    }
                } else {
                    xml.skipCurrentElement();
                }
            }
        } else {
            xml.skipCurrentElement();
        }
    }
    return rev;
}

QString formatChangedPath(const GitCommitFile &entry) {
    const QString prefix = entry.status.isEmpty() ? QString() : QStringLiteral("[%1] ").arg(entry.status);
    if (!entry.originalPath.isEmpty()) {
        return QStringLiteral("%1%2 -> %3").arg(prefix, entry.originalPath, entry.path);
    }
    return prefix + entry.path;
}

QString formatRevisionHeader(const Revision &rev) {
    QString text = QStringLiteral("r%1 · %2 · %3").arg(rev.number, rev.author, rev.date);
    const QString message = rev.message.trimmed();
    if (!message.isEmpty()) {
        text += QLatin1Char('\n') + message;
    }
    return text;
}

struct RepositoryInfo {
    QString root;
    QString path;
};

RepositoryInfo parseInfo(const QByteArray &xmlData) {
    RepositoryInfo info;
    QXmlStreamReader xml(xmlData);
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement()) continue;
        if (xml.name() == u"root") info.root = xml.readElementText().trimmed();
        if (xml.name() == u"relative-url") {
            info.path = QUrl::fromPercentEncoding(xml.readElementText().mid(1).toUtf8());
        }
    }
    return info;
}

void fetchRevision(QObject *context, RemoteFileAccess *access, const QString &path, const QString &number,
                   const std::function<void(const Revision &, const QString &)> &done) {
    run(context, access, {"log", "--xml", "-v", "-c", number, "--", target(path)},
        [done](const QByteArray &output, const QString &error) {
            if (!error.isEmpty()) return done({}, error);
            QXmlStreamReader xml(output);
            while (!xml.atEnd()) {
                xml.readNext();
                if (xml.isStartElement() && xml.name() == u"logentry") {
                    const auto revision = readRevision(xml);
                    return done(revision, xml.hasError() ? xml.errorString() : QString());
                }
            }
            done({}, xml.hasError() ? xml.errorString() : svnTr("No file changes in this revision."));
        });
}

QString buildSvnFileUrl(const QString &repoRootUrl, const QString &repoPath) {
    QString root = repoRootUrl;
    while (root.endsWith(QLatin1Char('/'))) {
        root.chop(1);
    }
    QString path = repoPath;
    if (!path.startsWith(QLatin1Char('/'))) {
        path.prepend(QLatin1Char('/'));
    }
    return root + QString::fromLatin1(QUrl::toPercentEncoding(path, "/"));
}

void fetchRevisionDiff(QObject *context, RemoteFileAccess *access, const QString &root, const QString &rev,
                       const GitCommitFile &file, const GitDiffDialog::DiffCallback &done) {
    if (root.isEmpty()) return done({}, svnTr("Unable to determine SVN repository root."));
    const QString url = buildSvnFileUrl(root, file.path);
    const auto previous = QString::number(qMax<qlonglong>(0, rev.toLongLong() - 1));
    const QString peg = file.status == "D" ? previous : rev;
    run(context, access,
        {"diff", "--internal-diff", "-x", "-U999999", "--depth", "empty", "-c", rev, "--", url + '@' + peg},
        [done, rev, previous, path = file.path](const QByteArray &output, const QString &error) {
            if (!error.isEmpty()) return done({}, error);
            GitDiffDocument doc = parseDiff(output, rev);
            doc.leftTitle = QStringLiteral("r%1: %2").arg(previous, path);
            doc.rightTitle = QStringLiteral("r%1: %2").arg(rev, path);
            done(doc, {});
        });
}

// Map a zero-based, half-open line range back through one revision's zero-context diff.
// Walk hunks bottom-up so earlier hunks still use the original right-side line numbers.
struct Selection {
    int begin;
    int end;

    QString traceBack(const QString &patch) {
        static const QRegularExpression hunk(R"(^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@)",
                                             QRegularExpression::MultilineOption);
        QList<QRegularExpressionMatch> hunks;
        auto matches = hunk.globalMatch(patch);
        while (matches.hasNext()) hunks.prepend(matches.next());
        QString touched;
        qsizetype hunkEnd = patch.size();
        for (const auto &match : hunks) {
            const int removed = match.capturedStart(2) < 0 ? 1 : match.captured(2).toInt();
            const int added = match.capturedStart(4) < 0 ? 1 : match.captured(4).toInt();
            const int start = match.captured(3).toInt() - (added ? 1 : 0);
            const auto hunkStart = match.capturedStart();
            const auto length = hunkEnd - hunkStart;
            hunkEnd = hunkStart;
            if (start >= end) continue;
            if (start + added <= begin) {
                begin += removed - added;
                end += removed - added;
            } else {
                const QString block = patch.mid(hunkStart, length);
                if (removed == 0 && (start < begin || start + added > end)) {
                    // An initial import can add the entire file. Show just the selected lines.
                    const int first = qMax(start, begin);
                    const int last = qMin(start + added, end);
                    const QString header = QStringLiteral("@@ -%1,0 +%2,%3 @@\n")
                                                   .arg(match.captured(1)).arg(first + 1).arg(last - first);
                    touched.prepend(header + block.section('\n', first - start + 1, last - start) + '\n');
                } else {
                    touched.prepend(block);
                }
                begin = qMin(begin, start);
                end = qMax(end, start + added) + removed - added;
                if (begin == end) break;
            }
        }
        return touched;
    }
};

class HistoryDialog : public QDialog {
public:
    HistoryDialog(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, int first = 0, int last = 0,
                  QString unsavedText = {}, QByteArray encoding = {})
        : QDialog(parent, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                          Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint),
          access_(access),
          path_(QString::fromUtf8(path)),
          initialSelection_{first - 1, last},
          unsavedText_(std::move(unsavedText)),
          encoding_(std::move(encoding)) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(first ? svnTr("SVN History - %1 (lines %2–%3)").arg(path_).arg(first).arg(last)
                             : svnTr("SVN History - %1").arg(path_));
        resize(1120, 720);

        auto *body = DialogLayout::body(this, QMargins(12, 12, 12, 12));

        auto *topBar = new QHBoxLayout;
        topBar->setContentsMargins(0, 0, 0, 0);
        topBar->setSpacing(8);
        filterEdit_ = new QLineEdit(this);
        filterEdit_->setPlaceholderText(svnTr("Filter revisions by revision, author, or message…"));
        filterEdit_->setClearButtonEnabled(true);
        topBar->addWidget(filterEdit_, 1);
        auto *refreshButton = new QPushButton(svnTr("Refresh"), this);
        refreshButton->setAutoDefault(false);
        topBar->addWidget(refreshButton);
        body->addLayout(topBar);

        auto *splitter = new QSplitter(Qt::Vertical, this);
        revTree_ = new QTreeWidget(this);
        revTree_->setRootIsDecorated(false);
        revTree_->setAlternatingRowColors(true);
        revTree_->setUniformRowHeights(true);
        revTree_->setColumnCount(4);
        revTree_->setHeaderLabels({svnTr("Revision"), svnTr("Message"), svnTr("Author"), svnTr("Date")});
        revTree_->header()->setStretchLastSection(false);
        revTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        revTree_->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        revTree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        revTree_->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        splitter->addWidget(revTree_);

        auto *detailContainer = new QWidget(this);
        auto *detailLayout = new QVBoxLayout(detailContainer);
        detailLayout->setContentsMargins(0, 6, 0, 0);
        detailLayout->setSpacing(6);
        commitDetails_ = new QLabel(detailContainer);
        commitDetails_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        commitDetails_->setWordWrap(true);
        commitDetails_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        detailLayout->addWidget(commitDetails_);

        if (first) {
            diff_ = new GitDiffView(detailContainer);
            detailLayout->addWidget(diff_, 1);
        } else {
            filesHeader_ = new QLabel(detailContainer);
            filesHeader_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            filesHeader_->setWordWrap(true);
            detailLayout->addWidget(filesHeader_);
            fileList_ = new QListWidget(detailContainer);
            detailLayout->addWidget(fileList_, 1);
            connect(fileList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
                if (item) openFileDiff(fileList_->row(item));
            });
        }
        splitter->addWidget(detailContainer);
        splitter->setStretchFactor(0, 2);
        splitter->setStretchFactor(1, 3);
        splitter->setSizes({300, 360});
        body->addWidget(splitter, 1);

        auto *footer = DialogLayout::footer(this);
        footer->addStretch();
        auto *close = new QPushButton(svnTr("Close"), this);
        close->setAutoDefault(false);
        footer->addWidget(close);

        connect(close, &QPushButton::clicked, this, &QDialog::reject);
        connect(refreshButton, &QPushButton::clicked, this, [this]() { reload(); });
        connect(filterEdit_, &QLineEdit::textChanged, this, [this]() { applyFilter(); });
        connect(revTree_, &QTreeWidget::currentItemChanged, this, [this]() { onRevisionSelected(); });
    }

    void reload() {
        ++logRequest_;
        revisions_.clear();
        revTree_->clear();
        clearDetails(svnTr("Loading history…"));
        if (diff_) {
            selection_ = initialSelection_;
            patches_.clear();
            next_ = "BASE";
            const QStringList args = unsavedText_.isNull()
                                             ? QStringList{"diff", "--internal-diff", "-x", "-U0", "--", path_}
                                             : QStringList{"cat", "-r", "BASE", "--", target(path_)};
            run(this, access_, args,
                [this, token = logRequest_](const QByteArray &output, const QString &error) {
                    if (token != logRequest_) return;
                    if (!error.isEmpty()) return fail(error);
                    if (unsavedText_.isNull()) {
                        selection_.traceBack(QString::fromUtf8(output));
                    } else {
                        // Map the editor selection to BASE without saving the buffer.
                        QStringDecoder decoder(encoding_, QStringConverter::Flag::Stateless);
                        const auto doc = GitClient::buildTextDiff(decoder(output), unsavedText_, {}, {}, path_);
                        selection_ = {0, 0};
                        for (const auto &row : doc.rows) {
                            if (row.rightLine > initialSelection_.end) break;
                            if (row.rightLine <= initialSelection_.begin || row.leftLine == 0) continue;
                            if (selection_.end == 0) selection_.begin = row.leftLine - 1;
                            selection_.end = row.leftLine;
                        }
                    }
                    if (selection_.begin >= selection_.end) return clearDetails(svnTr("No matching revisions."));
                    loadPage();
                });
            return;
        }
        next_ = "HEAD";
        loadPage();
    }

private:
    void clearDetails(const QString &message) {
        ++filesRequest_;
        currentRevision_.clear();
        currentFiles_.clear();
        commitDetails_->clear();
        if (diff_) {
            diff_->setMessage(message);
        } else {
            filesHeader_->setText(message);
            fileList_->clear();
        }
    }

    void fail(const QString &error) {
        if (revisions_.isEmpty()) clearDetails(error);
        else notify(this, error);
    }

    void loadPage() {
        const QStringList range{"-l", QString::number(pageSize), "-r", next_ + ":1"};
        if (!diff_) return loadLog(range);

        QStringList args{"log", "--diff", "--internal-diff", "-x", "-U0"};
        args << range << "--" << target(path_);
        run(this, access_, args, [this, token = logRequest_](const QByteArray &output, const QString &error) {
            if (token != logRequest_) return;
            if (!error.isEmpty()) return fail(error);
            static const QRegularExpression header(R"(^-{72}\nr(\d+) \| )", QRegularExpression::MultilineOption);
            static const QRegularExpression diffHeader(R"(\n=+\n--- )");
            const QString log = QString::fromUtf8(output).replace("\r\n", "\n");
            auto matches = header.globalMatch(log);
            QStringList numbers;
            int count = 0;
            while (matches.hasNext() && selection_.begin < selection_.end) {
                const auto match = matches.next();
                const auto offset = match.capturedEnd();
                const auto end = matches.hasNext() ? matches.peekNext().capturedStart() : log.size();
                // Some SVN clients reject --quiet with --diff. Skip the multiline commit message.
                const QString entry = log.mid(offset, end - offset);
                const auto start = entry.lastIndexOf(diffHeader);
                const QString touched = start < 0 ? QString()
                                                  : selection_.traceBack(entry.mid(start).section("\n\n", 0, 0));
                if (!touched.isEmpty()) {
                    numbers.append(match.captured(1));
                    patches_.insert(match.captured(1), touched.toUtf8());
                }
                next_ = QString::number(match.captured(1).toLongLong() - 1);
                ++count;
            }
            if (count < pageSize || selection_.begin >= selection_.end) next_.clear();
            if (numbers.isEmpty()) finishPage();
            else loadLog({"-c", numbers.join(',')});
        });
    }

    void loadLog(const QStringList &range) {
        QStringList args{"log", "--xml"};
        args << range << "--" << target(path_);
        run(this, access_, args, [this, token = logRequest_](const QByteArray &output, const QString &error) {
            if (token != logRequest_) return;
            if (!error.isEmpty()) return fail(error);
            const int firstRow = revTree_->topLevelItemCount();
            QXmlStreamReader xml(output);
            while (!xml.atEnd()) {
                xml.readNext();
                if (!xml.isStartElement() || xml.name() != u"logentry") continue;
                Revision rev = readRevision(xml);
                auto *item = new QTreeWidgetItem(
                        revTree_, {"r" + rev.number, rev.message.simplified(), rev.author, rev.date});
                item->setData(0, Qt::UserRole, static_cast<int>(revisions_.size()));
                if (!diff_) next_ = QString::number(rev.number.toLongLong() - 1);
                revisions_.append(std::move(rev));
            }
            if (xml.hasError()) return fail(xml.errorString());
            if (!diff_ && revisions_.size() - firstRow < pageSize) next_.clear();
            applyFilter(firstRow);
            finishPage();
        });
    }

    void finishPage() {
        if (!next_.isEmpty() && next_ != "0") loadPage();
        else if (revisions_.isEmpty()) clearDetails(svnTr("No matching revisions."));
    }

    void applyFilter(int firstRow = 0) {
        const QString query = filterEdit_->text().trimmed();
        QTreeWidgetItem *firstMatch = nullptr;
        for (int i = firstRow; i < revTree_->topLevelItemCount(); ++i) {
            QTreeWidgetItem *item = revTree_->topLevelItem(i);
            const bool match = query.isEmpty() ||
                               item->text(0).contains(query, Qt::CaseInsensitive) ||
                               item->text(1).contains(query, Qt::CaseInsensitive) ||
                               item->text(2).contains(query, Qt::CaseInsensitive) ||
                               item->text(3).contains(query, Qt::CaseInsensitive);
            item->setHidden(!match);
            if (match && firstMatch == nullptr) {
                firstMatch = item;
            }
        }
        if (firstMatch != nullptr && (revTree_->currentItem() == nullptr || revTree_->currentItem()->isHidden())) {
            revTree_->setCurrentItem(firstMatch);
        } else if (firstRow == 0 && firstMatch == nullptr && revTree_->topLevelItemCount() > 0) {
            revTree_->setCurrentItem(nullptr);
            clearDetails(svnTr("No matching revisions."));
        }
    }

    void onRevisionSelected() {
        QTreeWidgetItem *item = revTree_->currentItem();
        if (item == nullptr) {
            return;
        }
        const int idx = item->data(0, Qt::UserRole).toInt();
        if (idx < 0 || idx >= revisions_.size()) {
            return;
        }
        const Revision &rev = revisions_.at(idx);
        commitDetails_->setText(formatRevisionHeader(rev));
        if (diff_) {
            const auto previous = QString::number(rev.number.toLongLong() - 1);
            diff_->setDocument(GitClient::parseUnifiedDiff(patches_.value(rev.number),
                                                          QStringLiteral("r%1: %2").arg(previous, path_),
                                                          QStringLiteral("r%1: %2").arg(rev.number, path_), path_));
            return;
        }
        currentRevision_ = rev.number;
        currentFiles_.clear();
        fileList_->clear();
        filesHeader_->setText(svnTr("Loading changed files…"));
        fetchRevision(this, access_, path_, rev.number,
            [this, token = ++filesRequest_](const Revision &revision, const QString &error) {
                if (token != filesRequest_) return;
                if (!error.isEmpty()) {
                    filesHeader_->setText(error);
                    return;
                }
                currentFiles_ = revision.paths;
                fileList_->clear();
                for (const GitCommitFile &file : currentFiles_) {
                    auto *fileItem = new QListWidgetItem(formatChangedPath(file), fileList_);
                    fileItem->setToolTip(file.path);
                }
                if (currentFiles_.isEmpty()) {
                    filesHeader_->setText(svnTr("No file changes in this revision."));
                } else {
                    filesHeader_->setText(
                            svnTr("Changed files (%1) — double-click to view diff").arg(currentFiles_.size()));
                }
            });
    }

    void openFileDiff(int row) {
        if (access_.isNull() || currentRevision_.isEmpty() || row < 0 || row >= currentFiles_.size()) {
            return;
        }
        const GitCommitFile file = currentFiles_.at(row);
        const QString rev = currentRevision_;
        auto *dialog = GitDiffDialog::openAsync(svnTr("SVN Diff - %1 (r%2)").arg(file.path, rev), this);
        auto fetchDiff = [access = access_, dialog, file, rev](const QString &rootUrl) {
            fetchRevisionDiff(dialog, access, rootUrl, rev, file,
                              [dialog](const GitDiffDocument &doc, const QString &error) {
                                  if (error.isEmpty()) dialog->setDocument(doc);
                                  else dialog->setMessage(error);
                              });
        };

        if (!repoRootUrl_.isEmpty()) {
            fetchDiff(repoRootUrl_);
            return;
        }
        QPointer<HistoryDialog> self(this);
        run(dialog, access_, {"info", "--xml", "--", target(path_)},
            [self, dialog, fetchDiff](const QByteArray &output, const QString &error) {
                if (!error.isEmpty()) {
                    dialog->setMessage(error);
                    return;
                }
                const QString rootUrl = parseInfo(output).root;
                if (!self.isNull() && !rootUrl.isEmpty()) {
                    self->repoRootUrl_ = rootUrl;
                }
                fetchDiff(rootUrl);
            });
    }

    static constexpr int pageSize = 100;
    QPointer<RemoteFileAccess> access_;
    QString path_;
    QString repoRootUrl_;
    QString next_ = QStringLiteral("HEAD");
    QList<Revision> revisions_;
    QString currentRevision_;
    QList<GitCommitFile> currentFiles_;
    QLineEdit *filterEdit_ = nullptr;
    QTreeWidget *revTree_ = nullptr;
    QLabel *commitDetails_ = nullptr;
    QLabel *filesHeader_ = nullptr;
    QListWidget *fileList_ = nullptr;
    GitDiffView *diff_ = nullptr;
    const Selection initialSelection_;
    QString unsavedText_;
    QByteArray encoding_;
    Selection selection_{0, 0};
    QHash<QString, QByteArray> patches_;
    quint64 logRequest_ = 0;
    quint64 filesRequest_ = 0;
};

} // namespace

void checkWorkingCopy(QObject *context, RemoteFileAccess *access, const QByteArray &directory,
                      const std::function<void(bool)> &callback) {
    // Unlike svn info, status also recognizes unversioned directories inside a working copy.
    run(context, access, {"status", "--depth", "empty", "--", target(QString::fromUtf8(directory))},
        [callback](const QByteArray &, const QString &error) { callback(error.isEmpty()); });
}

void showChanges(QWidget *parent, RemoteFileAccess *access, const QList<QByteArray> &paths,
                 ChangeAction action, const std::function<void()> &onSuccess) {
    if (paths.isEmpty()) return;
    QStringList args{"status", "--xml", "--ignore-externals"};
    // Without --verbose SVN hides deleted descendants, leaving them scheduled after a shallow revert.
    if (action == ChangeAction::Revert) args << "--verbose";
    args << "--" << targets(paths);
    run(parent, access, args, [parent, access = QPointer(access), action, onSuccess](const QByteArray &output, const QString &error) {
        if (!error.isEmpty()) return notify(parent, error);
        (new ChangeDialog(parent, access, action, onSuccess))->populate(output);
    });
}

void addPaths(QWidget *parent, RemoteFileAccess *access, const QList<QByteArray> &paths,
              const std::function<void()> &onSuccess) {
    if (paths.isEmpty()) return;
    QStringList args{"add", "--parents", "--force", "--"};
    args << targets(paths);
    run(parent, access, args, [parent, onSuccess](const QByteArray &, const QString &error) {
        if (!error.isEmpty()) return notify(parent, error);
        if (onSuccess) onSuccess();
        else notify(parent, svnTr("Added to SVN."), false);
    });
}

void showEditorDiff(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, const QString &text, const QByteArray &encoding) {
    run(parent, access, {"cat", "-r", "BASE", "--", target(QString::fromUtf8(path))},
        [parent, path, text, encoding](const QByteArray &output, const QString &error) {
            // Newly added files have no pristine copy until their first commit.
            if (!error.isEmpty() && !error.contains("E200009")) return notify(parent, error);
            QStringDecoder decoder(encoding, QStringConverter::Flag::Stateless);
            const QString name = QString::fromUtf8(path);
            auto doc = GitClient::buildTextDiff(decoder(output), text, "BASE: " + name,
                                                svnTr("Editor (Unsaved)") + ": " + name, name);
            if (!doc.addedLines && !doc.deletedLines) return notify(parent, svnTr("No differences."), false);
            GitDiffDialog::openDocument(svnTr("SVN Diff") + " - " + name, doc, parent);
        });
}

void showCommitDetails(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, const QString &revision) {
    if (revision.isEmpty()) return;
    auto *dialog = GitDiffDialog::openRevision(svnTr("SVN Commit") + " - r" + revision, parent);
    const QString filePath = QString::fromUtf8(path);
    run(dialog, access, {"info", "--xml", "-r", revision, "--", target(filePath)},
        [dialog, access = QPointer(access), filePath, revision](const QByteArray &output, const QString &error) {
            if (!error.isEmpty()) return dialog->setMessage(error);
            const auto info = parseInfo(output);
            fetchRevision(dialog, access, filePath, revision,
                [dialog, access, info, revision](const Revision &rev, const QString &logError) {
                    if (!logError.isEmpty()) return dialog->setMessage(logError);
                    dialog->setRevision(formatRevisionHeader(rev), rev.paths, info.path,
                        [dialog, access, info, revision](const GitCommitFile &file,
                                                         const GitDiffDialog::DiffCallback &done) {
                            fetchRevisionDiff(dialog, access, info.root, revision, file, done);
                        });
                });
        });
}

void showTreeHistory(QWidget *parent, RemoteFileAccess *access, const QByteArray &path) {
    auto *dialog = new HistoryDialog(parent, access, path);
    dialog->show();
    dialog->reload();
}

void showSelectionHistory(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, int first, int last,
                          const QString &unsavedText, const QByteArray &encoding) {
    auto *dialog = new HistoryDialog(parent, access, path, first, last, unsavedText, encoding);
    dialog->show();
    dialog->reload();
}

void fetchBlame(QWidget *parent, RemoteFileAccess *access, const QByteArray &path,
                const std::function<void(const QList<PlainTextEditor::BlameAnnotation> &, const QString &)> &callback) {
    run(parent, access, {"blame", "--xml", "--", target(QString::fromUtf8(path))},
        [callback](const QByteArray &output, const QString &error) {
            if (!error.isEmpty()) return callback({}, error);
            QList<PlainTextEditor::BlameAnnotation> lines;
            QXmlStreamReader xml(output);
            while (!xml.atEnd()) {
                xml.readNext();
                if (!xml.isStartElement() || xml.name() != u"entry") continue;
                Revision rev;
                while (xml.readNextStartElement()) {
                    if (xml.name() == u"commit") rev = readRevision(xml);
                    else xml.skipCurrentElement();
                }
                const bool local = rev.number.isEmpty();
                lines.append({rev.number, "r" + rev.number, local ? svnTr("Uncommitted") : rev.author,
                              rev.date.left(10), rev.date, {}, local});
            }
            callback(lines, xml.hasError() ? xml.errorString() : QString());
        });
}

} // namespace SvnActions
