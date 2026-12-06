// CollapsibleDockWidget.cpp
#include "CollapsibleDockWidget.h"
#include "ui/InterfaceTheme.h"
#include "SftpFileTree.h"
#include "SftpTextEditor.h"
#include "ui/terminal/SSHTerminal.h"
#include <QButtonGroup>
#include <QEvent>
#include <QStackedWidget>
#include <QHBoxLayout>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QMainWindow>
#include <QLabel>

CollapsibleDockWidget::CollapsibleDockWidget(QWidget *sessionTree, QWidget *parent)
    : QDockWidget(parent)
    , expandedWidth_(200)
    , collapsed_(false)
{
    titleBar_ = new QWidget(this);
    titleBar_->setObjectName(QStringLiteral("sidebarHeader"));
    auto *layout = new QHBoxLayout(titleBar_);

    toggleButton_ = new QPushButton(this);
    toggleButton_->setObjectName(QStringLiteral("collapseSidebar"));
    toggleButton_->setFlat(true);

    layout->addWidget(toggleButton_);
    title_ = new QLabel(titleBar_);
    title_->setObjectName(QStringLiteral("sidebarTitle"));
    layout->addWidget(title_);
    layout->addStretch();
    sessionsButton_ = new QToolButton(titleBar_);
    filesButton_ = new QToolButton(titleBar_);
    updateButtonLabels();
    auto *group = new QButtonGroup(this);
    const int iconSize = style()->pixelMetric(QStyle::PM_SmallIconSize);
    for (auto *button : {sessionsButton_, filesButton_}) {
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setIconSize(QSize(iconSize, iconSize));
        button->setAutoRaise(true);
        button->setCheckable(true);
        group->addButton(button);
        layout->addWidget(button);
    }
    connect(filesButton_, &QToolButton::toggled, this, [this](bool files) {
        title_->setText(files ? filesButton_->text() : sessionsButton_->text());
    });
    sessionsButton_->setChecked(true);
    filesButton_->setEnabled(false);

    contentWidget_ = new QStackedWidget(this);
    contentWidget_->addWidget(sessionTree);
    setWidget(contentWidget_);
    connect(group, &QButtonGroup::buttonClicked, this, [this](QAbstractButton *button) {
        if (!terminal_) return;
        auto &view = fileViews_[terminal_];
        view.showFiles = button == filesButton_;
        if (view.showFiles) view.tree->refreshRoot();
        updateFileView();
    });

    setTitleBarWidget(titleBar_);
    setMinimumWidth(MIN_WIDTH);
    setMaximumWidth(MAX_WIDTH);

    InterfaceTheme::bind(this, [this](bool classic) { applyTheme(classic); });
    connect(toggleButton_, &QPushButton::clicked, this, &CollapsibleDockWidget::toggleCollapse);
}

void CollapsibleDockWidget::setTerminal(SSHTerminal *terminal) {
    if (terminal_ == terminal) return;
    terminal_ = terminal;
    if (terminal && !fileViews_.contains(terminal)) {
        auto *tree = new SftpFileTree(contentWidget_, terminal);
        contentWidget_->addWidget(tree);
        fileViews_.insert(terminal, {tree});
        connect(terminal, &SSHTerminal::directoryListed, tree, &SftpFileTree::directoryListed);
        connect(tree, &SftpFileTree::listDirectory, terminal, &SSHTerminal::listDirectory);
        connect(tree, &SftpFileTree::openFile, terminal, [terminal](const QByteArray &path) {
            if (!terminal->sftpHome().isEmpty()) SftpTextEditor::openFile(terminal, path);
        });
        connect(terminal, &SSHTerminal::sftpHomeChanged, this, [this, terminal, tree] {
            if (terminal->sftpHome().isEmpty()) {
                tree->setRootPath({});
                fileViews_[terminal].showFiles = false;
            }
            if (terminal_ == terminal) updateFileView();
        });
        connect(terminal, &QObject::destroyed, this, [this, terminal, tree] {
            fileViews_.remove(terminal);
            if (!terminal_) updateFileView();
            tree->deleteLater();
        });
    }
    updateFileView();
}

void CollapsibleDockWidget::openDirectory(const QByteArray &path) {
    if (!terminal_ || terminal_->sftpHome().isEmpty()) return;
    auto &view = fileViews_[terminal_];
    if (collapsed_) toggleCollapse();
    view.showFiles = true;
    updateFileView();
    view.tree->openDirectory(path);
}

void CollapsibleDockWidget::updateFileView() {
    const bool available = terminal_ && !terminal_->sftpHome().isEmpty();
    filesButton_->setEnabled(available);
    const auto view = fileViews_.value(terminal_);
    if (available && view.showFiles) {
        filesButton_->setChecked(true);
        contentWidget_->setCurrentWidget(view.tree);
        if (!view.tree->hasRoot()) view.tree->setRootPath(terminal_->sftpHome());
    } else {
        sessionsButton_->setChecked(true);
        contentWidget_->setCurrentIndex(0);
    }
}

void CollapsibleDockWidget::applyTheme(bool classic) {
    const int margin = classic ? 2 : 4;
    titleBar_->layout()->setContentsMargins(margin, margin, margin, margin);
    titleBar_->layout()->setSpacing(classic ? 0 : 4);
    title_->setVisible(!classic && !collapsed_);
    toggleButton_->setFixedSize(classic ? QSize(20, 20) : QSize(24, 26));
    toggleButton_->setIcon(classic ? style()->standardIcon(collapsed_ ? QStyle::SP_ArrowRight : QStyle::SP_ArrowLeft)
                                  : QIcon(collapsed_ ? QStringLiteral(":/images/sidebar_expand.png") : QStringLiteral(":/images/sidebar_collapse.png")));
    sessionsButton_->setIcon(classic ? style()->standardIcon(QStyle::SP_ComputerIcon) : QIcon(QStringLiteral(":/images/settings_terminal.png")));
    filesButton_->setIcon(classic ? style()->standardIcon(QStyle::SP_DirIcon) : QIcon(QStringLiteral(":/images/category.png")));
    if (collapsed_) setFixedWidth(classic ? 24 : COLLAPSED_WIDTH);
}

void CollapsibleDockWidget::toggleCollapse()
{
    if (!collapsed_) {
        // 折叠
        expandedWidth_ = width();
        collapsed_ = true;
        sessionsButton_->hide();
        filesButton_->hide();

        contentWidget_->hide();


    } else {
        // 展开
        collapsed_ = false;
        sessionsButton_->show();
        filesButton_->show();

        // 1. 先完全解除宽度限制
        setMinimumWidth(0);
        setMaximumWidth(QWIDGETSIZE_MAX);

        // 2. 显示内容
        contentWidget_->show();

        // 3. 通知主窗口重新布局
        if (auto *mainWin = qobject_cast<QMainWindow*>(parentWidget())) {
            mainWin->resizeDocks({this}, {expandedWidth_}, Qt::Horizontal);
        }

        // 4. 恢复宽度限制
        QTimer::singleShot(50, this, [this]() {
            if (collapsed_) return;
            setMinimumWidth(MIN_WIDTH);
            setMaximumWidth(MAX_WIDTH);
        });
    }
    applyTheme(ConfigManager::instance()->globalSettings().classicTheme);
}

void CollapsibleDockWidget::changeEvent(QEvent *event) {
    QDockWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) updateButtonLabels();
}

void CollapsibleDockWidget::updateButtonLabels() {
    toggleButton_->setToolTip(tr("Collapse/Expand"));
    sessionsButton_->setText(tr("Sessions"));
    filesButton_->setText(tr("Files"));
    title_->setText(filesButton_->isChecked() ? filesButton_->text() : sessionsButton_->text());
    for (auto *button : {sessionsButton_, filesButton_}) {
        button->setToolTip(button->text());
        button->setAccessibleName(button->text());
    }
}
