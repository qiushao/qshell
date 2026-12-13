#ifndef QSHELL_GIT_CLIENT_H
#define QSHELL_GIT_CLIENT_H

#include "core/RemoteFileAccess.h"
#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

class QObject;

struct GitStatusEntry {
    QString path;
    QString originalPath;
    QChar indexStatus = u' ';
    QChar workTreeStatus = u' ';

    [[nodiscard]] bool isUntracked() const { return indexStatus == u'?' && workTreeStatus == u'?'; }
    [[nodiscard]] bool isStaged() const { return indexStatus != u' ' && indexStatus != u'?'; }
    [[nodiscard]] bool hasWorkTreeChange() const { return workTreeStatus != u' '; }
    [[nodiscard]] bool isAddedOnly() const { return indexStatus == u'A'; }
    [[nodiscard]] QString statusBadge() const;
};

struct GitCommitInfo {
    QString hash;
    QString shortHash;
    QString author;
    QString date;
    QString subject;
    QString body;
};

struct GitCommitFile {
    QString status;
    QString path;
    QString originalPath;
};

struct GitSelectionHistoryEntry {
    GitCommitInfo commit;
    QString unifiedDiff;
};

struct GitBlameLine {
    int lineNumber = 0;
    QString hash;
    QString shortHash;
    QString author;
    QString date;
    QString dateTime;
    QString summary;
    bool uncommitted = false;
};

struct GitDiffRow {
    enum class Kind { Context, Added, Deleted, Modified, HunkHeader };
    Kind kind = Kind::Context;
    int leftLine = 0;
    int rightLine = 0;
    QString leftText;
    QString rightText;
};

struct GitDiffDocument {
    QList<GitDiffRow> rows;
    int addedLines = 0;
    int deletedLines = 0;
    bool binary = false;
    QString leftTitle;
    QString rightTitle;
    QString notice;
};

namespace GitClient {

QByteArray normalizePath(QByteArray path);
QByteArray workingDirectoryForPath(const QByteArray &path, bool isDirectory);
QString relativePathInRepo(const QByteArray &repoRoot, const QByteArray &absolutePath);
QString formatCommandError(const RemoteCommandResult &result);

QList<GitStatusEntry> parseStatusPorcelainZ(const QByteArray &output);
QList<GitCommitInfo> parseLogOutput(const QByteArray &output);
QList<GitCommitFile> parseCommitFilesZ(const QByteArray &output);
QList<GitSelectionHistoryEntry> parseSelectionLog(const QByteArray &output);
QList<GitBlameLine> parseBlamePorcelain(const QByteArray &output);
GitDiffDocument parseUnifiedDiff(const QByteArray &output,
                                 const QString &leftTitle,
                                 const QString &rightTitle);
GitDiffDocument buildTextDiff(const QString &leftContent,
                              const QString &rightContent,
                              const QString &leftTitle,
                              const QString &rightTitle);

void resolveRepoRoot(RemoteFileAccess *access,
                     const QByteArray &workingDirectory,
                     QObject *context,
                     const std::function<void(const QByteArray &repoRoot, const QString &error)> &callback);

void fetchStatus(RemoteFileAccess *access,
                 const QByteArray &repoRoot,
                 const QStringList &relativePaths,
                 QObject *context,
                 const std::function<void(const QList<GitStatusEntry> &entries, const QString &error)> &callback);

void fetchFileDiffAgainstHead(RemoteFileAccess *access,
                              const QByteArray &repoRoot,
                              const QString &relativePath,
                              bool isUntracked,
                              QObject *context,
                              const std::function<void(const GitDiffDocument &doc, const QString &error)> &callback);

void fetchHeadFileContent(RemoteFileAccess *access,
                          const QByteArray &repoRoot,
                          const QString &relativePath,
                          QObject *context,
                          const std::function<void(bool existsInHead, const QString &content, const QString &error)> &callback);

void fetchHistory(RemoteFileAccess *access,
                  const QByteArray &repoRoot,
                  const QString &relativePath,
                  int maxCount,
                  QObject *context,
                  const std::function<void(const QList<GitCommitInfo> &commits, const QString &error)> &callback);

void fetchSelectionHistory(RemoteFileAccess *access,
                           const QByteArray &repoRoot,
                           const QString &relativePath,
                           int startLine,
                           int endLine,
                           int maxCount,
                           QObject *context,
                           const std::function<void(const QList<GitSelectionHistoryEntry> &entries, const QString &error)> &callback);

void fetchCommitDetails(RemoteFileAccess *access,
                        const QByteArray &repoRoot,
                        const QString &commitHash,
                        QObject *context,
                        const std::function<void(const GitCommitInfo &commit,
                                                 const QList<GitCommitFile> &files,
                                                 const QString &error)> &callback);

void fetchCommitFileDiff(RemoteFileAccess *access,
                         const QByteArray &repoRoot,
                         const QString &commitHash,
                         const QString &relativePath,
                         QObject *context,
                         const std::function<void(const GitDiffDocument &doc, const QString &error)> &callback);

void fetchBlame(RemoteFileAccess *access,
                const QByteArray &repoRoot,
                const QString &relativePath,
                QObject *context,
                const std::function<void(const QList<GitBlameLine> &lines, const QString &error)> &callback);

void stagePaths(RemoteFileAccess *access,
                const QByteArray &repoRoot,
                const QStringList &relativePaths,
                QObject *context,
                const std::function<void(const QString &error)> &callback);

void commitPaths(RemoteFileAccess *access,
                 const QByteArray &repoRoot,
                 const QStringList &relativePaths,
                 const QString &message,
                 QObject *context,
                 const std::function<void(const QString &output, const QString &error)> &callback);

void rollbackEntries(RemoteFileAccess *access,
                     const QByteArray &repoRoot,
                     const QList<GitStatusEntry> &entries,
                     QObject *context,
                     const std::function<void(const QString &error)> &callback);

} // namespace GitClient

#endif // QSHELL_GIT_CLIENT_H
