// CollapsibleDockWidget.h
#ifndef COLLAPSIBLEDOCKWIDGET_H
#define COLLAPSIBLEDOCKWIDGET_H

#include <QDockWidget>
#include <QHash>
#include <QPointer>
#include <QPushButton>
#include <QWidget>

class QStackedWidget;
class SftpFileTree;
class SSHTerminal;

class CollapsibleDockWidget : public QDockWidget {
    Q_OBJECT

public:
    explicit CollapsibleDockWidget(QWidget *sessionTree, QWidget *parent = nullptr);
    void setTerminal(SSHTerminal *terminal);

private slots:
    void toggleCollapse();

protected:
    void changeEvent(QEvent *event) override;

private:
    void updateFileView();

    QPushButton *toggleButton_;
    QPushButton *sessionsButton_;
    QPushButton *filesButton_;
    QStackedWidget *contentWidget_;
    struct FileView {
        SftpFileTree *tree = nullptr;
        bool showFiles = false;
    };
    QHash<SSHTerminal *, FileView> fileViews_;
    QPointer<SSHTerminal> terminal_;
    QWidget *titleBar_;
    int expandedWidth_;
    bool collapsed_;

    static constexpr int COLLAPSED_WIDTH = 24;
    static constexpr int MIN_WIDTH = 20;
    static constexpr int MAX_WIDTH = 480;
};


#endif
