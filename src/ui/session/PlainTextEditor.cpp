#include "PlainTextEditor.h"
#include "EditorFunctionDialog.h"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QFontInfo>
#include <QHelpEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QScopedPointer>
#include <QShortcut>
#include <QTextBlock>
#include <QToolTip>
#include <QWheelEvent>
#include <utility>

PlainTextEditor::PlainTextEditor(QWidget *parent)
    : QPlainTextEdit(parent), lineNumberArea_(new QWidget(this)), blameArea_(new QWidget(this)) {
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
    blameArea_->setObjectName("blameArea");
    blameArea_->setMouseTracking(true);
    blameArea_->hide();
    blameArea_->installEventFilter(this);
    connect(this, &QPlainTextEdit::blockCountChanged, this, [this] { updateLineNumberArea(); });
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &rect, int dy) {
        if (dy != 0) {
            lineNumberArea_->scroll(0, dy);
            if (blameVisible_) {
                blameArea_->scroll(0, dy);
            }
        } else {
            lineNumberArea_->update(0, rect.y(), lineNumberArea_->width(), rect.height());
            if (blameVisible_) {
                blameArea_->update(0, rect.y(), blameArea_->width(), rect.height());
            }
        }
        if (rect.contains(viewport()->rect())) {
            updateLineNumberArea();
        }
    });
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, &PlainTextEditor::highlightCurrentLine);
    updateFontMetrics();
    highlightCurrentLine();
}

void PlainTextEditor::setContextMenuExtender(std::function<void(QMenu *)> extender) {
    contextMenuExtender_ = std::move(extender);
}

void PlainTextEditor::setBlameAnnotations(const QList<BlameAnnotation> &annotations) {
    blameAnnotations_ = annotations;
    blameVisible_ = true;
    hoveredBlameHash_.clear();
    updateLineNumberArea();
}

void PlainTextEditor::clearBlameAnnotations() {
    blameAnnotations_.clear();
    blameVisible_ = false;
    hoveredBlameHash_.clear();
    updateLineNumberArea();
}

std::pair<int, int> PlainTextEditor::selectedLineRange() const {
    const QTextCursor cursor = textCursor();
    const int startLine = document()->findBlock(cursor.selectionStart()).blockNumber() + 1;
    const int endPos = cursor.hasSelection() ? cursor.selectionEnd() - 1 : cursor.position();
    const int endLine = document()->findBlock(qMax(cursor.selectionStart(), endPos)).blockNumber() + 1;
    return {startLine, qMax(startLine, endLine)};
}

EditorLanguage PlainTextEditor::detectLanguage(const QString &path) {
    const QFileInfo file(path);
    const auto name = file.fileName().toLower();
    const auto extension = file.suffix();
    const auto suffix = extension.toLower();
    static const QRegularExpression shellName(R"(^(?:sh|bash|zsh|ksh|bashrc|zshrc|profile|bash_profile)$)");
    static const QRegularExpression shellHeader(R"(^#!.*\b(?:sh|bash|dash|ash|ksh|zsh)\b)");
    static const QRegularExpression cppSuffix(R"(^(?:h|cc|hh|cpp|hpp|cxx|hxx)$)");
    static const QRegularExpression xmlSuffix(R"(^(?:xml|xsd|xsl|xslt|svg|plist)$)");
    static const QRegularExpression xmlHeader(R"(^\s*<\?xml\b)");
    if (name == u"cmakelists.txt")
        language_ = EditorLanguage::CMake;
    else if (name == u"makefile" || name == u"android.mk")
        language_ = EditorLanguage::Makefile;
    else if (name == u"android.bp")
        language_ = EditorLanguage::Blueprint;
    else if (suffix == u"ini")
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
    const bool hashComment = language_ == EditorLanguage::Shell || language_ == EditorLanguage::CMake ||
                             language_ == EditorLanguage::Makefile;
    const auto marker = hashComment ? QStringLiteral("#") : QStringLiteral("//");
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
    if (contextMenuExtender_) {
        contextMenuExtender_(menu.data());
    }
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

int PlainTextEditor::blameLineAtY(int y) const {
    auto block = firstVisibleBlock();
    qreal top = blockBoundingGeometry(block).translated(contentOffset()).top();
    while (block.isValid() && top <= y) {
        const qreal height = blockBoundingRect(block).height();
        if (block.isVisible() && y >= top && y < top + height) {
            return block.blockNumber();
        }
        top += height;
        block = block.next();
    }
    return -1;
}

int PlainTextEditor::blameAreaWidth() const {
    if (!blameVisible_) {
        return 0;
    }
    const int charWidth = fontMetrics().horizontalAdvance(QLatin1Char('0'));
    return qBound(160, charWidth * 24 + 16, 260);
}

void PlainTextEditor::paintLineNumberArea() {
    QPainter painter(lineNumberArea_);
    painter.fillRect(lineNumberArea_->rect(), palette().color(QPalette::AlternateBase));
    painter.setPen(palette().color(QPalette::PlaceholderText));
    painter.setFont(font());
    auto block = firstVisibleBlock();
    qreal top = blockBoundingGeometry(block).translated(contentOffset()).top();
    while (block.isValid() && top < lineNumberArea_->height()) {
        const qreal height = blockBoundingRect(block).height();
        if (block.isVisible() && top + height >= 0) {
            painter.drawText(0, qRound(top), lineNumberArea_->width() - 6, fontMetrics().height(), Qt::AlignRight,
                             QString::number(block.blockNumber() + 1));
        }
        top += height;
        block = block.next();
    }
}

void PlainTextEditor::paintBlameArea() {
    QPainter painter(blameArea_);
    const QColor baseBg = palette().color(QPalette::AlternateBase);
    const QColor altBg = palette().color(QPalette::Base);
    const QColor hoverBg = palette().color(QPalette::Highlight);
    const QColor textMuted = palette().color(QPalette::PlaceholderText);
    const QColor textNormal = palette().color(QPalette::Text);
    const QColor borderColor = palette().color(QPalette::Midlight);
    painter.fillRect(blameArea_->rect(), baseBg);
    painter.setFont(font());

    auto block = firstVisibleBlock();
    const int firstVisibleNum = block.blockNumber();
    qreal top = blockBoundingGeometry(block).translated(contentOffset()).top();
    while (block.isValid() && top < blameArea_->height()) {
        const qreal height = blockBoundingRect(block).height();
        const int lineIdx = block.blockNumber();
        if (block.isVisible() && top + height >= 0) {
            const QRect rowRect(0, qRound(top), blameArea_->width() - 1, qRound(height));
            if (lineIdx >= 0 && lineIdx < blameAnnotations_.size()) {
                const BlameAnnotation &info = blameAnnotations_.at(lineIdx);
                const bool isHovered = !hoveredBlameHash_.isEmpty() && !info.uncommitted && info.hash == hoveredBlameHash_;
                if (isHovered) {
                    QColor tinted = hoverBg;
                    tinted.setAlpha(42);
                    painter.fillRect(rowRect, tinted);
                } else if (!info.uncommitted) {
                    const uint bucket = qHash(info.hash) % 2U;
                    if (bucket == 1U) {
                        QColor subtle = altBg;
                        subtle.setAlpha(95);
                        painter.fillRect(rowRect, subtle);
                    }
                }
                const bool sameAsPrevious = lineIdx > 0 && lineIdx < blameAnnotations_.size() &&
                                            blameAnnotations_.at(lineIdx - 1).hash == info.hash;
                if (!sameAsPrevious || lineIdx == firstVisibleNum) {
                    QString label;
                    if (info.uncommitted) {
                        label = info.author;
                    } else if (!info.date.isEmpty()) {
                        label = QStringLiteral("%1  %2").arg(info.date, info.author);
                    } else {
                        label = info.shortHash;
                    }
                    const QString elided = fontMetrics().elidedText(label, Qt::ElideRight, blameArea_->width() - 14);
                    painter.setPen(isHovered ? textNormal : textMuted);
                    painter.drawText(6, qRound(top), blameArea_->width() - 14, fontMetrics().height(),
                                     Qt::AlignLeft | Qt::AlignVCenter, elided);
                }
            }
        }
        top += height;
        block = block.next();
    }
    painter.setPen(borderColor);
    painter.drawLine(blameArea_->width() - 1, 0, blameArea_->width() - 1, blameArea_->height());
}

bool PlainTextEditor::eventFilter(QObject *watched, QEvent *event) {
    if (watched == lineNumberArea_ && event->type() == QEvent::Paint) {
        paintLineNumberArea();
        return true;
    }
    if (watched == blameArea_) {
        if (event->type() == QEvent::Paint) {
            paintBlameArea();
            return true;
        }
        if (event->type() == QEvent::MouseMove) {
            const auto *mouseEvent = dynamic_cast<QMouseEvent *>(event);
            if (mouseEvent == nullptr) {
                return true;
            }
            const int lineIdx = blameLineAtY(static_cast<int>(mouseEvent->position().y()));
            QString newHash;
            bool clickable = false;
            if (lineIdx >= 0 && lineIdx < blameAnnotations_.size()) {
                const BlameAnnotation &info = blameAnnotations_.at(lineIdx);
                if (!info.uncommitted && !info.hash.isEmpty()) {
                    newHash = info.hash;
                    clickable = true;
                }
            }
            blameArea_->setCursor(clickable ? Qt::PointingHandCursor : Qt::ArrowCursor);
            if (newHash != hoveredBlameHash_) {
                hoveredBlameHash_ = newHash;
                blameArea_->update();
            }
            return true;
        }
        if (event->type() == QEvent::Leave) {
            if (!hoveredBlameHash_.isEmpty()) {
                hoveredBlameHash_.clear();
                blameArea_->update();
            }
            blameArea_->unsetCursor();
            return true;
        }
        if (event->type() == QEvent::MouseButtonRelease) {
            const auto *mouseEvent = dynamic_cast<QMouseEvent *>(event);
            if (mouseEvent != nullptr && mouseEvent->button() == Qt::LeftButton) {
                const int lineIdx = blameLineAtY(static_cast<int>(mouseEvent->position().y()));
                if (lineIdx >= 0 && lineIdx < blameAnnotations_.size()) {
                    const BlameAnnotation &info = blameAnnotations_.at(lineIdx);
                    if (!info.uncommitted && !info.hash.isEmpty()) {
                        emit blameCommitActivated(info.hash);
                    }
                }
                return true;
            }
        }
        if (event->type() == QEvent::ToolTip) {
            const auto *helpEvent = dynamic_cast<QHelpEvent *>(event);
            if (helpEvent == nullptr) {
                return true;
            }
            const int lineIdx = blameLineAtY(helpEvent->pos().y());
            if (lineIdx >= 0 && lineIdx < blameAnnotations_.size()) {
                const BlameAnnotation &info = blameAnnotations_.at(lineIdx);
                QString tip;
                if (info.uncommitted) {
                    tip = info.author;
                } else {
                    tip = tr("Commit: %1\nAuthor: %2\nDate: %3\n%4\n\nClick to view commit")
                                  .arg(info.shortHash, info.author, info.dateTime, info.summary);
                }
                QToolTip::showText(helpEvent->globalPos(), tip, blameArea_);
            } else {
                QToolTip::hideText();
            }
            return true;
        }
        if (event->type() == QEvent::ContextMenu) {
            const auto *menuEvent = dynamic_cast<QContextMenuEvent *>(event);
            if (menuEvent == nullptr) {
                return true;
            }
            const int lineIdx = blameLineAtY(menuEvent->pos().y());
            QMenu menu(blameArea_);
            if (lineIdx >= 0 && lineIdx < blameAnnotations_.size()) {
                const BlameAnnotation info = blameAnnotations_.at(lineIdx);
                if (!info.uncommitted && !info.hash.isEmpty()) {
                    menu.addAction(tr("Show Commit"), this, [this, hash = info.hash]() {
                        emit blameCommitActivated(hash);
                    });
                    menu.addAction(tr("Copy Revision Number"), this, [hash = info.hash]() {
                        QApplication::clipboard()->setText(hash);
                    });
                    menu.addSeparator();
                }
            }
            menu.addAction(tr("Close Annotations"), this, [this]() { emit closeBlameRequested(); });
            menu.exec(menuEvent->globalPos());
            return true;
        }
    }
    return QPlainTextEdit::eventFilter(watched, event);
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
    const int blameWidth = blameAreaWidth();
    const int numberWidth = lineNumbersVisible_
                                    ? 12 + fontMetrics().horizontalAdvance(QLatin1Char('9')) *
                                                   static_cast<int>(QString::number(blockCount()).size())
                                    : 0;
    const int totalWidth = blameWidth + numberWidth;
    if (viewportMargins().left() != totalWidth) {
        setViewportMargins(totalWidth, 0, 0, 0);
    }
    blameArea_->setGeometry(contentsRect().left(), viewport()->geometry().top(), blameWidth, viewport()->height());
    blameArea_->setVisible(blameVisible_);
    if (blameVisible_) {
        blameArea_->update();
    }
    lineNumberArea_->setGeometry(contentsRect().left() + blameWidth, viewport()->geometry().top(), numberWidth,
                                 viewport()->height());
    lineNumberArea_->setVisible(lineNumbersVisible_);
    lineNumberArea_->update();
}
