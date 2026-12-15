#ifndef QSHELL_GIT_DIFF_VIEW_H
#define QSHELL_GIT_DIFF_VIEW_H

#include "GitClient.h"
#include <QList>
#include <QWidget>

class QLabel;
class QPushButton;
class QStackedWidget;

namespace GitInternal {
class DiffPane;
class DiffScrollBar;
}

class GitDiffView : public QWidget {
    Q_OBJECT
public:
    explicit GitDiffView(QWidget *parent = nullptr);

    void setDocument(const GitDiffDocument &document);
    void setMessage(const QString &message);
    void setLoading(const QString &message = {});
    void navigateChange(int delta);

private:
    void applyHighlights();
    void updateNavigationState();
    void scrollToRow(int row);

    GitDiffDocument document_;
    QList<int> changeStarts_;
    int currentChange_ = -1;
    bool syncingScroll_ = false;
    bool darkTheme_ = false;

    QLabel *summaryLabel_ = nullptr;
    QPushButton *prevButton_ = nullptr;
    QPushButton *nextButton_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QLabel *messageLabel_ = nullptr;
    QLabel *leftHeader_ = nullptr;
    QLabel *rightHeader_ = nullptr;
    GitInternal::DiffPane *leftPane_ = nullptr;
    GitInternal::DiffPane *rightPane_ = nullptr;
    GitInternal::DiffScrollBar *changeBar_ = nullptr;
};

#endif // QSHELL_GIT_DIFF_VIEW_H
