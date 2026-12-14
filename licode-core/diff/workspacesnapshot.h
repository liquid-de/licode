// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "diff/textdiff.h"

#include <QHash>
#include <QMap>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <memory>
#include <optional>

namespace licode {

class GitReader;

// Memory limits for diff snapshots (docs/PLAN.md, "Workspace changes and
// diffs"); settings.json `diffMaxFileBytes` and `diffMaxTotalBytes`.
struct DiffLimits {
    qint64 maxFileBytes = 1024 * 1024;        // larger files: metadata only
    qint64 maxTotalBytes = 64 * 1024 * 1024;  // all snapshot contents together
    int maxFiles = 100000;                    // files looked at outside Git
};

// One changed file in a diff view.
struct FileChange {
    QString path;          // relative to the work tree root, '/' separators
    QString status;        // "modified", "added", "deleted", "type changed"
    QString section;       // "session"; or "staged", "unstaged", "untracked"
    qint64 oldSize = -1;   // -1: unknown or absent
    qint64 newSize = -1;
    bool binary = false;
    bool hasTextDiff = false;
    TextDiff diff;         // when hasTextDiff; both sides redacted before comparison
    QString note;          // why no line comparison: binary, too large, budget, ...
};

struct DiffView {
    QString name;          // "Session" or "Working tree"
    bool available = true;
    QString unavailableReason;
    QList<FileChange> files;
    // A comparison is incomplete when some file could only be compared by
    // metadata (binary, too large, budget) or the file limit was reached.
    bool incomplete = false;
    QStringList notes;     // view-wide notes, e.g. the baseline's budget
    int added() const;
    int removed() const;
    bool countsComplete() const; // every file has line counts
};

// The session diff baseline: what the project's files looked like when the
// session started, kept in memory only.
//
// In Git: clean tracked files are kept as their Git object IDs (contents
// stay in Git's object store); files that differ from the index and
// untracked files that are not ignored are read into memory, within the
// limits. Tracked files are included even when an ignore rule matches
// them. Untracked build and dependency folders (build/, node_modules/, ...)
// and ignored files are left out. Outside Git: a filesystem snapshot with
// the same folder exclusions and the folder's top-level .gitignore.
//
// Capture only reads: no git command that writes or refreshes the index,
// and no project-defined filter or command runs (see GitReader).
class WorkspaceSnapshot
{
public:
    // `root`: the Git work tree root, or the launch folder outside Git.
    static WorkspaceSnapshot capture(const QString &root, bool git, const QProcessEnvironment &environment,
                                     const DiffLimits &limits = {});
    WorkspaceSnapshot();
    ~WorkspaceSnapshot();
    WorkspaceSnapshot(WorkspaceSnapshot &&) noexcept;
    WorkspaceSnapshot &operator=(WorkspaceSnapshot &&) noexcept;

    QString root() const { return m_root; }
    bool isGit() const { return m_git; }
    // Why the Working tree view is unavailable (empty when it is available).
    QString workingTreeUnavailableReason() const;
    QStringList captureNotes() const { return m_notes; }
    qint64 keptBytes() const { return m_keptBytes; }
    int fileCount() const { return int(m_files.size()); }

    // Net changes since capture, including edits by other processes.
    DiffView sessionView();
    // Current Git changes: staged, unstaged and untracked.
    DiffView workingTreeView();

    // Directory names never snapshotted when untracked.
    static const QStringList &excludedDirectoryNames();

private:
    struct FileState {
        bool exists = false;
        bool symlink = false;
        qint64 size = -1;
        QByteArray hash;      // GitReader::blobId of the contents
        QByteArray gitOid;    // contents equal this object in Git's store
        bool kept = false;    // contents held in memory
        QByteArray content;
        bool binary = false;
        QString omitted;      // why the contents are not available
    };

    QStringList candidatePaths(QString *note);
    FileState readState(const QString &path, qint64 *budget, bool keep, const QByteArray &indexOid);
    std::optional<QByteArray> contentOf(const FileState &state);
    FileChange compare(const QString &path, const QString &section, const FileState &before, const FileState &after,
                       qint64 *budget);

    QString m_root;
    bool m_git = false;
    QString m_gitError;
    QProcessEnvironment m_env;
    DiffLimits m_limits;
    std::unique_ptr<GitReader> m_reader;
    QMap<QString, FileState> m_files;
    QStringList m_notes;
    qint64 m_keptBytes = 0;
    QStringList m_ignorePatterns; // outside Git
};

} // namespace licode
