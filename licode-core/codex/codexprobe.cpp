// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "codex/codexprobe.h"

#include "codex/codexprotocol.h"
#include "redactor.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>

namespace licode {

CodexVersionProbe probeCodexVersion(const QString &executable, int timeoutMs, const QProcessEnvironment &env)
{
    CodexVersionProbe r;
    QProcess p;
    p.setProgram(executable);
    p.setArguments({QStringLiteral("--version")});
    p.setWorkingDirectory(QDir::rootPath());
    p.setProcessEnvironment(env);
    p.setStandardInputFile(QProcess::nullDevice());
    p.start(QIODevice::ReadOnly);
    if (!p.waitForStarted(timeoutMs)) {
        r.error = QStringLiteral("could not start: %1").arg(p.errorString());
        return r;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(2000);
        r.error = QStringLiteral("did not finish within %1 s").arg(timeoutMs / 1000);
        return r;
    }
    r.ran = p.exitStatus() == QProcess::NormalExit;
    r.rawOutput = Redactor::redact(QString::fromUtf8(p.readAllStandardOutput()).section(QLatin1Char('\n'), 0, 0)
                                       .trimmed().left(200));
    if (!r.ran || p.exitCode() != 0) {
        r.error = r.ran ? QStringLiteral("exited with status %1").arg(p.exitCode()) : QStringLiteral("crashed");
        return r;
    }
    r.version = parseCodexVersion(r.rawOutput);
    if (!r.version)
        r.error = QStringLiteral("unrecognised version output");
    return r;
}

QList<ModelInfo> parseCodexModelList(const QJsonObject &result)
{
    QList<ModelInfo> out;
    for (const QJsonValue &v : result.value(QStringLiteral("data")).toArray()) {
        const QJsonObject m = v.toObject();
        if (m.value(QStringLiteral("hidden")).toBool())
            continue;
        ModelInfo info;
        info.value = m.value(QStringLiteral("model")).toString();
        if (info.value.isEmpty())
            info.value = m.value(QStringLiteral("id")).toString();
        if (info.value.isEmpty() || info.value.size() > 200)
            continue;
        info.resolvedModel = info.value;
        info.displayName = Redactor::redact(m.value(QStringLiteral("displayName")).toString()).left(200);
        info.description = Redactor::redact(m.value(QStringLiteral("description")).toString()).left(500);
        info.isDefault = m.value(QStringLiteral("isDefault")).toBool();
        for (const QJsonValue &e : m.value(QStringLiteral("supportedReasoningEfforts")).toArray()) {
            // Efforts Licode has no name for ("ultra", "persistent", ...)
            // are not offered: "ultra" delegates to sub-agents (design.md,
            // "Runtime-native sub-agents").
            if (const auto parsed = parseReasoningEffort(e.toObject().value(QStringLiteral("reasoningEffort")).toString())) {
                if (!info.supportedEfforts.contains(*parsed))
                    info.supportedEfforts << *parsed;
            }
        }
        info.supportsEffort = !info.supportedEfforts.isEmpty();
        out.append(info);
    }
    return out;
}

CodexAccountProbe probeCodexAccount(const QString &executable, int timeoutMs, const QProcessEnvironment &env)
{
    CodexAccountProbe r;
    QProcess p;
    p.setProgram(executable);
    p.setArguments({QStringLiteral("app-server")});
    p.setWorkingDirectory(QDir::rootPath());
    p.setProcessEnvironment(env);
    p.start(QIODevice::ReadWrite);
    if (!p.waitForStarted(timeoutMs)) {
        r.error = QStringLiteral("could not start: %1").arg(p.errorString());
        return r;
    }
    auto send = [&p](const QJsonObject &m) { p.write(QJsonDocument(m).toJson(QJsonDocument::Compact) + '\n'); };
    send(codexInitializeRequest(1));
    send({{QStringLiteral("method"), QString::fromLatin1(codex::kInitialized)}});
    send({{QStringLiteral("id"), 2}, {QStringLiteral("method"), QString::fromLatin1(codex::kAccountRead)},
          {QStringLiteral("params"), QJsonObject{}}});
    send({{QStringLiteral("id"), 3}, {QStringLiteral("method"), QString::fromLatin1(codex::kModelList)},
          {QStringLiteral("params"), QJsonObject{}}});

    QDeadlineTimer deadline(timeoutMs);
    QByteArray buffer;
    bool haveAccount = false, haveModels = false;
    while (!(haveAccount && haveModels) && !deadline.hasExpired()) {
        if (!p.waitForReadyRead(int(qMax<qint64>(1, deadline.remainingTime()))))
            break;
        buffer += p.readAllStandardOutput();
        qsizetype nl;
        while ((nl = buffer.indexOf('\n')) >= 0) {
            const QJsonDocument doc = QJsonDocument::fromJson(buffer.left(nl));
            buffer.remove(0, nl + 1);
            const QJsonObject m = doc.object();
            const int id = m.value(QStringLiteral("id")).toInt(-1);
            if (id == 2) {
                haveAccount = true;
                if (m.contains(QStringLiteral("error"))) {
                    r.error = Redactor::redact(m.value(QStringLiteral("error")).toObject()
                                                   .value(QStringLiteral("message")).toString()).left(300);
                    continue;
                }
                const QJsonObject res = m.value(QStringLiteral("result")).toObject();
                const QJsonValue account = res.value(QStringLiteral("account"));
                r.loggedIn = account.isObject();
                r.accountType = account.toObject().value(QStringLiteral("type")).toString().left(40);
                r.requiresOpenaiAuth = res.value(QStringLiteral("requiresOpenaiAuth")).toBool();
            } else if (id == 3) {
                haveModels = true;
                if (m.contains(QStringLiteral("result"))) {
                    r.models = parseCodexModelList(m.value(QStringLiteral("result")).toObject());
                    r.modelsReported = true;
                }
            }
        }
    }
    r.ran = haveAccount;
    if (!haveAccount && r.error.isEmpty())
        r.error = QStringLiteral("Codex app-server did not answer account/read");
    p.closeWriteChannel();
    if (!p.waitForFinished(2000)) {
        p.terminate();
        if (!p.waitForFinished(2000))
            p.kill();
        p.waitForFinished(1000);
    }
    return r;
}

} // namespace licode
