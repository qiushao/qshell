#pragma once

#include "core/RemoteFileAccess.h"
#include "ui/session/PlainTextEditor.h"

namespace SvnActions {

enum class ChangeAction { Commit, Revert, Diff };

void checkWorkingCopy(QObject *context, RemoteFileAccess *access, const QByteArray &directory,
                      const std::function<void(bool)> &callback);
void showChanges(QWidget *parent, RemoteFileAccess *access, const QList<QByteArray> &paths,
                 ChangeAction action, const std::function<void()> &onSuccess = {});
void addPaths(QWidget *parent, RemoteFileAccess *access, const QList<QByteArray> &paths,
              const std::function<void()> &onSuccess = {});
void showEditorDiff(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, const QString &text, const QByteArray &encoding);
void showCommitDetails(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, const QString &revision);
void showTreeHistory(QWidget *parent, RemoteFileAccess *access, const QByteArray &path);
void showSelectionHistory(QWidget *parent, RemoteFileAccess *access, const QByteArray &path, int first, int last,
                          const QString &unsavedText, const QByteArray &encoding);
void fetchBlame(QWidget *parent, RemoteFileAccess *access, const QByteArray &path,
                const std::function<void(const QList<PlainTextEditor::BlameAnnotation> &, const QString &)> &callback);

} // namespace SvnActions
