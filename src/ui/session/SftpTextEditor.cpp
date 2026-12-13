#include "SftpTextEditor.h"
#include "ui/DialogLayout.h"
#include "ui/InterfaceTheme.h"
#include "ui/git/GitClient.h"
#include "ui/git/GitDialogs.h"
#include "ui/svn/SvnActions.h"
#include "EditorFindDialog.h"
#include "PlainTextEditor.h"
#include "ui/terminal/SSHTerminal.h"
#include <QApplication>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMimeDatabase>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QStringConverter>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QVBoxLayout>
#include <utility>

namespace {
class CodeHighlighter : public QSyntaxHighlighter {
public:
    CodeHighlighter(QTextDocument *document, EditorLanguage language) : QSyntaxHighlighter(document), language_(language) {
        if (language == EditorLanguage::PlainText || language == EditorLanguage::Xml) return;
        if (language == EditorLanguage::Ini) {
            // Comments, section headers, assignment keys and values.
            tokens_.setPattern(QStringLiteral(
                R"re(((?:^\h*|(?<=\h))[;#].*)|(^\h*\[[^\]]+\])|^\h*([^;#:=\s][^:=]*)[:=]|)re"
                R"re(("(?:\\.|[^"\\]++)*"?|'(?:\\.|[^'\\]++)*'?|[^\s"']+))re"));
            return;
        }
        if (language == EditorLanguage::Json) {
            const auto stringBody = QStringLiteral(R"re("(?:\\.|[^"\\]++)*)re");
            // Property names, string values, literals and numbers.
            tokens_.setPattern(QStringLiteral(
                R"re((%1")(?=\s*:)|(%1"?)|(\b(?:true|false|null)\b)|(-?\b(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?\b))re")
                                   .arg(stringBody));
            return;
        }
        if (language == EditorLanguage::CMake) {
            // Comments, strings, commands and keywords, variable references and numbers.
            tokens_.setPattern(QStringLiteral(
                R"re(((?<!\\)#.*)|("(?:\\.|[^"\\]++)*"?)|)re"
                R"re((\b[a-zA-Z_]\w*(?=\h*\()|\b(?:PUBLIC|PRIVATE|INTERFACE|REQUIRED|OPTIONAL|ON|OFF|TRUE|FALSE|NOT|AND|OR|DEFINED)\b)|)re"
                R"re((\$(?:ENV|CACHE)?\{[^}]*\}|\b\d+(?:\.\d+)*\b))re"));
            return;
        }
        if (language == EditorLanguage::Makefile) {
            // Makefile and Android.mk share directives, targets, assignments and variable expansions.
            tokens_.setPattern(QStringLiteral(
                R"re(((?<!\\)#.*)|("(?:\\.|[^"\\]++)*"?|'(?:\\.|[^'\\]++)*'?)|)re"
                R"re((^\h*(?:-?include|sinclude|ifeq|ifneq|ifdef|ifndef|else|endif|define|endef|export|unexport|override|undefine)\b|)re"
                R"re((?<!\S)[\w./%+-]+(?=\h*(?::|[+?!]?=)))|)re"
                R"re((\$(?:\((?:[^()]++|\([^()]*\))*\)|\{[^}]*\}|[@%<?^+*|$]|\w)))re"));
            return;
        }
        if (language == EditorLanguage::Blueprint) {
            // Android.bp module types, properties and variable assignments precede {, :, = or +=.
            tokens_.setPattern(QStringLiteral(
                R"re((//.*|/\*.*?(?:\*/|$))|("(?:\\.|[^"\\]++)*"?)|)re"
                R"re((\b[a-zA-Z_]\w*(?=\h*(?:[{:]|\+?=)))|(\b(?:true|false|\d+)\b))re"));
            return;
        }
        const bool shell = language == EditorLanguage::Shell;
        const QString words = shell
                                      ? QStringLiteral("if|then|else|elif|fi|for|while|until|do|done|case|in|esac|function|return|"
                                                       "break|continue|export|local|readonly|source|echo|printf|set|unset|exit")
                                      : QStringLiteral("if|else|for|while|do|switch|case|default|break|continue|return|class|struct|enum|"
                                                       "union|public|protected|private|static|final|const|constexpr|volatile|void|bool|"
                                                       "boolean|byte|int|long|short|unsigned|signed|double|float|char|auto|new|delete|"
                                                       "try|catch|finally|throw|throws|interface|extends|implements|import|package|"
                                                       "namespace|using|template|typename|typedef|virtual|override|null|nullptr|true|false|"
                                                       "function|var|let|export|async|await|yield|typeof|instanceof");
        const QString comment = shell ? QStringLiteral(R"((?:^|(?<=[\s;&|()]))\#.*)")
                                      : QStringLiteral(R"(//.*|/\*.*?(?:\*/|$))");
        const QString special = shell ? QStringLiteral(R"(\$(?:\w+|\{[^}]*\}|[?#@$*!-]))")
                                      : QStringLiteral(R"(#\s*[a-zA-Z_]+)");
        tokens_.setPattern(QStringLiteral(R"re((%1)|("(?:\\.|[^"\\])*"?|'(?:\\.|[^'\\])*'?)|(\b(?:%2)\b|%3)|(\b\d+(?:\.\d+)?\b))re")
                                   .arg(comment, words, special));
    }

protected:
    void highlightBlock(const QString &text) override {
        static const QColor colors[] = {QColor(94, 143, 100), QColor(181, 107, 50),
                                        QColor(108, 113, 196), QColor(38, 139, 155)};
        if (language_ == EditorLanguage::Xml) {
            highlightXmlBlock(text, colors);
            return;
        }
        if (tokens_.pattern().isEmpty()) return;
        qsizetype pos = 0;
        setCurrentBlockState(0);
        if (previousBlockState() == 1) {
            const auto end = text.indexOf(QStringLiteral("*/"));
            pos = end < 0 ? text.size() : end + 2;
            setFormat(0, static_cast<int>(pos), colors[0]);
            if (end < 0) {
                setCurrentBlockState(1);
                return;
            }
        }
        auto matches = tokens_.globalMatch(text, pos);
        while (matches.hasNext()) {
            const auto match = matches.next();
            const auto comment = match.capturedView(1);
            if (comment.startsWith(u"/*") && !comment.sliced(2).endsWith(u"*/")) setCurrentBlockState(1);
            const int group = match.lastCapturedIndex();
            setFormat(static_cast<int>(match.capturedStart(group)), static_cast<int>(match.capturedLength(group)),
                      colors[group - 1]);
        }
    }

private:
    static bool isXmlNameStart(QChar ch) {
        return ch.isLetter() || ch == u'_' || ch == u':';
    }

    static bool isXmlNameChar(QChar ch) {
        return ch.isLetterOrNumber() || ch == u'_' || ch == u'-' || ch == u'.' || ch == u':';
    }

    void highlightXmlBlock(const QString &text, const QColor (&colors)[4]) {
        static const QRegularExpression entityRegex(QStringLiteral(R"(&(?:[A-Za-z_][\w.-]*|#[0-9]+|#x[0-9A-Fa-f]+);)"));
        int state = previousBlockState() > 0 ? previousBlockState() : 0;
        qsizetype pos = 0;
        const qsizetype len = text.size();

        while (pos < len) {
            if (state == 1) {
                const auto end = text.indexOf(QStringLiteral("-->"), pos);
                const qsizetype next = end < 0 ? len : end + 3;
                setFormat(static_cast<int>(pos), static_cast<int>(next - pos), colors[0]);
                pos = next;
                if (end >= 0) {
                    state = 0;
                }
            } else if (state == 2) {
                const auto end = text.indexOf(QStringLiteral("]]>"), pos);
                if (end < 0) {
                    pos = len;
                } else {
                    setFormat(static_cast<int>(end), 3, colors[2]);
                    pos = end + 3;
                    state = 0;
                }
            } else if (state == 3) {
                while (pos < len && text[pos].isSpace()) {
                    ++pos;
                }
                if (pos >= len) {
                    break;
                }
                const auto rest = QStringView(text).sliced(pos);
                if (rest.startsWith(u"/>") || rest.startsWith(u"?>")) {
                    setFormat(static_cast<int>(pos), 2, colors[2]);
                    pos += 2;
                    state = 0;
                } else if (text[pos] == u'>') {
                    setFormat(static_cast<int>(pos), 1, colors[2]);
                    ++pos;
                    state = 0;
                } else if (text[pos] == u'"' || text[pos] == u'\'') {
                    const auto end = text.indexOf(text[pos], pos + 1);
                    const qsizetype next = end < 0 ? len : end + 1;
                    setFormat(static_cast<int>(pos), static_cast<int>(next - pos), colors[1]);
                    pos = next;
                } else if (text[pos] == u'<') {
                    state = 0;
                } else if (isXmlNameChar(text[pos])) {
                    qsizetype end = pos + 1;
                    while (end < len && isXmlNameChar(text[end])) {
                        ++end;
                    }
                    setFormat(static_cast<int>(pos), static_cast<int>(end - pos), colors[3]);
                    pos = end;
                } else {
                    ++pos;
                }
            } else if (text[pos] == u'<') {
                const auto rest = QStringView(text).sliced(pos);
                if (rest.startsWith(u"<!--")) {
                    const auto end = text.indexOf(QStringLiteral("-->"), pos + 4);
                    const qsizetype next = end < 0 ? len : end + 3;
                    setFormat(static_cast<int>(pos), static_cast<int>(next - pos), colors[0]);
                    pos = next;
                    state = end < 0 ? 1 : 0;
                } else if (rest.startsWith(u"<![CDATA[")) {
                    setFormat(static_cast<int>(pos), 9, colors[2]);
                    pos += 9;
                    state = 2;
                } else if (pos + 1 < len && (text[pos + 1] == u'/' || text[pos + 1] == u'?' || text[pos + 1] == u'!')) {
                    qsizetype end = pos + 2;
                    while (end < len && isXmlNameChar(text[end])) {
                        ++end;
                    }
                    if (end > pos + 2) {
                        setFormat(static_cast<int>(pos), static_cast<int>(end - pos), colors[2]);
                        pos = end;
                        state = 3;
                    } else {
                        ++pos;
                    }
                } else if (pos + 1 < len && isXmlNameStart(text[pos + 1])) {
                    qsizetype end = pos + 2;
                    while (end < len && isXmlNameChar(text[end])) {
                        ++end;
                    }
                    setFormat(static_cast<int>(pos), static_cast<int>(end - pos), colors[2]);
                    pos = end;
                    state = 3;
                } else {
                    ++pos;
                }
            } else if (text[pos] == u'&') {
                const auto match = entityRegex.match(text, pos, QRegularExpression::NormalMatch,
                                                     QRegularExpression::AnchorAtOffsetMatchOption);
                if (match.hasMatch()) {
                    setFormat(static_cast<int>(pos), static_cast<int>(match.capturedLength()), colors[3]);
                    pos += match.capturedLength();
                } else {
                    ++pos;
                }
            } else {
                ++pos;
            }
        }
        setCurrentBlockState(state);
    }

    EditorLanguage language_;
    QRegularExpression tokens_;
};

// Only mixed-ending files need per-line metadata. New lines use the first ending in the file.
struct LineEnding : QTextBlockUserData {
    explicit LineEnding(QString value) : value(std::move(value)) {}
    QString value;
};
}// namespace

void SftpTextEditor::openFile(SSHTerminal *terminal, const QByteArray &path, std::optional<Vcs> blame) {
    if (terminal == nullptr) {
        return;
    }
    openFile(terminal->remoteFileAccess(), path, blame);
}

void SftpTextEditor::openFile(RemoteFileAccess *access, const QByteArray &path, std::optional<Vcs> blame) {
    if (access == nullptr || !access->isAvailable()) {
        return;
    }
    QObject *identity = access->sessionIdentity();
    for (auto *window : QApplication::topLevelWidgets()) {
        auto *existing = qobject_cast<SftpTextEditor *>(window);
        if (existing != nullptr && existing->isVisible() && existing->access_ != nullptr &&
            existing->sessionIdentity_ == identity && existing->path_ == path) {
            existing->setWindowState(existing->windowState() & ~Qt::WindowMinimized);
            existing->raise();
            existing->activateWindow();
            if (blame) {
                existing->ensureBlameShown(*blame);
            }
            return;
        }
    }
    (new SftpTextEditor(access, path, blame))->show();
}

SftpTextEditor::SftpTextEditor(RemoteFileAccess *access, const QByteArray &path, std::optional<Vcs> blame)
    : QDialog(nullptr, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                       Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint),
      access_(access),
      sessionIdentity_(access != nullptr ? access->sessionIdentity() : nullptr),
      path_(path),
      maxEditorBytes_(access != nullptr ? access->maxEditorBytes() : SSHTerminal::maxEditorBytes),
      blame_(blame) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(QString::fromUtf8(path) + QStringLiteral("[*]"));
    resize(800, 560);
    auto *layout = DialogLayout::body(this, QMargins());
    editor_ = new PlainTextEditor(this);
    editor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    editor_->setReadOnly(true);
    editor_->setContextMenuExtender([this](QMenu *menu) { populateVcsMenus(menu); });
    connect(editor_, &PlainTextEditor::blameCommitActivated, this, [this](const QString &commitHash) {
        if (access_ != nullptr && access_->supportsVersionControl()) {
            if (blame_ == Vcs::Svn) {
                SvnActions::showHistory(this, access_, path_, commitHash);
            } else {
                GitActions::showCommitDetails(this, access_, path_, commitHash);
            }
        }
    });
    connect(editor_, &PlainTextEditor::closeBlameRequested, this, &SftpTextEditor::closeBlame);
    layout->addWidget(editor_);
    auto *bar = DialogLayout::footer(this);
    status_ = new QLabel(tr("Loading…"), this);
    status_->setObjectName(QStringLiteral("fileStatus"));
    status_->setWordWrap(true);
    bar->addWidget(status_, 1);
    auto *find = new QPushButton(tr("Find text"), this);
    InterfaceTheme::bind(find, [find](bool dark) {
        find->setIcon(InterfaceTheme::icon(QStringLiteral("find"), dark));
    });
    find->setAutoDefault(false);
    bar->addWidget(find);
    save_ = new QPushButton(tr("Save"), this);
    save_->setProperty("primary", true);
    save_->setAutoDefault(false);
    save_->setEnabled(false);
    bar->addWidget(save_);

    auto *search = new EditorFindDialog(editor_);
    connect(find, &QPushButton::clicked, search, &EditorFindDialog::present);
    new QShortcut(QKeySequence::Find, this, [search] { search->present(); }, Qt::WidgetWithChildrenShortcut);
    new QShortcut(QKeySequence::Save, this, [this] { save(); });
    connect(save_, &QPushButton::clicked, this, &SftpTextEditor::save);
    connect(editor_->document(), &QTextDocument::modificationChanged, this, [this](bool modified) {
        setWindowModified(modified);
        updateSaveButton();
    });
    connect(access, &RemoteFileAccess::fileTransferred, this, &SftpTextEditor::transferFinished);
    connect(access, &RemoteFileAccess::requestProgress, this, &SftpTextEditor::onRequestProgress);
    connect(access, &RemoteFileAccess::availabilityChanged, this, [this] {
        if (!access_ || access_->isAvailable()) {
            return;
        }
        access_.clear();
        loading_ = false;
        saving_ = false;
        closeAfterSave_ = false;
        updateSaveButton();
        if (!unconfirmedSave_) {
            status_->setText(tr("Disconnected. You can copy your changes from the editor."));
        }
    });
    request_ = access->readFile(path);
}

SftpTextEditor::~SftpTextEditor() {
    if (access_ != nullptr && loading_ && request_ != 0) {
        access_->cancelRequest(request_);
    }
}

bool SftpTextEditor::loadText(const QByteArray &data) {
    const auto detected = QStringConverter::encodingForData(data);
    QList<QByteArray> candidates;
    if (detected) {
        candidates << QStringConverter::nameForEncoding(*detected);
        const bool utf32 = *detected == QStringConverter::Utf32LE || *detected == QStringConverter::Utf32BE;
        const int size = utf32 ? 4 : (*detected == QStringConverter::Utf8 ? 3 : 2);
        bom_ = data.first(size);
    } else {
        const auto mime = QMimeDatabase().mimeTypeForData(data);
        if (!data.isEmpty() && !mime.isDefault() && !mime.inherits(QStringLiteral("text/plain")) && !mime.name().startsWith(QStringLiteral("text/"))) return false;
        candidates = {"UTF-8", "GB18030", "ISO-8859-1"};
    }

    const QByteArrayView payload = QByteArrayView(data).sliced(bom_.size());
    QString text;
    for (const auto &candidate: candidates) {
        QStringDecoder decoder(candidate, QStringConverter::Flag::Stateless | QStringConverter::Flag::ConvertInitialBom);
        if (!decoder.isValid()) continue;
        text = decoder(payload);
        QStringEncoder encoder(candidate, QStringConverter::Flag::Stateless);
        if (decoder.hasError() || QByteArray(encoder(text)) != payload || encoder.hasError()) continue;
        for (QChar c: std::as_const(text)) {
            if (c.category() == QChar::Other_Control && c != u'\t' && c != u'\n' && c != u'\r' && c != u'\f') return false;
        }
        encoding_ = candidate;
        break;
    }
    if (encoding_.isEmpty()) return false;

    editor_->setPlainText(text);
    static const QRegularExpression endings(QStringLiteral("\\r\\n|\\r|\\n|\\x{2029}"));
    auto lines = endings.globalMatch(text);
    newline_ = lines.hasNext() ? lines.peekNext().captured() : QStringLiteral("\n");
    auto block = editor_->document()->begin();
    while (lines.hasNext()) {
        const auto ending = lines.next().captured();
        if (ending != newline_) block.setUserData(new LineEnding(ending));
        block = block.next();
    }
    const auto language = editor_->detectLanguage(QString::fromUtf8(path_));
    new CodeHighlighter(editor_->document(), language);
    editor_->setFocus();
    return true;
}

QString SftpTextEditor::limitExceededText() const {
    constexpr qint64 bytesPerKiB = 1024;
    constexpr qint64 bytesPerMiB = 1024 * 1024;
    if (maxEditorBytes_ >= bytesPerMiB && maxEditorBytes_ % bytesPerMiB == 0) {
        return tr("File exceeds the %1 MiB editor limit.").arg(maxEditorBytes_ / bytesPerMiB);
    }
    return tr("File exceeds the %1 KiB editor limit.").arg(maxEditorBytes_ / bytesPerKiB);
}

void SftpTextEditor::onRequestProgress(quint64 id, const QString &stage, qint64 transferred, qint64 total) {
    if (!access_ || id != request_ || stage.isEmpty()) {
        return;
    }
    if (total > 0 && transferred >= 0) {
        const int percent = static_cast<int>(qBound(qint64(0), (transferred * 100) / total, qint64(100)));
        status_->setText(QStringLiteral("%1 (%2%)").arg(stage).arg(percent));
    } else {
        status_->setText(stage);
    }
}

void SftpTextEditor::transferFinished(quint64 id,
                                      const QByteArray &data,
                                      RemoteFileError errorCode,
                                      const QString &errorMessage,
                                      bool writable) {
    if (!access_ || id != request_) {
        return;
    }
    const bool wasSaving = saving_;
    loading_ = false;
    saving_ = false;
    request_ = 0;
    if (wasSaving) {
        editor_->setReadOnly(false);
    }
    if (errorCode == RemoteFileError::FileTooLarge) {
        status_->setText(limitExceededText());
    } else if (errorCode == RemoteFileError::NotRegularFile) {
        status_->setText(tr("Only regular text files can be edited."));
    } else if (errorCode == RemoteFileError::UnconfirmedSave) {
        unconfirmedSave_ = true;
        status_->setText(errorMessage.isEmpty()
                                 ? tr("Save result unconfirmed; please reopen the file to verify.")
                                 : errorMessage);
    } else if (errorCode != RemoteFileError::None) {
        status_->setText(errorMessage.isEmpty()
                                 ? (wasSaving ? tr("Cannot save file.") : tr("Cannot read file."))
                                 : errorMessage);
    } else if (wasSaving) {
        unconfirmedSave_ = false;
        editor_->document()->setModified(false);
        status_->setText(tr("Saved · %1").arg(QString::fromLatin1(encoding_)));
        if (closeAfterSave_) {
            accept();
        } else if (editor_->isBlameActive()) {
            loadBlame();
        }
    } else if (loadText(data)) {
        editor_->setReadOnly(!writable);
        setWindowTitle(writable ? QString::fromUtf8(path_) + QStringLiteral("[*]")
                                : tr("%1 (Read-only)").arg(QString::fromUtf8(path_)));
        editor_->document()->setModified(false);
        setWindowModified(false);
        status_->setText(QString::fromLatin1(encoding_));
        if (blame_) {
            loadBlame();
        }
    } else {
        status_->setText(tr("Binary file or unsupported text encoding."));
    }
    closeAfterSave_ = false;
    updateSaveButton();
}

void SftpTextEditor::reload() {
    if (access_ == nullptr || !access_->isAvailable() || loading_ || saving_) {
        return;
    }
    loading_ = true;
    editor_->setReadOnly(true);
    updateSaveButton();
    status_->setText(tr("Loading…"));
    request_ = access_->readFile(path_);
}

bool SftpTextEditor::confirmUnsaved(const QString &actionTitle, const QString &vcs) {
    if (!editor_->document()->isModified()) {
        return true;
    }
    const auto choice = QMessageBox::question(
            this, actionTitle,
            tr("This file has unsaved changes in the editor. %1 operates on the saved file on disk.\n\n"
               "Continue using the saved file on disk?").arg(vcs),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    return choice == QMessageBox::Yes;
}

void SftpTextEditor::populateVcsMenus(QMenu *menu) {
    if (menu == nullptr || access_ == nullptr || !access_->supportsVersionControl() || !access_->isAvailable() || loading_) {
        return;
    }
    menu->addSeparator();
    auto *gitMenu = menu->addMenu(tr("Git"));

    gitMenu->addAction(tr("Commit…"), this, [this]() {
        if (!confirmUnsaved(tr("Git Commit"), "Git")) {
            return;
        }
        GitActions::openCommitDialog(this, access_, {path_}, false, [this]() {
            status_->setText(tr("Committed."));
            if (editor_->isBlameActive()) {
                loadBlame();
            }
        });
    });

    gitMenu->addAction(tr("Add"), this, [this]() {
        if (!confirmUnsaved(tr("Git Add"), "Git")) {
            return;
        }
        GitActions::addPaths(this, access_, {path_}, false, [this](const QString &msg) {
            status_->setText(msg);
        });
    });

    gitMenu->addAction(tr("Rollback…"), this, [this]() {
        GitActions::rollbackPaths(this, access_, {path_}, false, [this]() {
            reload();
        });
    });

    gitMenu->addSeparator();

    gitMenu->addAction(tr("Show Diff"), this, [this]() {
        GitActions::showEditorDiff(this, access_, path_, editor_->toPlainText(), editor_->document()->isModified());
    });

    gitMenu->addAction(tr("Show History"), this, [this]() {
        GitActions::showPathHistory(this, access_, path_, false);
    });

    auto *selectionHistory = gitMenu->addAction(tr("Show History for Selection"), this, [this]() {
        const auto [startLine, endLine] = editor_->selectedLineRange();
        GitActions::showSelectionHistory(this, access_, path_, startLine, endLine);
    });
    selectionHistory->setEnabled(editor_->textCursor().hasSelection());

    auto *blameAction = gitMenu->addAction(tr("Annotate with Git Blame"), this, [this] { toggleBlame(Vcs::Git); });
    blameAction->setCheckable(true);
    blameAction->setChecked(blame_ == Vcs::Git && editor_->isBlameActive());

    auto *svnMenu = menu->addMenu(QStringLiteral("SVN"));
    svnMenu->addAction(tr("Commit…"), this, [this] {
        if (!confirmUnsaved(tr("SVN Commit"), "SVN")) return;
        SvnActions::showChanges(this, access_, {path_}, SvnActions::ChangeAction::Commit, [this] {
            status_->setText(tr("Committed."));
            if (editor_->isBlameActive()) loadBlame();
        });
    });
    svnMenu->addAction(tr("Add"), this, [this] {
        if (!confirmUnsaved(tr("SVN Add"), "SVN")) return;
        SvnActions::addPaths(this, access_, {path_}, [this] { status_->setText(tr("Added to SVN.")); });
    });
    svnMenu->addAction(tr("Rollback…"), this, [this] {
        SvnActions::showChanges(this, access_, {path_}, SvnActions::ChangeAction::Revert, [this] {
            if (!editor_->document()->isModified()) reload();
            else status_->setText(tr("Rolled back on disk. Unsaved editor changes were kept."));
        });
    });
    svnMenu->addSeparator();
    svnMenu->addAction(tr("Show Diff"), this, [this] {
        if (editor_->document()->isModified()) {
            SvnActions::showEditorDiff(this, access_, path_, editor_->toPlainText(), encoding_);
        } else {
            SvnActions::showChanges(this, access_, {path_}, SvnActions::ChangeAction::Diff);
        }
    });
    svnMenu->addAction(tr("Show History"), this, [this] { SvnActions::showHistory(this, access_, path_); });
    auto *svnSelection = svnMenu->addAction(tr("Show History for Selection"), this, [this] {
        const auto [startLine, endLine] = editor_->selectedLineRange();
        SvnActions::showSelectionHistory(this, access_, path_, startLine, endLine);
    });
    svnSelection->setEnabled(editor_->textCursor().hasSelection() && !editor_->document()->isModified());

    auto *svnBlame = svnMenu->addAction(tr("Annotate with SVN Blame"), this, [this] { toggleBlame(Vcs::Svn); });
    svnBlame->setCheckable(true);
    svnBlame->setChecked(blame_ == Vcs::Svn && editor_->isBlameActive());
}

void SftpTextEditor::closeBlame() {
    ++blameRequestToken_;
    blame_.reset();
    editor_->clearBlameAnnotations();
    status_->setText(QString::fromLatin1(encoding_));
}

void SftpTextEditor::toggleBlame(Vcs vcs) {
    if (blame_ == vcs && editor_->isBlameActive()) {
        closeBlame();
        return;
    }
    ensureBlameShown(vcs);
}

void SftpTextEditor::ensureBlameShown(Vcs vcs) {
    if (blame_ == vcs && editor_->isBlameActive()) return;
    editor_->clearBlameAnnotations();
    blame_ = vcs;
    if (!loading_) loadBlame();
}

void SftpTextEditor::loadBlame() {
    if (!blame_ || access_ == nullptr || !access_->supportsVersionControl() || !access_->isAvailable()) {
        return;
    }
    const quint64 token = ++blameRequestToken_;
    if (blame_ == Vcs::Svn) {
        status_->setText(tr("Loading SVN Blame…"));
        SvnActions::fetchBlame(this, access_, path_, [this, token](const auto &lines, const QString &error) {
            if (token != blameRequestToken_) return;
            if (!error.isEmpty()) {
                status_->setText(QString::fromLatin1(encoding_));
                QMessageBox::warning(this, tr("SVN Blame"), error);
                return;
            }
            editor_->setBlameAnnotations(lines);
            status_->setText(tr("SVN Blame · %1").arg(QString::fromLatin1(encoding_)));
        });
        return;
    }
    status_->setText(tr("Loading Git Blame…"));
    const QByteArray workDir = GitClient::workingDirectoryForPath(path_, false);
    GitClient::resolveRepoRoot(
            access_, workDir, this,
            [this, token](const QByteArray &repoRoot, const QString &error) {
                if (token != blameRequestToken_) {
                    return;
                }
                if (!error.isEmpty()) {
                    status_->setText(QString::fromLatin1(encoding_));
                    QMessageBox::warning(this, tr("Git Blame"), error);
                    return;
                }
                const QString relPath = GitClient::relativePathInRepo(repoRoot, path_);
                if (relPath.isEmpty()) {
                    status_->setText(QString::fromLatin1(encoding_));
                    QMessageBox::warning(this, tr("Git Blame"), tr("File is outside the Git repository."));
                    return;
                }
                GitClient::fetchBlame(
                        access_, repoRoot, relPath, this,
                        [this, token](const QList<GitBlameLine> &lines, const QString &blameError) {
                            if (token != blameRequestToken_) {
                                return;
                            }
                            if (!blameError.isEmpty()) {
                                status_->setText(QString::fromLatin1(encoding_));
                                QMessageBox::warning(this, tr("Git Blame"), blameError);
                                return;
                            }
                            QList<PlainTextEditor::BlameAnnotation> annotations;
                            annotations.reserve(lines.size());
                            for (const GitBlameLine &line : lines) {
                                annotations.append({line.hash, line.shortHash, line.author, line.date,
                                                    line.dateTime, line.summary, line.uncommitted});
                            }
                            editor_->setBlameAnnotations(annotations);
                            status_->setText(tr("Git Blame · %1").arg(QString::fromLatin1(encoding_)));
                        });
            });
}

void SftpTextEditor::updateSaveButton() {
    save_->setEnabled(access_ != nullptr && !editor_->isReadOnly() && editor_->document()->isModified());
}

void SftpTextEditor::save() {
    if (!save_->isEnabled()) {
        return;
    }
    QString text;
    for (auto block = editor_->document()->begin(); block.isValid(); block = block.next()) {
        text += block.text();
        if (block.next().isValid()) {
            const auto *ending = dynamic_cast<const LineEnding *>(block.userData());
            text += ending ? ending->value : newline_;
        }
    }
    QStringEncoder encoder(encoding_, QStringConverter::Flag::Stateless);
    const QByteArray encoded = encoder(text);
    QStringDecoder decoder(encoding_, QStringConverter::Flag::Stateless | QStringConverter::Flag::ConvertInitialBom);
    if (encoder.hasError() || QString(decoder(encoded)) != text) {
        status_->setText(tr("Changes cannot be represented in %1.").arg(QString::fromLatin1(encoding_)));
        closeAfterSave_ = false;
        return;
    }
    const QByteArray contents = bom_ + encoded;
    if (contents.size() > maxEditorBytes_) {
        status_->setText(limitExceededText());
        closeAfterSave_ = false;
        return;
    }
    unconfirmedSave_ = false;
    saving_ = true;
    editor_->setReadOnly(true);
    updateSaveButton();
    status_->setText(tr("Saving…"));
    request_ = access_->writeFile(path_, contents);
}

void SftpTextEditor::reject() {
    if (saving_) return;
    if (editor_->document()->isModified()) {
        QMessageBox::StandardButtons buttons = QMessageBox::Discard | QMessageBox::Cancel;
        if (save_->isEnabled()) buttons |= QMessageBox::Save;
        const auto choice = QMessageBox::question(this, windowTitle().remove("[*]"), tr("Save changes before closing?"),
                                                  buttons, QMessageBox::Cancel);
        if (choice == QMessageBox::Save) {
            closeAfterSave_ = true;
            save();
            return;
        }
        if (choice != QMessageBox::Discard) return;
    }
    QDialog::reject();
}
