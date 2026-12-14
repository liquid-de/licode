// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "inputdecoder.h"

namespace licode::term {

namespace {

const QByteArray kPasteStart = QByteArrayLiteral("\x1b[200~");
const QByteArray kPasteEnd = QByteArrayLiteral("\x1b[201~");

Key key(Key::Type t)
{
    Key k;
    k.type = t;
    return k;
}

Key textKey(Key::Type t, const QString &text)
{
    Key k;
    k.type = t;
    k.text = text;
    return k;
}

// Length of the UTF-8 sequence starting with `lead`, 0 if invalid.
int utf8Length(unsigned char lead)
{
    if (lead < 0x80)
        return 1;
    if ((lead & 0xE0) == 0xC0)
        return 2;
    if ((lead & 0xF0) == 0xE0)
        return 3;
    if ((lead & 0xF8) == 0xF0)
        return 4;
    return 0;
}

Key csiKey(const QByteArray &params, char final)
{
    // Modifier: "1;5" -> 5 (Ctrl), 3 (Alt), 2 (Shift).
    int modifier = 1;
    const QList<QByteArray> parts = params.split(';');
    if (parts.size() >= 2)
        modifier = parts.at(1).toInt();
    const bool ctrlOrAlt = modifier == 5 || modifier == 3 || modifier == 7;
    switch (final) {
    case 'A': return key(Key::Up);
    case 'B': return key(Key::Down);
    case 'C': return key(ctrlOrAlt ? Key::WordRight : Key::Right);
    case 'D': return key(ctrlOrAlt ? Key::WordLeft : Key::Left);
    case 'H': return key(Key::Home);
    case 'F': return key(Key::End);
    case 'Z': return key(Key::BackTab);
    case 'u':
        // kitty keyboard protocol / xterm modifyOtherKeys: 13;2u Shift+Enter
        if (parts.value(0) == "13")
            return key(modifier > 1 ? Key::NewLine : Key::Enter);
        return key(Key::Unknown);
    case '~': {
        const int code = parts.value(0).toInt();
        switch (code) {
        case 1: case 7: return key(Key::Home);
        case 4: case 8: return key(Key::End);
        case 3: return key(Key::Delete);
        case 27:
            // xterm modifyOtherKeys: 27;2;13~ is Shift+Enter
            if (parts.value(2) == "13")
                return key(Key::NewLine);
            return key(Key::Unknown);
        default: return key(Key::Unknown);
        }
    }
    default:
        return key(Key::Unknown);
    }
}

} // namespace

QList<Key> InputDecoder::feed(const QByteArray &bytes)
{
    m_buffer += bytes;
    return decode(false);
}

QList<Key> InputDecoder::flush()
{
    return decode(true);
}

QList<Key> InputDecoder::decode(bool final)
{
    QList<Key> keys;
    QString text; // printable text collected into one Text key
    auto flushText = [&] {
        if (!text.isEmpty()) {
            keys << textKey(Key::Text, text);
            text.clear();
        }
    };

    qsizetype i = 0;
    const QByteArray &b = m_buffer;
    while (i < b.size()) {
        if (m_inPaste) {
            const qsizetype end = b.indexOf(kPasteEnd, i);
            if (end < 0) {
                // Keep a possible partial end marker in the buffer.
                qsizetype keep = 0;
                for (qsizetype k = qMin<qsizetype>(kPasteEnd.size() - 1, b.size() - i); k > 0; --k) {
                    if (kPasteEnd.startsWith(b.mid(b.size() - k))) {
                        keep = k;
                        break;
                    }
                }
                const QByteArray chunk = b.mid(i, b.size() - i - keep);
                if (m_paste.size() + chunk.size() <= kMaxPasteBytes)
                    m_paste += chunk;
                else
                    m_pasteTruncated = true;
                i = b.size() - keep;
                break;
            }
            const QByteArray chunk = b.mid(i, end - i);
            if (m_paste.size() + chunk.size() <= kMaxPasteBytes)
                m_paste += chunk;
            else
                m_pasteTruncated = true;
            QString pasted = QString::fromUtf8(m_paste);
            pasted.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
            pasted.replace(QLatin1Char('\r'), QLatin1Char('\n'));
            keys << textKey(Key::Paste, pasted);
            m_paste.clear();
            m_pasteTruncated = false;
            m_inPaste = false;
            i = end + kPasteEnd.size();
            continue;
        }

        const unsigned char c = static_cast<unsigned char>(b.at(i));
        if (c == 0x1B) {
            if (i + 1 >= b.size()) {
                if (!final)
                    break; // maybe the start of a sequence
                flushText();
                keys << key(Key::Escape);
                ++i;
                continue;
            }
            const char next = b.at(i + 1);
            if (next == '[') {
                // CSI: parameters 0x30-0x3F, intermediates 0x20-0x2F, final 0x40-0x7E.
                qsizetype j = i + 2;
                while (j < b.size() && static_cast<unsigned char>(b.at(j)) >= 0x20
                       && static_cast<unsigned char>(b.at(j)) <= 0x3F)
                    ++j;
                if (j >= b.size()) {
                    if (!final)
                        break;
                    flushText();
                    keys << key(Key::Unknown);
                    i = j;
                    continue;
                }
                const QByteArray params = b.mid(i + 2, j - i - 2);
                const char fin = b.at(j);
                flushText();
                if (fin == '~' && params == "200") {
                    m_inPaste = true;
                    m_paste.clear();
                } else if (fin == '~' && params == "201") {
                    // A stray end marker: ignore.
                } else {
                    keys << csiKey(params, fin);
                }
                i = j + 1;
                continue;
            }
            if (next == 'O') {
                if (i + 2 >= b.size()) {
                    if (!final)
                        break;
                    flushText();
                    keys << key(Key::Unknown);
                    i = b.size();
                    continue;
                }
                flushText();
                keys << csiKey({}, b.at(i + 2));
                i += 3;
                continue;
            }
            flushText();
            if (next == '\r' || next == '\n')
                keys << key(Key::NewLine);
            else if (next == 'b')
                keys << key(Key::WordLeft);
            else if (next == 'f')
                keys << key(Key::WordRight);
            else if (next == 0x7F || next == 0x08)
                keys << key(Key::KillWordBack);
            else if (next == 0x1B) {
                keys << key(Key::Escape);
                i += 1; // the second ESC starts again
                continue;
            } else
                keys << key(Key::Unknown); // Alt+other: not used
            i += 2;
            continue;
        }
        if (c == '\r') {
            flushText();
            keys << key(Key::Enter);
            ++i;
            continue;
        }
        if (c == '\n') {
            flushText();
            keys << key(Key::NewLine);
            ++i;
            continue;
        }
        if (c == 0x7F || c == 0x08) {
            flushText();
            keys << key(Key::Backspace);
            ++i;
            continue;
        }
        if (c == '\t') {
            flushText();
            keys << key(Key::Tab);
            ++i;
            continue;
        }
        if (c == 0x17) {
            flushText();
            keys << key(Key::KillWordBack);
            ++i;
            continue;
        }
        if (c < 0x20) {
            flushText();
            Key k = key(Key::Control);
            k.ctrl = char('a' + c - 1);
            keys << k;
            ++i;
            continue;
        }
        const int len = utf8Length(c);
        if (len == 0) {
            ++i; // stray continuation byte
            continue;
        }
        if (i + len > b.size()) {
            if (!final)
                break;
            i = b.size();
            continue;
        }
        text += QString::fromUtf8(b.mid(i, len));
        i += len;
    }
    flushText();
    m_buffer.remove(0, i);
    return keys;
}

} // namespace licode::term
