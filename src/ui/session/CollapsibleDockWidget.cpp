// CollapsibleDockWidget.cpp
#include "CollapsibleDockWidget.h"
#include "core/RemoteFileAccess.h"
#include "ui/InterfaceTheme.h"
#include "SftpFileTree.h"
#include "SftpTextEditor.h"
#include "ui/terminal/BaseTerminal.h"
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
    , expandedWidth_(DEFAULT_WIDTH)
    , collapsed_(false)
{
    titleBar_ = new QWidget(this);
    titleBar_->setObjectName(QStringLiteral("sidebarHeader"));
    auto *layout = new QHBoxLayout(titleBar_);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    const int iconSize = style()->pixelMetric(QStyle::PM_SmallIconSize);
    toggleButton_ = new QPushButton(this);
    toggleButton_->setObjectName(QStringLiteral("collapseSidebar"));
    toggleButton_->setIconSize(QSize(iconSize, iconSize));
    toggleButton_->setFixedSize(28, 28);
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
        if (!terminal_ || !fileViews_.contains(terminal_)) {
            return;
        }
        auto &view = fileViews_[terminal_];
        view.showFiles = button == filesButton_;
        if (view.showFiles && view.tree->hasRoot()) {
            view.tree->refreshRoot();
        }
        updateFileView();
    });

    setTitleBarWidget(titleBar_);
    setMinimumWidth(MIN_WIDTH);
    setMaximumWidth(MAX_WIDTH);

    InterfaceTheme::bind(this, [this](bool dark) { updateIcons(dark); });
    connect(toggleButton_, &QPushButton::clicked, this, &CollapsibleDockWidget::toggleCollapse);
}

void CollapsibleDockWidget::setTerminal(BaseTerminal *terminal) {
    if (terminal_ == terminal) {
        return;
    }
    terminal_ = terminal;
    RemoteFileAccess *access = terminal != nullptr ? terminal->remoteFileAccess() : nullptr;
    if (terminal != nullptr && access != nullptr && !fileViews_.contains(terminal)) {
        auto *ssh = qobject_cast<SSHTerminal *>(terminal);
        auto *tree = new SftpFileTree(contentWidget_, access, ssh);
        contentWidget_->addWidget(tree);
        fileViews_.insert(terminal, {tree});
        connect(access, &RemoteFileAccess::directoryListed, tree, &SftpFileTree::onDirectoryListed);
        connect(access, &RemoteFileAccess::requestProgress, tree, &SftpFileTree::onRequestProgress);
        connect(tree, &SftpFileTree::listDirectory, access, &RemoteFileAccess::listDirectory);
        connect(tree, &SftpFileTree::openFile, access, [access](const QByteArray &path) {
            if (access->isAvailable()) {
                SftpTextEditor::openFile(access, path);
            }
        });
        connect(access, &RemoteFileAccess::availabilityChanged, this, [this, terminal, access, tree] {
            if (!access->isAvailable()) {
                tree->setRootPath({});
                fileViews_[terminal].showFiles = false;
            }
            if (terminal_ == terminal) {
                updateFileView();
            }
        });
        connect(terminal, &QObject::destroyed, this, [this, terminal, tree] {
            fileViews_.remove(terminal);
            if (!terminal_) {
                updateFileView();
            }
            tree->deleteLater();
        });
    }
    updateFileView();
}

void CollapsibleDockWidget::openDirectory(const QByteArray &path) {
    RemoteFileAccess *access = terminal_ != nullptr ? terminal_->remoteFileAccess() : nullptr;
    if (!terminal_ || !access || !access->isAvailable() || !fileViews_.contains(terminal_)) {
        return;
    }
    auto &view = fileViews_[terminal_];
    if (collapsed_) {
        toggleCollapse();
    }
    view.showFiles = true;
    updateFileView();
    view.tree->openDirectory(path);
}

void CollapsibleDockWidget::updateFileView() {
    RemoteFileAccess *access = terminal_ != nullptr ? terminal_->remoteFileAccess() : nullptr;
    const bool available = terminal_ != nullptr && access != nullptr && access->isAvailable() &&
                           fileViews_.contains(terminal_);
    filesButton_->setEnabled(available);
    const auto view = fileViews_.value(terminal_);
    if (available && view.showFiles) {
        filesButton_->setChecked(true);
        contentWidget_->setCurrentWidget(view.tree);
        if (!view.tree->hasRoot()) {
            view.tree->setRootPath(access->initialRootPath());
        }
    } else {
        sessionsButton_->setChecked(true);
        contentWidget_->setCurrentIndex(0);
    }
}

void CollapsibleDockWidget::updateIcons(bool dark) {
    toggleButton_->setIcon(InterfaceTheme::icon(
            collapsed_ ? QStringLiteral("sidebar_expand") : QStringLiteral("sidebar_collapse"), dark));
    sessionsButton_->setIcon(InterfaceTheme::icon(QStringLiteral("settings_terminal"), dark));
    filesButton_->setIcon(InterfaceTheme::icon(QStringLiteral("category"), dark));
}

void CollapsibleDockWidget::setExpandedWidth(int width) {
    expandedWidth_ = qBound(MIN_WIDTH, width, MAX_WIDTH);
}

void CollapsibleDockWidget::toggleCollapse()
{
    if (!collapsed_) {
        // 折叠
        collapsed_ = true;
        title_->hide();
        sessionsButton_->hide();
        filesButton_->hide();

        contentWidget_->hide();

        setMinimumWidth(COLLAPSED_WIDTH);
        setMaximumWidth(COLLAPSED_WIDTH);
    } else {
        // 展开
        collapsed_ = false;
        title_->show();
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
    updateIcons(InterfaceTheme::isDark());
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
