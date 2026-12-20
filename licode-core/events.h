// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

namespace licode {

// Version of the event and result schema written by `--output-format
// stream-json` and `json`. Bump on any incompatible change.
inline constexpr int kEventSchemaVersion = 1;

enum class EventType {
    SessionStarted,    // runtime reported its session: model, mode, runtime session id
    TurnStarted,       // Licode sent a user message (interactive sessions)
    Text,              // a complete assistant text block
    Image,             // an assistant image stored separately from the transcript
    TextDelta,         // a partial text chunk (partial messages only)
    PromptSuggestion,  // a proposed next user prompt
    ToolCall,          // the model asked to run a tool
    ToolResult,        // the tool's result came back
    ApprovalRequested, // the runtime asked the host to approve a tool call
    ApprovalAllowed,   // the user allowed a tool call (interactive sessions)
    ApprovalDenied,    // a tool call was denied (by Licode headless, the user or the runtime)
    ApprovalCancelled, // the runtime withdrew a pending request
    Compaction,        // completed context boundary, manual or automatic
    Usage,             // token and cost figures
    ModeChanged,       // the runtime confirmed a permission-mode change (interactive sessions)
    ModelChanged,      // the runtime confirmed a model change (interactive sessions)
    EffortChanged,     // the runtime confirmed a reasoning-effort change (interactive sessions)
    Error,             // an error reported by the runtime or the adapter
    TurnCompleted,     // the runtime's terminal message for the turn
    RuntimeExited,     // the runtime process ended
    Raw,               // an unknown runtime message (Developer mode only, never in output)
};

QString eventTypeName(EventType type);

struct Event {
    EventType type = EventType::Raw;
    qint64 seq = 0;
    QJsonObject data;

    // {"schema":1,"seq":N,"type":"tool_call",...data}
    QJsonObject toJson() const;
};

// The in-memory record of one session. Licode 0.1 never writes it to disk.
class SessionRecord
{
public:
    // Assigns the next sequence number and stores the event.
    const Event &append(EventType type, QJsonObject data);
    const QList<Event> &events() const { return m_events; }
    void truncateFromTurn(int turn);
    void clear() { m_events.clear(); }

private:
    QList<Event> m_events;
    qint64 m_nextSeq = 1;
};

} // namespace licode
