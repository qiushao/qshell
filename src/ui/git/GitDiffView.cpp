#include "GitDiffView.h"
#include "ui/InterfaceTheme.h"
#include "ui/session/CodeHighlighter.h"
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyleOptionSlider>
#include <QTextBlock>
#include <QTimer>
#include <QVBoxLayout>
#include <utility>

namespace GitInternal {

class DiffScrollBar : public QScrollBar {
public:
    explicit DiffScrollBar(QPlainTextEdit *pane) : QScrollBar(Qt::Vertical, pane), pane_(pane) {}

    void setChanges(const QList<GitDiffRow> &rows) {
        markers_.clear();
        rowCount_ = static_cast<int>(rows.size());
        for (int i = 0; i < rowCount_;) {
            const int start = i;
            const auto kind = rows.at(i).kind;
            while (i < rowCount_ && rows.at(i).kind == kind) ++i;
            if (kind == GitDiffRow::Kind::Added)
                markers_.append({start, i, QColor(35, 164, 87)});
            else if (kind == GitDiffRow::Kind::Deleted)
                markers_.append({start, i, QColor(225, 74, 78)});
            else if (kind == GitDiffRow::Kind::Modified)
                markers_.append({start, i, QColor(48, 134, 228)});
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent *event) override {
        QScrollBar::paintEvent(event);
        if (markers_.isEmpty()) return;

        QStyleOptionSlider option;
        initStyleOption(&option);
        const QRect groove = style()->subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarGroove, this);
        if (groove.height() < 3) return;
        qreal scale = static_cast<qreal>(groove.height()) / rowCount_;
        int offset = groove.top();
        if (maximum() == 0) {
            const QRect firstLine = pane_->cursorRect(QTextCursor(pane_->document()->begin()));
            scale = firstLine.height();
            offset = firstLine.top();
        }
        QPainter painter(this);
        painter.setClipRect(groove);
        for (const auto &marker : std::as_const(markers_)) {
            const int top = qBound(groove.top(), offset + qRound(marker.start * scale), groove.bottom() - 2);
            const int height = qMax(3, offset + qRound(marker.end * scale) - top);
            painter.fillRect(groove.left(), top, (groove.width() + 1) / 2, height, marker.color);
        }
    }

private:
    struct Marker {
        int start;
        int end;
        QColor color;
    };
    QPlainTextEdit *pane_;
    QList<Marker> markers_;
    int rowCount_ = 0;
};

class DiffPane : public QPlainTextEdit {
public:
    explicit DiffPane(QWidget *parent = nullptr)
        : QPlainTextEdit(parent), gutter_(new QWidget(this)) {
        setReadOnly(true);
        setLineWrapMode(QPlainTextEdit::NoWrap);
        setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        setTabStopDistance(QFontMetricsF(font(), this).horizontalAdvance(QLatin1Char(' ')) * 4);
        gutter_->installEventFilter(this);
        connect(this, &QPlainTextEdit::blockCountChanged, this, [this]() { updateGutter(); });
        connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &rect, int dy) {
            if (dy != 0) {
                gutter_->scroll(0, dy);
            } else {
                gutter_->update(0, rect.y(), gutter_->width(), rect.height());
            }
            if (rect.contains(viewport()->rect())) {
                updateGutter();
            }
        });
        updateGutter();
    }

    void setContent(const QString &text, QList<int> numbers, const QMap<int, EditorLanguage> &languages, bool dark) {
        delete highlighter_;
        setPlainText(text);
        highlighter_ = new CodeHighlighter(document(), languages, dark);
        lineNumbers_ = std::move(numbers);
        maxLineNumber_ = 0;
        for (const int num : lineNumbers_) {
            if (num > maxLineNumber_) {
                maxLineNumber_ = num;
            }
        }
        updateGutter();
    }

    void setDarkTheme(bool dark) {
        if (highlighter_) highlighter_->setDarkTheme(dark);
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QPlainTextEdit::resizeEvent(event);
        updateGutter();
    }

    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched != gutter_ || event->type() != QEvent::Paint) {
            return QPlainTextEdit::eventFilter(watched, event);
        }
        QPainter painter(gutter_);
        painter.fillRect(gutter_->rect(), palette().color(QPalette::AlternateBase));
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.setFont(font());
        auto block = firstVisibleBlock();
        qreal top = blockBoundingGeometry(block).translated(contentOffset()).top();
        while (block.isValid() && top < gutter_->height()) {
            const qreal height = blockBoundingRect(block).height();
            const int index = block.blockNumber();
            if (block.isVisible() && top + height >= 0 && index >= 0 && index < lineNumbers_.size()) {
                const int number = lineNumbers_.at(index);
                if (number > 0) {
                    painter.drawText(0, qRound(top), gutter_->width() - 6, fontMetrics().height(),
                                     Qt::AlignRight, QString::number(number));
                }
            }
            top += height;
            block = block.next();
        }
        return true;
    }

private:
    void updateGutter() {
        const int digits = qMax(2, static_cast<int>(QString::number(qMax(1, maxLineNumber_)).size()));
        const int width = 12 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * digits;
        if (viewportMargins().left() != width) {
            setViewportMargins(width, 0, 0, 0);
        }
        gutter_->setGeometry(contentsRect().left(), viewport()->geometry().top(), width, viewport()->height());
        gutter_->update();
    }

    QWidget *gutter_;
    CodeHighlighter *highlighter_ = nullptr;
    QList<int> lineNumbers_;
    int maxLineNumber_ = 0;
};

} // namespace GitInternal

namespace {

struct InlineDiffSpan {
    qsizetype leftStart = 0;
    qsizetype leftLength = 0;
    qsizetype rightStart = 0;
    qsizetype rightLength = 0;
};

InlineDiffSpan computeInlineSpan(const QString &left, const QString &right) {
    qsizetype prefix = 0;
    const qsizetype minLen = qMin(left.size(), right.size());
    while (prefix < minLen && left.at(prefix) == right.at(prefix)) {
        ++prefix;
    }
    qsizetype suffix = 0;
    while (suffix < (minLen - prefix) &&
           left.at(left.size() - 1 - suffix) == right.at(right.size() - 1 - suffix)) {
        ++suffix;
    }
    return {prefix, left.size() - prefix - suffix, prefix, right.size() - prefix - suffix};
}

QTextEdit::ExtraSelection makeLineSelection(const QTextBlock &block, const QColor &background,
                                            const QColor &foreground = {}) {
    QTextEdit::ExtraSelection sel;
    sel.format.setBackground(background);
    if (foreground.isValid()) {
        sel.format.setForeground(foreground);
    }
    sel.format.setProperty(QTextFormat::FullWidthSelection, true);
    sel.cursor = QTextCursor(block);
    sel.cursor.clearSelection();
    return sel;
}

QTextEdit::ExtraSelection makeSpanSelection(const QTextBlock &block, qsizetype start, qsizetype length,
                                            const QColor &background) {
    QTextEdit::ExtraSelection sel;
    sel.format.setBackground(background);
    sel.cursor = QTextCursor(block);
    sel.cursor.setPosition(block.position() + static_cast<int>(start));
    sel.cursor.setPosition(block.position() + static_cast<int>(start + length), QTextCursor::KeepAnchor);
    return sel;
}

} // namespace

GitDiffView::GitDiffView(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto *toolbar = new QHBoxLayout;
    toolbar->setContentsMargins(0, 0, 0, 0);
    toolbar->setSpacing(8);
    summaryLabel_ = new QLabel(this);
    toolbar->addWidget(summaryLabel_, 1);
    prevButton_ = new QPushButton(tr("Previous Change"), this);
    prevButton_->setAutoDefault(false);
    nextButton_ = new QPushButton(tr("Next Change"), this);
    nextButton_->setAutoDefault(false);
    toolbar->addWidget(prevButton_);
    toolbar->addWidget(nextButton_);
    layout->addLayout(toolbar);

    stack_ = new QStackedWidget(this);
    messageLabel_ = new QLabel(this);
    messageLabel_->setTextFormat(Qt::PlainText);
    messageLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    messageLabel_->setAlignment(Qt::AlignCenter);
    messageLabel_->setWordWrap(true);
    stack_->addWidget(messageLabel_);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    auto makeSide = [this](QLabel *&header, GitInternal::DiffPane *&pane) {
        auto *container = new QWidget(this);
        auto *sideLayout = new QVBoxLayout(container);
        sideLayout->setContentsMargins(0, 0, 0, 0);
        sideLayout->setSpacing(4);
        header = new QLabel(container);
        header->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        header->setTextInteractionFlags(Qt::TextSelectableByMouse);
        sideLayout->addWidget(header);
        pane = new GitInternal::DiffPane(container);
        sideLayout->addWidget(pane, 1);
        return container;
    };
    splitter->addWidget(makeSide(leftHeader_, leftPane_));
    splitter->addWidget(makeSide(rightHeader_, rightPane_));
    changeBar_ = new GitInternal::DiffScrollBar(rightPane_);
    rightPane_->setVerticalScrollBar(changeBar_);
    rightPane_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    stack_->addWidget(splitter);
    layout->addWidget(stack_, 1);

    auto syncScroll = [this](QScrollBar *source, QScrollBar *target) {
        connect(source, &QScrollBar::valueChanged, this, [this, target](int value) {
            if (syncingScroll_) {
                return;
            }
            syncingScroll_ = true;
            target->setValue(value);
            syncingScroll_ = false;
        });
    };
    syncScroll(leftPane_->verticalScrollBar(), rightPane_->verticalScrollBar());
    syncScroll(rightPane_->verticalScrollBar(), leftPane_->verticalScrollBar());
    syncScroll(leftPane_->horizontalScrollBar(), rightPane_->horizontalScrollBar());
    syncScroll(rightPane_->horizontalScrollBar(), leftPane_->horizontalScrollBar());

    connect(prevButton_, &QPushButton::clicked, this, [this]() { navigateChange(-1); });
    connect(nextButton_, &QPushButton::clicked, this, [this]() { navigateChange(1); });
    new QShortcut(Qt::SHIFT | Qt::Key_F7, this, [this]() { navigateChange(-1); }, Qt::WidgetWithChildrenShortcut);
    new QShortcut(Qt::Key_F7, this, [this]() { navigateChange(1); }, Qt::WidgetWithChildrenShortcut);

    InterfaceTheme::bind(this, [this](bool dark) {
        darkTheme_ = dark;
        leftPane_->setDarkTheme(dark);
        rightPane_->setDarkTheme(dark);
        applyHighlights();
    });
    updateNavigationState();
}

void GitDiffView::setLoading(const QString &message) {
    setMessage(message.isEmpty() ? tr("Loading diff…") : message);
}

void GitDiffView::setMessage(const QString &message) {
    document_ = {};
    changeStarts_.clear();
    currentChange_ = -1;
    summaryLabel_->clear();
    messageLabel_->setText(message);
    stack_->setCurrentWidget(messageLabel_);
    updateNavigationState();
}

void GitDiffView::setDocument(const GitDiffDocument &document) {
    document_ = document;
    changeStarts_.clear();
    currentChange_ = -1;

    if (document_.binary || document_.rows.isEmpty()) {
        const QString notice = document_.notice.isEmpty() ? tr("No differences.") : document_.notice;
        setMessage(notice);
        return;
    }

    leftHeader_->setText(document_.leftTitle);
    leftHeader_->setToolTip(document_.leftTitle);
    rightHeader_->setText(document_.rightTitle);
    rightHeader_->setToolTip(document_.rightTitle);

    QStringList leftLines;
    QStringList rightLines;
    QList<int> leftNums;
    QList<int> rightNums;
    leftLines.reserve(document_.rows.size());
    rightLines.reserve(document_.rows.size());
    leftNums.reserve(document_.rows.size());
    rightNums.reserve(document_.rows.size());

    QMap<int, EditorLanguage> languages;
    EditorLanguage language = EditorLanguage::PlainText;
    bool inChangeBlock = false;
    for (int i = 0; i < document_.rows.size(); ++i) {
        const GitDiffRow &row = document_.rows.at(i);
        leftLines.append(row.leftText);
        rightLines.append(row.rightText);
        leftNums.append(row.leftLine);
        rightNums.append(row.rightLine);
        const auto file = document_.filePaths.constFind(i);
        if (file != document_.filePaths.cend()) {
            QString firstLine;
            if (row.rightLine == 1) firstLine = row.rightText;
            else if (row.leftLine == 1) firstLine = row.leftText;
            language = detectEditorLanguage(file.value(), firstLine);
        }
        // Headers and SVN property metadata also separate multiline syntax states.
        const auto rowLanguage = row.leftLine || row.rightLine ? language : EditorLanguage::PlainText;
        if (languages.isEmpty() || languages.last() != rowLanguage) languages.insert(i, rowLanguage);
        const bool isChange = row.kind == GitDiffRow::Kind::Added ||
                              row.kind == GitDiffRow::Kind::Deleted ||
                              row.kind == GitDiffRow::Kind::Modified;
        if (isChange && !inChangeBlock) {
            changeStarts_.append(i);
        }
        inChangeBlock = isChange;
    }

    leftPane_->setContent(leftLines.join(QLatin1Char('\n')), std::move(leftNums), languages, darkTheme_);
    rightPane_->setContent(rightLines.join(QLatin1Char('\n')), std::move(rightNums), languages, darkTheme_);
    changeBar_->setChanges(document_.rows);

    stack_->setCurrentIndex(1);
    applyHighlights();
    if (!changeStarts_.isEmpty()) {
        currentChange_ = 0;
        // Dialogs can load a diff before the splitter has its final viewport size.
        QTimer::singleShot(0, this, [this] {
            if (currentChange_ == 0) scrollToRow(changeStarts_.first());
        });
    }
    updateNavigationState();
}

void GitDiffView::navigateChange(int delta) {
    if (changeStarts_.isEmpty()) {
        return;
    }
    const int count = static_cast<int>(changeStarts_.size());
    if (currentChange_ < 0) {
        currentChange_ = delta >= 0 ? 0 : count - 1;
    } else {
        currentChange_ = (currentChange_ + delta + count) % count;
    }
    scrollToRow(changeStarts_.at(currentChange_));
    updateNavigationState();
}

void GitDiffView::scrollToRow(int row) {
    const QTextBlock leftBlock = leftPane_->document()->findBlockByNumber(row);
    const QTextBlock rightBlock = rightPane_->document()->findBlockByNumber(row);
    if (!leftBlock.isValid() || !rightBlock.isValid()) {
        return;
    }
    leftPane_->setTextCursor(QTextCursor(leftBlock));
    rightPane_->setTextCursor(QTextCursor(rightBlock));
    leftPane_->centerCursor();
    rightPane_->centerCursor();
}

void GitDiffView::updateNavigationState() {
    const bool hasChanges = !changeStarts_.isEmpty();
    prevButton_->setEnabled(hasChanges);
    nextButton_->setEnabled(hasChanges);
    if (document_.rows.isEmpty()) {
        summaryLabel_->clear();
        return;
    }
    if (hasChanges) {
        summaryLabel_->setText(tr("+%1 / -%2 · Change %3 of %4")
                                       .arg(document_.addedLines)
                                       .arg(document_.deletedLines)
                                       .arg(currentChange_ + 1)
                                       .arg(changeStarts_.size()));
    } else {
        summaryLabel_->setText(tr("No differences."));
    }
}

void GitDiffView::applyHighlights() {
    if (document_.rows.isEmpty()) {
        return;
    }
    const QColor delBg = darkTheme_ ? QColor(88, 36, 40) : QColor(255, 232, 234);
    const QColor addBg = darkTheme_ ? QColor(30, 74, 46) : QColor(227, 249, 233);
    const QColor modLeftBg = darkTheme_ ? QColor(78, 52, 34) : QColor(254, 240, 224);
    const QColor modRightBg = darkTheme_ ? QColor(34, 62, 86) : QColor(226, 240, 255);
    const QColor modLeftInline = darkTheme_ ? QColor(138, 86, 42) : QColor(252, 210, 168);
    const QColor modRightInline = darkTheme_ ? QColor(52, 102, 148) : QColor(180, 214, 252);
    const QColor fillerBg = darkTheme_ ? QColor(34, 39, 49) : QColor(240, 243, 247);
    const QColor hunkBg = darkTheme_ ? QColor(42, 50, 66) : QColor(232, 238, 248);
    const QColor hunkFg = darkTheme_ ? QColor(156, 180, 220) : QColor(70, 96, 140);

    QList<QTextEdit::ExtraSelection> leftSelections;
    QList<QTextEdit::ExtraSelection> rightSelections;

    QTextBlock leftBlock = leftPane_->document()->begin();
    QTextBlock rightBlock = rightPane_->document()->begin();
    for (int i = 0; i < document_.rows.size() && leftBlock.isValid() && rightBlock.isValid();
         ++i, leftBlock = leftBlock.next(), rightBlock = rightBlock.next()) {
        const GitDiffRow &row = document_.rows.at(i);
        switch (row.kind) {
        case GitDiffRow::Kind::Context:
            break;
        case GitDiffRow::Kind::Deleted:
            leftSelections.append(makeLineSelection(leftBlock, delBg));
            rightSelections.append(makeLineSelection(rightBlock, fillerBg));
            break;
        case GitDiffRow::Kind::Added:
            leftSelections.append(makeLineSelection(leftBlock, fillerBg));
            rightSelections.append(makeLineSelection(rightBlock, addBg));
            break;
        case GitDiffRow::Kind::Modified: {
            leftSelections.append(makeLineSelection(leftBlock, modLeftBg));
            rightSelections.append(makeLineSelection(rightBlock, modRightBg));
            const InlineDiffSpan span = computeInlineSpan(row.leftText, row.rightText);
            if (span.leftLength > 0 && span.leftLength < row.leftText.size()) {
                leftSelections.append(makeSpanSelection(leftBlock, span.leftStart, span.leftLength, modLeftInline));
            }
            if (span.rightLength > 0 && span.rightLength < row.rightText.size()) {
                rightSelections.append(makeSpanSelection(rightBlock, span.rightStart, span.rightLength, modRightInline));
            }
            break;
        }
        case GitDiffRow::Kind::HunkHeader:
            leftSelections.append(makeLineSelection(leftBlock, hunkBg, hunkFg));
            rightSelections.append(makeLineSelection(rightBlock, hunkBg, hunkFg));
            break;
        }
    }
    leftPane_->setExtraSelections(leftSelections);
    rightPane_->setExtraSelections(rightSelections);
}
