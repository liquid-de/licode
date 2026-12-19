// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "sessioncontext.h"

#include "diff/textdiff.h"
#include "redactor.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <sys/stat.h>
#include <unistd.h>

namespace licode {

namespace {

constexpr int kMaxRuleFiles = 200;
constexpr qint64 kMaxClaudeJsonBytes = 16 * 1024 * 1024;

const QString kProjectInactive = QStringLiteral(
    "Kept inactive: Licode opened this folder restricted (--setting-sources user), so project instructions wait "
    "for Trust project. Editing the file does not change that.");
const QString kUserUnverified = QStringLiteral(
    "Claude Code reads user instructions with its user settings. Licode has not yet verified that they reach the "
    "model under its restricted launch.");
const QString kCodexInactive = QStringLiteral("For Codex. This session runs Claude Code, which does not read it.");
const QString kMemoryUnverified = QStringLiteral(
    "Claude Code's memory for this folder. Licode has not yet verified whether Claude Code loads it under the "
    "restricted launch.");
const QString kStrictMcp = QStringLiteral(
    "Inactive: Licode starts Claude Code with --strict-mcp-config, so no MCP server from your configuration runs "
    "in this session.");
const QString kProjectMcp = QStringLiteral(
    "Inactive: project MCP servers wait for Trust project, and --strict-mcp-config keeps them off too.");

QByteArray sha256Hex(const QByteArray &bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

bool isSymlink(const QString &path)
{
    struct stat st{};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISLNK(st.st_mode);
}

bool isRegularFile(const QString &path)
{
    struct stat st{};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISREG(st.st_mode);
}

// Why `file` must not be written: a link, a non-regular file, or a folder
// on its way that resolves somewhere else.
QString pathProblem(const QString &file)
{
    const QString parent = QFileInfo(file).absolutePath();
    const QString canonicalParent = QFileInfo(parent).canonicalFilePath();
    if (canonicalParent.isEmpty())
        return QStringLiteral("its folder does not exist");
    if (canonicalParent != QDir::cleanPath(parent))
        return QStringLiteral("its folder is reached through a symbolic link");
    if (isSymlink(file))
        return QStringLiteral("it is a symbolic link");
    if (QFileInfo::exists(file) && !isRegularFile(file))
        return QStringLiteral("it is not a regular file");
    return {};
}

// "name" and "description" from a leading "---" front matter block.
void readFrontMatter(const QString &text, QString *name, QString *description)
{
    const QStringList lines = splitTextLines(text.left(8192));
    if (lines.isEmpty() || lines.first().trimmed() != QLatin1String("---"))
        return;
    for (qsizetype i = 1; i < lines.size() && i < 40; ++i) {
        const QString l = lines.at(i);
        if (l.trimmed() == QLatin1String("---"))
            return;
        auto value = [&l](qsizetype colon) {
            QString v = l.mid(colon + 1).trimmed();
            if (v.size() >= 2 && (v.startsWith(QLatin1Char('"')) || v.startsWith(QLatin1Char('\''))) && v.back() == v.front())
                v = v.mid(1, v.size() - 2);
            return Redactor::redact(v.left(300));
        };
        if (l.startsWith(QLatin1String("name:")))
            *name = value(4);
        else if (l.startsWith(QLatin1String("description:")))
            *description = value(11);
    }
}

ContextFile fileEntry(const QString &id, const QString &section, const QString &scope, const QString &runtime,
                      const QString &kind, const QString &path, const QString &display)
{
    ContextFile f;
    f.id = id;
    f.section = section;
    f.scope = scope;
    f.runtime = runtime;
    f.kind = kind;
    f.path = path;
    f.display = Redactor::redact(display);
    f.exists = isRegularFile(path);
    f.size = f.exists ? QFileInfo(path).size() : -1;
    return f;
}

// *.md files under `dir`, without following links, sorted, at most `limit`.
QStringList markdownFiles(const QString &dir, bool recursive, int limit)
{
    QStringList out;
    if (isSymlink(dir) || !QFileInfo(dir).isDir())
        return out;
    QDirIterator it(dir, {QStringLiteral("*.md")}, QDir::Files | QDir::Hidden | QDir::NoSymLinks,
                    recursive ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
    while (it.hasNext() && out.size() < limit) {
        const QString p = it.next();
        if (isRegularFile(p))
            out << p;
    }
    out.sort();
    return out;
}

QString transportOf(const QJsonObject &server)
{
    const QString type = server.value(QStringLiteral("type")).toString();
    if (!type.isEmpty())
        return Redactor::redact(type.left(32));
    if (server.contains(QStringLiteral("command")))
        return QStringLiteral("stdio");
    if (server.contains(QStringLiteral("url")))
        return QStringLiteral("http");
    return QStringLiteral("unknown");
}

// Names and transports only: commands, URLs, environment and headers can
// hold secrets and are never read out.
void addServers(QList<ConnectorInfo> *out, const QJsonValue &servers, const QString &scope, const QString &source,
                const QString &reason)
{
    const QJsonObject o = servers.toObject();
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (out->size() >= 500)
            return;
        out->append({Redactor::redact(it.key().left(200)), transportOf(it.value().toObject()), scope, source,
                     QStringLiteral("inactive"), reason});
    }
}

QJsonObject readJsonObject(const QString &path, qint64 limit)
{
    QFile f(path);
    if (isSymlink(path) && QFileInfo(path).canonicalFilePath().isEmpty())
        return {};
    if (!f.open(QIODevice::ReadOnly) || f.size() > limit)
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

} // namespace

QString tildePath(const QString &path, const QString &home)
{
    if (home.isEmpty() || home == QLatin1String("/"))
        return path;
    if (path == home)
        return QStringLiteral("~");
    if (path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

GitHead readGitHead(const QString &gitRoot)
{
    GitHead g;
    if (gitRoot.isEmpty())
        return g;
    g.repository = true;
    const QString dotGit = gitRoot + QStringLiteral("/.git");
    QString gitDir = dotGit;
    if (QFileInfo(dotGit).isFile()) {
        QFile f(dotGit);
        if (f.open(QIODevice::ReadOnly)) {
            const QString line = QString::fromUtf8(f.read(4096)).trimmed();
            if (line.startsWith(QLatin1String("gitdir:")))
                gitDir = QDir(gitRoot).absoluteFilePath(line.mid(7).trimmed());
        }
    }
    g.headFile = QDir::cleanPath(gitDir + QStringLiteral("/HEAD"));
    QFile head(g.headFile);
    if (!head.open(QIODevice::ReadOnly))
        return g;
    const QString text = QString::fromUtf8(head.read(4096)).trimmed();
    if (text.startsWith(QLatin1String("ref:"))) {
        QString ref = text.mid(4).trimmed();
        if (ref.startsWith(QLatin1String("refs/heads/")))
            ref = ref.mid(11);
        g.branch = Redactor::redact(ref.left(255));
    } else {
        static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{7,64}$"));
        if (hex.match(text).hasMatch())
            g.detachedAt = text.left(7);
    }
    return g;
}

QString claudeProjectKey(const QString &path)
{
    QString out = path;
    for (QChar &c : out) {
        const ushort u = c.unicode();
        if (!((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9')))
            c = QLatin1Char('-');
    }
    return out;
}

QString claudeMemoryProject(const ProjectLocation &project)
{
    if (project.gitRoot.isEmpty())
        return project.launchDir;
    // A linked worktree: ".git" is a file naming <main>/.git/worktrees/<name>.
    const QString dotGit = project.gitRoot + QStringLiteral("/.git");
    if (QFileInfo(dotGit).isFile()) {
        QFile f(dotGit);
        if (f.open(QIODevice::ReadOnly)) {
            const QString line = QString::fromUtf8(f.read(4096)).trimmed();
            if (line.startsWith(QLatin1String("gitdir:"))) {
                const QString dir = QDir::cleanPath(QDir(project.gitRoot).absoluteFilePath(line.mid(7).trimmed()));
                const qsizetype at = dir.lastIndexOf(QStringLiteral("/.git/worktrees/"));
                if (at > 0)
                    return dir.left(at);
            }
        }
    }
    return project.gitRoot;
}

const ContextFile *SessionContext::find(const QString &id) const
{
    for (const QList<ContextFile> *list : {&instructions, &memory}) {
        for (const ContextFile &f : *list) {
            if (f.id == id)
                return &f;
        }
    }
    return nullptr;
}

SessionContext collectSessionContext(const SessionContextInput &in)
{
    SessionContext ctx;
    const QString home = QFileInfo(in.home).canonicalFilePath();
    const bool haveHome = !home.isEmpty() && home != QLatin1String("/");

    // ---- user instructions
    if (haveHome) {
        const QString claudeDir = home + QStringLiteral("/.claude");
        ContextFile user = fileEntry(QStringLiteral("user/CLAUDE.md"), QStringLiteral("instructions"), QStringLiteral("user"),
                                     QStringLiteral("claude"), QStringLiteral("instructions"),
                                     claudeDir + QStringLiteral("/CLAUDE.md"), QStringLiteral("~/.claude/CLAUDE.md"));
        const bool claudeRuntime = in.runtime == QLatin1String("claude");
        if (user.exists) {
            user.status = claudeRuntime ? QStringLiteral("unverified") : QStringLiteral("inactive");
            user.reason = claudeRuntime ? kUserUnverified : QStringLiteral("For Claude Code; this session runs another runtime.");
        } else {
            user.status = QStringLiteral("missing");
            user.reason = QStringLiteral("You have no user instructions for Claude Code yet.");
            ctx.canAddUserInstructions = pathProblem(user.path).isEmpty() || !QFileInfo::exists(claudeDir);
        }
        ctx.instructions << user;
        for (const QString &p : markdownFiles(claudeDir + QStringLiteral("/rules"), true, kMaxRuleFiles)) {
            const QString rel = p.mid(claudeDir.size() + 1);
            ContextFile r = fileEntry(QStringLiteral("user/") + rel, QStringLiteral("instructions"), QStringLiteral("user"),
                                      QStringLiteral("claude"), QStringLiteral("rules"), p, QStringLiteral("~/.claude/") + rel);
            r.status = claudeRuntime ? QStringLiteral("unverified") : QStringLiteral("inactive");
            r.reason = claudeRuntime ? kUserUnverified : QStringLiteral("For Claude Code; this session runs another runtime.");
            ctx.instructions << r;
        }
        const QString codex = home + QStringLiteral("/.codex/AGENTS.md");
        if (isRegularFile(codex)) {
            ContextFile c = fileEntry(QStringLiteral("user/codex/AGENTS.md"), QStringLiteral("instructions"), QStringLiteral("user"),
                                      QStringLiteral("codex"), QStringLiteral("instructions"), codex, QStringLiteral("~/.codex/AGENTS.md"));
            const bool codexRuntime = in.runtime == QLatin1String("codex");
            c.status = codexRuntime ? QStringLiteral("unverified") : QStringLiteral("inactive");
            c.reason = codexRuntime ? QStringLiteral("Codex reads your AGENTS.md; Licode has not yet verified it under its restricted start.")
                                    : kCodexInactive;
            ctx.instructions << c;
        }
    }

    // ---- project instructions and rules (from the trust inspection)
    const QDir launch(in.project.launchDir);
    for (const ProjectSource &s : in.sources) {
        if (s.kind != QLatin1String("instructions") && s.kind != QLatin1String("rules"))
            continue;
        const QString abs = QDir::cleanPath(launch.absoluteFilePath(s.path));
        QStringList files;
        if (s.kind == QLatin1String("rules"))
            files = markdownFiles(abs, true, kMaxRuleFiles);
        else if (isRegularFile(abs))
            files << abs;
        for (const QString &p : files) {
            const QString rel = launch.relativeFilePath(p);
            ContextFile f = fileEntry(QStringLiteral("project/") + rel, QStringLiteral("instructions"), QStringLiteral("project"),
                                      QStringLiteral("claude"), s.kind, p, rel);
            if (in.runtime == QLatin1String("codex"))
                f.runtime = QStringLiteral("codex");
            f.status = QStringLiteral("inactive");
            f.reason = kProjectInactive;
            if (in.trusted && s.kind == QLatin1String("instructions")) {
                f.status = QStringLiteral("unverified");
                f.reason = QStringLiteral("Project instructions are loaded at launch. This file may have changed since that snapshot.");
            }
            ctx.instructions << f;
        }
    }

    // ---- memory: ~/.claude/projects/<key>/memory/*.md
    if (haveHome && in.runtime == QLatin1String("claude")) {
        ctx.memoryDir = home + QStringLiteral("/.claude/projects/") + claudeProjectKey(claudeMemoryProject(in.project))
            + QStringLiteral("/memory");
        ctx.memoryDirExists = QFileInfo(ctx.memoryDir).isDir() && !isSymlink(ctx.memoryDir);
        ctx.memoryStatus = QStringLiteral("unverified");
        ctx.memoryReason = kMemoryUnverified;
        QStringList files = ctx.memoryDirExists ? markdownFiles(ctx.memoryDir, false, 500) : QStringList();
        // The index first.
        std::stable_sort(files.begin(), files.end(), [](const QString &a, const QString &b) {
            return a.endsWith(QLatin1String("/MEMORY.md")) && !b.endsWith(QLatin1String("/MEMORY.md"));
        });
        for (const QString &p : files) {
            const QString name = QFileInfo(p).fileName();
            ContextFile m = fileEntry(QStringLiteral("memory/") + name, QStringLiteral("memory"), QStringLiteral("user"),
                                      QStringLiteral("claude"), QStringLiteral("memory"), p, name);
            m.status = ctx.memoryStatus;
            m.reason = name == QLatin1String("MEMORY.md") ? QStringLiteral("The memory index Claude Code reads first.") : kMemoryUnverified;
            m.deletable = true;
            QFile f(p);
            if (f.open(QIODevice::ReadOnly))
                readFrontMatter(QString::fromUtf8(f.read(8192)), &m.title, &m.description);
            ctx.memory << m;
        }
    }

    // ---- connectors
    if (haveHome) {
        const QJsonObject claudeJson = readJsonObject(home + QStringLiteral("/.claude.json"), kMaxClaudeJsonBytes);
        addServers(&ctx.connectors, claudeJson.value(QStringLiteral("mcpServers")), QStringLiteral("user"),
                   QStringLiteral("~/.claude.json"), kStrictMcp);
        const QJsonObject projects = claudeJson.value(QStringLiteral("projects")).toObject();
        QStringList keys{in.project.launchDir};
        if (!in.project.gitRoot.isEmpty() && in.project.gitRoot != in.project.launchDir)
            keys << in.project.gitRoot;
        for (const QString &k : keys)
            addServers(&ctx.connectors, projects.value(k).toObject().value(QStringLiteral("mcpServers")), QStringLiteral("local"),
                       QStringLiteral("~/.claude.json"), kStrictMcp);
    }
    for (const ProjectSource &s : in.sources) {
        if (s.kind != QLatin1String("mcp"))
            continue;
        const QString abs = QDir::cleanPath(launch.absoluteFilePath(s.path));
        addServers(&ctx.connectors, readJsonObject(abs, kMaxClaudeJsonBytes).value(QStringLiteral("mcpServers")),
                   QStringLiteral("project"), Redactor::redact(s.path), kProjectMcp);
    }
    ctx.connectorNotes << QStringLiteral(
        "Connectors from your claude.ai account and plugins are not listed here; --strict-mcp-config keeps them "
        "off as well.");
    return ctx;
}

ContextFileContent readContextFile(const ContextFile &file)
{
    ContextFileContent r;
    if (!QFileInfo::exists(file.path) && !isSymlink(file.path)) {
        r.ok = true;
        const QString dir = QFileInfo(file.path).absolutePath();
        r.editable = file.id == QLatin1String("user/CLAUDE.md")
            && ((!QFileInfo::exists(dir) && !isSymlink(dir)) || pathProblem(file.path).isEmpty());
        if (!r.editable)
            r.notEditableReason = QStringLiteral("The file does not exist.");
        return r;
    }
    if (isSymlink(file.path) || !isRegularFile(file.path)) {
        r.error = QStringLiteral("%1 is not a regular file").arg(file.display);
        return r;
    }
    QFile f(file.path);
    if (!f.open(QIODevice::ReadOnly)) {
        r.error = QStringLiteral("%1 cannot be read").arg(file.display);
        return r;
    }
    if (f.size() > kMaxContextFileBytes) {
        r.error = QStringLiteral("%1 is larger than %2 KiB").arg(file.display).arg(kMaxContextFileBytes / 1024);
        return r;
    }
    const QByteArray bytes = f.readAll();
    r.ok = true;
    r.sha256 = sha256Hex(bytes);
    if (!looksLikeText(bytes)) {
        r.content = QStringLiteral("(binary or not UTF-8: not shown)");
        r.notEditableReason = QStringLiteral("The file is not UTF-8 text.");
        return r;
    }
    const QString text = QString::fromUtf8(bytes);
    r.content = Redactor::redact(text);
    r.redacted = r.content != text;
    const QString problem = pathProblem(file.path);
    if (r.redacted)
        r.notEditableReason = QStringLiteral(
            "Licode hid text that looks like a secret, so saving here would overwrite it. Edit this file in a text "
            "editor instead.");
    else if (!problem.isEmpty())
        r.notEditableReason = QStringLiteral("Licode does not write it: %1.").arg(problem);
    else if (!QFileInfo(file.path).isWritable())
        r.notEditableReason = QStringLiteral("The file is read-only.");
    r.editable = r.notEditableReason.isEmpty();
    return r;
}

namespace {

ContextWriteResult failure(const QString &kind, const QString &message)
{
    ContextWriteResult r;
    r.kind = kind;
    r.message = message;
    return r;
}

// The checks before a write or delete: the file is still what the person
// saw, and nothing redirects the write.
std::optional<ContextWriteResult> checkBeforeChange(const ContextFile &file, const QByteArray &baseSha256, bool creating)
{
    const ContextFileContent now = readContextFile(file);
    if (!now.ok)
        return failure(QStringLiteral("not_editable"), now.error);
    if (now.sha256 != baseSha256)
        return failure(QStringLiteral("changed_on_disk"),
                       QStringLiteral("%1 changed since it was opened; open it again to see the new version").arg(file.display));
    if (creating)
        return std::nullopt;
    if (!now.editable)
        return failure(QStringLiteral("not_editable"), now.notEditableReason);
    return std::nullopt;
}

} // namespace

ContextWriteResult writeContextFile(const ContextFile &file, const QString &content, const QByteArray &baseSha256)
{
    const QByteArray bytes = content.toUtf8();
    if (bytes.size() > kMaxContextFileBytes)
        return failure(QStringLiteral("not_editable"), QStringLiteral("the text is larger than %1 KiB").arg(kMaxContextFileBytes / 1024));
    if (bytes.contains('\0'))
        return failure(QStringLiteral("not_editable"), QStringLiteral("the text contains a NUL character"));
    const bool creating = !QFileInfo::exists(file.path) && !isSymlink(file.path);
    if (creating && file.id != QLatin1String("user/CLAUDE.md"))
        return failure(QStringLiteral("not_editable"), QStringLiteral("%1 does not exist").arg(file.display));
    if (creating) {
        // ~/.claude itself may be missing on a fresh account: create it private.
        const QString dir = QFileInfo(file.path).absolutePath();
        if (!QFileInfo::exists(dir) && !isSymlink(dir)) {
            if (::mkdir(QFile::encodeName(dir).constData(), 0700) != 0)
                return failure(QStringLiteral("write_failed"), QStringLiteral("cannot create the folder for %1").arg(file.display));
        }
        const QString problem = pathProblem(file.path);
        if (!problem.isEmpty())
            return failure(QStringLiteral("not_editable"), QStringLiteral("Licode does not write %1: %2").arg(file.display, problem));
    }
    if (auto refused = checkBeforeChange(file, baseSha256, creating))
        return *refused;

    const QFileDevice::Permissions before = creating ? (QFileDevice::ReadOwner | QFileDevice::WriteOwner)
                                                     : QFileInfo(file.path).permissions();
    QSaveFile out(file.path);
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit())
        return failure(QStringLiteral("write_failed"), QStringLiteral("%1 could not be saved: %2").arg(file.display, out.errorString()));
    QFile::setPermissions(file.path, before);
    ContextWriteResult r;
    r.ok = true;
    r.sha256 = sha256Hex(bytes);
    return r;
}

ContextWriteResult deleteContextFile(const ContextFile &file, const QByteArray &baseSha256)
{
    if (!file.deletable)
        return failure(QStringLiteral("not_editable"), QStringLiteral("only memory entries can be deleted"));
    if (!QFileInfo::exists(file.path))
        return failure(QStringLiteral("changed_on_disk"), QStringLiteral("%1 is already gone").arg(file.display));
    const QString problem = pathProblem(file.path);
    if (!problem.isEmpty())
        return failure(QStringLiteral("not_editable"), QStringLiteral("Licode does not delete %1: %2").arg(file.display, problem));
    // A file whose text was redacted may still be deleted: nothing is overwritten.
    const ContextFileContent now = readContextFile(file);
    if (!now.ok)
        return failure(QStringLiteral("not_editable"), now.error);
    if (now.sha256 != baseSha256)
        return failure(QStringLiteral("changed_on_disk"),
                       QStringLiteral("%1 changed since it was opened; open it again first").arg(file.display));
    if (!QFile::remove(file.path))
        return failure(QStringLiteral("write_failed"), QStringLiteral("%1 could not be deleted").arg(file.display));
    ContextWriteResult r;
    r.ok = true;
    return r;
}

} // namespace licode
