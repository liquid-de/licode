// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "lineeditor.h"

#include "textwidth.h"

#include <QTextBoundaryFinder>

namespace licode::term {

namespace {
constexpr int kMaxHistory = 500;

bool isWordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_');
}
} // namespace

void LineEditor::setText(const QString &text)
{
    m_text = text;
    m_cursor = int(m_text.size());
}

int LineEditor::previousBoundary(int pos) const
{
    if (pos <= 0)
        return 0;
    QTextBoundaryFinder f(QTextBoundaryFinder::Grapheme, m_text);
    f.setPosition(pos);
    const qsizetype p = f.toPreviousBoundary();
    return p < 0 ? 0 : int(p);
}

int LineEditor::nextBoundary(int pos) const
{
    if (pos >= m_text.size())
        return int(m_text.size());
    QTextBoundaryFinder f(QTextBoundaryFinder::Grapheme, m_text);
    f.setPosition(pos);
    const qsizetype p = f.toNextBoundary();
    return p < 0 ? int(m_text.size()) : int(p);
}

int LineEditor::lineStartOf(int pos) const
{
    const qsizetype nl = pos > 0 ? m_text.lastIndexOf(QLatin1Char('\n'), pos - 1) : -1;
    return int(nl + 1);
}

int LineEditor::lineEndOf(int pos) const
{
    const qsizetype nl = m_text.indexOf(QLatin1Char('\n'), pos);
    return nl < 0 ? int(m_text.size()) : int(nl);
}

int LineEditor::columnOf(int lineStart, int pos) const
{
    return displayWidth(QStringView(m_text).mid(lineStart, pos - lineStart));
}

int LineEditor::positionAtColumn(int lineStart, int lineEnd, int column) const
{
    int pos = lineStart, col = 0;
    while (pos < lineEnd) {
        const int next = nextBoundary(pos);
        const int w = clusterWidth(QStringView(m_text).mid(pos, next - pos));
        if (col + w > column)
            break;
        col += w;
        pos = next;
    }
    return pos;
}

void LineEditor::insert(const QString &input)
{
    QString text = input;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    m_text.insert(m_cursor, text);
    m_cursor += int(text.size());
    m_historyIndex = -1;
}

void LineEditor::backspace()
{
    const int prev = previousBoundary(m_cursor);
    m_text.remove(prev, m_cursor - prev);
    m_cursor = prev;
}

void LineEditor::deleteForward()
{
    const int next = nextBoundary(m_cursor);
    m_text.remove(m_cursor, next - m_cursor);
}

void LineEditor::left()
{
    m_cursor = previousBoundary(m_cursor);
}

void LineEditor::right()
{
    m_cursor = nextBoundary(m_cursor);
}

void LineEditor::wordLeft()
{
    int p = m_cursor;
    while (p > 0 && !isWordChar(m_text.at(p - 1)))
        p = previousBoundary(p);
    while (p > 0 && isWordChar(m_text.at(p - 1)))
        p = previousBoundary(p);
    m_cursor = p;
}

void LineEditor::wordRight()
{
    int p = m_cursor;
    const int n = int(m_text.size());
    while (p < n && !isWordChar(m_text.at(p)))
        p = nextBoundary(p);
    while (p < n && isWordChar(m_text.at(p)))
        p = nextBoundary(p);
    m_cursor = p;
}

void LineEditor::lineStart()
{
    m_cursor = lineStartOf(m_cursor);
}

void LineEditor::lineEnd()
{
    m_cursor = lineEndOf(m_cursor);
}

bool LineEditor::lineUp()
{
    const int start = lineStartOf(m_cursor);
    if (start == 0)
        return false;
    const int col = columnOf(start, m_cursor);
    const int prevStart = lineStartOf(start - 1);
    m_cursor = positionAtColumn(prevStart, start - 1, col);
    return true;
}

bool LineEditor::lineDown()
{
    const int end = lineEndOf(m_cursor);
    if (end >= m_text.size())
        return false;
    const int col = columnOf(lineStartOf(m_cursor), m_cursor);
    const int nextStart = end + 1;
    m_cursor = positionAtColumn(nextStart, lineEndOf(nextStart), col);
    return true;
}

void LineEditor::killToLineEnd()
{
    const int end = lineEndOf(m_cursor);
    if (end == m_cursor && end < m_text.size())
        m_text.remove(m_cursor, 1); // at a line end: join with the next line
    else
        m_text.remove(m_cursor, end - m_cursor);
}

void LineEditor::killToLineStart()
{
    const int start = lineStartOf(m_cursor);
    m_text.remove(start, m_cursor - start);
    m_cursor = start;
}

void LineEditor::killWordBack()
{
    const int end = m_cursor;
    wordLeft();
    m_text.remove(m_cursor, end - m_cursor);
}

void LineEditor::clear()
{
    m_text.clear();
    m_cursor = 0;
    m_historyIndex = -1;
}

void LineEditor::historyPrevious()
{
    if (m_history.isEmpty())
        return;
    if (m_historyIndex == -1) {
        m_draft = m_text;
        m_historyIndex = int(m_history.size()) - 1;
    } else if (m_historyIndex > 0) {
        --m_historyIndex;
    } else {
        return;
    }
    m_text = m_history.at(m_historyIndex);
    m_cursor = int(m_text.size());
}

void LineEditor::historyNext()
{
    if (m_historyIndex == -1)
        return;
    if (m_historyIndex + 1 < m_history.size()) {
        ++m_historyIndex;
        m_text = m_history.at(m_historyIndex);
    } else {
        m_historyIndex = -1;
        m_text = m_draft;
    }
    m_cursor = int(m_text.size());
}

QString LineEditor::take()
{
    const QString text = m_text;
    if (!text.trimmed().isEmpty() && (m_history.isEmpty() || m_history.constLast() != text)) {
        m_history << text;
        if (m_history.size() > kMaxHistory)
            m_history.removeFirst();
    }
    clear();
    m_draft.clear();
    return text;
}

LineEditor::Layout LineEditor::layout(const QString &firstPrefix, const QString &nextPrefix, int width) const
{
    Layout out;
    const int prefixWidth = displayWidth(firstPrefix);
    width = qMax(prefixWidth + 2, width);
    QString row = firstPrefix;
    int col = prefixWidth;
    bool cursorPlaced = false;
    int pos = 0;
    const int n = int(m_text.size());
    auto newRow = [&] {
        out.rows << row;
        row = nextPrefix;
        col = prefixWidth;
    };
    while (pos < n) {
        if (pos == m_cursor && !cursorPlaced) {
            cursorPlaced = true;
            out.cursorRow = int(out.rows.size());
            out.cursorColumn = col;
        }
        if (m_text.at(pos) == QLatin1Char('\n')) {
            newRow();
            ++pos;
            continue;
        }
        const int next = nextBoundary(pos);
        const QStringView g = QStringView(m_text).mid(pos, next - pos);
        // A tab shows as one space; other control characters as symbols.
        const QString shown = g == QLatin1String("\t") ? QStringLiteral(" ") : sanitizeForTerminal(g.toString());
        const int w = displayWidth(shown);
        if (col + w > width) {
            newRow();
            if (pos == m_cursor) {
                out.cursorRow = int(out.rows.size());
                out.cursorColumn = col;
            }
        }
        row += shown;
        col += w;
        pos = next;
    }
    if (!cursorPlaced) {
        if (col >= width) {
            newRow();
        }
        out.cursorRow = int(out.rows.size());
        out.cursorColumn = col;
    }
    out.rows << row;
    return out;
}

} // namespace licode::term
