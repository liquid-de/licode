// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "events.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <optional>
#include <utility>

namespace licode {

// What one line of `claude --output-format stream-json` means to Licode.
// Message shapes come from the recorded fixtures in protocol/claude/2.1.346.
// Every event payload is redacted here, before it enters the session record.
struct ClaudeTranslation {
    QList<std::pair<EventType, QJsonObject>> events;

    std::optional<QString> assistantUuid;
    std::optional<QJsonObject> init;            // system/init, raw
    std::optional<QString> reportedMode;        // permission mode from init or a status message
    std::optional<QJsonObject> approvalRequest; // control_request can_use_tool, raw
    std::optional<QJsonObject> otherControlRequest; // any other control_request, raw
    std::optional<QJsonObject> controlResponse; // control_response, raw
    std::optional<QJsonObject> result;          // result, raw
};

class ClaudeTranslator
{
public:
    // Largest tool result text kept per event.
    static constexpr qsizetype kMaxToolResultChars = 64 * 1024;

    // One stdout line. Lines that are not a JSON object become a Raw event.
    static ClaudeTranslation translateLine(const QByteArray &line);
    static ClaudeTranslation translate(const QJsonObject &message);
};

// Splits a byte stream into lines; holds a partial last line until it ends.
class LineSplitter
{
public:
    QList<QByteArray> push(const QByteArray &chunk);
    QByteArray takeRemainder();

private:
    QByteArray m_buffer;
};

} // namespace licode
