// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "claudetranslator.h"

#include "redactor.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>

namespace licode {

namespace {

QJsonObject redacted(const QJsonObject &o)
{
    return Redactor::redact(QJsonValue(o)).toObject();
}

QString str(const QJsonObject &o, const char *key)
{
    return o.value(QLatin1StringView(key)).toString();
}

QJsonObject rawEvent(const QString &runtimeType, const QJsonObject &payload)
{
    return {{QStringLiteral("runtime"), QStringLiteral("claude")},
            {QStringLiteral("runtime_type"), runtimeType},
            {QStringLiteral("payload"), redacted(payload)}};
}

QString toolResultText(const QJsonValue &content)
{
    if (content.isString())
        return content.toString();
    QString out;
    for (const QJsonValue &part : content.toArray()) {
        const QJsonObject p = part.toObject();
        if (p.value(QStringLiteral("type")).toString() == QLatin1String("text"))
            out += p.value(QStringLiteral("text")).toString();
        else
            out += QStringLiteral("[%1]").arg(p.value(QStringLiteral("type")).toString());
    }
    return out;
}

void translateAssistant(const QJsonObject &m, ClaudeTranslation &t)
{
    const QJsonObject msg = m.value(QStringLiteral("message")).toObject();
    const QString messageId = str(msg, "id");
    for (const QJsonValue &v : msg.value(QStringLiteral("content")).toArray()) {
        const QJsonObject block = v.toObject();
        const QString type = str(block, "type");
        if (type == QLatin1String("text")) {
            t.events.append({EventType::Text, {{QStringLiteral("text"), Redactor::redact(str(block, "text"))},
                                               {QStringLiteral("message_id"), messageId}}});
        } else if (type == QLatin1String("tool_use") || type == QLatin1String("server_tool_use")) {
            t.events.append({EventType::ToolCall,
                             {{QStringLiteral("tool"), str(block, "name")},
                              {QStringLiteral("tool_use_id"), str(block, "id")},
                              {QStringLiteral("input"), Redactor::redact(block.value(QStringLiteral("input")))}}});
        }
        // thinking and redacted_thinking blocks are private reasoning: dropped.
    }
}

void translateUser(const QJsonObject &m, ClaudeTranslation &t)
{
    const QJsonValue content = m.value(QStringLiteral("message")).toObject().value(QStringLiteral("content"));
    for (const QJsonValue &v : content.toArray()) {
        const QJsonObject block = v.toObject();
        if (str(block, "type") != QLatin1String("tool_result"))
            continue;
        QString text = toolResultText(block.value(QStringLiteral("content")));
        const bool truncated = text.size() > ClaudeTranslator::kMaxToolResultChars;
        if (truncated)
            text.truncate(ClaudeTranslator::kMaxToolResultChars);
        QJsonObject data{{QStringLiteral("tool_use_id"), str(block, "tool_use_id")},
                         {QStringLiteral("is_error"), block.value(QStringLiteral("is_error")).toBool()},
                         {QStringLiteral("content"), Redactor::redact(text)}};
        if (truncated)
            data.insert(QStringLiteral("truncated"), true);
        t.events.append({EventType::ToolResult, data});
    }
}

void translateSystem(const QJsonObject &m, ClaudeTranslation &t)
{
    const QString subtype = str(m, "subtype");
    if (subtype == QLatin1String("init")) {
        t.init = m;
        t.reportedMode = str(m, "permissionMode");
        t.events.append({EventType::SessionStarted,
                         {{QStringLiteral("runtime"), QStringLiteral("claude")},
                          {QStringLiteral("runtime_version"), str(m, "claude_code_version")},
                          {QStringLiteral("runtime_session_id"), str(m, "session_id")},
                          {QStringLiteral("model"), str(m, "model")},
                          {QStringLiteral("runtime_permission_mode"), str(m, "permissionMode")}}});
        return;
    }
    if (m.contains(QStringLiteral("permissionMode")))
        t.reportedMode = str(m, "permissionMode");
    if (subtype == QLatin1String("compact_boundary")) {
        const QJsonObject metadata = m.value(QStringLiteral("compact_metadata")).toObject();
        const QString trigger = str(metadata, "trigger");
        if (trigger == QLatin1String("manual") || trigger == QLatin1String("auto")) {
            QJsonObject data{{QStringLiteral("trigger"), trigger}};
            const QJsonValue before = metadata.value(QStringLiteral("pre_tokens"));
            const QJsonValue after = metadata.value(QStringLiteral("post_tokens"));
            if (before.isDouble())
                data.insert(QStringLiteral("tokens_before"), before);
            if (after.isDouble())
                data.insert(QStringLiteral("tokens_after"), after);
            t.events.append({EventType::Compaction, data});
            return;
        }
    }
    if (subtype == QLatin1String("permission_denied")) {
        t.events.append({EventType::ApprovalDenied,
                         {{QStringLiteral("tool"), str(m, "tool_name")},
                          {QStringLiteral("tool_use_id"), str(m, "tool_use_id")},
                          {QStringLiteral("decided_by"), QStringLiteral("claude")},
                          {QStringLiteral("reason"), Redactor::redact(str(m, "decision_reason"))}}});
        return;
    }
    t.events.append({EventType::Raw, rawEvent(QStringLiteral("system/") + subtype, m)});
}

void translateResult(const QJsonObject &m, ClaudeTranslation &t)
{
    t.result = m;
    QJsonObject completed{{QStringLiteral("subtype"), str(m, "subtype")},
                          {QStringLiteral("is_error"), m.value(QStringLiteral("is_error")).toBool()},
                          {QStringLiteral("terminal_reason"), m.value(QStringLiteral("terminal_reason"))},
                          {QStringLiteral("stop_reason"), m.value(QStringLiteral("stop_reason"))},
                          {QStringLiteral("num_turns"), m.value(QStringLiteral("num_turns"))},
                          {QStringLiteral("duration_ms"), m.value(QStringLiteral("duration_ms"))}};
    if (m.contains(QStringLiteral("api_error")))
        completed.insert(QStringLiteral("api_error"), m.value(QStringLiteral("api_error")));
    t.events.append({EventType::TurnCompleted, completed});

    const QJsonObject u = m.value(QStringLiteral("usage")).toObject();
    QJsonObject usage;
    for (const char *k : {"input_tokens", "output_tokens", "cache_creation_input_tokens", "cache_read_input_tokens"}) {
        if (u.contains(QLatin1StringView(k)))
            usage.insert(QLatin1StringView(k), u.value(QLatin1StringView(k)));
    }
    QJsonObject usageEvent{{QStringLiteral("tokens"), usage}};
    if (m.contains(QStringLiteral("total_cost_usd"))) {
        usageEvent.insert(QStringLiteral("cost_usd"), m.value(QStringLiteral("total_cost_usd")));
        usageEvent.insert(QStringLiteral("cost_source"), QStringLiteral("estimated by Claude Code"));
    }
    t.events.append({EventType::Usage, usageEvent});
}

} // namespace

ClaudeTranslation ClaudeTranslator::translateLine(const QByteArray &line)
{
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        ClaudeTranslation t;
        QString text = QString::fromUtf8(line.left(200));
        t.events.append({EventType::Raw, {{QStringLiteral("runtime"), QStringLiteral("claude")},
                                          {QStringLiteral("malformed"), true},
                                          {QStringLiteral("text"), Redactor::redact(text)}}});
        return t;
    }
    return translate(doc.object());
}

ClaudeTranslation ClaudeTranslator::translate(const QJsonObject &m)
{
    ClaudeTranslation t;
    const QString type = str(m, "type");
    if (type == QLatin1String("system")) {
        translateSystem(m, t);
    } else if (type == QLatin1String("assistant")) {
        if (m.value(QStringLiteral("parent_tool_use_id")).toString().isEmpty())
            t.assistantUuid = str(m, "uuid");
        translateAssistant(m, t);
    } else if (type == QLatin1String("user")) {
        translateUser(m, t);
    } else if (type == QLatin1String("stream_event")) {
        const QJsonObject ev = m.value(QStringLiteral("event")).toObject();
        const QJsonObject delta = ev.value(QStringLiteral("delta")).toObject();
        if (str(ev, "type") == QLatin1String("content_block_delta") && str(delta, "type") == QLatin1String("text_delta"))
            t.events.append({EventType::TextDelta, {{QStringLiteral("text"), str(delta, "text")}}});
        // Other stream events (message_start, thinking deltas, ...) carry nothing Licode shows.
    } else if (type == QLatin1String("control_request")) {
        const QJsonObject req = m.value(QStringLiteral("request")).toObject();
        if (str(req, "subtype") == QLatin1String("can_use_tool")) {
            t.approvalRequest = m;
            t.events.append({EventType::ApprovalRequested,
                             {{QStringLiteral("request_id"), str(m, "request_id")},
                              {QStringLiteral("tool"), str(req, "tool_name")},
                              {QStringLiteral("tool_use_id"), str(req, "tool_use_id")},
                              {QStringLiteral("input"), Redactor::redact(req.value(QStringLiteral("input")))}}});
        } else {
            t.otherControlRequest = m;
            t.events.append({EventType::Raw, rawEvent(QStringLiteral("control_request/") + str(req, "subtype"), m)});
        }
    } else if (type == QLatin1String("control_cancel_request")) {
        t.events.append({EventType::ApprovalCancelled, {{QStringLiteral("request_id"), str(m, "request_id")}}});
    } else if (type == QLatin1String("control_response")) {
        t.controlResponse = m;
    } else if (type == QLatin1String("result")) {
        translateResult(m, t);
    } else if (type == QLatin1String("prompt_suggestion")) {
        const QString suggestion = Redactor::redact(str(m, "suggestion")).simplified();
        if (!suggestion.isEmpty())
            t.events.append({EventType::PromptSuggestion, {{QStringLiteral("text"), suggestion}}});
    } else {
        t.events.append({EventType::Raw, rawEvent(type.isEmpty() ? QStringLiteral("unknown") : type, m)});
    }
    return t;
}

QList<QByteArray> LineSplitter::push(const QByteArray &chunk)
{
    m_buffer += chunk;
    QList<QByteArray> lines;
    qsizetype start = 0;
    while (true) {
        const qsizetype nl = m_buffer.indexOf('\n', start);
        if (nl < 0)
            break;
        QByteArray line = m_buffer.mid(start, nl - start);
        if (line.endsWith('\r'))
            line.chop(1);
        if (!line.trimmed().isEmpty())
            lines.append(line);
        start = nl + 1;
    }
    m_buffer.remove(0, start);
    return lines;
}

QByteArray LineSplitter::takeRemainder()
{
    QByteArray rest = m_buffer.trimmed();
    m_buffer.clear();
    return rest;
}

} // namespace licode
