// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "import/runtimestores.h"

#include "redactor.h"

#include <QDateTime>
#include <QDir>
#include <QHash>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>

#include <algorithm>
#include <functional>

namespace licode {

namespace {

QString str(const QJsonObject &o, const char *key)
{
    return o.value(QLatin1StringView(key)).toString();
}

// Imported text is shown in terminals and the desktop: drop control
// characters (escape sequences) and bidirectional overrides; keep newlines
// and tabs.
QString safeText(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        const char16_t u = c.unicode();
        if (u == u'\n' || u == u'\t') {
            out += c;
            continue;
        }
        if (c.category() == QChar::Other_Control || (u >= 0x202A && u <= 0x202E) || (u >= 0x2066 && u <= 0x2069))
            continue;
        out += c;
    }
    return out;
}

QString clip(const QString &text, int max)
{
    const QString s = safeText(text);
    return s.size() > max ? s.left(max) + QStringLiteral("…") : s;
}

QString oneLine(const QString &text, int max)
{
    return clip(text.simplified(), max);
}

QString tildePath(const QString &path)
{
    const QString home = QDir::homePath();
    if (path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

// A regular file inside `root` (no symbolic link anywhere below root).
bool isPlainFileUnder(const QFileInfo &info, const QString &root)
{
    if (info.isSymLink() || !info.isFile())
        return false;
    const QString canonical = info.canonicalFilePath();
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    return !canonical.isEmpty() && !canonicalRoot.isEmpty() && canonical.startsWith(canonicalRoot + QLatin1Char('/'));
}

// Calls `fn` for each JSON object line, within the limits. Returns false
// when the file could not be read; sets *truncated when a cap was reached.
bool forEachJsonLine(const QString &path, const ImportLimits &limits, bool *truncated,
                     const std::function<bool(const QJsonObject &)> &fn,
                     const QList<QByteArray> &mustContainOneOf = {},
                     const QByteArray &skipLargeWith = {})
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    qint64 readBytes = 0;
    // One reused buffer: QIODevice::readLine(qint64) would allocate the
    // full cap for every line.
    QByteArray buffer(int(limits.maxLineBytes) + 2, Qt::Uninitialized);
    while (!f.atEnd()) {
        const qint64 n = f.readLine(buffer.data(), buffer.size());
        if (n <= 0)
            break;
        const QByteArray line = QByteArray::fromRawData(buffer.constData(), n);
        readBytes += n;
        if (readBytes > limits.maxFileBytes) {
            if (truncated)
                *truncated = true;
            break;
        }
        if (n > limits.maxLineBytes && !line.endsWith('\n')) {
            // Skip the rest of an over-long line.
            while (!f.atEnd()) {
                const qint64 m = f.readLine(buffer.data(), buffer.size());
                if (m <= 0 || buffer.at(m - 1) == '\n')
                    break;
                readBytes += m;
            }
            if (truncated)
                *truncated = true;
            continue;
        }
        // Lines of record types Licode never reads are not even parsed.
        if (!mustContainOneOf.isEmpty()
            && std::none_of(mustContainOneOf.begin(), mustContainOneOf.end(),
                            [&line](const QByteArray &needle) { return line.contains(needle); }))
            continue;
        if (!skipLargeWith.isEmpty() && line.size() > 16 * 1024 && line.contains(skipLargeWith))
            continue;
        const QJsonDocument doc = QJsonDocument::fromJson(line);
        if (!doc.isObject())
            continue;
        if (!fn(doc.object()))
            break;
    }
    return true;
}

// ------------------------------------------------------------------ Claude

// Text of a Claude message content (string or blocks); tool blocks become
// separate entries through `onTool`.
QString claudeText(const QJsonValue &content, const std::function<void(const QString &, const QString &)> &onTool)
{
    if (content.isString())
        return content.toString();
    QStringList parts;
    for (const QJsonValue &v : content.toArray()) {
        const QJsonObject b = v.toObject();
        const QString type = str(b, "type");
        if (type == QLatin1String("text"))
            parts << str(b, "text");
        else if ((type == QLatin1String("tool_use") || type == QLatin1String("server_tool_use")) && onTool)
            onTool(str(b, "name"), QString::fromUtf8(QJsonDocument(b.value(QStringLiteral("input")).toObject())
                                                        .toJson(QJsonDocument::Compact)));
        // thinking, redacted_thinking, tool_result, image: not shown
    }
    return parts.join(QLatin1Char('\n'));
}

// Machine-added user turns (slash-command wrappers, reminders, caveats).
bool isWrapperText(const QString &text)
{
    const QString t = text.trimmed();
    return t.isEmpty() || t.startsWith(QLatin1Char('<'));
}

struct ParsedClaude {
    ImportedSession session;
    QList<TranscriptEntry> entries;
    bool truncated = false;
    bool any = false;
};

ParsedClaude parseClaudeFile(const QString &path, const QString &id, bool withEntries, const ImportLimits &limits)
{
    ParsedClaude p;
    p.session.runtime = Runtime::Claude;
    p.session.id = id;
    QString customTitle, summary, firstPrompt;
    auto add = [&](const QString &role, const QString &text, const QString &tool, const QString &ts) {
        if (!withEntries)
            return;
        if (p.entries.size() >= limits.maxEntries) {
            p.truncated = true;
            return;
        }
        p.entries.append({role, clip(Redactor::redact(text), limits.maxEntryChars), clip(tool, 100), clip(ts, 40)});
    };
    forEachJsonLine(path, limits, &p.truncated, [&](const QJsonObject &m) {
        const QString type = str(m, "type");
        if (type == QLatin1String("custom-title")) {
            customTitle = str(m, "customTitle");
            return true;
        }
        if (type == QLatin1String("summary")) {
            if (summary.isEmpty())
                summary = str(m, "summary");
            return true;
        }
        if (type != QLatin1String("user") && type != QLatin1String("assistant"))
            return true; // every other record type is dropped unread
        if (m.value(QStringLiteral("isSidechain")).toBool() || m.value(QStringLiteral("isMeta")).toBool())
            return true;
        if (!str(m, "sessionId").isEmpty() && str(m, "sessionId") != id)
            return true;
        p.any = true;
        const QString ts = str(m, "timestamp");
        if (p.session.startedAt.isEmpty())
            p.session.startedAt = ts;
        if (!ts.isEmpty())
            p.session.updatedAt = ts;
        if (p.session.project.isEmpty() && QDir::isAbsolutePath(str(m, "cwd")))
            p.session.project = QDir::cleanPath(str(m, "cwd"));
        if (p.session.runtimeVersion.isEmpty())
            p.session.runtimeVersion = str(m, "version").left(40);
        const QJsonObject message = m.value(QStringLiteral("message")).toObject();
        if (type == QLatin1String("assistant")) {
            const QString model = str(message, "model");
            if (!model.isEmpty() && !model.startsWith(QLatin1Char('<')))
                p.session.model = model.left(100);
            // The message's text first, then the tools it called.
            QList<std::pair<QString, QString>> tools;
            std::function<void(const QString &, const QString &)> onTool;
            if (withEntries)
                onTool = [&tools](const QString &name, const QString &input) { tools.append({name, input}); };
            const QString text = claudeText(message.value(QStringLiteral("content")), onTool);
            if (!text.trimmed().isEmpty()) {
                ++p.session.messages;
                add(QStringLiteral("assistant"), text, {}, ts);
            }
            for (const auto &[name, input] : tools)
                add(QStringLiteral("tool"), input, name, ts);
        } else {
            const QString text = claudeText(message.value(QStringLiteral("content")), {});
            if (!isWrapperText(text)) {
                ++p.session.messages;
                if (firstPrompt.isEmpty())
                    firstPrompt = text;
                add(QStringLiteral("user"), text, {}, ts);
            }
        }
        return true;
    }, // A cheap superset (JSON may have spaces after the colon).
       {QByteArrayLiteral("\"user\""), QByteArrayLiteral("\"assistant\""), QByteArrayLiteral("\"custom-title\""),
        QByteArrayLiteral("\"summary\"")},
       // Listing only: large tool results are never part of what it shows.
       withEntries ? QByteArray() : QByteArrayLiteral("\"tool_result\""));
    const QString title = !customTitle.isEmpty() ? customTitle : !summary.isEmpty() ? summary : firstPrompt;
    p.session.title = oneLine(Redactor::redact(title), 120);
    return p;
}

QList<QFileInfo> claudeFiles(const RuntimeStores &stores, const ImportLimits &limits)
{
    QList<QFileInfo> out;
    const QString root = stores.claudeHome + QStringLiteral("/projects");
    const QDir projects(root);
    if (!QFileInfo(root).isDir() || QFileInfo(root).isSymLink())
        return out;
    for (const QFileInfo &dir : projects.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Hidden)) {
        for (const QFileInfo &f : QDir(dir.filePath()).entryInfoList({QStringLiteral("*.jsonl")},
                                                                       QDir::Files | QDir::NoSymLinks)) {
            if (out.size() >= limits.maxFilesPerRuntime)
                return out;
            if (isPlainFileUnder(f, root) && isValidImportedId(f.completeBaseName()))
                out << f;
        }
    }
    return out;
}

// ------------------------------------------------------------------- Codex

struct ParsedCodex {
    ImportedSession session;
    QList<TranscriptEntry> entries;
    bool truncated = false;
    bool any = false;
};

bool isCodexContextText(const QString &text)
{
    const QString t = text.trimmed();
    return t.isEmpty() || t.startsWith(QLatin1Char('<')) || t.startsWith(QLatin1String("# AGENTS.md"));
}

ParsedCodex parseCodexFile(const QString &path, bool withEntries, const ImportLimits &limits)
{
    ParsedCodex p;
    p.session.runtime = Runtime::Codex;
    QString firstPrompt;
    auto add = [&](const QString &role, const QString &text, const QString &tool, const QString &ts) {
        if (!withEntries)
            return;
        if (p.entries.size() >= limits.maxEntries) {
            p.truncated = true;
            return;
        }
        p.entries.append({role, clip(Redactor::redact(text), limits.maxEntryChars), clip(tool, 100), clip(ts, 40)});
    };
    bool first = true;
    forEachJsonLine(path, limits, &p.truncated, [&](const QJsonObject &m) {
        const QString type = str(m, "type");
        const QJsonObject payload = m.value(QStringLiteral("payload")).toObject();
        const QString ts = str(m, "timestamp");
        if (first) {
            first = false;
            if (type != QLatin1String("session_meta"))
                return false; // not a rollout
            p.session.id = str(payload, "id");
            if (QDir::isAbsolutePath(str(payload, "cwd")))
                p.session.project = QDir::cleanPath(str(payload, "cwd"));
            p.session.startedAt = str(payload, "timestamp");
            p.session.runtimeVersion = str(payload, "cli_version").left(40);
            p.any = true;
            return true;
        }
        if (!ts.isEmpty())
            p.session.updatedAt = ts;
        if (type == QLatin1String("turn_context")) {
            const QString model = str(payload, "model");
            if (!model.isEmpty())
                p.session.model = model.left(100);
            return true;
        }
        if (type != QLatin1String("response_item"))
            return true; // event_msg, world_state, token records, ...: dropped
        const QString itemType = str(payload, "type");
        if (itemType == QLatin1String("message")) {
            const QString role = str(payload, "role");
            if (role != QLatin1String("user") && role != QLatin1String("assistant"))
                return true; // developer and system context
            QStringList parts;
            for (const QJsonValue &c : payload.value(QStringLiteral("content")).toArray()) {
                const QJsonObject o = c.toObject();
                const QString ct = str(o, "type");
                if (ct == QLatin1String("input_text") || ct == QLatin1String("output_text") || ct == QLatin1String("text")) {
                    const QString text = str(o, "text");
                    if (role == QLatin1String("user") && isCodexContextText(text))
                        continue;
                    parts << text;
                }
            }
            const QString text = parts.join(QLatin1Char('\n'));
            if (text.trimmed().isEmpty())
                return true;
            ++p.session.messages;
            if (role == QLatin1String("user") && firstPrompt.isEmpty())
                firstPrompt = text;
            add(role, text, {}, ts);
        } else if (itemType == QLatin1String("function_call") || itemType == QLatin1String("custom_tool_call")
                   || itemType == QLatin1String("local_shell_call")) {
            QString input = str(payload, "arguments");
            if (input.isEmpty())
                input = str(payload, "input");
            const QJsonDocument parsed = QJsonDocument::fromJson(input.toUtf8());
            if (parsed.isObject())
                input = QString::fromUtf8(QJsonDocument(Redactor::redact(QJsonValue(parsed.object())).toObject())
                                              .toJson(QJsonDocument::Compact));
            add(QStringLiteral("tool"), input, str(payload, "name").isEmpty() ? itemType : str(payload, "name"), ts);
        }
        // reasoning items are private: never read out.
        return true;
    }, {QByteArrayLiteral("\"session_meta\""), QByteArrayLiteral("\"turn_context\""),
        QByteArrayLiteral("\"response_item\"")});
    p.session.title = oneLine(Redactor::redact(firstPrompt), 120);
    return p;
}

QList<QFileInfo> codexFiles(const RuntimeStores &stores, const ImportLimits &limits)
{
    QList<QFileInfo> out;
    const QString root = stores.codexHome + QStringLiteral("/sessions");
    if (!QFileInfo(root).isDir() || QFileInfo(root).isSymLink())
        return out;
    // sessions/YYYY/MM/DD/rollout-*.jsonl; symbolic links are not followed.
    QDirIterator it(root, {QStringLiteral("rollout-*.jsonl")}, QDir::Files | QDir::NoSymLinks,
                    QDirIterator::Subdirectories);
    while (it.hasNext() && out.size() < limits.maxFilesPerRuntime) {
        const QFileInfo f(it.next());
        if (QDir(root).relativeFilePath(f.filePath()).count(QLatin1Char('/')) > 3)
            continue;
        if (isPlainFileUnder(f, root))
            out << f;
    }
    return out;
}

// thread id -> name from session_index.jsonl (the user's own thread names).
QMap<QString, QString> codexThreadNames(const RuntimeStores &stores, const ImportLimits &limits)
{
    QMap<QString, QString> names;
    const QFileInfo f(stores.codexHome + QStringLiteral("/session_index.jsonl"));
    if (!isPlainFileUnder(f, stores.codexHome))
        return names;
    forEachJsonLine(f.filePath(), limits, nullptr, [&](const QJsonObject &m) {
        const QString id = str(m, "id");
        const QString name = str(m, "thread_name");
        if (isValidImportedId(id) && !name.isEmpty())
            names.insert(id, oneLine(Redactor::redact(name), 120));
        return names.size() < 100000;
    });
    return names;
}

// Session headers by file, reused while the file's size and modification
// time stay the same (the app-server lists repeatedly). Process-local, in
// memory only; the stores are never written.
struct CachedHeader {
    qint64 size = -1;
    QDateTime modified;
    std::optional<ImportedSession> session;
};

QMutex &headerCacheMutex()
{
    static QMutex mutex;
    return mutex;
}

QHash<QString, CachedHeader> &headerCache()
{
    static QHash<QString, CachedHeader> cache;
    return cache;
}

template<typename Parse>
std::optional<ImportedSession> cachedHeader(const QFileInfo &f, Parse parse)
{
    const QString path = f.filePath();
    const qint64 size = f.size();
    const QDateTime modified = f.lastModified();
    {
        QMutexLocker lock(&headerCacheMutex());
        const auto it = headerCache().constFind(path);
        if (it != headerCache().constEnd() && it->size == size && it->modified == modified)
            return it->session;
    }
    auto session = parse();
    {
        QMutexLocker lock(&headerCacheMutex());
        headerCache().insert(path, {size, modified, session});
    }
    return session;
}

void finish(ImportedSession &s)
{
    const QString project = safeText(s.project);
    if (project != s.project)
        s.project.clear(); // a path with control characters is not shown or used
    s.model = clip(Redactor::redact(s.model), 100);
    s.runtimeVersion = clip(s.runtimeVersion, 40);
    s.startedAt = clip(s.startedAt, 40);
    s.updatedAt = clip(s.updatedAt, 40);
    s.projectExists = !s.project.isEmpty() && QFileInfo(s.project).isDir();
}

// ------------------------------------------------------------------ skills

struct Frontmatter {
    QString name;
    QString description;
};

Frontmatter readFrontmatter(const QString &file)
{
    Frontmatter fm;
    QFile f(file);
    if (QFileInfo(file).size() > 256 * 1024 || !f.open(QIODevice::ReadOnly))
        return fm;
    const QStringList lines = QString::fromUtf8(f.read(256 * 1024)).split(QLatin1Char('\n'));
    if (lines.isEmpty() || lines.first().trimmed() != QLatin1String("---"))
        return fm;
    auto unquote = [](QString v) {
        v = v.trimmed();
        if (v.size() >= 2 && ((v.startsWith(QLatin1Char('"')) && v.endsWith(QLatin1Char('"')))
                              || (v.startsWith(QLatin1Char('\'')) && v.endsWith(QLatin1Char('\'')))))
            v = v.mid(1, v.size() - 2);
        return v;
    };
    for (int i = 1; i < lines.size() && i < 200; ++i) {
        const QString line = lines.at(i);
        if (line.trimmed() == QLatin1String("---"))
            break;
        if (line.startsWith(QLatin1String("name:")))
            fm.name = unquote(line.mid(5));
        else if (line.startsWith(QLatin1String("description:")))
            fm.description = unquote(line.mid(12));
    }
    return fm;
}

void addSkills(QList<ImportedSkill> &out, const QString &root, const QString &source, Runtime runtime,
               const QList<Runtime> &availableTo)
{
    const QFileInfo rootInfo(root);
    if (!rootInfo.isDir())
        return;
    const QDir dir(root);
    int count = 0;
    for (const QFileInfo &d : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (++count > 1000)
            break;
        const QFileInfo skill(d.filePath() + QStringLiteral("/SKILL.md"));
        if (!skill.isFile())
            continue;
        const Frontmatter fm = readFrontmatter(skill.filePath());
        ImportedSkill s;
        s.runtime = runtime;
        s.source = source;
        s.name = oneLine(Redactor::redact(fm.name.isEmpty() ? d.fileName() : fm.name), 100);
        s.description = oneLine(Redactor::redact(fm.description), 500);
        s.path = d.filePath();
        s.availableTo = availableTo;
        out << s;
    }
}

QJsonArray runtimesJson(const QList<Runtime> &runtimes)
{
    QJsonArray a;
    for (Runtime r : runtimes)
        a.append(runtimeName(r));
    return a;
}

} // namespace

RuntimeStores RuntimeStores::fromEnvironment(const QProcessEnvironment &env)
{
    const QString home = env.value(QStringLiteral("HOME"));
    RuntimeStores s;
    if (home.isEmpty())
        return s;
    s.claudeHome = QDir::cleanPath(home + QStringLiteral("/.claude"));
    s.codexHome = QDir::cleanPath(home + QStringLiteral("/.codex"));
    s.agentsHome = QDir::cleanPath(home + QStringLiteral("/.agents"));
    return s;
}

bool isValidImportedId(const QString &id)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"));
    return re.match(id).hasMatch();
}

bool parseSessionReference(const QString &text, Runtime *runtime, QString *id)
{
    const qsizetype colon = text.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return false;
    const auto r = parseRuntime(text.left(colon));
    const QString rest = text.mid(colon + 1);
    if (!r || (*r != Runtime::Claude && *r != Runtime::Codex) || !isValidImportedId(rest))
        return false;
    *runtime = *r;
    *id = rest;
    return true;
}

QJsonObject ImportedSession::toJson() const
{
    return {{QStringLiteral("runtime"), runtimeName(runtime)},
            {QStringLiteral("id"), id},
            {QStringLiteral("ref"), QString(runtimeName(runtime) + QLatin1Char(':') + id)},
            {QStringLiteral("project"), project},
            {QStringLiteral("project_exists"), projectExists},
            {QStringLiteral("title"), title},
            {QStringLiteral("started_at"), startedAt},
            {QStringLiteral("updated_at"), updatedAt},
            {QStringLiteral("messages"), messages},
            {QStringLiteral("runtime_version"), runtimeVersion},
            {QStringLiteral("model"), model}};
}

QJsonObject ImportedTranscript::toJson() const
{
    QJsonArray entriesJson;
    for (const TranscriptEntry &e : entries) {
        QJsonObject o{{QStringLiteral("role"), e.role}, {QStringLiteral("text"), e.text},
                      {QStringLiteral("timestamp"), e.timestamp}};
        if (!e.tool.isEmpty())
            o.insert(QStringLiteral("tool"), e.tool);
        entriesJson.append(o);
    }
    return {{QStringLiteral("session"), session.toJson()}, {QStringLiteral("entries"), entriesJson},
            {QStringLiteral("truncated"), truncated}};
}

QJsonObject ImportedSkill::toJson() const
{
    return {{QStringLiteral("runtime"), runtimeName(runtime)},
            {QStringLiteral("source"), source},
            {QStringLiteral("name"), name},
            {QStringLiteral("description"), description},
            {QStringLiteral("path"), path},
            {QStringLiteral("available_to"), runtimesJson(availableTo)}};
}

QJsonObject ImportedProject::toJson() const
{
    return {{QStringLiteral("path"), path},
            {QStringLiteral("exists"), exists},
            {QStringLiteral("runtimes"), runtimesJson(runtimes)},
            {QStringLiteral("sessions"), sessions},
            {QStringLiteral("last_activity"), lastActivity}};
}

QList<ImportedSession> listImportedSessions(const RuntimeStores &stores, std::optional<Runtime> runtime,
                                            const ImportLimits &limits)
{
    QList<ImportedSession> out;
    if (!runtime || *runtime == Runtime::Claude) {
        for (const QFileInfo &f : claudeFiles(stores, limits)) {
            const auto s = cachedHeader(f, [&]() -> std::optional<ImportedSession> {
                ParsedClaude p = parseClaudeFile(f.filePath(), f.completeBaseName(), false, limits);
                if (!p.any)
                    return std::nullopt;
                finish(p.session);
                return p.session;
            });
            if (s)
                out << *s;
        }
    }
    if (!runtime || *runtime == Runtime::Codex) {
        const QMap<QString, QString> names = codexThreadNames(stores, limits);
        for (const QFileInfo &f : codexFiles(stores, limits)) {
            auto s = cachedHeader(f, [&]() -> std::optional<ImportedSession> {
                ParsedCodex p = parseCodexFile(f.filePath(), false, limits);
                if (!p.any || !isValidImportedId(p.session.id))
                    return std::nullopt;
                finish(p.session);
                return p.session;
            });
            if (!s)
                continue;
            if (names.contains(s->id))
                s->title = names.value(s->id);
            out << *s;
        }
    }
    std::sort(out.begin(), out.end(), [](const ImportedSession &a, const ImportedSession &b) {
        return (a.updatedAt.isEmpty() ? a.startedAt : a.updatedAt) > (b.updatedAt.isEmpty() ? b.startedAt : b.updatedAt);
    });
    return out;
}

namespace {

std::optional<QString> sessionFile(const RuntimeStores &stores, Runtime runtime, const QString &id,
                                   const ImportLimits &limits)
{
    if (runtime == Runtime::Claude) {
        for (const QFileInfo &f : claudeFiles(stores, limits)) {
            if (f.completeBaseName() == id)
                return f.filePath();
        }
        return std::nullopt;
    }
    if (runtime != Runtime::Codex)
        return std::nullopt;
    for (const QFileInfo &f : codexFiles(stores, limits)) {
        if (f.completeBaseName().endsWith(QLatin1Char('-') + id))
            return f.filePath();
    }
    return std::nullopt;
}

} // namespace

std::optional<ImportedTranscript> readImportedTranscript(const RuntimeStores &stores, Runtime runtime, const QString &id,
                                                         QString *error, const ImportLimits &limits)
{
    if (!isValidImportedId(id)) {
        if (error)
            *error = QStringLiteral("not a valid session id");
        return std::nullopt;
    }
    const auto file = sessionFile(stores, runtime, id, limits);
    if (!file) {
        if (error)
            *error = QStringLiteral("no %1 session \"%2\"").arg(runtimeTitle(runtime), id);
        return std::nullopt;
    }
    ImportedTranscript t;
    if (runtime == Runtime::Claude) {
        ParsedClaude p = parseClaudeFile(*file, id, true, limits);
        t.session = p.session;
        t.entries = p.entries;
        t.truncated = p.truncated;
    } else {
        ParsedCodex p = parseCodexFile(*file, true, limits);
        if (p.session.id != id) {
            if (error)
                *error = QStringLiteral("the rollout file does not belong to session \"%1\"").arg(id);
            return std::nullopt;
        }
        const QMap<QString, QString> names = codexThreadNames(stores, limits);
        if (names.contains(id))
            p.session.title = names.value(id);
        t.session = p.session;
        t.entries = p.entries;
        t.truncated = p.truncated;
    }
    finish(t.session);
    return t;
}

std::optional<ImportedSession> findImportedSession(const RuntimeStores &stores, Runtime runtime, const QString &id,
                                                   QString *error, const ImportLimits &limits)
{
    const auto t = readImportedTranscript(stores, runtime, id, error, limits);
    if (!t)
        return std::nullopt;
    return t->session;
}

QList<ImportedProject> importedProjects(const QList<ImportedSession> &sessions)
{
    QMap<QString, ImportedProject> byPath;
    for (const ImportedSession &s : sessions) {
        if (s.project.isEmpty())
            continue;
        ImportedProject &p = byPath[s.project];
        p.path = s.project;
        p.exists = s.projectExists;
        if (!p.runtimes.contains(s.runtime))
            p.runtimes << s.runtime;
        ++p.sessions;
        const QString when = s.updatedAt.isEmpty() ? s.startedAt : s.updatedAt;
        if (when > p.lastActivity)
            p.lastActivity = when;
    }
    QList<ImportedProject> out = byPath.values();
    std::sort(out.begin(), out.end(),
              [](const ImportedProject &a, const ImportedProject &b) { return a.lastActivity > b.lastActivity; });
    return out;
}

QList<ImportedSkill> listImportedSkills(const RuntimeStores &stores)
{
    QList<ImportedSkill> out;
    if (!stores.claudeHome.isEmpty())
        addSkills(out, stores.claudeHome + QStringLiteral("/skills"), tildePath(stores.claudeHome + QStringLiteral("/skills")),
                  Runtime::Claude, {Runtime::Claude, Runtime::Codex});
    if (!stores.codexHome.isEmpty())
        addSkills(out, stores.codexHome + QStringLiteral("/skills"), tildePath(stores.codexHome + QStringLiteral("/skills")),
                  Runtime::Codex, {Runtime::Codex});
    if (!stores.agentsHome.isEmpty())
        addSkills(out, stores.agentsHome + QStringLiteral("/skills"), tildePath(stores.agentsHome + QStringLiteral("/skills")),
                  Runtime::Codex, {Runtime::Codex});
    return out;
}

} // namespace licode
