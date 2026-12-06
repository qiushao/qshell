#include "EditorFindDialog.h"
#include "ui/DialogLayout.h"
#include <QGridLayout>
#include <QAbstractListModel>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QTextBlock>
#include <QVBoxLayout>

class EditorMatchList : public QAbstractListModel {
public:
    explicit EditorMatchList(QTextDocument *document, QObject *parent) : QAbstractListModel(parent), document_(document) {}

    struct Match { int start; int end; };
    [[nodiscard]] int rowCount(const QModelIndex &parent) const override { return parent.isValid() ? 0 : static_cast<int>(matches_.size()); }
    [[nodiscard]] Match at(int index) const { return matches_.at(index); }

    [[nodiscard]] QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || role != Qt::DisplayRole) return {};
        const auto match = at(index.row());
        const auto block = document_->findBlock(match.start);
        return QStringLiteral("%1   %2").arg(block.blockNumber() + 1).arg(block.text().trimmed());
    }

    void setMatches(QList<Match> matches) {
        beginResetModel();
        matches_ = std::move(matches);
        endResetModel();
    }

private:
    QTextDocument *document_;
    QList<Match> matches_;
};

namespace {
enum SearchMode { Normal, Extended, Regex };

QString decodeEscapes(const QString &text) {
    QString result;
    for (qsizetype i = 0; i < text.size(); ++i) {
        if (text[i] == u'\\' && i + 1 < text.size()) {
            switch (text[i + 1].unicode()) {
            case 'n': result += u'\n'; break;
            case 'r': result += u'\r'; break;
            case 't': result += u'\t'; break;
            case '0': result += QChar::Null; break;
            case '\\': result += u'\\'; break;
            default: result += text[i]; continue;
            }
            ++i;
        } else result += text[i];
    }
    return result;
}
}

EditorFindDialog::EditorFindDialog(QPlainTextEdit *editor)
    : QDialog(editor, Qt::Tool), editor_(editor) {
    setWindowTitle(tr("Find text"));
    auto *layout = DialogLayout::body(this);
    auto *form = DialogLayout::form();
    query_ = new QComboBox(this);
    query_->setEditable(true);
    query_->setInsertPolicy(QComboBox::NoInsert);
    query_->setMaxCount(100);
    form->addRow(tr("Find text"), query_);
    mode_ = new QComboBox(this);
    mode_->addItems({tr("Normal"), tr("Extended (escape sequences)"), tr("Regular expression")});
    form->addRow(tr("Search mode"), mode_);
    layout->addLayout(form);

    auto *options = new QGridLayout;
    matchCase_ = new QCheckBox(tr("Match case"), this);
    wholeWord_ = new QCheckBox(tr("Whole words"), this);
    wrap_ = new QCheckBox(tr("Wrap around"), this);
    wrap_->setChecked(true);
    inSelection_ = new QCheckBox(tr("In selection"), this);
    dotNewline_ = new QCheckBox(tr("Dot matches newline"), this);
    dotNewline_->setEnabled(false);
    options->addWidget(matchCase_, 0, 0);
    options->addWidget(wholeWord_, 0, 1);
    options->addWidget(wrap_, 0, 2);
    InterfaceTheme::bind(options, [this, options](bool classic) {
        options->setHorizontalSpacing(classic ? -1 : 16);
        options->setVerticalSpacing(classic ? -1 : 8);
        options->addWidget(inSelection_, classic ? 0 : 1, classic ? 3 : 0);
        options->addWidget(dotNewline_, classic ? 0 : 1, classic ? 4 : 1, 1, classic ? 1 : 2);
    });
    layout->addLayout(options);

    auto *actions = DialogLayout::footer(this);
    for (const bool backwards : {true, false}) {
        auto *button = new QPushButton(backwards ? tr("Previous") : tr("Next"), this);
        button->setAutoDefault(false);
        actions->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, backwards] { find(backwards); });
        // Allow repeating the last search with focus in either window.
        for (QWidget *target : {static_cast<QWidget *>(this), editor_->window()}) {
            auto *shortcut = new QShortcut(backwards ? QKeySequence::FindPrevious : QKeySequence::FindNext, target);
            shortcut->setContext(Qt::WidgetWithChildrenShortcut);
            auto keys = shortcut->keys();
            const QKeySequence f3(backwards ? Qt::SHIFT | Qt::Key_F3 : QKeyCombination(Qt::Key_F3));
            if (!keys.contains(f3)) keys.append(f3);
            shortcut->setKeys(keys);
            connect(shortcut, &QShortcut::activated, this, [this, backwards] { find(backwards); });
        }
    }
    actions->addStretch();
    auto *count = new QPushButton(tr("Count"), this);
    auto *all = new QPushButton(tr("Find all"), this);
    for (auto *button : {count, all}) {
        button->setAutoDefault(false);
        actions->addWidget(button);
    }
    status_ = new QLabel(this);
    layout->addWidget(status_);
    results_ = new QListView(this);
    results_->setObjectName(QStringLiteral("searchResults"));
    results_->setUniformItemSizes(true);
    matches_ = new EditorMatchList(editor->document(), this);
    results_->setModel(matches_);
    results_->hide();
    layout->addWidget(results_);

    connect(count, &QPushButton::clicked, this, [this] {
        if (collect()) status_->setText(tr("%1 matches").arg(matches_->rowCount({})));
    });
    connect(all, &QPushButton::clicked, this, [this] {
        if (!collect()) return;
        status_->setText(tr("%1 matches").arg(matches_->rowCount({})));
        results_->setVisible(matches_->rowCount({}) > 0);
    });
    connect(results_, &QListView::activated, this, [this](const QModelIndex &index) { selectMatch(index.row()); });
    connect(query_->lineEdit(), &QLineEdit::returnPressed, this, [this] { find(false); });
    connect(query_, &QComboBox::editTextChanged, this, &EditorFindDialog::invalidate);
    for (auto *option : {matchCase_, wholeWord_, inSelection_, dotNewline_})
        connect(option, &QCheckBox::toggled, this, &EditorFindDialog::invalidate);
    connect(mode_, &QComboBox::currentIndexChanged, this, [this](int index) {
        dotNewline_->setEnabled(index == Regex);
        invalidate();
    });
    connect(editor_->document(), &QTextDocument::contentsChange, this, [this](int, int removed, int added) {
        if (removed || added) invalidate();
    });
    new QShortcut(QKeySequence::Find, this, [this] { present(); }, Qt::WidgetWithChildrenShortcut);
}

void EditorFindDialog::present() {
    if (!isVisible()) {
        scope_ = editor_->textCursor();
        inSelection_->setChecked(false);
        inSelection_->setEnabled(scope_.hasSelection());
        if (scope_.hasSelection() && !scope_.selectedText().contains(QChar::ParagraphSeparator))
            query_->setEditText(scope_.selectedText());
    }
    show();
    raise();
    activateWindow();
    query_->setFocus();
    query_->lineEdit()->selectAll();
}

void EditorFindDialog::invalidate() {
    collected_ = false;
    lastMatch_ = -1;
    results_->hide();
    matches_->setMatches({});
    status_->clear();
}

bool EditorFindDialog::collect() {
    if (collected_) return true;
    const auto query = query_->currentText();
    if (query.isEmpty()) {
        status_->setText(tr("Enter text to find"));
        return false;
    }
    const int mode = mode_->currentIndex();
    auto pattern = mode == Regex ? query : QRegularExpression::escape(mode == Extended ? decodeEscapes(query) : query);
    if (wholeWord_->isChecked()) pattern = QStringLiteral("(?<!\\w)(?:%1)(?!\\w)").arg(pattern);
    auto flags = QRegularExpression::UseUnicodePropertiesOption | QRegularExpression::MultilineOption;
    if (!matchCase_->isChecked()) flags |= QRegularExpression::CaseInsensitiveOption;
    if (mode == Regex && dotNewline_->isChecked()) flags |= QRegularExpression::DotMatchesEverythingOption;
    const QRegularExpression regex(pattern, flags);
    if (!regex.isValid()) {
        status_->setText(tr("Invalid expression: %1").arg(regex.errorString()));
        return false;
    }
    if (query_->findText(query) < 0) query_->addItem(query);
    auto subject = editor_->document()->toRawText();
    subject.replace(QChar::ParagraphSeparator, u'\n');
    const auto start = inSelection_->isChecked() ? scope_.selectionStart() : 0;
    const auto end = inSelection_->isChecked() ? scope_.selectionEnd() : subject.size();
    QList<EditorMatchList::Match> matches;
    auto it = regex.globalMatch(subject, start);
    while (it.hasNext()) {
        const auto match = it.next();
        if (match.capturedStart() > end) break;
        if (match.capturedEnd() <= end)
            matches.append({static_cast<int>(match.capturedStart()), static_cast<int>(match.capturedEnd())});
    }
    matches_->setMatches(std::move(matches));
    collected_ = true;
    return true;
}

void EditorFindDialog::selectMatch(int index) {
    const auto match = matches_->at(index);
    QTextCursor cursor(editor_->document());
    cursor.setPosition(match.start);
    cursor.setPosition(match.end, QTextCursor::KeepAnchor);
    editor_->setTextCursor(cursor);
    editor_->ensureCursorVisible();
    lastMatch_ = index;
    status_->setText(tr("Match %1 of %2").arg(index + 1).arg(matches_->rowCount({})));
}

void EditorFindDialog::find(bool backwards) {
    if (query_->currentText().isEmpty() && !isVisible()) {
        present();
        return;
    }
    if (!collect()) return;
    const int count = matches_->rowCount({});
    if (!count) {
        status_->setText(tr("No matches"));
        return;
    }
    const auto cursor = editor_->textCursor();
    const int position = backwards ? cursor.selectionStart() : cursor.selectionEnd();
    for (int i = backwards ? count - 1 : 0; i >= 0 && i < count; i += backwards ? -1 : 1) {
        const auto match = matches_->at(i);
        if (i == lastMatch_ && match.start == position && match.end == position) continue;
        if (backwards ? match.end <= position : match.start >= position) {
            selectMatch(i);
            return;
        }
    }
    if (wrap_->isChecked()) selectMatch(backwards ? count - 1 : 0);
    else status_->setText(tr("End of search range"));
}
