#include "PlainTextEditor.h"
#include <QContextMenuEvent>
#include <QFontInfo>
#include <QMenu>
#include <QPainter>
#include <QScopedPointer>
#include <QTextBlock>
#include <QWheelEvent>

PlainTextEditor::PlainTextEditor(QWidget *parent) : QPlainTextEdit(parent), lineNumberArea_(new QWidget(this)) {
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
    updateLineNumberArea();
    highlightCurrentLine();
}

void PlainTextEditor::resizeEvent(QResizeEvent *event) {
    QPlainTextEdit::resizeEvent(event);
    updateLineNumberArea();
}

void PlainTextEditor::changeEvent(QEvent *event) {
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::FontChange) updateLineNumberArea();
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

void PlainTextEditor::updateLineNumberArea() {
    const int width = lineNumbersVisible_ ? 12 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * static_cast<int>(QString::number(blockCount()).size()) : 0;
    if (viewportMargins().left() != width) setViewportMargins(width, 0, 0, 0);
    lineNumberArea_->setGeometry(contentsRect().left(), viewport()->geometry().top(), width, viewport()->height());
    lineNumberArea_->setVisible(lineNumbersVisible_);
    lineNumberArea_->update();
}
