// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"

#include <QJsonObject>
#include <QList>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <optional>

namespace licode {

// Read-only access to what the user's own Claude Code and Codex keep on
// disk: their session transcripts, the projects those sessions ran in, and
// user-level skills. Everything read is untrusted input:
//  - files are never written, renamed or locked, and symbolic links in the
//    session stores are not followed;
//  - sizes, counts and line lengths are capped, malformed lines skipped;
//  - only the record types Licode shows are kept (Claude: user, assistant,
//    custom-title and summary lines; Codex: session_meta, turn_context and
//    message/function_call response items). Other lines, such as Claude's
//    api-request lines that carry credential and account fields, are
//    dropped as soon as they are parsed;
//  - every text shown passes through Licode's redactor; private reasoning
//    (Claude thinking blocks, Codex reasoning items) is never read out.
struct RuntimeStores {
    QString claudeHome; // ~/.claude
    QString codexHome;  // ~/.codex (Licode never forwards CODEX_HOME)
    QString agentsHome; // ~/.agents

    // From the runtime environment's HOME, the same folders the runtimes
    // themselves use under Licode.
    static RuntimeStores fromEnvironment(const QProcessEnvironment &env);
};

struct ImportedSession {
    Runtime runtime = Runtime::Claude;
    QString id;             // Claude session id, Codex thread id
    QString project;        // the folder it ran in (absolute), may no longer exist
    bool projectExists = false;
    QString title;          // redacted, at most 120 characters
    QString startedAt;      // ISO-8601 as recorded
    QString updatedAt;
    int messages = 0;       // user and assistant messages
    QString runtimeVersion;
    QString model;

    QJsonObject toJson() const;
};

struct TranscriptEntry {
    QString role;      // "user", "assistant", "tool"
    QString text;      // redacted; a tool's input for "tool"
    QString tool;      // tool name for "tool"
    QString timestamp;
};

struct ImportedTranscript {
    ImportedSession session;
    QList<TranscriptEntry> entries;
    bool truncated = false; // caps reached; the rest is not shown

    QJsonObject toJson() const;
};

struct ImportedSkill {
    Runtime runtime = Runtime::Claude; // whose folder it lives in
    QString source;       // "~/.claude/skills", "~/.codex/skills", "~/.agents/skills"
    QString name;         // redacted
    QString description;  // redacted, at most 500 characters
    QString path;         // the skill's folder
    // Which runtimes Licode starts with this skill available:
    // Claude Code loads ~/.claude/skills itself (user setting source);
    // Codex loads ~/.codex/skills and ~/.agents/skills itself, and Licode
    // adds ~/.claude/skills with skills/extraRoots/set.
    QList<Runtime> availableTo;

    QJsonObject toJson() const;
};

struct ImportedProject {
    QString path;
    bool exists = false;
    QList<Runtime> runtimes;
    int sessions = 0;
    QString lastActivity;

    QJsonObject toJson() const;
};

struct ImportLimits {
    int maxFilesPerRuntime = 5000;
    qint64 maxFileBytes = 64 * 1024 * 1024;
    qint64 maxLineBytes = 8 * 1024 * 1024;
    int maxEntries = 2000;           // transcript entries returned
    int maxEntryChars = 8000;        // per entry
};

// Most recent first.
QList<ImportedSession> listImportedSessions(const RuntimeStores &stores, std::optional<Runtime> runtime = std::nullopt,
                                            const ImportLimits &limits = {});
std::optional<ImportedTranscript> readImportedTranscript(const RuntimeStores &stores, Runtime runtime, const QString &id,
                                                         QString *error, const ImportLimits &limits = {});
// Just the session's metadata (for resume); nullopt when not found.
std::optional<ImportedSession> findImportedSession(const RuntimeStores &stores, Runtime runtime, const QString &id,
                                                   QString *error, const ImportLimits &limits = {});
QList<ImportedProject> importedProjects(const QList<ImportedSession> &sessions);
QList<ImportedSkill> listImportedSkills(const RuntimeStores &stores);

// "runtime:id" as typed on the command line, e.g. "codex:01a2…".
bool parseSessionReference(const QString &text, Runtime *runtime, QString *id);
bool isValidImportedId(const QString &id);

} // namespace licode
