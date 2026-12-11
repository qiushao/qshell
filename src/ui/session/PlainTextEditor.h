#ifndef QSHELL_PLAINTEXTEDITOR_H
#define QSHELL_PLAINTEXTEDITOR_H

#include "EditorFunctionOutline.h"
#include <QPlainTextEdit>

class PlainTextEditor : public QPlainTextEdit {
    Q_OBJECT
public:
    explicit PlainTextEditor(QWidget *parent);
    EditorLanguage detectLanguage(const QString &path);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void moveLines(bool up);
    void deleteLines();
    void toggleLineComment();
    void highlightCurrentLine();
    void updateFontMetrics();
    void updateLineNumberArea();

    EditorLanguage language_ = EditorLanguage::PlainText;
    QWidget *lineNumberArea_;
    bool lineNumbersVisible_ = true;
};

#endif
