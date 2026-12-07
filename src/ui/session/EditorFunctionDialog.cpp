#include "EditorFunctionDialog.h"
#include "ui/DialogLayout.h"
#include "ui/InterfaceTheme.h"
#include <QAction>
#include "EditorFunctionOutline.h"
#include <QApplication>
#include <QFutureWatcher>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QtConcurrentRun>
#include <QTextBlock>
#include <QVBoxLayout>

namespace {
bool fuzzyMatch(QStringView name, QStringView query) {
    qsizetype i = 0;
    for (const auto ch : name) {
        if (i == query.size()) break;
        if (ch.toCaseFolded() == query[i].toCaseFolded()) ++i;
    }
    return i == query.size();
}
}

EditorFunctionDialog::EditorFunctionDialog(QPlainTextEdit *editor, EditorLanguage language)
    : QDialog(editor), functions_(new QListWidget(this)) {
    connect(this, &QDialog::finished, editor, [editor] {
        editor->window()->activateWindow();
        editor->setFocus();
    });
    setWindowTitle(tr("Functions"));
    resize(440, 320);
    auto *layout = DialogLayout::body(this);
    auto *search = new QLineEdit(this);
    auto *searchIcon = search->addAction(QIcon(), QLineEdit::LeadingPosition);
    InterfaceTheme::bind(searchIcon, [searchIcon](bool dark) {
        searchIcon->setIcon(InterfaceTheme::icon(QStringLiteral("find"), dark));
    });
    search->setPlaceholderText(tr("Search functions"));
    layout->addWidget(search);
    layout->addWidget(functions_);
    auto *empty = new QLabel(this);
    empty->setAlignment(Qt::AlignCenter);
    layout->addWidget(empty, 1);
    auto *watcher = new QFutureWatcher<QList<EditorFunction>>(this);
    auto filter = [this, empty, watcher](const QString &query) {
        QListWidgetItem *first = nullptr;
        for (int row = 0; row < functions_->count(); ++row) {
            auto *item = functions_->item(row);
            const bool matches = fuzzyMatch(item->data(Qt::UserRole + 1).toString(), query);
            item->setHidden(!matches);
            if (matches && !first) first = item;
        }
        functions_->setCurrentItem(first);
        functions_->setVisible(first != nullptr);
        if (!watcher->isFinished()) empty->setText(tr("Finding functions…"));
        else empty->setText(functions_->count() ? tr("No matching functions") : tr("No functions found"));
        empty->setVisible(!first);
    };
    connect(search, &QLineEdit::textChanged, this, filter);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, search, editor, filter] {
        for (const auto &function : watcher->result()) {
            const int line = editor->document()->findBlock(function.position).blockNumber() + 1;
            auto *item = new QListWidgetItem(QStringLiteral("%1\t%2").arg(function.name).arg(line), functions_);
            item->setData(Qt::UserRole, function.position);
            item->setData(Qt::UserRole + 1, function.name);
        }
        filter(search->text());
    });
    watcher->setFuture(QtConcurrent::run(editorFunctionOutline, language, editor->toPlainText()));
    filter({});
    auto jump = [this, editor] {
        const auto *item = functions_->currentItem();
        if (!item || item->isHidden()) return;
        QTextCursor cursor(editor->document());
        cursor.setPosition(item->data(Qt::UserRole).toInt());
        editor->setTextCursor(cursor);
        editor->centerCursor();
        accept();
    };
    connect(search, &QLineEdit::returnPressed, this, jump);
    connect(functions_, &QListWidget::itemActivated, this, jump);
    search->installEventFilter(this);
    search->setFocus();
}

bool EditorFunctionDialog::eventFilter(QObject *watched, QEvent *event) {
    if (const auto *key = dynamic_cast<QKeyEvent *>(event); key && key->type() == QEvent::KeyPress) {
        if (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down) {
            QApplication::sendEvent(functions_, event);
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}
