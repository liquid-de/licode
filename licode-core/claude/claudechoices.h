// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudesession.h"
#include "config.h"

#include <QJsonObject>
#include <QList>
#include <QString>

namespace licode {

// One answer an approval card offers. The terminal shows `key`; graphical
// clients show `label`. Both come from here so every interface offers the
// same choices for the same request.
struct ApprovalOption {
    QChar key;              // 'y', 'n' or 'a'
    QString label;          // e.g. "allow", "approve, continue in Accept edits"
    ApprovalChoice choice = ApprovalChoice::Deny;
    PermissionMode mode = PermissionMode::Manual; // with AllowAndSwitchMode

    // {"key":"y","label":..,"decision":"allow"|"deny"|"allow_and_switch_mode","mode":..}
    QJsonObject toJson() const;
};

// The answers Licode offers for a request:
//  - ExitPlanMode: approve and continue in the mode from before Plan ('y'),
//    or in Auto, Accept edits or Manual; or keep planning (with feedback);
//  - AskUserQuestion: decline only (answering it through the approval is not verified);
//  - otherwise allow, deny and, when Claude suggests a session mode Licode can
//    honour, allow and switch to it after the turn.
QList<ApprovalOption> approvalOptions(const ClaudeApproval &approval);

// The option matching an answer, or nullptr when the answer is not one the
// request offered (a client must never pick a choice that was not shown).
const ApprovalOption *findApprovalOption(const QList<ApprovalOption> &options, ApprovalChoice choice,
                                         PermissionMode mode);

QString approvalChoiceName(ApprovalChoice choice); // "allow", "deny", "allow_and_switch_mode"
std::optional<ApprovalChoice> parseApprovalChoice(const QString &name);

// Why `mode` cannot be selected in an interactive session (terminal or
// desktop) with this configuration; empty when it can. Bypass also needs
// "allowBypassPermissions" in settings.json.
QString interactiveModeUnavailableReason(PermissionMode mode, const UserConfig &config);
QString interactiveModeUnavailableReason(Runtime runtime, PermissionMode mode, const UserConfig &config);

// The title used on cards and status lines: "Manual", "Accept edits", ...
QString permissionModeTitle(PermissionMode mode);

// The approval as clients show it: redacted fields plus the options.
QJsonObject approvalToJson(const ClaudeApproval &approval);

} // namespace licode
