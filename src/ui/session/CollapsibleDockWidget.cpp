// CollapsibleDockWidget.cpp
#include "CollapsibleDockWidget.h"
#include "SftpFileTree.h"
#include "SftpTextEditor.h"
#include "ui/terminal/SSHTerminal.h"
#include <QButtonGroup>
#include <QEvent>
#include <QStackedWidget>
#include <QHBoxLayout>
#include <QStyle>
#include <QTimer>
#include <QMainWindow>

CollapsibleDockWidget::CollapsibleDockWidget(QWidget *sessionTree, QWidget *parent)
    : QDockWidget(parent)
    , expandedWidth_(200)
    , collapsed_(false)
{
    titleBar_ = new QWidget(this);
    auto *layout = new QHBoxLayout(titleBar_);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setSpacing(0);

    toggleButton_ = new QPushButton(this);
    toggleButton_->setFixedSize(20, 20);
    toggleButton_->setIcon(style()->standardIcon(QStyle::SP_ArrowLeft));
    toggleButton_->setFlat(true);
    toggleButton_->setToolTip(tr("Collapse/Expand"));

    layout->addWidget(toggleButton_);
    layout->addStretch();
    sessionsButton_ = new QPushButton(tr("Sessions"), titleBar_);
    filesButton_ = new QPushButton(tr("Files"), titleBar_);
    auto *group = new QButtonGroup(this);
    for (auto *button : {sessionsButton_, filesButton_}) {
        button->setCheckable(true);
        group->addButton(button);
        layout->addWidget(button);
    }
    sessionsButton_->setChecked(true);
    filesButton_->setEnabled(false);

    contentWidget_ = new QStackedWidget(this);
    fileTree_ = new SftpFileTree(contentWidget_);
    connect(fileTree_, &SftpFileTree::openFile, this, [this](const QByteArray &path) {
        if (terminal_ && !terminal_->sftpHome().isEmpty())
            SftpTextEditor::openFile(terminal_, path);
    });
    contentWidget_->addWidget(sessionTree);
    contentWidget_->addWidget(fileTree_);
    setWidget(contentWidget_);
    connect(filesButton_, &QPushButton::toggled, this, [this, sessionTree](bool checked) {
        contentWidget_->setCurrentWidget(checked ? fileTree_ : sessionTree);
        if (checked && terminal_ && !fileTree_->hasRoot()) {
            fileTree_->setRootPath(terminal_->sftpHome());
        }
    });

    setTitleBarWidget(titleBar_);
    setMinimumWidth(MIN_WIDTH);
    setMaximumWidth(MAX_WIDTH);

    connect(toggleButton_, &QPushButton::clicked, this, &CollapsibleDockWidget::toggleCollapse);
}

void CollapsibleDockWidget::setTerminal(SSHTerminal *terminal) {
    if (terminal_ == terminal) return;
    if (terminal_) {
        disconnect(terminal_, nullptr, this, nullptr);
        disconnect(terminal_, nullptr, fileTree_, nullptr);
        disconnect(fileTree_, nullptr, terminal_, nullptr);
    }
    terminal_ = terminal;
    if (terminal) {
        connect(terminal, &SSHTerminal::sftpHomeChanged, this, &CollapsibleDockWidget::updateFileView);
        connect(terminal, &SSHTerminal::directoryListed, fileTree_, &SftpFileTree::directoryListed);
        connect(fileTree_, &SftpFileTree::listDirectory, terminal, &SSHTerminal::listDirectory);
    }
    updateFileView();
}

void CollapsibleDockWidget::updateFileView() {
    const bool available = terminal_ && !terminal_->sftpHome().isEmpty();
    filesButton_->setEnabled(available);
    if (!available) sessionsButton_->setChecked(true);
    const bool load = available && filesButton_->isChecked();
    fileTree_->setRootPath(load ? terminal_->sftpHome() : QByteArray());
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

        setMinimumWidth(COLLAPSED_WIDTH);
        setMaximumWidth(COLLAPSED_WIDTH);
        toggleButton_->setIcon(style()->standardIcon(QStyle::SP_ArrowRight));

    } else {
        // 展开
        collapsed_ = false;
        sessionsButton_->show();
        filesButton_->show();
        toggleButton_->setIcon(style()->standardIcon(QStyle::SP_ArrowLeft));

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
}

void CollapsibleDockWidget::changeEvent(QEvent *event) {
    QDockWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        sessionsButton_->setText(tr("Sessions"));
        filesButton_->setText(tr("Files"));
        toggleButton_->setToolTip(tr("Collapse/Expand"));
    }
}
