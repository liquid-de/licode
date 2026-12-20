// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "agentsession.h"
#include "redactor.h"

namespace licode {

void AgentSession::restoreHistory(const QJsonArray &events, int turns)
{
    for (const auto &v : events) {
        QJsonObject data = v.toObject();
        const QString name = data.take(QStringLiteral("type")).toString();
        data.remove(QStringLiteral("schema"));
        data.remove(QStringLiteral("seq"));
        for (int i = 0; i < int(EventType::Raw); ++i) {
            const auto type = EventType(i);
            if (eventTypeName(type) != name)
                continue;
            if (type == EventType::TurnStarted)
                m_turns = data.value(QStringLiteral("turn")).toInt();
            if (type == EventType::Compaction)
                m_rewindPoints.clear();
            indexEvent(m_record.append(type, data));
            break;
        }
    }
    m_turns = turns;
}

void AgentSession::appendEvent(EventType type, QJsonObject data)
{
    const Event &event = m_record.append(type, std::move(data));
    if (type == EventType::Compaction)
        m_rewindPoints.clear();
    indexEvent(event);
    emit eventRecorded(event);
}

void AgentSession::completeRewind(int turn)
{
    m_record.truncateFromTurn(turn);
    m_turns = turn - 1;
    m_rewindPoints.erase(m_rewindPoints.lowerBound(turn), m_rewindPoints.end());
    emit rewindFinished({});
}

bool isQuestionRequest(const Approval &a)
{
    return a.tool == QLatin1String("AskUserQuestion") || a.tool == QLatin1String("request_user_input");
}

static QString questionKey(const Approval &a, const QJsonObject &q)
{
    return q.value(a.runtime == Runtime::Claude ? QStringLiteral("question") : QStringLiteral("id")).toString();
}

bool questionsAnswerable(const Approval &a)
{
    if (!isQuestionRequest(a))
        return false;
    const QJsonValue list = a.input.value(QStringLiteral("questions"));
    if (!list.isArray() || list.toArray().isEmpty())
        return false;
    QStringList keys;
    for (const QJsonValue &v : list.toArray()) {
        if (!v.isObject())
            return false;
        const QJsonObject q = v.toObject();
        const QString key = questionKey(a, q);
        if (key.isEmpty() || keys.contains(key))
            return false;
        keys << key;
        const QJsonValue options = q.value(QStringLiteral("options"));
        if (!options.isUndefined() && !options.isNull() && !options.isArray())
            return false;
        for (const QJsonValue &o : options.toArray()) {
            if (!o.isObject() || !o.toObject().value(QStringLiteral("label")).isString())
                return false;
        }
        if (options.toArray().isEmpty() && !questionAllowsCustomText(q))
            return false;
    }
    return true;
}

bool questionAllowsCustomText(const QJsonObject &q)
{
    const QJsonValue other = q.value(QStringLiteral("isOther"));
    return !(other.isBool() && !other.toBool() && !q.value(QStringLiteral("options")).toArray().isEmpty());
}

std::optional<QJsonObject> questionAnswers(const Approval &a, const QJsonArray &answers)
{
    const QJsonArray questions = a.input.value(QStringLiteral("questions")).toArray();
    if (!questionsAnswerable(a) || answers.size() != questions.size())
        return std::nullopt;
    QJsonObject result;
    for (qsizetype i = 0; i < questions.size(); ++i) {
        const QJsonObject q = questions.at(i).toObject();
        const QJsonArray options = q.value(QStringLiteral("options")).toArray();
        const QJsonArray selected = answers.at(i).toArray();
        if (selected.isEmpty() || (!q.value(QStringLiteral("multiSelect")).toBool() && selected.size() != 1))
            return std::nullopt;
        QStringList values;
        for (const QJsonValue &v : selected) {
            QString value;
            if (v.isString()) {
                if (!questionAllowsCustomText(q))
                    return std::nullopt;
                value = v.toString();
                if (value.trimmed().isEmpty() || value.size() > 32768)
                    return std::nullopt;
            } else {
                const int index = v.toInt(-1);
                if (index < 0 || index >= options.size())
                    return std::nullopt;
                value = options.at(index).toObject().value(QStringLiteral("label")).toString();
            }
            if (values.contains(value))
                return std::nullopt;
            values << value;
        }
        const QString key = questionKey(a, q);
        if (a.runtime == Runtime::Claude)
            result.insert(key, values.join(QStringLiteral(", ")));
        else
            result.insert(key, QJsonObject{{QStringLiteral("answers"), QJsonArray::fromStringList(values)}});
    }
    return result;
}

QString runtimeName(Runtime runtime)
{
    switch (runtime) {
    case Runtime::Claude:
        return QStringLiteral("claude");
    case Runtime::Codex:
        return QStringLiteral("codex");
    case Runtime::Gemini:
        return QStringLiteral("gemini");
    case Runtime::Local:
        return QStringLiteral("local");
    }
    return QStringLiteral("claude");
}

QString runtimeTitle(Runtime runtime)
{
    switch (runtime) {
    case Runtime::Claude:
        return QStringLiteral("Claude Code");
    case Runtime::Codex:
        return QStringLiteral("Codex");
    case Runtime::Gemini:
        return QStringLiteral("Gemini");
    case Runtime::Local:
        return QStringLiteral("Local Models");
    }
    return QStringLiteral("Claude Code");
}

std::optional<Runtime> parseRuntime(const QString &name)
{
    if (name == QLatin1String("claude"))
        return Runtime::Claude;
    if (name == QLatin1String("codex"))
        return Runtime::Codex;
    if (name == QLatin1String("gemini"))
        return Runtime::Gemini;
    if (name == QLatin1String("local") || name == QLatin1String("ollama") || name == QLatin1String("open-webui"))
        return Runtime::Local;
    return std::nullopt;
}

QList<Runtime> allRuntimes()
{
    return {Runtime::Claude, Runtime::Codex, Runtime::Gemini, Runtime::Local};
}

QualifiedModel splitQualifiedModel(const QString &value)
{
    const qsizetype colon = value.indexOf(QLatin1Char(':'));
    if (colon > 0) {
        if (const auto r = parseRuntime(value.left(colon)))
            return {r, value.mid(colon + 1)};
    }
    return {std::nullopt, value};
}

QJsonObject attachmentSummary(const PromptAttachment &attachment)
{
    QJsonObject o{{QStringLiteral("type"), attachment.kind == PromptAttachment::Kind::Image ? QStringLiteral("image") : QStringLiteral("text")},
                  {QStringLiteral("name"), Redactor::redact(attachment.name)},
                  {QStringLiteral("bytes"), attachment.bytes}};
    if (!attachment.mediaType.isEmpty())
        o.insert(QStringLiteral("media_type"), attachment.mediaType);
    return o;
}

QJsonArray attachmentSummaries(const QList<PromptAttachment> &attachments)
{
    QJsonArray out;
    for (const PromptAttachment &a : attachments)
        out.append(attachmentSummary(a));
    return out;
}

QString attachmentText(const PromptAttachment &attachment)
{
    return QStringLiteral("<attached_file name=\"%1\">\n%2\n</attached_file>").arg(attachment.name, attachment.data);
}

} // namespace licode
