// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "permissionmode.h"

#include <QString>
#include <QStringList>
#include <optional>

namespace licode {

struct CodexVersion {
    int major = 0, minor = 0, patch = 0;
    QString text() const;
    bool operator==(const CodexVersion &) const = default;
};

// Parses `codex --version` output such as "codex-cli 0.178.0".
std::optional<CodexVersion> parseCodexVersion(const QString &output);

// Codex versions whose app-server behaviour Licode verified against the
// local mock model (docs/capabilities.md, "Codex"): restricted start,
// the trust side effect, credential isolation, approvals, interrupt,
// overrides, resume and fork, ephemeral history, and the user-home pins.
// Each has its schema under protocol/codex/<version>/. Other versions are
// refused, as for Claude Code.
QStringList codexTestedVersions();
bool isCodexVersionTested(const CodexVersion &version);

// Whether Licode can offer the mode with Codex, and how it maps.
struct CodexModeSupport {
    bool supported = false;
    QString approvalPolicy; // AskForApproval: "on-request", "never", ...
    QString sandbox;        // SandboxPolicy type per turn
    QString reason;         // why unsupported
};

// `interactive`: a person answers approvals (terminal, desktop). Headless
// runs deny host approvals. Auto routes escalations through the automatic reviewer.
CodexModeSupport codexModeSupport(PermissionMode mode, bool interactive);

} // namespace licode
