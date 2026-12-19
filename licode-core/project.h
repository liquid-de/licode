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

// The same for Codex (docs/capabilities.md, Codex E01): AGENTS.md and
// AGENTS.override.md, .codex/ (config.toml, hooks.json, rules, skills) and
// .agents/skills, from the launch folder up to the Git root (the launch
// folder only outside Git). Codex itself reads ancestors no higher than
// the project root.
QList<ProjectSource> inspectCodexSources(const ProjectLocation &project);

// Read a bounded snapshot of the discovered project instruction files.
// Executable configuration is never read here. On failure, returns false.
bool readProjectInstructions(const ProjectLocation &project, const QList<ProjectSource> &sources,
                             QString *instructions, QString *error);

// Repository skill folders among the Codex sources. Codex loads them even
// in an untrusted folder, with no switch to turn them off, so Licode cannot
// open such a project restricted with Codex (docs/design.md).
QStringList codexRepositorySkillFolders(const QList<ProjectSource> &codexSources);

} // namespace licode
