// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "claudesession.h"

#include "childprocess.h"
#include "claude/claudeversion.h"

#include <QJsonDocument>
#include <QUuid>

#include <cmath>

namespace licode {

namespace {
constexpr int kStderrTailLines = 20;
const QString kInitId = QStringLiteral("licode-init");
const QString kUserDenyMessage = QStringLiteral("The user denied this action in Licode.");
const QString kUserDenyFeedbackPrefix = QStringLiteral("The user denied this action in Licode and said: ");
const QString kPlanRevisePrefix = QStringLiteral(
    "The user did not approve the plan and wants it revised. Stay in plan mode, update the plan, then present it again. The user said: ");
const QString kStaleDenyMessage = QStringLiteral("Denied by Licode: the turn was interrupted.");

QString str(const QJsonObject &o, const char *key)
{
    return o.value(QLatin1StringView(key)).toString();
}

QString describeSuggestion(const QJsonObject &s)
{
    const QString type = str(s, "type");
    const QString destination = str(s, "destination");
    if (type == QLatin1String("addRules")) {
        QStringList rules;
        for (const QJsonValue &v : s.value(QStringLiteral("rules")).toArray()) {
            const QJsonObject r = v.toObject();
            const QString content = str(r, "ruleContent");
            rules << (content.isEmpty() ? str(r, "toolName") : QStringLiteral("%1(%2)").arg(str(r, "toolName"), content));
        }
        return Redactor::redact(QStringLiteral("%1 rule %2 in Claude's %3")
                                    .arg(str(s, "behavior").isEmpty() ? QStringLiteral("a") : str(s, "behavior"),
                                         rules.join(QStringLiteral(", ")), destination));
    }
    if (type == QLatin1String("setMode"))
        return QStringLiteral("switch to %1 (%2)").arg(str(s, "mode"), destination);
    return Redactor::redact(QStringLiteral("%1 (%2)").arg(type, destination));
}

std::optional<double> parseMoneyAmount(const QJsonValue &v, QString *currencyOut)
{
    if (!v.isObject())
        return std::nullopt;
    const QJsonObject o = v.toObject();
    const QJsonValue minor = o.value(QStringLiteral("amount_minor"));
    if (!minor.isDouble())
        return std::nullopt;
    const int exp = o.value(QStringLiteral("exponent")).toInt(2);
    if (currencyOut && currencyOut->isEmpty()) {
        const QString cur = Redactor::redact(str(o, "currency"));
        if (!cur.isEmpty())
            *currencyOut = cur;
    }
    return minor.toDouble() / std::pow(10.0, exp);
}

ClaudeUsageReport parseUsageReport(const QJsonObject &body)
{
    ClaudeUsageReport report;
    report.subscriptionType = Redactor::redact(str(body, "subscription_type"));
    report.rateLimitsAvailable = body.value(QStringLiteral("rate_limits_available")).toBool();
    for (const char *k : {"rate_limits_error", "rate_limits_unavailable_reason", "error"}) {
        const QString reason = Redactor::redact(str(body, k));
        if (!reason.isEmpty()) {
            report.rateLimitsUnavailableReason = reason;
            break;
        }
    }

    const QJsonObject rl = body.value(QStringLiteral("rate_limits")).toObject();
    if (rl.value(QStringLiteral("limits")).isArray()) {
        for (const QJsonValue &v : rl.value(QStringLiteral("limits")).toArray()) {
            const QJsonObject obj = v.toObject();
            const QJsonValue precise = obj.value(QStringLiteral("percent_precise"));
            const QJsonValue pct = obj.value(QStringLiteral("percent"));
            ClaudeUsageLimit lim;
            if (precise.isDouble()) {
                lim.usedPercent = precise.toDouble();
                lim.hasPrecise = true;
            } else if (pct.isDouble()) {
                lim.usedPercent = pct.toDouble();
            } else {
                continue;
            }
            lim.kind = Redactor::redact(str(obj, "kind"));
            lim.group = Redactor::redact(str(obj, "group"));
            lim.scope = Redactor::redact(str(obj, "scope"));
            lim.severity = Redactor::redact(str(obj, "severity"));
            lim.resetsAt = Redactor::redact(str(obj, "resets_at"));
            lim.isActive = obj.value(QStringLiteral("is_active")).toBool();
            report.limits.append(std::move(lim));
        }
    }

    if (report.limits.isEmpty() && !rl.isEmpty()) {
        struct BucketDef {
            const char *key;
            const char *kind;
            const char *group;
        };
        static constexpr BucketDef kBuckets[] = {
            {"five_hour", "session", "session"},
            {"seven_day", "weekly_all", "weekly"},
            {"seven_day_sonnet", "weekly_sonnet", "weekly"},
            {"seven_day_opus", "weekly_opus", "weekly"},
            {"seven_day_oauth_apps", "weekly_oauth_apps", "weekly"},
            {"seven_day_cowork", "weekly_cowork", "weekly"},
        };
        for (const BucketDef &b : kBuckets) {
            const QJsonValue v = rl.value(QLatin1StringView(b.key));
            if (!v.isObject())
                continue;
            const QJsonObject obj = v.toObject();
            const QJsonValue precise = obj.value(QStringLiteral("utilization_precise"));
            const QJsonValue util = obj.value(QStringLiteral("utilization"));
            ClaudeUsageLimit lim;
            if (precise.isDouble()) {
                lim.usedPercent = precise.toDouble();
                lim.hasPrecise = true;
            } else if (util.isDouble()) {
                lim.usedPercent = util.toDouble();
            } else {
                continue;
            }
            lim.kind = QString::fromLatin1(b.kind);
            lim.group = QString::fromLatin1(b.group);
            lim.resetsAt = Redactor::redact(str(obj, "resets_at"));
            report.limits.append(std::move(lim));
        }
    }

    const QJsonValue spendVal = rl.value(QStringLiteral("spend"));
    const QJsonValue extraVal = rl.value(QStringLiteral("extra_usage"));
    if (spendVal.isObject() || extraVal.isObject()) {
        const QJsonObject spend = spendVal.toObject();
        const QJsonObject extra = extraVal.toObject();
        ClaudeExtraUsage eu;
        eu.enabled = spend.value(QStringLiteral("enabled")).toBool()
            || extra.value(QStringLiteral("is_enabled")).toBool();
        eu.spendLimitReached = extra.value(QStringLiteral("spend_limit_reached")).toBool();
        eu.disabledReason = Redactor::redact(str(spend, "disabled_reason"));
        if (eu.disabledReason.isEmpty())
            eu.disabledReason = Redactor::redact(str(extra, "disabled_reason"));
        eu.usedAmount = parseMoneyAmount(spend.value(QStringLiteral("used")), &eu.currency);
        eu.limitAmount = parseMoneyAmount(spend.value(QStringLiteral("limit")), &eu.currency);
        if (!eu.limitAmount)
            eu.limitAmount = parseMoneyAmount(spend.value(QStringLiteral("cap")), &eu.currency);
        if (eu.currency.isEmpty())
            eu.currency = Redactor::redact(str(extra, "currency"));
        if (spend.value(QStringLiteral("percent")).isDouble() && (eu.enabled || eu.limitAmount))
            eu.usedPercent = spend.value(QStringLiteral("percent")).toDouble();
        else if (extra.value(QStringLiteral("utilization")).isDouble())
            eu.usedPercent = extra.value(QStringLiteral("utilization")).toDouble();
        report.extraUsage = std::move(eu);
    }

    const QJsonObject sess = body.value(QStringLiteral("session")).toObject();
    if (sess.value(QStringLiteral("total_cost_usd")).isDouble()) {
        report.hasSessionCost = true;
        report.sessionCostUsd = sess.value(QStringLiteral("total_cost_usd")).toDouble();
    }
    report.sessionDurationMs = static_cast<qint64>(sess.value(QStringLiteral("total_duration_ms")).toDouble());
    report.sessionApiDurationMs = static_cast<qint64>(sess.value(QStringLiteral("total_api_duration_ms")).toDouble());
    return report;
}
} // namespace

ClaudeSession::ClaudeSession(ClaudeRunOptions options, QObject *parent)
    : AgentSession(parent)
    , m_options(std::move(options))
{
    m_options.includePartialMessages = true;
    if (!m_options.forkSession)
        m_runtimeSessionId = m_options.resumeSessionId;
    m_mode = m_options.mode;
    m_model = m_options.model;
    m_bypassLaunched = m_options.allowBypassPermissions;
    m_requestedModel = m_options.model;
    m_effort = m_options.effort;
    m_handshakeTimer.setSingleShot(true);
    m_interruptTimer.setSingleShot(true);
    m_killTimer.setSingleShot(true);
    connect(&m_handshakeTimer, &QTimer::timeout, this, [this] {
        if (m_state == State::Starting)
            fail(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                 QStringLiteral("Claude Code did not answer the startup handshake in time"));
    });
    connect(&m_interruptTimer, &QTimer::timeout, this, [this] {
        if (m_state == State::Interrupting)
            fail(ExitFailure, QStringLiteral("interrupt_timeout"),
                 QStringLiteral("Claude Code did not end the interrupted turn; Licode stopped it"));
    });
    connect(&m_killTimer, &QTimer::timeout, this, [this] {
        if (m_process.state() != QProcess::NotRunning)
            m_process.kill();
    });
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &ClaudeSession::onStdout);
    connect(&m_process, &QProcess::readyReadStandardError, this, &ClaudeSession::onStderr);
    connect(&m_process, &QProcess::finished, this, &ClaudeSession::onProcessFinished);
    connect(&m_process, &QProcess::errorOccurred, this, &ClaudeSession::onProcessError);
}

ClaudeSession::~ClaudeSession()
{
    if (m_process.state() != QProcess::NotRunning) {
        m_process.disconnect(this);
        m_process.kill();
        m_process.waitForFinished(2000);
    }
}

void ClaudeSession::start()
{
    if (m_state != State::NotStarted)
        return;
    m_state = State::Starting;
    m_process.setProgram(m_options.executable);
    m_process.setArguments(ClaudeHeadlessRun::claudeArguments(m_options));
    m_process.setWorkingDirectory(m_options.workingDirectory);
    m_process.setProcessEnvironment(m_options.environment);
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    stopWithParent(m_process);
    m_process.start(QIODevice::ReadWrite);
    if (m_state == State::Ended)
        return; // failed to start
    sendControl(kInitId, ClaudeHeadlessRun::initializeRequest(m_options));
    m_handshakeTimer.start(m_options.handshakeTimeoutMs);
}

void ClaudeSession::send(const QJsonObject &message)
{
    if (m_inputClosed || m_process.state() == QProcess::NotRunning)
        return;
    m_process.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
}

void ClaudeSession::sendControl(const QString &id, const QJsonObject &request)
{
    send({{QStringLiteral("type"), QStringLiteral("control_request")},
          {QStringLiteral("request_id"), id},
          {QStringLiteral("request"), request}});
}

void ClaudeSession::record(EventType type, QJsonObject data)
{
    appendEvent(type, std::move(data));
}

void ClaudeSession::indexEvent(const Event &event)
{
    if (event.type == EventType::TurnStarted) {
        if (m_turns == 1 || !QUuid(m_assistantUuid).isNull())
            m_rewindPoints.insert(m_turns, m_assistantUuid);
        m_assistantUuid.clear();
    } else if (event.type == EventType::TurnCompleted) {
        m_assistantUuid = str(event.data, "assistant_uuid");
    } else if (event.type == EventType::Compaction) {
        m_assistantUuid.clear();
    }
}

bool ClaudeSession::rewindToTurn(int turn, QString *error)
{
    if (!canRewind() || m_state != State::Idle || !m_rewindPoints.contains(turn)
        || (turn > 1 && m_runtimeSessionId.isEmpty()) || !m_pending.isEmpty()) {
        if (error)
            *error = QStringLiteral("Claude Code cannot resume at that message right now");
        return false;
    }
    m_options.resumeSessionId = turn == 1 ? QString() : m_runtimeSessionId;
    m_options.resumeSessionAt = m_rewindPoints.value(turn).toString();
    m_options.forkSession = false;
    m_options.mode = m_mode;
    m_options.model = m_requestedModel.isEmpty() ? m_model : m_requestedModel;
    m_options.effort = m_effort;
    m_rewindTurn = turn;
    m_restarting = true;
    m_state = State::Starting;
    m_acceptPromptSuggestion = false;
    // Closing stdin lets the runtime finish flushing its transcript.
    m_inputClosed = true;
    m_process.closeWriteChannel();
    m_killTimer.start(2000);
    return true;
}

bool ClaudeSession::sendPrompt(const QString &text, const QList<PromptAttachment> &attachments)
{
    if (m_state != State::Idle || (text.trimmed().isEmpty() && attachments.isEmpty()))
        return false;
    m_state = State::Busy;
    ++m_turns;
    m_acceptPromptSuggestion = false;
    m_turnDenials = 0;
    m_deltaSeen = false;
    m_interruptRequested = false;
    m_compactionRequested = attachments.isEmpty() && text == QLatin1String("/compact");
    m_compactionSeen = false;
    QJsonObject started{{QStringLiteral("turn"), m_turns}, {QStringLiteral("text"), Redactor::redact(text)}};
    if (!attachments.isEmpty())
        started.insert(QStringLiteral("attachments"), attachmentSummaries(attachments));
    record(EventType::TurnStarted, started);
    // Without attachments the content stays a plain string, as before.
    // With them it is a list of content blocks: attachments, then the text.
    QJsonValue content = text;
    if (!attachments.isEmpty()) {
        QJsonArray blocks;
        for (const PromptAttachment &a : attachments) {
            if (a.kind == PromptAttachment::Kind::Image)
                blocks.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                                          {QStringLiteral("source"), QJsonObject{{QStringLiteral("type"), QStringLiteral("base64")},
                                                                                 {QStringLiteral("media_type"), a.mediaType},
                                                                                 {QStringLiteral("data"), a.data}}}});
            else
                blocks.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), attachmentText(a)}});
        }
        if (!text.trimmed().isEmpty())
            blocks.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), text}});
        content = blocks;
    }
    send({{QStringLiteral("type"), QStringLiteral("user")},
          {QStringLiteral("message"), QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                                  {QStringLiteral("content"), content}}}});
    emit turnStarted();
    return true;
}

bool ClaudeSession::requestCompact(QString *error)
{
    if (sendPrompt(QStringLiteral("/compact")))
        return true;
    if (error)
        *error = QStringLiteral("compaction is available between turns");
    return false;
}

QStringList ClaudeSession::allowedReportedModes() const
{
    QStringList out{claudeHeadlessModeSupport(m_mode).reportedMode};
    for (const Pending &p : m_pending) {
        if (p.kind == QLatin1String("mode"))
            out << claudeHeadlessModeSupport(p.mode).reportedMode;
    }
    if (m_planExitTarget) {
        // Approving a plan may make Claude leave Plan mode on its own; only
        // Manual or the mode the person chose are acceptable.
        out << claudeHeadlessModeSupport(PermissionMode::Plan).reportedMode
            << claudeHeadlessModeSupport(PermissionMode::Manual).reportedMode
            << claudeHeadlessModeSupport(*m_planExitTarget).reportedMode;
    }
    return out;
}

void ClaudeSession::onStdout()
{
    const QByteArray chunk = m_process.readAllStandardOutput();
    for (const QByteArray &line : m_lines.push(chunk)) {
        if (m_state == State::Ended)
            return;
        handleLine(line);
    }
}

void ClaudeSession::onStderr()
{
    m_stderrPartial += m_process.readAllStandardError();
    qsizetype nl;
    while ((nl = m_stderrPartial.indexOf('\n')) >= 0) {
        const QString line = Redactor::redact(QString::fromUtf8(m_stderrPartial.left(nl)).trimmed());
        m_stderrPartial.remove(0, nl + 1);
        if (line.isEmpty())
            continue;
        m_stderrTail << line.left(500);
        if (m_stderrTail.size() > kStderrTailLines)
            m_stderrTail.removeFirst();
    }
}

void ClaudeSession::handleLine(const QByteArray &line)
{
    if (m_restarting)
        return;
    const ClaudeTranslation t = ClaudeTranslator::translateLine(line);
    if (isTurnActive() && t.assistantUuid)
        m_assistantUuid = *t.assistantUuid;

    if (t.result) {
        if (m_state == State::Starting) {
            fail(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                 QStringLiteral("Claude Code ended a turn before Licode sent the prompt"));
            return;
        }
        if (!isTurnActive()) {
            // No turn is running: nothing this result could belong to.
            record(EventType::Raw, {{QStringLiteral("runtime"), QStringLiteral("claude")},
                                    {QStringLiteral("runtime_type"), QStringLiteral("result")},
                                    {QStringLiteral("unexpected"), true}});
            return;
        }
        QString problem;
        if (!isValidClaudeResult(*t.result, &problem) && !m_interruptRequested) {
            fail(ExitFailure, QStringLiteral("invalid_result"),
                 QStringLiteral("Claude Code sent a malformed result (%1); Licode stopped it").arg(problem));
            return;
        }
    }

    for (const auto &[type, data] : t.events) {
        switch (type) {
        case EventType::TextDelta: {
            m_deltaSeen = true;
            const QString text = m_deltaRedactor.push(data.value(QStringLiteral("text")).toString());
            if (!text.isEmpty())
                record(type, {{QStringLiteral("text"), text}});
            continue;
        }
        case EventType::Text: {
            // A complete block ends the deltas that streamed it.
            const QString rest = m_deltaRedactor.finish();
            if (!rest.isEmpty())
                record(EventType::TextDelta, {{QStringLiteral("text"), rest}});
            QJsonObject d = data;
            d.insert(QStringLiteral("streamed"), m_deltaSeen);
            m_deltaSeen = false;
            record(type, d);
            continue;
        }
        case EventType::TurnCompleted: {
            const QString rest = m_deltaRedactor.finish();
            if (!rest.isEmpty())
                record(EventType::TextDelta, {{QStringLiteral("text"), rest}});
            QJsonObject completed = data;
            if (canRewind() && !QUuid(m_assistantUuid).isNull())
                completed.insert(QStringLiteral("assistant_uuid"), m_assistantUuid);
            record(type, completed);
            continue;
        }
        case EventType::PromptSuggestion:
            if (m_state != State::Idle || !m_acceptPromptSuggestion)
                continue;
            m_acceptPromptSuggestion = false;
            break;
        case EventType::Compaction:
            if (data.value(QStringLiteral("trigger")).toString() == QLatin1String("manual"))
                m_compactionSeen = true;
            break;
        case EventType::SessionStarted:
            m_model = data.value(QStringLiteral("model")).toString();
            m_runtimeVersion = data.value(QStringLiteral("runtime_version")).toString();
            m_runtimeSessionId = data.value(QStringLiteral("runtime_session_id")).toString();
            break;
        case EventType::ApprovalCancelled: {
            const QString id = data.value(QStringLiteral("request_id")).toString();
            if (!m_open.contains(id))
                continue; // Licode already closed it (interrupt) or never saw it
            m_open.remove(id);
            m_rawInputs.remove(id);
            m_closed.insert(id);
            record(type, {{QStringLiteral("request_id"), id}, {QStringLiteral("cancelled_by"), QStringLiteral("claude")}});
            emit approvalClosed(id, QStringLiteral("cancelled_by_runtime"));
            continue;
        }
        case EventType::ApprovalDenied:
            ++m_turnDenials;
            break;
        default:
            break;
        }
        record(type, data);
    }

    if (t.reportedMode) {
        handleReportedMode(*t.reportedMode);
        if (m_state == State::Ended)
            return;
    }
    if (t.controlResponse)
        handleControlResponse(*t.controlResponse);
    if (t.approvalRequest)
        handleApprovalRequest(*t.approvalRequest);
    if (t.otherControlRequest) {
        send({{QStringLiteral("type"), QStringLiteral("control_response")},
              {QStringLiteral("response"),
               QJsonObject{{QStringLiteral("subtype"), QStringLiteral("error")},
                           {QStringLiteral("request_id"), t.otherControlRequest->value(QStringLiteral("request_id"))},
                           {QStringLiteral("error"), QStringLiteral("Not supported by Licode")}}}});
    }
    if (t.result && isTurnActive())
        finishTurn(*t.result);
}

void ClaudeSession::handleReportedMode(const QString &reported)
{
    if (reported.isEmpty())
        return;
    if (!allowedReportedModes().contains(reported)) {
        fail(ExitModeUnsupported, QStringLiteral("mode_not_preserved"),
             QStringLiteral("Claude Code reported permission mode \"%1\" instead of \"%2\"; Licode stopped it")
                 .arg(reported, claudeHeadlessModeSupport(m_mode).reportedMode));
        return;
    }
    if (m_planExitTarget) {
        const auto mode = permissionModeFromClaude(reported);
        if (mode && *mode != m_mode) {
            m_mode = *mode;
            record(EventType::ModeChanged, {{QStringLiteral("mode"), permissionModeName(m_mode)},
                                            {QStringLiteral("changed_by"), QStringLiteral("claude")}});
            emit modeChanged(m_mode);
        }
    }
}

void ClaudeSession::handleInitialize(const QJsonObject &resp)
{
    if (str(resp, "subtype") != QLatin1String("success")) {
        const QString error = Redactor::redact(str(resp, "error"));
        fail(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
             QStringLiteral("Claude Code rejected the startup handshake: %1")
                 .arg(error.isEmpty() ? QStringLiteral("no reason given") : error.left(300)));
        return;
    }
    m_handshakeTimer.stop();
    // Only the fields Licode uses are read; the response also carries
    // account details, which are never kept.
    const QJsonObject r = resp.value(QStringLiteral("response")).toObject();
    for (const QJsonValue &cap : r.value(QStringLiteral("capabilities")).toArray()) {
        if (cap.toString() == QLatin1String("get_usage_detached_v1"))
            m_usageDetachedSupported = true;
    }
    for (const QJsonValue &value : r.value(QStringLiteral("commands")).toArray()) {
        const QJsonObject command = value.toObject();
        const QString name = str(command, "name");
        if (name.isEmpty())
            continue;
        m_commands.append(QJsonObject{{QStringLiteral("name"), Redactor::redact(name)},
                                      {QStringLiteral("description"), Redactor::redact(str(command, "description"))},
                                      {QStringLiteral("argument_hint"), Redactor::redact(str(command, "argumentHint"))}});
    }
    const QJsonValue models = r.value(QStringLiteral("models"));
    if (models.isArray()) {
        m_modelsReported = true;
        for (const QJsonValue &v : models.toArray()) {
            const QJsonObject m = v.toObject();
            const QString value = str(m, "value");
            if (value.isEmpty())
                continue;
            ClaudeModelInfo info;
            info.value = value;
            info.resolvedModel = str(m, "resolvedModel");
            info.displayName = str(m, "displayName");
            info.description = str(m, "description");
            if (m.contains(QStringLiteral("supportsEffort")) || m.contains(QStringLiteral("supportedEffortLevels"))) {
                m_effortCapabilitiesReported = true;
                info.supportsEffort = m.value(QStringLiteral("supportsEffort")).toBool();
                for (const QJsonValue &lvl : m.value(QStringLiteral("supportedEffortLevels")).toArray()) {
                    if (const auto parsed = parseReasoningEffort(lvl.toString())) {
                        if (!info.supportedEfforts.contains(*parsed))
                            info.supportedEfforts << *parsed;
                    }
                }
            }
            m_models.append(std::move(info));
        }
    }
    const QString current = str(r, "current_permission_mode");
    if (!current.isEmpty() && !allowedReportedModes().contains(current)) {
        fail(ExitModeUnsupported, QStringLiteral("mode_not_preserved"),
             QStringLiteral("Claude Code started in permission mode \"%1\" instead of \"%2\"")
                 .arg(current, claudeHeadlessModeSupport(m_mode).reportedMode));
        return;
    }
    m_state = State::Idle;
    if (m_rewindTurn) {
        m_assistantUuid = m_options.resumeSessionAt;
        completeRewind(std::exchange(m_rewindTurn, 0));
    } else {
        emit ready();
    }
}

void ClaudeSession::handleControlResponse(const QJsonObject &message)
{
    const QJsonObject resp = message.value(QStringLiteral("response")).toObject();
    const QString id = str(resp, "request_id");
    if (id == kInitId) {
        if (m_state == State::Starting)
            handleInitialize(resp);
        return;
    }
    if (!m_pending.contains(id))
        return; // interrupt acknowledgements and the like
    const Pending p = m_pending.take(id);
    if (str(resp, "subtype") != QLatin1String("success")) {
        const QString error = Redactor::redact(str(resp, "error")).left(300);
        if (p.kind == QLatin1String("side")) {
            emit sideQuestionFailed(p.value, error.isEmpty() ? QStringLiteral("Claude Code could not answer the side question") : error);
        } else if (p.kind == QLatin1String("usage")) {
            emit controlFailed(QStringLiteral("Claude Code could not fetch usage: %1")
                                   .arg(error.isEmpty() ? QStringLiteral("no reason given") : error));
        } else {
            emit controlFailed(QStringLiteral("Claude Code refused the %1 change: %2")
                                   .arg(p.kind, error.isEmpty() ? QStringLiteral("no reason given") : error));
        }
        return;
    }
    const QJsonObject body = resp.value(QStringLiteral("response")).toObject();
    if (p.kind == QLatin1String("side")) {
        const QString answer = Redactor::redact(str(body, "response")).trimmed();
        // "synthetic" marks Claude's own placeholder when it had no answer.
        if (answer.isEmpty() || body.value(QStringLiteral("synthetic")).toBool())
            emit sideQuestionFailed(p.value, answer.isEmpty() ? QStringLiteral("Claude Code gave no answer") : answer);
        else
            emit sideQuestionAnswered(p.value, answer);
    } else if (p.kind == QLatin1String("usage")) {
        emit usageReceived(parseUsageReport(body));
    } else if (p.kind == QLatin1String("model")) {
        const QString reported = str(body, "model");
        m_requestedModel = p.value;
        m_model = reported.isEmpty() ? p.value : reported;
        record(EventType::ModelChanged, {{QStringLiteral("model"), m_model}, {QStringLiteral("requested"), p.value}});
        emit modelChanged(m_model);
    } else if (p.kind == QLatin1String("effort")) {
        m_effort = p.effort;
        record(EventType::EffortChanged,
               {{QStringLiteral("effort"), m_effort ? QJsonValue(reasoningEffortName(*m_effort))
                                                    : QJsonValue(QStringLiteral("default"))}});
        emit effortChanged(m_effort);
    } else {
        if (p.mode == PermissionMode::Plan && m_mode != PermissionMode::Plan)
            m_modeBeforePlan = m_mode;
        m_mode = p.mode;
        m_planExitTarget.reset();
        record(EventType::ModeChanged, {{QStringLiteral("mode"), permissionModeName(m_mode)},
                                        {QStringLiteral("changed_by"), QStringLiteral("user")}});
        emit modeChanged(m_mode);
    }
}

void ClaudeSession::handleApprovalRequest(const QJsonObject &message)
{
    const QString id = str(message, "request_id");
    const QJsonObject req = message.value(QStringLiteral("request")).toObject();
    if (m_state != State::Busy) {
        // No turn a person is following (interrupted or not started): deny.
        send({{QStringLiteral("type"), QStringLiteral("control_response")},
              {QStringLiteral("response"),
               QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")},
                           {QStringLiteral("request_id"), id},
                           {QStringLiteral("response"), QJsonObject{{QStringLiteral("behavior"), QStringLiteral("deny")},
                                                                    {QStringLiteral("message"), kStaleDenyMessage}}}}}});
        record(EventType::ApprovalDenied, {{QStringLiteral("tool"), str(req, "tool_name")},
                                           {QStringLiteral("tool_use_id"), str(req, "tool_use_id")},
                                           {QStringLiteral("decided_by"), QStringLiteral("licode")},
                                           {QStringLiteral("reason"), QStringLiteral("no active turn")}});
        return;
    }
    ClaudeApproval a;
    a.runtime = Runtime::Claude;
    a.requestId = id;
    a.toolUseId = str(req, "tool_use_id");
    a.tool = str(req, "tool_name");
    a.description = Redactor::redact(str(req, "description"));
    a.decisionReason = Redactor::redact(str(req, "decision_reason"));
    a.input = Redactor::redact(req.value(QStringLiteral("input"))).toObject();
    a.requiresUserInteraction = req.value(QStringLiteral("requires_user_interaction")).toBool();
    if (a.tool == QLatin1String("ExitPlanMode"))
        a.modeBeforePlan = m_modeBeforePlan;
    for (const QJsonValue &v : req.value(QStringLiteral("permission_suggestions")).toArray()) {
        const QJsonObject s = v.toObject();
        if (str(s, "type") == QLatin1String("setMode") && str(s, "destination") == QLatin1String("session")) {
            const auto mode = permissionModeFromClaude(str(s, "mode"));
            if (mode && *mode != m_mode && claudeInteractiveModeSupport(*mode).supported
                && (*mode != PermissionMode::Bypass || m_options.allowBypassPermissions)) {
                if (!a.modeSuggestions.contains(*mode))
                    a.modeSuggestions << *mode;
                continue;
            }
        }
        a.otherSuggestions << describeSuggestion(s);
    }
    m_open.insert(id, a);
    m_rawInputs.insert(id, req.value(QStringLiteral("input")).toObject());
    emit approvalRequested(a);
}

bool ClaudeSession::answer(const QString &requestId, ApprovalChoice choice, PermissionMode mode, const QJsonArray &answers,
                           const QString &message)
{
    if (!m_open.contains(requestId) || m_state != State::Busy)
        return false; // closed already: a late answer is never sent
    ClaudeApproval raw = m_open.value(requestId);
    raw.input = m_rawInputs.value(requestId);
    if (isQuestionRequest(raw) && choice != ApprovalChoice::Deny) {
        const auto decoded = questionAnswers(raw, answers);
        if (!decoded)
            return false;
        raw.input.insert(QStringLiteral("answers"), *decoded);
    }
    const ClaudeApproval a = m_open.take(requestId);
    m_rawInputs.remove(requestId);
    const QJsonObject rawInput = raw.input;
    m_closed.insert(requestId);

    QJsonObject body;
    if (choice == ApprovalChoice::Deny) {
        const QString feedback = message.trimmed();
        body = {{QStringLiteral("behavior"), QStringLiteral("deny")},
                {QStringLiteral("message"),
                 feedback.isEmpty() ? kUserDenyMessage
                                    : (a.tool == QLatin1String("ExitPlanMode") ? kPlanRevisePrefix : kUserDenyFeedbackPrefix)
                         + feedback}};
        ++m_turnDenials;
        record(EventType::ApprovalDenied, {{QStringLiteral("request_id"), requestId},
                                           {QStringLiteral("tool"), a.tool},
                                           {QStringLiteral("tool_use_id"), a.toolUseId},
                                           {QStringLiteral("input"), a.input},
                                           {QStringLiteral("decided_by"), QStringLiteral("user")}});
    } else {
        body = {{QStringLiteral("behavior"), QStringLiteral("allow")}, {QStringLiteral("updatedInput"), rawInput}};
        QJsonObject d{{QStringLiteral("request_id"), requestId},
                      {QStringLiteral("tool"), a.tool},
                      {QStringLiteral("tool_use_id"), a.toolUseId},
                      {QStringLiteral("decided_by"), QStringLiteral("user")}};
        if (choice == ApprovalChoice::AllowAndSwitchMode) {
            d.insert(QStringLiteral("then_mode"), permissionModeName(mode));
            // The switch is sent when the turn ends (set_permission_mode is
            // verified between turns only). Until then Claude keeps asking.
            if (a.tool == QLatin1String("ExitPlanMode"))
                m_planExitTarget = mode;
            m_modeAfterTurn = mode;
        }
        record(EventType::ApprovalAllowed, d);
    }
    send({{QStringLiteral("type"), QStringLiteral("control_response")},
          {QStringLiteral("response"), QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")},
                                                   {QStringLiteral("request_id"), requestId},
                                                   {QStringLiteral("response"), body}}}});
    emit approvalClosed(requestId, choice == ApprovalChoice::Deny ? QStringLiteral("denied") : QStringLiteral("allowed"));
    return true;
}

void ClaudeSession::setBypassPermissionsAllowed(bool allowed)
{
    // Claude Code takes the opt-in only at launch
    // (--allow-dangerously-skip-permissions): it can be withdrawn here, but
    // granting it needs a new session.
    m_options.allowBypassPermissions = allowed && m_bypassLaunched;
}

void ClaudeSession::closeApprovals(const QString &reason)
{
    const QStringList ids = m_open.keys();
    for (const QString &id : ids) {
        m_open.remove(id);
        m_rawInputs.remove(id);
        m_closed.insert(id);
        record(EventType::ApprovalCancelled, {{QStringLiteral("request_id"), id}, {QStringLiteral("cancelled_by"), reason}});
        emit approvalClosed(id, reason);
    }
}

void ClaudeSession::interrupt()
{
    switch (m_state) {
    case State::Busy:
        m_interruptRequested = true;
        m_state = State::Interrupting;
        // Licode cancels the turn's open requests itself; Claude's
        // control_cancel_request for them is then ignored.
        closeApprovals(QStringLiteral("interrupted"));
        sendControl(QStringLiteral("licode-interrupt-%1").arg(m_nextId++),
                    {{QStringLiteral("subtype"), QStringLiteral("interrupt")}});
        m_interruptTimer.start(m_options.interruptGraceMs);
        break;
    case State::Interrupting:
        fail(ExitFailure, QStringLiteral("interrupted"), QStringLiteral("Licode stopped Claude Code"));
        break;
    case State::Starting:
        fail(ExitInterrupted, QStringLiteral("interrupted"), QStringLiteral("Interrupted during startup"));
        break;
    default:
        break;
    }
}

bool ClaudeSession::requestModel(const QString &value, QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state != State::Idle)
        return refuse(QStringLiteral("the model can change only between turns"));
    if (!m_modelsReported || m_models.isEmpty())
        return refuse(QStringLiteral("Claude Code did not report which models it offers, so Licode cannot change the model"));
    bool known = false;
    for (const ClaudeModelInfo &m : m_models)
        known |= m.value == value;
    if (!known)
        return refuse(QStringLiteral("\"%1\" is not one of the models Claude Code offers").arg(value));
    const QString id = QStringLiteral("licode-model-%1").arg(m_nextId++);
    m_pending.insert(id, {QStringLiteral("model"), value, PermissionMode::Manual, std::nullopt});
    sendControl(id, {{QStringLiteral("subtype"), QStringLiteral("set_model")}, {QStringLiteral("model"), value}});
    return true;
}

std::optional<ClaudeModelInfo> ClaudeSession::activeModelInfo() const
{
    auto findBy = [this](const QString &name) -> std::optional<ClaudeModelInfo> {
        if (name.isEmpty())
            return std::nullopt;
        for (const ClaudeModelInfo &m : m_models) {
            if (m.value == name || (!m.resolvedModel.isEmpty() && m.resolvedModel == name))
                return m;
        }
        return std::nullopt;
    };
    if (const auto info = findBy(m_requestedModel))
        return info;
    if (const auto info = findBy(m_model))
        return info;
    return findBy(QStringLiteral("default"));
}

QList<ReasoningEffort> ClaudeSession::supportedEfforts() const
{
    if (m_effortCapabilitiesReported) {
        if (const auto info = activeModelInfo()) {
            if (!info->supportsEffort)
                return {};
            if (!info->supportedEfforts.isEmpty())
                return info->supportedEfforts;
        }
    }
    return {ReasoningEffort::Low, ReasoningEffort::Medium, ReasoningEffort::High,
            ReasoningEffort::XHigh, ReasoningEffort::Max};
}

bool ClaudeSession::requestEffort(std::optional<ReasoningEffort> effort, QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state != State::Idle)
        return refuse(QStringLiteral("reasoning effort can change only between turns"));
    if (effort) {
        const QList<ReasoningEffort> allowed = supportedEfforts();
        if (allowed.isEmpty())
            return refuse(QStringLiteral("the active model does not support reasoning effort"));
        if (!allowed.contains(*effort)) {
            QStringList names;
            for (ReasoningEffort e : allowed)
                names << reasoningEffortName(e);
            return refuse(QStringLiteral("\"%1\" is not supported by the active model (supported: %2)")
                              .arg(reasoningEffortName(*effort), names.join(QStringLiteral(", "))));
        }
    }
    if (effort == m_effort)
        return refuse(QStringLiteral("reasoning effort is already %1")
                          .arg(m_effort ? reasoningEffortName(*m_effort) : QStringLiteral("default")));
    const QString id = QStringLiteral("licode-effort-%1").arg(m_nextId++);
    m_pending.insert(id, {QStringLiteral("effort"), {}, PermissionMode::Manual, effort});
    const QJsonValue val = effort ? QJsonValue(reasoningEffortName(*effort)) : QJsonValue(QJsonValue::Null);
    sendControl(id, {{QStringLiteral("subtype"), QStringLiteral("apply_flag_settings")},
                     {QStringLiteral("settings"), QJsonObject{{QStringLiteral("effortLevel"), val}}}});
    return true;
}

bool ClaudeSession::requestMode(PermissionMode mode, QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state != State::Idle)
        return refuse(QStringLiteral("the permission mode can change only between turns"));
    if (mode == PermissionMode::Bypass && !m_options.allowBypassPermissions)
        return refuse(m_bypassLaunched ? QStringLiteral("Bypass permissions requires the settings opt-in")
                                       : QStringLiteral("Bypass permissions was not allowed when this session started; start a new session"));
    const ClaudeModeSupport s = claudeInteractiveModeSupport(mode);
    if (!s.supported)
        return refuse(s.reason);
    if (mode == m_mode && !m_planExitTarget)
        return refuse(QStringLiteral("already in %1").arg(permissionModeName(mode)));
    const QString id = QStringLiteral("licode-mode-%1").arg(m_nextId++);
    m_pending.insert(id, {QStringLiteral("mode"), {}, mode, std::nullopt});
    // set_permission_mode takes Claude's own names ("default", not "manual").
    sendControl(id, {{QStringLiteral("subtype"), QStringLiteral("set_permission_mode")},
                     {QStringLiteral("mode"), s.reportedMode}});
    return true;
}

bool ClaudeSession::requestUsage(QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state == State::NotStarted || m_state == State::Starting)
        return refuse(QStringLiteral("Claude Code is still starting"));
    if (m_state == State::Ended)
        return refuse(QStringLiteral("Claude Code is not running"));
    if (m_state == State::Interrupting)
        return refuse(QStringLiteral("a turn is being interrupted"));
    if (m_state == State::Busy && !m_usageDetachedSupported)
        return refuse(QStringLiteral("usage can be checked only between turns"));
    for (const Pending &p : m_pending) {
        if (p.kind == QLatin1String("usage"))
            return refuse(QStringLiteral("a usage request is already in flight"));
    }
    const QString id = QStringLiteral("licode-usage-%1").arg(m_nextId++);
    m_pending.insert(id, {QStringLiteral("usage"), {}, PermissionMode::Manual, std::nullopt});
    sendControl(id, {{QStringLiteral("subtype"), QStringLiteral("get_usage")}});
    return true;
}

bool ClaudeSession::askSideQuestion(const QString &id, const QString &question, const QList<SideExchange> &history,
                                    QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state != State::Idle && m_state != State::Busy)
        return refuse(m_state == State::Ended ? QStringLiteral("Claude Code is not running")
                                              : QStringLiteral("side questions need a running conversation"));
    for (const Pending &p : m_pending) {
        if (p.kind == QLatin1String("side"))
            return refuse(QStringLiteral("a side question is already being answered"));
    }
    QJsonArray past;
    for (const SideExchange &e : history)
        past.append(QJsonObject{{QStringLiteral("question"), e.question}, {QStringLiteral("response"), e.response}});
    const QString controlId = QStringLiteral("licode-side-%1").arg(m_nextId++);
    m_pending.insert(controlId, {QStringLiteral("side"), id, PermissionMode::Manual, std::nullopt});
    // Claude answers from the conversation's context with no tools, during
    // a turn too, and keeps nothing of it (Verified, 2.1.353).
    sendControl(controlId, {{QStringLiteral("subtype"), QStringLiteral("side_question")},
                            {QStringLiteral("question"), question},
                            {QStringLiteral("history"), past}});
    return true;
}

void ClaudeSession::failSideQuestions(const QString &message)
{
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (it->kind == QLatin1String("side")) {
            const QString id = it->value;
            it = m_pending.erase(it);
            emit sideQuestionFailed(id, message);
        } else {
            ++it;
        }
    }
}

void ClaudeSession::finishTurn(const QJsonObject &result)
{
    m_interruptTimer.stop();
    ClaudeOutcomeInput in;
    in.result = result;
    in.interruptRequested = m_interruptRequested;
    const ClaudeOutcome outcome = classifyClaudeOutcome(in);
    ClaudeTurnOutcome o;
    o.status = outcome.status;
    o.errorKind = outcome.errorKind;
    o.errorMessage = outcome.errorMessage;
    if (m_compactionRequested && !m_compactionSeen && o.status == QLatin1String("success")) {
        // Claude can acknowledge an interrupted /compact with a successful
        // result but without a boundary (observed with 2.1.353).
        if (m_interruptRequested) {
            o.status = QStringLiteral("interrupted");
            o.errorKind = QStringLiteral("interrupted");
            o.errorMessage = QStringLiteral("Compaction interrupted");
        } else {
            o.status = QStringLiteral("error");
            o.errorKind = QStringLiteral("compaction_unconfirmed");
            o.errorMessage = QStringLiteral("Claude Code finished without reporting a compaction boundary");
        }
    }
    if (o.status == QLatin1String("error") && o.errorMessage.isEmpty())
        o.errorMessage = QStringLiteral("Claude Code reported an error");
    if (o.status == QLatin1String("error") && isValidClaudeResult(result) && o.errorKind != QLatin1String("compaction_unconfirmed")) {
        // The runtime's own error text, when it gives one.
        const QJsonValue text = result.value(QStringLiteral("result"));
        if (text.isString() && !text.toString().isEmpty())
            o.errorMessage = Redactor::redact(text.toString()).left(500);
    }
    for (auto it = m_record.events().crbegin(); it != m_record.events().crend(); ++it) {
        if (it->type == EventType::Usage) {
            o.usage = it->data;
            break;
        }
    }
    if (const QJsonValue text = result.value(QStringLiteral("result")); text.isString() && o.status != QLatin1String("error"))
        o.resultText = Redactor::redact(text.toString());
    o.denials = qMax<int>(m_turnDenials, result.value(QStringLiteral("permission_denials")).toArray().size());
    closeApprovals(QStringLiteral("turn_ended"));
    m_state = State::Idle;
    m_acceptPromptSuggestion = m_options.includePromptSuggestions && !m_compactionRequested && !m_interruptRequested
        && o.status == QLatin1String("success");
    m_interruptRequested = false;
    emit turnFinished(o);

    if (m_state == State::Idle && m_modeAfterTurn) {
        const PermissionMode target = *m_modeAfterTurn;
        m_modeAfterTurn.reset();
        if (target != m_mode || m_planExitTarget) {
            QString error;
            if (!requestMode(target, &error))
                emit controlFailed(error);
        }
    }
}

void ClaudeSession::stop()
{
    m_rewindTurn = 0;
    m_restarting = false;
    if (m_state == State::Ended || m_state == State::NotStarted) {
        if (m_state == State::NotStarted)
            endSession(0, {});
        return;
    }
    m_endCode = 0;
    m_endMessage.clear();
    closeApprovals(QStringLiteral("runtime_exited"));
    stopProcess();
}

void ClaudeSession::stopProcess()
{
    m_handshakeTimer.stop();
    m_interruptTimer.stop();
    if (m_process.state() == QProcess::NotRunning) {
        endSession(m_endCode, m_endMessage);
        return;
    }
    if (!m_inputClosed) {
        m_inputClosed = true;
        m_process.closeWriteChannel();
    }
    m_process.terminate();
    m_killTimer.start(2000);
}

void ClaudeSession::fail(int exitCode, const QString &kind, const QString &message)
{
    if (m_state == State::Ended)
        return;
    m_endCode = exitCode;
    m_endMessage = Redactor::redact(message);
    record(EventType::Error, {{QStringLiteral("kind"), kind}, {QStringLiteral("message"), m_endMessage}});
    closeApprovals(QStringLiteral("runtime_exited"));
    stopProcess();
}

void ClaudeSession::onProcessError(QProcess::ProcessError error)
{
    if (error != QProcess::FailedToStart)
        return;
    m_endCode = ExitBackendUnavailable;
    m_endMessage = QStringLiteral("Claude Code could not be started: %1").arg(m_process.errorString());
    endSession(m_endCode, m_endMessage);
}

void ClaudeSession::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
    if (std::exchange(m_restarting, false)) {
        m_killTimer.stop();
        m_lines = {};
        m_stderrPartial.clear();
        m_models.clear();
        m_commands = {};
        m_closed.clear();
        m_modelsReported = m_effortCapabilitiesReported = m_usageDetachedSupported = false;
        m_planExitTarget.reset();
        m_inputClosed = false;
        m_runtimeSessionId = m_options.resumeSessionId;
        m_state = State::NotStarted;
        start();
        return;
    }
    onStdout();
    const QByteArray rest = m_lines.takeRemainder();
    if (!rest.isEmpty() && m_state != State::Ended)
        handleLine(rest);
    onStderr();
    record(EventType::RuntimeExited, {{QStringLiteral("exit_code"), exitCode},
                                      {QStringLiteral("crashed"), status == QProcess::CrashExit}});
    if (m_endMessage.isEmpty() && m_endCode != 0) {
        if (m_state == State::Starting) {
            m_endCode = ExitBackendUnavailable;
            m_endMessage = QStringLiteral("Claude Code exited during startup (status %1)").arg(exitCode);
        } else if (isTurnActive()) {
            m_endCode = m_interruptRequested ? ExitInterrupted : ExitFailure;
            m_endMessage = QStringLiteral("Claude Code exited without ending the turn (status %1)").arg(exitCode);
        } else {
            m_endCode = ExitFailure;
            m_endMessage = QStringLiteral("Claude Code exited (status %1)").arg(exitCode);
        }
    }
    endSession(m_endCode, m_endMessage);
}

void ClaudeSession::endSession(int exitCode, const QString &message)
{
    if (m_endedEmitted)
        return;
    m_endedEmitted = true;
    m_handshakeTimer.stop();
    m_interruptTimer.stop();
    m_killTimer.stop();
    closeApprovals(QStringLiteral("runtime_exited"));
    m_state = State::Ended;
    failSideQuestions(QStringLiteral("Claude Code stopped before answering"));
    emit ended(exitCode, message);
}

} // namespace licode
