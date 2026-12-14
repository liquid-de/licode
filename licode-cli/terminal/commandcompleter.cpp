// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "commandcompleter.h"

#include "screen.h"
#include "textwidth.h"

namespace licode::term {

namespace {

QString sgr(const char *s)
{
    return QString::fromLatin1(s);
}

} // namespace

void CommandCompleter::setCommands(QList<CommandSpec> commands)
{
    m_commands = std::move(commands);
}

QList<CompletionItem> CommandCompleter::filterPrefix(const QString &base, const QString &prefix,
                                                     const QList<CompletionItem> &candidates)
{
    QList<CompletionItem> out;
    for (CompletionItem item : candidates) {
        if (item.label.startsWith(prefix, Qt::CaseInsensitive)) {
            item.text = base + item.label;
            out << std::move(item);
        }
    }
    return out;
}

QList<CompletionItem> CommandCompleter::compute(const QString &text, int cursor) const
{
    if (text.isEmpty() || !text.startsWith(QLatin1Char('/')) || text.startsWith(QLatin1String("//"))
        || text.contains(QLatin1Char('\n')) || cursor != text.size())
        return {};

    const qsizetype sp = text.indexOf(QLatin1Char(' '));
    if (sp < 0) {
        QList<CompletionItem> out;
        for (const CommandSpec &cmd : m_commands) {
            if (cmd.name.startsWith(text, Qt::CaseInsensitive))
                out << CompletionItem{cmd.name, cmd.name, cmd.description, cmd.takesArguments, false};
        }
        return out;
    }

    const QString cmdName = text.left(sp);
    const QString rest = text.mid(sp + 1);
    for (const CommandSpec &cmd : m_commands) {
        if (cmd.name == cmdName && cmd.completeArgs)
            return cmd.completeArgs(rest);
    }
    return {};
}

QString CommandCompleter::longestCommonPrefix(const QList<CompletionItem> &items)
{
    if (items.isEmpty())
        return {};
    QString prefix = items.first().text;
    for (qsizetype i = 1; i < items.size() && !prefix.isEmpty(); ++i) {
        const QString &other = items.at(i).text;
        qsizetype n = 0;
        const qsizetype limit = qMin(prefix.size(), other.size());
        while (n < limit && prefix.at(n) == other.at(n))
            ++n;
        prefix.truncate(n);
    }
    return prefix;
}

void CommandCompleter::update(const QString &text, int cursor)
{
    const bool textChanged = text != m_lastText;
    if (textChanged) {
        m_dismissed = false;
        m_navigated = false;
        m_selected = 0;
        m_lastText = text;
    }
    if (m_dismissed) {
        m_open = false;
        m_items.clear();
        m_selected = 0;
        m_navigated = false;
        return;
    }

    const QString previousChoice = (!textChanged && m_selected >= 0 && m_selected < m_items.size())
        ? m_items.at(m_selected).text
        : QString();

    m_items = compute(text, cursor);
    if (m_items.isEmpty()) {
        m_open = false;
        m_selected = 0;
        m_navigated = false;
        return;
    }

    m_open = true;
    if (!previousChoice.isEmpty()) {
        int restored = -1;
        for (int i = 0; i < m_items.size(); ++i) {
            if (m_items.at(i).text == previousChoice) {
                restored = i;
                break;
            }
        }
        if (restored >= 0) {
            m_selected = restored;
            return;
        }
    }
    if (m_selected < 0 || m_selected >= m_items.size())
        m_selected = 0;
}

void CommandCompleter::dismiss(const QString &text)
{
    m_open = false;
    m_dismissed = true;
    m_navigated = false;
    m_selected = 0;
    m_items.clear();
    m_lastText = text;
}

void CommandCompleter::selectNext()
{
    if (m_items.isEmpty())
        return;
    m_selected = (m_selected + 1) % int(m_items.size());
    m_navigated = true;
}

void CommandCompleter::selectPrevious()
{
    if (m_items.isEmpty())
        return;
    m_selected = (m_selected - 1 + int(m_items.size())) % int(m_items.size());
    m_navigated = true;
}

CommandCompleter::Action CommandCompleter::onTab(const QString &text, int cursor)
{
    if (!isOpen()) {
        m_dismissed = false;
        m_lastText = text;
        m_items = compute(text, cursor);
        if (m_items.isEmpty()) {
            m_open = false;
            return {};
        }
        m_open = true;
        m_selected = 0;
        m_navigated = false;
    }

    if (m_items.size() > 1 && !m_navigated) {
        const QString lcp = longestCommonPrefix(m_items);
        if (lcp.size() > text.size() && lcp.startsWith(text, Qt::CaseInsensitive))
            return {true, true, lcp, false};
    }

    const CompletionItem &item = m_items.at(m_selected);
    QString replacement = item.text + (item.addSpaceOnTab ? QStringLiteral(" ") : QString());
    if (replacement == text && m_items.size() > 1) {
        selectNext();
        const CompletionItem &next = m_items.at(m_selected);
        replacement = next.text + (next.addSpaceOnTab ? QStringLiteral(" ") : QString());
    }
    return {true, true, replacement, false};
}

CommandCompleter::Action CommandCompleter::onEnter(const QString &text, int cursor)
{
    if (!isOpen() || cursor != text.size())
        return {};
    const CompletionItem &item = m_items.at(m_selected);
    if (m_navigated)
        return {true, true, item.text, true};
    if (!text.endsWith(QLatin1Char(' ')) && item.text != text)
        return {true, true, item.text, true};
    return {};
}

QStringList CommandCompleter::render(int width, int maxRows) const
{
    if (!isOpen() || width < 8)
        return {};

    const int count = int(m_items.size());
    const int visible = qMin(count, qMax(1, maxRows));
    int start = 0;
    if (m_selected >= visible)
        start = m_selected - visible + 1;
    if (start + visible > count)
        start = count - visible;

    const int markerWidth = 4; // "  ▸ " or "    "
    int labelWidth = 0;
    for (int i = start; i < start + visible; ++i)
        labelWidth = qMax(labelWidth, displayWidth(sanitizeForTerminal(m_items.at(i).label)));
    const int maxLabelWidth = qMax(4, width - markerWidth);
    const bool showDesc = width >= markerWidth + 12;
    if (showDesc)
        labelWidth = qMin(labelWidth, qMax(6, (width - markerWidth) / 2));
    else
        labelWidth = qMin(labelWidth, maxLabelWidth);

    QStringList rows;
    for (int i = start; i < start + visible; ++i) {
        const CompletionItem &item = m_items.at(i);
        const bool selected = i == m_selected;
        const QString label = elide(sanitizeForTerminal(item.label), labelWidth);
        const int pad = qMax(0, labelWidth - displayWidth(label));
        const int descWidth = width - markerWidth - labelWidth - 2;

        QString row;
        const bool isCommand = item.label.startsWith(QLatin1Char('/'));
        if (selected) {
            row = sgr(style::cyan) + sgr(style::bold) + QStringLiteral("  ▸ ")
                + (isCommand ? sgr(style::magenta) : QString()) + label + sgr(style::reset);
        } else {
            const QString labelStyle = item.dim ? sgr(style::dim) : (isCommand ? sgr(style::magenta) : QString());
            row = QStringLiteral("    ") + labelStyle + label + sgr(style::reset);
        }
        if (showDesc && descWidth >= 4 && !item.description.isEmpty()) {
            const QString desc = elide(sanitizeForTerminal(item.description), descWidth);
            row += QString(pad + 2, QLatin1Char(' ')) + sgr(style::dim) + desc;
        }
        rows << row;
    }

    if (count > visible) {
        const QString footer = elide(QStringLiteral("    %1/%2 · ↑↓ select, Tab complete, Esc close")
                                         .arg(m_selected + 1)
                                         .arg(count),
                                     width);
        rows << sgr(style::dim) + footer;
    }
    return rows;
}

CommandCompleter::CommandMatch CommandCompleter::classifyCommand(const QString &token) const
{
    if (token.isEmpty() || !token.startsWith(QLatin1Char('/')) || token.startsWith(QLatin1String("//")))
        return CommandMatch::None;
    for (const CommandSpec &cmd : m_commands) {
        if (cmd.name == token)
            return CommandMatch::Exact;
    }
    for (const CommandSpec &cmd : m_commands) {
        if (cmd.name.startsWith(token, Qt::CaseInsensitive))
            return CommandMatch::Prefix;
    }
    return CommandMatch::Unknown;
}

QString CommandCompleter::styleInputRow(const QString &rowBody) const
{
    if (rowBody.isEmpty() || !rowBody.startsWith(QLatin1Char('/')) || rowBody.startsWith(QLatin1String("//")))
        return rowBody;
    const qsizetype sp = rowBody.indexOf(QLatin1Char(' '));
    const QString cmd = sp < 0 ? rowBody : rowBody.left(sp);
    const QString rest = sp < 0 ? QString() : rowBody.mid(sp);
    const CommandMatch match = classifyCommand(cmd);
    const bool valid = sp < 0 ? (match == CommandMatch::Exact || match == CommandMatch::Prefix)
                              : (match == CommandMatch::Exact);
    if (valid)
        return sgr(style::magenta) + sgr(style::bold) + cmd + sgr(style::reset) + rest;
    return sgr(style::red) + cmd + sgr(style::reset) + rest;
}

} // namespace licode::term
