// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The line-oriented terminal's pieces without a terminal: display width
// and wrapping of UTF-8 and wide characters, the line editor (multi-line
// input, cluster-wise movement, history), the key decoder (escape
// sequences, split reads, bracketed paste) and the screen's live area.

#include "terminal/commandcompleter.h"
#include "terminal/inputdecoder.h"
#include "terminal/lineeditor.h"
#include "terminal/screen.h"
#include "terminal/textwidth.h"

#include <QTest>

using namespace licode::term;

class TestTerminal : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void widths_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<int>("width");
        QTest::newRow("ascii") << QStringLiteral("hello") << 5;
        QTest::newRow("cjk") << QStringLiteral("世界") << 4;
        QTest::newRow("hangul") << QStringLiteral("한국어") << 6;
        QTest::newRow("fullwidth") << QStringLiteral("ＡＢ") << 4;
        QTest::newRow("combining") << QStringLiteral("é") << 1;           // é as e + combining acute
        QTest::newRow("emoji") << QStringLiteral("\U0001F600") << 2;             // 😀
        QTest::newRow("emoji-zwj") << QStringLiteral("\U0001F469‍\U0001F4BB") << 2; // 👩‍💻
        QTest::newRow("flag") << QStringLiteral("\U0001F1EB\U0001F1EE") << 2;    // 🇫🇮
        QTest::newRow("vs16") << QStringLiteral("❤️") << 2;            // ❤️
        QTest::newRow("zero-width-space") << QStringLiteral("a​b") << 2;
        QTest::newRow("sgr-styling") << QStringLiteral("\x1b[1mbold\x1b[0m") << 4;
    }

    void widths()
    {
        QFETCH(QString, text);
        QFETCH(int, width);
        QCOMPARE(displayWidth(text), width);
    }

    void graphemeClusters()
    {
        QCOMPARE(graphemes(QStringLiteral("éx")).size(), 2);
        QCOMPARE(graphemes(QStringLiteral("\U0001F469‍\U0001F4BB!")).size(), 2);
        QCOMPARE(graphemes(QStringLiteral("\U0001F1EB\U0001F1EE")).size(), 1);
    }

    void wrapping()
    {
        // Breaks after spaces where possible.
        QCOMPARE(wrapLine(QStringLiteral("one two three"), 8), (QStringList{QStringLiteral("one two "), QStringLiteral("three")}));
        // A wide character never straddles the edge.
        const QStringList rows = wrapLine(QStringLiteral("ab世界cd"), 5);
        for (const QString &r : rows)
            QVERIFY2(displayWidth(r) <= 5, qPrintable(r));
        QCOMPARE(rows.join(QString()), QStringLiteral("ab世界cd"));
        QCOMPARE(rows.first(), QStringLiteral("ab世"));
        // Clusters stay whole even when hard-wrapped.
        const QString family = QStringLiteral("\U0001F469‍\U0001F4BB");
        const QStringList e = wrapLine(family + family + family, 3);
        QCOMPARE(e.size(), 3);
        for (const QString &r : e)
            QCOMPARE(r, family);
        QCOMPARE(wrapLine(QString(), 10), QStringList{QString()});
    }

    void sanitizing()
    {
        const QString out = sanitizeForTerminal(QStringLiteral("a\x1b]0;title\x07\x1b[2Jb\rc\x9b\td"));
        QVERIFY(!out.contains(QChar(0x1B)));
        QVERIFY(!out.contains(QChar(0x07)));
        QVERIFY(!out.contains(QChar(0x9B)));
        QVERIFY(!out.contains(QLatin1Char('\r')));
        QVERIFY(out.contains(QChar(0x241B))); // ␛ shown instead
        QCOMPARE(sanitizeForTerminal(QStringLiteral("a\tb")), QStringLiteral("a   b"));
        QCOMPARE(sanitizeForTerminal(QStringLiteral("x\ny")), QStringLiteral("x\ny"));
        QCOMPARE(elide(QStringLiteral("abcdef"), 4), QStringLiteral("abc…"));
        QCOMPARE(elide(QStringLiteral("世界世界"), 5), QStringLiteral("世界…"));
    }

    void editorClusters()
    {
        LineEditor e;
        e.insert(QStringLiteral("a\U0001F469‍\U0001F4BBé"));
        e.backspace(); // removes é (two code units) as one
        QCOMPARE(e.text(), QStringLiteral("a\U0001F469‍\U0001F4BB"));
        e.left(); // over the whole ZWJ sequence
        QCOMPARE(e.cursor(), 1);
        e.insert(QStringLiteral("世"));
        QCOMPARE(e.text(), QStringLiteral("a世\U0001F469‍\U0001F4BB"));
        e.lineEnd();
        e.backspace();
        QCOMPARE(e.text(), QStringLiteral("a世"));
    }

    void editorMultiLine()
    {
        LineEditor e;
        e.insert(QStringLiteral("first line\r\nsecond\rthird"));
        QCOMPARE(e.text(), QStringLiteral("first line\nsecond\nthird"));
        QVERIFY(e.lineUp());
        QCOMPARE(e.cursor(), int(QStringLiteral("first line\nsecon").size())); // column 5 kept
        QVERIFY(e.lineUp());
        QVERIFY(!e.lineUp()); // first line: Up recalls history instead
        e.lineEnd();
        e.killToLineEnd(); // at a line end: joins with the next line
        QCOMPARE(e.text(), QStringLiteral("first linesecond\nthird"));
        e.lineStart();
        e.wordRight();
        QCOMPARE(e.cursor(), int(QStringLiteral("first").size()));
        e.killWordBack();
        QCOMPARE(e.text(), QStringLiteral(" linesecond\nthird"));
    }

    void editorHistoryKeepsDraft()
    {
        LineEditor e;
        e.insert(QStringLiteral("one"));
        QCOMPARE(e.take(), QStringLiteral("one"));
        e.insert(QStringLiteral("two"));
        e.take();
        e.insert(QStringLiteral("draft"));
        e.historyPrevious();
        QCOMPARE(e.text(), QStringLiteral("two"));
        e.historyPrevious();
        QCOMPARE(e.text(), QStringLiteral("one"));
        e.historyPrevious();
        QCOMPARE(e.text(), QStringLiteral("one"));
        e.historyNext();
        e.historyNext();
        QCOMPARE(e.text(), QStringLiteral("draft"));
        QCOMPARE(e.history(), (QStringList{QStringLiteral("one"), QStringLiteral("two")}));
    }

    void editorLayout()
    {
        LineEditor e;
        e.insert(QStringLiteral("abcdefgh世界\nxy"));
        const LineEditor::Layout l = e.layout(QStringLiteral("› "), QStringLiteral("  "), 8);
        // "› abcdef" | "  gh世界" (exactly 8 columns) | "  xy"
        QCOMPARE(l.rows, (QStringList{QStringLiteral("› abcdef"), QStringLiteral("  gh世界"), QStringLiteral("  xy")}));
        for (const QString &r : l.rows)
            QVERIFY(displayWidth(r) <= 8);
        QCOMPARE(l.cursorRow, 2);
        QCOMPARE(l.cursorColumn, 4);
        // At width 7 the second wide character moves to its own row.
        const LineEditor::Layout n = e.layout(QStringLiteral("› "), QStringLiteral("  "), 7);
        QVERIFY(n.rows.contains(QStringLiteral("  界")));
        for (const QString &r : n.rows)
            QVERIFY(displayWidth(r) <= 7);
        // A cursor at the exact end of a full row moves to the next row.
        LineEditor f;
        f.insert(QStringLiteral("abcdef"));
        const LineEditor::Layout m = f.layout(QStringLiteral("› "), QStringLiteral("  "), 8);
        QCOMPARE(m.rows.size(), 2);
        QCOMPARE(m.cursorRow, 1);
        QCOMPARE(m.cursorColumn, 2);
    }

    void decoderKeys()
    {
        InputDecoder d;
        const QList<Key> keys = d.feed(QByteArrayLiteral("hé\r\x1b[A\x1b[1;5C\x1bOH\x1b[3~\x7f\x03\x1b\r\n\x17\x1b[Z"));
        QList<Key::Type> types;
        for (const Key &k : keys)
            types << k.type;
        QCOMPARE(types, (QList<Key::Type>{Key::Text, Key::Enter, Key::Up, Key::WordRight, Key::Home, Key::Delete,
                                          Key::Backspace, Key::Control, Key::NewLine, Key::NewLine, Key::KillWordBack,
                                          Key::BackTab}));
        QCOMPARE(keys.first().text, QStringLiteral("hé"));
        QCOMPARE(keys.at(7).ctrl, 'c');
    }

    void decoderSplitReads()
    {
        InputDecoder d;
        // A UTF-8 character and an escape sequence split across reads.
        QByteArray all = QByteArrayLiteral("世\x1b[B");
        QList<Key> keys;
        for (char c : all)
            keys += d.feed(QByteArray(1, c));
        QCOMPARE(keys.size(), 2);
        QCOMPARE(keys.at(0).text, QStringLiteral("世"));
        QCOMPARE(keys.at(1).type, Key::Down);
        // A lone ESC waits for the caller's timer.
        QVERIFY(d.feed(QByteArrayLiteral("\x1b")).isEmpty());
        QVERIFY(d.hasPending());
        const QList<Key> flushed = d.flush();
        QCOMPARE(flushed.size(), 1);
        QCOMPARE(flushed.first().type, Key::Escape);
    }

    void decoderBracketedPaste()
    {
        InputDecoder d;
        QList<Key> keys = d.feed(QByteArrayLiteral("x\x1b[200~line one\r\nline\x1b[A two"));
        QCOMPARE(keys.size(), 1); // "x"; the paste is still open
        QVERIFY(d.inPaste());
        keys = d.feed(QByteArrayLiteral("\r\x1b[20"));
        QVERIFY(keys.isEmpty());
        keys = d.feed(QByteArrayLiteral("1~y"));
        QCOMPARE(keys.size(), 2);
        QCOMPARE(keys.at(0).type, Key::Paste);
        // Newlines kept (never an Enter), escape bytes kept as text.
        QCOMPARE(keys.at(0).text, QStringLiteral("line one\nline\x1b[A two\n"));
        QCOMPARE(keys.at(1).text, QStringLiteral("y"));
    }

    void screenLiveArea()
    {
        QByteArray out;
        Screen s([&out](const QByteArray &b) { out += b; }, 40);
        s.setLive({{QStringLiteral("› hi"), QStringLiteral("status")}, 0, 4});
        // Drawn: two rows, then back up one row to the cursor.
        QVERIFY(out.contains("› hi"));
        QVERIFY(out.contains("status"));
        QVERIFY(out.endsWith(QByteArray("\x1b[1A\r\x1b[4C\x1b[?2026l")));
        out.clear();
        s.print({QStringLiteral("output line")});
        // The live area is erased from its top (cursor on its first row),
        // the output goes to scrollback, and the live area comes back.
        QVERIFY(out.startsWith(QByteArray("\x1b[?2026h\r\x1b[J")));
        QVERIFY(out.indexOf("output line\x1b[0m\r\n") < out.indexOf("› hi"));
        out.clear();
        // After a narrower resize, rows the terminal re-wrapped are counted.
        s.setLive({{QString(30, QLatin1Char('a')), QStringLiteral("› x")}, 1, 3});
        out.clear();
        s.setWidth(10);
        QVERIFY(out.isEmpty()); // stale rows are not redrawn at the new width
        s.setLive({{QStringLiteral("› x")}, 0, 3});
        QVERIFY2(out.startsWith(QByteArray("\x1b[?2026h\x1b[3A\r\x1b[J")), out.constData());
    }

    void commandCompleterBasics()
    {
        CommandCompleter c;
        c.setCommands({
            {QStringLiteral("/help"), QStringLiteral("list commands"), false, {}},
            {QStringLiteral("/model"), QStringLiteral("switch model"), true,
             [](const QString &args) {
                 return CommandCompleter::filterPrefix(
                     QStringLiteral("/model "), args,
                     {{{}, QStringLiteral("claude-haiku"), QStringLiteral("Haiku"), false, false},
                      {{}, QStringLiteral("claude-sonnet"), QStringLiteral("Sonnet"), false, false}});
             }},
            {QStringLiteral("/permissions"), QStringLiteral("change mode"), true, {}},
            {QStringLiteral("/plan"), QStringLiteral("plan mode"), false, {}},
        });

        // Ordinary text, // escape, mid-line cursor and multi-line input never open it.
        c.update(QStringLiteral("hello"), 5);
        QVERIFY(!c.isOpen());
        c.update(QStringLiteral("//help"), 6);
        QVERIFY(!c.isOpen());
        c.update(QStringLiteral("/help"), 2);
        QVERIFY(!c.isOpen());
        c.update(QStringLiteral("/help\nmore"), 10);
        QVERIFY(!c.isOpen());

        // Typing /p opens with /permissions and /plan.
        c.update(QStringLiteral("/p"), 2);
        QVERIFY(c.isOpen());
        QCOMPARE(c.items().size(), 2);
        QCOMPARE(c.items().at(0).label, QStringLiteral("/permissions"));
        QCOMPARE(c.items().at(1).label, QStringLiteral("/plan"));
        QCOMPARE(c.selectedIndex(), 0);

        // Down selects /plan; Enter accepts and submits it.
        c.selectNext();
        QCOMPARE(c.selectedIndex(), 1);
        auto enter = c.onEnter(QStringLiteral("/p"), 2);
        QVERIFY(enter.handled && enter.replaceText && enter.submit);
        QCOMPARE(enter.newText, QStringLiteral("/plan"));

        // Wrap-around with selectPrevious / selectNext.
        c.selectNext();
        QCOMPARE(c.selectedIndex(), 0);
        c.selectPrevious();
        QCOMPARE(c.selectedIndex(), 1);

        // Tab on a single-match command that takes args adds a trailing space;
        // a no-arg command does not.
        c.update(QStringLiteral("/m"), 2);
        auto tab = c.onTab(QStringLiteral("/m"), 2);
        QVERIFY(tab.handled && tab.replaceText && !tab.submit);
        QCOMPARE(tab.newText, QStringLiteral("/model "));

        c.update(QStringLiteral("/h"), 2);
        tab = c.onTab(QStringLiteral("/h"), 2);
        QVERIFY(tab.handled && tab.replaceText && !tab.submit);
        QCOMPARE(tab.newText, QStringLiteral("/help"));

        // Exact command or un-navigated trailing space leaves Enter to submit as-is.
        c.update(QStringLiteral("/model"), 6);
        QVERIFY(!c.onEnter(QStringLiteral("/model"), 6).handled);
        c.update(QStringLiteral("/model "), 7);
        QVERIFY(c.isOpen());
        QCOMPARE(c.items().size(), 2);
        QVERIFY(!c.onEnter(QStringLiteral("/model "), 7).handled);

        // Common-prefix expansion on Tab before picking the first item.
        c.update(QStringLiteral("/model c"), 8);
        tab = c.onTab(QStringLiteral("/model c"), 8);
        QVERIFY(tab.handled && tab.replaceText);
        QCOMPARE(tab.newText, QStringLiteral("/model claude-"));
        c.update(tab.newText, int(tab.newText.size()));
        tab = c.onTab(tab.newText, int(tab.newText.size()));
        QCOMPARE(tab.newText, QStringLiteral("/model claude-haiku"));

        // Dismiss stays hidden until the text changes or Tab re-opens it.
        c.update(QStringLiteral("/p"), 2);
        c.dismiss(QStringLiteral("/p"));
        QVERIFY(!c.isOpen());
        c.update(QStringLiteral("/p"), 2);
        QVERIFY(!c.isOpen());
        tab = c.onTab(QStringLiteral("/p"), 2);
        QVERIFY(tab.handled && tab.replaceText);
        QCOMPARE(tab.newText, QStringLiteral("/permissions "));
    }

    void commandCompleterRender()
    {
        CommandCompleter c;
        QList<CommandSpec> cmds;
        for (int i = 0; i < 10; ++i)
            cmds << CommandSpec{QStringLiteral("/cmd%1").arg(i), QStringLiteral("desc \x1b[31mitem %1").arg(i), false, {}};
        c.setCommands(cmds);
        c.update(QStringLiteral("/"), 1);
        QVERIFY(c.isOpen());

        // Scrolling window caps visible items and keeps every row within width.
        for (int i = 0; i < 6; ++i)
            c.selectNext();
        for (int width : {16, 30, 80}) {
            const QStringList rows = c.render(width, 4);
            QCOMPARE(rows.size(), 5); // 4 items + 1 scroll indicator
            for (const QString &row : rows)
                QVERIFY2(displayWidth(row) <= width, qPrintable(QStringLiteral("w=%1 row=%2").arg(width).arg(row)));
        }
        const QString rendered = c.render(80, 4).join(QLatin1Char('\n'));
        QVERIFY(rendered.contains(QStringLiteral("/cmd6")));
        QVERIFY(rendered.contains(QStringLiteral("7/10")));
        QVERIFY(rendered.contains(QChar(0x241B))); // control byte in description sanitized
    }

    void commandColorCoding()
    {
        CommandCompleter c;
        c.setCommands({
            {QStringLiteral("/model"), QStringLiteral("switch model"), true, {}},
            {QStringLiteral("/effort"), QStringLiteral("reasoning effort"), true, {}},
            {QStringLiteral("/help"), QStringLiteral("help"), false, {}},
        });

        // Ordinary text and // escapes stay unstyled.
        QCOMPARE(c.styleInputRow(QStringLiteral("hello world")), QStringLiteral("hello world"));
        QCOMPARE(c.styleInputRow(QStringLiteral("//model")), QStringLiteral("//model"));

        // Exact command and valid prefix while typing get magenta+bold; args stay plain.
        const QString exact = c.styleInputRow(QStringLiteral("/model sonnet"));
        QVERIFY(exact.startsWith(QStringLiteral("\x1b[35m\x1b[1m/model\x1b[0m")));
        QVERIFY(exact.endsWith(QStringLiteral(" sonnet")));
        QCOMPARE(displayWidth(exact), displayWidth(QStringLiteral("/model sonnet")));

        const QString prefix = c.styleInputRow(QStringLiteral("/eff"));
        QVERIFY(prefix.startsWith(QStringLiteral("\x1b[35m\x1b[1m/eff\x1b[0m")));
        QCOMPARE(displayWidth(prefix), 4);

        // Unknown command (or incomplete prefix followed by a space) gets red.
        const QString bad = c.styleInputRow(QStringLiteral("/nonsense"));
        QVERIFY(bad.startsWith(QStringLiteral("\x1b[31m/nonsense\x1b[0m")));
        const QString partialWithArg = c.styleInputRow(QStringLiteral("/mo sonnet"));
        QVERIFY(partialWithArg.startsWith(QStringLiteral("\x1b[31m/mo\x1b[0m sonnet")));
    }
};

QTEST_GUILESS_MAIN(TestTerminal)
#include "test_terminal.moc"
