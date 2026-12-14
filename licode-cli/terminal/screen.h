// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <functional>

namespace licode::term {

// SGR styles for Licode's own output.
namespace style {
inline constexpr const char *reset = "\x1b[0m";
inline constexpr const char *bold = "\x1b[1m";
inline constexpr const char *dim = "\x1b[2m";
inline constexpr const char *inverse = "\x1b[7m";
inline constexpr const char *red = "\x1b[31m";
inline constexpr const char *green = "\x1b[32m";
inline constexpr const char *yellow = "\x1b[33m";
inline constexpr const char *blue = "\x1b[34m";
inline constexpr const char *magenta = "\x1b[35m";
inline constexpr const char *cyan = "\x1b[36m";
} // namespace style

// A line-oriented screen: finished output goes into the terminal's normal
// scrollback, and a small live area at the bottom (approval card, prompt,
// status line) is redrawn in place below it. Nothing ever moves above the
// live area, so the terminal keeps the whole conversation in scrollback.
class Screen
{
public:
    struct Live {
        QStringList rows;      // styled rows, each narrower than the terminal
        int cursorRow = 0;
        int cursorColumn = 0;
    };

    explicit Screen(std::function<void(const QByteArray &)> writer, int width = 80);

    int width() const { return m_width; }
    // Usable columns for a row: one less than the terminal, so a full row
    // never leaves the cursor in the terminal's pending-wrap state.
    int contentWidth() const { return qMax(10, m_width - 1); }
    void setWidth(int width); // after SIGWINCH; follow with setLive() at the new width

    void setLive(const Live &live); // redraws the live area
    // Writes rows (styled, each at most contentWidth() columns) above the
    // live area, into scrollback.
    void print(const QStringList &rows);
    // Wraps plain text (may contain '\n'), styles every row, prefixes the
    // first row with `firstPrefix` and the rest with `nextPrefix`.
    void printText(const QString &text, const char *sgr = nullptr, const QString &firstPrefix = {},
                   const QString &nextPrefix = {});
    void redraw();
    // Clears the live area and leaves the cursor at the start of its first
    // row (on exit).
    void clearLive();
    void clearScreen(); // Ctrl+L

private:
    void eraseLive();
    void drawLive();
    void flush();

    std::function<void(const QByteArray &)> m_write;
    int m_width;
    Live m_live;
    // What is on screen: the rows' widths and where the cursor was left.
    QList<int> m_drawnWidths;
    int m_drawnCursorRow = 0;   // in terminal rows from the live area's top
    int m_drawnWidth = 80;
    bool m_drawn = false;
    QByteArray m_out;
};

} // namespace licode::term
