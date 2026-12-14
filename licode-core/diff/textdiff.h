// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace licode {

struct DiffLine {
    char kind = ' '; // ' ' context, '+' added, '-' removed
    QString text;
};

struct DiffHunk {
    int oldStart = 0, oldCount = 0, newStart = 0, newCount = 0; // 1-based starts, as in unified diffs
    QList<DiffLine> lines;
};

struct TextDiff {
    QList<DiffHunk> hunks;
    int added = 0;
    int removed = 0;
    // False when the files differ too much to compare line by line within
    // Licode's limits; hunks and counts are then empty and must not be shown
    // as figures.
    bool complete = true;
    bool oldMissingNewline = false;
    bool newMissingNewline = false;
};

// Splits text into lines without their terminators ("\n" or "\r\n").
QStringList splitTextLines(const QString &text, bool *missingFinalNewline = nullptr);

// Line diff (Myers) with `context` unchanged lines around each change.
TextDiff diffTexts(const QString &oldText, const QString &newText, int context = 3);
TextDiff diffLines(const QStringList &oldLines, const QStringList &newLines, int context = 3);

// Text, as opposed to binary: no NUL byte in the first 8000 bytes (Git's
// rule) and valid UTF-8.
bool looksLikeText(const QByteArray &bytes);

} // namespace licode
