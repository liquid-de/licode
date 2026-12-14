// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QString>
#include <QStringList>

namespace licode::term {

// The prompt's editable text: multi-line, moved over by grapheme cluster,
// with an in-memory history (never written to disk). No terminal I/O.
class LineEditor
{
public:
    QString text() const { return m_text; }
    int cursor() const { return m_cursor; } // UTF-16 index, always on a cluster boundary
    bool isEmpty() const { return m_text.isEmpty(); }
    void setText(const QString &text);      // cursor at the end

    void insert(const QString &text);       // '\r' and "\r\n" become '\n'
    void backspace();
    void deleteForward();
    void left();
    void right();
    void wordLeft();
    void wordRight();
    void lineStart();                       // start of the current line
    void lineEnd();
    // Moves to the line above or below, keeping the column. Returns false
    // on the first (last) line, where Up (Down) recalls history instead.
    bool lineUp();
    bool lineDown();
    void killToLineEnd();                   // Ctrl+K
    void killToLineStart();                 // Ctrl+U
    void killWordBack();                    // Ctrl+W
    void clear();

    // History: the draft being edited is kept while browsing.
    void historyPrevious();
    void historyNext();
    // Returns the text, clears the editor and adds the text to history.
    QString take();
    QStringList history() const { return m_history; }

    struct Layout {
        QStringList rows;   // plain text, each at most `width` columns, prefix included
        int cursorRow = 0;
        int cursorColumn = 0;
    };
    // Lays the text out under a prompt: `firstPrefix` before the first
    // line, `nextPrefix` before every other row (same width).
    Layout layout(const QString &firstPrefix, const QString &nextPrefix, int width) const;

private:
    int previousBoundary(int pos) const;
    int nextBoundary(int pos) const;
    int lineStartOf(int pos) const;
    int lineEndOf(int pos) const;
    int columnOf(int lineStart, int pos) const;
    int positionAtColumn(int lineStart, int lineEnd, int column) const;

    QString m_text;
    int m_cursor = 0;
    QStringList m_history;
    int m_historyIndex = -1; // -1: editing the draft
    QString m_draft;
};

} // namespace licode::term
