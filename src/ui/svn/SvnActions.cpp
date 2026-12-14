#include "SvnActions.h"
#include "ui/DialogLayout.h"
#include "ui/git/GitDialogs.h"
#include "ui/git/GitDiffView.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSplitter>
#include <QStringConverter>
#include <QXmlStreamReader>
#include <optional>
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
    access->executeVcsCommand(Vcs::Svn, {}, args, context, [done](const RemoteCommandResult &result) {
        QString error = result.transportError;
        // svn status can return success with a warning for paths outside a working copy.
        if (error.isEmpty() && (result.exitCode != 0 || result.standardError.contains("W155007"))) {
            error = QString::fromUtf8(result.standardError).trimmed();
            if (error.isEmpty()) {
                error = svnTr("SVN command failed (exit code %1).").arg(result.exitCode);
            }
        }
        if (error.isEmpty() && result.standardOutputTruncated) {
            error = svnTr("SVN output is too large. Select a smaller scope.");
        }
        done(result.standardOutput, error);
    });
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
        doc.rows.append({GitDiffRow::Kind::HunkHeader, 0, 0, name, name});
        const qsizetype properties = part.indexOf("\n________");
        const auto diff = GitClient::parseUnifiedDiff(part.left(properties).toUtf8(), {}, {});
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
            run(this, access_, {"diff", "--internal-diff", "--depth", "empty", "--", path},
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
};

Revision readRevision(QXmlStreamReader &xml) {
    Revision rev;
    rev.number = xml.attributes().value("revision").toString();
    while (xml.readNextStartElement()) {
        if (xml.name() == u"author") rev.author = xml.readElementText();
        else if (xml.name() == u"date") {
            rev.date = QDateTime::fromString(xml.readElementText(), Qt::ISODate).toLocalTime().toString("yyyy-MM-dd HH:mm:ss");
        } else if (xml.name() == u"msg") rev.message = xml.readElementText();
        else xml.skipCurrentElement();
    }
    return rev;
}

// Map a zero-based, half-open line range back through one revision's zero-context diff.
// Walk hunks bottom-up so earlier hunks still use the original right-side line numbers.
struct Selection {
    int begin;
    int end;

    bool traceBack(const QString &patch) {
        static const QRegularExpression hunk(R"(^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@)",
                                             QRegularExpression::MultilineOption);
        QList<QRegularExpressionMatch> hunks;
        auto matches = hunk.globalMatch(patch);
        while (matches.hasNext()) hunks.prepend(matches.next());
        bool touched = false;
        for (const auto &match : hunks) {
            const int removed = match.capturedStart(2) < 0 ? 1 : match.captured(2).toInt();
            const int added = match.capturedStart(4) < 0 ? 1 : match.captured(4).toInt();
            const int start = match.captured(3).toInt() - (added ? 1 : 0);
            if (start >= end) continue;
            if (start + added <= begin) {
                begin += removed - added;
                end += removed - added;
            } else {
                touched = true;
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
    HistoryDialog(QWidget *parent, RemoteFileAccess *access, const QByteArray &path)
        : QDialog(parent), access_(access), path_(QString::fromUtf8(path)) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(svnTr("SVN History - %1").arg(path_));
        resize(1080, 680);
        auto *body = DialogLayout::body(this);
        auto *splitter = new QSplitter(Qt::Vertical, this);
        list_ = new QListWidget(splitter);
        diff_ = new GitDiffView(splitter);
        diff_->setLoading();
        splitter->setSizes({180, 440});
        body->addWidget(splitter, 1);
        auto *footer = DialogLayout::footer(this);
        more_ = new QPushButton(svnTr("Load more"), this);
        footer->addWidget(more_);
        footer->addStretch();
        auto *close = new QPushButton(svnTr("Close"), this);
        footer->addWidget(close);
        connect(close, &QPushButton::clicked, this, &QDialog::reject);
        connect(more_, &QPushButton::clicked, this, [this] { loadPage(); });
        connect(list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
            if (!item) return;
            diff_->setLoading();
            const auto rev = item->data(Qt::UserRole).toString();
            run(this, access_, {"diff", "--internal-diff", "-c", rev, "--", target(path_)},
                [this, rev, token = ++request_](const QByteArray &output, const QString &error) {
                    if (token != request_) return;
                    if (error.isEmpty()) diff_->setDocument(parseDiff(output, rev));
                    else diff_->setMessage(error);
                });
        });
    }

    void loadPage(const QString &revision = {}) {
        more_->setEnabled(false);
        if (!revision.isEmpty()) {
            next_.clear();
            loadLog({"-c", revision});
        } else if (!selection_) {
            loadLog({"-l", QString::number(pageSize), "-r", next_ + ":1"});
        } else {
            run(this, access_, {"log", "-q", "--diff", "--internal-diff", "-x", "-U0", "-l",
                                 QString::number(pageSize), "-r", next_ + ":1", "--", target(path_)},
                [this](const QByteArray &output, const QString &error) {
                    if (!error.isEmpty()) return fail(error);
                    static const QRegularExpression header(R"(^r(\d+) \| )", QRegularExpression::MultilineOption);
                    const QString log = QString::fromUtf8(output);
                    auto matches = header.globalMatch(log);
                    QStringList revisions;
                    int count = 0;
                    while (matches.hasNext() && selection_->begin < selection_->end) {
                        const auto match = matches.next();
                        const auto offset = match.capturedEnd();
                        const auto end = matches.hasNext() ? matches.peekNext().capturedStart() : log.size();
                        if (selection_->traceBack(log.mid(offset, end - offset))) revisions.append(match.captured(1));
                        next_ = QString::number(match.captured(1).toLongLong() - 1);
                        ++count;
                    }
                    if (count < pageSize || selection_->begin == selection_->end) next_.clear();
                    if (revisions.isEmpty()) finishPage();
                    else loadLog({"-c", revisions.join(',')});
                });
        }
    }

    void loadSelection(int first, int last) {
        setWindowTitle(svnTr("SVN History - %1 (lines %2–%3)").arg(path_).arg(first).arg(last));
        selection_ = Selection{first - 1, last};
        next_ = "BASE";
        more_->setEnabled(false);
        run(this, access_, {"diff", "--internal-diff", "-x", "-U0", "--", path_},
            [this](const QByteArray &output, const QString &error) {
                if (!error.isEmpty()) return fail(error);
                selection_->traceBack(QString::fromUtf8(output));
                if (selection_->begin == selection_->end) {
                    next_.clear();
                    finishPage();
                } else loadPage();
            });
    }

private:
    void loadLog(const QStringList &range) {
        QStringList args{"log", "--xml"};
        args << range << "--" << target(path_);
        run(this, access_, args, [this](const QByteArray &output, const QString &error) {
            if (!error.isEmpty()) return fail(error);
            QXmlStreamReader xml(output);
            int count = 0;
            while (!xml.atEnd()) {
                xml.readNext();
                if (!xml.isStartElement() || xml.name() != u"logentry") continue;
                const auto rev = readRevision(xml);
                const auto label = QString("r%1   %2   %3   %4").arg(rev.number, rev.date, rev.author, rev.message.simplified());
                auto *item = new QListWidgetItem(label, list_);
                item->setToolTip(rev.message.toHtmlEscaped());
                item->setData(Qt::UserRole, rev.number);
                if (!selection_) next_ = QString::number(rev.number.toLongLong() - 1);
                ++count;
            }
            if (xml.hasError()) return fail(xml.errorString());
            if (!selection_ && count < pageSize) next_.clear();
            finishPage();
        });
    }

    void fail(const QString &error) {
        more_->hide();
        diff_->setMessage(error);
    }

    void finishPage() {
        more_->setVisible(!next_.isEmpty() && next_ != "0");
        more_->setEnabled(true);
        if (!list_->count()) diff_->setMessage(svnTr("No matching revisions on this page."));
        else if (!list_->currentItem()) list_->setCurrentRow(0);
    }

    static constexpr int pageSize = 100;
    QPointer<RemoteFileAccess> access_;
    QString path_;
    QString next_ = "HEAD";
    std::optional<Selection> selection_;
    QListWidget *list_;
    GitDiffView *diff_;
    QPushButton *more_;
    quint64 request_ = 0;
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
            auto doc = GitClient::buildTextDiff(decoder(output), text, "BASE", svnTr("Editor (Unsaved)"));
            GitDiffDialog::openDocument(svnTr("SVN Diff") + " - " + QString::fromUtf8(path), doc, parent);
        });
}

void showHistory(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, const QString &revision) {
    auto *dialog = new HistoryDialog(parent, access, path);
    dialog->show();
    dialog->loadPage(revision);
}

void showSelectionHistory(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, int first, int last) {
    auto *dialog = new HistoryDialog(parent, access, path);
    dialog->show();
    dialog->loadSelection(first, last);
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
