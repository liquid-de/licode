// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// A fake `claude` for deterministic tests. It never contacts a provider.
//
//   claude --version          prints $FAKE_CLAUDE_VERSION ("2.1.346 (Claude Code)")
//   claude auth status --json prints $FAKE_CLAUDE_AUTH
//   claude -p ...             replays $FAKE_CLAUDE_FIXTURE
//
// Fixture format: the recorded protocol files in protocol/claude/<version>/
// (first line a header; then {"dir":"in"|"out","msg":{...}} lines and an
// {"exit":N} line). An "in" record waits for one line on stdin; an "out"
// record is written to stdout. A control_response is rewritten to answer the
// request id of the last control_request read from stdin. After the last
// record the fake reads stdin to EOF and exits with the recorded status.
//
// $FAKE_CLAUDE_LOG receives JSON lines: {"argv":[..],"cwd":".."} and
// {"stdin":".."} for every line read.
// $FAKE_CLAUDE_MODE: "noise" (stderr chatter, malformed and unknown stdout
// lines), "chunked" (output in small pieces), "crash" (exit 3 after the
// first message without a result), "hang" (never answer).

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>

#include <cstdio>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {

QByteArray g_logPath;

void logLine(const QJsonObject &o)
{
    if (g_logPath.isEmpty())
        return;
    QFile f(QString::fromLocal8Bit(g_logPath));
    if (f.open(QIODevice::Append))
        f.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
}

void out(const QByteArray &line, bool chunked)
{
    const QByteArray data = line + '\n';
    if (!chunked) {
        fwrite(data.constData(), 1, size_t(data.size()), stdout);
        fflush(stdout);
        return;
    }
    for (qsizetype i = 0; i < data.size(); i += 7) {
        fwrite(data.constData() + i, 1, size_t(qMin<qsizetype>(7, data.size() - i)), stdout);
        fflush(stdout);
        QThread::usleep(300);
    }
}

bool readLine(std::string &line)
{
    if (!std::getline(std::cin, line))
        return false;
    logLine({{QStringLiteral("stdin"), QString::fromStdString(line)}});
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    g_logPath = qgetenv("FAKE_CLAUDE_LOG");
    QJsonArray args;
    for (int i = 1; i < argc; ++i)
        args.append(QString::fromLocal8Bit(argv[i]));
    char cwd[4096] = {};
    if (!getcwd(cwd, sizeof cwd))
        cwd[0] = 0;
    logLine({{QStringLiteral("argv"), args}, {QStringLiteral("cwd"), QString::fromLocal8Bit(cwd)}});

    const QByteArray first = argc > 1 ? QByteArray(argv[1]) : QByteArray();
    if (first == "--version") {
        const QByteArray v = qEnvironmentVariableIsSet("FAKE_CLAUDE_VERSION") ? qgetenv("FAKE_CLAUDE_VERSION")
                                                                              : QByteArray("2.1.346 (Claude Code)");
        printf("%s\n", v.constData());
        return 0;
    }
    if (first == "auth") {
        const QByteArray a = qEnvironmentVariableIsSet("FAKE_CLAUDE_AUTH")
            ? qgetenv("FAKE_CLAUDE_AUTH")
            : QByteArray(R"({"loggedIn":true,"authMethod":"claude.ai","apiProvider":"firstParty",)"
                         R"("email":"person@example.invalid","orgName":"Example Org"})");
        printf("%s\n", a.constData());
        return 0;
    }

    const QByteArray mode = qgetenv("FAKE_CLAUDE_MODE");
    const bool chunked = mode == "chunked";
    const bool noise = mode == "noise";
    std::string line;

    if (mode == "hang") {
        while (readLine(line)) {
        }
        return 0;
    }

    QFile fixture(QString::fromLocal8Bit(qgetenv("FAKE_CLAUDE_FIXTURE")));
    if (!fixture.open(QIODevice::ReadOnly)) {
        fprintf(stderr, "fake claude: no fixture\n");
        return 70;
    }
    const QList<QByteArray> lines = fixture.readAll().split('\n');

    int exitCode = 0;
    QString lastRequestId;
    bool wroteOne = false;
    for (qsizetype i = 1; i < lines.size(); ++i) { // line 0 is the header
        if (lines.at(i).trimmed().isEmpty())
            continue;
        const QJsonObject rec = QJsonDocument::fromJson(lines.at(i)).object();
        if (rec.contains(QStringLiteral("exit"))) {
            exitCode = rec.value(QStringLiteral("exit")).toInt();
            continue;
        }
        const QString dir = rec.value(QStringLiteral("dir")).toString();
        QJsonObject msg = rec.value(QStringLiteral("msg")).toObject();
        if (dir == QLatin1String("in")) {
            if (!readLine(line))
                return exitCode;
            const QJsonObject got = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
            if (got.value(QStringLiteral("type")).toString() == QLatin1String("control_request"))
                lastRequestId = got.value(QStringLiteral("request_id")).toString();
            continue;
        }
        if (dir != QLatin1String("out"))
            continue;
        if (msg.value(QStringLiteral("type")).toString() == QLatin1String("control_response") && !lastRequestId.isEmpty()) {
            QJsonObject resp = msg.value(QStringLiteral("response")).toObject();
            resp.insert(QStringLiteral("request_id"), lastRequestId);
            msg.insert(QStringLiteral("response"), resp);
        }
        if (noise) {
            fprintf(stderr, "fake claude: some diagnostic chatter %lld\n", static_cast<long long>(i));
            fflush(stderr);
            out("this line is not json {", false);
            out(R"({"type":"future_event_type","detail":{"x":1}})", false);
        }
        out(QJsonDocument(msg).toJson(QJsonDocument::Compact), chunked);
        if (mode == "crash" && wroteOne)
            return 3;
        wroteOne = true;
    }
    while (readLine(line)) {
    }
    return exitCode;
}
