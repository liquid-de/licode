// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "project.h"

#include <QDir>
#include <QFileInfo>
#include <QFile>

#include <algorithm>
#include <fcntl.h>
#include <sys/stat.h>

#include <pwd.h>
#include <unistd.h>

namespace licode {

QString accountHomeDirectory()
{
    const passwd *account = ::getpwuid(::geteuid());
    if (!account || !account->pw_dir || !*account->pw_dir)
        return {};
    return QDir(QString::fromLocal8Bit(account->pw_dir)).canonicalPath();
}

QStringList ProjectLocation::roots() const
{
    // The home directory and the filesystem root are never treated as a
    // project for exclusion: ~/.local/bin would otherwise be excluded when a
    // command runs from ~, or when ~ holds a dotfiles repository.
    const QString home = accountHomeDirectory();
    QStringList out;
    for (const QString &r : {launchDir, gitRoot}) {
        if (!r.isEmpty() && r != home && r != QLatin1String("/") && !out.contains(r))
            out << r;
    }
    return out;
}

ProjectLocation locateProject(const QString &dir)
{
    ProjectLocation loc;
    loc.launchDir = QFileInfo(dir).canonicalFilePath();
    if (loc.launchDir.isEmpty())
        loc.launchDir = QDir::cleanPath(QFileInfo(dir).absoluteFilePath());
    QDir d(loc.launchDir);
    while (true) {
        if (QFileInfo::exists(d.filePath(QStringLiteral(".git")))) {
            loc.gitRoot = d.canonicalPath();
            break;
        }
        if (!d.cdUp())
            break;
    }
    return loc;
}

static bool under(const QString &path, const QString &root)
{
    if (path.isEmpty() || root.isEmpty())
        return false;
    if (root == QLatin1String("/"))
        return true;
    return path == root || path.startsWith(root + QLatin1Char('/'));
}

bool isInsideAny(const QString &path, const QStringList &roots)
{
    const QString cleaned = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    const QString resolved = QFileInfo(path).canonicalFilePath();
    // The directory holding the path, resolved: catches a symlinked directory.
    const QString parentResolved = QFileInfo(QFileInfo(cleaned).absolutePath()).canonicalFilePath();
    for (const QString &root : roots) {
        if (under(cleaned, root) || under(resolved, root) || under(parentResolved, root))
            return true;
    }
    return false;
}

QList<ProjectSource> inspectClaudeSources(const ProjectLocation &project)
{
    struct Probe {
        const char *rel;
        const char *kind;
        bool executable;
        bool ancestorToo; // Claude reads it from parent folders as well
    };
    // From docs/capabilities.md (Claude 2.1.346, E01, "Launch from a
    // subdirectory"): shared settings come from the launch folder only;
    // CLAUDE.md, AGENTS.md, .mcp.json, local settings, rules, skills,
    // commands and subagents still load from the project above it. Every
    // folder up to the home directory is listed for those: an extra entry
    // in a list of inactive sources is harmless, a missing one is not.
    static const Probe probes[] = {
        {"CLAUDE.md", "instructions", false, true},
        {"CLAUDE.local.md", "instructions", false, false},
        {"AGENTS.md", "instructions", false, true},
        {".claude/settings.json", "settings", true, false},
        {".claude/settings.local.json", "settings", true, true},
        {".claude/rules", "rules", false, true},
        {".claude/skills", "skills", true, true},
        {".claude/commands", "commands", false, true},
        {".claude/agents", "subagents", false, true},
        {".mcp.json", "mcp", true, true},
    };

    QList<ProjectSource> out;
    const QString home = accountHomeDirectory();
    const QDir launch(project.launchDir);
    QDir d(project.launchDir);
    bool first = true;
    while (true) {
        const QString here = d.canonicalPath();
        if (!first && (here == home || here == QLatin1String("/")))
            break;
        for (const Probe &p : probes) {
            if (!first && !p.ancestorToo)
                continue;
            const QString abs = d.filePath(QString::fromLatin1(p.rel));
            if (QFileInfo::exists(abs))
                out.append({launch.relativeFilePath(abs), QString::fromLatin1(p.kind), p.executable});
        }
        first = false;
        if (!d.cdUp())
            break;
    }
    return out;
}

QList<ProjectSource> inspectCodexSources(const ProjectLocation &project)
{
    struct Probe {
        const char *rel;
        const char *kind;
        bool executable;
    };
    static const Probe probes[] = {
        {"AGENTS.md", "instructions", false},
        {"AGENTS.override.md", "instructions", false},
        {".codex/config.toml", "settings", true},
        {".codex/hooks.json", "hooks", true},
        {".codex/rules", "rules", true},
        {".codex/skills", "skills", true},
        {".agents/skills", "skills", true},
    };
    QList<ProjectSource> out;
    const QString stopAt = project.gitRoot.isEmpty() ? project.launchDir : project.gitRoot;
    const QDir launch(project.launchDir);
    QDir d(project.launchDir);
    while (true) {
        for (const Probe &p : probes) {
            const QString abs = d.filePath(QString::fromLatin1(p.rel));
            if (QFileInfo::exists(abs))
                out.append({launch.relativeFilePath(abs), QString::fromLatin1(p.kind), p.executable});
        }
        if (d.canonicalPath() == stopAt || !d.cdUp() || !isInsideAny(d.canonicalPath(), {stopAt}))
            break;
    }
    return out;
}

bool readProjectInstructions(const ProjectLocation &project, const QList<ProjectSource> &sources,
                             QString *instructions, QString *error)
{
    constexpr qint64 maxBytes = 256 * 1024;
    qint64 remaining = maxBytes;
    QStringList sections;
    const QDir launch(project.launchDir);
    // Discovery lists the nearest directory first. Deliver ancestors first.
    for (auto it = sources.crbegin(); it != sources.crend(); ++it) {
        const ProjectSource &source = *it;
        if (source.kind != QLatin1String("instructions") || source.executable)
            continue;
        const QString path = QDir::cleanPath(launch.absoluteFilePath(source.path));
        if (QFileInfo(path).fileName() == QLatin1String("AGENTS.md")) {
            const QString overridePath = launch.relativeFilePath(QFileInfo(path).dir().filePath(QStringLiteral("AGENTS.override.md")));
            if (std::any_of(sources.cbegin(), sources.cend(), [&overridePath](const ProjectSource &candidate) {
                    return candidate.path == overridePath && candidate.kind == QLatin1String("instructions");
                }))
                continue;
        }
        auto fail = [&]() {
            *error = QStringLiteral("Cannot load project instruction %1 (missing, unsafe, or exceeds the 256 KiB instruction limit).").arg(source.path);
            return false;
        };
        if (QFileInfo(path).canonicalFilePath() != path)
            return fail();
        const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0)
            return fail();
        struct stat st {};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > remaining) {
            ::close(fd);
            return fail();
        }
        QFile file;
        if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            return fail();
        }
        const QByteArray bytes = file.read(remaining + 1);
        if (file.error() != QFileDevice::NoError || bytes.size() > remaining || bytes.contains('\0'))
            return fail();
        remaining -= bytes.size();
        sections << QStringLiteral("Project instructions (%1):\n%2").arg(source.path, QString::fromUtf8(bytes));
    }
    *instructions = sections.join(QStringLiteral("\n\n"));
    return true;
}

QStringList codexRepositorySkillFolders(const QList<ProjectSource> &codexSources)
{
    QStringList out;
    for (const ProjectSource &s : codexSources) {
        if (s.kind == QLatin1String("skills"))
            out << s.path;
    }
    return out;
}

} // namespace licode
