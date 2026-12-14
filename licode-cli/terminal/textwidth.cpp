// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "textwidth.h"

#include <QChar>
#include <QTextBoundaryFinder>

#include <algorithm>
#include <array>
#include <utility>

namespace licode::term {

namespace {

// East Asian Wide (W) and Fullwidth (F) ranges, plus emoji with default
// emoji presentation (Unicode 15). Sorted, non-overlapping.
constexpr std::pair<char32_t, char32_t> kWide[] = {
    {0x1100, 0x115F},   {0x231A, 0x231B},   {0x2329, 0x232A},   {0x23E9, 0x23EC},   {0x23F0, 0x23F0},
    {0x23F3, 0x23F3},   {0x25FD, 0x25FE},   {0x2614, 0x2615},   {0x2648, 0x2653},   {0x267F, 0x267F},
    {0x2693, 0x2693},   {0x26A1, 0x26A1},   {0x26AA, 0x26AB},   {0x26BD, 0x26BE},   {0x26C4, 0x26C5},
    {0x26CE, 0x26CE},   {0x26D4, 0x26D4},   {0x26EA, 0x26EA},   {0x26F2, 0x26F3},   {0x26F5, 0x26F5},
    {0x26FA, 0x26FA},   {0x26FD, 0x26FD},   {0x2705, 0x2705},   {0x270A, 0x270B},   {0x2728, 0x2728},
    {0x274C, 0x274C},   {0x274E, 0x274E},   {0x2753, 0x2755},   {0x2757, 0x2757},   {0x2795, 0x2797},
    {0x27B0, 0x27B0},   {0x27BF, 0x27BF},   {0x2B1B, 0x2B1C},   {0x2B50, 0x2B50},   {0x2B55, 0x2B55},
    {0x2E80, 0x303E},   {0x3041, 0x33FF},   {0x3400, 0x4DBF},   {0x4E00, 0x9FFF},   {0xA000, 0xA4CF},
    {0xA960, 0xA97F},   {0xAC00, 0xD7A3},   {0xF900, 0xFAFF},   {0xFE10, 0xFE19},   {0xFE30, 0xFE6F},
    {0xFF00, 0xFF60},   {0xFFE0, 0xFFE6},   {0x16FE0, 0x16FE4}, {0x17000, 0x18CFF}, {0x1B000, 0x1B2FF},
    {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF}, {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A}, {0x1F200, 0x1F202},
    {0x1F210, 0x1F23B}, {0x1F240, 0x1F248}, {0x1F250, 0x1F251}, {0x1F260, 0x1F265}, {0x1F300, 0x1F320},
    {0x1F32D, 0x1F335}, {0x1F337, 0x1F37C}, {0x1F37E, 0x1F393}, {0x1F3A0, 0x1F3CA}, {0x1F3CF, 0x1F3D3},
    {0x1F3E0, 0x1F3F0}, {0x1F3F4, 0x1F3F4}, {0x1F3F8, 0x1F43E}, {0x1F440, 0x1F440}, {0x1F442, 0x1F4FC},
    {0x1F4FF, 0x1F53D}, {0x1F54B, 0x1F54E}, {0x1F550, 0x1F567}, {0x1F57A, 0x1F57A}, {0x1F595, 0x1F596},
    {0x1F5A4, 0x1F5A4}, {0x1F5FB, 0x1F64F}, {0x1F680, 0x1F6C5}, {0x1F6CC, 0x1F6CC}, {0x1F6D0, 0x1F6D2},
    {0x1F6D5, 0x1F6D7}, {0x1F6DC, 0x1F6DF}, {0x1F6EB, 0x1F6EC}, {0x1F6F4, 0x1F6FC}, {0x1F7E0, 0x1F7EB},
    {0x1F7F0, 0x1F7F0}, {0x1F90C, 0x1F93A}, {0x1F93C, 0x1F945}, {0x1F947, 0x1F9FF}, {0x1FA70, 0x1FAFF},
    {0x20000, 0x2FFFD}, {0x30000, 0x3FFFD},
};

bool isWide(char32_t cp)
{
    const auto *end = std::end(kWide);
    const auto *it = std::upper_bound(std::begin(kWide), end, cp,
                                      [](char32_t v, const std::pair<char32_t, char32_t> &r) { return v < r.first; });
    if (it == std::begin(kWide))
        return false;
    --it;
    return cp >= it->first && cp <= it->second;
}

QList<char32_t> codePoints(QStringView s)
{
    QList<char32_t> out;
    for (qsizetype i = 0; i < s.size(); ++i) {
        char32_t c = s.at(i).unicode();
        if (QChar::isHighSurrogate(c) && i + 1 < s.size() && s.at(i + 1).isLowSurrogate()) {
            c = QChar::surrogateToUcs4(s.at(i), s.at(i + 1));
            ++i;
        }
        out << c;
    }
    return out;
}

} // namespace

int codePointWidth(char32_t cp)
{
    if (cp == 0)
        return 0;
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0))
        return 0; // control characters print nothing (they are sanitized away)
    if (cp >= 0x1160 && cp <= 0x11FF)
        return 0; // Hangul medial vowels and final consonants join the syllable
    if (cp == 0x200B)
        return 0;
    switch (QChar::category(cp)) {
    case QChar::Mark_NonSpacing:
    case QChar::Mark_Enclosing:
    case QChar::Other_Format:
        return 0;
    default:
        break;
    }
    return isWide(cp) ? 2 : 1;
}

int clusterWidth(QStringView cluster)
{
    const QList<char32_t> cps = codePoints(cluster);
    if (cps.isEmpty())
        return 0;
    int base = 0;
    for (char32_t c : cps) {
        base = codePointWidth(c);
        if (base > 0)
            break;
    }
    if (base == 0)
        return 0;
    bool emojiSequence = false;
    int regional = 0;
    for (char32_t c : cps) {
        if (c == 0xFE0F || c == 0x200D)
            emojiSequence = true;
        if (c >= 0x1F1E6 && c <= 0x1F1FF)
            ++regional;
    }
    if (emojiSequence || regional >= 2)
        return 2;
    return base;
}

QStringList graphemes(QStringView text)
{
    QStringList out;
    if (text.isEmpty())
        return out;
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text.constData(), text.size());
    qsizetype start = 0;
    while (true) {
        const qsizetype next = finder.toNextBoundary();
        if (next < 0)
            break;
        if (next > start)
            out << text.mid(start, next - start).toString();
        start = next;
        if (next >= text.size())
            break;
    }
    if (start < text.size())
        out << text.mid(start).toString();
    return out;
}

int displayWidth(QStringView text)
{
    // Skip SGR sequences, then measure clusters.
    QString plain;
    plain.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i) {
        if (text.at(i) == QChar(0x1B) && i + 1 < text.size() && text.at(i + 1) == QLatin1Char('[')) {
            qsizetype j = i + 2;
            while (j < text.size() && !(text.at(j).unicode() >= 0x40 && text.at(j).unicode() <= 0x7E))
                ++j;
            i = j;
            continue;
        }
        plain += text.at(i);
    }
    int w = 0;
    for (const QString &g : graphemes(plain))
        w += clusterWidth(g);
    return w;
}

QStringList wrapLine(const QString &line, int width)
{
    width = qMax(1, width);
    QStringList rows;
    QString row;
    int col = 0;
    int lastSpace = -1;     // index in `row` just after the last space
    int widthAtSpace = 0;   // columns of row[0, lastSpace)
    for (const QString &g : graphemes(line)) {
        const int w = clusterWidth(g);
        if (col + w > width && !row.isEmpty()) {
            if (lastSpace > 0 && lastSpace < row.size()) {
                rows << row.left(lastSpace);
                row = row.mid(lastSpace);
                col -= widthAtSpace;
            } else {
                rows << row;
                row.clear();
                col = 0;
            }
            lastSpace = -1;
            widthAtSpace = 0;
        }
        row += g;
        col += w;
        if (g == QLatin1String(" ")) {
            lastSpace = int(row.size());
            widthAtSpace = col;
        }
    }
    rows << row;
    return rows;
}

QString sanitizeForTerminal(const QString &text)
{
    QString out;
    out.reserve(text.size());
    int col = 0;
    for (const QChar ch : text) {
        const char16_t c = ch.unicode();
        if (c == u'\n') {
            out += ch;
            col = 0;
        } else if (c == u'\t') {
            const int spaces = 4 - (col % 4);
            out += QString(spaces, QLatin1Char(' '));
            col += spaces;
        } else if (c == u'\r') {
            // A lone carriage return would overwrite the line: drop it.
        } else if (c < 0x20) {
            out += QChar(0x2400 + c); // Control Pictures: ␛ for ESC
            ++col;
        } else if (c == 0x7F) {
            out += QChar(0x2421);
            ++col;
        } else if (c >= 0x80 && c < 0xA0) {
            out += QChar(0xFFFD);
            ++col;
        } else {
            out += ch;
            ++col;
        }
    }
    return out;
}

QString elide(const QString &text, int width)
{
    if (width <= 0)
        return {};
    if (displayWidth(text) <= width)
        return text;
    QString out;
    int col = 0;
    for (const QString &g : graphemes(text)) {
        const int w = clusterWidth(g);
        if (col + w > width - 1)
            break;
        out += g;
        col += w;
    }
    return out + QStringLiteral("…");
}

} // namespace licode::term
