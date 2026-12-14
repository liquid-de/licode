// E07 FTXUI terminal prototype.
//
// FTXUI renders the transcript, an inline approval line and an input box in
// TerminalOutput mode. Qt owns the main loop: a QTimer pumps ftxui::Loop's
// non-blocking RunOnce(), and Replay signals update state on the same thread.
#include "replay.h"

#include <QCoreApplication>
#include <QTimer>

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/terminal.hpp>

#include <cstdio>
#include <string>
#include <unistd.h>
#include <vector>

using namespace ftxui;

int main(int argc, char **argv)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs("e07-ftxui: needs a terminal; use -p for unattended runs\n", stderr);
        return 2;
    }
    QCoreApplication app(argc, argv);
    Replay replay;

    std::vector<std::string> lines;
    std::string partial;
    std::string approval;
    std::string input;
    auto screen = App::TerminalOutput();
    screen.ForceHandleCtrlC(false);

    auto commit = [&] {
        if (!partial.empty())
            lines.push_back(partial);
        partial.clear();
    };
    QObject::connect(&replay, &Replay::textDelta, [&](const QString &t) {
        if (t == QStringLiteral("\n"))
            commit();
        else
            partial += t.toStdString();
        screen.PostEvent(Event::Custom);
    });
    QObject::connect(&replay, &Replay::approvalRequested, [&](const QString &s, const QStringList &) {
        commit();
        approval = "Allow? " + s.toStdString() + " [y]es / [n]o";
        screen.PostEvent(Event::Custom);
    });
    QObject::connect(&replay, &Replay::approvalCancelled, [&] {
        approval.clear();
        lines.push_back("(approval cancelled)");
        screen.PostEvent(Event::Custom);
    });
    QObject::connect(&replay, &Replay::turnFinished, [&](const QString &status) {
        commit();
        approval.clear();
        lines.push_back("[turn " + status.toStdString() + "]");
        screen.PostEvent(Event::Custom);
    });

    InputOption opt;
    opt.multiline = false;
    auto inputBox = Input(&input, "message", opt);
    int lastCols = 0, lastRows = 0;
    auto renderer = Renderer(inputBox, [&] {
        const auto size = Terminal::Size();
        if (size.dimx != lastCols || size.dimy != lastRows) {
            if (lastCols)
                e07Log(QStringLiteral("resize %1 %2").arg(size.dimx).arg(size.dimy));
            lastCols = size.dimx;
            lastRows = size.dimy;
        }
        Elements rows;
        // Show only the tail that fits, as an inline terminal UI would.
        const size_t keep = size.dimy > 6 ? size.dimy - 4 : 2;
        const size_t from = lines.size() > keep ? lines.size() - keep : 0;
        for (size_t i = from; i < lines.size(); ++i)
            rows.push_back(paragraph(lines[i]));
        if (!partial.empty())
            rows.push_back(paragraph(partial));
        if (!approval.empty())
            rows.push_back(text(approval) | bold);
        rows.push_back(hbox({text("> ") | color(Color::Cyan), inputBox->Render()}));
        return vbox(std::move(rows));
    });

    bool quitting = false;
    auto root = CatchEvent(renderer, [&](const Event &e) {
        if (e == Event::CtrlC) {
            if (replay.turnActive())
                replay.interrupt();
            else
                input.clear();
            return true;
        }
        if (!approval.empty() && (e == Event::Character('y') || e == Event::Character('n'))) {
            const bool allow = e == Event::Character('y');
            approval.clear();
            lines.push_back(allow ? "> allowed" : "> denied");
            replay.answer(allow);
            return true;
        }
        if (e == Event::Return) {
            const std::string line = input;
            input.clear();
            if (line == "/exit") {
                quitting = true;
                screen.Exit();
                return true;
            }
            lines.push_back("> " + line);
            if (replay.turnActive())
                e07Log(QStringLiteral("queued-while-busy %1").arg(QString::fromStdString(line)));
            else if (!line.empty())
                replay.startTurn(QString::fromStdString(line));
            return true;
        }
        return false;
    });

    Loop loop(&screen, root);
    QTimer pump;
    pump.setInterval(10);
    QObject::connect(&pump, &QTimer::timeout, [&] {
        loop.RunOnce();
        if (loop.HasQuitted()) {
            pump.stop();
            QCoreApplication::quit();
        }
    });
    e07Log(QStringLiteral("start ftxui"));
    pump.start();
    const int rc = app.exec();
    (void)quitting;
    e07Log(QStringLiteral("exit"));
    return rc;
}
