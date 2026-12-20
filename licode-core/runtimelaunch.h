// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"
#include "config.h"
#include "exitcode.h"
#include "permissionmode.h"
#include "project.h"
#include "runtimeenvironment.h"
#include "runtimeversion.h"

#include <QString>
#include <QStringList>

namespace licode {

// Everything checked before a runtime may start, shared by `licode -p`,
// the interactive terminal and `licode app-server`, in this order:
//  1. the project, and HOME, XDG and Licode's config folder outside it (7);
//  2. settings.json readable (1);
//  3. Bypass opt-in (3);
//  4. providers.json readable, executable discovery (5);
//  5. a runnable runtime version (5);
//  6. the permission mode available for this runtime and kind of run (6);
//  7. Codex only: no repository skills, which Codex loads in an untrusted
//     folder with no switch, so Open restricted cannot hold (7).
struct RuntimeLaunch {
    Runtime runtime = Runtime::Claude;
    ExitCode code = ExitSuccess; // anything else: refuse with kind and message
    QString kind;
    QString message;

    ProjectLocation project;
    QList<ProjectSource> sources; // project configuration that stays inactive
    RuntimeEnvironment environment;
    UserConfig config;
    QString executable;
    QString openTerminalExecutable; // optional open-terminal path for Gemini/Local
    QString version;              // empty until read
    VersionStatus versionStatus = VersionStatus::Refused;
    QStringList verifiedVersions;

    // Codex: folders pinned untrusted for this launch (the project roots and
    // any the user's own Codex trusts that contain them), and user-level
    // skill folders of other runtimes to offer (~/.claude/skills).
    QStringList codexUntrustedRoots;
    QStringList codexExtraSkillRoots;

    bool ok() const { return code == ExitSuccess; }
    QString systemPrompt() const
    {
        if (config.shareSystemPrompt)
            return config.sharedSystemPrompt;
        switch (runtime) {
        case Runtime::Claude:
            return config.claudeSystemPrompt;
        case Runtime::Codex:
            return config.codexSystemPrompt;
        case Runtime::Gemini:
            return config.geminiSystemPrompt;
        case Runtime::Local:
            return config.localSystemPrompt;
        }
        return {};
    }
};

RuntimeLaunch prepareLaunch(Runtime runtime, const QString &directory, PermissionMode mode, bool interactive);

// The runtime a run uses: the explicit choice, else the one a qualified
// model names ("codex:gpt-…"), else Claude Code.
Runtime chooseRuntime(std::optional<Runtime> explicitRuntime, const QString &model);

} // namespace licode
