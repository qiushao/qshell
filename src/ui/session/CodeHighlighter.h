#pragma once

#include "EditorFunctionOutline.h"
#include <QMap>
#include <QRegularExpression>
#include <QSyntaxHighlighter>

EditorLanguage detectEditorLanguage(const QString &path, const QString &firstLine);

class CodeHighlighter : public QSyntaxHighlighter {
public:
    CodeHighlighter(QTextDocument *document, const QMap<int, EditorLanguage> &languages, bool dark = false);
    void setDarkTheme(bool dark);

protected:
    void highlightBlock(const QString &text) override;

private:
    void setLanguage(EditorLanguage language);
    void highlightXmlBlock(const QString &text, const QColor (&colors)[4]);

    const QMap<int, EditorLanguage> languages_;
    EditorLanguage language_ = EditorLanguage::PlainText;
    QRegularExpression tokens_;
    bool darkTheme_;
};
