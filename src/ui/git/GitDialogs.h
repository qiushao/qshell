#ifndef QSHELL_GIT_DIALOGS_H
#define QSHELL_GIT_DIALOGS_H

#include "GitClient.h"
#include <QByteArray>
#include <QDialog>
#include <QList>
#include <QPointer>
#include <QStringList>
#include <functional>

class GitDiffView;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTimer;
class QTreeWidget;
class QWidget;

class GitDiffDialog : public QDialog {
    Q_OBJECT
public:
    static void openDocument(const QString &title, const GitDiffDocument &document, QWidget *parent = nullptr);
    static GitDiffDialog *openAsync(const QString &title, QWidget *parent = nullptr);
    using DiffCallback = std::function<void(const GitDiffDocument &, const QString &)>;
    static GitDiffDialog *openRevision(const QString &title, QWidget *parent);
    void setRevision(const QString &header, const QList<GitCommitFile> &files, const QString &preferredFile,
                     const std::function<void(const GitCommitFile &, const DiffCallback &)> &loadFile);
    static void openWorkingTreeFile(RemoteFileAccess *access,
                                    const QByteArray &repoRoot,
                                    const QString &relativePath,
                                    bool isUntracked,
                                    QWidget *parent = nullptr);
    static void openWorkingTreeFiles(RemoteFileAccess *access,
                                     const QByteArray &repoRoot,
                                     const QList<GitStatusEntry> &entries,
                                     const QString &title,
                                     QWidget *parent = nullptr);
    static void openCommit(RemoteFileAccess *access,
                           const QByteArray &repoRoot,
                           const QString &commitHash,
                           const QString &preferredFile = {},
                           QWidget *parent = nullptr);
    static void openCommitFile(RemoteFileAccess *access,
                               const QByteArray &repoRoot,
                               const QString &commitHash,
                               const QString &relativePath,
                               QWidget *parent = nullptr);

    void setDocument(const GitDiffDocument &document);
    void setMessage(const QString &message);

private:
    explicit GitDiffDialog(QWidget *parent = nullptr);
    void setupSingleLayout();
    void setupMultiLayout(bool withCommitHeader);
    void loadWorkingTreeFile(int row);

    QPointer<RemoteFileAccess> access_;
    QByteArray repoRoot_;
    QList<GitStatusEntry> statusEntries_;
    quint64 requestToken_ = 0;

    QLabel *commitHeader_ = nullptr;
    QListWidget *fileList_ = nullptr;
    GitDiffView *diffView_ = nullptr;
};

class GitHistoryDialog : public QDialog {
    Q_OBJECT
public:
    static void openPathHistory(RemoteFileAccess *access,
                                const QByteArray &repoRoot,
                                const QString &relativePath,
                                QWidget *parent = nullptr);
    static void openSelectionHistory(RemoteFileAccess *access,
                                     const QByteArray &repoRoot,
                                     const QString &relativePath,
                                     int startLine,
                                     int endLine,
                                     QWidget *parent = nullptr);

private:
    GitHistoryDialog(RemoteFileAccess *access,
                     QByteArray repoRoot,
                     QString relativePath,
                     bool selectionMode,
                     QWidget *parent = nullptr);
    void loadCommits();
    void loadNextPage();
    void searchPaths();
    void applyFilter(int firstRow = 0);
    void onCommitSelected();
    void openCommitFileDiff(int row);
    void updateCommitHeader(const GitCommitInfo &commit);
    void showStatusMessage(const QString &message, bool loading = false);

    QPointer<RemoteFileAccess> access_;
    QByteArray repoRoot_;
    QString relativePath_;
    bool selectionMode_ = false;
    int selectionStart_ = 0;
    int selectionEnd_ = 0;
    quint64 historyRequestToken_ = 0;
    QString revision_;
    bool loadingPage_ = false;
    QTimer *filterTimer_ = nullptr;
    int filterRow_ = 0;

    QList<GitHistoryEntry> entries_;
    QString currentCommitHash_;
    QList<GitCommitFile> currentCommitFiles_;

    QLineEdit *filterEdit_ = nullptr;
    QTreeWidget *commitTree_ = nullptr;
    QLabel *commitDetails_ = nullptr;
    QLabel *filesHeader_ = nullptr;
    QListWidget *fileList_ = nullptr;
    GitDiffView *diffView_ = nullptr;
};

class GitCommitDialog : public QDialog {
    Q_OBJECT
public:
    GitCommitDialog(RemoteFileAccess *access,
                    QByteArray repoRoot,
                    QStringList preselectPrefixes,
                    QWidget *parent = nullptr);

signals:
    void committed();

private:
    void reloadStatus();
    void loadSelectedDiff();
    void updateCommitState();
    void performCommit();
    [[nodiscard]] bool matchesPreselect(const QString &path) const;

    QPointer<RemoteFileAccess> access_;
    QByteArray repoRoot_;
    QStringList preselectPrefixes_;
    QList<GitStatusEntry> entries_;
    quint64 diffToken_ = 0;
    bool busy_ = false;

    QListWidget *fileList_ = nullptr;
    GitDiffView *diffView_ = nullptr;
    QPlainTextEdit *messageEdit_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QPushButton *commitButton_ = nullptr;
    QPushButton *refreshButton_ = nullptr;
};

namespace GitActions {

void showPathDiff(QWidget *parent,
                  RemoteFileAccess *access,
                  const QByteArray &path,
                  bool isDirectory);

void showEditorDiff(QWidget *parent,
                    RemoteFileAccess *access,
                    const QByteArray &path,
                    const QString &currentEditorText,
                    bool hasUnsavedChanges);

void showTreeHistory(QWidget *parent,
                     RemoteFileAccess *access,
                     const QByteArray &path,
                     bool isDirectory);

void showSelectionHistory(QWidget *parent,
                          RemoteFileAccess *access,
                          const QByteArray &path,
                          int startLine,
                          int endLine);

void showCommitDetails(QWidget *parent,
                       RemoteFileAccess *access,
                       const QByteArray &filePath,
                       const QString &commitHash);

void openCommitDialog(QWidget *parent,
                      RemoteFileAccess *access,
                      const QList<QByteArray> &paths,
                      bool firstIsDirectory,
                      const std::function<void()> &onCommitted = {});

} // namespace GitActions

#endif // QSHELL_GIT_DIALOGS_H
