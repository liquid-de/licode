// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "project.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace licode {

// What a session works with, for licode-desktop's session panel
// (`licode app-server` context/*): the Git branch, the instruction files
// that apply, the runtime's memory for the folder and the MCP servers the
// person configured, each with whether it is active under Licode's
// restricted launch and why.
//
// Everything here only reads, except writeContextFile() and
// deleteContextFile(), which change only a file that
// collectSessionContext() listed as editable: instruction files and memory
// entries. Never credentials, settings or any other file in ~/.claude or
// ~/.codex. Editing a project file changes nothing about trust: Licode
// still launches the runtime restricted.

// `path` with the home folder shown as "~".
QString tildePath(const QString &path, const QString &home);

struct GitHead {
    bool repository = false;
    QString branch;      // "main"; empty when detached or unknown
    QString detachedAt;  // short commit ID when detached
    QString headFile;    // the HEAD file read, to watch for changes
};

// Reads .git/HEAD (or a worktree's HEAD) without running git.
GitHead readGitHead(const QString &gitRoot);

// Claude Code's folder name for a project under ~/.claude/projects/: the
// path with every character other than A-Z, a-z and 0-9 replaced by "-".
QString claudeProjectKey(const QString &path);

// The folder Claude Code keys a project's memory by: the main work tree
// for a linked Git worktree, else the Git root, else the launch folder.
QString claudeMemoryProject(const ProjectLocation &project);

struct ContextFile {
    QString id;          // stable within a session: "user/CLAUDE.md", "project/../AGENTS.md", "memory/notes.md"
    QString section;     // "instructions" or "memory"
    QString scope;       // "user" or "project"
    QString runtime;     // "claude" or "codex"
    QString kind;        // "instructions", "rules" or "memory"
    QString path;        // absolute
    QString display;     // "~/.claude/CLAUDE.md", "../CLAUDE.md", "notes.md"
    bool exists = false;
    QString status;      // "active", "inactive", "unverified" or "missing"
    QString reason;      // why, in a sentence
    qint64 size = -1;
    QString title;       // memory: the front matter's name, if any
    QString description; // memory: the front matter's description, if any
    bool deletable = false;
};

struct ConnectorInfo {
    QString name;
    QString transport;   // "stdio", "http", "sse", ... or "unknown"
    QString scope;       // "user", "local" (Claude's per-project entry in ~/.claude.json) or "project"
    QString source;      // where it is configured, e.g. "~/.claude.json"
    QString status;      // "inactive"
    QString reason;
};

struct SessionContextInput {
    ProjectLocation project;
    QList<ProjectSource> sources; // project configuration Claude Code would load
    QString home;                 // the runtime's HOME
    QString runtime = QStringLiteral("claude");
    bool scratch = false;
    bool trusted = false;
};

struct SessionContext {
    QList<ContextFile> instructions;
    QList<ContextFile> memory;
    QString memoryDir;
    bool memoryDirExists = false;
    QString memoryStatus;
    QString memoryReason;
    QList<ConnectorInfo> connectors;
    QStringList connectorNotes;
    bool canAddUserInstructions = false;
    const ContextFile *find(const QString &id) const;
};

SessionContext collectSessionContext(const SessionContextInput &input);

// Size limit for reading and writing one instruction or memory file.
inline constexpr qint64 kMaxContextFileBytes = 512 * 1024;

struct ContextFileContent {
    bool ok = false;
    QString error;
    QString content;           // redacted
    QByteArray sha256;         // hex of the bytes on disk; empty for a missing file
    bool redacted = false;     // redaction changed something
    bool editable = false;
    QString notEditableReason;
};

ContextFileContent readContextFile(const ContextFile &file);

struct ContextWriteResult {
    bool ok = false;
    QString kind;   // on failure: "changed_on_disk", "not_editable", "write_failed"
    QString message;
    QByteArray sha256;
};

// Replaces the file's contents (or creates a missing user instructions
// file) when its bytes still hash to `baseSha256` ("" for a file that must
// not exist yet). Refuses symbolic links, non-regular files, folders that
// resolve elsewhere and contents over the limit.
ContextWriteResult writeContextFile(const ContextFile &file, const QString &content, const QByteArray &baseSha256);

// Deletes a memory entry, under the same checks.
ContextWriteResult deleteContextFile(const ContextFile &file, const QByteArray &baseSha256);

} // namespace licode
