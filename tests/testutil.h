// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "privatefiles.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>

#include <csignal>
#include <functional>

namespace testutil {

inline QString licode() { return QStringLiteral(LICODE_BIN); }
inline QString fakeClaude() { return QStringLiteral(FAKE_CLAUDE_BIN); }
inline QString fakeCodex() { return QStringLiteral(FAKE_CODEX_BIN); }
inline QString codexRecorded(const char *name)
{
    return QStringLiteral(CODEX_PROTOCOL_DIR "/fixtures/") + QLatin1StringView(name);
}
inline QString recorded(const char *name) { return QStringLiteral(PROTOCOL_DIR "/") + QLatin1StringView(name); }
inline QString synthetic(const char *name) { return QStringLiteral(SYNTHETIC_DIR "/") + QLatin1StringView(name); }

// A throwaway user: HOME and every XDG directory inside one temporary dir,
// plus a project folder and a log file for the fake claude.
struct Sandbox {
    QTemporaryDir root;
    QString home, config, project, log, codexLog;

    Sandbox()
    {
        home = root.filePath(QStringLiteral("home"));
        config = home + QStringLiteral("/.config");
        project = root.filePath(QStringLiteral("project"));
        log = root.filePath(QStringLiteral("fake-claude.log"));
        codexLog = root.filePath(QStringLiteral("fake-codex.log"));
        QDir().mkpath(home);
        // Give the fixture its own Git root even under a parent repository.
        QDir().mkpath(project + QStringLiteral("/.git"));
        // Discovery would otherwise find a real codex in /usr/bin (doctor
        // and runtime/check probe Codex too): use the fake everywhere.
        setCodexPath();
        // Doctor probes Ollama at its default localhost URL: a real one on the
        // machine would count as usable. Point it at a closed port.
        setProviderObject(QStringLiteral("local"),
                          QJsonObject{{QStringLiteral("ollamaUrl"), QStringLiteral("http://127.0.0.1:9")}});
    }

    QProcessEnvironment env() const
    {
        QProcessEnvironment e;
        e.insert(QStringLiteral("HOME"), home);
        e.insert(QStringLiteral("XDG_CONFIG_HOME"), config);
        e.insert(QStringLiteral("XDG_DATA_HOME"), home + QStringLiteral("/.local/share"));
        e.insert(QStringLiteral("XDG_STATE_HOME"), home + QStringLiteral("/.local/state"));
        e.insert(QStringLiteral("XDG_CACHE_HOME"), home + QStringLiteral("/.cache"));
        e.insert(QStringLiteral("PATH"), root.filePath(QStringLiteral("no-such-dir")));
        e.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
        e.insert(QStringLiteral("FAKE_CLAUDE_LOG"), log);
        e.insert(QStringLiteral("FAKE_CODEX_LOG"), codexLog);
        return e;
    }

    // providers.json with a Claude override, written the way Licode writes it.
    void setClaudePath(const QString &path) const { setProviderPath(QStringLiteral("claude"), path); }
    // Every test that may start Codex points it at the fake: discovery would
    // otherwise find a real codex in /usr/bin.
    void setCodexPath(const QString &path = fakeCodex()) const { setProviderPath(QStringLiteral("codex"), path); }

    void setProviderPath(const QString &provider, const QString &path) const
    {
        setProviderObject(provider, QJsonObject{{QStringLiteral("path"), path}});
    }

    void setProviderObject(const QString &provider, const QJsonObject &entry) const
    {
        const QString file = config + QStringLiteral("/licode/providers.json");
        QJsonObject o;
        QFile f(file);
        if (f.open(QIODevice::ReadOnly))
            o = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        o.insert(provider, entry);
        QString err;
        QVERIFY2(licode::PrivateFiles::writeJson(file, o, &err), qPrintable(err));
    }

    QList<QJsonObject> codexLogLines() const
    {
        QList<QJsonObject> out;
        QFile f(codexLog);
        if (!f.open(QIODevice::ReadOnly))
            return out;
        for (const QByteArray &l : f.readAll().split('\n')) {
            if (!l.trimmed().isEmpty())
                out << QJsonDocument::fromJson(l).object();
        }
        return out;
    }

    // The JSON-RPC messages Licode sent to the fake codex.
    QList<QJsonObject> codexRequests() const
    {
        QList<QJsonObject> out;
        for (const QJsonObject &l : codexLogLines()) {
            if (l.contains(QStringLiteral("stdin")))
                out << QJsonDocument::fromJson(l.value(QStringLiteral("stdin")).toString().toUtf8()).object();
        }
        return out;
    }

    void setSettings(const QJsonObject &o) const
    {
        QString err;
        QVERIFY2(licode::PrivateFiles::writeJson(config + QStringLiteral("/licode/settings.json"), o, &err), qPrintable(err));
    }

    // Lines the fake claude logged: {"argv":..,"cwd":..} and {"stdin":..}.
    QList<QJsonObject> fakeLog() const
    {
        QList<QJsonObject> out;
        QFile f(log);
        if (!f.open(QIODevice::ReadOnly))
            return out;
        for (const QByteArray &l : f.readAll().split('\n')) {
            if (!l.trimmed().isEmpty())
                out << QJsonDocument::fromJson(l).object();
        }
        return out;
    }

    QStringList filesUnder(const QString &dir) const
    {
        QStringList out;
        QDirIterator it(dir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                        QDirIterator::Subdirectories);
        while (it.hasNext())
            out << it.next();
        out.sort();
        return out;
    }
};

struct Run {
    int exitCode = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
    QList<QJsonObject> jsonLines() const
    {
        QList<QJsonObject> lines;
        for (const QByteArray &l : out.split('\n')) {
            if (!l.isEmpty())
                lines << QJsonDocument::fromJson(l).object();
        }
        return lines;
    }
};

// Licode strips FAKE_* from the runtime's environment; hand them to the
// fakes through $HOME/../fake-claude.json and fake-codex.json instead.
inline void writeFakeConfigs(const QProcessEnvironment &env)
{
    for (const char *prefix : {"FAKE_CLAUDE_", "FAKE_CODEX_"}) {
        QJsonObject fakeConfig;
        for (const QString &key : env.keys()) {
            if (key.startsWith(QLatin1StringView(prefix)))
                fakeConfig.insert(key, env.value(key));
        }
        const QString name = QLatin1StringView(prefix) == QLatin1String("FAKE_CLAUDE_") ? QStringLiteral("fake-claude.json")
                                                                                       : QStringLiteral("fake-codex.json");
        QFile cfg(env.value(QStringLiteral("HOME")) + QStringLiteral("/../") + name);
        if (cfg.open(QIODevice::WriteOnly | QIODevice::Truncate))
            cfg.write(QJsonDocument(fakeConfig).toJson(QJsonDocument::Compact));
    }
}

// Runs licode to completion. `onStarted`, if given, is called with the
// process once its stdout shows `waitFor` (used to send signals mid-run).
inline Run runLicode(const QStringList &args, const QProcessEnvironment &env, const QString &cwd,
                     const QByteArray &waitFor = {}, std::function<void(QProcess &)> onStarted = {})
{
    Run r;
    // Licode strips FAKE_CLAUDE_* from the runtime's environment; hand them
    // to the fake through $HOME/../fake-claude.json instead.
    writeFakeConfigs(env);
    QProcess p;
    p.setProgram(licode());
    p.setArguments(args);
    p.setProcessEnvironment(env);
    p.setWorkingDirectory(cwd);
    p.setStandardInputFile(QProcess::nullDevice());
    p.start();
    if (!p.waitForStarted(10000))
        return r;
    if (onStarted) {
        QByteArray seen;
        QElapsedTimer t;
        t.start();
        while (!seen.contains(waitFor) && t.elapsed() < 20000 && p.state() == QProcess::Running) {
            p.waitForReadyRead(200);
            seen += p.readAllStandardOutput();
        }
        r.out += seen;
        onStarted(p);
    }
    if (!p.waitForFinished(60000)) {
        p.kill();
        p.waitForFinished();
    }
    r.out += p.readAllStandardOutput();
    r.err = p.readAllStandardError();
    r.exitCode = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    return r;
}

} // namespace testutil
