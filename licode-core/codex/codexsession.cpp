// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "codex/codexsession.h"

#include "childprocess.h"
#include "codex/codexprobe.h"
#include "codex/codexprotocol.h"
#include "codex/codexversion.h"
#include "exitcode.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTimeZone>

namespace licode {

namespace {
constexpr int kStderrTailLines = 20;
constexpr qsizetype kMaxToolOutputChars = 64 * 1024;

QString str(const QJsonObject &o, const char *key)
{
    return o.value(QLatin1StringView(key)).toString();
}

QString method(const char *name)
{
    return QString::fromLatin1(name);
}

UsageReport parseRateLimits(const QJsonObject &result)
{
    UsageReport report;
    const QJsonObject primary = result.value(QStringLiteral("rateLimits")).toObject();
    report.subscriptionType = Redactor::redact(str(primary, "planType"));
    const QJsonObject credits = primary.value(QStringLiteral("credits")).toObject();
    if (!credits.isEmpty()) {
        report.credits = UsageCredits{Redactor::redact(str(credits, "balance")),
                                      credits.value(QStringLiteral("unlimited")).toBool(),
                                      credits.value(QStringLiteral("hasCredits")).toBool()};
    }
    QJsonObject buckets = result.value(QStringLiteral("rateLimitsByLimitId")).toObject();
    const QString primaryId = str(primary, "limitId").isEmpty() ? QStringLiteral("codex") : str(primary, "limitId");
    if (!primary.isEmpty() && !buckets.contains(primaryId))
        buckets.insert(primaryId, primary);
    for (auto it = buckets.constBegin(); it != buckets.constEnd(); ++it) {
        const QJsonObject bucket = it.value().toObject();
        for (const char *key : {"primary", "secondary"}) {
            const QJsonObject window = bucket.value(QLatin1StringView(key)).toObject();
            if (!window.value(QStringLiteral("usedPercent")).isDouble())
                continue;
            UsageLimit limit;
            limit.bucketId = Redactor::redact(it.key());
            limit.bucketName = Redactor::redact(str(bucket, "limitName"));
            limit.model = Redactor::redact(str(bucket, "normalModelSlug"));
            limit.windowMinutes = window.value(QStringLiteral("windowDurationMins")).toInt();
            limit.kind = limit.windowMinutes == 300 ? QStringLiteral("session")
                : limit.windowMinutes == 10080 ? QStringLiteral("weekly_all") : QString::fromLatin1(key);
            limit.group = limit.windowMinutes == 10080 ? QStringLiteral("weekly") : QStringLiteral("session");
            limit.usedPercent = window.value(QStringLiteral("usedPercent")).toDouble();
            limit.severity = limit.usedPercent >= 90 ? QStringLiteral("critical")
                : limit.usedPercent >= 75 ? QStringLiteral("warning") : QStringLiteral("normal");
            const QJsonValue reset = window.value(QStringLiteral("resetsAt"));
            if (reset.isDouble())
                limit.resetsAt = QDateTime::fromSecsSinceEpoch(reset.toInteger(), QTimeZone::UTC).toString(Qt::ISODate);
            report.limits.append(limit);
        }
    }
    report.rateLimitsAvailable = !report.limits.isEmpty();
    if (!report.rateLimitsAvailable)
        report.rateLimitsUnavailableReason = QStringLiteral("Codex did not report rate-limit windows.");
    return report;
}

// What a tool item is, for the event log and approval cards.
QString toolName(const QString &itemType)
{
    if (itemType == QLatin1String("commandExecution"))
        return QStringLiteral("command");
    if (itemType == QLatin1String("fileChange"))
        return QStringLiteral("file_change");
    if (itemType == QLatin1String("mcpToolCall"))
        return QStringLiteral("mcp_tool");
    if (itemType == QLatin1String("dynamicToolCall"))
        return QStringLiteral("dynamic_tool");
    if (itemType == QLatin1String("webSearch"))
        return QStringLiteral("web_search");
    if (itemType == QLatin1String("imageView"))
        return QStringLiteral("image_view");
    return {};
}

QJsonArray changedPaths(const QJsonObject &item)
{
    QJsonArray out;
    for (const QJsonValue &c : item.value(QStringLiteral("changes")).toArray()) {
        const QString path = c.toObject().value(QStringLiteral("path")).toString();
        if (!path.isEmpty())
            out.append(Redactor::redact(path));
    }
    return out;
}

QJsonObject toolInput(const QJsonObject &item)
{
    const QString type = str(item, "type");
    if (type == QLatin1String("commandExecution"))
        return {{QStringLiteral("command"), Redactor::redact(str(item, "command"))},
                {QStringLiteral("cwd"), str(item, "cwd")}};
    if (type == QLatin1String("fileChange"))
        return {{QStringLiteral("paths"), changedPaths(item)}};
    if (type == QLatin1String("mcpToolCall"))
        return {{QStringLiteral("server"), str(item, "server")},
                {QStringLiteral("tool"), str(item, "tool")},
                {QStringLiteral("arguments"), Redactor::redact(item.value(QStringLiteral("arguments")))}};
    if (type == QLatin1String("webSearch")) {
        QJsonObject input = item.value(QStringLiteral("action")).toObject();
        const QString query = str(item, "query");
        if (str(input, "query").isEmpty() && !query.isEmpty())
            input.insert(QStringLiteral("query"), query);
        return Redactor::redact(input).toObject();
    }
    return {};
}

std::optional<ReasoningEffort> effortFromCodex(const QJsonValue &v)
{
    return v.isString() ? parseReasoningEffort(v.toString()) : std::nullopt;
}

// Error kinds from Codex's codexErrorInfo, never from its message text,
// which is generic even for an HTTP 500 (workflow provider-error).
QString errorKind(const QJsonObject &turnError)
{
    const QJsonValue info = turnError.value(QStringLiteral("codexErrorInfo"));
    QString name = info.isString() ? info.toString() : info.toObject().keys().value(0);
    if (name == QLatin1String("unauthorized"))
        return QStringLiteral("auth_failed");
    if (name.isEmpty())
        return QStringLiteral("runtime_error");
    static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9_]{1,64}$"));
    return safe.match(name).hasMatch() ? QStringLiteral("codex_") + name : QStringLiteral("runtime_error");
}

} // namespace

QJsonObject codexInitializeRequest(int id)
{
    return {{QStringLiteral("id"), id},
            {QStringLiteral("method"), method(codex::kInitialize)},
            {QStringLiteral("params"), QJsonObject{{QStringLiteral("capabilities"), QJsonObject{{QStringLiteral("experimentalApi"), true}}},
                                                    {QStringLiteral("clientInfo"),
                                                    QJsonObject{{QStringLiteral("name"), QStringLiteral("licode")},
                                                                {QStringLiteral("title"), QStringLiteral("Licode")},
                                                                {QStringLiteral("version"),
                                                                 QStringLiteral(LICODE_VERSION)}}}}}};
}

QJsonObject codexThreadConfig(const QStringList &untrustedRoots)
{
    QJsonObject projects;
    for (const QString &root : untrustedRoots) {
        if (!root.isEmpty())
            projects.insert(root, QJsonObject{{QStringLiteral("trust_level"), QStringLiteral("untrusted")}});
    }
    QJsonObject config{
        {QStringLiteral("shell_environment_policy"),
         QJsonObject{{QStringLiteral("exclude"), QJsonArray{QStringLiteral("ACCESS_TOKEN")}}}},
        {QStringLiteral("project_doc_max_bytes"), 0},
    };
    if (!projects.isEmpty())
        config.insert(QStringLiteral("projects"), projects);
    return config;
}

QJsonObject codexThreadParams(const CodexRunOptions &o)
{
    const CodexModeSupport support = codexModeSupport(o.mode, !o.headless);
    QJsonObject config = codexThreadConfig(o.untrustedRoots);
    if (!o.headless)
        config.insert(QStringLiteral("features"), QJsonObject{{QStringLiteral("default_mode_request_user_input"), true}});
    QJsonObject p{{QStringLiteral("cwd"), o.workingDirectory},
                  {QStringLiteral("approvalPolicy"), support.approvalPolicy},
                  {QStringLiteral("approvalsReviewer"), QStringLiteral("user")},
                  // Never "workspace-write" here: E04, it persists folder trust.
                  {QStringLiteral("sandbox"), QStringLiteral("read-only")},
                  {QStringLiteral("config"), config}};
    // thread/resume has no "ephemeral": the resumed thread keeps its own.
    if (o.resumeThreadId.isEmpty())
        p.insert(QStringLiteral("ephemeral"), !o.persistThread);
    if (!o.model.isEmpty())
        p.insert(QStringLiteral("model"), o.model);
    if (!o.systemPrompt.isEmpty())
        p.insert(QStringLiteral("developerInstructions"), o.systemPrompt);
    if (!o.resumeThreadId.isEmpty()) {
        p.insert(QStringLiteral("threadId"), o.resumeThreadId);
        p.insert(QStringLiteral("excludeTurns"), true);
    } else if (!o.forkThreadId.isEmpty()) {
        p.insert(QStringLiteral("threadId"), o.forkThreadId);
        // Codex requires excludeTurns for an ephemeral fork of a paginated
        // thread; the transcript comes from Licode's importer instead.
        p.insert(QStringLiteral("excludeTurns"), true);
    }
    return p;
}

ExitCode codexTurnExitCode(const TurnOutcome &o)
{
    if (o.status == QLatin1String("success"))
        return ExitSuccess;
    if (o.status == QLatin1String("interrupted"))
        return ExitInterrupted;
    if (o.errorKind == QLatin1String("auth_failed"))
        return ExitAuthFailed;
    static const QStringList provider{
        QStringLiteral("codex_contextWindowExceeded"), QStringLiteral("codex_sessionBudgetExceeded"),
        QStringLiteral("codex_usageLimitExceeded"), QStringLiteral("codex_apiKeySpendLimitExceeded"),
        QStringLiteral("codex_projectSpendLimitExceeded"), QStringLiteral("codex_organizationSpendLimitExceeded"),
        QStringLiteral("codex_gatewaySpendLimitExceeded"), QStringLiteral("codex_rateLimitExceeded"),
        QStringLiteral("codex_flexUnavailable"), QStringLiteral("codex_serverOverloaded"),
        QStringLiteral("codex_modelNotFound"), QStringLiteral("codex_policyCapacityUnavailable"),
        QStringLiteral("codex_internalServerError"), QStringLiteral("codex_badRequest"),
        QStringLiteral("codex_httpConnectionFailed"), QStringLiteral("codex_responseStreamConnectionFailed"),
        QStringLiteral("codex_responseStreamDisconnected"), QStringLiteral("codex_responseTooManyFailedAttempts")};
    return provider.contains(o.errorKind) ? ExitProviderError : ExitFailure;
}

CodexSession::CodexSession(CodexRunOptions options, QObject *parent)
    : AgentSession(parent)
    , m_options(std::move(options))
{
    m_model = m_options.model;
    m_effort = m_options.effort;
    m_effortChanged = m_effort.has_value();
    m_handshakeTimer.setSingleShot(true);
    m_interruptTimer.setSingleShot(true);
    m_killTimer.setSingleShot(true);
    connect(&m_handshakeTimer, &QTimer::timeout, this, [this] {
        if (m_state == State::Starting)
            fail(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                 QStringLiteral("Codex did not finish starting the thread in time"));
    });
    connect(&m_interruptTimer, &QTimer::timeout, this, [this] {
        if (m_state == State::Interrupting)
            fail(ExitFailure, QStringLiteral("interrupt_timeout"),
                 QStringLiteral("Codex did not end the interrupted turn; Licode stopped it"));
    });
    connect(&m_killTimer, &QTimer::timeout, this, [this] {
        if (m_process.state() != QProcess::NotRunning)
            m_process.kill();
    });
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &CodexSession::onStdout);
    connect(&m_process, &QProcess::readyReadStandardError, this, &CodexSession::onStderr);
    connect(&m_process, &QProcess::finished, this, &CodexSession::onProcessFinished);
    connect(&m_process, &QProcess::errorOccurred, this, &CodexSession::onProcessError);
}

CodexSession::~CodexSession()
{
    if (m_process.state() != QProcess::NotRunning) {
        m_process.disconnect(this);
        m_process.kill();
        m_process.waitForFinished(2000);
    }
}

void CodexSession::start()
{
    if (m_state != State::NotStarted)
        return;
    m_state = State::Starting;
    if (m_options.mode == PermissionMode::Bypass && !m_options.allowBypassPermissions) {
        endSession(ExitPermissionFailure, QStringLiteral("Bypass permissions requires the settings opt-in"));
        return;
    }
    const CodexModeSupport support = codexModeSupport(m_options.mode, !m_options.headless);
    if (!support.supported) {
        m_endCode = ExitModeUnsupported;
        endSession(ExitModeUnsupported, support.reason);
        return;
    }
    m_process.setProgram(m_options.executable);
    QStringList args{QStringLiteral("app-server")};
    if (m_options.imageWorker)
        args << QStringLiteral("--disable") << QStringLiteral("shell_tool")
             << QStringLiteral("--disable") << QStringLiteral("apps")
             << QStringLiteral("-c") << QStringLiteral("mcp_servers={}");
    m_process.setArguments(args);
    m_process.setWorkingDirectory(m_options.workingDirectory);
    m_process.setProcessEnvironment(m_options.environment);
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    stopWithParent(m_process);
    m_process.start(QIODevice::ReadWrite);
    if (m_state == State::Ended)
        return;
    const int id = m_nextId++;
    m_pendingRequests.insert(id, QStringLiteral("initialize"));
    send(codexInitializeRequest(id));
    m_handshakeTimer.start(m_options.handshakeTimeoutMs);
}

void CodexSession::send(const QJsonObject &message)
{
    if (m_inputClosed || m_process.state() == QProcess::NotRunning)
        return;
    QJsonObject m = message;
    m.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    m_process.write(QJsonDocument(m).toJson(QJsonDocument::Compact) + '\n');
}

void CodexSession::sendRequest(const QString &name, const QJsonObject &params, const QString &purpose)
{
    const int id = m_nextId++;
    m_pendingRequests.insert(id, purpose);
    send({{QStringLiteral("id"), id}, {QStringLiteral("method"), name}, {QStringLiteral("params"), params}});
}

void CodexSession::reply(const QJsonValue &id, const QJsonObject &result)
{
    send({{QStringLiteral("id"), id}, {QStringLiteral("result"), result}});
}

void CodexSession::replyError(const QJsonValue &id, int code, const QString &message)
{
    send({{QStringLiteral("id"), id},
          {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}}}});
}

void CodexSession::record(EventType type, QJsonObject data)
{
    appendEvent(type, std::move(data));
}

void CodexSession::onStdout()
{
    const QByteArray chunk = m_process.readAllStandardOutput();
    for (const QByteArray &line : m_lines.push(chunk)) {
        if (m_state == State::Ended)
            return;
        handleLine(line);
    }
}

void CodexSession::onStderr()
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

void CodexSession::handleLine(const QByteArray &line)
{
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        record(EventType::Raw, {{QStringLiteral("runtime"), QStringLiteral("codex")},
                                {QStringLiteral("runtime_type"), QStringLiteral("unparsed")},
                                {QStringLiteral("payload"), Redactor::redact(QString::fromUtf8(line.left(2000)))}});
        return;
    }
    const QJsonObject m = doc.object();
    const bool hasId = m.contains(QStringLiteral("id"));
    const bool hasMethod = m.value(QStringLiteral("method")).isString();
    if (hasId && hasMethod)
        handleServerRequest(m);
    else if (hasId)
        handleResponse(m);
    else if (hasMethod)
        handleNotification(str(m, "method"), m.value(QStringLiteral("params")).toObject());
}

void CodexSession::startThread()
{
    const QString name = !m_options.resumeThreadId.isEmpty() ? method(codex::kThreadResume)
        : m_options.forkThreadId.isEmpty()                    ? method(codex::kThreadStart)
                                                              : method(codex::kThreadFork);
    sendRequest(name, codexThreadParams(m_options), QStringLiteral("thread"));
}

void CodexSession::handleResponse(const QJsonObject &message)
{
    const int id = message.value(QStringLiteral("id")).toInt(-1);
    if (!m_pendingRequests.contains(id))
        return;
    const QString purpose = m_pendingRequests.take(id);
    const bool isError = message.contains(QStringLiteral("error"));
    const QString errorText = Redactor::redact(message.value(QStringLiteral("error")).toObject()
                                                   .value(QStringLiteral("message")).toString()).left(300);
    const QJsonObject result = message.value(QStringLiteral("result")).toObject();

    if (purpose == QLatin1String("revert")) {
        m_handshakeTimer.stop();
        const int turn = std::exchange(m_rewindTurn, 0);
        m_state = State::Idle;
        if (isError || str(result.value(QStringLiteral("thread")).toObject(), "id") != m_threadId)
            emit rewindFinished(errorText.isEmpty() ? QStringLiteral("Codex did not confirm the rewind") : errorText);
        else
            completeRewind(turn);
        return;
    }
    if (purpose == QLatin1String("initialize")) {
        if (isError) {
            fail(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                 QStringLiteral("Codex rejected initialize: %1").arg(errorText));
            return;
        }
        // userAgent: "licode/0.178.0 (…)"; only the version is kept.
        static const QRegularExpression ver(QStringLiteral("^[^/\\s]+/(\\d+\\.\\d+\\.\\d+)"));
        m_runtimeVersion = ver.match(str(result, "userAgent")).captured(1);
        send({{QStringLiteral("method"), method(codex::kInitialized)}});
        sendRequest(method(codex::kModelList), {}, QStringLiteral("models"));
        return;
    }
    if (purpose == QLatin1String("models")) {
        if (!isError && result.value(QStringLiteral("data")).isArray()) {
            m_models.append(parseCodexModelList(result));
            const QString cursor = str(result, "nextCursor");
            // A repeated cursor, or more pages than any real list needs, is
            // a broken list: the models stay unreported.
            constexpr qsizetype kMaxModelPages = 32;
            const bool broken = !cursor.isEmpty()
                && (m_modelCursors.contains(cursor) || m_modelCursors.size() + 1 >= kMaxModelPages);
            if (!cursor.isEmpty() && !broken) {
                m_modelCursors.insert(cursor);
                sendRequest(method(codex::kModelList), {{QStringLiteral("cursor"), cursor}}, QStringLiteral("models"));
                return;
            }
            if (broken)
                m_models.clear();
            else
                m_modelsReported = true;
        } else {
            m_models.clear();
        }
        if (m_state == State::Starting) {
            if (m_options.usageOnly) {
                m_handshakeTimer.stop();
                m_state = State::Idle;
                emit ready();
                return;
            }
            if (m_options.requireListedModel && !m_model.isEmpty()) {
                bool offered = false;
                for (const ModelInfo &model : m_models)
                    offered |= model.value == m_model;
                if (!offered) {
                    const QString reason = m_modelsReported
                        ? QStringLiteral("\"%1\" is not one of the models Codex offers").arg(Redactor::redact(m_model))
                        : QStringLiteral("Codex did not report which models it offers");
                    fail(ExitBackendUnavailable, QStringLiteral("model_unavailable"),
                         reason + QStringLiteral(". Run the Licode session models action or omit model to use the default."));
                    return;
                }
            }
            if (!m_options.extraSkillRoots.isEmpty())
                sendRequest(method(codex::kSkillsExtraRootsSet),
                            {{QStringLiteral("extraRoots"), QJsonArray::fromStringList(m_options.extraSkillRoots)}},
                            QStringLiteral("skills"));
            else
                startThread();
        }
        return;
    }
    if (purpose == QLatin1String("skills")) {
        if (isError)
            record(EventType::Error, {{QStringLiteral("kind"), QStringLiteral("skills_unavailable")},
                                      {QStringLiteral("message"),
                                       QStringLiteral("Codex did not accept the user skill folders: %1").arg(errorText)}});
        startThread();
        return;
    }
    if (purpose == QLatin1String("thread")) {
        if (isError) {
            fail(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                 QStringLiteral("Codex could not start the thread: %1").arg(errorText));
            return;
        }
        m_handshakeTimer.stop();
        const QJsonObject thread = result.value(QStringLiteral("thread")).toObject();
        m_threadId = str(thread, "id");
        // A thread that is not ephemeral would leave a session file behind,
        // which only a saved session wants.
        if (!m_options.persistThread && !thread.value(QStringLiteral("ephemeral")).toBool()) {
            fail(ExitBackendUnavailable, QStringLiteral("not_ephemeral"),
                 QStringLiteral("Codex started a thread that is saved to disk; Licode stopped it"));
            return;
        }
        // The effective sandbox must be read-only (E04).
        const QJsonValue sandbox = result.value(QStringLiteral("sandbox"));
        const QString sandboxType = sandbox.isObject() ? str(sandbox.toObject(), "type") : sandbox.toString();
        if (!sandboxType.isEmpty() && sandboxType != QLatin1String("readOnly")) {
            fail(ExitModeUnsupported, QStringLiteral("mode_not_preserved"),
                 QStringLiteral("Codex started with sandbox \"%1\" instead of read-only; Licode stopped it").arg(sandboxType));
            return;
        }
        if (m_model.isEmpty())
            m_model = str(result, "model");
        if (!m_effortChanged)
            m_effort = effortFromCodex(result.value(QStringLiteral("reasoningEffort")));
        record(EventType::SessionStarted, {{QStringLiteral("runtime"), QStringLiteral("codex")},
                                           {QStringLiteral("runtime_version"), m_runtimeVersion},
                                           {QStringLiteral("runtime_session_id"), m_threadId},
                                           {QStringLiteral("model"), m_model},
                                           {QStringLiteral("forked_from"), m_options.forkThreadId},
                                           {QStringLiteral("runtime_permission_mode"),
                                            str(result, "approvalPolicy")}});
        m_state = State::Idle;
        emit ready();
        return;
    }
    if (purpose == QLatin1String("usage")) {
        if (isError) {
            emit controlFailed(QStringLiteral("Codex could not fetch usage: %1").arg(errorText));
        } else {
            emit usageReceived(parseRateLimits(result));
        }
        return;
    }
    if (purpose == QLatin1String("compact")) {
        if (isError && isTurnActive() && m_compactionRequested) {
            finishTurn({{QStringLiteral("status"), m_interruptRequested ? QStringLiteral("interrupted") : QStringLiteral("failed")},
                        {QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), errorText}}}});
        }
        // The empty response acknowledges the request; only turn/completed ends it.
        return;
    }
    if (purpose == QLatin1String("turn")) {
        if (isError) {
            TurnOutcome o;
            o.status = QStringLiteral("error");
            o.errorKind = QStringLiteral("turn_rejected");
            o.errorMessage = QStringLiteral("Codex refused the turn: %1").arg(errorText);
            record(EventType::Error, {{QStringLiteral("kind"), o.errorKind}, {QStringLiteral("message"), o.errorMessage}});
            m_state = State::Idle;
            emit turnFinished(o);
            return;
        }
        m_planModeActive = m_options.mode == PermissionMode::Plan;
        const QString turnId = str(result.value(QStringLiteral("turn")).toObject(), "id");
        if (m_turnId.isEmpty())
            m_turnId = turnId;
        if (m_interruptPending)
            sendInterrupt();
        return;
    }
}

void CodexSession::handleNotification(const QString &name, const QJsonObject &params)
{
    if (!m_threadId.isEmpty() && params.contains(QStringLiteral("threadId")) && str(params, "threadId") != m_threadId)
        return; // another thread's traffic (none expected)

    if (name == QLatin1String(codex::kTurnStarted)) {
        if (!isTurnActive())
            return;
        if (m_turnId.isEmpty())
            m_turnId = str(params.value(QStringLiteral("turn")).toObject(), "id");
        if (m_interruptPending)
            sendInterrupt();
        return;
    }
    if (name == QLatin1String(codex::kAgentMessageDelta)) {
        if (!isTurnActive())
            return;
        const QString item = str(params, "itemId");
        if (!m_deltaItem.isEmpty() && item != m_deltaItem)
            flushDeltas();
        m_deltaItem = item;
        m_deltaSeen = true;
        const QString text = m_deltaRedactor.push(str(params, "delta"));
        if (!text.isEmpty())
            record(EventType::TextDelta, {{QStringLiteral("text"), text}});
        return;
    }
    if (name == QLatin1String(codex::kItemStarted) || name == QLatin1String(codex::kItemCompleted)) {
        handleItem(name == QLatin1String(codex::kItemCompleted), params.value(QStringLiteral("item")).toObject());
        return;
    }
    if (name == QLatin1String(codex::kTokenUsageUpdated)) {
        const QJsonObject usage = params.value(QStringLiteral("tokenUsage")).toObject();
        auto tokens = [](const QJsonObject &t) {
            return QJsonObject{{QStringLiteral("input_tokens"), t.value(QStringLiteral("inputTokens"))},
                               {QStringLiteral("cached_input_tokens"), t.value(QStringLiteral("cachedInputTokens"))},
                               {QStringLiteral("output_tokens"), t.value(QStringLiteral("outputTokens"))},
                               {QStringLiteral("reasoning_output_tokens"), t.value(QStringLiteral("reasoningOutputTokens"))},
                               {QStringLiteral("total_tokens"), t.value(QStringLiteral("totalTokens"))}};
        };
        m_lastUsage = {{QStringLiteral("tokens"), tokens(usage.value(QStringLiteral("last")).toObject())},
                       {QStringLiteral("thread_tokens"), tokens(usage.value(QStringLiteral("total")).toObject())},
                       {QStringLiteral("cost_usd"), QJsonValue::Null},
                       {QStringLiteral("cost_source"), QStringLiteral("not reported by Codex")}};
        return; // recorded once, at the end of the turn
    }
    if (name == QLatin1String(codex::kError)) {
        m_lastError = params.value(QStringLiteral("error")).toObject();
        record(EventType::Error, {{QStringLiteral("kind"), errorKind(m_lastError)},
                                  {QStringLiteral("message"), Redactor::redact(str(m_lastError, "message")).left(500)},
                                  {QStringLiteral("will_retry"), params.value(QStringLiteral("willRetry")).toBool()}});
        return;
    }
    if (name == QLatin1String(codex::kServerRequestResolved)) {
        // Confirms an answer Licode sent. A request still open here was
        // resolved by Codex itself: close the card.
        const QJsonValue rid = params.value(QStringLiteral("requestId"));
        for (auto it = m_open.begin(); it != m_open.end(); ++it) {
            if (it->rpcId == rid) {
                const QString id = it.key();
                m_open.erase(it);
                record(EventType::ApprovalCancelled, {{QStringLiteral("request_id"), id},
                                                      {QStringLiteral("cancelled_by"), QStringLiteral("codex")}});
                emit approvalClosed(id, QStringLiteral("cancelled_by_runtime"));
                break;
            }
        }
        return;
    }
    if (name == QLatin1String(codex::kTurnCompleted)) {
        const QJsonObject turn = params.value(QStringLiteral("turn")).toObject();
        if (isTurnActive() && !m_turnId.isEmpty() && str(turn, "id") == m_turnId)
            finishTurn(turn);
        return;
    }
    // Everything else (warnings, rate limits, status changes, reasoning
    // deltas, ...) is Developer-mode only. Reasoning text never enters it.
    if (name.startsWith(QLatin1String("item/reasoning/")))
        return;
    record(EventType::Raw, {{QStringLiteral("runtime"), QStringLiteral("codex")},
                            {QStringLiteral("runtime_type"), name},
                            {QStringLiteral("payload"), Redactor::redact(QJsonValue(params))}});
}

void CodexSession::flushDeltas()
{
    const QString rest = m_deltaRedactor.finish();
    if (!rest.isEmpty())
        record(EventType::TextDelta, {{QStringLiteral("text"), rest}});
    m_deltaItem.clear();
}

void CodexSession::handleItem(bool completed, const QJsonObject &item)
{
    const QString type = str(item, "type");
    const QString id = str(item, "id");
    if (type == QLatin1String("imageGeneration")) {
        if (completed && m_state == State::Busy)
            emit imageGenerated(item);
        return;
    }
    if (type == QLatin1String("contextCompaction")) {
        if (completed && isTurnActive()) {
            m_compactionSeen = true;
            record(EventType::Compaction, {{QStringLiteral("trigger"), m_compactionRequested
                ? QStringLiteral("manual") : QStringLiteral("auto")}});
        }
        return;
    }
    if (type == QLatin1String("agentMessage") || type == QLatin1String("plan")) {
        if (!completed)
            return;
        flushDeltas();
        const QString text = Redactor::redact(str(item, "text"));
        if (type == QLatin1String("plan"))
            m_lastPlan = text;
        else
            m_lastAgentText = text;
        record(EventType::Text, {{QStringLiteral("text"), text},
                                 {QStringLiteral("message_id"), id},
                                 {QStringLiteral("streamed"), m_deltaSeen}});
        m_deltaSeen = false;
        return;
    }
    if (type == QLatin1String("reasoning") || type == QLatin1String("userMessage"))
        return; // private reasoning is dropped; the prompt is already recorded
    const QString tool = toolName(type);
    if (tool.isEmpty()) {
        record(EventType::Raw, {{QStringLiteral("runtime"), QStringLiteral("codex")},
                                {QStringLiteral("runtime_type"), QString(QStringLiteral("item/") + type)},
                                {QStringLiteral("payload"), Redactor::redact(QJsonValue(item))}});
        return;
    }
    if (!completed) {
        m_items.insert(id, item);
        record(EventType::ToolCall, {{QStringLiteral("tool"), tool},
                                     {QStringLiteral("tool_use_id"), id},
                                     {QStringLiteral("input"), toolInput(item)}});
        return;
    }
    const QJsonObject started = m_items.take(id);
    const bool webSearch = type == QLatin1String("webSearch");
    // WebSearchThreadItem has no status; item/completed is its completion signal.
    const QString status = webSearch ? QStringLiteral("completed") : str(item, "status");
    QString output = str(item, "aggregatedOutput");
    if (type == QLatin1String("mcpToolCall") && item.value(QStringLiteral("result")).isObject())
        output = QString::fromUtf8(QJsonDocument(item.value(QStringLiteral("result")).toObject()).toJson(QJsonDocument::Compact));
    if (webSearch) {
        const QJsonValue results = item.value(QStringLiteral("results"));
        if (results.isArray())
            output = QString::fromUtf8(QJsonDocument(Redactor::redact(results).toArray()).toJson()).trimmed();
        else
            output = QStringLiteral("No result details reported by Codex.");
    }
    const bool truncated = output.size() > kMaxToolOutputChars;
    if (truncated)
        output.truncate(kMaxToolOutputChars);
    QJsonObject data{{QStringLiteral("tool_use_id"), id},
                     {QStringLiteral("tool"), tool},
                     {QStringLiteral("status"), status},
                     {QStringLiteral("is_error"), status != QLatin1String("completed")},
                     {QStringLiteral("content"), Redactor::redact(output)}};
    if (item.value(QStringLiteral("exitCode")).isDouble())
        data.insert(QStringLiteral("exit_code"), item.value(QStringLiteral("exitCode")));
    if (type == QLatin1String("fileChange"))
        data.insert(QStringLiteral("paths"), changedPaths(item));
    if (webSearch) {
        const QJsonObject input = toolInput(item);
        if (!input.isEmpty() && input != toolInput(started))
            data.insert(QStringLiteral("input"), input);
    }
    if (truncated)
        data.insert(QStringLiteral("truncated"), true);
    if (status == QLatin1String("declined"))
        ++m_turnDenials;
    record(EventType::ToolResult, data);
}

void CodexSession::handleServerRequest(const QJsonObject &message)
{
    const QJsonValue rpcId = message.value(QStringLiteral("id"));
    const QString name = str(message, "method");
    const QJsonObject params = message.value(QStringLiteral("params")).toObject();

    Approval a;
    a.runtime = Runtime::Codex;
    a.toolUseId = str(params, "itemId");
    if (name == QLatin1String(codex::kCommandApproval)) {
        a.tool = QStringLiteral("command");
        a.description = Redactor::redact(str(params, "command"));
        a.decisionReason = Redactor::redact(str(params, "reason"));
        a.input = {{QStringLiteral("command"), a.description}, {QStringLiteral("cwd"), str(params, "cwd")}};
        if (params.value(QStringLiteral("proposedExecpolicyAmendment")).isArray())
            a.otherSuggestions << QStringLiteral("a rule in Codex's exec policy allowing this command from now on");
    } else if (name == QLatin1String(codex::kFileChangeApproval)) {
        a.tool = QStringLiteral("file_change");
        const QJsonArray paths = changedPaths(m_items.value(a.toolUseId));
        QStringList names;
        for (const QJsonValue &p : paths)
            names << p.toString();
        a.description = names.isEmpty() ? QStringLiteral("change files") : names.join(QStringLiteral(", "));
        a.decisionReason = Redactor::redact(str(params, "reason"));
        a.input = {{QStringLiteral("paths"), paths}};
        if (!str(params, "grantRoot").isEmpty())
            a.otherSuggestions << QStringLiteral("write access under %1 for the rest of the session")
                                      .arg(Redactor::redact(str(params, "grantRoot")));
    } else if (name == QLatin1String("item/tool/requestUserInput")) {
        a.tool = QStringLiteral("request_user_input");
        a.requiresUserInteraction = true;
        a.input = Redactor::redact(QJsonObject{{QStringLiteral("questions"), params.value(QStringLiteral("questions"))}}).toObject();
    } else if (name == QLatin1String(codex::kMcpElicitation)
               && params.value(QStringLiteral("_meta")).toObject().value(QStringLiteral("codex_approval_kind")).toString()
                   == QLatin1String("mcp_tool_call")) {
        a.tool = QStringLiteral("mcp_tool");
        a.description = Redactor::redact(str(params, "message")).left(500);
        a.input = Redactor::redact(params.value(QStringLiteral("_meta"))).toObject();
    } else {
        // Anything else Licode does not answer for the person: permission
        // grants, dynamic tools, token refresh,
        // attestation, legacy approvals.
        record(EventType::Raw, {{QStringLiteral("runtime"), QStringLiteral("codex")},
                                {QStringLiteral("runtime_type"), QString(QStringLiteral("request/") + name)},
                                {QStringLiteral("refused"), true}});
        if (name == QLatin1String(codex::kMcpElicitation))
            reply(rpcId, {{QStringLiteral("action"), QStringLiteral("decline")}});
        else
            replyError(rpcId, -32601, QStringLiteral("Not supported by Licode"));
        return;
    }

    auto declineNow = [&](const QString &reason, const QString &decidedBy) {
        if (isQuestionRequest(a))
            reply(rpcId, {{QStringLiteral("answers"), QJsonObject{}}});
        else if (a.tool == QLatin1String("mcp_tool"))
            reply(rpcId, {{QStringLiteral("action"), QStringLiteral("decline")}});
        else
            reply(rpcId, {{QStringLiteral("decision"), QStringLiteral("decline")}});
        ++m_turnDenials;
        record(EventType::ApprovalDenied, {{QStringLiteral("tool"), a.tool},
                                           {QStringLiteral("tool_use_id"), a.toolUseId},
                                           {QStringLiteral("input"), a.input},
                                           {QStringLiteral("decided_by"), decidedBy},
                                           {QStringLiteral("reason"), reason}});
    };
    if (m_state != State::Busy || (!m_turnId.isEmpty() && str(params, "turnId") != m_turnId)) {
        declineNow(QStringLiteral("no active turn"), QStringLiteral("licode"));
        return;
    }
    if (m_options.mode == PermissionMode::Plan && !isQuestionRequest(a)) {
        declineNow(QStringLiteral("Plan mode does not permit escalation"), QStringLiteral("licode"));
        return;
    }
    if (m_options.headless) {
        declineNow(QStringLiteral("headless runs cannot ask for approval"), QStringLiteral("licode"));
        return;
    }
    a.requestId = QStringLiteral("codex-%1").arg(m_nextApproval++);
    m_open.insert(a.requestId, OpenRequest{rpcId, name, str(params, "turnId"), a, params});
    record(EventType::ApprovalRequested, {{QStringLiteral("request_id"), a.requestId},
                                          {QStringLiteral("tool"), a.tool},
                                          {QStringLiteral("tool_use_id"), a.toolUseId},
                                          {QStringLiteral("input"), a.input},
                                          {QStringLiteral("reason"), a.decisionReason}});
    emit approvalRequested(a);
}

QList<Approval> CodexSession::openApprovals() const
{
    QList<Approval> out;
    for (const OpenRequest &r : m_open)
        out << r.approval;
    return out;
}

bool CodexSession::answer(const QString &requestId, ApprovalChoice choice, PermissionMode mode, const QJsonArray &answers,
                          const QString &message)
{
    if (m_open.contains(requestId) && m_open.value(requestId).method == QLatin1String("plan"))
        return answerPlanReview(requestId, choice, mode, message);
    if (!m_open.contains(requestId) || m_state != State::Busy)
        return false; // closed already: a late answer is never sent
    const OpenRequest r = m_open.value(requestId);
    const bool allow = choice != ApprovalChoice::Deny;
    if (isQuestionRequest(r.approval)) {
        Approval raw = r.approval;
        raw.input = r.rawInput;
        const auto decoded = questionAnswers(raw, answers);
        if (allow && !decoded)
            return false;
        reply(r.rpcId, {{QStringLiteral("answers"), allow ? *decoded : QJsonObject{}}});
    } else if (r.approval.tool == QLatin1String("mcp_tool"))
        reply(r.rpcId, {{QStringLiteral("action"), allow ? QStringLiteral("accept") : QStringLiteral("decline")}});
    else
        reply(r.rpcId, {{QStringLiteral("decision"), allow ? QStringLiteral("accept") : QStringLiteral("decline")}});
    m_open.remove(requestId);
    QJsonObject d{{QStringLiteral("request_id"), requestId},
                  {QStringLiteral("tool"), r.approval.tool},
                  {QStringLiteral("tool_use_id"), r.approval.toolUseId},
                  {QStringLiteral("decided_by"), QStringLiteral("user")}};
    if (allow) {
        record(EventType::ApprovalAllowed, d);
    } else {
        ++m_turnDenials;
        d.insert(QStringLiteral("input"), r.approval.input);
        record(EventType::ApprovalDenied, d);
    }
    emit approvalClosed(requestId, allow ? QStringLiteral("allowed") : QStringLiteral("denied"));
    return true;
}

void CodexSession::requestPlanReview()
{
    Approval a;
    a.runtime = Runtime::Codex;
    a.requestId = QStringLiteral("codex-plan-%1").arg(m_nextApproval++);
    a.tool = QStringLiteral("ExitPlanMode");
    a.description = QStringLiteral("Codex proposed a plan");
    a.input = {{QStringLiteral("plan"), m_lastPlan}};
    a.requiresUserInteraction = true;
    a.modeBeforePlan = m_modeBeforePlan;
    m_open.insert(a.requestId, OpenRequest{QJsonValue(), QStringLiteral("plan"), QString(), a, a.input});
    record(EventType::ApprovalRequested, {{QStringLiteral("request_id"), a.requestId},
                                          {QStringLiteral("tool"), a.tool},
                                          {QStringLiteral("input"), a.input}});
    emit approvalRequested(a);
}

bool CodexSession::answerPlanReview(const QString &requestId, ApprovalChoice choice, PermissionMode mode,
                                    const QString &message)
{
    if (m_state != State::Idle || m_options.mode != PermissionMode::Plan)
        return false;
    if (choice == ApprovalChoice::AllowAndSwitchMode) {
        if (mode == PermissionMode::Plan || !codexModeSupport(mode, true).supported
            || (mode == PermissionMode::Bypass && !m_options.allowBypassPermissions))
            return false;
    } else if (choice != ApprovalChoice::Deny) {
        return false;
    }
    const OpenRequest r = m_open.take(requestId);
    const bool allow = choice != ApprovalChoice::Deny;
    QJsonObject d{{QStringLiteral("request_id"), requestId},
                  {QStringLiteral("tool"), r.approval.tool},
                  {QStringLiteral("decided_by"), QStringLiteral("user")}};
    if (choice == ApprovalChoice::AllowAndSwitchMode)
        d.insert(QStringLiteral("then_mode"), permissionModeName(mode));
    record(allow ? EventType::ApprovalAllowed : EventType::ApprovalDenied, d);
    emit approvalClosed(requestId, allow ? QStringLiteral("allowed") : QStringLiteral("denied"));
    // Like Codex's own "Implement this plan?": leave Plan mode, then ask
    // for the implementation. Feedback goes back as the next Plan turn.
    if (allow) {
        QString why;
        if (choice == ApprovalChoice::AllowAndSwitchMode && mode != m_options.mode && !requestMode(mode, &why)) {
            emit controlFailed(why);
            return true;
        }
        sendPrompt(QStringLiteral("Implement the plan."));
    } else if (const QString feedback = message.trimmed(); !feedback.isEmpty()) {
        sendPrompt(feedback);
    }
    return true;
}

void CodexSession::setBypassPermissionsAllowed(bool allowed)
{
    // The sandbox is chosen per turn, so the opt-in applies from the next one.
    m_options.allowBypassPermissions = allowed;
}

void CodexSession::closeApprovals(const QString &reason)
{
    const QStringList ids = m_open.keys();
    for (const QString &id : ids) {
        m_open.remove(id);
        record(EventType::ApprovalCancelled, {{QStringLiteral("request_id"), id}, {QStringLiteral("cancelled_by"), reason}});
        emit approvalClosed(id, reason);
    }
}

void CodexSession::indexEvent(const Event &event)
{
    if (event.type == EventType::TurnStarted)
        m_indexTurn = true;
    else if (event.type == EventType::Compaction)
        m_indexTurn = false;
    else if (event.type == EventType::TurnCompleted && m_indexTurn) {
        const QString id = str(event.data, "turn_id");
        if (!id.isEmpty())
            m_rewindPoints.insert(m_turns, id);
        m_indexTurn = false;
    }
}

bool CodexSession::rewindToTurn(int turn, QString *error)
{
    if (!canRewind() || m_state != State::Idle || !m_rewindPoints.contains(turn)) {
        if (error)
            *error = QStringLiteral("Codex cannot revert that turn");
        return false;
    }
    m_state = State::Starting;
    m_rewindTurn = turn;
    m_handshakeTimer.start(m_options.handshakeTimeoutMs);
    sendRequest(method(codex::kThreadRevert),
                {{QStringLiteral("threadId"), m_threadId}, {QStringLiteral("beforeTurnId"), m_rewindPoints.value(turn)}},
                QStringLiteral("revert"));
    return true;
}

void CodexSession::beginTurn(const QString &text, bool compact, const QList<PromptAttachment> &attachments)
{
    // A new prompt supersedes an unanswered plan review.
    closeApprovals(QStringLiteral("turn_ended"));
    m_compactionRequested = compact;
    m_compactionSeen = false;
    m_state = State::Busy;
    ++m_turns;
    m_turnDenials = 0;
    m_turnId.clear();
    m_lastAgentText.clear();
    m_lastPlan.clear();
    m_lastUsage = {};
    m_lastError = {};
    m_deltaSeen = false;
    m_interruptRequested = false;
    m_interruptPending = false;
    QJsonObject started{{QStringLiteral("turn"), m_turns}, {QStringLiteral("text"), Redactor::redact(text)}};
    if (!attachments.isEmpty())
        started.insert(QStringLiteral("attachments"), attachmentSummaries(attachments));
    record(EventType::TurnStarted, started);
}

bool CodexSession::sendPrompt(const QString &text, const QList<PromptAttachment> &attachments)
{
    if (m_state != State::Idle || m_options.usageOnly || (text.trimmed().isEmpty() && attachments.isEmpty()))
        return false;
    beginTurn(text, false, attachments);
    const CodexModeSupport support = codexModeSupport(m_options.mode, !m_options.headless);
    // Attachments first, then the text. Pictures go as data URLs (UserInput "image").
    QJsonArray input;
    for (const PromptAttachment &a : attachments) {
        if (a.kind == PromptAttachment::Kind::Image)
            input.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                                     {QStringLiteral("url"), QStringLiteral("data:%1;base64,%2").arg(a.mediaType, a.data)}});
        else
            input.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), attachmentText(a)}});
    }
    if (!text.trimmed().isEmpty() || attachments.isEmpty())
        input.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), text}});
    QJsonObject params{{QStringLiteral("threadId"), m_threadId},
                       {QStringLiteral("input"), input},
                       // Granted per turn, never at thread start (E04).
                       {QStringLiteral("approvalPolicy"), support.approvalPolicy},
                       {QStringLiteral("approvalsReviewer"), m_options.mode == PermissionMode::Auto
                            ? QStringLiteral("auto_review") : QStringLiteral("user")},
                       {QStringLiteral("sandboxPolicy"), QJsonObject{{QStringLiteral("type"), support.sandbox}}}};
    if (m_options.mode == PermissionMode::Plan || m_planModeActive) {
        const bool plan = m_options.mode == PermissionMode::Plan;
        QJsonObject settings{{QStringLiteral("model"), m_model},
                             {QStringLiteral("reasoning_effort"), m_effort ? QJsonValue(reasoningEffortName(*m_effort)) : QJsonValue::Null},
                             {QStringLiteral("developer_instructions"), QJsonValue::Null}};
        params.insert(QStringLiteral("collaborationMode"), QJsonObject{{QStringLiteral("mode"), plan ? QStringLiteral("plan") : QStringLiteral("default")},
                                                                       {QStringLiteral("settings"), settings}});
        if (plan)
            m_planModeActive = true;
    }
    if (!m_turnModel.isEmpty())
        params.insert(QStringLiteral("model"), m_turnModel);
    if (m_effortChanged && m_effort)
        params.insert(QStringLiteral("effort"), reasoningEffortName(*m_effort));
    sendRequest(method(codex::kTurnStart), params, QStringLiteral("turn"));
    emit turnStarted();
    return true;
}

bool CodexSession::requestCompact(QString *error)
{
    if (m_state != State::Idle || m_options.usageOnly) {
        if (error)
            *error = QStringLiteral("compaction is available between turns");
        return false;
    }
    beginTurn(QStringLiteral("/compact"), true);
    sendRequest(method(codex::kThreadCompactStart), {{QStringLiteral("threadId"), m_threadId}}, QStringLiteral("compact"));
    emit turnStarted();
    return true;
}

void CodexSession::finishTurn(const QJsonObject &turn)
{
    m_interruptTimer.stop();
    flushDeltas();
    const QString status = str(turn, "status");
    TurnOutcome o;
    o.usage = m_lastUsage;
    o.resultText = m_lastPlan.isEmpty() ? m_lastAgentText : m_lastPlan;
    o.planDelivered = !m_lastPlan.isEmpty();
    QJsonObject completed{{QStringLiteral("status"), status}, {QStringLiteral("turn_id"), str(turn, "id")}};
    if (status == QLatin1String("completed")) {
        o.status = QStringLiteral("success");
        if (m_compactionRequested && !m_compactionSeen) {
            o.status = QStringLiteral("error");
            o.errorKind = QStringLiteral("compaction_unconfirmed");
            o.errorMessage = QStringLiteral("Codex finished without reporting a compaction boundary");
            completed.insert(QStringLiteral("error_kind"), o.errorKind);
        }
    } else if (status == QLatin1String("interrupted")) {
        o.status = QStringLiteral("interrupted");
        o.errorKind = QStringLiteral("interrupted");
        o.errorMessage = QStringLiteral("The turn was interrupted");
    } else {
        QJsonObject error = turn.value(QStringLiteral("error")).toObject();
        if (error.isEmpty())
            error = m_lastError;
        o.status = QStringLiteral("error");
        o.errorKind = errorKind(error);
        o.errorMessage = Redactor::redact(str(error, "message")).left(500);
        if (o.errorMessage.isEmpty())
            o.errorMessage = QStringLiteral("Codex reported that the turn failed");
        completed.insert(QStringLiteral("error_kind"), o.errorKind);
    }
    o.denials = m_turnDenials;
    // Under approvalPolicy "never" Codex refuses escalations without a
    // request, so Licode cannot list them (docs/design.md, open check 3).
    o.denialsComplete = !m_options.headless && m_options.mode != PermissionMode::Auto
        && m_options.mode != PermissionMode::Plan && m_options.mode != PermissionMode::Bypass;
    record(EventType::TurnCompleted, completed);
    if (!m_lastUsage.isEmpty())
        record(EventType::Usage, m_lastUsage);
    closeApprovals(QStringLiteral("turn_ended"));
    m_items.clear();
    m_state = State::Idle;
    m_interruptRequested = false;
    m_turnId.clear();
    if (o.status == QLatin1String("success") && o.planDelivered
        && m_options.mode == PermissionMode::Plan && !m_options.headless)
        requestPlanReview();
    emit turnFinished(o);
}

void CodexSession::sendInterrupt()
{
    if (m_turnId.isEmpty()) {
        m_interruptPending = true;
        return;
    }
    m_interruptPending = false;
    sendRequest(method(codex::kTurnInterrupt),
                {{QStringLiteral("threadId"), m_threadId}, {QStringLiteral("turnId"), m_turnId}},
                QStringLiteral("interrupt"));
}

void CodexSession::interrupt()
{
    switch (m_state) {
    case State::Busy:
        m_interruptRequested = true;
        m_state = State::Interrupting;
        // Codex sends no notice for requests of an interrupted turn.
        closeApprovals(QStringLiteral("interrupted"));
        sendInterrupt();
        m_interruptTimer.start(m_options.interruptGraceMs);
        break;
    case State::Interrupting:
        fail(ExitFailure, QStringLiteral("interrupted"), QStringLiteral("Licode stopped Codex"));
        break;
    case State::Starting:
        fail(ExitInterrupted, QStringLiteral("interrupted"), QStringLiteral("Interrupted during startup"));
        break;
    default:
        break;
    }
}

bool CodexSession::requestModel(const QString &value, QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state != State::Idle)
        return refuse(QStringLiteral("the model can change only between turns"));
    if (!m_modelsReported || m_models.isEmpty())
        return refuse(QStringLiteral("Codex did not report which models it offers, so Licode cannot change the model"));
    bool known = false;
    for (const ModelInfo &m : m_models)
        known |= m.value == value;
    if (!known)
        return refuse(QStringLiteral("\"%1\" is not one of the models Codex offers").arg(value));
    // Codex takes the model per turn (workflow overrides): it applies from
    // the next turn/start.
    m_turnModel = value;
    m_model = value;
    record(EventType::ModelChanged, {{QStringLiteral("model"), value}, {QStringLiteral("requested"), value},
                                     {QStringLiteral("applies"), QStringLiteral("next_turn")}});
    emit modelChanged(value);
    return true;
}

bool CodexSession::requestMode(PermissionMode mode, QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state != State::Idle)
        return refuse(QStringLiteral("the permission mode can change only between turns"));
    if (mode == PermissionMode::Bypass && !m_options.allowBypassPermissions)
        return refuse(QStringLiteral("Bypass permissions requires the settings opt-in"));
    const CodexModeSupport support = codexModeSupport(mode, !m_options.headless);
    if (!support.supported)
        return refuse(support.reason);
    if (mode == m_options.mode)
        return refuse(QStringLiteral("already in %1").arg(permissionModeName(mode)));
    if (mode == PermissionMode::Plan)
        m_modeBeforePlan = m_options.mode;
    m_options.mode = mode;
    record(EventType::ModeChanged, {{QStringLiteral("mode"), permissionModeName(mode)},
                                    {QStringLiteral("applies"), QStringLiteral("next_turn")}});
    if (mode != PermissionMode::Plan)
        closeApprovals(QStringLiteral("mode_changed"));
    emit modeChanged(mode);
    return true;
}

QList<ReasoningEffort> CodexSession::supportedEfforts() const
{
    const QString current = m_model;
    for (const ModelInfo &m : m_models) {
        if (m.value == current || (current.isEmpty() && m.isDefault))
            return m.supportedEfforts;
    }
    return {};
}

bool CodexSession::requestEffort(std::optional<ReasoningEffort> effort, QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state != State::Idle)
        return refuse(QStringLiteral("reasoning effort can change only between turns"));
    if (!effort)
        return refuse(QStringLiteral("Codex keeps the effort of the previous turn; choose a level"));
    const QList<ReasoningEffort> allowed = supportedEfforts();
    if (!allowed.contains(*effort))
        return refuse(QStringLiteral("\"%1\" is not supported by the active model").arg(reasoningEffortName(*effort)));
    if (effort == m_effort && m_effortChanged)
        return refuse(QStringLiteral("reasoning effort is already %1").arg(reasoningEffortName(*effort)));
    m_effort = effort;
    m_effortChanged = true;
    record(EventType::EffortChanged, {{QStringLiteral("effort"), reasoningEffortName(*effort)},
                                      {QStringLiteral("applies"), QStringLiteral("next_turn")}});
    emit effortChanged(m_effort);
    return true;
}

bool CodexSession::requestUsage(QString *error)
{
    if (m_state != State::Idle && m_state != State::Busy) {
        if (error)
            *error = QStringLiteral("Codex is not ready to check usage");
        return false;
    }
    if (m_pendingRequests.values().contains(QStringLiteral("usage"))) {
        if (error)
            *error = QStringLiteral("a usage request is already in flight");
        return false;
    }
    QJsonObject params{{QStringLiteral("excludeResetCreditDetails"), true}};
    if (!m_threadId.isEmpty())
        params.insert(QStringLiteral("threadId"), m_threadId);
    sendRequest(method(codex::kAccountRateLimitsRead), params, QStringLiteral("usage"));
    return true;
}

void CodexSession::stop()
{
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

void CodexSession::stopProcess()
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

void CodexSession::fail(int exitCode, const QString &kind, const QString &message)
{
    if (m_state == State::Ended)
        return;
    m_endCode = exitCode;
    m_endMessage = Redactor::redact(message);
    record(EventType::Error, {{QStringLiteral("kind"), kind}, {QStringLiteral("message"), m_endMessage}});
    closeApprovals(QStringLiteral("runtime_exited"));
    stopProcess();
}

void CodexSession::onProcessError(QProcess::ProcessError error)
{
    if (error != QProcess::FailedToStart)
        return;
    m_endCode = ExitBackendUnavailable;
    m_endMessage = QStringLiteral("Codex could not be started: %1").arg(m_process.errorString());
    endSession(m_endCode, m_endMessage);
}

void CodexSession::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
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
            m_endMessage = QStringLiteral("Codex exited during startup (status %1)").arg(exitCode);
        } else if (isTurnActive()) {
            // No turn/completed: a runtime failure (workflow runtime-exit).
            m_endCode = m_interruptRequested ? ExitInterrupted : ExitFailure;
            m_endMessage = QStringLiteral("Codex exited without ending the turn (status %1)").arg(exitCode);
        } else {
            m_endCode = ExitFailure;
            m_endMessage = QStringLiteral("Codex exited (status %1)").arg(exitCode);
        }
    }
    endSession(m_endCode, m_endMessage);
}

void CodexSession::endSession(int exitCode, const QString &message)
{
    if (m_endedEmitted)
        return;
    m_endedEmitted = true;
    m_handshakeTimer.stop();
    m_interruptTimer.stop();
    m_killTimer.stop();
    closeApprovals(QStringLiteral("runtime_exited"));
    m_state = State::Ended;
    emit ended(exitCode, message);
}

} // namespace licode
