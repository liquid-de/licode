// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// A fake `codex` for deterministic tests. It never contacts a provider and
// never writes outside $FAKE_CODEX_LOG.
//
//   codex --version     prints "codex-cli $FAKE_CODEX_VERSION" (0.178.0)
//   codex app-server    JSON-RPC over stdio, as below
//
// The handshake is answered generically: initialize, model/list (two
// synthetic models), account/read ($FAKE_CODEX_ACCOUNT, by default a ChatGPT
// account with an email address the tests check never leaks),
// skills/extraRoots/set, and thread/start or thread/fork (the recorded
// thread/start result of the fixture when there is one, with the thread
// marked ephemeral unless $FAKE_CODEX_NOT_EPHEMERAL is set).
//
// Each turn/start replays the next turn of $FAKE_CODEX_FIXTURE, a recorded
// file in protocol/codex/<version>/fixtures/: every record after the
// recorded turn/start up to the recorded turn/completed. "out" records are
// written to stdout (a response's id rewritten to the id Licode used for the
// same request); an "in" record waits for one line from stdin (an approval
// reply or turn/interrupt). A turn without turn/completed in a fixture whose
// recorded exit status is not 0 ends the process (runtime-exit). Without a
// fixture a turn streams "Hello from fake Codex." and completes.
//
// $FAKE_CODEX_LOG receives JSON lines {"argv":..,"cwd":..,"env":{..}} and
// {"stdin":..} for every line read. Like the fake claude, settings may
// also come from $HOME/../fake-codex.json (written by tests/testutil.h),
// because Licode passes the runtime an allowlisted environment.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QThread>

#include <cstdio>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {

QJsonObject g_settings;
QFile g_log;

QString setting(const char *name, const QString &fallback = {})
{
    const QString key = QString::fromLatin1(name);
    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (env.contains(key))
        return env.value(key);
    if (g_settings.contains(key))
        return g_settings.value(key).toString();
    return fallback;
}

void logLine(const QJsonObject &o)
{
    if (!g_log.isOpen())
        return;
    g_log.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
    g_log.flush();
}

void out(const QJsonObject &o)
{
    const QByteArray line = QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
    fwrite(line.constData(), 1, size_t(line.size()), stdout);
    fflush(stdout);
}

// One line from stdin; false at EOF.
bool readLine(QJsonObject *msg)
{
    std::string line;
    if (!std::getline(std::cin, line))
        return false;
    const QByteArray bytes = QByteArray::fromStdString(line);
    logLine({{QStringLiteral("stdin"), QString::fromUtf8(bytes)}});
    *msg = QJsonDocument::fromJson(bytes).object();
    return true;
}

struct Record {
    QString dir;
    QJsonObject msg;
};

QList<Record> g_records;
int g_exitStatus = 0;
QList<QList<Record>> g_turns;
QJsonObject g_threadResult;

void loadFixture(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        fprintf(stderr, "fake codex: cannot read %s\n", qPrintable(path));
        ::_exit(70);
    }
    for (const QByteArray &line : f.readAll().split('\n')) {
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        if (o.contains(QStringLiteral("exit")))
            g_exitStatus = o.value(QStringLiteral("exit")).toInt();
        if (o.contains(QStringLiteral("msg")))
            g_records.append({o.value(QStringLiteral("dir")).toString(), o.value(QStringLiteral("msg")).toObject()});
    }
    QList<Record> *turn = nullptr;
    QMap<int, QString> recordedMethods;
    for (const Record &r : g_records) {
        const QString method = r.msg.value(QStringLiteral("method")).toString();
        if (r.dir == QLatin1String("in") && r.msg.contains(QStringLiteral("id")) && !method.isEmpty())
            recordedMethods.insert(r.msg.value(QStringLiteral("id")).toInt(), method);
        if (r.dir == QLatin1String("out") && r.msg.contains(QStringLiteral("result"))
            && recordedMethods.value(r.msg.value(QStringLiteral("id")).toInt()) == QLatin1String("thread/start")
            && g_threadResult.isEmpty())
            g_threadResult = r.msg.value(QStringLiteral("result")).toObject();
        if (r.dir == QLatin1String("in") && (method == QLatin1String("turn/start") || method == QLatin1String("thread/compact/start"))) {
            g_turns.append(QList<Record>());
            turn = &g_turns.last();
            turn->append(r); // the recorded request, for its id
            continue;
        }
        if (!turn)
            continue;
        turn->append(r);
        if (r.dir == QLatin1String("out") && method == QLatin1String("turn/completed"))
            turn = nullptr; // what follows in the fixture is not replayed
    }
}

QJsonObject syntheticThread(const QJsonObject &params, const QString &id)
{
    return {{QStringLiteral("thread"),
             QJsonObject{{QStringLiteral("id"), id},
                         {QStringLiteral("ephemeral"), true},
                         {QStringLiteral("cwd"), params.value(QStringLiteral("cwd"))},
                         {QStringLiteral("model"), QStringLiteral("gpt-fake-1")}}},
            {QStringLiteral("model"), params.value(QStringLiteral("model")).toString(QStringLiteral("gpt-fake-1"))},
            {QStringLiteral("approvalPolicy"), params.value(QStringLiteral("approvalPolicy"))},
            {QStringLiteral("sandbox"), QJsonObject{{QStringLiteral("type"), QStringLiteral("readOnly")}}},
            {QStringLiteral("reasoningEffort"), QStringLiteral("medium")}};
}

QJsonObject modelList()
{
    auto effort = [](const char *e) { return QJsonObject{{QStringLiteral("reasoningEffort"), QString::fromLatin1(e)}}; };
    return {{QStringLiteral("data"),
             QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("gpt-fake-1")},
                                    {QStringLiteral("model"), QStringLiteral("gpt-fake-1")},
                                    {QStringLiteral("displayName"), QStringLiteral("GPT Fake 1")},
                                    {QStringLiteral("description"), QStringLiteral("The default fake model")},
                                    {QStringLiteral("isDefault"), true},
                                    {QStringLiteral("hidden"), false},
                                    {QStringLiteral("supportedReasoningEfforts"),
                                     QJsonArray{effort("low"), effort("medium"), effort("high"), effort("ultra")}}},
                        QJsonObject{{QStringLiteral("id"), QStringLiteral("gpt-fake-mini")},
                                    {QStringLiteral("model"), QStringLiteral("gpt-fake-mini")},
                                    {QStringLiteral("displayName"), QStringLiteral("GPT Fake Mini")},
                                    {QStringLiteral("description"), QStringLiteral("A small fake model")},
                                    {QStringLiteral("isDefault"), false},
                                    {QStringLiteral("hidden"), false},
                                    {QStringLiteral("supportedReasoningEfforts"), QJsonArray{effort("low")}}},
                        QJsonObject{{QStringLiteral("id"), QStringLiteral("gpt-fake-hidden")},
                                    {QStringLiteral("model"), QStringLiteral("gpt-fake-hidden")},
                                    {QStringLiteral("hidden"), true}}}},
            {QStringLiteral("nextCursor"), QJsonValue::Null}};
}

// A turn without a fixture.
void syntheticTurn(const QJsonValue &requestId, const QString &threadId, int n)
{
    const QString turnId = QStringLiteral("fake-turn-%1").arg(n);
    const QJsonObject turn{{QStringLiteral("id"), turnId}, {QStringLiteral("status"), QStringLiteral("inProgress")},
                           {QStringLiteral("items"), QJsonArray{}}, {QStringLiteral("error"), QJsonValue::Null}};
    out({{QStringLiteral("id"), requestId}, {QStringLiteral("result"), QJsonObject{{QStringLiteral("turn"), turn}}}});
    out({{QStringLiteral("method"), QStringLiteral("turn/started")},
         {QStringLiteral("params"), QJsonObject{{QStringLiteral("threadId"), threadId}, {QStringLiteral("turn"), turn}}}});
    const QString image = setting("FAKE_CODEX_IMAGE");
    if (!image.isEmpty()) {
        out({{QStringLiteral("method"), QStringLiteral("item/completed")},
             {QStringLiteral("params"), QJsonObject{
                 {QStringLiteral("threadId"), threadId}, {QStringLiteral("turnId"), turnId},
                 {QStringLiteral("item"), QJsonObject{{QStringLiteral("type"), QStringLiteral("imageGeneration")},
                                                      {QStringLiteral("id"), QStringLiteral("fake-image")},
                                                      {QStringLiteral("status"), QStringLiteral("completed")},
                                                      {QStringLiteral("result"), image}}}}}});
    }
    const QString item = QStringLiteral("msg-%1").arg(n);
    for (const char *d : {"Hello ", "from fake ", "Codex."})
        out({{QStringLiteral("method"), QStringLiteral("item/agentMessage/delta")},
             {QStringLiteral("params"), QJsonObject{{QStringLiteral("threadId"), threadId}, {QStringLiteral("turnId"), turnId},
                                                    {QStringLiteral("itemId"), item},
                                                    {QStringLiteral("delta"), QString::fromLatin1(d)}}}});
    out({{QStringLiteral("method"), QStringLiteral("item/completed")},
         {QStringLiteral("params"),
          QJsonObject{{QStringLiteral("threadId"), threadId}, {QStringLiteral("turnId"), turnId},
                      {QStringLiteral("item"), QJsonObject{{QStringLiteral("type"), QStringLiteral("agentMessage")},
                                                           {QStringLiteral("id"), item},
                                                           {QStringLiteral("text"), QStringLiteral("Hello from fake Codex.")}}}}}});
    auto tokens = [](int in, int outTokens) {
        return QJsonObject{{QStringLiteral("totalTokens"), in + outTokens}, {QStringLiteral("inputTokens"), in},
                           {QStringLiteral("cachedInputTokens"), 0}, {QStringLiteral("outputTokens"), outTokens},
                           {QStringLiteral("reasoningOutputTokens"), 0}};
    };
    out({{QStringLiteral("method"), QStringLiteral("thread/tokenUsage/updated")},
         {QStringLiteral("params"),
          QJsonObject{{QStringLiteral("threadId"), threadId}, {QStringLiteral("turnId"), turnId},
                      {QStringLiteral("tokenUsage"), QJsonObject{{QStringLiteral("total"), tokens(10 * n, 5 * n)},
                                                                 {QStringLiteral("last"), tokens(10, 5)}}}}}});
    QJsonObject done = turn;
    done.insert(QStringLiteral("status"), QStringLiteral("completed"));
    out({{QStringLiteral("method"), QStringLiteral("turn/completed")},
         {QStringLiteral("params"), QJsonObject{{QStringLiteral("threadId"), threadId}, {QStringLiteral("turn"), done}}}});
}

// Replays one recorded turn. Returns false when the process should end.
bool replayTurn(const QList<Record> &turn, const QJsonValue &requestId)
{
    // recorded request id -> the id Licode used for the same request
    QMap<int, QJsonValue> ids;
    ids.insert(turn.first().msg.value(QStringLiteral("id")).toInt(), requestId);
    bool completed = false;
    for (int i = 1; i < turn.size(); ++i) {
        const Record &r = turn.at(i);
        if (r.dir == QLatin1String("in")) {
            QJsonObject got;
            if (!readLine(&got))
                return false;
            if (r.msg.contains(QStringLiteral("method")) && r.msg.contains(QStringLiteral("id")))
                ids.insert(r.msg.value(QStringLiteral("id")).toInt(), got.value(QStringLiteral("id")));
            if (got.value(QStringLiteral("method")).toString() != r.msg.value(QStringLiteral("method")).toString())
                logLine({{QStringLiteral("mismatch"), QJsonObject{{QStringLiteral("expected"), r.msg}, {QStringLiteral("got"), got}}}});
            continue;
        }
        QJsonObject msg = r.msg;
        const bool isResponse = !msg.contains(QStringLiteral("method")) && msg.contains(QStringLiteral("id"));
        if (isResponse) {
            const int recorded = msg.value(QStringLiteral("id")).toInt();
            if (!ids.contains(recorded))
                continue; // the answer to a request Licode did not send
            msg.insert(QStringLiteral("id"), ids.value(recorded));
        }
        out(msg);
        if (msg.value(QStringLiteral("method")).toString() == QLatin1String("turn/completed"))
            completed = true;
    }
    if (!completed && g_exitStatus != 0) {
        QThread::msleep(100);
        ::_exit(1); // the runtime dies in the middle of the turn
    }
    return true;
}

int appServer()
{
    const QString fixture = setting("FAKE_CODEX_FIXTURE");
    if (!fixture.isEmpty())
        loadFixture(fixture);
    const QString account = setting(
        "FAKE_CODEX_ACCOUNT",
        QStringLiteral("{\"account\":{\"type\":\"chatgpt\",\"email\":\"fake.user@example.com\",\"planType\":\"plus\"},"
                       "\"requiresOpenaiAuth\":true}"));
    QString threadId = QStringLiteral("fake-thread-1");
    int turnIndex = 0;
    QJsonObject msg;
    while (readLine(&msg)) {
        const QString method = msg.value(QStringLiteral("method")).toString();
        const QJsonValue id = msg.value(QStringLiteral("id"));
        const QJsonObject params = msg.value(QStringLiteral("params")).toObject();
        if (method == QLatin1String("initialize")) {
            const QString client = params.value(QStringLiteral("clientInfo")).toObject().value(QStringLiteral("name")).toString();
            out({{QStringLiteral("id"), id},
                 {QStringLiteral("result"),
                  QJsonObject{{QStringLiteral("userAgent"),
                               QStringLiteral("%1/%2 (fake)").arg(client, setting("FAKE_CODEX_VERSION", QStringLiteral("0.178.0")))},
                              {QStringLiteral("codexHome"), QStringLiteral("/fake/codex-home")}}}});
        } else if (method == QLatin1String("initialized")) {
        } else if (method == QLatin1String("model/list")) {
            QJsonObject models = modelList();
            if (!setting("FAKE_CODEX_PAGINATE_MODELS").isEmpty()) {
                QJsonArray page = models.value(QStringLiteral("data")).toArray();
                if (params.value(QStringLiteral("cursor")) == QLatin1String("second-page")) {
                    page.removeFirst();
                } else {
                    page = QJsonArray{page.first()};
                    models.insert(QStringLiteral("nextCursor"), QStringLiteral("second-page"));
                }
                models.insert(QStringLiteral("data"), page);
            }
            out({{QStringLiteral("id"), id}, {QStringLiteral("result"), models}});
        } else if (method == QLatin1String("account/read")) {
            out({{QStringLiteral("id"), id}, {QStringLiteral("result"), QJsonDocument::fromJson(account.toUtf8()).object()}});
        } else if (method == QLatin1String("account/rateLimits/read")) {
            const QJsonObject limits = QJsonDocument::fromJson(R"({
                "rateLimits": {
                    "limitId": "codex", "planType": "plus",
                    "primary": {"usedPercent": 27, "windowDurationMins": 300, "resetsAt": 4070908800},
                    "secondary": {"usedPercent": 4, "windowDurationMins": 10080, "resetsAt": 4070995200},
                    "credits": {"balance": "0", "unlimited": false, "hasCredits": false}
                },
                "rateLimitsByLimitId": {
                    "gpt-fake-mini": {
                        "limitId": "gpt-fake-mini", "limitName": "Fake Mini", "normalModelSlug": "gpt-fake-mini",
                        "primary": {"usedPercent": 45, "windowDurationMins": 300, "resetsAt": 4070908800}
                    }
                }
            })").object();
            out({{QStringLiteral("id"), id}, {QStringLiteral("result"), limits}});
        } else if (method == QLatin1String("skills/extraRoots/set")) {
            out({{QStringLiteral("id"), id}, {QStringLiteral("result"), QJsonObject{}}});
        } else if (method == QLatin1String("thread/start") || method == QLatin1String("thread/fork") || method == QLatin1String("thread/resume")) {
            if (!setting("FAKE_CODEX_THREAD_ERROR").isEmpty()) {
                out({{QStringLiteral("id"), id},
                     {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), -32600},
                                                           {QStringLiteral("message"), setting("FAKE_CODEX_THREAD_ERROR")}}}});
                continue;
            }
            QJsonObject result = g_threadResult.isEmpty() ? syntheticThread(params, threadId) : g_threadResult;
            QJsonObject thread = result.value(QStringLiteral("thread")).toObject();
            thread.insert(QStringLiteral("ephemeral"), method != QLatin1String("thread/resume") && params.value(QStringLiteral("ephemeral")).toBool(true) && setting("FAKE_CODEX_NOT_EPHEMERAL").isEmpty());
            if (method == QLatin1String("thread/resume"))
                thread.insert(QStringLiteral("id"), params.value(QStringLiteral("threadId")));
            if (method == QLatin1String("thread/fork"))
                thread.insert(QStringLiteral("forkedFromId"), params.value(QStringLiteral("threadId")));
            result.insert(QStringLiteral("thread"), thread);
            threadId = thread.value(QStringLiteral("id")).toString();
            out({{QStringLiteral("id"), id}, {QStringLiteral("result"), result}});
        } else if (method == QLatin1String("thread/revert")) {
            if (!setting("FAKE_CODEX_REVERT_ERROR").isEmpty() || params.value(QStringLiteral("threadId")) != threadId
                || params.value(QStringLiteral("beforeTurnId")).toString().isEmpty()) {
                out({{QStringLiteral("id"), id}, {QStringLiteral("error"), QJsonObject{
                    {QStringLiteral("code"), -32600}, {QStringLiteral("message"), QStringLiteral("cannot revert")}}}});
            } else {
                out({{QStringLiteral("id"), id}, {QStringLiteral("result"), syntheticThread(params, threadId)}});
            }
        } else if (method == QLatin1String("turn/start") || method == QLatin1String("thread/compact/start")) {
            if (turnIndex < g_turns.size()) {
                if (!replayTurn(g_turns.at(turnIndex++), id))
                    break;
            } else {
                syntheticTurn(id, threadId, ++turnIndex);
            }
        } else if (method == QLatin1String("turn/interrupt")) {
            out({{QStringLiteral("id"), id}, {QStringLiteral("result"), QJsonObject{}}});
        } else if (!method.isEmpty() && msg.contains(QStringLiteral("id"))) {
            out({{QStringLiteral("id"), id},
                 {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), -32601},
                                                       {QStringLiteral("message"), QStringLiteral("fake codex: unknown method")}}}});
        }
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString home = QProcessEnvironment::systemEnvironment().value(QStringLiteral("HOME"));
    QFile cfg(home + QStringLiteral("/../fake-codex.json"));
    if (!home.isEmpty() && cfg.open(QIODevice::ReadOnly))
        g_settings = QJsonDocument::fromJson(cfg.readAll()).object();

    const QStringList args = app.arguments().mid(1);
    const QString logPath = setting("FAKE_CODEX_LOG");
    if (!logPath.isEmpty()) {
        g_log.setFileName(logPath);
        if (g_log.open(QIODevice::Append)) {
            QJsonObject env;
            const QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
            for (const QString &k : e.keys())
                env.insert(k, e.value(k));
            logLine({{QStringLiteral("argv"), QJsonArray::fromStringList(args)},
                     {QStringLiteral("cwd"), QDir::currentPath()},
                     {QStringLiteral("env"), env}});
        }
    }

    if (args == QStringList{QStringLiteral("--version")}) {
        const QString v = setting("FAKE_CODEX_VERSION", QStringLiteral("0.178.0"));
        printf("codex-cli %s\n", qPrintable(v));
        return 0;
    }
    if (args == QStringList{QStringLiteral("app-server")}
        || (args.value(0) == QLatin1String("app-server") && !setting("FAKE_CODEX_IMAGE").isEmpty()))
        return appServer();
    fprintf(stderr, "fake codex: unsupported arguments\n");
    return 2;
}
