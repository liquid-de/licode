// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

namespace licode::term {

struct Key {
    enum Type {
        Text,        // printable text, `text`
        Paste,       // bracketed paste, `text` (newlines kept, never submitted)
        Enter,
        NewLine,     // Alt+Enter, Shift+Enter (kitty/xterm), Ctrl+J: a newline in the prompt
        Backspace,
        Delete,
        Left, Right, Up, Down,
        WordLeft, WordRight,
        Home, End,
        Tab,
        BackTab,      // Shift+Tab (ESC [ Z)
        Escape,
        KillWordBack, // Ctrl+W, Alt+Backspace
        Control,      // other Ctrl+letter, `ctrl` = 'a'..'z'
        Unknown,      // an escape sequence Licode does not use
    };
    Type type = Unknown;
    QString text;
    char ctrl = 0;

    bool operator==(const Key &o) const { return type == o.type && text == o.text && ctrl == o.ctrl; }
};

// Turns raw terminal input bytes into keys. Escape sequences and UTF-8
// characters may arrive split across reads: incomplete input is held until
// more arrives. A lone ESC stays pending until flush() (the caller's short
// timer), since it may start a sequence. Bracketed paste
// (ESC[200~ ... ESC[201~) becomes one Paste key, however it is split.
class InputDecoder
{
public:
    QList<Key> feed(const QByteArray &bytes);
    // Emits what is pending as keys: a lone ESC, an incomplete sequence.
    QList<Key> flush();
    bool hasPending() const { return !m_buffer.isEmpty() && !m_inPaste; }
    bool inPaste() const { return m_inPaste; }

    static constexpr qsizetype kMaxPasteBytes = 4 * 1024 * 1024;

private:
    QList<Key> decode(bool final);

    QByteArray m_buffer;
    bool m_inPaste = false;
    QByteArray m_paste;
    bool m_pasteTruncated = false;
};

} // namespace licode::term
