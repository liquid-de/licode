// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "textdiff.h"

#include <QStringDecoder>

#include <vector>

namespace licode {

namespace {
// Edit distance beyond which the comparison is reported incomplete. Keeps
// the Myers trace below a few tens of MiB.
constexpr int kMaxEditDistance = 4000;
} // namespace

QStringList splitTextLines(const QString &text, bool *missingFinalNewline)
{
    QStringList lines = text.split(QLatin1Char('\n'));
    bool missing = false;
    if (!lines.isEmpty() && lines.constLast().isEmpty())
        lines.removeLast(); // text ended with a newline (or was empty)
    else if (!text.isEmpty())
        missing = true;
    for (QString &l : lines) {
        if (l.endsWith(QLatin1Char('\r')))
            l.chop(1);
    }
    if (missingFinalNewline)
        *missingFinalNewline = missing;
    return lines;
}

bool looksLikeText(const QByteArray &bytes)
{
    if (bytes.left(8000).contains('\0'))
        return false;
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    (void)decoder.decode(bytes);
    return !decoder.hasError();
}

TextDiff diffTexts(const QString &oldText, const QString &newText, int context)
{
    bool oldMissing = false, newMissing = false;
    TextDiff d = diffLines(splitTextLines(oldText, &oldMissing), splitTextLines(newText, &newMissing), context);
    d.oldMissingNewline = oldMissing;
    d.newMissingNewline = newMissing;
    return d;
}

TextDiff diffLines(const QStringList &a, const QStringList &b, int context)
{
    TextDiff out;
    const int n = int(a.size()), m = int(b.size());

    // Common prefix and suffix need no search.
    int prefix = 0;
    while (prefix < n && prefix < m && a.at(prefix) == b.at(prefix))
        ++prefix;
    int suffix = 0;
    while (suffix < n - prefix && suffix < m - prefix && a.at(n - 1 - suffix) == b.at(m - 1 - suffix))
        ++suffix;

    // Myers' greedy algorithm on the middle part, keeping each round's V.
    const int N = n - prefix - suffix, M = m - prefix - suffix;
    const int max = N + M;
    std::vector<std::vector<int>> trace;
    std::vector<int> v(size_t(2 * max + 3), 0);
    const int offset = max + 1;
    int found = -1;
    if (max == 0) {
        found = 0;
    } else {
        for (int d = 0; d <= max; ++d) {
            if (d > kMaxEditDistance) {
                out.complete = false;
                return out;
            }
            trace.push_back(v);
            for (int k = -d; k <= d; k += 2) {
                int x;
                if (k == -d || (k != d && v[size_t(offset + k - 1)] < v[size_t(offset + k + 1)]))
                    x = v[size_t(offset + k + 1)];
                else
                    x = v[size_t(offset + k - 1)] + 1;
                int y = x - k;
                while (x < N && y < M && a.at(prefix + x) == b.at(prefix + y)) {
                    ++x;
                    ++y;
                }
                v[size_t(offset + k)] = x;
                if (x >= N && y >= M) {
                    found = d;
                    break;
                }
            }
            if (found >= 0)
                break;
        }
    }

    // Backtrack into a list of operations over the whole files.
    struct Op { char kind; int ai; int bi; };
    std::vector<Op> ops;
    ops.reserve(size_t(n + m));
    {
        std::vector<Op> rev;
        int x = N, y = M;
        for (int d = found; d > 0; --d) {
            const std::vector<int> &pv = trace[size_t(d)];
            const int k = x - y;
            int prevK;
            if (k == -d || (k != d && pv[size_t(offset + k - 1)] < pv[size_t(offset + k + 1)]))
                prevK = k + 1;
            else
                prevK = k - 1;
            const int prevX = pv[size_t(offset + prevK)];
            const int prevY = prevX - prevK;
            while (x > prevX && y > prevY) {
                --x;
                --y;
                rev.push_back({' ', prefix + x, prefix + y});
            }
            if (x == prevX)
                rev.push_back({'+', prefix + x, prefix + (--y)});
            else
                rev.push_back({'-', prefix + (--x), prefix + y});
        }
        while (x > 0 && y > 0) {
            --x;
            --y;
            rev.push_back({' ', prefix + x, prefix + y});
        }
        for (int i = 0; i < prefix; ++i)
            ops.push_back({' ', i, i});
        for (auto it = rev.rbegin(); it != rev.rend(); ++it)
            ops.push_back(*it);
        for (int i = 0; i < suffix; ++i)
            ops.push_back({' ', n - suffix + i, m - suffix + i});
    }

    // Group into hunks with `context` lines around changes.
    const int total = int(ops.size());
    int i = 0;
    while (i < total) {
        while (i < total && ops[size_t(i)].kind == ' ')
            ++i;
        if (i >= total)
            break;
        int start = qMax(0, i - context);
        int end = i;
        // Extend while the next change is within 2*context unchanged lines.
        while (true) {
            while (end < total && ops[size_t(end)].kind != ' ')
                ++end;
            int run = end;
            while (run < total && ops[size_t(run)].kind == ' ')
                ++run;
            if (run < total && run - end <= 2 * context) {
                end = run;
                continue;
            }
            end = qMin(total, end + context);
            break;
        }
        DiffHunk h;
        const Op &first = ops[size_t(start)];
        h.oldStart = first.ai + 1;
        h.newStart = first.bi + 1;
        for (int j = start; j < end; ++j) {
            const Op &op = ops[size_t(j)];
            if (op.kind == ' ') {
                h.lines.append({' ', a.at(op.ai)});
                ++h.oldCount;
                ++h.newCount;
            } else if (op.kind == '-') {
                h.lines.append({'-', a.at(op.ai)});
                ++h.oldCount;
                ++out.removed;
            } else {
                h.lines.append({'+', b.at(op.bi)});
                ++h.newCount;
                ++out.added;
            }
        }
        if (h.oldCount == 0)
            h.oldStart -= 1; // unified-diff convention for empty ranges
        if (h.newCount == 0)
            h.newStart -= 1;
        out.hunks.append(h);
        i = end;
    }
    return out;
}

} // namespace licode
