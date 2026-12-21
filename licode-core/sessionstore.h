// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <optional>

namespace licode {

// Saved sessions and recent folders (docs/design.md, section 4, 0.3).
//
// Stored under $XDG_DATA_HOME/licode (0700 folders, 0600 files, through
// PrivateFiles): sessions/<id>.json holds the record, sessions/<id>.events.json
// the canonical events (already redacted at the adapter boundary), and
// recent-folders.json the folders sessions were opened in. The runtime keeps
// its own copy of the conversation (Claude Code under ~/.claude/projects,
// Codex under ~/.codex/sessions), which resume needs; removeRuntimeCopy()
// deletes it.

QString dataDirectory(); // $XDG_DATA_HOME/licode

struct SavedSession {
    QString id;                // Licode's id: a UUID without braces
    QString title;             // the first prompt, redacted, at most 120 characters
    QString directory;         // the launch folder
    Runtime runtime = Runtime::Claude;
    QString runtimeSessionId;  // Claude session id or Codex thread id; empty until started
    QString model;
    QString effort;
    QString mode;
    bool trusted = false;
    QDateTime created;
    QDateTime updated;
    int turns = 0;
    bool archived = false;

    QJsonObject toJson() const;
    static std::optional<SavedSession> fromJson(const QJsonObject &o);
};

bool isValidSavedSessionId(const QString &id);

class SessionStore
{
public:
    explicit SessionStore(QString directory = dataDirectory() + QStringLiteral("/sessions"));

    // Newest first. Unreadable or malformed records are skipped.
    QList<SavedSession> list() const;
    std::optional<SavedSession> find(const QString &id) const;
    bool save(const SavedSession &session, QString *error) const;
    // Keeps the newest events within kMaxEventsBytes of JSON.
    bool saveEvents(const QString &id, const QJsonArray &events, QString *error) const;
    QJsonArray readEvents(const QString &id, bool *truncated = nullptr, int turns = -1) const;
    // Deletes the record and its events (not the runtime copy).
    bool remove(const QString &id, QString *error) const;
    QString imageDirectory(const QString &id) const;
    bool removeImages(const QString &id, QString *error) const;

    QString directory() const { return m_directory; }

    static constexpr qint64 kMaxEventsBytes = 16 * 1024 * 1024;

private:
    QString m_directory;
};

// Deletes the runtime's own transcript of a saved session: Claude Code's
// <home>/.claude/projects/<key>/<id>.jsonl (and its <id>/ folder), Codex's
// <home>/.codex/sessions/**/rollout-*-<id>.jsonl. Codex's state databases
// and logs keep their own entries; Licode does not edit them. Returns the
// number of files or folders removed; true when nothing failed.
bool removeRuntimeCopy(Runtime runtime, const QString &runtimeSessionId, const QString &directory,
                       const QString &home, int *removed, QString *error);

struct RecentFolder {
    QString path;
    QDateTime lastUsed;
};

// Most recent first, at most kMaxRecentFolders.
inline constexpr int kMaxRecentFolders = 20;
QList<RecentFolder> readRecentFolders(const QString &directory = dataDirectory());
bool touchRecentFolder(const QString &path, QString *error, const QString &directory = dataDirectory());
bool removeRecentFolder(const QString &path, QString *error, const QString &directory = dataDirectory());

} // namespace licode
