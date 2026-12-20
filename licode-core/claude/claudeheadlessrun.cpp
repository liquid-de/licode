// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "claudeheadlessrun.h"

#include "childprocess.h"
#include "claude/claudeversion.h"

#include <QJsonDocument>

namespace licode {

namespace {
constexpr int kStderrTailLines = 20;
const QString kDenyMessage = QStringLiteral(
    "Denied by Licode: this is a headless run and nobody can approve tool use. The action was not performed. "
    "Do not retry it; continue with what does not need approval and report what was blocked.");
}

ClaudeHeadlessRun::ClaudeHeadlessRun(ClaudeRunOptions options, QObject *parent)
    : QObject(parent)
    , m_options(std::move(options))
{
    m_expectedMode = claudeHeadlessModeSupport(m_options.mode).reportedMode;
    m_handshakeTimer.setSingleShot(true);
    m_graceTimer.setSingleShot(true);
    m_killTimer.setSingleShot(true);
    connect(&m_handshakeTimer, &QTimer::timeout, this, [this] {
        if (!m_initialized && !m_handshakeFailed) {
            m_handshakeTimedOut = true;
            stopProcess();
        }
    });
    connect(&m_graceTimer, &QTimer::timeout, this, [this] { stopProcess(); });
    connect(&m_killTimer, &QTimer::timeout, this, [this] {
        if (m_process.state() != QProcess::NotRunning)
            m_process.kill();
    });
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &ClaudeHeadlessRun::onStdout);
    connect(&m_process, &QProcess::readyReadStandardError, this, &ClaudeHeadlessRun::onStderr);
    connect(&m_process, &QProcess::finished, this, &ClaudeHeadlessRun::onProcessFinished);
    connect(&m_process, &QProcess::errorOccurred, this, &ClaudeHeadlessRun::onProcessError);
}

ClaudeHeadlessRun::~ClaudeHeadlessRun()
{
    if (m_process.state() != QProcess::NotRunning) {
        m_process.disconnect(this);
        m_process.kill();
        m_process.waitForFinished(2000);
    }
}

QStringList ClaudeHeadlessRun::claudeArguments(const ClaudeRunOptions &o)
{
    const ClaudeModeSupport mode = claudeHeadlessModeSupport(o.mode);
    QStringList args{
        QStringLiteral("-p"),
        QStringLiteral("--input-format"), QStringLiteral("stream-json"),
        QStringLiteral("--output-format"), QStringLiteral("stream-json"),
        QStringLiteral("--verbose"),
        QStringLiteral("--permission-mode"), mode.claudeArgument,
        QStringLiteral("--permission-prompts"), QStringLiteral("host"),
        QStringLiteral("--permission-prompt-tool"), QStringLiteral("stdio"),
        // Restricted launch: no project or ancestor settings, hooks, env,
        // MCP servers, skills, rules or instructions (E04, E02, E03).
        QStringLiteral("--setting-sources"), QStringLiteral("user"),
        QStringLiteral("--strict-mcp-config"),
    };
    if (!o.persistSession)
        args << QStringLiteral("--no-session-persistence");
    if (o.allowBypassPermissions)
        args << QStringLiteral("--allow-dangerously-skip-permissions");
    // Text deltas, as in the recorded streaming case (e05-interrupt-stream).
    if (o.includePartialMessages)
        args << QStringLiteral("--include-partial-messages");
    if (o.includePromptSuggestions)
        args << QStringLiteral("--prompt-suggestions");
    if (!o.model.isEmpty())
        args << QStringLiteral("--model") << o.model;
    if (o.effort)
        args << QStringLiteral("--effort") << reasoningEffortName(*o.effort);
    if (!o.resumeSessionId.isEmpty())
    {
        args << QStringLiteral("--resume") << o.resumeSessionId;
        if (!o.resumeSessionAt.isEmpty())
            args << QStringLiteral("--resume-session-at") << o.resumeSessionAt;
        if (!o.persistSession || o.forkSession)
            args << QStringLiteral("--fork-session");
    }
    return args;
}

QJsonObject ClaudeHeadlessRun::initializeRequest(const ClaudeRunOptions &options)
{
    QJsonObject request{{QStringLiteral("subtype"), QStringLiteral("initialize")}};
    if (!options.systemPrompt.isEmpty())
        request.insert(QStringLiteral("appendSystemPrompt"), options.systemPrompt);
    return request;
}

void ClaudeHeadlessRun::start()
{
    m_process.setProgram(m_options.executable);
    m_process.setArguments(claudeArguments(m_options));
    m_process.setWorkingDirectory(m_options.workingDirectory);
    m_process.setProcessEnvironment(m_options.environment);
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    stopWithParent(m_process);
    m_process.start(QIODevice::ReadWrite);
    if (m_startFailed)
        return;
    send({{QStringLiteral("type"), QStringLiteral("control_request")},
          {QStringLiteral("request_id"), QStringLiteral("licode-init")},
          {QStringLiteral("request"), initializeRequest(m_options)}});
    m_handshakeTimer.start(m_options.handshakeTimeoutMs);
}

void ClaudeHeadlessRun::send(const QJsonObject &message)
{
    if (m_inputClosed || m_process.state() == QProcess::NotRunning)
        return;
    m_process.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
}

void ClaudeHeadlessRun::sendUserMessage()
{
    if (m_userSent)
        return;
    m_userSent = true;
    send({{QStringLiteral("type"), QStringLiteral("user")},
          {QStringLiteral("message"), QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                                  {QStringLiteral("content"), m_options.prompt}}}});
}

void ClaudeHeadlessRun::record(EventType type, QJsonObject data)
{
    emit eventRecorded(m_record.append(type, std::move(data)));
}

void ClaudeHeadlessRun::onStdout()
{
    const QByteArray chunk = m_process.readAllStandardOutput();
    for (const QByteArray &line : m_lines.push(chunk))
        handleLine(line);
}

void ClaudeHeadlessRun::onStderr()
{
    // Stderr is diagnostics only: kept in memory, redacted, last lines only.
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

void ClaudeHeadlessRun::failHandshake(const QString &detail)
{
    if (m_handshakeFailed)
        return;
    m_handshakeFailed = true;
    m_handshakeTimer.stop();
    m_detail = detail;
    stopProcess();
}

void ClaudeHeadlessRun::handleLine(const QByteArray &line)
{
    if (m_handshakeFailed)
        return;
    const ClaudeTranslation t = ClaudeTranslator::translateLine(line);
    if (t.result) {
        // The first result ends the turn; a later one never replaces it.
        if (m_result)
            return;
        if (!m_userSent) {
            failHandshake(QStringLiteral("Claude Code ended a turn before Licode sent the prompt"));
            return;
        }
        if (!isValidClaudeResult(*t.result)) {
            m_result = t.result;
            endInput();
            return;
        }
    }

    for (const auto &[type, data] : t.events) {
        if (type == EventType::TextDelta) {
            const QString text = m_deltaRedactor.push(data.value(QStringLiteral("text")).toString());
            if (!text.isEmpty())
                record(type, {{QStringLiteral("text"), text}});
            continue;
        }
        if (type == EventType::TurnCompleted) {
            const QString rest = m_deltaRedactor.finish();
            if (!rest.isEmpty())
                record(EventType::TextDelta, {{QStringLiteral("text"), rest}});
        }
        if (type == EventType::ApprovalDenied)
            noteDenial(data);
        record(type, data);
    }

    if (t.init)
        m_init = t.init;

    if (t.reportedMode && !t.reportedMode->isEmpty() && *t.reportedMode != m_expectedMode && !m_modeNotPreserved) {
        m_modeNotPreserved = true;
        m_detail = QStringLiteral("Claude Code reported permission mode \"%1\" instead of \"%2\"; the run was stopped")
                       .arg(*t.reportedMode, m_expectedMode);
        record(EventType::Error, {{QStringLiteral("kind"), QStringLiteral("mode_not_preserved")},
                                  {QStringLiteral("message"), m_detail}});
        // The mode's guarantees no longer hold: stop at once, without
        // letting the turn continue until an interrupt lands.
        stopProcess();
        return;
    }

    // The prompt goes out only after Claude accepted `initialize`, as in
    // every recorded run; other output before that never counts as ready.
    if (t.controlResponse && !m_initialized) {
        const QJsonObject resp = t.controlResponse->value(QStringLiteral("response")).toObject();
        if (resp.value(QStringLiteral("request_id")).toString() == QLatin1String("licode-init")) {
            if (resp.value(QStringLiteral("subtype")).toString() != QLatin1String("success")) {
                const QString error = Redactor::redact(resp.value(QStringLiteral("error")).toString());
                failHandshake(QStringLiteral("Claude Code rejected the startup handshake: %1")
                                  .arg(error.isEmpty() ? QStringLiteral("no reason given") : error.left(300)));
                return;
            }
            m_initialized = true;
            m_handshakeTimer.stop();
            if (!m_interruptRequested)
                sendUserMessage();
        }
    }

    if (t.approvalRequest)
        denyApproval(*t.approvalRequest);

    if (t.otherControlRequest) {
        send({{QStringLiteral("type"), QStringLiteral("control_response")},
              {QStringLiteral("response"),
               QJsonObject{{QStringLiteral("subtype"), QStringLiteral("error")},
                           {QStringLiteral("request_id"), t.otherControlRequest->value(QStringLiteral("request_id"))},
                           {QStringLiteral("error"), QStringLiteral("Not supported by Licode")}}}});
    }

    if (t.result) {
        m_result = t.result;
        const QJsonArray reported = t.result->value(QStringLiteral("permission_denials")).toArray();
        for (const QJsonValue &v : reported) {
            const QJsonObject d = v.toObject();
            noteDenial({{QStringLiteral("tool"), d.value(QStringLiteral("tool_name"))},
                        {QStringLiteral("tool_use_id"), d.value(QStringLiteral("tool_use_id"))},
                        {QStringLiteral("input"), Redactor::redact(d.value(QStringLiteral("tool_input")))},
                        {QStringLiteral("decided_by"), QStringLiteral("claude")}});
        }
        endInput();
    }
}

void ClaudeHeadlessRun::denyApproval(const QJsonObject &request)
{
    const QJsonObject req = request.value(QStringLiteral("request")).toObject();
    send({{QStringLiteral("type"), QStringLiteral("control_response")},
          {QStringLiteral("response"),
           QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")},
                       {QStringLiteral("request_id"), request.value(QStringLiteral("request_id"))},
                       {QStringLiteral("response"), QJsonObject{{QStringLiteral("behavior"), QStringLiteral("deny")},
                                                                {QStringLiteral("message"), kDenyMessage}}}}}});
    QJsonObject denial{{QStringLiteral("tool"), req.value(QStringLiteral("tool_name"))},
                       {QStringLiteral("tool_use_id"), req.value(QStringLiteral("tool_use_id"))},
                       {QStringLiteral("input"), Redactor::redact(req.value(QStringLiteral("input")))},
                       {QStringLiteral("decided_by"), QStringLiteral("licode")},
                       {QStringLiteral("reason"), QStringLiteral("headless run: no one can approve")}};
    noteDenial(denial);
    record(EventType::ApprovalDenied, denial);
}

void ClaudeHeadlessRun::noteDenial(const QJsonObject &denial)
{
    const QString id = denial.value(QStringLiteral("tool_use_id")).toString();
    for (qsizetype i = 0; i < m_denials.size(); ++i) {
        QJsonObject existing = m_denials.at(i).toObject();
        if (!id.isEmpty() && existing.value(QStringLiteral("tool_use_id")).toString() == id) {
            // Keep the first decision; fill in details the first record lacked.
            for (const char *k : {"input", "reason", "tool"}) {
                const QLatin1StringView key(k);
                if (!existing.contains(key) && denial.contains(key))
                    existing.insert(key, denial.value(key));
            }
            m_denials.replace(i, existing);
            return;
        }
    }
    m_denials.append(denial);
}

void ClaudeHeadlessRun::endInput()
{
    if (m_inputClosed)
        return;
    m_inputClosed = true;
    m_handshakeTimer.stop();
    m_process.closeWriteChannel();
    m_graceTimer.start(m_options.exitGraceMs);
}

void ClaudeHeadlessRun::interrupt()
{
    if (m_finished)
        return;
    if (m_interruptRequested) {
        m_process.kill();
        return;
    }
    m_interruptRequested = true;
    if (m_result) {
        // The turn already ended; just let the process exit.
        endInput();
        return;
    }
    if (!m_userSent || m_inputClosed) {
        stopProcess();
        return;
    }
    send({{QStringLiteral("type"), QStringLiteral("control_request")},
          {QStringLiteral("request_id"), QStringLiteral("licode-interrupt-%1").arg(m_nextRequestId++)},
          {QStringLiteral("request"), QJsonObject{{QStringLiteral("subtype"), QStringLiteral("interrupt")}}}});
    m_graceTimer.start(m_options.interruptGraceMs);
}

void ClaudeHeadlessRun::stopProcess()
{
    if (m_process.state() == QProcess::NotRunning)
        return;
    if (!m_inputClosed) {
        m_inputClosed = true;
        m_process.closeWriteChannel();
    }
    m_process.terminate();
    m_killTimer.start(2000);
}

void ClaudeHeadlessRun::onProcessError(QProcess::ProcessError error)
{
    if (error != QProcess::FailedToStart)
        return;
    m_startFailed = true;
    m_detail = QStringLiteral("Claude Code could not be started: %1").arg(m_process.errorString());
    finish();
}

void ClaudeHeadlessRun::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
    onStdout();
    const QByteArray rest = m_lines.takeRemainder();
    if (!rest.isEmpty())
        handleLine(rest);
    onStderr();
    QJsonObject exited{{QStringLiteral("exit_code"), exitCode},
                       {QStringLiteral("crashed"), status == QProcess::CrashExit}};
    record(EventType::RuntimeExited, exited);
    if (!m_result && m_detail.isEmpty())
        m_detail = status == QProcess::CrashExit
            ? QStringLiteral("Claude Code stopped without a result (terminated by a signal)")
            : QStringLiteral("Claude Code exited with status %1 without a result").arg(exitCode);
    finish();
}

void ClaudeHeadlessRun::finish()
{
    if (m_finished)
        return;
    m_finished = true;
    m_handshakeTimer.stop();
    m_graceTimer.stop();
    m_killTimer.stop();

    ClaudeOutcomeInput in;
    in.result = m_result;
    in.interruptRequested = m_interruptRequested && !m_modeNotPreserved;
    in.startFailed = m_startFailed;
    in.handshakeTimedOut = m_handshakeTimedOut;
    in.handshakeFailed = m_handshakeFailed;
    in.modeNotPreserved = m_modeNotPreserved;
    in.detail = m_detail;
    m_outcome = classifyClaudeOutcome(in);
    if (m_outcome.code != ExitSuccess)
        record(EventType::Error, {{QStringLiteral("kind"), m_outcome.errorKind},
                                  {QStringLiteral("message"), m_outcome.errorMessage}});
    emit finished();
}

QString ClaudeHeadlessRun::resultText() const
{
    // A malformed result is a protocol failure: none of its text is shown.
    if (!m_result || !isValidClaudeResult(*m_result))
        return {};
    return Redactor::redact(m_result->value(QStringLiteral("result")).toString());
}

bool ClaudeHeadlessRun::planDelivered() const
{
    if (m_options.mode != PermissionMode::Plan || m_outcome.code != ExitSuccess)
        return false;
    for (const QJsonValue &v : m_denials) {
        if (v.toObject().value(QStringLiteral("tool")).toString() == QLatin1String("ExitPlanMode"))
            return true;
    }
    return false;
}

QJsonObject ClaudeHeadlessRun::usage() const
{
    QJsonObject out;
    for (const Event &e : m_record.events()) {
        if (e.type == EventType::Usage)
            out = e.data;
    }
    return out;
}

QJsonObject ClaudeHeadlessRun::runtimeInfo() const
{
    QJsonObject out{{QStringLiteral("name"), QStringLiteral("claude")}};
    if (m_init) {
        out.insert(QStringLiteral("version"), m_init->value(QStringLiteral("claude_code_version")));
        out.insert(QStringLiteral("session_id"), m_init->value(QStringLiteral("session_id")));
        out.insert(QStringLiteral("model"), m_init->value(QStringLiteral("model")));
        out.insert(QStringLiteral("permission_mode"), m_init->value(QStringLiteral("permissionMode")));
    }
    return out;
}

std::optional<int> ClaudeHeadlessRun::numTurns() const
{
    if (m_result && isValidClaudeResult(*m_result) && m_result->contains(QStringLiteral("num_turns")))
        return m_result->value(QStringLiteral("num_turns")).toInt();
    return std::nullopt;
}

} // namespace licode
