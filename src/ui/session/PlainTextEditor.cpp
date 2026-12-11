#include "PlainTextEditor.h"
#include "EditorFunctionDialog.h"
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QFontInfo>
#include <QMenu>
#include <QPainter>
#include <QRegularExpression>
#include <QScopedPointer>
#include <QShortcut>
#include <QTextBlock>
#include <QWheelEvent>

PlainTextEditor::PlainTextEditor(QWidget *parent) : QPlainTextEdit(parent), lineNumberArea_(new QWidget(this)) {
    new QShortcut(Qt::ALT | Qt::Key_Up, this, [this] { moveLines(true); }, Qt::WidgetShortcut);
    new QShortcut(Qt::ALT | Qt::Key_Down, this, [this] { moveLines(false); }, Qt::WidgetShortcut);
    new QShortcut(Qt::CTRL | Qt::Key_D, this, [this] { deleteLines(); }, Qt::WidgetShortcut);
    new QShortcut(Qt::CTRL | Qt::Key_Slash, this, [this] { toggleLineComment(); }, Qt::WidgetShortcut);
    new QShortcut(Qt::CTRL | Qt::Key_O, this, [this] {
        auto *dialog = new EditorFunctionDialog(this, language_);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->open();
    }, Qt::WidgetShortcut);
    lineNumberArea_->setObjectName("lineNumberArea");
    lineNumberArea_->installEventFilter(this);
    connect(this, &QPlainTextEdit::blockCountChanged, this, [this] { updateLineNumberArea(); });
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &rect, int dy) {
        if (dy != 0) lineNumberArea_->scroll(0, dy);
        else
            lineNumberArea_->update(0, rect.y(), lineNumberArea_->width(), rect.height());
        if (rect.contains(viewport()->rect())) updateLineNumberArea();
    });
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, &PlainTextEditor::highlightCurrentLine);
    updateFontMetrics();
    highlightCurrentLine();
}

EditorLanguage PlainTextEditor::detectLanguage(const QString &path) {
    const auto extension = QFileInfo(path).suffix();
    const auto suffix = extension.toLower();
    static const QRegularExpression shellName(R"(^(?:sh|bash|zsh|ksh|bashrc|zshrc|profile|bash_profile)$)");
    static const QRegularExpression shellHeader(R"(^#!.*\b(?:sh|bash|dash|ash|ksh|zsh)\b)");
    static const QRegularExpression cppSuffix(R"(^(?:h|cc|hh|cpp|hpp|cxx|hxx)$)");
    static const QRegularExpression xmlSuffix(R"(^(?:xml|xsd|xsl|xslt|svg|plist)$)");
    static const QRegularExpression xmlHeader(R"(^\s*<\?xml\b)");
    if (suffix == u"ini")
        language_ = EditorLanguage::Ini;
    else if (suffix == u"json")
        language_ = EditorLanguage::Json;
    else if (xmlSuffix.match(suffix).hasMatch() || xmlHeader.match(document()->begin().text()).hasMatch())
        language_ = EditorLanguage::Xml;
    else if (shellName.match(suffix).hasMatch() || shellHeader.match(document()->begin().text()).hasMatch())
        language_ = EditorLanguage::Shell;
    else if (extension == u"C" || cppSuffix.match(suffix).hasMatch())
        language_ = EditorLanguage::Cpp;
    else if (suffix == u"c")
        language_ = EditorLanguage::C;
    else if (suffix == u"java")
        language_ = EditorLanguage::Java;
    else if (suffix == u"js" || suffix == u"mjs" || suffix == u"cjs")
        language_ = EditorLanguage::JavaScript;
    else
        language_ = EditorLanguage::PlainText;
    return language_;
}

namespace {
QTextBlock lastSelectedBlock(const QTextCursor &cursor) {
    // A selection ending at the start of the next line excludes that line.
    return cursor.document()->findBlock(cursor.selectionEnd() - (cursor.hasSelection() ? 1 : 0));
}
}

void PlainTextEditor::moveLines(bool up) {
    if (isReadOnly()) return;
    const auto selection = textCursor();
    const int anchor = selection.anchor();
    const int position = selection.position();
    const auto first = document()->findBlock(selection.selectionStart());
    const auto last = lastSelectedBlock(selection);
    const auto neighbor = up ? first.previous() : last.next();
    if (!neighbor.isValid()) return;

    const int offset = up ? -neighbor.length() : neighbor.length();
    const auto neighborText = neighbor.text();
    // Replace only block contents so mixed line endings stay attached to their separators.
    QTextCursor edit(neighbor);
    edit.beginEditBlock();
    const auto end = up ? last : first;
    for (auto block = neighbor;;) {
        const auto next = up ? block.next() : block.previous();
        edit.setPosition(block.position());
        edit.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        edit.insertText(block == end ? neighborText : next.text());
        if (block == end) break;
        block = next;
    }
    edit.endEditBlock();

    const int eof = document()->characterCount() - 1;
    edit.setPosition(qMin(anchor + offset, eof));
    edit.setPosition(qMin(position + offset, eof), QTextCursor::KeepAnchor);
    setTextCursor(edit);
}

void PlainTextEditor::deleteLines() {
    if (isReadOnly()) {
        return;
    }
    const auto selection = textCursor();
    const int column = selection.positionInBlock();
    const auto first = document()->findBlock(selection.selectionStart());
    const auto last = lastSelectedBlock(selection);
    const int start = !last.next().isValid() && first.previous().isValid() ? first.position() - 1 : first.position();
    const int end = last.next().isValid() ? last.next().position() : last.position() + last.length() - 1;
    if (start == end) {
        return;
    }

    QTextCursor edit(document());
    edit.setPosition(start);
    edit.setPosition(end, QTextCursor::KeepAnchor);
    edit.removeSelectedText();
    const auto block = edit.block();
    edit.setPosition(block.position() + qMin(column, block.length() - 1));
    setTextCursor(edit);
}

void PlainTextEditor::toggleLineComment() {
    if (isReadOnly() || language_ == EditorLanguage::PlainText ||
        language_ == EditorLanguage::Ini || language_ == EditorLanguage::Json ||
        language_ == EditorLanguage::Xml) return;
    const auto marker = language_ == EditorLanguage::Shell ? QStringLiteral("#") : QStringLiteral("//");
    auto selection = textCursor();
    const auto first = document()->findBlock(selection.selectionStart());
    const auto last = lastSelectedBlock(selection);
    QList<int> starts;
    bool uncomment = true;
    for (auto block = first; block.isValid(); block = block.next()) {
        const auto line = block.text();
        int indent = 0;
        while (indent < line.size() && line[indent].isSpace()) ++indent;
        const bool shebang = language_ == EditorLanguage::Shell && block.blockNumber() == 0 && line.startsWith(u"#!");
        if (!shebang && (indent < line.size() || first == last)) {
            starts.append(block.position() + indent);
            if (!QStringView(line).sliced(indent).startsWith(marker)) uncomment = false;
        }
        if (block == last) break;
    }
    QTextCursor edit = selection;
    edit.beginEditBlock();
    for (auto it = starts.crbegin(); it != starts.crend(); ++it) {
        edit.setPosition(*it);
        if (uncomment) {
            int end = *it + static_cast<int>(marker.size());
            if (document()->characterAt(end) == u' ') ++end;
            edit.setPosition(end, QTextCursor::KeepAnchor);
            edit.removeSelectedText();
        } else {
            edit.insertText(marker + u' ');
        }
    }
    edit.endEditBlock();
    setTextCursor(selection);
}

void PlainTextEditor::resizeEvent(QResizeEvent *event) {
    QPlainTextEdit::resizeEvent(event);
    updateLineNumberArea();
}

void PlainTextEditor::changeEvent(QEvent *event) {
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::FontChange) updateFontMetrics();
}

void PlainTextEditor::wheelEvent(QWheelEvent *event) {
    if (!event->modifiers().testFlag(Qt::ControlModifier)) {
        QPlainTextEdit::wheelEvent(event);
        return;
    }
    const int delta = event->angleDelta().y();
    if (delta != 0) {
        auto textFont = font();
        const qreal size = textFont.pointSizeF() > 0 ? textFont.pointSizeF() : fontInfo().pointSizeF();
        textFont.setPointSizeF(qMax(2.0, size + delta / 120.0));
        setFont(textFont);
    }
    event->accept();
}

void PlainTextEditor::contextMenuEvent(QContextMenuEvent *event) {
    const QScopedPointer<QMenu> menu(createStandardContextMenu());
    menu->addSeparator();
    auto *showLineNumbers = menu->addAction(tr("Show line numbers"));
    showLineNumbers->setCheckable(true);
    showLineNumbers->setChecked(lineNumbersVisible_);
    connect(showLineNumbers, &QAction::toggled, this, [this](bool checked) {
        lineNumbersVisible_ = checked;
        updateLineNumberArea();
    });
    menu->exec(event->globalPos());
}

bool PlainTextEditor::eventFilter(QObject *watched, QEvent *event) {
    if (watched != lineNumberArea_ || event->type() != QEvent::Paint) return QPlainTextEdit::eventFilter(watched, event);
    QPainter painter(lineNumberArea_);
    painter.fillRect(lineNumberArea_->rect(), palette().color(QPalette::AlternateBase));
    painter.setPen(palette().color(QPalette::PlaceholderText));
    painter.setFont(font());
    auto block = firstVisibleBlock();
    qreal top = blockBoundingGeometry(block).translated(contentOffset()).top();
    while (block.isValid() && top < lineNumberArea_->height()) {
        const qreal height = blockBoundingRect(block).height();
        if (block.isVisible() && top + height >= 0) {
            painter.drawText(0, qRound(top), lineNumberArea_->width() - 6, fontMetrics().height(), Qt::AlignRight, QString::number(block.blockNumber() + 1));
        }
        top += height;
        block = block.next();
    }
    return true;
}

void PlainTextEditor::highlightCurrentLine() {
    QTextEdit::ExtraSelection selection;
    selection.format.setBackground(palette().color(QPalette::AlternateBase));
    selection.format.setProperty(QTextFormat::FullWidthSelection, true);
    selection.cursor = textCursor();
    selection.cursor.clearSelection();
    setExtraSelections({selection});
}

void PlainTextEditor::updateFontMetrics() {
    setTabStopDistance(QFontMetricsF(font(), this).horizontalAdvance(QLatin1Char(' ')) * 4);
    updateLineNumberArea();
}

void PlainTextEditor::updateLineNumberArea() {
    const int width = lineNumbersVisible_ ? 12 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * static_cast<int>(QString::number(blockCount()).size()) : 0;
    if (viewportMargins().left() != width) setViewportMargins(width, 0, 0, 0);
    lineNumberArea_->setGeometry(contentsRect().left(), viewport()->geometry().top(), width, viewport()->height());
    lineNumberArea_->setVisible(lineNumbersVisible_);
    lineNumberArea_->update();
}
