// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

namespace licode {

// The folder a run works in, and the roots that count as "inside the project"
// for executable discovery: the launch directory and, when there is one, the
// enclosing Git work tree (found by looking for .git, without running git).
struct ProjectLocation {
    QString launchDir;  // canonical
    QString gitRoot;    // canonical, empty outside Git
    // Excludes the home directory and "/"; see project.cpp.
    QStringList roots() const;
};

ProjectLocation locateProject(const QString &dir);

// True when path, or its symlink-resolved target, is inside one of roots.
bool isInsideAny(const QString &path, const QStringList &roots);

// The user's home directory from the password database, canonical. Never
// $HOME: the launching shell (a project's direnv, say) can change that.
QString accountHomeDirectory();

// A project or ancestor configuration source Claude Code would read on a
// default launch (docs/capabilities.md, E01). Listed, never executed.
struct ProjectSource {
    QString path;      // relative to the launch directory, e.g. "../CLAUDE.md"
    QString kind;      // "instructions", "settings", "mcp", "skills", ...
    bool executable;   // can run commands or change routing (hooks, env, helpers, MCP)
};

// Sources from the launch directory up to (not including) the user's home
// directory, or the filesystem root. User-level ~/.claude is not listed.
QList<ProjectSource> inspectClaudeSources(const ProjectLocation &project);

} // namespace licode
