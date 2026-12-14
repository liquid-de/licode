// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudesession.h"
#include "events.h"

#include <QHash>
#include <QScrollArea>

class QLabel;
class QPlainTextEdit;
class QVBoxLayout;

namespace licode::desktop {

// Scrollable transcript of cards for one in-memory session: user prompts,
// streaming assistant replies, collapsible tool call/result cards, approval
// outcomes, turn usage summaries, and system notices/errors.
class TranscriptWidget : public QScrollArea
{
    Q_OBJECT
public:
    explicit TranscriptWidget(QWidget *parent = nullptr);

    void setTopInset(int px);
    void clearTranscript();
    void addUserMessage(const QString &text);
    void appendAssistantDelta(const QString &delta);
    void addAssistantText(const QString &text);
    void addToolCall(const QString &toolUseId, const QString &name, const QJsonObject &input);
    void addToolResult(const QString &toolUseId, const QString &content, bool isError, bool truncated);
    void addApprovalOutcome(const QString &tool, const QString &decision, const QString &detail = {});
    void addTurnSummary(const ClaudeTurnOutcome &outcome);
    void addNotice(const QString &title, const QString &body, bool isError = false);

    // Count of rendered cards (for tests).
    int cardCount() const;

private:
    QWidget *createCard(const QString &header, const QString &badge, bool accentBorder, bool errorBorder);
    void appendCard(QWidget *card);
    void finishStreamingCard();
    void scrollToBottomLater();

    QWidget *m_container = nullptr;
    QVBoxLayout *m_layout = nullptr;

    QWidget *m_streamingCard = nullptr;
    QLabel *m_streamingLabel = nullptr;
    QString m_streamingText;

    struct ToolCardWidgets {
        QLabel *statusLabel = nullptr;
        QPlainTextEdit *outputEdit = nullptr;
        QWidget *detailsWidget = nullptr;
    };
    QHash<QString, ToolCardWidgets> m_toolCards;
    int m_cards = 0;
};

} // namespace licode::desktop
