// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "events.h"

namespace licode {

QString eventTypeName(EventType type)
{
    switch (type) {
    case EventType::SessionStarted: return QStringLiteral("session_started");
    case EventType::TurnStarted: return QStringLiteral("turn_started");
    case EventType::Text: return QStringLiteral("text");
    case EventType::Image: return QStringLiteral("image");
    case EventType::TextDelta: return QStringLiteral("text_delta");
    case EventType::PromptSuggestion: return QStringLiteral("prompt_suggestion");
    case EventType::ToolCall: return QStringLiteral("tool_call");
    case EventType::ToolResult: return QStringLiteral("tool_result");
    case EventType::ApprovalRequested: return QStringLiteral("approval_requested");
    case EventType::ApprovalAllowed: return QStringLiteral("approval_allowed");
    case EventType::ApprovalDenied: return QStringLiteral("approval_denied");
    case EventType::ApprovalCancelled: return QStringLiteral("approval_cancelled");
    case EventType::Compaction: return QStringLiteral("compaction");
    case EventType::Usage: return QStringLiteral("usage");
    case EventType::ModeChanged: return QStringLiteral("mode_changed");
    case EventType::ModelChanged: return QStringLiteral("model_changed");
    case EventType::EffortChanged: return QStringLiteral("effort_changed");
    case EventType::Error: return QStringLiteral("error");
    case EventType::TurnCompleted: return QStringLiteral("turn_completed");
    case EventType::RuntimeExited: return QStringLiteral("runtime_exited");
    case EventType::Raw: return QStringLiteral("raw");
    }
    return QStringLiteral("raw");
}

QJsonObject Event::toJson() const
{
    QJsonObject out = data;
    out.insert(QStringLiteral("schema"), kEventSchemaVersion);
    out.insert(QStringLiteral("seq"), seq);
    out.insert(QStringLiteral("type"), eventTypeName(type));
    return out;
}

const Event &SessionRecord::append(EventType type, QJsonObject data)
{
    m_events.append(Event{type, m_nextSeq++, std::move(data)});
    return m_events.constLast();
}

void SessionRecord::truncateFromTurn(int turn)
{
    for (qsizetype i = m_events.size(); i-- > 0;) {
        const Event &e = m_events.at(i);
        if (e.type == EventType::TurnStarted && e.data.value(QStringLiteral("turn")).toInt() == turn) {
            m_events.resize(i);
            return; // Sequence numbers remain unique for live observers.
        }
    }
}

} // namespace licode
