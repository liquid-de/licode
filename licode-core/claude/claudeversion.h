// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "permissionmode.h"

#include <QString>
#include <QStringList>
#include <optional>

namespace licode {

struct ClaudeVersion {
    int major = 0, minor = 0, patch = 0;
    QString text() const;
    bool operator==(const ClaudeVersion &) const = default;
};

// Parses `claude --version` output such as "2.1.346 (Claude Code)".
std::optional<ClaudeVersion> parseClaudeVersion(const QString &output);

// Claude Code versions whose behavior Licode verified in Phase 0
// (docs/capabilities.md). Every headless run depends on guarantees recorded
// only for these versions: the restricted launch keeping project
// configuration inactive, host approval requests, mode preservation and
// interruption. Licode refuses other versions until they are verified.
QStringList claudeTestedVersions();
bool isClaudeVersionTested(const ClaudeVersion &version);

// Whether a headless run can offer the mode on a tested version, and the
// argument passed to `claude --permission-mode`.
struct ClaudeModeSupport {
    bool supported = false;
    QString claudeArgument;    // e.g. "manual", "acceptEdits", "plan"
    QString reportedMode;      // what Claude reports in system/init, e.g. "default"
    QString reason;            // why unsupported
};

ClaudeModeSupport claudeHeadlessModeSupport(PermissionMode mode);

// The same for an interactive session (licode in a terminal), where a person
// answers approval requests: at start and for a mid-session change through
// `set_permission_mode` (Verified for Claude 2.1.346, E05 manual-allow).
ClaudeModeSupport claudeInteractiveModeSupport(PermissionMode mode);

// Licode's mode for a mode name Claude reports ("default", "acceptEdits",
// "plan", "auto", "bypassPermissions"); nullopt for anything else.
std::optional<PermissionMode> permissionModeFromClaude(const QString &reported);

} // namespace licode
