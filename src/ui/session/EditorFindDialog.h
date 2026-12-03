#ifndef QSHELL_EDITOR_FIND_DIALOG_H
#define QSHELL_EDITOR_FIND_DIALOG_H

#include <QDialog>
#include <QTextCursor>

class QCheckBox;
class QComboBox;
class QLabel;
class QListView;
class QPlainTextEdit;
class EditorMatchList;

class EditorFindDialog : public QDialog {
    Q_OBJECT
public:
    explicit EditorFindDialog(QPlainTextEdit *editor);
    void present();

private:
    void invalidate();
    bool collect();
    void find(bool backwards);
    void selectMatch(int index);

    QPlainTextEdit *editor_;
    QComboBox *query_;
    QComboBox *mode_;
    QCheckBox *matchCase_;
    QCheckBox *wholeWord_;
    QCheckBox *wrap_;
    QCheckBox *inSelection_;
    QCheckBox *dotNewline_;
    QLabel *status_;
    QListView *results_;
    EditorMatchList *matches_;
    QTextCursor scope_;
    int lastMatch_ = -1;
    bool collected_ = false;
};

#endif
