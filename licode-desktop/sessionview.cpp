// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "sessionview.h"

#include "approvalcard.h"
#include "composerwidget.h"
#include "transcriptwidget.h"

#include <KLocalizedString>

#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>

namespace licode::desktop {

SessionView::SessionView(int id, ClaudeLaunch launch, PermissionMode initialMode,
                         const QString &displayName, std::unique_ptr<QTemporaryDir> scratchDir,
                         QWidget *parent)
    : QWidget(parent)
    , m_id(id)
    , m_launch(std::move(launch))
    , m_displayName(displayName)
    , m_scratchDir(std::move(scratchDir))
    , m_mode(initialMode)
{
    setObjectName(QStringLiteral("LicodeSessionView"));
    setAttribute(Qt::WA_TranslucentBackground);

    auto *vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(0);

    m_transcript = new TranscriptWidget(this);
    vbox->addWidget(m_transcript, 1);

    auto *approvalWrap = new QWidget(this);
    approvalWrap->setAttribute(Qt::WA_TranslucentBackground);
    auto *approvalLayout = new QVBoxLayout(approvalWrap);
    approvalLayout->setContentsMargins(16, 4, 16, 4);
    m_approvalCard = new ApprovalCard(approvalWrap);
    approvalLayout->addWidget(m_approvalCard);
    vbox->addWidget(approvalWrap);

    m_composer = new ComposerWidget(this);
    vbox->addWidget(m_composer);

    connect(m_composer, &ComposerWidget::promptSubmitted, this, &SessionView::sendPrompt);
    connect(m_composer, &ComposerWidget::interruptRequested, this, [this]() {
        if (m_session)
            m_session->interrupt();
        updateHeader();
        Q_EMIT statusChanged(m_id);
    });
    connect(m_composer, &ComposerWidget::modelSelected, this, [this](const QString &value) {
        if (!m_session)
            return;
        QString err;
        if (!m_session->requestModel(value, &err))
            m_transcript->addNotice(i18n("Model change unavailable"), err, true);
    });
    connect(m_composer, &ComposerWidget::modeSelected, this, [this](PermissionMode mode) {
        if (!m_session)
            return;
        QString err;
        if (!m_session->requestMode(mode, &err)) {
            m_transcript->addNotice(i18n("Permission mode unavailable"), err, true);
            m_composer->setCurrentMode(m_session->mode(), m_launch.config.allowBypassPermissions);
        }
    });
    connect(m_composer, &ComposerWidget::effortSelected, this, [this](std::optional<ReasoningEffort> effort) {
        if (!m_session)
            return;
        QString err;
        if (!m_session->requestEffort(effort, &err)) {
            m_transcript->addNotice(i18n("Reasoning effort unavailable"), err, true);
            m_composer->setSupportedEfforts(m_session->supportedEfforts(), m_session->effort());
        }
    });

    connect(m_approvalCard, &ApprovalCard::answered, this,
            [this](const QString &reqId, ApprovalChoice choice, PermissionMode mode) {
                if (!m_session)
                    return;
                QString toolName;
                for (qsizetype i = 0; i < m_pendingApprovals.size(); ++i) {
                    if (m_pendingApprovals.at(i).requestId == reqId) {
                        toolName = m_pendingApprovals.at(i).tool;
                        m_pendingApprovals.removeAt(i);
                        break;
                    }
                }
                m_session->answer(reqId, choice, mode);
                if (!toolName.isEmpty()) {
                    const QString decision = (choice == ApprovalChoice::Deny)
                        ? i18n("Denied")
                        : (choice == ApprovalChoice::AllowAndSwitchMode
                               ? i18n("Allowed (switch to %1)", permissionModeName(mode))
                               : i18n("Allowed"));
                    m_transcript->addApprovalOutcome(toolName, decision);
                }
                showNextApproval();
                updateHeader();
                Q_EMIT statusChanged(m_id);
            });

    // Capture the Session diff baseline before Claude Code starts.
    DiffLimits limits;
    if (m_launch.config.diffMaxFileBytes > 0)
        limits.maxFileBytes = m_launch.config.diffMaxFileBytes;
    if (m_launch.config.diffMaxTotalBytes > 0)
        limits.maxTotalBytes = m_launch.config.diffMaxTotalBytes;

    const QString snapRoot = m_launch.project.gitRoot.isEmpty() ? m_launch.project.launchDir : m_launch.project.gitRoot;
    m_snapshot = WorkspaceSnapshot::capture(snapRoot, !m_launch.project.gitRoot.isEmpty(),
                                            m_launch.environment.environment, limits);

    createSession();
    updateHeader();
}

SessionView::~SessionView()
{
    if (m_session)
        m_session->stop();
}

QString SessionView::projectName() const
{
    if (!m_displayName.isEmpty())
        return m_displayName;
    const QString name = QFileInfo(m_launch.project.launchDir).fileName();
    return name.isEmpty() ? m_launch.project.launchDir : name;
}

QString SessionView::statusSummary() const
{
    if (!m_session)
        return i18n("Stopped");
    if (!m_pendingApprovals.isEmpty())
        return i18n("Waiting for approval");
    switch (m_session->state()) {
    case ClaudeSession::State::NotStarted:
        return i18n("Not started");
    case ClaudeSession::State::Starting:
        return i18n("Starting…");
    case ClaudeSession::State::Idle:
        return i18n("Ready (%1)", permissionModeName(m_session->mode()));
    case ClaudeSession::State::Busy:
        return i18n("Working…");
    case ClaudeSession::State::Interrupting:
        return i18n("Interrupting…");
    case ClaudeSession::State::Ended:
        return i18n("Ended");
    }
    return {};
}

ClaudeSession::State SessionView::state() const
{
    return m_session ? m_session->state() : ClaudeSession::State::Ended;
}

const QList<Event> &SessionView::events() const
{
    static const QList<Event> empty;
    return m_session ? m_session->record().events() : empty;
}

void SessionView::createSession()
{
    m_pendingApprovals.clear();
    m_approvalCard->clearApproval();

    ClaudeRunOptions opts;
    opts.executable = m_launch.executable;
    opts.workingDirectory = m_launch.project.launchDir;
    opts.mode = m_mode;
    opts.model = m_model;
    opts.effort = m_effort;
    opts.environment = m_launch.environment.environment;

    m_session = std::make_unique<ClaudeSession>(opts, this);
    connectSessionSignals();
    m_composer->setCurrentMode(m_mode, m_launch.config.allowBypassPermissions);
    m_composer->setSessionState(m_session->state());
}

void SessionView::connectSessionSignals()
{
    connect(m_session.get(), &ClaudeSession::eventRecorded, this, &SessionView::onEventRecorded);

    connect(m_session.get(), &ClaudeSession::ready, this, [this]() {
        m_model = m_session->model();
        m_mode = m_session->mode();
        m_effort = m_session->effort();
        m_composer->setModels(m_session->models(), m_session->modelsReported(), m_session->model());
        m_composer->setCurrentMode(m_session->mode(), m_launch.config.allowBypassPermissions);
        m_composer->setSupportedEfforts(m_session->supportedEfforts(), m_session->effort());
        m_composer->setSessionState(m_session->state());
        updateHeader();
        Q_EMIT statusChanged(m_id);
        m_composer->focusInput();
    });

    connect(m_session.get(), &ClaudeSession::turnStarted, this, [this]() {
        m_composer->setSessionState(m_session->state());
        updateHeader();
        Q_EMIT statusChanged(m_id);
    });

    connect(m_session.get(), &ClaudeSession::turnFinished, this, [this](const ClaudeTurnOutcome &outcome) {
        m_transcript->addTurnSummary(outcome);
        m_composer->setSessionState(m_session->state());
        updateHeader();
        Q_EMIT statusChanged(m_id);
        Q_EMIT diffMayHaveChanged();
    });

    connect(m_session.get(), &ClaudeSession::approvalRequested, this, [this](const ClaudeApproval &approval) {
        m_pendingApprovals.append(approval);
        if (m_pendingApprovals.size() == 1)
            showNextApproval();
        updateHeader();
        Q_EMIT statusChanged(m_id);
    });

    connect(m_session.get(), &ClaudeSession::approvalClosed, this, [this](const QString &reqId, const QString &) {
        for (qsizetype i = 0; i < m_pendingApprovals.size(); ++i) {
            if (m_pendingApprovals.at(i).requestId == reqId) {
                m_pendingApprovals.removeAt(i);
                break;
            }
        }
        if (m_approvalCard->currentRequestId() == reqId)
            showNextApproval();
        updateHeader();
        Q_EMIT statusChanged(m_id);
    });

    connect(m_session.get(), &ClaudeSession::modelChanged, this, [this](const QString &model) {
        m_model = model;
        m_composer->setCurrentModel(model);
        m_composer->setSupportedEfforts(m_session->supportedEfforts(), m_session->effort());
        updateHeader();
        Q_EMIT statusChanged(m_id);
    });

    connect(m_session.get(), &ClaudeSession::modeChanged, this, [this](PermissionMode mode) {
        m_mode = mode;
        m_composer->setCurrentMode(mode, m_launch.config.allowBypassPermissions);
        updateHeader();
        Q_EMIT statusChanged(m_id);
    });

    connect(m_session.get(), &ClaudeSession::effortChanged, this, [this](std::optional<ReasoningEffort> effort) {
        m_effort = effort;
        m_composer->setSupportedEfforts(m_session->supportedEfforts(), effort);
        updateHeader();
    });

    connect(m_session.get(), &ClaudeSession::usageReceived, this, &SessionView::usageReceived);

    connect(m_session.get(), &ClaudeSession::controlFailed, this, [this](const QString &message) {
        m_transcript->addNotice(i18n("Runtime refused request"), message, true);
        Q_EMIT usageFailed(message);
    });

    connect(m_session.get(), &ClaudeSession::ended, this, [this](int exitCode, const QString &message) {
        m_pendingApprovals.clear();
        m_approvalCard->clearApproval();
        m_composer->setSessionState(ClaudeSession::State::Ended);
        if (!message.isEmpty() || exitCode != 0) {
            m_transcript->addNotice(
                i18n("Session ended (exit %1)", exitCode),
                message.isEmpty() ? i18n("Claude Code stopped. Use Clear / Restart Session to start a fresh conversation.")
                                  : message,
                true);
        }
        updateHeader();
        Q_EMIT statusChanged(m_id);
    });
}

void SessionView::onEventRecorded(const Event &event)
{
    switch (event.type) {
    case EventType::TurnStarted:
        m_transcript->addUserMessage(event.data.value(QStringLiteral("text")).toString());
        break;
    case EventType::TextDelta:
        m_transcript->appendAssistantDelta(event.data.value(QStringLiteral("text")).toString());
        break;
    case EventType::Text:
        m_transcript->addAssistantText(event.data.value(QStringLiteral("text")).toString());
        break;
    case EventType::ToolCall:
        m_transcript->addToolCall(event.data.value(QStringLiteral("id")).toString(),
                                  event.data.value(QStringLiteral("name")).toString(),
                                  event.data.value(QStringLiteral("input")).toObject());
        break;
    case EventType::ToolResult:
        m_transcript->addToolResult(event.data.value(QStringLiteral("tool_use_id")).toString(),
                                    event.data.value(QStringLiteral("content")).toString(),
                                    event.data.value(QStringLiteral("is_error")).toBool(),
                                    event.data.value(QStringLiteral("truncated")).toBool());
        break;
    case EventType::Error:
        m_transcript->addNotice(i18n("Error"), event.data.value(QStringLiteral("message")).toString(), true);
        break;
    default:
        break;
    }
    Q_EMIT eventRecorded(event);
}

void SessionView::showNextApproval()
{
    if (m_pendingApprovals.isEmpty()) {
        m_approvalCard->clearApproval();
        return;
    }
    m_approvalCard->setApproval(m_pendingApprovals.first());
}

void SessionView::updateHeader()
{
    // Status and project title are displayed in MainWindow's unified glass toolbar.
}

void SessionView::setTopInset(int px)
{
    m_transcript->setTopInset(px);
}

void SessionView::start()
{
    if (!m_session || m_session->state() != ClaudeSession::State::NotStarted)
        return;
    m_session->start();
    m_composer->setSessionState(m_session->state());
    updateHeader();
    Q_EMIT statusChanged(m_id);
}

void SessionView::stop()
{
    if (m_session)
        m_session->stop();
}

void SessionView::clearAndRestart()
{
    if (m_session)
        m_session->stop();
    m_transcript->clearTranscript();
    createSession();
    start();
}

void SessionView::sendPrompt(const QString &text)
{
    if (!m_session)
        return;
    m_session->sendPrompt(text);
}

void SessionView::requestUsage()
{
    if (!m_session) {
        Q_EMIT usageFailed(i18n("No active session."));
        return;
    }
    QString err;
    if (!m_session->requestUsage(&err))
        Q_EMIT usageFailed(err);
}

} // namespace licode::desktop
