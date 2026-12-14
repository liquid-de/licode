// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "arguments.h"

#include <QFileInfo>

namespace licode::cli {

QString usageText()
{
    return QStringLiteral(
        "Usage:\n"
        "  licode -p PROMPT [options]   Run one headless turn and exit\n"
        "  licode doctor [--json]       Diagnose provider setup and exit\n"
        "  licode --help | --version\n"
        "\n"
        "Options for -p:\n"
        "  -C, --directory DIR          Project folder (default: current folder)\n"
        "  --model MODEL                Model to request from the runtime\n"
        "  --permission-mode MODE       manual (default), accept-edits, auto, plan, bypass\n"
        "  --output-format FORMAT       text (default), json, stream-json\n"
        "\n"
        "Headless runs deny every request that needs a person and keep the selected\n"
        "permission mode. Project configuration stays inactive (restricted launch).\n"
        "The interactive terminal arrives in Licode 0.1b.\n");
}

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

    bool promptSet = false, help = false, version = false;
    bool modeSet = false, formatSet = false;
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
        } else if (a == QLatin1String("--permission-mode")) {
            QString v;
            if (!value(&v))
                return fail(QStringLiteral("--permission-mode needs a value"));
            const auto mode = parsePermissionMode(v);
            if (!mode)
                return fail(QStringLiteral("unknown permission mode \"%1\" (expected %2)")
                                .arg(v, permissionModeNames().join(QStringLiteral(", "))));
            r.mode = *mode;
            modeSet = true;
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
        const QFileInfo dir(r.directory);
        if (!dir.exists())
            return fail(QStringLiteral("-C: \"%1\" does not exist").arg(r.directory));
        if (!dir.isDir())
            return fail(QStringLiteral("-C: \"%1\" is not a directory").arg(r.directory));
    }

    if (promptSet) {
        if (r.prompt.trimmed().isEmpty())
            return fail(QStringLiteral("-p needs a non-empty prompt"));
        if (!positional.isEmpty())
            return fail(QStringLiteral("unexpected argument \"%1\" (the prompt is the value of -p)").arg(positional.first()));
        r.kind = Request::Kind::Print;
        return r;
    }

    if (modeSet || formatSet)
        return fail(QStringLiteral("--permission-mode and --output-format need -p"));
    r.kind = Request::Kind::Interactive;
    return r;
}

} // namespace licode::cli
