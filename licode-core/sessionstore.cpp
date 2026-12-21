// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "sessionstore.h"

#include "import/runtimestores.h"
#include "privatefiles.h"
#include "sessioncontext.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>

namespace licode {

namespace {

QString isoTime(const QDateTime &t)
{
    return t.isValid() ? t.toUTC().toString(Qt::ISODateWithMs) : QString();
}

QDateTime parseTime(const QJsonValue &v)
{
    return QDateTime::fromString(v.toString(), Qt::ISODateWithMs);
}

QString recordPath(const QString &dir, const QString &id)
{
    return dir + QLatin1Char('/') + id + QStringLiteral(".json");
}

QString eventsPath(const QString &dir, const QString &id)
{
    return dir + QLatin1Char('/') + id + QStringLiteral(".events.json");
}

bool removePath(const QString &path, int *removed, QString *error)
{
    const QFileInfo f(path);
    if (!f.exists() && !f.isSymLink())
        return true;
    bool ok;
    if (f.isDir() && !f.isSymLink())
        ok = QDir(path).removeRecursively();
    else
        ok = QFile::remove(path);
    if (!ok) {
        if (error)
            *error = QStringLiteral("could not delete %1").arg(path);
        return false;
    }
    ++*removed;
    return true;
}

} // namespace

QString dataDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/licode");
}

bool isValidSavedSessionId(const QString &id)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    return re.match(id).hasMatch();
}

QJsonObject SavedSession::toJson() const
{
    return {
        {QStringLiteral("id"), id},
        {QStringLiteral("title"), title},
        {QStringLiteral("directory"), directory},
        {QStringLiteral("runtime"), runtimeName(runtime)},
        {QStringLiteral("runtime_session_id"), runtimeSessionId},
        {QStringLiteral("model"), model},
        {QStringLiteral("effort"), effort},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("trusted"), trusted},
        {QStringLiteral("created"), isoTime(created)},
        {QStringLiteral("updated"), isoTime(updated)},
        {QStringLiteral("turns"), turns},
        {QStringLiteral("archived"), archived},
    };
}

std::optional<SavedSession> SavedSession::fromJson(const QJsonObject &o)
{
    SavedSession s;
    s.id = o.value(QStringLiteral("id")).toString();
    const auto runtime = parseRuntime(o.value(QStringLiteral("runtime")).toString());
    s.directory = o.value(QStringLiteral("directory")).toString();
    if (!isValidSavedSessionId(s.id) || !runtime || !QDir::isAbsolutePath(s.directory))
        return std::nullopt;
    s.runtime = *runtime;
    s.title = o.value(QStringLiteral("title")).toString().left(120);
    s.runtimeSessionId = o.value(QStringLiteral("runtime_session_id")).toString();
    if (!s.runtimeSessionId.isEmpty() && !isValidImportedId(s.runtimeSessionId))
        return std::nullopt;
    s.model = o.value(QStringLiteral("model")).toString().left(200);
    s.effort = o.value(QStringLiteral("effort")).toString().left(32);
    s.mode = o.value(QStringLiteral("mode")).toString().left(32);
    s.trusted = o.value(QStringLiteral("trusted")).toBool();
    s.created = parseTime(o.value(QStringLiteral("created")));
    s.updated = parseTime(o.value(QStringLiteral("updated")));
    s.turns = std::max(0, o.value(QStringLiteral("turns")).toInt());
    s.archived = o.value(QStringLiteral("archived")).toBool();
    return s;
}

SessionStore::SessionStore(QString directory)
    : m_directory(std::move(directory))
{
}

QList<SavedSession> SessionStore::list() const
{
    QList<SavedSession> out;
    const QDir dir(m_directory);
    for (const QFileInfo &f : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files | QDir::NoSymLinks)) {
        const QString name = f.fileName();
        if (name.endsWith(QStringLiteral(".events.json")))
            continue;
        const QString id = name.chopped(5);
        if (!isValidSavedSessionId(id))
            continue;
        if (auto s = find(id))
            out.append(*s);
    }
    std::sort(out.begin(), out.end(), [](const SavedSession &a, const SavedSession &b) { return a.updated > b.updated; });
    return out;
}

std::optional<SavedSession> SessionStore::find(const QString &id) const
{
    if (!isValidSavedSessionId(id))
        return std::nullopt;
    const auto r = PrivateFiles::readJson(recordPath(m_directory, id));
    if (!r.ok)
        return std::nullopt;
    auto s = SavedSession::fromJson(r.object);
    if (!s || s->id != id)
        return std::nullopt;
    return s;
}

bool SessionStore::save(const SavedSession &session, QString *error) const
{
    if (!isValidSavedSessionId(session.id)) {
        *error = QStringLiteral("invalid saved session id");
        return false;
    }
    if (!PrivateFiles::ensureDirectory(m_directory, error))
        return false;
    return PrivateFiles::writeJson(recordPath(m_directory, session.id), session.toJson(), error);
}

bool SessionStore::saveEvents(const QString &id, const QJsonArray &events, QString *error) const
{
    if (!isValidSavedSessionId(id)) {
        *error = QStringLiteral("invalid saved session id");
        return false;
    }
    if (!PrivateFiles::ensureDirectory(m_directory, error))
        return false;
    // The newest events that fit; the oldest are dropped first.
    qint64 total = 0;
    qsizetype first = events.size();
    while (first > 0) {
        const qint64 size = QJsonDocument(events.at(first - 1).toObject()).toJson(QJsonDocument::Indented).size() + 1;
        if (total + size > kMaxEventsBytes)
            break;
        total += size;
        --first;
    }
    QJsonArray kept;
    for (qsizetype i = first; i < events.size(); ++i)
        kept.append(events.at(i));
    return PrivateFiles::writeJson(eventsPath(m_directory, id),
                                   {{QStringLiteral("events"), kept}, {QStringLiteral("truncated"), first > 0}}, error);
}

QJsonArray SessionStore::readEvents(const QString &id, bool *truncated, int turns) const
{
    if (truncated)
        *truncated = false;
    if (!isValidSavedSessionId(id))
        return {};
    const auto r = PrivateFiles::readJson(eventsPath(m_directory, id), 2 * kMaxEventsBytes);
    if (!r.ok)
        return {};
    if (truncated)
        *truncated = r.object.value(QStringLiteral("truncated")).toBool();
    QJsonArray events = r.object.value(QStringLiteral("events")).toArray();
    // Older versions restarted numbering on resume. The file may only
    // contain a suffix, so number the prompts from the saved total.
    for (qsizetype i = events.size(); turns > 0 && i-- > 0;) {
        QJsonObject event = events.at(i).toObject();
        if (event.value(QStringLiteral("type")) == QLatin1String("turn_started")) {
            event.insert(QStringLiteral("turn"), turns--);
            events.replace(i, event);
        }
    }
    return events;
}

bool SessionStore::remove(const QString &id, QString *error) const
{
    if (!isValidSavedSessionId(id)) {
        *error = QStringLiteral("invalid saved session id");
        return false;
    }
    int removed = 0;
    return removeImages(id, error)
        && removePath(eventsPath(m_directory, id), &removed, error)
        && removePath(recordPath(m_directory, id), &removed, error);
}

QString SessionStore::imageDirectory(const QString &id) const
{
    return isValidSavedSessionId(id) ? m_directory + QLatin1Char('/') + id + QStringLiteral(".images") : QString();
}

bool SessionStore::removeImages(const QString &id, QString *error) const
{
    const QString path = imageDirectory(id);
    if (path.isEmpty()) {
        *error = QStringLiteral("invalid saved session id");
        return false;
    }
    int removed = 0;
    return removePath(path, &removed, error);
}

bool removeRuntimeCopy(Runtime runtime, const QString &runtimeSessionId, const QString &directory,
                       const QString &home, int *removed, QString *error)
{
    *removed = 0;
    if (runtimeSessionId.isEmpty())
        return true;
    if (!isValidImportedId(runtimeSessionId) || home.isEmpty()) {
        *error = QStringLiteral("invalid runtime session id");
        return false;
    }
    if (runtime == Runtime::Claude) {
        const QString project = QDir::cleanPath(home + QStringLiteral("/.claude/projects/") + claudeProjectKey(directory));
        return removePath(project + QLatin1Char('/') + runtimeSessionId + QStringLiteral(".jsonl"), removed, error)
            && removePath(project + QLatin1Char('/') + runtimeSessionId, removed, error);
    }
    if (runtime != Runtime::Codex)
        return true;
    // sessions/YYYY/MM/DD/rollout-<time>-<thread id>.jsonl
    const QString suffix = QLatin1Char('-') + runtimeSessionId + QStringLiteral(".jsonl");
    bool ok = true;
    for (const QString &sub : {QStringLiteral("/.codex/sessions"), QStringLiteral("/.codex/archived_sessions")}) {
        QDirIterator it(home + sub, {QStringLiteral("rollout-*.jsonl")}, QDir::Files | QDir::NoSymLinks,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            if (path.endsWith(suffix))
                ok = removePath(path, removed, error) && ok;
        }
    }
    return ok;
}

QList<RecentFolder> readRecentFolders(const QString &directory)
{
    QList<RecentFolder> out;
    const auto r = PrivateFiles::readJson(directory + QStringLiteral("/recent-folders.json"));
    if (!r.ok)
        return out;
    for (const QJsonValue &v : r.object.value(QStringLiteral("folders")).toArray()) {
        const QJsonObject o = v.toObject();
        RecentFolder f{o.value(QStringLiteral("path")).toString(), parseTime(o.value(QStringLiteral("last_used")))};
        if (QDir::isAbsolutePath(f.path))
            out.append(f);
    }
    std::sort(out.begin(), out.end(), [](const RecentFolder &a, const RecentFolder &b) { return a.lastUsed > b.lastUsed; });
    if (out.size() > kMaxRecentFolders)
        out.resize(kMaxRecentFolders);
    return out;
}

static bool writeRecentFolders(const QString &directory, const QString &path, bool add, QString *error)
{
    if (!PrivateFiles::ensureDirectory(directory, error))
        return false;
    const QString file = directory + QStringLiteral("/recent-folders.json");
    QLockFile lock(file + QStringLiteral(".lock"));
    if (!lock.tryLock(1000)) {
        *error = QStringLiteral("could not lock recent-folders.json");
        return false;
    }
    QList<RecentFolder> folders = readRecentFolders(directory);
    folders.removeIf([&](const RecentFolder &f) { return f.path == path; });
    if (add)
        folders.prepend({path, QDateTime::currentDateTimeUtc()});
    if (folders.size() > kMaxRecentFolders)
        folders.resize(kMaxRecentFolders);
    QJsonArray list;
    for (const RecentFolder &f : folders)
        list.append(QJsonObject{{QStringLiteral("path"), f.path}, {QStringLiteral("last_used"), isoTime(f.lastUsed)}});
    return PrivateFiles::writeJson(file, {{QStringLiteral("folders"), list}}, error);
}

bool touchRecentFolder(const QString &path, QString *error, const QString &directory)
{
    return writeRecentFolders(directory, path, true, error);
}

bool removeRecentFolder(const QString &path, QString *error, const QString &directory)
{
    return writeRecentFolders(directory, path, false, error);
}

} // namespace licode
