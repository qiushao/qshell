#pragma once

#include "GitClient.h"
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <algorithm>

class HistoryFileDelegate : public QStyledItemDelegate {
public:
    HistoryFileDelegate(QListWidget *list, QLineEdit *filter, const QList<GitCommitFile> &files)
        : QStyledItemDelegate(list), filter_(filter), files_(files) {
        connect(filter, &QLineEdit::textChanged, list->viewport(), qOverload<>(&QWidget::update));
    }

    static bool matches(const QList<GitCommitFile> &files, const QString &query) {
        return std::any_of(files.cbegin(), files.cend(), [&query](const auto &file) {
            return file.path.contains(query, Qt::CaseInsensitive) ||
                   file.originalPath.contains(query, Qt::CaseInsensitive);
        });
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const auto query = filter_->text().trimmed();
        const auto &file = files_.at(index.row());
        const bool path = !query.isEmpty() && file.path.contains(query, Qt::CaseInsensitive);
        const bool original = !query.isEmpty() && file.originalPath.contains(query, Qt::CaseInsensitive);
        if (!path && !original) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        auto *style = opt.widget->style();
        const auto rect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget);
        const QString text = opt.text;
        opt.text.clear();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        QTextLayout layout(text, opt.font);
        QTextCharFormat red;
        red.setForeground(Qt::red);
        QList<QTextLayout::FormatRange> ranges;
        const int start = static_cast<int>(text.size() - file.path.size());
        if (path) ranges.append({start, static_cast<int>(file.path.size()), red});
        if (original) {
            const int length = static_cast<int>(file.originalPath.size());
            ranges.append({start - 4 - length, length, red}); // " -> "
        }
        layout.setFormats(ranges);
        layout.beginLayout();
        auto line = layout.createLine();
        line.setNumColumns(static_cast<int>(text.size()));
        layout.endLayout();
        painter->save();
        painter->setClipRect(rect, Qt::IntersectClip);
        painter->setPen(opt.palette.color(opt.state & QStyle::State_Selected ? QPalette::HighlightedText : QPalette::Text));
        layout.draw(painter, QPointF(rect.left() + 2, rect.top() + (rect.height() - line.height()) / 2));
        painter->restore();
    }

private:
    QLineEdit *filter_;
    const QList<GitCommitFile> &files_;
};
