#include "SftpTextEditor.h"
#include "ui/DialogLayout.h"
#include "ui/InterfaceTheme.h"
#include "EditorFindDialog.h"
#include "PlainTextEditor.h"
#include "ui/terminal/SSHTerminal.h"
#include <QApplication>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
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
    CodeHighlighter(QTextDocument *document, EditorLanguage language) : QSyntaxHighlighter(document) {
        if (language == EditorLanguage::PlainText) return;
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
        if (tokens_.pattern().isEmpty()) return;
        static const QColor colors[] = {QColor(94, 143, 100), QColor(181, 107, 50),
                                        QColor(108, 113, 196), QColor(38, 139, 155)};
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
    QRegularExpression tokens_;
};

// Only mixed-ending files need per-line metadata. New lines use the first ending in the file.
struct LineEnding : QTextBlockUserData {
    explicit LineEnding(QString value) : value(std::move(value)) {}
    QString value;
};
}// namespace

void SftpTextEditor::openFile(SSHTerminal *terminal, const QByteArray &path) {
    if (terminal == nullptr) {
        return;
    }
    openFile(terminal->remoteFileAccess(), path);
}

void SftpTextEditor::openFile(RemoteFileAccess *access, const QByteArray &path) {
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
            return;
        }
    }
    (new SftpTextEditor(access, path))->show();
}

SftpTextEditor::SftpTextEditor(RemoteFileAccess *access, const QByteArray &path)
    : QDialog(nullptr, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                       Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint),
      access_(access),
      sessionIdentity_(access != nullptr ? access->sessionIdentity() : nullptr),
      path_(path),
      maxEditorBytes_(access != nullptr ? access->maxEditorBytes() : SSHTerminal::maxEditorBytes) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(QString::fromUtf8(path) + QStringLiteral("[*]"));
    resize(800, 560);
    auto *layout = DialogLayout::body(this, QMargins());
    editor_ = new PlainTextEditor(this);
    editor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    editor_->setReadOnly(true);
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
        }
    } else if (loadText(data)) {
        editor_->setReadOnly(!writable);
        if (!writable) {
            setWindowTitle(tr("%1 (Read-only)").arg(QString::fromUtf8(path_)));
        }
        status_->setText(QString::fromLatin1(encoding_));
    } else {
        status_->setText(tr("Binary file or unsupported text encoding."));
    }
    closeAfterSave_ = false;
    updateSaveButton();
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
