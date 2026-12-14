// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "claudeprobe.h"

#include "redactor.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>

namespace licode {

namespace {

struct Captured {
    bool ok = false;
    int exitCode = -1;
    QByteArray out;
    QString error;
};

Captured runNeutral(const QString &exe, const QStringList &args, int timeoutMs, const QProcessEnvironment &env)
{
    Captured c;
    QProcess p;
    p.setProgram(exe);
    p.setArguments(args);
    p.setWorkingDirectory(QDir::rootPath());
    p.setProcessEnvironment(env);
    p.setStandardInputFile(QProcess::nullDevice());
    p.start(QIODevice::ReadOnly);
    if (!p.waitForStarted(timeoutMs)) {
        c.error = QStringLiteral("could not start: %1").arg(p.errorString());
        return c;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(2000);
        c.error = QStringLiteral("did not finish within %1 s").arg(timeoutMs / 1000);
        return c;
    }
    c.exitCode = p.exitCode();
    c.out = p.readAllStandardOutput();
    c.ok = p.exitStatus() == QProcess::NormalExit;
    if (!c.ok)
        c.error = QStringLiteral("crashed");
    return c;
}

} // namespace

ClaudeVersionProbe probeClaudeVersion(const QString &executable, int timeoutMs, const QProcessEnvironment &env)
{
    ClaudeVersionProbe r;
    const Captured c = runNeutral(executable, {QStringLiteral("--version")}, timeoutMs, env);
    r.ran = c.ok;
    if (!c.ok) {
        r.error = c.error;
        return r;
    }
    r.rawOutput = Redactor::redact(QString::fromUtf8(c.out).section(QLatin1Char('\n'), 0, 0).trimmed().left(200));
    if (c.exitCode != 0) {
        r.error = QStringLiteral("exited with status %1").arg(c.exitCode);
        return r;
    }
    r.version = parseClaudeVersion(r.rawOutput);
    if (!r.version)
        r.error = QStringLiteral("unrecognised version output");
    return r;
}

ClaudeAuthProbe probeClaudeAuth(const QString &executable, int timeoutMs, const QProcessEnvironment &env)
{
    ClaudeAuthProbe r;
    const Captured c = runNeutral(executable, {QStringLiteral("auth"), QStringLiteral("status"), QStringLiteral("--json")},
                                  timeoutMs, env);
    r.ran = c.ok;
    if (!c.ok) {
        r.error = c.error;
        return r;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(c.out);
    if (!doc.isObject()) {
        r.error = c.exitCode == 0 ? QStringLiteral("unrecognised output")
                                  : QStringLiteral("exited with status %1").arg(c.exitCode);
        return r;
    }
    const QJsonObject o = doc.object();
    if (o.value(QStringLiteral("loggedIn")).isBool())
        r.loggedIn = o.value(QStringLiteral("loggedIn")).toBool();
    else
        r.error = QStringLiteral("output has no loggedIn field");
    r.authMethod = o.value(QStringLiteral("authMethod")).toString().left(40);
    r.apiProvider = o.value(QStringLiteral("apiProvider")).toString().left(40);
    return r;
}

} // namespace licode
