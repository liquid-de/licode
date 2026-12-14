// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QString>
#include <QStringList>
#include <QStringView>

namespace licode::term {

// Terminal columns one code point takes: 0 for combining marks and format
// characters, 2 for East Asian wide and full-width characters and emoji
// shown as pictures, 1 otherwise. A fixed table, independent of the locale.
int codePointWidth(char32_t cp);

// Columns of one grapheme cluster (what the cursor moves over): the width
// of its base character, or 2 for emoji sequences (VS16, ZWJ, flags).
int clusterWidth(QStringView cluster);

// Grapheme clusters of `text` (Unicode extended grapheme clusters).
QStringList graphemes(QStringView text);

// Display width of plain text, or of text that holds Licode's own SGR
// styling (ESC '[' ... 'm'), which takes no columns.
int displayWidth(QStringView text);

// Wraps one line of plain text (no '\n') into rows of at most `width`
// columns, breaking after a space where one is in the row, otherwise
// between grapheme clusters. Never splits a cluster or a wide character.
// An empty line gives one empty row.
QStringList wrapLine(const QString &line, int width);

// Makes runtime-supplied text safe to write to a terminal: ESC and other
// C0/C1 control characters (except '\n') become visible symbols, so model
// or tool output cannot move the cursor, change modes or set the title.
// Tabs become spaces up to the next multiple of 4 columns per line.
QString sanitizeForTerminal(const QString &text);

// Shortens plain text to `width` columns, ending with "…" when cut.
QString elide(const QString &text, int width);

} // namespace licode::term
