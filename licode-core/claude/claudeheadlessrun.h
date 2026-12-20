// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudeoutcome.h"
#include "effort.h"
#include "events.h"
#include "permissionmode.h"
#include "redactor.h"
#include "runtimeenvironment.h"
#include "claude/claudetranslator.h"

#include <QJsonArray>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStringList>
#include <QTimer>

namespace licode {

struct ClaudeRunOptions {
    QString executable;
    QString workingDirectory;
    QString prompt;
    QString systemPrompt;
    PermissionMode mode = PermissionMode::Manual;
    bool allowBypassPermissions = false;
    QString model;                 // empty: Claude Code's default
    std::optional<ReasoningEffort> effort; // nullopt: Claude Code's default
    int handshakeTimeoutMs = 30000;
    int interruptGraceMs = 10000;  // wait for the interrupted turn's result
    int exitGraceMs = 5000;        // wait for exit after the result
    bool includePartialMessages = false; // text deltas (stream-json output)
    bool includePromptSuggestions = false;
    // An existing Claude Code session to continue (an imported transcript).
    // Passed as `--resume <id> --fork-session`: with --no-session-persistence
    // the fork is never saved, so the original transcript is left as it is.
    QString resumeSessionId;
    QString resumeSessionAt;
    // A session Licode saved (sessionstore.h): Claude Code keeps its
    // transcript (no --no-session-persistence), and resumeSessionId is
    // continued in place instead of forked.
    bool persistSession = false;
    bool forkSession = false;
    // Use runtimeEnvironment() with the project's roots; never the raw
    // environment of the launching shell.
    QProcessEnvironment environment = defaultRuntimeEnvironment();
};

// One headless Claude Code turn (`licode -p`).
//
// Launch: `claude -p` with stream-json input and output and host approval
// requests over stdio, plus `--setting-sources user` so no project or
// ancestor configuration loads, and `--no-session-persistence`. Verified
// for Claude Code 2.1.346 in docs/capabilities.md (E02-E05).
//
// Every approval request is denied at once: in a headless run nobody can
// answer. Claude keeps the selected mode and reports the denial.
class ClaudeHeadlessRun : public QObject
{
    Q_OBJECT
public:
    explicit ClaudeHeadlessRun(ClaudeRunOptions options, QObject *parent = nullptr);
    ~ClaudeHeadlessRun() override;

    // The exact arguments passed to Claude Code (without the executable).
    static QStringList claudeArguments(const ClaudeRunOptions &options);
    static QJsonObject initializeRequest(const ClaudeRunOptions &options);

    void start();
    // First call: ask Claude to stop the turn. Second call: kill the process.
    void interrupt();

    bool isFinished() const { return m_finished; }
    const SessionRecord &record() const { return m_record; }
    ClaudeOutcome outcome() const { return m_outcome; }

    // Structured result details, all redacted.
    QString resultText() const;
    QJsonArray denials() const { return m_denials; }
    // True only when a well-formed result listed Claude's denials.
    bool denialsComplete() const { return m_result.has_value() && isValidClaudeResult(*m_result); }
    bool planDelivered() const;
    QJsonObject usage() const;         // {"tokens":{...},"cost_usd":..,"cost_source":..}
    QJsonObject runtimeInfo() const;   // runtime, version, session id, model, reported mode
    std::optional<int> numTurns() const;
    QStringList stderrTail() const { return m_stderrTail; }

Q_SIGNALS:
    void eventRecorded(const licode::Event &event);
    void finished();

private:
    void onStdout();
    void onStderr();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);
    void onProcessError(QProcess::ProcessError error);
    void handleLine(const QByteArray &line);
    void failHandshake(const QString &detail);
    void record(EventType type, QJsonObject data);
    void send(const QJsonObject &message);
    void sendUserMessage();
    void denyApproval(const QJsonObject &request);
    void noteDenial(const QJsonObject &denial);
    void endInput();
    void stopProcess();
    void finish();

    ClaudeRunOptions m_options;
    QString m_expectedMode;
    QProcess m_process;
    SessionRecord m_record;
    LineSplitter m_lines;
    StreamRedactor m_deltaRedactor;
    QTimer m_handshakeTimer;
    QTimer m_graceTimer;
    QTimer m_killTimer;

    bool m_initialized = false;   // Claude accepted licode-init
    bool m_handshakeFailed = false;
    bool m_userSent = false;
    bool m_inputClosed = false;
    bool m_interruptRequested = false;
    bool m_startFailed = false;
    bool m_handshakeTimedOut = false;
    bool m_modeNotPreserved = false;
    bool m_finished = false;
    QString m_detail;
    int m_nextRequestId = 1;

    std::optional<QJsonObject> m_init;
    std::optional<QJsonObject> m_result;
    QJsonArray m_denials;
    QStringList m_stderrTail;
    QByteArray m_stderrPartial;
    ClaudeOutcome m_outcome;
};

} // namespace licode
