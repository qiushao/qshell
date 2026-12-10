// CollapsibleDockWidget.h
#ifndef COLLAPSIBLEDOCKWIDGET_H
#define COLLAPSIBLEDOCKWIDGET_H

#include <QDockWidget>
#include <QHash>
#include <QPointer>
#include <QPushButton>
#include <QWidget>

class BaseTerminal;
class QLabel;
class QStackedWidget;
class QToolButton;
class SftpFileTree;

class CollapsibleDockWidget : public QDockWidget {
    Q_OBJECT

public:
    static constexpr int COLLAPSED_WIDTH = 36;
    static constexpr int MIN_WIDTH = 20;
    static constexpr int MAX_WIDTH = 720;
    static constexpr int DEFAULT_WIDTH = 300;

    explicit CollapsibleDockWidget(QWidget *sessionTree, QWidget *parent = nullptr);
    void openDirectory(const QByteArray &path);
    void setTerminal(BaseTerminal *terminal);
    [[nodiscard]] bool isCollapsed() const { return collapsed_; }
    [[nodiscard]] int expandedWidth() const { return expandedWidth_; }
    void setExpandedWidth(int width);

private slots:
    void toggleCollapse();

protected:
    void changeEvent(QEvent *event) override;

private:
    void updateFileView();
    void updateButtonLabels();
    void updateIcons(bool dark);

    QPushButton *toggleButton_;
    QToolButton *sessionsButton_;
    QToolButton *filesButton_;
    QStackedWidget *contentWidget_;
    struct FileView {
        SftpFileTree *tree = nullptr;
        bool showFiles = false;
    };
    QHash<BaseTerminal *, FileView> fileViews_;
    QPointer<BaseTerminal> terminal_;
    QWidget *titleBar_;
    QLabel *title_;
    int expandedWidth_;
    bool collapsed_;
};


#endif
