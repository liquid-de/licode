// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "arguments.h"

#include <QDir>
#include <QFileInfo>

namespace licode::cli {

QString usageText()
{
    return QStringLiteral(
        "Usage:\n"
        "  licode [options] [DIR] [PROMPT]   Interactive session in DIR (default: current folder)\n"
        "  licode -C DIR [options] [PROMPT]  The same, with the folder given explicitly\n"
        "  licode -p PROMPT [options]        Run one headless turn and exit\n"
        "  licode doctor [--json]            Diagnose provider setup and exit\n"
        "  licode import [sessions|projects|skills] [--runtime R] [--json]\n"
        "                                    List your Claude Code and Codex history and skills\n"
        "  licode import show RUNTIME:ID [--json]  Show an imported transcript (redacted)\n"
        "  licode app-server                 JSON-RPC over stdio for graphical clients (licode-desktop)\n"
        "  licode session JSON               Launch, inspect or message sessions during an active desktop turn\n"
        "  licode --desktop [DIR]            Open the desktop app for DIR (default: current folder)\n"
        "  licode --help | --version\n"
        "\n"
        "Options:\n"
        "  -C, --directory DIR          Project folder (default: current folder)\n"
        "  --runtime RUNTIME            claude (default), codex, gemini, or local\n"
        "  --model MODEL                Model to request; \"codex:MODEL\", \"gemini:MODEL\", \"ollama:MODEL\" also select runtime\n"
        "  --resume RUNTIME:ID          Continue a session from your Claude Code or Codex history\n"
        "  --effort LEVEL               Reasoning effort: low, medium, high, xhigh, max\n"
        "  --permission-mode MODE       manual (default), accept-edits, auto, plan, bypass\n"
        "  --output-format FORMAT       text (default), json, stream-json (with -p only)\n"
        "\n"
        "Headless runs deny every request that needs a person and keep the selected\n"
        "permission mode. Project configuration stays inactive (restricted launch).\n"
        "In the interactive terminal, type /help for commands.\n"
        "A folder named like a subcommand opens with -C: licode -C ./doctor\n");
}

namespace {

bool isReservedSubcommand(const QString &word)
{
    return word == QLatin1String("doctor") || word == QLatin1String("app-server") || word == QLatin1String("import");
}

bool looksLikePath(const QString &arg)
{
    return arg.startsWith(QLatin1Char('/')) || arg.startsWith(QLatin1String("./")) || arg.startsWith(QLatin1String("../"))
        || arg.startsWith(QLatin1String("~/")) || arg == QLatin1String("~") || arg == QLatin1String(".")
        || arg == QLatin1String("..");
}

// "~" and "~/x" as the shell would have expanded them (quoted arguments).
QString expandHome(const QString &arg)
{
    if (arg == QLatin1String("~"))
        return QDir::homePath();
    if (arg.startsWith(QLatin1String("~/")))
        return QDir::homePath() + arg.mid(1);
    return arg;
}

} // namespace

Request parseArguments(const QStringList &args)
{
    Request r;
    auto fail = [&r](const QString &message) {
        r.error = message;
        return r;
    };

    if (!args.isEmpty() && args.first() == QLatin1String("doctor")) {
        r.kind = Request::Kind::Doctor;
        for (qsizetype i = 1; i < args.size(); ++i) {
            const QString &a = args.at(i);
            if (a == QLatin1String("--json"))
                r.doctorJson = true;
            else if (a == QLatin1String("-h") || a == QLatin1String("--help"))
                r.kind = Request::Kind::Help;
            else
                return fail(QStringLiteral("doctor: unexpected argument \"%1\"").arg(a));
        }
        return r;
    }

    if (!args.isEmpty() && args.first() == QLatin1String("app-server")) {
        r.kind = Request::Kind::AppServer;
        for (qsizetype i = 1; i < args.size(); ++i) {
            const QString &a = args.at(i);
            if (a == QLatin1String("-h") || a == QLatin1String("--help"))
                r.kind = Request::Kind::Help;
            else
                return fail(QStringLiteral("app-server: unexpected argument \"%1\"").arg(a));
        }
        return r;
    }

    if (!args.isEmpty() && args.first() == QLatin1String("import")) {
        r.kind = Request::Kind::Import;
        bool whatSet = false;
        for (qsizetype i = 1; i < args.size(); ++i) {
            const QString &a = args.at(i);
            if (a == QLatin1String("--json")) {
                r.importJson = true;
            } else if (a == QLatin1String("-h") || a == QLatin1String("--help")) {
                r.kind = Request::Kind::Help;
            } else if (a == QLatin1String("--runtime")) {
                if (i + 1 >= args.size())
                    return fail(QStringLiteral("--runtime needs a value"));
                const auto rt = parseRuntime(args.at(++i));
                if (!rt)
                    return fail(QStringLiteral("unknown runtime \"%1\" (expected claude, codex, gemini, local)").arg(args.at(i)));
                r.runtime = rt;
            } else if (!whatSet && (a == QLatin1String("sessions") || a == QLatin1String("projects")
                                    || a == QLatin1String("skills") || a == QLatin1String("show"))) {
                r.importWhat = a;
                whatSet = true;
                if (a == QLatin1String("show")) {
                    if (i + 1 >= args.size())
                        return fail(QStringLiteral("import show needs RUNTIME:ID"));
                    r.importRef = args.at(++i);
                    Runtime rt;
                    QString id;
                    if (!parseSessionReference(r.importRef, &rt, &id))
                        return fail(QStringLiteral("\"%1\" is not RUNTIME:ID (e.g. codex:0193…)").arg(r.importRef));
                }
            } else {
                return fail(QStringLiteral("import: unexpected argument \"%1\"").arg(a));
            }
        }
        return r;
    }

    bool promptSet = false, help = false, version = false, desktop = false;
    bool formatSet = false;
    QStringList positional;
    for (qsizetype i = 0; i < args.size(); ++i) {
        QString a = args.at(i);
        if (a == QLatin1String("--")) {
            positional += args.mid(i + 1);
            break;
        }
        QString inlineValue;
        bool hasInline = false;
        if (a.startsWith(QLatin1String("--")) && a.contains(QLatin1Char('='))) {
            inlineValue = a.section(QLatin1Char('='), 1);
            a = a.section(QLatin1Char('='), 0, 0);
            hasInline = true;
        }
        auto value = [&](QString *out) -> bool {
            if (hasInline) {
                *out = inlineValue;
                return true;
            }
            if (i + 1 >= args.size())
                return false;
            *out = args.at(++i);
            return true;
        };

        if (a == QLatin1String("-p") || a == QLatin1String("--print")) {
            if (promptSet)
                return fail(QStringLiteral("-p given more than once"));
            if (!value(&r.prompt))
                return fail(QStringLiteral("-p needs a prompt"));
            promptSet = true;
        } else if (a == QLatin1String("-C") || a == QLatin1String("--directory")) {
            if (!value(&r.directory) || r.directory.isEmpty())
                return fail(QStringLiteral("%1 needs a directory").arg(a));
        } else if (a == QLatin1String("--model")) {
            if (!value(&r.model) || r.model.isEmpty())
                return fail(QStringLiteral("--model needs a value"));
            const QualifiedModel q = splitQualifiedModel(r.model);
            if (q.runtime) {
                if (r.runtime && *r.runtime != *q.runtime)
                    return fail(QStringLiteral("--model %1 names a different runtime than --runtime").arg(r.model));
                r.runtime = q.runtime;
                r.model = q.model;
                if (r.model.isEmpty())
                    return fail(QStringLiteral("--model needs a model after \"%1:\"").arg(runtimeName(*q.runtime)));
            }
        } else if (a == QLatin1String("--runtime")) {
            QString v;
            if (!value(&v) || v.isEmpty())
                return fail(QStringLiteral("--runtime needs a value"));
            const auto rt = parseRuntime(v);
            if (!rt)
                return fail(QStringLiteral("unknown runtime \"%1\" (expected claude, codex, gemini, local)").arg(v));
            if (r.runtime && *r.runtime != *rt)
                return fail(QStringLiteral("--runtime %1 conflicts with the runtime --model names").arg(v));
            r.runtime = rt;
        } else if (a == QLatin1String("--resume")) {
            QString v;
            if (!value(&v) || v.isEmpty())
                return fail(QStringLiteral("--resume needs RUNTIME:ID (list them with licode import sessions)"));
            Runtime rt;
            if (!parseSessionReference(v, &rt, &r.resumeId))
                return fail(QStringLiteral("--resume: \"%1\" is not RUNTIME:ID (e.g. claude:4f1c…)").arg(v));
            r.resumeRuntime = rt;
        } else if (a == QLatin1String("--effort")) {
            QString v;
            if (!value(&v) || v.isEmpty())
                return fail(QStringLiteral("--effort needs a value"));
            const auto effort = parseReasoningEffort(v);
            if (!effort)
                return fail(QStringLiteral("unknown reasoning effort \"%1\" (expected %2)")
                                .arg(v, reasoningEffortNames().join(QStringLiteral(", "))));
            r.effort = *effort;
        } else if (a == QLatin1String("--permission-mode")) {
            QString v;
            if (!value(&v))
                return fail(QStringLiteral("--permission-mode needs a value"));
            const auto mode = parsePermissionMode(v);
            if (!mode)
                return fail(QStringLiteral("unknown permission mode \"%1\" (expected %2)")
                                .arg(v, permissionModeNames().join(QStringLiteral(", "))));
            r.mode = *mode;
        } else if (a == QLatin1String("--output-format")) {
            QString v;
            if (!value(&v))
                return fail(QStringLiteral("--output-format needs a value"));
            if (v == QLatin1String("text"))
                r.format = OutputFormat::Text;
            else if (v == QLatin1String("json"))
                r.format = OutputFormat::Json;
            else if (v == QLatin1String("stream-json"))
                r.format = OutputFormat::StreamJson;
            else
                return fail(QStringLiteral("unknown output format \"%1\" (expected text, json, stream-json)").arg(v));
            formatSet = true;
        } else if (a == QLatin1String("--desktop")) {
            desktop = true;
        } else if (a == QLatin1String("-h") || a == QLatin1String("--help")) {
            help = true;
        } else if (a == QLatin1String("--version")) {
            version = true;
        } else if (a.startsWith(QLatin1Char('-')) && a.size() > 1) {
            return fail(QStringLiteral("unknown option \"%1\"").arg(a));
        } else {
            if (hasInline)
                return fail(QStringLiteral("unknown option \"%1\"").arg(args.at(i)));
            positional << a;
        }
    }

    if (help) {
        r.kind = Request::Kind::Help;
        return r;
    }
    if (version) {
        r.kind = Request::Kind::Version;
        return r;
    }

    if (!r.directory.isEmpty()) {
        r.directory = expandHome(r.directory);
        const QFileInfo dir(r.directory);
        if (!dir.exists())
            return fail(QStringLiteral("-C: \"%1\" does not exist").arg(r.directory));
        if (!dir.isDir())
            return fail(QStringLiteral("-C: \"%1\" is not a directory").arg(r.directory));
    }

    if (desktop) {
        if (promptSet)
            return fail(QStringLiteral("--desktop cannot be combined with -p"));
        if (formatSet)
            return fail(QStringLiteral("--output-format cannot be combined with --desktop"));
        if (!positional.isEmpty()) {
            if (!r.directory.isEmpty() || positional.size() > 1)
                return fail(QStringLiteral("--desktop takes at most one project folder"));
            const QString expanded = expandHome(positional.first());
            const QFileInfo fi(expanded);
            if (!fi.exists())
                return fail(QStringLiteral("\"%1\" does not exist").arg(positional.first()));
            if (!fi.isDir())
                return fail(QStringLiteral("\"%1\" is not a directory").arg(positional.first()));
            r.directory = expanded;
        }
        r.kind = Request::Kind::Desktop;
        return r;
    }

    if (r.resumeRuntime) {
        if (r.runtime && *r.runtime != *r.resumeRuntime)
            return fail(QStringLiteral("--resume names a %1 session but the runtime is %2")
                            .arg(runtimeName(*r.resumeRuntime), runtimeName(*r.runtime)));
        r.runtime = r.resumeRuntime;
    }
    if (promptSet) {
        if (r.prompt.trimmed().isEmpty())
            return fail(QStringLiteral("-p needs a non-empty prompt"));
        if (!positional.isEmpty())
            return fail(QStringLiteral("unexpected argument \"%1\" (the prompt is the value of -p)").arg(positional.first()));
        r.kind = Request::Kind::Print;
        return r;
    }

    if (formatSet)
        return fail(QStringLiteral("--output-format needs -p"));
    r.kind = Request::Kind::Interactive;
    if (positional.isEmpty())
        return r;

    if (!r.directory.isEmpty()) {
        // With -C, the remaining text is the prompt, whatever it looks like.
        r.prompt = positional.join(QLatin1Char(' '));
        return r;
    }

    const QString first = positional.first();
    if (isReservedSubcommand(first))
        return fail(QStringLiteral("\"%1\" is a subcommand: run \"licode %1\" on its own, or \"licode -C ./%1\" "
                                   "to open a folder of that name").arg(first));
    const QString expanded = expandHome(first);
    const QFileInfo fi(expanded);
    if (fi.isDir()) {
        r.directory = expanded;
        r.prompt = positional.mid(1).join(QLatin1Char(' '));
        return r;
    }
    if (looksLikePath(first)) {
        if (fi.exists())
            return fail(QStringLiteral("\"%1\" is not a directory").arg(first));
        return fail(QStringLiteral("\"%1\" does not exist (to send it as a prompt, use: licode -C . \"%1\")").arg(first));
    }
    r.prompt = positional.join(QLatin1Char(' '));
    return r;
}

} // namespace licode::cli
