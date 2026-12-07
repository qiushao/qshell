#pragma once

#include <QDialog>
#include <QFormLayout>
#include <QFrame>
#include <QVBoxLayout>

namespace DialogLayout {

inline QVBoxLayout *body(QDialog *dialog, QMargins margins = QMargins(20, 18, 20, 18)) {
    auto *outer = new QVBoxLayout(dialog);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto *content = new QVBoxLayout;
    content->setContentsMargins(margins);
    content->setSpacing(12);
    outer->addLayout(content, 1);
    return content;
}

inline QHBoxLayout *footer(QDialog *dialog) {
    auto *bar = new QFrame(dialog);
    bar->setObjectName(QStringLiteral("dialogFooter"));
    auto *actions = new QHBoxLayout(bar);
    actions->setContentsMargins(20, 10, 20, 10);
    actions->setSpacing(8);
    dialog->layout()->addWidget(bar);
    return actions;
}

inline QFormLayout *form(QWidget *parent = nullptr) {
    auto *fields = new QFormLayout(parent);
    fields->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    fields->setHorizontalSpacing(16);
    fields->setVerticalSpacing(8);
    fields->setRowWrapPolicy(QFormLayout::WrapLongRows);
    fields->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    return fields;
}

} // namespace DialogLayout
