// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

namespace licode::term {

struct CompletionItem {
    QString text;               // full prompt text when accepted (e.g. "/model sonnet")
    QString label;              // short name shown in the menu (e.g. "sonnet")
    QString description;        // plain-text description shown beside the label
    bool addSpaceOnTab = false; // append a space on Tab when arguments can follow
    bool dim = false;           // muted label (e.g. unavailable option)
};

struct CommandSpec {
    QString name;        // e.g. "/model"
    QString description; // plain-text summary
    bool takesArguments = false;
    // Called when the prompt is "<name> <rest>" (single-line, cursor at end).
    // `args` is the substring after "<name> ".
    std::function<QList<CompletionItem>(const QString &args)> completeArgs;
};

// Interactive autocomplete for leading slash commands and their arguments.
// Pure state and rendering (no terminal I/O), driven by the line editor.
class CommandCompleter
{
public:
    struct Action {
        bool handled = false;
        bool replaceText = false;
        QString newText;
        bool submit = false;
    };

    void setCommands(QList<CommandSpec> commands);

    // Recomputes candidates for the current editor text and cursor.
    // Re-opens automatically after the text changes; stays hidden while
    // dismissed for the current text.
    void update(const QString &text, int cursor);

    // Closes the menu until `text` changes or Tab opens it again.
    void dismiss(const QString &text);

    bool isOpen() const { return m_open && !m_items.isEmpty(); }
    const QList<CompletionItem> &items() const { return m_items; }
    int selectedIndex() const { return m_selected; }
    bool navigated() const { return m_navigated; }

    void selectNext();
    void selectPrevious();

    // Tab: expands any longer common prefix first (unless the user already
    // chose an item with Up/Down), otherwise accepts the highlighted item.
    Action onTab(const QString &text, int cursor);

    // Enter: accepts and submits the highlighted item when the user navigated
    // the menu or typed a non-empty partial prefix. Leaves exact matches and
    // un-navigated trailing-space prompts for normal submission.
    Action onEnter(const QString &text, int cursor);

    // Styled rows for Screen::Live, each at most `width` display columns.
    QStringList render(int width, int maxRows = 8) const;

    enum class CommandMatch { None, Exact, Prefix, Unknown };
    CommandMatch classifyCommand(const QString &token) const;
    // Colors a leading slash command in the first row of the prompt (after the
    // prompt marker). Leaves ordinary text, arguments and `//` escapes plain.
    QString styleInputRow(const QString &rowBody) const;

    // Filters `candidates` by case-insensitive prefix match of `label` against
    // `prefix` and sets each item's `text` to `base + label`.
    static QList<CompletionItem> filterPrefix(const QString &base, const QString &prefix,
                                              const QList<CompletionItem> &candidates);

private:
    QList<CompletionItem> compute(const QString &text, int cursor) const;
    static QString longestCommonPrefix(const QList<CompletionItem> &items);

    QList<CommandSpec> m_commands;
    QList<CompletionItem> m_items;
    int m_selected = 0;
    bool m_open = false;
    bool m_dismissed = false;
    bool m_navigated = false;
    QString m_lastText;
};

} // namespace licode::term
