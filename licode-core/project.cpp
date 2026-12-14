// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "project.h"

#include <QDir>
#include <QFileInfo>

namespace licode {

QStringList ProjectLocation::roots() const
{
    // The home directory and the filesystem root are never treated as a
    // project for exclusion: ~/.local/bin would otherwise be excluded when a
    // command runs from ~, or when ~ holds a dotfiles repository.
    const QString home = QDir(QDir::homePath()).canonicalPath();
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
    // From docs/capabilities.md (Claude 2.1.346, E01): CLAUDE.md, AGENTS.md
    // and .mcp.json are read upwards; settings come from the launch folder.
    static const Probe probes[] = {
        {"CLAUDE.md", "instructions", false, true},
        {"CLAUDE.local.md", "instructions", false, false},
        {"AGENTS.md", "instructions", false, true},
        {".claude/settings.json", "settings", true, false},
        {".claude/settings.local.json", "settings", true, false},
        {".claude/rules", "rules", false, false},
        {".claude/skills", "skills", true, false},
        {".claude/commands", "commands", false, false},
        {".claude/agents", "subagents", false, false},
        {".mcp.json", "mcp", true, true},
    };

    QList<ProjectSource> out;
    const QString home = QDir(QDir::homePath()).canonicalPath();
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

} // namespace licode
