// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudeversion.h"

#include "runtimeenvironment.h"

#include <QProcessEnvironment>
#include <QString>
#include <optional>

namespace licode {

// Read-only checks of an installed Claude Code. They run from the
// filesystem root, never from a project, because `claude` reads settings
// from its working directory (docs/capabilities.md, "Other observations").
struct ClaudeVersionProbe {
    bool ran = false;
    std::optional<ClaudeVersion> version;
    QString rawOutput;  // first line, redacted
    QString error;
};

struct ClaudeAuthProbe {
    bool ran = false;
    std::optional<bool> loggedIn;
    QString authMethod;   // e.g. "claude.ai", "api_key"
    QString apiProvider;  // e.g. "firstParty"
    QString error;
    // Only these three fields are read. Email, organisation and plan
    // details in the same output are ignored and never stored or shown.
};

ClaudeVersionProbe probeClaudeVersion(const QString &executable, int timeoutMs = 15000,
                                      const QProcessEnvironment &env = defaultRuntimeEnvironment());
ClaudeAuthProbe probeClaudeAuth(const QString &executable, int timeoutMs = 15000,
                                const QProcessEnvironment &env = defaultRuntimeEnvironment());

} // namespace licode
