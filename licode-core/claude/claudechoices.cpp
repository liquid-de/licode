// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "claude/claudechoices.h"

#include "claude/claudeversion.h"
#include "codex/codexversion.h"

#include <QJsonArray>

namespace licode {

QString permissionModeTitle(PermissionMode mode)
{
    switch (mode) {
    case PermissionMode::Manual: return QStringLiteral("Manual");
    case PermissionMode::AcceptEdits: return QStringLiteral("Accept edits");
    case PermissionMode::Auto: return QStringLiteral("Auto");
    case PermissionMode::Plan: return QStringLiteral("Plan");
    case PermissionMode::Bypass: return QStringLiteral("Bypass permissions");
    }
    return {};
}

QString approvalChoiceName(ApprovalChoice choice)
{
    switch (choice) {
    case ApprovalChoice::Allow: return QStringLiteral("allow");
    case ApprovalChoice::Deny: return QStringLiteral("deny");
    case ApprovalChoice::AllowAndSwitchMode: return QStringLiteral("allow_and_switch_mode");
    }
    return QStringLiteral("deny");
}

std::optional<ApprovalChoice> parseApprovalChoice(const QString &name)
{
    if (name == QLatin1String("allow"))
        return ApprovalChoice::Allow;
    if (name == QLatin1String("deny"))
        return ApprovalChoice::Deny;
    if (name == QLatin1String("allow_and_switch_mode"))
        return ApprovalChoice::AllowAndSwitchMode;
    return std::nullopt;
}

QJsonObject ApprovalOption::toJson() const
{
    QJsonObject o{{QStringLiteral("key"), QString(key)},
                  {QStringLiteral("label"), label},
                  {QStringLiteral("decision"), approvalChoiceName(choice)}};
    if (choice == ApprovalChoice::AllowAndSwitchMode)
        o.insert(QStringLiteral("mode"), permissionModeName(mode));
    return o;
}

QList<ApprovalOption> approvalOptions(const ClaudeApproval &a)
{
    QList<ApprovalOption> out;
    if (a.runtime == Runtime::Codex) {
        // Codex's decisions "accept" and "decline" (E05-equivalent workflow,
        // approval-accept/approval-decline). "acceptForSession" and execpolicy
        // amendments would change what later turns may do without asking, so
        // they are not offered.
        out << ApprovalOption{QLatin1Char('y'), QStringLiteral("allow"), ApprovalChoice::Allow, PermissionMode::Manual};
        out << ApprovalOption{QLatin1Char('n'), QStringLiteral("deny"), ApprovalChoice::Deny, PermissionMode::Manual};
        return out;
    }
    if (a.tool == QLatin1String("ExitPlanMode")) {
        out << ApprovalOption{QLatin1Char('y'), QStringLiteral("approve, continue in Manual"),
                              ApprovalChoice::AllowAndSwitchMode, PermissionMode::Manual};
        if (claudeInteractiveModeSupport(PermissionMode::AcceptEdits).supported)
            out << ApprovalOption{QLatin1Char('a'), QStringLiteral("approve, continue in Accept edits"),
                                  ApprovalChoice::AllowAndSwitchMode, PermissionMode::AcceptEdits};
        out << ApprovalOption{QLatin1Char('n'), QStringLiteral("keep planning"), ApprovalChoice::Deny,
                              PermissionMode::Manual};
        return out;
    }
    if (a.tool == QLatin1String("AskUserQuestion")) {
        // Answering through the approval is not verified: decline, and the
        // person answers in their next message.
        out << ApprovalOption{QLatin1Char('n'), QStringLiteral("decline (answer in your next message)"),
                              ApprovalChoice::Deny, PermissionMode::Manual};
        return out;
    }
    out << ApprovalOption{QLatin1Char('y'), QStringLiteral("allow"), ApprovalChoice::Allow, PermissionMode::Manual};
    out << ApprovalOption{QLatin1Char('n'), QStringLiteral("deny"), ApprovalChoice::Deny, PermissionMode::Manual};
    if (!a.modeSuggestions.isEmpty()) {
        const PermissionMode m = a.modeSuggestions.first();
        out << ApprovalOption{QLatin1Char('a'), QStringLiteral("allow, then %1 after this turn").arg(permissionModeTitle(m)),
                              ApprovalChoice::AllowAndSwitchMode, m};
    }
    return out;
}

const ApprovalOption *findApprovalOption(const QList<ApprovalOption> &options, ApprovalChoice choice,
                                         PermissionMode mode)
{
    for (const ApprovalOption &o : options) {
        if (o.choice != choice)
            continue;
        if (choice == ApprovalChoice::AllowAndSwitchMode && o.mode != mode)
            continue;
        return &o;
    }
    return nullptr;
}

QString interactiveModeUnavailableReason(PermissionMode mode, const UserConfig &config)
{
    return interactiveModeUnavailableReason(Runtime::Claude, mode, config);
}

QString interactiveModeUnavailableReason(Runtime runtime, PermissionMode mode, const UserConfig &config)
{
    if (mode == PermissionMode::Bypass && !config.allowBypassPermissions)
        return QStringLiteral("needs \"allowBypassPermissions\": true in settings.json");
    if (runtime == Runtime::Codex) {
        const CodexModeSupport s = codexModeSupport(mode, true);
        return s.supported ? QString() : s.reason;
    }
    const ClaudeModeSupport s = claudeInteractiveModeSupport(mode);
    return s.supported ? QString() : s.reason;
}

QJsonObject approvalToJson(const ClaudeApproval &a)
{
    QJsonArray options;
    for (const ApprovalOption &o : approvalOptions(a))
        options.append(o.toJson());
    QJsonArray other;
    for (const QString &s : a.otherSuggestions)
        other.append(s);
    return {{QStringLiteral("runtime"), runtimeName(a.runtime)},
            {QStringLiteral("request_id"), a.requestId},
            {QStringLiteral("tool_use_id"), a.toolUseId},
            {QStringLiteral("tool"), a.tool},
            {QStringLiteral("description"), a.description},
            {QStringLiteral("decision_reason"), a.decisionReason},
            {QStringLiteral("input"), a.input},
            {QStringLiteral("requires_user_interaction"), a.requiresUserInteraction},
            {QStringLiteral("options"), options},
            {QStringLiteral("other_suggestions"), other}};
}

} // namespace licode
