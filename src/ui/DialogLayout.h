#pragma once

#include "InterfaceTheme.h"
#include <QDialog>
#include <QFormLayout>
#include <QFrame>
#include <QVBoxLayout>

namespace DialogLayout {

inline QVBoxLayout *body(QDialog *dialog, QMargins margins = QMargins(20, 18, 20, 18)) {
    auto *outer = new QVBoxLayout(dialog);
    auto *content = new QVBoxLayout;
    InterfaceTheme::bind(outer, [outer, content, margins](bool classic) {
        if (classic) outer->unsetContentsMargins();
        else outer->setContentsMargins(0, 0, 0, 0);
        outer->setSpacing(classic ? -1 : 0);
        content->setContentsMargins(classic ? QMargins() : margins);
        content->setSpacing(classic ? -1 : 12);
    });
    outer->addLayout(content, 1);
    return content;
}

inline QHBoxLayout *footer(QDialog *dialog) {
    auto *bar = new QFrame(dialog);
    bar->setObjectName(QStringLiteral("dialogFooter"));
    auto *actions = new QHBoxLayout(bar);
    InterfaceTheme::bind(bar, [actions](bool classic) {
        actions->setContentsMargins(classic ? QMargins() : QMargins(20, 10, 20, 10));
        actions->setSpacing(classic ? -1 : 8);
    });
    dialog->layout()->addWidget(bar);
    return actions;
}

inline QFormLayout *form(QWidget *parent = nullptr) {
    auto *fields = new QFormLayout(parent);
    const auto alignment = fields->labelAlignment();
    const auto wrap = fields->rowWrapPolicy();
    const auto growth = fields->fieldGrowthPolicy();
    InterfaceTheme::bind(fields, [fields, alignment, wrap, growth](bool classic) {
        fields->setLabelAlignment(classic ? alignment : Qt::AlignLeft | Qt::AlignVCenter);
        fields->setHorizontalSpacing(classic ? -1 : 16);
        fields->setVerticalSpacing(classic ? -1 : 8);
        fields->setRowWrapPolicy(classic ? wrap : QFormLayout::WrapLongRows);
        fields->setFieldGrowthPolicy(classic ? growth : QFormLayout::AllNonFixedFieldsGrow);
    });
    return fields;
}

} // namespace DialogLayout
