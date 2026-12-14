// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudelaunch.h"
#include "claude/claudesession.h"
#include "diff/workspacesnapshot.h"
#include "events.h"

#include <QList>
#include <QTemporaryDir>
#include <QWidget>

#include <memory>

class QLabel;

namespace licode::desktop {

class ApprovalCard;
class ComposerWidget;
class TranscriptWidget;

// One in-memory desktop session bound to a project folder: owns its
// ClaudeSession, WorkspaceSnapshot diff baseline, transcript, approval card
// and composer.
class SessionView : public QWidget
{
    Q_OBJECT
public:
    explicit SessionView(int id, ClaudeLaunch launch, PermissionMode initialMode = PermissionMode::Manual,
                         const QString &displayName = {}, std::unique_ptr<QTemporaryDir> scratchDir = nullptr,
                         QWidget *parent = nullptr);
    ~SessionView() override;

    int sessionId() const { return m_id; }
    QString projectDir() const { return m_launch.project.launchDir; }
    QString projectName() const;
    QString statusSummary() const;
    ClaudeSession::State state() const;
    ClaudeSession *session() const { return m_session.get(); }
    WorkspaceSnapshot *snapshot() { return &m_snapshot; }
    const QList<Event> &events() const;

    TranscriptWidget *transcript() const { return m_transcript; }
    ApprovalCard *approvalCard() const { return m_approvalCard; }
    ComposerWidget *composer() const { return m_composer; }

    void start();
    void stop();
    void clearAndRestart();
    void sendPrompt(const QString &text);
    void requestUsage();
    void setTopInset(int px);

Q_SIGNALS:
    void statusChanged(int sessionId);
    void eventRecorded(const licode::Event &event);
    void usageReceived(const licode::ClaudeUsageReport &report);
    void usageFailed(const QString &message);
    void diffMayHaveChanged();

private:
    void createSession();
    void connectSessionSignals();
    void updateHeader();
    void showNextApproval();
    void onEventRecorded(const Event &event);

    int m_id = 0;
    ClaudeLaunch m_launch;
    QString m_displayName;
    std::unique_ptr<QTemporaryDir> m_scratchDir;
    PermissionMode m_mode = PermissionMode::Manual;
    QString m_model;
    std::optional<ReasoningEffort> m_effort;

    WorkspaceSnapshot m_snapshot;
    std::unique_ptr<ClaudeSession> m_session;
    QList<ClaudeApproval> m_pendingApprovals;

    QLabel *m_projectLabel = nullptr;
    QLabel *m_statusLabel = nullptr;
    TranscriptWidget *m_transcript = nullptr;
    ApprovalCard *m_approvalCard = nullptr;
    ComposerWidget *m_composer = nullptr;
};

} // namespace licode::desktop
