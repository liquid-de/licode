// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "screen.h"

#include "textwidth.h"

namespace licode::term {

namespace {
// Terminal rows a row of `w` columns takes at terminal width `width` after
// the terminal reflowed it.
int rowsFor(int w, int width)
{
    if (width <= 0)
        return 1;
    return qMax(1, (w + width - 1) / width);
}

constexpr char kSyncStart[] = "\x1b[?2026h";
constexpr char kSyncEnd[] = "\x1b[?2026l";
} // namespace

Screen::Screen(std::function<void(const QByteArray &)> writer, int width)
    : m_write(std::move(writer))
    , m_width(qMax(10, width))
    , m_drawnWidth(m_width)
{
}

void Screen::flush()
{
    if (!m_out.isEmpty()) {
        m_write(m_out);
        m_out.clear();
    }
}

void Screen::eraseLive()
{
    if (!m_drawn)
        return;
    // How far above the cursor the live area starts, at the current width:
    // terminals that reflow on resize re-wrap rows that no longer fit.
    int up = 0;
    for (int i = 0; i < m_drawnCursorRow && i < m_drawnWidths.size(); ++i)
        up += rowsFor(m_drawnWidths.at(i), m_width);
    if (m_drawnCursorRow < m_drawnWidths.size() && m_width < m_drawnWidth) {
        // The cursor's own row may have wrapped too.
        up += (m_live.cursorColumn) / qMax(1, m_width);
    }
    if (up > 0)
        m_out += "\x1b[" + QByteArray::number(up) + 'A';
    m_out += "\r\x1b[J";
    m_drawn = false;
}

void Screen::drawLive()
{
    m_drawnWidths.clear();
    for (qsizetype i = 0; i < m_live.rows.size(); ++i) {
        if (i > 0)
            m_out += "\r\n";
        m_out += m_live.rows.at(i).toUtf8();
        m_out += style::reset;
        m_drawnWidths << displayWidth(m_live.rows.at(i));
    }
    // Back to the cursor's place.
    const int last = int(m_live.rows.size()) - 1;
    const int up = last - m_live.cursorRow;
    if (up > 0)
        m_out += "\x1b[" + QByteArray::number(up) + 'A';
    m_out += '\r';
    if (m_live.cursorColumn > 0)
        m_out += "\x1b[" + QByteArray::number(m_live.cursorColumn) + 'C';
    m_drawnCursorRow = m_live.cursorRow;
    m_drawnWidth = m_width;
    m_drawn = true;
}

void Screen::setWidth(int width)
{
    // Nothing is drawn here: the live rows were laid out for the old width.
    // The next setLive() erases what was drawn, counting rows the terminal
    // re-wrapped, and draws rows laid out for the new width.
    m_width = qMax(10, width);
}

void Screen::setLive(const Live &live)
{
    m_out += kSyncStart;
    eraseLive();
    m_live = live;
    drawLive();
    m_out += kSyncEnd;
    flush();
}

void Screen::redraw()
{
    setLive(m_live);
}

void Screen::print(const QStringList &rows)
{
    if (rows.isEmpty())
        return;
    m_out += kSyncStart;
    eraseLive();
    for (const QString &r : rows) {
        m_out += r.toUtf8();
        m_out += style::reset;
        m_out += "\r\n";
    }
    drawLive();
    m_out += kSyncEnd;
    flush();
}

void Screen::printText(const QString &text, const char *sgr, const QString &firstPrefix, const QString &nextPrefix)
{
    const int prefixWidth = qMax(displayWidth(firstPrefix), displayWidth(nextPrefix));
    const int width = qMax(4, contentWidth() - prefixWidth);
    QStringList rows;
    bool first = true;
    for (const QString &line : sanitizeForTerminal(text).split(QLatin1Char('\n'))) {
        for (const QString &row : wrapLine(line, width)) {
            QString styled = first ? firstPrefix : nextPrefix;
            if (sgr)
                styled += QLatin1StringView(sgr);
            styled += row;
            rows << styled;
            first = false;
        }
    }
    print(rows);
}

void Screen::clearLive()
{
    eraseLive();
    flush();
    m_live = {};
}

void Screen::clearScreen()
{
    m_out += "\x1b[H\x1b[2J";
    m_drawn = false;
    drawLive();
    flush();
}

} // namespace licode::term
