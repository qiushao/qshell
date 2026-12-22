#include "GitClient.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <cctype>
#include <vector>

namespace {
constexpr auto summaryFormat = "--pretty=format:%H%x1f%h%x1f%an%x1f%ai%x1f%s%x00";
constexpr auto logFormat = "--pretty=format:%H%x1f%h%x1f%an%x1f%ai%x1f%s%x1f%b%x00";
constexpr qsizetype maxLcsCells = 4000000;

bool isWindowsDriveRoot(const QByteArray &path) {
    return path.size() == 3 && std::isalpha(static_cast<unsigned char>(path.at(0))) != 0 &&
           path.at(1) == ':' && path.at(2) == '/';
}

QString formatIsoDate(const QString &raw) {
    QString trimmed = raw.trimmed();
    if (trimmed.size() >= 16) {
        return trimmed.left(16);
    }
    return trimmed;
}

QString decodeOutput(const QByteArray &data) {
    return QString::fromUtf8(data);
}

QStringList splitLines(const QString &text) {
    if (text.isEmpty()) {
        return {};
    }
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    QStringList lines = normalized.split(QLatin1Char('\n'));
    if (!lines.isEmpty() && normalized.endsWith(QLatin1Char('\n'))) {
        lines.removeLast();
    }
    return lines;
}

void flushDiffBlock(QStringList &removed,
                    QStringList &added,
                    int &leftLine,
                    int &rightLine,
                    GitDiffDocument &doc) {
    const qsizetype paired = qMin(removed.size(), added.size());
    for (qsizetype i = 0; i < paired; ++i) {
        doc.rows.append({GitDiffRow::Kind::Modified, leftLine++, rightLine++, removed.at(i), added.at(i)});
        ++doc.deletedLines;
        ++doc.addedLines;
    }
    for (qsizetype i = paired; i < removed.size(); ++i) {
        doc.rows.append({GitDiffRow::Kind::Deleted, leftLine++, 0, removed.at(i), {}});
        ++doc.deletedLines;
    }
    for (qsizetype i = paired; i < added.size(); ++i) {
        doc.rows.append({GitDiffRow::Kind::Added, 0, rightLine++, {}, added.at(i)});
        ++doc.addedLines;
    }
    removed.clear();
    added.clear();
}

bool isUnbornHeadError(const RemoteCommandResult &result) {
    const QString err = decodeOutput(result.standardError).toLower();
    return err.contains(QStringLiteral("ambiguous argument 'head'")) ||
           err.contains(QStringLiteral("unknown revision")) ||
           err.contains(QStringLiteral("bad revision 'head'")) ||
           err.contains(QStringLiteral("needed a single revision")) ||
           err.contains(QStringLiteral("does not have any commits yet"));
}

bool isNotGitRepoError(const RemoteCommandResult &result) {
    const QString err = decodeOutput(result.standardError).toLower();
    return err.contains(QStringLiteral("not a git repository"));
}

QString gitTr(const char *source) {
    return QCoreApplication::translate("GitClient", source);
}
} // namespace

QString GitStatusEntry::statusBadge() const {
    if (isUntracked()) {
        return QStringLiteral("?");
    }
    if (indexStatus == u'U' || workTreeStatus == u'U') {
        return QStringLiteral("U");
    }
    if (indexStatus == u'R' || workTreeStatus == u'R') {
        return QStringLiteral("R");
    }
    if (indexStatus == u'A') {
        return QStringLiteral("A");
    }
    if (indexStatus == u'D' || workTreeStatus == u'D') {
        return QStringLiteral("D");
    }
    if (indexStatus == u'M' || workTreeStatus == u'M') {
        return QStringLiteral("M");
    }
    const QString combined = QString(indexStatus) + workTreeStatus;
    return combined.trimmed();
}

namespace GitClient {

QByteArray normalizePath(QByteArray path) {
    path.replace('\\', '/');
    while (path.size() > 1 && path.endsWith('/') && !isWindowsDriveRoot(path)) {
        path.chop(1);
    }
    return path;
}

QByteArray workingDirectoryForPath(const QByteArray &path, bool isDirectory) {
    QByteArray normalized = normalizePath(path);
    if (isDirectory || normalized.isEmpty()) {
        return normalized;
    }
    const qsizetype slash = normalized.lastIndexOf('/');
    if (slash < 0) {
        return normalized;
    }
    if (slash == 0) {
        return QByteArrayLiteral("/");
    }
    if (slash == 2 && normalized.at(1) == ':') {
        return normalized.left(3);
    }
    return normalized.left(slash);
}

QString relativePathInRepo(const QByteArray &repoRoot, const QByteArray &absolutePath) {
    const QByteArray root = normalizePath(repoRoot);
    const QByteArray target = normalizePath(absolutePath);
    if (root.isEmpty() || target.isEmpty()) {
        return {};
    }
    const bool caseInsensitive = root.size() >= 2 && root.at(1) == ':';
    const Qt::CaseSensitivity sensitivity = caseInsensitive ? Qt::CaseInsensitive : Qt::CaseSensitive;
    const QString rootStr = QString::fromUtf8(root);
    const QString targetStr = QString::fromUtf8(target);
    if (targetStr.compare(rootStr, sensitivity) == 0) {
        return {};
    }
    const QString prefix = rootStr.endsWith(QLatin1Char('/')) ? rootStr : rootStr + QLatin1Char('/');
    if (targetStr.startsWith(prefix, sensitivity)) {
        return targetStr.mid(prefix.size());
    }
    return {};
}

QString formatCommandError(const RemoteCommandResult &result) {
    if (!result.transportError.isEmpty()) {
        return result.transportError;
    }
    if (isNotGitRepoError(result)) {
        return gitTr("Not a Git repository.");
    }
    QString stderrText = decodeOutput(result.standardError).trimmed();
    if (!stderrText.isEmpty()) {
        return stderrText;
    }
    QString stdoutText = decodeOutput(result.standardOutput).trimmed();
    if (!stdoutText.isEmpty()) {
        return stdoutText;
    }
    return gitTr("Git command failed (exit code %1).").arg(result.exitCode);
}

QList<GitStatusEntry> parseStatusPorcelainZ(const QByteArray &output) {
    QList<GitStatusEntry> entries;
    const QList<QByteArray> tokens = output.split('\0');
    for (qsizetype i = 0; i < tokens.size(); ++i) {
        const QByteArray &token = tokens.at(i);
        if (token.size() < 4 || token.at(2) != ' ') {
            continue;
        }
        GitStatusEntry entry;
        entry.indexStatus = QLatin1Char(token.at(0));
        entry.workTreeStatus = QLatin1Char(token.at(1));
        entry.path = QString::fromUtf8(token.mid(3));
        if ((entry.indexStatus == u'R' || entry.indexStatus == u'C' ||
             entry.workTreeStatus == u'R' || entry.workTreeStatus == u'C') &&
            i + 1 < tokens.size()) {
            entry.originalPath = QString::fromUtf8(tokens.at(++i));
        }
        entries.append(std::move(entry));
    }
    return entries;
}

QList<GitHistoryEntry> parseLogOutput(const QByteArray &output) {
    QList<GitHistoryEntry> entries;
    // With -z, a second NUL after the header or final path separates commits.
    qsizetype start = 0;
    while (start < output.size()) {
        const auto end = output.indexOf(QByteArrayLiteral("\0\0"), start);
        const auto record = output.mid(start, end < 0 ? -1 : end - start);
        start = end < 0 ? output.size() : end + 2;
        const auto headerEnd = record.indexOf('\0');
        const auto fields = (headerEnd < 0 ? record : record.left(headerEnd)).split('\x1f');
        if (fields.size() < 5) {
            continue;
        }
        GitHistoryEntry entry;
        auto &commit = entry.commit;
        commit.hash = QString::fromUtf8(fields.at(0)).trimmed();
        commit.shortHash = QString::fromUtf8(fields.at(1)).trimmed();
        commit.author = QString::fromUtf8(fields.at(2)).trimmed();
        commit.date = formatIsoDate(QString::fromUtf8(fields.at(3)));
        commit.subject = QString::fromUtf8(fields.at(4)).trimmed();
        if (fields.size() >= 6) {
            commit.body = QString::fromUtf8(fields.at(5)).trimmed();
        }
        if (!commit.hash.isEmpty()) {
            if (headerEnd >= 0) {
                entry.files = parseCommitFilesZ(record.mid(headerEnd + 1));
            }
            entries.append(std::move(entry));
        }
    }
    return entries;
}

QList<GitCommitFile> parseCommitFilesZ(const QByteArray &output) {
    QList<GitCommitFile> files;
    const QList<QByteArray> tokens = output.split('\0');
    qsizetype i = 0;
    while (i < tokens.size()) {
        const QByteArray &statusToken = tokens.at(i);
        if (statusToken.isEmpty()) {
            ++i;
            continue;
        }
        const QString status = QString::fromUtf8(statusToken).trimmed();
        if (i + 1 >= tokens.size()) {
            break;
        }
        GitCommitFile file;
        file.status = status.left(1);
        if ((file.status == QStringLiteral("R") || file.status == QStringLiteral("C")) &&
            i + 2 < tokens.size()) {
            file.originalPath = QString::fromUtf8(tokens.at(i + 1));
            file.path = QString::fromUtf8(tokens.at(i + 2));
            i += 3;
        } else {
            file.path = QString::fromUtf8(tokens.at(i + 1));
            i += 2;
        }
        if (!file.path.isEmpty()) {
            files.append(std::move(file));
        }
    }
    return files;
}

QList<GitBlameLine> parseBlamePorcelain(const QByteArray &output) {
    QList<GitBlameLine> result;
    struct CommitMeta {
        QString author;
        QString date;
        QString dateTime;
        QString summary;
    };
    QHash<QString, CommitMeta> cache;
    const QStringList lines = splitLines(decodeOutput(output));
    static const QRegularExpression headerRe(QStringLiteral(R"(^([0-9a-f]{40})\s+\d+\s+(\d+)(?:\s+\d+)?$)"));

    QString currentHash;
    int currentLine = 0;
    CommitMeta currentMeta;
    bool inBlock = false;
    for (const QString &line : lines) {
        if (!inBlock) {
            const auto match = headerRe.match(line);
            if (!match.hasMatch()) {
                continue;
            }
            currentHash = match.captured(1);
            currentLine = match.captured(2).toInt();
            currentMeta = cache.value(currentHash);
            inBlock = true;
            continue;
        }
        if (line.startsWith(QLatin1Char('\t'))) {
            cache.insert(currentHash, currentMeta);
            GitBlameLine blame;
            blame.lineNumber = currentLine;
            blame.hash = currentHash;
            blame.shortHash = currentHash.left(7);
            blame.uncommitted = std::all_of(currentHash.cbegin(), currentHash.cend(),
                                            [](QChar ch) { return ch == u'0'; });
            blame.author = blame.uncommitted ? gitTr("Not Committed Yet") : currentMeta.author;
            blame.date = currentMeta.date;
            blame.dateTime = currentMeta.dateTime;
            blame.summary = currentMeta.summary;
            result.append(std::move(blame));
            inBlock = false;
            continue;
        }
        if (line.startsWith(QStringLiteral("author "))) {
            currentMeta.author = line.mid(7).trimmed();
        } else if (line.startsWith(QStringLiteral("author-time "))) {
            bool ok = false;
            const qint64 secs = line.mid(12).trimmed().toLongLong(&ok);
            if (ok) {
                const QDateTime dt = QDateTime::fromSecsSinceEpoch(secs);
                currentMeta.date = dt.toString(QStringLiteral("yyyy-MM-dd"));
                currentMeta.dateTime = dt.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            }
        } else if (line.startsWith(QStringLiteral("summary "))) {
            currentMeta.summary = line.mid(8).trimmed();
        }
    }
    return result;
}

GitDiffDocument parseUnifiedDiff(const QByteArray &output,
                                 const QString &leftTitle,
                                 const QString &rightTitle,
                                 const QString &filePath) {
    GitDiffDocument doc;
    doc.leftTitle = leftTitle;
    doc.rightTitle = rightTitle;
    doc.filePaths.insert(0, filePath);
    const QString text = decodeOutput(output);
    const QStringList lines = splitLines(text);
    static const QRegularExpression hunkRe(QStringLiteral(R"(^@@\s+-(\d+)(?:,(\d+))?\s+\+(\d+)(?:,(\d+))?\s+@@(.*)$)"));

    bool inHunk = false;
    int leftLine = 0;
    int rightLine = 0;
    QStringList removed;
    QStringList added;

    for (const QString &line : lines) {
        if (line.startsWith(QStringLiteral("Binary files ")) || line == QStringLiteral("GIT binary patch")) {
            doc.binary = true;
            doc.notice = gitTr("Binary file differs.");
            return doc;
        }
        if (line.startsWith(QStringLiteral("@@ "))) {
            flushDiffBlock(removed, added, leftLine, rightLine, doc);
            const auto match = hunkRe.match(line);
            if (match.hasMatch()) {
                const int nextLeft = match.captured(1).toInt();
                const int nextRight = match.captured(3).toInt();
                if (inHunk && (nextLeft > leftLine || nextRight > rightLine)) {
                    doc.rows.append({GitDiffRow::Kind::HunkHeader, 0, 0, line, line});
                }
                leftLine = nextLeft;
                rightLine = nextRight;
                inHunk = true;
            }
            continue;
        }
        if (!inHunk) {
            continue;
        }
        if (line.startsWith(QStringLiteral("diff --git "))) {
            flushDiffBlock(removed, added, leftLine, rightLine, doc);
            inHunk = false;
            continue;
        }
        if (line.startsWith(QStringLiteral("\\ No newline at end of file"))) {
            continue;
        }
        if (line.startsWith(QLatin1Char('-'))) {
            removed.append(line.mid(1));
        } else if (line.startsWith(QLatin1Char('+'))) {
            added.append(line.mid(1));
        } else if (line.startsWith(QLatin1Char(' '))) {
            flushDiffBlock(removed, added, leftLine, rightLine, doc);
            const QString content = line.mid(1);
            doc.rows.append({GitDiffRow::Kind::Context, leftLine++, rightLine++, content, content});
        }
    }
    flushDiffBlock(removed, added, leftLine, rightLine, doc);
    if (doc.rows.isEmpty()) {
        doc.notice = gitTr("No differences.");
    }
    return doc;
}

GitDiffDocument buildTextDiff(const QString &leftContent,
                              const QString &rightContent,
                              const QString &leftTitle,
                              const QString &rightTitle,
                              const QString &filePath) {
    GitDiffDocument doc;
    doc.leftTitle = leftTitle;
    doc.rightTitle = rightTitle;
    doc.filePaths.insert(0, filePath);
    const QStringList leftLines = splitLines(leftContent);
    const QStringList rightLines = splitLines(rightContent);

    qsizetype prefix = 0;
    const qsizetype minSize = qMin(leftLines.size(), rightLines.size());
    while (prefix < minSize && leftLines.at(prefix) == rightLines.at(prefix)) {
        ++prefix;
    }
    qsizetype suffix = 0;
    while (suffix < (minSize - prefix) &&
           leftLines.at(leftLines.size() - 1 - suffix) == rightLines.at(rightLines.size() - 1 - suffix)) {
        ++suffix;
    }

    int leftNum = 1;
    int rightNum = 1;
    for (qsizetype i = 0; i < prefix; ++i) {
        doc.rows.append({GitDiffRow::Kind::Context, leftNum++, rightNum++, leftLines.at(i), rightLines.at(i)});
    }

    const qsizetype leftMidCount = leftLines.size() - prefix - suffix;
    const qsizetype rightMidCount = rightLines.size() - prefix - suffix;
    if (leftMidCount > 0 || rightMidCount > 0) {
        QStringList removed;
        QStringList added;
        if (leftMidCount == 0) {
            for (qsizetype j = 0; j < rightMidCount; ++j) {
                added.append(rightLines.at(prefix + j));
            }
            flushDiffBlock(removed, added, leftNum, rightNum, doc);
        } else if (rightMidCount == 0) {
            for (qsizetype i = 0; i < leftMidCount; ++i) {
                removed.append(leftLines.at(prefix + i));
            }
            flushDiffBlock(removed, added, leftNum, rightNum, doc);
        } else if (leftMidCount * rightMidCount <= maxLcsCells) {
            const auto rows = static_cast<size_t>(leftMidCount + 1);
            const auto cols = static_cast<size_t>(rightMidCount + 1);
            std::vector<int> dp(rows * cols, 0);
            for (qsizetype i = leftMidCount - 1; i >= 0; --i) {
                for (qsizetype j = rightMidCount - 1; j >= 0; --j) {
                    const size_t idx = static_cast<size_t>(i) * cols + static_cast<size_t>(j);
                    if (leftLines.at(prefix + i) == rightLines.at(prefix + j)) {
                        dp[idx] = dp[(static_cast<size_t>(i) + 1) * cols + static_cast<size_t>(j) + 1] + 1;
                    } else {
                        dp[idx] = qMax(dp[(static_cast<size_t>(i) + 1) * cols + static_cast<size_t>(j)],
                                       dp[static_cast<size_t>(i) * cols + static_cast<size_t>(j) + 1]);
                    }
                }
            }
            qsizetype i = 0;
            qsizetype j = 0;
            while (i < leftMidCount && j < rightMidCount) {
                if (leftLines.at(prefix + i) == rightLines.at(prefix + j)) {
                    flushDiffBlock(removed, added, leftNum, rightNum, doc);
                    const QString &line = leftLines.at(prefix + i);
                    doc.rows.append({GitDiffRow::Kind::Context, leftNum++, rightNum++, line, line});
                    ++i;
                    ++j;
                } else if (dp[(static_cast<size_t>(i) + 1) * cols + static_cast<size_t>(j)] >=
                           dp[static_cast<size_t>(i) * cols + static_cast<size_t>(j) + 1]) {
                    removed.append(leftLines.at(prefix + i));
                    ++i;
                } else {
                    added.append(rightLines.at(prefix + j));
                    ++j;
                }
            }
            while (i < leftMidCount) {
                removed.append(leftLines.at(prefix + i++));
            }
            while (j < rightMidCount) {
                added.append(rightLines.at(prefix + j++));
            }
            flushDiffBlock(removed, added, leftNum, rightNum, doc);
        } else {
            for (qsizetype i = 0; i < leftMidCount; ++i) {
                removed.append(leftLines.at(prefix + i));
            }
            for (qsizetype j = 0; j < rightMidCount; ++j) {
                added.append(rightLines.at(prefix + j));
            }
            flushDiffBlock(removed, added, leftNum, rightNum, doc);
        }
    }

    for (qsizetype i = 0; i < suffix; ++i) {
        const QString &line = leftLines.at(leftLines.size() - suffix + i);
        doc.rows.append({GitDiffRow::Kind::Context, leftNum++, rightNum++, line, line});
    }
    if (doc.addedLines == 0 && doc.deletedLines == 0) {
        doc.notice = gitTr("No differences.");
    }
    return doc;
}

void resolveRepoRoot(RemoteFileAccess *access,
                     const QByteArray &workingDirectory,
                     QObject *context,
                     const std::function<void(const QByteArray &repoRoot, const QString &error)> &callback) {
    if (access == nullptr || !access->supportsVersionControl()) {
        if (callback) {
            callback({}, gitTr("Git commands are not supported in this session."));
        }
        return;
    }
    access->executeGitCommand(
            workingDirectory,
            {QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel")},
            context,
            [callback](const RemoteCommandResult &result) {
                if (!callback) {
                    return;
                }
                if (!result.transportError.isEmpty() || result.exitCode != 0) {
                    callback({}, formatCommandError(result));
                    return;
                }
                const QByteArray root = normalizePath(result.standardOutput.trimmed());
                if (root.isEmpty()) {
                    callback({}, gitTr("Not a Git repository."));
                    return;
                }
                callback(root, {});
            });
}

void fetchStatus(RemoteFileAccess *access,
                 const QByteArray &repoRoot,
                 const QStringList &relativePaths,
                 QObject *context,
                 const std::function<void(const QList<GitStatusEntry> &entries, const QString &error)> &callback) {
    if (access == nullptr) {
        return;
    }
    QStringList args{QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("-z"),
                     QStringLiteral("-uall")};
    if (!relativePaths.isEmpty()) {
        args << QStringLiteral("--");
        args.append(relativePaths);
    }
    access->executeGitCommand(repoRoot, args, context, [callback](const RemoteCommandResult &result) {
        if (!callback) {
            return;
        }
        if (!result.transportError.isEmpty() || result.exitCode != 0) {
            callback({}, formatCommandError(result));
            return;
        }
        callback(parseStatusPorcelainZ(result.standardOutput), {});
    });
}

void fetchFileDiffAgainstHead(RemoteFileAccess *access,
                              const QByteArray &repoRoot,
                              const QString &relativePath,
                              bool isUntracked,
                              QObject *context,
                              const std::function<void(const GitDiffDocument &doc, const QString &error)> &callback) {
    if (access == nullptr) {
        return;
    }
    const QString leftTitle = isUntracked ? gitTr("(New file)") : QStringLiteral("HEAD: %1").arg(relativePath);
    const QString rightTitle = gitTr("Working Tree: %1").arg(relativePath);
    if (isUntracked) {
        const QStringList args{QStringLiteral("diff"), QStringLiteral("--no-index"), QStringLiteral("--no-color"),
                               QStringLiteral("-U999999"), QStringLiteral("--"), QStringLiteral("/dev/null"),
                               relativePath};
        access->executeGitCommand(repoRoot, args, context,
                                  [callback, leftTitle, rightTitle, relativePath](const RemoteCommandResult &result) {
                                      if (!callback) {
                                          return;
                                      }
                                      if (!result.transportError.isEmpty() ||
                                          (result.exitCode != 0 && result.exitCode != 1)) {
                                          callback({}, formatCommandError(result));
                                          return;
                                      }
                                      callback(parseUnifiedDiff(result.standardOutput, leftTitle, rightTitle,
                                                                relativePath), {});
                                  });
        return;
    }

    const QStringList args{QStringLiteral("diff"), QStringLiteral("--no-color"), QStringLiteral("-U999999"),
                           QStringLiteral("HEAD"), QStringLiteral("--"), relativePath};
    access->executeGitCommand(
            repoRoot, args, context,
            [access, repoRoot, relativePath, context, callback, leftTitle, rightTitle](const RemoteCommandResult &result) {
                if (!callback) {
                    return;
                }
                if (result.transportError.isEmpty() && result.exitCode == 0) {
                    callback(parseUnifiedDiff(result.standardOutput, leftTitle, rightTitle, relativePath), {});
                    return;
                }
                if (result.transportError.isEmpty() && isUnbornHeadError(result)) {
                    const QStringList fallbackArgs{QStringLiteral("diff"), QStringLiteral("--no-color"),
                                                   QStringLiteral("-U999999"), QStringLiteral("--cached"),
                                                   QStringLiteral("--"), relativePath};
                    access->executeGitCommand(
                            repoRoot, fallbackArgs, context,
                            [callback, rightTitle, relativePath](const RemoteCommandResult &fallbackResult) {
                                if (!fallbackResult.transportError.isEmpty() || fallbackResult.exitCode != 0) {
                                    callback({}, formatCommandError(fallbackResult));
                                    return;
                                }
                                callback(parseUnifiedDiff(fallbackResult.standardOutput, gitTr("(Empty)"), rightTitle,
                                                          relativePath),
                                         {});
                            });
                    return;
                }
                callback({}, formatCommandError(result));
            });
}

void fetchHeadFileContent(RemoteFileAccess *access,
                          const QByteArray &repoRoot,
                          const QString &relativePath,
                          QObject *context,
                          const std::function<void(bool existsInHead, const QString &content, const QString &error)> &callback) {
    if (access == nullptr) {
        return;
    }
    const QStringList args{QStringLiteral("show"), QStringLiteral("HEAD:%1").arg(relativePath)};
    access->executeGitCommand(repoRoot, args, context, [callback](const RemoteCommandResult &result) {
        if (!callback) {
            return;
        }
        if (!result.transportError.isEmpty()) {
            callback(false, {}, result.transportError);
            return;
        }
        if (result.exitCode != 0) {
            const QString err = decodeOutput(result.standardError).toLower();
            if (isUnbornHeadError(result) || err.contains(QStringLiteral("does not exist in 'head'")) ||
                err.contains(QStringLiteral("exists on disk, but not in 'head'")) ||
                err.contains(QStringLiteral("invalid object name 'head'"))) {
                callback(false, {}, {});
                return;
            }
            callback(false, {}, formatCommandError(result));
            return;
        }
        callback(true, decodeOutput(result.standardOutput), {});
    });
}

void fetchHistoryHead(RemoteFileAccess *access,
                      const QByteArray &repoRoot,
                      QObject *context,
                      const std::function<void(const QString &revision, const QString &error)> &callback) {
    access->executeGitCommand(repoRoot, {QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("HEAD")},
                              context, [callback](const RemoteCommandResult &result) {
        if (result.transportError.isEmpty() && result.exitCode == 0) {
            callback(QString::fromLatin1(result.standardOutput.trimmed()), {});
        } else if (result.transportError.isEmpty() && isUnbornHeadError(result)) {
            callback({}, {});
        } else {
            callback({}, formatCommandError(result));
        }
    });
}

void fetchHistoryFiles(RemoteFileAccess *access,
                       const QByteArray &repoRoot,
                       const QStringList &hashes,
                       QObject *context,
                       const std::function<void(const QList<GitHistoryEntry> &entries, const QString &error)> &callback) {
    QStringList args{QStringLiteral("log"), QStringLiteral("--no-walk=unsorted"), QStringLiteral("--no-color"),
                     QString::fromLatin1(logFormat), QStringLiteral("--name-status"), QStringLiteral("-z")};
    args << hashes;
    access->executeGitCommand(repoRoot, args, context, [callback](const RemoteCommandResult &result) {
        if (!result.transportError.isEmpty() || result.exitCode != 0) {
            callback({}, formatCommandError(result));
            return;
        }
        auto entries = parseLogOutput(result.standardOutput);
        // SSH may cut off a record. The caller resumes at the first incomplete commit.
        if (result.standardOutputTruncated && !entries.isEmpty()) {
            entries.removeLast();
        }
        if (entries.isEmpty()) {
            callback({}, gitTr("Unable to load commit details."));
            return;
        }
        callback(entries, {});
    });
}

void fetchHistoryPage(RemoteFileAccess *access,
                      const QByteArray &repoRoot,
                      const QString &revision,
                      const QString &relativePath,
                      int startLine,
                      int endLine,
                      int skip,
                      QObject *context,
                      const std::function<void(const QList<GitHistoryEntry> &entries, bool more, const QString &error)> &callback) {
    if (access == nullptr || !callback) {
        return;
    }
    const bool selection = startLine > 0;
    const int pageSize = selection || skip == 0 ? 100 : 1000;
    QStringList args{QStringLiteral("log"), QStringLiteral("--no-color"),
                     QStringLiteral("--skip=%1").arg(skip), QStringLiteral("--max-count=%1").arg(pageSize)};
    if (!selection) {
        args << QString::fromLatin1(summaryFormat) << QStringLiteral("--no-patch") << QStringLiteral("-z") << revision;
        if (!relativePath.isEmpty()) {
            args << QStringLiteral("--") << relativePath;
        }
        access->executeGitCommand(repoRoot, args, context, [callback, pageSize](const RemoteCommandResult &result) {
            if (!result.transportError.isEmpty() || result.exitCode != 0) {
                callback({}, false, formatCommandError(result));
                return;
            }
            auto entries = parseLogOutput(result.standardOutput);
            if (result.standardOutputTruncated && entries.size() > 1) {
                entries.removeLast();
            }
            callback(entries, entries.size() == pageSize || result.standardOutputTruncated, {});
        });
        return;
    }

    // -L cannot be combined with --name-status. Fetch the commits in selection order after reading their patches.
    args << QStringLiteral("--pretty=format:%H%x00") << QStringLiteral("-z")
         << QStringLiteral("-L") << QStringLiteral("%1,%2:%3").arg(startLine).arg(endLine).arg(relativePath)
         << revision;
    access->executeGitCommand(repoRoot, args, context,
            [access, repoRoot, context, callback, pageSize](const RemoteCommandResult &result) {
        if (!result.transportError.isEmpty() || result.exitCode != 0) {
            callback({}, false, formatCommandError(result));
            return;
        }
        const auto parts = result.standardOutput.split('\0');
        auto count = parts.size() / 2;
        if (count == 0) {
            callback({}, false, {});
            return;
        }
        if (result.standardOutputTruncated && count > 1) {
            --count;
        }
        QStringList hashes;
        QHash<QString, QString> diffs;
        for (qsizetype i = 0; i < count; ++i) {
            const auto hash = QString::fromLatin1(parts.at(2 * i));
            hashes << hash;
            diffs.insert(hash, QString::fromUtf8(parts.at(2 * i + 1)));
        }
        const bool more = result.standardOutputTruncated || count == pageSize;
        fetchHistoryFiles(access, repoRoot, hashes, context,
                [callback, diffs, more](QList<GitHistoryEntry> entries, const QString &error) {
            for (auto &entry : entries) {
                entry.unifiedDiff = diffs.value(entry.commit.hash);
            }
            callback(entries, more || entries.size() < diffs.size(), error);
        });
    });
}

void fetchCommitDetails(RemoteFileAccess *access,
                        const QByteArray &repoRoot,
                        const QString &commitHash,
                        QObject *context,
                        const std::function<void(const GitCommitInfo &commit,
                                                 const QList<GitCommitFile> &files,
                                                 const QString &error)> &callback) {
    if (access == nullptr) {
        return;
    }
    const QStringList metaArgs{QStringLiteral("show"), QStringLiteral("-s"), QString::fromLatin1(logFormat), commitHash};
    access->executeGitCommand(
            repoRoot, metaArgs, context,
            [access, repoRoot, commitHash, context, callback](const RemoteCommandResult &metaResult) {
                if (!callback) {
                    return;
                }
                if (!metaResult.transportError.isEmpty() || metaResult.exitCode != 0) {
                    callback({}, {}, formatCommandError(metaResult));
                    return;
                }
                const auto parsed = parseLogOutput(metaResult.standardOutput);
                if (parsed.isEmpty()) {
                    callback({}, {}, gitTr("Unable to load commit details."));
                    return;
                }
                const GitCommitInfo &commit = parsed.first().commit;
                const QStringList filesArgs{QStringLiteral("diff-tree"), QStringLiteral("--root"),
                                            QStringLiteral("--no-commit-id"), QStringLiteral("--name-status"),
                                            QStringLiteral("-r"), QStringLiteral("-z"), commitHash};
                access->executeGitCommand(
                        repoRoot, filesArgs, context,
                        [callback, commit](const RemoteCommandResult &filesResult) {
                            if (!filesResult.transportError.isEmpty() || filesResult.exitCode != 0) {
                                callback(commit, {}, formatCommandError(filesResult));
                                return;
                            }
                            callback(commit, parseCommitFilesZ(filesResult.standardOutput), {});
                        });
            });
}

void fetchCommitFileDiff(RemoteFileAccess *access,
                         const QByteArray &repoRoot,
                         const QString &commitHash,
                         const QString &relativePath,
                         QObject *context,
                         const std::function<void(const GitDiffDocument &doc, const QString &error)> &callback) {
    if (access == nullptr) {
        return;
    }
    const QString shortHash = commitHash.left(7);
    const QString leftTitle = QStringLiteral("%1~1: %2").arg(shortHash, relativePath);
    const QString rightTitle = QStringLiteral("%1: %2").arg(shortHash, relativePath);
    const QStringList args{QStringLiteral("show"), QStringLiteral("--no-color"), QStringLiteral("--format="),
                           QStringLiteral("-U999999"), commitHash, QStringLiteral("--"), relativePath};
    access->executeGitCommand(repoRoot, args, context,
                              [callback, leftTitle, rightTitle, relativePath](const RemoteCommandResult &result) {
                                  if (!callback) {
                                      return;
                                  }
                                  if (!result.transportError.isEmpty() || result.exitCode != 0) {
                                      callback({}, formatCommandError(result));
                                      return;
                                  }
                                  callback(parseUnifiedDiff(result.standardOutput, leftTitle, rightTitle,
                                                            relativePath), {});
                              });
}

void fetchBlame(RemoteFileAccess *access,
                const QByteArray &repoRoot,
                const QString &relativePath,
                QObject *context,
                const std::function<void(const QList<GitBlameLine> &lines, const QString &error)> &callback) {
    if (access == nullptr) {
        return;
    }
    const QStringList args{QStringLiteral("blame"), QStringLiteral("--line-porcelain"),
                           QStringLiteral("--"), relativePath};
    access->executeGitCommand(repoRoot, args, context, [callback](const RemoteCommandResult &result) {
        if (!callback) {
            return;
        }
        if (!result.transportError.isEmpty() || result.exitCode != 0) {
            callback({}, formatCommandError(result));
            return;
        }
        callback(parseBlamePorcelain(result.standardOutput), {});
    });
}

void commitPaths(RemoteFileAccess *access,
                 const QByteArray &repoRoot,
                 const QStringList &relativePaths,
                 const QString &message,
                 QObject *context,
                 const std::function<void(const QString &output, const QString &error)> &callback) {
    if (access == nullptr) {
        return;
    }
    QStringList addArgs{QStringLiteral("add"), QStringLiteral("-A"), QStringLiteral("--")};
    addArgs.append(relativePaths);
    access->executeGitCommand(
            repoRoot, addArgs, context,
            [access, repoRoot, relativePaths, message, context, callback](const RemoteCommandResult &addResult) {
                if (!callback) {
                    return;
                }
                if (!addResult.transportError.isEmpty() || addResult.exitCode != 0) {
                    callback({}, formatCommandError(addResult));
                    return;
                }
                QStringList commitArgs{QStringLiteral("commit"), QStringLiteral("-m"), message,
                                       QStringLiteral("--only"), QStringLiteral("--")};
                commitArgs.append(relativePaths);
                access->executeGitCommand(
                        repoRoot, commitArgs, context,
                        [callback](const RemoteCommandResult &commitResult) {
                            if (!commitResult.transportError.isEmpty() || commitResult.exitCode != 0) {
                                callback({}, formatCommandError(commitResult));
                                return;
                            }
                            callback(decodeOutput(commitResult.standardOutput).trimmed(), {});
                        });
            });
}

} // namespace GitClient
