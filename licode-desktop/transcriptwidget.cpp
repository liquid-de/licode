// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "transcriptwidget.h"

#include <KLocalizedString>

#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace licode::desktop {

TranscriptWidget::TranscriptWidget(QWidget *parent)
    : QScrollArea(parent)
{
    setObjectName(QStringLiteral("LicodeTranscript"));
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    viewport()->setAutoFillBackground(false);
    viewport()->setAttribute(Qt::WA_TranslucentBackground);

    m_container = new QWidget(this);
    m_container->setObjectName(QStringLiteral("LicodeTranscriptContainer"));
    auto *outer = new QHBoxLayout(m_container);
    outer->setContentsMargins(24, 16, 24, 16);
    outer->addStretch(1);

    auto *column = new QWidget(m_container);
    column->setAttribute(Qt::WA_TranslucentBackground);
    column->setMaximumWidth(780);
    column->setMinimumWidth(360);
    column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    m_layout = new QVBoxLayout(column);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(14);
    m_layout->addStretch(1);

    outer->addWidget(column, 10);
    outer->addStretch(1);

    setWidget(m_container);
}

void TranscriptWidget::setTopInset(int px)
{
    if (auto *outer = qobject_cast<QHBoxLayout *>(m_container->layout()))
        outer->setContentsMargins(24, px + 18, 24, 16);
}

void TranscriptWidget::clearTranscript()
{
    finishStreamingCard();
    m_toolCards.clear();
    m_cards = 0;
    while (m_layout->count() > 1) {
        QLayoutItem *item = m_layout->takeAt(0);
        if (item->widget())
            item->widget()->deleteLater();
        delete item;
    }
}

QWidget *TranscriptWidget::createCard(const QString &header, const QString &badge, bool accentBorder, bool errorBorder)
{
    auto *card = new QFrame(m_container);
    card->setFrameShape(QFrame::StyledPanel);
    card->setFrameShadow(QFrame::Plain);

    if (errorBorder)
        card->setProperty("licodeCardRole", QStringLiteral("error"));
    else if (accentBorder)
        card->setProperty("licodeCardRole", QStringLiteral("user"));
    else
        card->setProperty("licodeCardRole", QStringLiteral("default"));

    auto *vbox = new QVBoxLayout(card);
    vbox->setContentsMargins(12, 10, 12, 10);
    vbox->setSpacing(6);

    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(8);
    auto *title = new QLabel(header, card);
    QFont f = title->font();
    f.setBold(true);
    title->setFont(f);
    headerRow->addWidget(title);

    if (!badge.isEmpty()) {
        auto *badgeLabel = new QLabel(badge, card);
        badgeLabel->setForegroundRole(QPalette::PlaceholderText);
        headerRow->addWidget(badgeLabel);
    }
    headerRow->addStretch(1);
    vbox->addLayout(headerRow);

    return card;
}

void TranscriptWidget::appendCard(QWidget *card)
{
    m_layout->insertWidget(m_layout->count() - 1, card);
    ++m_cards;
    scrollToBottomLater();
}

void TranscriptWidget::finishStreamingCard()
{
    m_streamingCard = nullptr;
    m_streamingLabel = nullptr;
    m_streamingText.clear();
}

void TranscriptWidget::scrollToBottomLater()
{
    QTimer::singleShot(0, this, [this]() {
        if (QScrollBar *bar = verticalScrollBar())
            bar->setValue(bar->maximum());
    });
}

void TranscriptWidget::addUserMessage(const QString &text)
{
    finishStreamingCard();
    auto *row = new QWidget(m_container);
    row->setAttribute(Qt::WA_TranslucentBackground);
    auto *hbox = new QHBoxLayout(row);
    hbox->setContentsMargins(0, 4, 0, 4);
    hbox->addStretch(1);

    auto *bubble = new QFrame(row);
    bubble->setProperty("licodeCardRole", QStringLiteral("user"));
    auto *bl = new QVBoxLayout(bubble);
    bl->setContentsMargins(16, 10, 16, 10);

    auto *label = new QLabel(text, bubble);
    label->setWordWrap(true);
    label->setMaximumWidth(560);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    label->setTextFormat(Qt::PlainText);
    bl->addWidget(label);

    hbox->addWidget(bubble);
    appendCard(row);
}

void TranscriptWidget::appendAssistantDelta(const QString &delta)
{
    if (delta.isEmpty())
        return;
    if (!m_streamingCard) {
        auto *card = new QFrame(m_container);
        card->setProperty("licodeCardRole", QStringLiteral("assistant"));
        auto *vbox = new QVBoxLayout(card);
        vbox->setContentsMargins(4, 4, 4, 4);
        vbox->setSpacing(4);
        m_streamingCard = card;
        m_streamingLabel = new QLabel(m_streamingCard);
        m_streamingLabel->setWordWrap(true);
        m_streamingLabel->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        m_streamingLabel->setTextFormat(Qt::PlainText);
        vbox->addWidget(m_streamingLabel);
        appendCard(m_streamingCard);
    }
    m_streamingText += delta;
    m_streamingLabel->setText(m_streamingText);
    scrollToBottomLater();
}

void TranscriptWidget::addAssistantText(const QString &text)
{
    if (m_streamingCard) {
        if (!text.isEmpty()) {
            m_streamingText = text;
            m_streamingLabel->setText(m_streamingText);
        }
        finishStreamingCard();
        scrollToBottomLater();
        return;
    }

    if (text.isEmpty())
        return;
    auto *card = new QFrame(m_container);
    card->setProperty("licodeCardRole", QStringLiteral("assistant"));
    auto *vbox = new QVBoxLayout(card);
    vbox->setContentsMargins(4, 4, 4, 4);
    auto *label = new QLabel(text, card);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    label->setTextFormat(Qt::PlainText);
    vbox->addWidget(label);
    appendCard(card);
}

void TranscriptWidget::addToolCall(const QString &toolUseId, const QString &name, const QJsonObject &input)
{
    finishStreamingCard();
    auto *card = new QFrame(m_container);
    card->setProperty("licodeCardRole", QStringLiteral("tool"));
    auto *vbox = new QVBoxLayout(card);
    vbox->setContentsMargins(4, 2, 4, 2);
    vbox->setSpacing(6);

    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(8);

    auto *dot = new QLabel(QStringLiteral("●"), card);
    dot->setStyleSheet(QStringLiteral("color: #7ee787; font-size: 9pt; background: transparent;"));
    headerRow->addWidget(dot);

    auto *title = new QLabel(name, card);
    title->setObjectName(QStringLiteral("LicodeSecondaryText"));
    headerRow->addWidget(title);

    auto *status = new QLabel(i18n("running…"), card);
    status->setObjectName(QStringLiteral("LicodeSecondaryText"));
    headerRow->addWidget(status);

    headerRow->addStretch(1);

    auto *toggle = new QToolButton(card);
    toggle->setText(i18n("Details"));
    toggle->setCheckable(true);
    toggle->setChecked(false);
    toggle->setAutoRaise(true);
    headerRow->addWidget(toggle);

    vbox->addLayout(headerRow);

    auto *details = new QWidget(card);
    details->setVisible(false);
    auto *detailsLayout = new QVBoxLayout(details);
    detailsLayout->setContentsMargins(18, 4, 0, 4);
    detailsLayout->setSpacing(6);

    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (!input.isEmpty()) {
        auto *inEdit = new QPlainTextEdit(details);
        inEdit->setObjectName(QStringLiteral("LicodeMonoView"));
        inEdit->setReadOnly(true);
        inEdit->setFont(mono);
        inEdit->setPlainText(QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Indented)).trimmed());
        inEdit->setMaximumHeight(150);
        detailsLayout->addWidget(inEdit);
    }

    auto *outEdit = new QPlainTextEdit(details);
    outEdit->setObjectName(QStringLiteral("LicodeMonoView"));
    outEdit->setReadOnly(true);
    outEdit->setFont(mono);
    outEdit->setMaximumHeight(180);
    outEdit->setVisible(false);
    detailsLayout->addWidget(outEdit);

    vbox->addWidget(details);

    connect(toggle, &QToolButton::toggled, details, &QWidget::setVisible);

    if (!toolUseId.isEmpty()) {
        m_toolCards.insert(toolUseId, {status, outEdit, details});
    }
    appendCard(card);
}

void TranscriptWidget::addToolResult(const QString &toolUseId, const QString &content, bool isError, bool truncated)
{
    QString statusText = isError ? i18n("failed") : i18n("completed");
    if (truncated)
        statusText += i18n(" (truncated)");

    auto it = m_toolCards.find(toolUseId);
    if (it != m_toolCards.end()) {
        it->statusLabel->setText(statusText);
        if (!content.isEmpty()) {
            it->outputEdit->setPlainText(content);
            it->outputEdit->setVisible(true);
        }
        return;
    }

    QWidget *card = createCard(i18n("Tool result"), statusText, false, isError);
    if (!content.isEmpty()) {
        auto *edit = new QPlainTextEdit(card);
        edit->setReadOnly(true);
        edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        edit->setPlainText(content);
        edit->setMaximumHeight(180);
        static_cast<QVBoxLayout *>(card->layout())->addWidget(edit);
    }
    appendCard(card);
}

void TranscriptWidget::addApprovalOutcome(const QString &tool, const QString &decision, const QString &detail)
{
    finishStreamingCard();
    QString body = detail.isEmpty() ? i18n("%1: %2", tool, decision) : i18n("%1: %2 (%3)", tool, decision, detail);
    QWidget *card = createCard(i18n("Approval"), decision, false, false);
    auto *label = new QLabel(body, card);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    static_cast<QVBoxLayout *>(card->layout())->addWidget(label);
    appendCard(card);
}

void TranscriptWidget::addTurnSummary(const ClaudeTurnOutcome &outcome)
{
    finishStreamingCard();
    QStringList parts;
    if (outcome.status == QLatin1String("interrupted"))
        parts << i18n("Turn interrupted");
    else if (outcome.status == QLatin1String("error"))
        parts << i18n("Turn failed: %1", outcome.errorMessage.isEmpty() ? outcome.errorKind : outcome.errorMessage);
    else
        parts << i18n("Turn completed");

    if (outcome.denials > 0)
        parts << i18np("%1 denial", "%1 denials", outcome.denials);

    const qint64 inTok = outcome.usage.value(QStringLiteral("input_tokens")).toInteger();
    const qint64 outTok = outcome.usage.value(QStringLiteral("output_tokens")).toInteger();
    if (inTok > 0 || outTok > 0)
        parts << i18n("%1 in / %2 out tokens", inTok, outTok);

    if (outcome.usage.contains(QStringLiteral("total_cost_usd"))) {
        const double cost = outcome.usage.value(QStringLiteral("total_cost_usd")).toDouble();
        parts << i18n("$%1 (estimated by Claude Code)", QString::number(cost, 'f', 4));
    }

    auto *label = new QLabel(parts.join(QStringLiteral(" · ")), m_container);
    label->setWordWrap(true);
    label->setForegroundRole(outcome.status == QLatin1String("error") ? QPalette::Text : QPalette::PlaceholderText);
    label->setTextFormat(Qt::PlainText);
    appendCard(label);
}

void TranscriptWidget::addNotice(const QString &title, const QString &body, bool isError)
{
    finishStreamingCard();
    QWidget *card = createCard(title, {}, false, isError);
    auto *label = new QLabel(body, card);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    label->setTextFormat(Qt::PlainText);
    static_cast<QVBoxLayout *>(card->layout())->addWidget(label);
    appendCard(card);
}

int TranscriptWidget::cardCount() const
{
    return m_cards;
}

} // namespace licode::desktop
