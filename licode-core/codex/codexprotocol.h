// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QJsonObject>
#include <QStringList>

// The Codex app-server methods and fields the adapter uses, by their names
// in the pinned schema (protocol/codex/<version>/schema). tests/test_codex
// checks every name below against each tested version's schema, so a
// version that renames or drops one fails the build's tests, not a session.
namespace licode::codex {

// Client requests (ClientRequest.json).
inline constexpr const char *kInitialize = "initialize";
inline constexpr const char *kThreadStart = "thread/start";
inline constexpr const char *kThreadCompactStart = "thread/compact/start";
inline constexpr const char *kThreadFork = "thread/fork";
inline constexpr const char *kThreadRevert = "thread/revert";
inline constexpr const char *kThreadResume = "thread/resume";
inline constexpr const char *kTurnStart = "turn/start";
inline constexpr const char *kTurnInterrupt = "turn/interrupt";
inline constexpr const char *kModelList = "model/list";
inline constexpr const char *kAccountRead = "account/read";
inline constexpr const char *kAccountRateLimitsRead = "account/rateLimits/read";
inline constexpr const char *kSkillsExtraRootsSet = "skills/extraRoots/set";
// Client notification (ClientNotification.json).
inline constexpr const char *kInitialized = "initialized";

// Server notifications (ServerNotification.json).
inline constexpr const char *kTurnStarted = "turn/started";
inline constexpr const char *kTurnCompleted = "turn/completed";
inline constexpr const char *kItemStarted = "item/started";
inline constexpr const char *kItemCompleted = "item/completed";
inline constexpr const char *kAgentMessageDelta = "item/agentMessage/delta";
inline constexpr const char *kTokenUsageUpdated = "thread/tokenUsage/updated";
inline constexpr const char *kError = "error";
inline constexpr const char *kServerRequestResolved = "serverRequest/resolved";

// Server requests (ServerRequest.json).
inline constexpr const char *kCommandApproval = "item/commandExecution/requestApproval";
inline constexpr const char *kFileChangeApproval = "item/fileChange/requestApproval";
inline constexpr const char *kMcpElicitation = "mcpServer/elicitation/request";

inline QStringList clientRequests()
{
    return {QString::fromLatin1(kInitialize), QString::fromLatin1(kThreadStart), QString::fromLatin1(kThreadFork),
            QString::fromLatin1(kThreadRevert), QString::fromLatin1(kThreadResume), QString::fromLatin1(kThreadCompactStart), QString::fromLatin1(kTurnStart), QString::fromLatin1(kTurnInterrupt), QString::fromLatin1(kModelList),
            QString::fromLatin1(kAccountRead), QString::fromLatin1(kAccountRateLimitsRead), QString::fromLatin1(kSkillsExtraRootsSet)};
}
inline QStringList serverNotifications()
{
    return {QString::fromLatin1(kTurnStarted), QString::fromLatin1(kTurnCompleted), QString::fromLatin1(kItemStarted),
            QString::fromLatin1(kItemCompleted), QString::fromLatin1(kAgentMessageDelta),
            QString::fromLatin1(kTokenUsageUpdated), QString::fromLatin1(kError),
            QString::fromLatin1(kServerRequestResolved)};
}
inline QStringList serverRequests()
{
    return {QString::fromLatin1(kCommandApproval), QString::fromLatin1(kFileChangeApproval),
            QString::fromLatin1(kMcpElicitation)};
}

// Parameters each request sends, by schema type name: checked against
// the "properties" of that type in every tested schema.
struct ParamUse {
    const char *type;
    QStringList fields;
};
inline QList<ParamUse> parameterUses()
{
    return {
        {"InitializeParams", {QStringLiteral("clientInfo"), QStringLiteral("capabilities")}},
        {"ModelListParams", {QStringLiteral("cursor")}},
        {"ThreadStartParams", {QStringLiteral("cwd"), QStringLiteral("approvalPolicy"), QStringLiteral("approvalsReviewer"),
                               QStringLiteral("sandbox"), QStringLiteral("ephemeral"), QStringLiteral("model"),
                               QStringLiteral("config")}},
        {"ThreadForkParams", {QStringLiteral("threadId"), QStringLiteral("cwd"), QStringLiteral("approvalPolicy"),
                              QStringLiteral("approvalsReviewer"), QStringLiteral("sandbox"), QStringLiteral("ephemeral"),
                              QStringLiteral("excludeTurns"), QStringLiteral("model"), QStringLiteral("config")}},
        {"ThreadResumeParams", {QStringLiteral("threadId"), QStringLiteral("cwd"), QStringLiteral("approvalPolicy"),
                                QStringLiteral("approvalsReviewer"), QStringLiteral("sandbox"), QStringLiteral("excludeTurns"),
                                QStringLiteral("model"), QStringLiteral("config")}},
        {"ThreadRevertParams", {QStringLiteral("threadId"), QStringLiteral("beforeTurnId")}},
        {"ThreadCompactStartParams", {QStringLiteral("threadId")}},
        {"TurnStartParams", {QStringLiteral("threadId"), QStringLiteral("input"), QStringLiteral("approvalPolicy"),
                             QStringLiteral("sandboxPolicy"), QStringLiteral("approvalsReviewer"), QStringLiteral("model"), QStringLiteral("effort")}},
        {"TurnInterruptParams", {QStringLiteral("threadId"), QStringLiteral("turnId")}},
        {"SkillsExtraRootsSetParams", {QStringLiteral("extraRoots")}},
    };
}

// turn/start.collaborationMode (Plan mode) is experimental API: absent from
// TurnStartParams in the stable schema. The types it carries are still
// generated, so they are checked against the schema's "definitions".
inline QList<ParamUse> experimentalTypeUses()
{
    return {
        {"CollaborationMode", {QStringLiteral("mode"), QStringLiteral("settings")}},
        {"Settings", {QStringLiteral("model"), QStringLiteral("reasoning_effort"), QStringLiteral("developer_instructions")}},
    };
}
// ModeKind values Licode sends.
inline QStringList collaborationModes()
{
    return {QStringLiteral("plan"), QStringLiteral("default")};
}

} // namespace licode::codex

namespace licode {
// {"id":id,"method":"initialize","params":{"clientInfo":{"name":"licode",...}}}
QJsonObject codexInitializeRequest(int id);
} // namespace licode
