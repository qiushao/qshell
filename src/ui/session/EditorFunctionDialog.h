#ifndef QSHELL_EDITOR_FUNCTION_DIALOG_H
#define QSHELL_EDITOR_FUNCTION_DIALOG_H

#include <QDialog>

class QListWidget;
class QPlainTextEdit;
enum class EditorLanguage;

class EditorFunctionDialog : public QDialog {
    Q_OBJECT
public:
    EditorFunctionDialog(QPlainTextEdit *editor, EditorLanguage language);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QListWidget *functions_;
};

#endif
