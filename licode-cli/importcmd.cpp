// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "importcmd.h"

#include "exitcode.h"
#include "import/runtimestores.h"
#include "output.h"

#include <QJsonArray>
#include <QProcessEnvironment>

namespace licode::cli {

namespace {

QString shortDate(const QString &iso)
{
    // "2026-12-19T15:04:05.123Z" -> "2026-12-19 15:04"
    QString s = iso.left(16);
    s.replace(QLatin1Char('T'), QLatin1Char(' '));
    return s;
}

QString pad(const QString &s, int width)
{
    return s.size() >= width ? s.left(width) : s + QString(width - s.size(), QLatin1Char(' '));
}

} // namespace

int runImport(const Request &req)
{
    const RuntimeStores stores = RuntimeStores::fromEnvironment(QProcessEnvironment::systemEnvironment());
    if (stores.claudeHome.isEmpty()) {
        diagnostic(QStringLiteral("HOME is not set"));
        return ExitFailure;
    }

    if (req.importWhat == QLatin1String("show")) {
        Runtime runtime;
        QString id, error;
        parseSessionReference(req.importRef, &runtime, &id);
        const auto t = readImportedTranscript(stores, runtime, id, &error);
        if (!t) {
            diagnostic(error);
            return ExitInvalidArguments;
        }
        if (req.importJson) {
            writeJsonLine(t->toJson());
            return ExitSuccess;
        }
        QString out = QStringLiteral("%1 session %2\n").arg(runtimeTitle(runtime), id);
        if (!t->session.title.isEmpty())
            out += QStringLiteral("  %1\n").arg(t->session.title);
        out += QStringLiteral("  project: %1%2\n\n")
                   .arg(tildePath(t->session.project), t->session.projectExists ? QString() : QStringLiteral(" (missing)"));
        for (const TranscriptEntry &e : t->entries) {
            if (e.role == QLatin1String("tool"))
                out += QStringLiteral("  ⚙ %1 %2\n").arg(e.tool, e.text.left(200));
            else
                out += QStringLiteral("%1:\n%2\n\n").arg(e.role == QLatin1String("user") ? QStringLiteral("You") : runtimeTitle(runtime), e.text);
        }
        if (t->truncated)
            out += QStringLiteral("(the rest is not shown: the transcript is longer than Licode reads)\n");
        out += QStringLiteral("\nContinue it with: licode --resume %1:%2\n").arg(runtimeName(runtime), id);
        writeStdout(out.toUtf8());
        return ExitSuccess;
    }

    if (req.importWhat == QLatin1String("skills")) {
        QList<ImportedSkill> skills = listImportedSkills(stores);
        if (req.runtime) {
            skills.erase(std::remove_if(skills.begin(), skills.end(),
                                        [&](const ImportedSkill &s) { return !s.availableTo.contains(*req.runtime); }),
                         skills.end());
        }
        if (req.importJson) {
            QJsonArray a;
            for (const ImportedSkill &s : skills)
                a.append(s.toJson());
            writeJsonLine({{QStringLiteral("skills"), a}});
            return ExitSuccess;
        }
        if (skills.isEmpty()) {
            writeStdout("No user-level skills found in ~/.claude/skills, ~/.codex/skills or ~/.agents/skills.\n");
            return ExitSuccess;
        }
        QString out;
        for (const ImportedSkill &s : skills) {
            QStringList to;
            for (Runtime r : s.availableTo)
                to << runtimeName(r);
            out += QStringLiteral("%1  %2  [%3]\n").arg(pad(s.name, 28), pad(s.source, 18), to.join(QLatin1Char(',')));
            if (!s.description.isEmpty())
                out += QStringLiteral("    %1\n").arg(s.description.left(160));
        }
        writeStdout(out.toUtf8());
        return ExitSuccess;
    }

    const QList<ImportedSession> sessions = listImportedSessions(stores, req.runtime);
    if (req.importWhat == QLatin1String("projects")) {
        const QList<ImportedProject> projects = importedProjects(sessions);
        if (req.importJson) {
            QJsonArray a;
            for (const ImportedProject &p : projects)
                a.append(p.toJson());
            writeJsonLine({{QStringLiteral("projects"), a}});
            return ExitSuccess;
        }
        QString out;
        for (const ImportedProject &p : projects) {
            QStringList rts;
            for (Runtime r : p.runtimes)
                rts << runtimeName(r);
            out += QStringLiteral("%1  %2  %3 session%4  %5%6\n")
                       .arg(shortDate(p.lastActivity), pad(rts.join(QLatin1Char(',')), 12))
                       .arg(p.sessions, 4)
                       .arg(p.sessions == 1 ? QStringLiteral(" ") : QStringLiteral("s"),
                            tildePath(p.path), p.exists ? QString() : QStringLiteral(" (missing)"));
        }
        if (out.isEmpty())
            out = QStringLiteral("No Claude Code or Codex projects found.\n");
        writeStdout(out.toUtf8());
        return ExitSuccess;
    }

    if (req.importJson) {
        QJsonArray a;
        for (const ImportedSession &s : sessions)
            a.append(s.toJson());
        writeJsonLine({{QStringLiteral("sessions"), a}});
        return ExitSuccess;
    }
    QString out;
    for (const ImportedSession &s : sessions) {
        out += QStringLiteral("%1  %2  %3\n    %4  %5\n")
                   .arg(shortDate(s.updatedAt.isEmpty() ? s.startedAt : s.updatedAt), pad(runtimeName(s.runtime), 6),
                        s.title.isEmpty() ? QStringLiteral("(untitled)") : s.title,
                        runtimeName(s.runtime) + QLatin1Char(':') + s.id, tildePath(s.project));
    }
    if (out.isEmpty())
        out = QStringLiteral("No Claude Code or Codex sessions found.\n");
    else
        out += QStringLiteral("\nShow one with `licode import show RUNTIME:ID`; continue it with `licode --resume RUNTIME:ID`.\n");
    writeStdout(out.toUtf8());
    return ExitSuccess;
}

} // namespace licode::cli
