// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "agentsession.h"
#include "config.h"
#include "local/ollamamanager.h"
#include "openai/geminiusagetracker.h"
#include "openai/openaicompatclient.h"
#include "openai/openaicompatession.h"
#include "openai/openterminalexecutor.h"
#include "privatefiles.h"
#include "redactor.h"
#include "skillsstore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QTimer>

#include <functional>

using namespace licode;

namespace {

// Minimal local HTTP/1.1 mock server for deterministic tests without network access.
class MockHttpServer : public QObject
{
    Q_OBJECT
public:
    struct Request {
        QByteArray method;
        QByteArray path;
        QMap<QByteArray, QByteArray> headers;
        QByteArray body;
    };

    using Handler = std::function<void(const Request &, QTcpSocket *)>;

    explicit MockHttpServer(QObject *parent = nullptr)
        : QObject(parent)
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *sock = m_server.nextPendingConnection()) {
                auto *buf = new QByteArray();
                connect(sock, &QTcpSocket::disconnected, sock, [sock, buf] {
                    delete buf;
                    sock->deleteLater();
                });
                connect(sock, &QTcpSocket::readyRead, sock, [this, sock, buf] {
                    buf->append(sock->readAll());
                    const qsizetype headerEnd = buf->indexOf("\r\n\r\n");
                    if (headerEnd < 0)
                        return;
                    const QByteArray headerPart = buf->left(headerEnd);
                    const QList<QByteArray> lines = headerPart.split('\n');
                    if (lines.isEmpty())
                        return;
                    const QList<QByteArray> first = lines.first().trimmed().split(' ');
                    if (first.size() < 2)
                        return;
                    Request req;
                    req.method = first.at(0);
                    req.path = first.at(1);
                    int contentLength = 0;
                    for (qsizetype i = 1; i < lines.size(); ++i) {
                        const qsizetype colon = lines.at(i).indexOf(':');
                        if (colon > 0) {
                            const QByteArray k = lines.at(i).left(colon).trimmed().toLower();
                            const QByteArray v = lines.at(i).mid(colon + 1).trimmed();
                            req.headers.insert(k, v);
                            if (k == QByteArrayLiteral("content-length"))
                                contentLength = v.toInt();
                        }
                    }
                    const QByteArray body = buf->mid(headerEnd + 4);
                    if (body.size() < contentLength)
                        return;
                    req.body = body.left(contentLength);
                    requests.append(req);
                    sock->disconnect(SIGNAL(readyRead()));
                    if (handler)
                        handler(req, sock);
                });
            }
        });
    }

    bool start() { return m_server.listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return m_server.serverPort(); }
    QUrl baseUrl(const QString &path = {}) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port()).arg(path));
    }

    static void sendJson(QTcpSocket *sock, int status, const QJsonObject &obj)
    {
        const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        QByteArray resp = QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(status)
            + QByteArrayLiteral(" OK\r\nContent-Type: application/json\r\nContent-Length: ")
            + QByteArray::number(payload.size()) + QByteArrayLiteral("\r\nConnection: close\r\n\r\n")
            + payload;
        sock->write(resp);
        sock->flush();
        sock->disconnectFromHost();
    }

    static void sendSse(QTcpSocket *sock, const QList<QByteArray> &chunks)
    {
        sock->write(QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"));
        for (const QByteArray &c : chunks)
            sock->write(c);
        sock->flush();
        sock->disconnectFromHost();
    }

    Handler handler;
    QList<Request> requests;

private:
    QTcpServer m_server;
};

} // namespace

class TestOpenAICompat : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void testRuntimeParsing();
    void testConfigPersistenceAndRedaction();
    void testSseStreamingAndToolCallAssembly();
    void testMultiTurnToolLoopAndPermissions();
    void testSideQuestionMessages();
    void testSideQuestionDuringTurn();
    void testOllamaManagerListPullCancelDelete();
    void testRepeatedToolCallGuard();
    void testWorkerPromptOmitsSkills();
    void testCapToolOutput();
    void testToolLimits();
    void testContextFullStopsTurn();
    void testHeadlessLocalCli();
    void testGeminiUsageTracker();
    void testGeminiSessionRequestUsage();
    void testGeminiModelClassification();
};

void TestOpenAICompat::testRuntimeParsing()
{
    QCOMPARE(parseRuntime(QStringLiteral("gemini")), std::optional<Runtime>(Runtime::Gemini));
    QCOMPARE(parseRuntime(QStringLiteral("local")), std::optional<Runtime>(Runtime::Local));
    QCOMPARE(parseRuntime(QStringLiteral("ollama")), std::optional<Runtime>(Runtime::Local));
    QCOMPARE(parseRuntime(QStringLiteral("open-webui")), std::optional<Runtime>(Runtime::Local));
    QCOMPARE(runtimeName(Runtime::Gemini), QStringLiteral("gemini"));
    QCOMPARE(runtimeTitle(Runtime::Gemini), QStringLiteral("Gemini"));
    QCOMPARE(runtimeName(Runtime::Local), QStringLiteral("local"));
    QCOMPARE(runtimeTitle(Runtime::Local), QStringLiteral("Local Models"));

    const QualifiedModel ollama = splitQualifiedModel(QStringLiteral("ollama:qwen2.5-coder:7b"));
    QCOMPARE(ollama.runtime, std::optional<Runtime>(Runtime::Local));
    QCOMPARE(ollama.model, QStringLiteral("qwen2.5-coder:7b"));

    const QualifiedModel gemini = splitQualifiedModel(QStringLiteral("gemini:gemini-2.5-flash"));
    QCOMPARE(gemini.runtime, std::optional<Runtime>(Runtime::Gemini));
    QCOMPARE(gemini.model, QStringLiteral("gemini-2.5-flash"));
}

void TestOpenAICompat::testConfigPersistenceAndRedaction()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString cfgDir = dir.path() + QStringLiteral("/licode");

    // URL validation checks.
    QVERIFY(validateEndpointUrl(QStringLiteral("http://127.0.0.1:11434")).isEmpty());
    QVERIFY(validateEndpointUrl(QStringLiteral("http://localhost:8080")).isEmpty());
    QVERIFY(validateEndpointUrl(QStringLiteral("http://[::1]:11434")).isEmpty());
    QVERIFY(validateEndpointUrl(QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai")).isEmpty());
    QVERIFY(!validateEndpointUrl(QStringLiteral("http://example.com/v1")).isEmpty());
    QVERIFY(!validateEndpointUrl(QStringLiteral("https://user:pass@example.com/v1")).isEmpty());
    QVERIFY(validateEndpointUrl(QString(), true).isEmpty());
    QVERIFY(!validateEndpointUrl(QString(), false).isEmpty());

    UserConfig cfg;
    cfg.geminiApiKey = QStringLiteral("test-gemini-secret-key-987654321");
    cfg.geminiBaseUrl = QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai");
    cfg.geminiDefaultModel = QStringLiteral("gemini-2.5-pro");
    cfg.localBackend = QStringLiteral("open-webui");
    cfg.ollamaUrl = QStringLiteral("http://127.0.0.1:11434");
    cfg.openWebUiUrl = QStringLiteral("http://127.0.0.1:8080");
    cfg.openWebUiApiKey = QStringLiteral("test-openwebui-secret-key-abcdef");
    cfg.openTerminalUrl = QStringLiteral("http://127.0.0.1:9999");
    cfg.openTerminalApiKey = QStringLiteral("test-openterminal-secret-xyz");
    cfg.geminiSystemPrompt = QStringLiteral("Gemini custom prompt");
    cfg.localSystemPrompt = QStringLiteral("Local custom prompt");

    QString err;
    QVERIFY2(saveUserSettings(cfg, &err, cfgDir), qPrintable(err));
    QVERIFY2(saveProviderSettings(cfg, &err, cfgDir), qPrintable(err));

    // Verify 0600 permissions on providers.json.
    const QFileInfo fi(cfgDir + QStringLiteral("/providers.json"));
    QVERIFY(fi.exists());
    const QFileDevice::Permissions perms = fi.permissions();
    QVERIFY(!(perms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                       | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)));

    Redactor::clearRegisteredSecrets();
    const UserConfig loaded = loadUserConfig(cfgDir);
    QVERIFY(loaded.problems.isEmpty());
    QCOMPARE(loaded.geminiApiKey, cfg.geminiApiKey);
    QCOMPARE(loaded.geminiDefaultModel, QStringLiteral("gemini-2.5-pro"));
    QCOMPARE(loaded.localBackend, QStringLiteral("open-webui"));
    QCOMPARE(loaded.openWebUiApiKey, cfg.openWebUiApiKey);
    QCOMPARE(loaded.openTerminalUrl, QStringLiteral("http://127.0.0.1:9999"));
    QCOMPARE(loaded.openTerminalApiKey, cfg.openTerminalApiKey);
    QCOMPARE(loaded.geminiSystemPrompt, QStringLiteral("Gemini custom prompt"));
    QCOMPARE(loaded.localSystemPrompt, QStringLiteral("Local custom prompt"));

    // Registered secrets must be redacted.
    QCOMPARE(Redactor::redact(QStringLiteral("Key is ") + cfg.geminiApiKey),
             QStringLiteral("Key is [REDACTED]"));
    QCOMPARE(Redactor::redact(QStringLiteral("OWUI ") + cfg.openWebUiApiKey),
             QStringLiteral("OWUI [REDACTED]"));
    QCOMPARE(Redactor::redact(QStringLiteral("OT ") + cfg.openTerminalApiKey),
             QStringLiteral("OT [REDACTED]"));
}

void TestOpenAICompat::testSseStreamingAndToolCallAssembly()
{
    MockHttpServer server;
    QVERIFY(server.start());

    server.handler = [](const MockHttpServer::Request &req, QTcpSocket *sock) {
        QCOMPARE(req.path, QByteArrayLiteral("/v1/chat/completions"));
        MockHttpServer::sendSse(sock, {
            QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"Hello \"}}]}\n\n"),
            QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"world\"}}]}\n\n"),
            QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{\\\"pa\"}}]}}]}\n\n"),
            QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"th\\\":\\\"README.md\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"),
            QByteArrayLiteral("data: [DONE]\n\n"),
        });
    };

    OpenAICompatClient client;
    QStringList deltas;
    QJsonObject usage;
    QString finishedReason;
    QString finishedText;
    QList<OpenAIToolCall> finishedCalls;

    connect(&client, &OpenAICompatClient::textDelta, this, [&](const QString &d) { deltas << d; });
    connect(&client, &OpenAICompatClient::usageReceived, this, [&](const QJsonObject &u) { usage = u; });
    connect(&client, &OpenAICompatClient::chatFinished, this,
            [&](const QString &reason, const QString &text, const QList<OpenAIToolCall> &calls) {
                finishedReason = reason;
                finishedText = text;
                finishedCalls = calls;
            });

    QSignalSpy finishedSpy(&client, &OpenAICompatClient::chatFinished);

    OpenAIChatRequest req;
    req.baseUrl = server.baseUrl(QStringLiteral("/v1"));
    req.model = QStringLiteral("qwen2.5-coder:7b");
    req.messages = QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                          {QStringLiteral("content"), QStringLiteral("hi")}}};
    client.sendChatCompletion(req);

    QVERIFY(finishedSpy.wait(5000));
    QCOMPARE(deltas, QStringList({QStringLiteral("Hello "), QStringLiteral("world")}));
    QCOMPARE(finishedText, QStringLiteral("Hello world"));
    QCOMPARE(finishedReason, QStringLiteral("tool_calls"));
    QCOMPARE(usage.value(QStringLiteral("prompt_tokens")).toInt(), 10);
    QCOMPARE(finishedCalls.size(), 1);
    QCOMPARE(finishedCalls.first().id, QStringLiteral("call_1"));
    QCOMPARE(finishedCalls.first().name, QStringLiteral("read_file"));
    QCOMPARE(finishedCalls.first().arguments, QStringLiteral("{\"path\":\"README.md\"}"));

    // Gemini style: two parallel calls, each complete in its own chunk, both at index 0.
    server.handler = [](const MockHttpServer::Request &, QTcpSocket *sock) {
        MockHttpServer::sendSse(sock, {
            QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"a\",\"type\":\"function\",\"function\":{\"name\":\"list_files\",\"arguments\":\"{}\"}}]}}]}\n\n"),
            QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"b\",\"type\":\"function\",\"function\":{\"name\":\"search_files\",\"arguments\":\"{\\\"q\\\":\\\"x\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"),
            QByteArrayLiteral("data: [DONE]\n\n"),
        });
    };
    client.sendChatCompletion(req);
    QVERIFY(finishedSpy.wait(5000));
    QCOMPARE(finishedCalls.size(), 2);
    QCOMPARE(finishedCalls.at(0).name, QStringLiteral("list_files"));
    QCOMPARE(finishedCalls.at(0).arguments, QStringLiteral("{}"));
    QCOMPARE(finishedCalls.at(1).id, QStringLiteral("b"));
    QCOMPARE(finishedCalls.at(1).name, QStringLiteral("search_files"));
    QCOMPARE(finishedCalls.at(1).arguments, QStringLiteral("{\"q\":\"x\"}"));
}

void TestOpenAICompat::testMultiTurnToolLoopAndPermissions()
{
    QTemporaryDir ws;
    QVERIFY(ws.isValid());
    {
        QFile f(ws.path() + QStringLiteral("/hello.txt"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("original line\n");
    }

    MockHttpServer server;
    QVERIFY(server.start());

    int chatTurn = 0;
    bool sigReplayed = false;
    QByteArray lastRequest;
    server.handler = [&](const MockHttpServer::Request &req, QTcpSocket *sock) {
        if (req.path == QByteArrayLiteral("/api/tags")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{
                {QStringLiteral("models"), QJsonArray{
                     QJsonObject{{QStringLiteral("name"), QStringLiteral("qwen2.5-coder:7b")},
                                 {QStringLiteral("size"), 4700000000.0}},
                 }},
            });
            return;
        }
        if (req.path == QByteArrayLiteral("/v1/chat/completions")) {
            lastRequest = req.body;
            ++chatTurn;
            if (chatTurn == 1) {
                // Turn 1: ask to write_file (requires approval in Manual mode).
                MockHttpServer::sendSse(sock, {
                    QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_w1\",\"type\":\"function\",\"extra_content\":{\"google\":{\"thought_signature\":\"sig-w1\"}},\"function\":{\"name\":\"write_file\",\"arguments\":\"{\\\"path\\\":\\\"created.txt\\\",\\\"content\\\":\\\"hi from tool\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"),
                    QByteArrayLiteral("data: [DONE]\n\n"),
                });
            } else if (chatTurn == 2) {
                // Turn 2: after write_file completes, return final text.
                // The thought signature from turn 1 is sent back with its call.
                const QJsonArray msgs = QJsonDocument::fromJson(req.body).object().value(QStringLiteral("messages")).toArray();
                bool replayed = false;
                for (const QJsonValue &m : msgs) {
                    for (const QJsonValue &tc : m.toObject().value(QStringLiteral("tool_calls")).toArray()) {
                        if (tc[QStringLiteral("id")].toString() == QLatin1String("call_w1"))
                            replayed = tc[QStringLiteral("extra_content")][QStringLiteral("google")][QStringLiteral("thought_signature")].toString() == QLatin1String("sig-w1");
                    }
                }
                sigReplayed = replayed;
                MockHttpServer::sendSse(sock, {
                    QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"File created!\"},\"finish_reason\":\"stop\"}]}\n\n"),
                    QByteArrayLiteral("data: [DONE]\n\n"),
                });
            } else if (chatTurn == 3) {
                // Turn 3 (Plan mode): attempt write_file -> should be auto-denied!
                MockHttpServer::sendSse(sock, {
                    QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_w2\",\"type\":\"function\",\"function\":{\"name\":\"write_file\",\"arguments\":\"{\\\"path\\\":\\\"blocked.txt\\\",\\\"content\\\":\\\"nope\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"),
                    QByteArrayLiteral("data: [DONE]\n\n"),
                });
            } else if (chatTurn == 4) {
                MockHttpServer::sendSse(sock, {
                    QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"Understood, plan mode.\"},\"finish_reason\":\"stop\"}]}\n\n"),
                    QByteArrayLiteral("data: [DONE]\n\n"),
                });
            } else if (chatTurn == 5) {
                // Turn 5 (AcceptEdits mode): edit_file in workspace -> auto-allowed!
                MockHttpServer::sendSse(sock, {
                    QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_e1\",\"type\":\"function\",\"function\":{\"name\":\"edit_file\",\"arguments\":\"{\\\"path\\\":\\\"hello.txt\\\",\\\"old_text\\\":\\\"original line\\\",\\\"new_text\\\":\\\"edited line\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"),
                    QByteArrayLiteral("data: [DONE]\n\n"),
                });
            } else {
                MockHttpServer::sendSse(sock, {
                    QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"Edited!\"},\"finish_reason\":\"stop\"}]}\n\n"),
                    QByteArrayLiteral("data: [DONE]\n\n"),
                });
            }
            return;
        }
        MockHttpServer::sendJson(sock, 404, {{QStringLiteral("error"), QStringLiteral("not found")}});
    };

    OpenAICompatOptions opts;
    opts.runtime = Runtime::Local;
    opts.workingDirectory = ws.path();
    opts.mode = PermissionMode::Manual;
    opts.model = QStringLiteral("qwen2.5-coder:7b");
    opts.localBackend = QStringLiteral("ollama");
    opts.ollamaUrl = server.baseUrl();
    opts.baseUrl = server.baseUrl(QStringLiteral("/v1"));
    opts.localModelParams[QStringLiteral("*")].temperature = 0.3;
    opts.localModelParams[QStringLiteral("qwen2.5-coder:7b")].think = false;
    opts.localModelParams[QStringLiteral("qwen2.5-coder:7b")].numCtx = 8192;
    opts.localModelParams[QStringLiteral("other:1b")].temperature = 1.5;

    OpenAICompatSession session(opts);
    QSignalSpy readySpy(&session, &AgentSession::ready);
    QSignalSpy approvalSpy(&session, &AgentSession::approvalRequested);
    QSignalSpy finishedSpy(&session, &AgentSession::turnFinished);

    session.start();
    QVERIFY(readySpy.wait(5000));
    QCOMPARE(session.state(), AgentSession::State::Idle);

    // 1. Manual mode: write_file triggers approvalRequested; allow it.
    QVERIFY(session.sendPrompt(QStringLiteral("Create created.txt")));
    QVERIFY(approvalSpy.wait(5000));
    const Approval req = qvariant_cast<Approval>(approvalSpy.takeFirst().at(0));
    QCOMPARE(req.tool, QStringLiteral("write_file"));
    QVERIFY(session.answer(req.requestId, ApprovalChoice::Allow));
    QVERIFY(finishedSpy.wait(5000));
    QFile created(ws.path() + QStringLiteral("/created.txt"));
    QVERIFY(created.exists());
    QVERIFY(created.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(created.readAll()), QStringLiteral("hi from tool"));
    QVERIFY(sigReplayed);

    // 2. Plan mode: write_file is blocked automatically without approvalRequested.
    QString err;
    QVERIFY(session.requestMode(PermissionMode::Plan, &err));
    finishedSpy.clear();
    approvalSpy.clear();
    QVERIFY(session.sendPrompt(QStringLiteral("Try writing blocked.txt")));
    QVERIFY(finishedSpy.wait(5000));
    QCOMPARE(approvalSpy.count(), 0);
    QVERIFY(!QFile::exists(ws.path() + QStringLiteral("/blocked.txt")));
    const TurnOutcome planOut = qvariant_cast<TurnOutcome>(finishedSpy.takeFirst().at(0));
    QCOMPARE(planOut.denials, 1);

    // 3. AcceptEdits mode: edit_file inside workspace auto-allows without approvalRequested.
    QVERIFY(session.requestMode(PermissionMode::AcceptEdits, &err));
    finishedSpy.clear();
    approvalSpy.clear();
    QVERIFY(session.sendPrompt(QStringLiteral("Edit hello.txt")));
    QVERIFY(finishedSpy.wait(5000));
    QCOMPARE(approvalSpy.count(), 0);
    QFile edited(ws.path() + QStringLiteral("/hello.txt"));
    QVERIFY(edited.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(edited.readAll()), QStringLiteral("edited line\n"));

    // Local model params: "*" merged with the current model's, Ollama /v1 fields only.
    int chatRequests = 0;
    for (const MockHttpServer::Request &r : server.requests) {
        if (!r.path.endsWith("/chat/completions"))
            continue;
        ++chatRequests;
        const QJsonObject body = QJsonDocument::fromJson(r.body).object();
        QCOMPARE(body.value(QStringLiteral("temperature")).toDouble(), 0.3);
        QCOMPARE(body.value(QStringLiteral("reasoning_effort")).toString(), QStringLiteral("none"));
        QVERIFY(!body.contains(QStringLiteral("num_ctx")));
        QCOMPARE(body.value(QStringLiteral("model")).toString(), QStringLiteral("qwen2.5-coder:7b"));
        QVERIFY(body.value(QStringLiteral("messages")).isArray());
    }
    QVERIFY(chatRequests >= 5);

    QVERIFY(session.canRewind());
    QVERIFY(session.rewindToTurn(2, &err));
    QCOMPARE(session.turnCount(), 1);
    QVERIFY(session.sendPrompt(QStringLiteral("Replacement prompt")));
    QVERIFY(!session.rewindToTurn(1, &err));
    QVERIFY(finishedSpy.wait(5000));
    QVERIFY(lastRequest.contains("Replacement prompt"));
    QVERIFY(lastRequest.contains("call_w1"));
    QVERIFY(!lastRequest.contains("call_w2"));
    QVERIFY(!lastRequest.contains("call_e1"));
    QVERIFY(!lastRequest.contains("Try writing blocked.txt"));
    QCOMPARE(session.turnCount(), 2);
    QVERIFY(session.requestCompact(&err));
    QVERIFY(finishedSpy.wait(5000));
    QVERIFY(!session.rewindToTurn(2, &err));
    session.stop();
}

void TestOpenAICompat::testSideQuestionMessages()
{
    // A turn stopped half-way through a tool round: the call has no result yet.
    const QJsonArray conversation{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Read a.txt")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QJsonValue::Null},
                    {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{
                         {QStringLiteral("id"), QStringLiteral("c1")}, {QStringLiteral("type"), QStringLiteral("function")},
                         {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")},
                                                                 {QStringLiteral("arguments"), QStringLiteral("{\"path\":\"a.txt\"}")}}}}}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")}, {QStringLiteral("tool_call_id"), QStringLiteral("c1")},
                    {QStringLiteral("content"), QStringLiteral("alpha")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("Now b.")},
                    {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{
                         {QStringLiteral("id"), QStringLiteral("c2")}, {QStringLiteral("type"), QStringLiteral("function")},
                         {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), QStringLiteral("read_file")},
                                                                 {QStringLiteral("arguments"), QStringLiteral("{\"path\":\"b.txt\"}")}}}}}}},
    };
    const QJsonArray out = sideQuestionMessages(QStringLiteral("Be terse."), conversation,
                                                {{QStringLiteral("Earlier?"), QStringLiteral("Earlier answer.")}},
                                                QStringLiteral("What did a.txt say?"));
    QCOMPARE(out.size(), 6);
    const QJsonObject sys = out.at(0).toObject();
    QCOMPARE(sys.value(QStringLiteral("role")).toString(), QStringLiteral("system"));
    QVERIFY(sys.value(QStringLiteral("content")).toString().startsWith(QStringLiteral("Be terse.\n\n")));
    QVERIFY(sys.value(QStringLiteral("content")).toString().contains(QStringLiteral("side question")));
    QCOMPARE(out.at(1).toObject().value(QStringLiteral("content")).toString(), QStringLiteral("Read a.txt"));
    // Calls, results and text of one assistant stretch become one text turn.
    QCOMPARE(out.at(2).toObject().value(QStringLiteral("role")).toString(), QStringLiteral("assistant"));
    QCOMPARE(out.at(2).toObject().value(QStringLiteral("content")).toString(),
             QStringLiteral("[Called read_file {\"path\":\"a.txt\"}]\n\n[Result of read_file]\nalpha\n\nNow b.\n"
                            "[Called read_file {\"path\":\"b.txt\"}]"));
    QCOMPARE(out.at(3).toObject(), (QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Earlier?")}}));
    QCOMPARE(out.at(4).toObject(), (QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QStringLiteral("Earlier answer.")}}));
    QCOMPARE(out.at(5).toObject(), (QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("What did a.txt say?")}}));
    for (const QJsonValue &v : out) {
        const QJsonObject m = v.toObject();
        QVERIFY(m.value(QStringLiteral("role")).toString() != QLatin1String("tool"));
        QVERIFY(!m.contains(QStringLiteral("tool_calls")));
    }
}

void TestOpenAICompat::testSideQuestionDuringTurn()
{
    QTemporaryDir ws;
    QVERIFY(ws.isValid());
    MockHttpServer server;
    QVERIFY(server.start());
    QList<QJsonObject> sideBodies;
    QList<QJsonObject> mainBodies;
    server.handler = [&](const MockHttpServer::Request &req, QTcpSocket *sock) {
        if (req.path == QByteArrayLiteral("/api/tags")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{{QStringLiteral("models"), QJsonArray{
                QJsonObject{{QStringLiteral("name"), QStringLiteral("qwen2.5-coder:7b")}, {QStringLiteral("size"), 4700000000.0}}}}});
            return;
        }
        if (req.path != QByteArrayLiteral("/v1/chat/completions")) {
            MockHttpServer::sendJson(sock, 404, {{QStringLiteral("error"), QStringLiteral("not found")}});
            return;
        }
        const QJsonObject body = QJsonDocument::fromJson(req.body).object();
        if (!body.contains(QStringLiteral("tools"))) {
            sideBodies << body;
            MockHttpServer::sendSse(sock, {
                QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"It is writing x.txt.\"},\"finish_reason\":\"stop\"}]}\n\n"),
                QByteArrayLiteral("data: [DONE]\n\n"),
            });
            return;
        }
        mainBodies << body;
        if (mainBodies.size() == 1) {
            MockHttpServer::sendSse(sock, {
                QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_w1\",\"type\":\"function\",\"function\":{\"name\":\"write_file\",\"arguments\":\"{\\\"path\\\":\\\"x.txt\\\",\\\"content\\\":\\\"x\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"),
                QByteArrayLiteral("data: [DONE]\n\n"),
            });
        } else {
            MockHttpServer::sendSse(sock, {
                QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"OK.\"},\"finish_reason\":\"stop\"}]}\n\n"),
                QByteArrayLiteral("data: [DONE]\n\n"),
            });
        }
    };

    OpenAICompatOptions opts;
    opts.runtime = Runtime::Local;
    opts.workingDirectory = ws.path();
    opts.mode = PermissionMode::Manual;
    opts.model = QStringLiteral("qwen2.5-coder:7b");
    opts.localBackend = QStringLiteral("ollama");
    opts.ollamaUrl = server.baseUrl();
    opts.baseUrl = server.baseUrl(QStringLiteral("/v1"));
    OpenAICompatSession session(opts);
    QSignalSpy readySpy(&session, &AgentSession::ready);
    QSignalSpy approvalSpy(&session, &AgentSession::approvalRequested);
    QSignalSpy finishedSpy(&session, &AgentSession::turnFinished);
    QSignalSpy answeredSpy(&session, &AgentSession::sideQuestionAnswered);
    QSignalSpy failedSpy(&session, &AgentSession::sideQuestionFailed);
    session.start();
    QVERIFY(readySpy.wait(5000));

    // The turn waits on an approval while the side question is answered.
    QVERIFY(session.sendPrompt(QStringLiteral("Write x.txt")));
    QVERIFY(approvalSpy.wait(5000));
    QCOMPARE(session.state(), AgentSession::State::Busy);
    QString err;
    QVERIFY(session.askSideQuestion(QStringLiteral("s1"), QStringLiteral("What are you doing?"), {}, &err));
    QVERIFY(!session.askSideQuestion(QStringLiteral("s2"), QStringLiteral("Again?"), {}, &err));
    QVERIFY(err.contains(QStringLiteral("already")));
    QVERIFY(answeredSpy.wait(5000));
    QCOMPARE(answeredSpy.first().at(0).toString(), QStringLiteral("s1"));
    QCOMPARE(answeredSpy.first().at(1).toString(), QStringLiteral("It is writing x.txt."));
    QCOMPARE(failedSpy.count(), 0);
    QCOMPARE(sideBodies.size(), 1);
    const QJsonArray sideMessages = sideBodies.first().value(QStringLiteral("messages")).toArray();
    QCOMPARE(sideMessages.last().toObject().value(QStringLiteral("content")).toString(), QStringLiteral("What are you doing?"));
    QVERIFY(QJsonDocument(sideMessages).toJson().contains("[Called write_file"));

    // The turn goes on, and the side question never joins the conversation.
    const Approval req = qvariant_cast<Approval>(approvalSpy.takeFirst().at(0));
    QVERIFY(session.answer(req.requestId, ApprovalChoice::Deny));
    QVERIFY(finishedSpy.wait(5000));
    QVERIFY(session.sendPrompt(QStringLiteral("Next")));
    QVERIFY(finishedSpy.wait(5000));
    const QByteArray last = QJsonDocument(mainBodies.last()).toJson();
    QVERIFY(!last.contains("What are you doing?"));
    QVERIFY(!last.contains("It is writing x.txt."));
    for (const Event &e : session.record().events())
        QVERIFY(!QJsonDocument(e.data).toJson().contains("What are you doing?"));
    session.stop();
}

void TestOpenAICompat::testRepeatedToolCallGuard()
{
    QTemporaryDir ws;
    QVERIFY(ws.isValid());
    {
        QFile f(ws.path() + QStringLiteral("/hello.txt"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("hi\n");
    }

    MockHttpServer server;
    QVERIFY(server.start());
    int chatTurn = 0;
    QList<QJsonArray> sentMessages;
    server.handler = [&](const MockHttpServer::Request &req, QTcpSocket *sock) {
        if (req.path == QByteArrayLiteral("/api/tags")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{
                {QStringLiteral("models"), QJsonArray{
                     QJsonObject{{QStringLiteral("name"), QStringLiteral("qwen2.5-coder:7b")}},
                 }},
            });
            return;
        }
        if (req.path == QByteArrayLiteral("/v1/chat/completions")) {
            ++chatTurn;
            sentMessages.append(QJsonDocument::fromJson(req.body).object().value(QStringLiteral("messages")).toArray());
            // Same call every step; argument key order and spacing vary.
            const QByteArray args = chatTurn % 2
                ? QByteArrayLiteral("{\\\"path\\\":\\\"hello.txt\\\",\\\"start_line\\\":1}")
                : QByteArrayLiteral("{ \\\"start_line\\\": 1, \\\"path\\\": \\\"hello.txt\\\" }");
            MockHttpServer::sendSse(sock, {
                QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_")
                    + QByteArray::number(chatTurn)
                    + QByteArrayLiteral("\",\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"")
                    + args + QByteArrayLiteral("\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"),
                QByteArrayLiteral("data: [DONE]\n\n"),
            });
            return;
        }
        MockHttpServer::sendJson(sock, 404, {{QStringLiteral("error"), QStringLiteral("not found")}});
    };

    OpenAICompatOptions opts;
    opts.runtime = Runtime::Local;
    opts.workingDirectory = ws.path();
    opts.mode = PermissionMode::AcceptEdits;
    opts.model = QStringLiteral("qwen2.5-coder:7b");
    opts.localBackend = QStringLiteral("ollama");
    opts.ollamaUrl = server.baseUrl();
    opts.baseUrl = server.baseUrl(QStringLiteral("/v1"));

    OpenAICompatSession session(opts);
    QSignalSpy readySpy(&session, &AgentSession::ready);
    QSignalSpy finishedSpy(&session, &AgentSession::turnFinished);
    session.start();
    QVERIFY(readySpy.wait(5000));

    QVERIFY(session.sendPrompt(QStringLiteral("Read hello.txt")));
    QVERIFY(finishedSpy.wait(5000));
    const TurnOutcome out = qvariant_cast<TurnOutcome>(finishedSpy.takeFirst().at(0));
    QCOMPARE(out.status, QStringLiteral("error"));
    QCOMPARE(out.errorKind, QStringLiteral("repeated_tool_call"));
    // Step 1 runs, step 2 runs and gets a warning, step 3 is stopped.
    QCOMPARE(chatTurn, 3);
    auto hasNudge = [](const QJsonArray &msgs) {
        for (const QJsonValue &m : msgs) {
            if (m[QStringLiteral("role")].toString() == QLatin1String("user")
                && m[QStringLiteral("content")].toString().contains(QStringLiteral("repeated your previous tool call")))
                return true;
        }
        return false;
    };
    QVERIFY(!hasNudge(sentMessages.at(1)));
    QVERIFY(hasNudge(sentMessages.at(2)));

    // Every tool call got a result, so the next turn's request is valid.
    QVERIFY(session.sendPrompt(QStringLiteral("again")));
    QVERIFY(finishedSpy.wait(5000));
    const QJsonArray next = sentMessages.at(3);
    QSet<QString> callIds, resultIds;
    for (const QJsonValue &m : next) {
        for (const QJsonValue &tc : m[QStringLiteral("tool_calls")].toArray())
            callIds.insert(tc[QStringLiteral("id")].toString());
        if (m[QStringLiteral("role")].toString() == QLatin1String("tool"))
            resultIds.insert(m[QStringLiteral("tool_call_id")].toString());
    }
    QCOMPARE(resultIds, callIds);
    session.stop();
}

void TestOpenAICompat::testWorkerPromptOmitsSkills()
{
    QTemporaryDir ws;
    QVERIFY(ws.isValid());
    QTemporaryDir cfg;
    QVERIFY(cfg.isValid());
    const QByteArray oldConfigHome = qgetenv("XDG_CONFIG_HOME");
    const bool hadConfigHome = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    qputenv("XDG_CONFIG_HOME", cfg.path().toUtf8());
    auto restore = qScopeGuard([&] {
        if (hadConfigHome)
            qputenv("XDG_CONFIG_HOME", oldConfigHome);
        else
            qunsetenv("XDG_CONFIG_HOME");
    });
    NativeSkill skill;
    skill.name = QStringLiteral("Planner");
    skill.content = QStringLiteral("Plan before coding.");
    skill.enabled = true;
    QString err;
    QVERIFY2(saveSkill(skill, &err, cfg.path() + QStringLiteral("/licode")), qPrintable(err));

    MockHttpServer server;
    QVERIFY(server.start());
    QStringList systemPrompts;
    server.handler = [&](const MockHttpServer::Request &req, QTcpSocket *sock) {
        if (req.path == QByteArrayLiteral("/api/tags")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{
                {QStringLiteral("models"), QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("qwen2.5-coder:7b")}}}},
            });
            return;
        }
        if (req.path == QByteArrayLiteral("/v1/chat/completions")) {
            const QJsonArray msgs = QJsonDocument::fromJson(req.body).object().value(QStringLiteral("messages")).toArray();
            systemPrompts.append(msgs.first()[QStringLiteral("content")].toString());
            MockHttpServer::sendSse(sock, {
                QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"ok\"},\"finish_reason\":\"stop\"}]}\n\n"),
                QByteArrayLiteral("data: [DONE]\n\n"),
            });
            return;
        }
        MockHttpServer::sendJson(sock, 404, {{QStringLiteral("error"), QStringLiteral("not found")}});
    };

    for (const bool worker : {false, true}) {
        OpenAICompatOptions opts;
        opts.runtime = Runtime::Local;
        opts.workingDirectory = ws.path();
        opts.mode = PermissionMode::AcceptEdits;
        opts.model = QStringLiteral("qwen2.5-coder:7b");
        opts.systemPrompt = QStringLiteral("Worker rules");
        opts.worker = worker;
        opts.localBackend = QStringLiteral("ollama");
        opts.ollamaUrl = server.baseUrl();
        opts.baseUrl = server.baseUrl(QStringLiteral("/v1"));
        OpenAICompatSession session(opts);
        QSignalSpy readySpy(&session, &AgentSession::ready);
        QSignalSpy finishedSpy(&session, &AgentSession::turnFinished);
        session.start();
        QVERIFY(readySpy.wait(5000));
        QVERIFY(session.sendPrompt(QStringLiteral("hi")));
        QVERIFY(finishedSpy.wait(5000));
        session.stop();
    }
    QCOMPARE(systemPrompts.size(), 2);
    QVERIFY(systemPrompts.at(0).contains(QStringLiteral("Plan before coding.")));
    QVERIFY(systemPrompts.at(1).startsWith(QStringLiteral("Worker rules")));
    QVERIFY(!systemPrompts.at(1).contains(QStringLiteral("<skills>")));
}

void TestOpenAICompat::testCapToolOutput()
{
    QCOMPARE(capToolOutput(QStringLiteral("short"), 10), QStringLiteral("short"));
    QCOMPARE(capToolOutput(QStringLiteral("exactly10!"), 10), QStringLiteral("exactly10!"));
    QCOMPARE(capToolOutput(QStringLiteral("abc"), 0), QStringLiteral("[... 3 characters omitted ...]"));

    // Many lines: cuts at line boundaries, keeps start and end, counts exactly.
    QStringList lines;
    for (int i = 1; i <= 100; ++i)
        lines << QStringLiteral("line %1").arg(i, 3, 10, QLatin1Char('0'));
    const QString text = lines.join(QLatin1Char('\n'));
    const QString capped = capToolOutput(text, 90);
    const QStringList out = capped.split(QLatin1Char('\n'));
    QCOMPARE(out.first(), QStringLiteral("line 001"));
    QCOMPARE(out.last(), QStringLiteral("line 100"));
    qsizetype kept = 0;
    qsizetype omitted = -1;
    for (const QString &l : out) {
        if (l.startsWith(QStringLiteral("[... "))) {
            omitted = l.section(QLatin1Char(' '), 1, 1).toLongLong();
            continue;
        }
        QVERIFY2(l.size() == 8, qPrintable(l)); // whole lines only
        kept += l.size() + 1;
    }
    QVERIFY(kept - 1 <= 90);
    QCOMPARE(omitted, text.size() - (kept - 1));

    // One long line: plain character cut.
    const QString longLine(1000, QLatin1Char('x'));
    const QString cappedLong = capToolOutput(longLine, 30);
    QVERIFY(cappedLong.startsWith(QString(20, QLatin1Char('x')) + QStringLiteral("\n[... 970 characters omitted ...]\n")));
    QVERIFY(cappedLong.endsWith(QStringLiteral("\n") + QString(10, QLatin1Char('x'))));

    // Never splits a surrogate pair.
    QString emoji;
    for (int i = 0; i < 50; ++i)
        emoji += QString::fromUtf8("\xF0\x9F\x98\x80");
    const QString cappedEmoji = capToolOutput(emoji, 31);
    for (const QString &l : cappedEmoji.split(QLatin1Char('\n'))) {
        if (!l.isEmpty()) {
            QVERIFY(!l.front().isLowSurrogate());
            QVERIFY(!l.back().isHighSurrogate());
        }
    }
}

void TestOpenAICompat::testToolLimits()
{
    QTemporaryDir ws;
    QVERIFY(ws.isValid());
    auto writeLines = [&](const QString &name, int count) {
        QFile f(ws.path() + QLatin1Char('/') + name);
        QVERIFY(f.open(QIODevice::WriteOnly));
        for (int i = 1; i <= count; ++i)
            f.write(QByteArrayLiteral("row ") + QByteArray::number(i) + '\n');
    };
    writeLines(QStringLiteral("long.txt"), 301);
    writeLines(QStringLiteral("exact.txt"), 300);
    writeLines(QStringLiteral("big.txt"), 81);
    writeLines(QStringLiteral("small.txt"), 80);

    OpenTerminalExecutor executor(OpenTerminalOptions{ws.path(), {}, {}, {}, {}});
    QSignalSpy spy(&executor, &OpenTerminalExecutor::toolFinished);
    auto run = [&](const QString &tool, const QJsonObject &args) {
        executor.executeTool(QStringLiteral("c"), tool, args);
        if (spy.isEmpty() && !spy.wait(5000))
            return qMakePair(false, QString());
        const QList<QVariant> r = spy.takeFirst();
        return qMakePair(r.at(1).toBool(), r.at(2).toString());
    };
    const QJsonObject longFile{{QStringLiteral("path"), QStringLiteral("long.txt")}};

    // No limits: the whole file, and no phantom line after the final newline.
    auto [ok, out] = run(QStringLiteral("read_file"), longFile);
    QVERIFY(ok);
    QVERIFY(out.endsWith(QStringLiteral("301: row 301\n")));

    executor.setLimits(ToolLimits{100000, 300, 80});
    std::tie(ok, out) = run(QStringLiteral("read_file"), longFile);
    QVERIFY(out.contains(QStringLiteral("300: row 300\n")));
    QVERIFY(!out.contains(QStringLiteral("301: ")));
    QVERIFY(out.endsWith(QStringLiteral("[1 more lines; call read_file with start_line=301 to continue]\n")));
    std::tie(ok, out) = run(QStringLiteral("read_file"), QJsonObject{{QStringLiteral("path"), QStringLiteral("exact.txt")}});
    QVERIFY(out.endsWith(QStringLiteral("300: row 300\n")));
    std::tie(ok, out) = run(QStringLiteral("read_file"), QJsonObject{{QStringLiteral("path"), QStringLiteral("long.txt")},
                                                                     {QStringLiteral("start_line"), 290}});
    QVERIFY(out.startsWith(QStringLiteral("290: row 290\n")));
    QVERIFY(out.endsWith(QStringLiteral("301: row 301\n")));
    std::tie(ok, out) = run(QStringLiteral("read_file"), QJsonObject{{QStringLiteral("path"), QStringLiteral("long.txt")},
                                                                     {QStringLiteral("end_line"), 301}});
    QVERIFY(out.endsWith(QStringLiteral("301: row 301\n")));

    std::tie(ok, out) = run(QStringLiteral("write_file"), QJsonObject{{QStringLiteral("path"), QStringLiteral("big.txt")},
                                                                      {QStringLiteral("content"), QStringLiteral("x")}});
    QVERIFY(!ok);
    QVERIFY(out.contains(QStringLiteral("edit_file")));
    QFile big(ws.path() + QStringLiteral("/big.txt"));
    QVERIFY(big.open(QIODevice::ReadOnly));
    QCOMPARE(big.readAll().count('\n'), 81);
    std::tie(ok, out) = run(QStringLiteral("write_file"), QJsonObject{{QStringLiteral("path"), QStringLiteral("small.txt")},
                                                                      {QStringLiteral("content"), QStringLiteral("x")}});
    QVERIFY(ok);
    std::tie(ok, out) = run(QStringLiteral("write_file"), QJsonObject{{QStringLiteral("path"), QStringLiteral("new.txt")},
                                                                      {QStringLiteral("content"), QStringLiteral("x")}});
    QVERIFY(ok);

    // Output cap applies to every result.
    executor.setLimits(ToolLimits{200, 0, 0});
    std::tie(ok, out) = run(QStringLiteral("read_file"), longFile);
    QVERIFY(out.contains(QStringLiteral("characters omitted")));
    QVERIFY(out.size() < 300);
    executor.stop();
}

void TestOpenAICompat::testContextFullStopsTurn()
{
    QTemporaryDir ws;
    QVERIFY(ws.isValid());
    MockHttpServer server;
    QVERIFY(server.start());
    int chatTurn = 0;
    server.handler = [&](const MockHttpServer::Request &req, QTcpSocket *sock) {
        if (req.path == QByteArrayLiteral("/api/tags")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{
                {QStringLiteral("models"), QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("qwen2.5-coder:7b")}}}},
            });
            return;
        }
        if (req.path == QByteArrayLiteral("/v1/chat/completions")) {
            ++chatTurn;
            MockHttpServer::sendSse(sock, {
                QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\",\"function\":{\"name\":\"write_file\",\"arguments\":\"{\\\"path\\\":\\\"x.txt\\\",\\\"content\\\":\\\"x\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"),
                QByteArrayLiteral("data: {\"choices\":[],\"usage\":{\"prompt_tokens\":790,\"completion_tokens\":10}}\n\n"),
                QByteArrayLiteral("data: [DONE]\n\n"),
            });
            return;
        }
        MockHttpServer::sendJson(sock, 404, {{QStringLiteral("error"), QStringLiteral("not found")}});
    };

    LocalModelParams params;
    params.numCtx = 1000;
    OpenAICompatOptions opts;
    opts.runtime = Runtime::Local;
    opts.workingDirectory = ws.path();
    opts.mode = PermissionMode::AcceptEdits;
    opts.model = QStringLiteral("qwen2.5-coder:7b");
    opts.localBackend = QStringLiteral("ollama");
    opts.ollamaUrl = server.baseUrl();
    opts.baseUrl = server.baseUrl(QStringLiteral("/v1"));
    opts.localModelParams.insert(QStringLiteral("qwen2.5-coder:7b"), params);

    OpenAICompatSession session(opts);
    QSignalSpy readySpy(&session, &AgentSession::ready);
    QSignalSpy finishedSpy(&session, &AgentSession::turnFinished);
    session.start();
    QVERIFY(readySpy.wait(5000));
    QVERIFY(session.sendPrompt(QStringLiteral("write it")));
    QVERIFY(finishedSpy.wait(5000));
    const TurnOutcome out = qvariant_cast<TurnOutcome>(finishedSpy.takeFirst().at(0));
    QCOMPARE(out.status, QStringLiteral("error"));
    QCOMPARE(out.errorKind, QStringLiteral("context_full"));
    QVERIFY(out.errorMessage.contains(QStringLiteral("800 of 1000")));
    QCOMPARE(chatTurn, 1);
    QVERIFY(!QFile::exists(ws.path() + QStringLiteral("/x.txt")));
    session.stop();
}

void TestOpenAICompat::testOllamaManagerListPullCancelDelete()
{
    const auto catalog = OllamaManager::curatedCatalog();
    QVERIFY(catalog.size() >= 8);
    bool hasQwen = false, hasGemma = false;
    for (const auto &m : catalog) {
        if (m.name == QLatin1String("qwen2.5-coder:7b"))
            hasQwen = true;
        if (m.name == QLatin1String("gemma3:4b"))
            hasGemma = true;
    }
    QVERIFY(hasQwen);
    QVERIFY(hasGemma);

    MockHttpServer server;
    QVERIFY(server.start());

    bool holdPullOpen = false;
    QPointer<QTcpSocket> heldSocket;
    server.handler = [&](const MockHttpServer::Request &req, QTcpSocket *sock) {
        if (req.path == QByteArrayLiteral("/api/tags")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{
                {QStringLiteral("models"), QJsonArray{
                     QJsonObject{
                         {QStringLiteral("name"), QStringLiteral("qwen2.5-coder:7b")},
                         {QStringLiteral("size"), 4700000000.0},
                         {QStringLiteral("details"), QJsonObject{
                              {QStringLiteral("parameter_size"), QStringLiteral("7.6B")},
                              {QStringLiteral("quantization_level"), QStringLiteral("Q4_K_M")},
                              {QStringLiteral("family"), QStringLiteral("qwen2")},
                          }},
                     },
                 }},
            });
            return;
        }
        if (req.path == QByteArrayLiteral("/api/pull")) {
            sock->write(QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: application/x-ndjson\r\nConnection: close\r\n\r\n"));
            sock->write(QByteArrayLiteral("{\"status\":\"pulling manifest\"}\n"));
            sock->write(QByteArrayLiteral("{\"status\":\"downloading\",\"completed\":50,\"total\":100}\n"));
            sock->flush();
            if (holdPullOpen) {
                heldSocket = sock;
                return;
            }
            sock->write(QByteArrayLiteral("{\"status\":\"success\",\"completed\":100,\"total\":100}\n"));
            sock->flush();
            sock->disconnectFromHost();
            return;
        }
        if (req.path == QByteArrayLiteral("/api/delete") && req.method == QByteArrayLiteral("DELETE")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{{QStringLiteral("status"), QStringLiteral("deleted")}});
            return;
        }
        MockHttpServer::sendJson(sock, 404, {{QStringLiteral("error"), QStringLiteral("not found")}});
    };

    OllamaManager mgr;
    mgr.configure(QStringLiteral("ollama"), server.baseUrl(), server.baseUrl(), {});

    // 1. listInstalled
    bool listed = false;
    QList<LocalModelInfo> installed;
    QEventLoop listLoop;
    mgr.listInstalled([&](bool ok, const QList<LocalModelInfo> &models, const QString &) {
        listed = ok;
        installed = models;
        listLoop.quit();
    });
    QTimer::singleShot(5000, &listLoop, &QEventLoop::quit);
    listLoop.exec();
    QVERIFY(listed);
    QCOMPARE(installed.size(), 1);
    QCOMPARE(installed.first().name, QStringLiteral("qwen2.5-coder:7b"));
    QCOMPARE(installed.first().parameterSize, QStringLiteral("7.6B"));

    // 2. startPull (streaming progress to completion)
    QList<int> percents;
    bool pullDone = false, pullOk = false;
    QEventLoop pullLoop;
    auto conn = connect(&mgr, &OllamaManager::pullProgress, this,
                        [&](const QString &, const QString &, const QString &, qint64, qint64,
                            int pct, bool done, bool ok, const QString &) {
                            percents.append(pct);
                            if (done) {
                                pullDone = true;
                                pullOk = ok;
                                pullLoop.quit();
                            }
                        });
    const QString pullId = mgr.startPull(QStringLiteral("gemma3:4b"));
    QVERIFY(!pullId.isEmpty());
    QTimer::singleShot(5000, &pullLoop, &QEventLoop::quit);
    pullLoop.exec();
    disconnect(conn);
    QVERIFY(pullDone);
    QVERIFY(pullOk);
    QVERIFY(percents.contains(50));
    QVERIFY(percents.contains(100));

    // 3. cancelPull
    holdPullOpen = true;
    bool cancelledSignal = false;
    QEventLoop cancelLoop;
    auto conn2 = connect(&mgr, &OllamaManager::pullProgress, this,
                         [&](const QString &id, const QString &, const QString &, qint64, qint64,
                             int, bool done, bool ok, const QString &err) {
                             if (!done) {
                                 QVERIFY(mgr.cancelPull(id));
                             } else if (!ok && err == QLatin1String("cancelled")) {
                                 cancelledSignal = true;
                                 cancelLoop.quit();
                             }
                         });
    mgr.startPull(QStringLiteral("gemma3:12b"));
    QTimer::singleShot(5000, &cancelLoop, &QEventLoop::quit);
    cancelLoop.exec();
    disconnect(conn2);
    QVERIFY(cancelledSignal);
    if (heldSocket)
        heldSocket->disconnectFromHost();

    // 4. deleteModel
    bool deleted = false;
    QEventLoop delLoop;
    mgr.deleteModel(QStringLiteral("qwen2.5-coder:7b"), [&](bool ok, const QString &) {
        deleted = ok;
        delLoop.quit();
    });
    QTimer::singleShot(5000, &delLoop, &QEventLoop::quit);
    delLoop.exec();
    QVERIFY(deleted);
}

void TestOpenAICompat::testHeadlessLocalCli()
{
    MockHttpServer server;
    QVERIFY(server.start());
    server.handler = [](const MockHttpServer::Request &req, QTcpSocket *sock) {
        if (req.path == QByteArrayLiteral("/api/tags")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{
                {QStringLiteral("models"), QJsonArray{
                     QJsonObject{{QStringLiteral("name"), QStringLiteral("qwen2.5-coder:7b")}},
                 }},
            });
            return;
        }
        if (req.path == QByteArrayLiteral("/v1/chat/completions")) {
            MockHttpServer::sendSse(sock, {
                QByteArrayLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"Hello from local CLI!\"},\"finish_reason\":\"stop\"}]}\n\n"),
                QByteArrayLiteral("data: [DONE]\n\n"),
            });
            return;
        }
        MockHttpServer::sendJson(sock, 404, {{QStringLiteral("error"), QStringLiteral("not found")}});
    };

    QTemporaryDir homeDir;
    QTemporaryDir projDir;
    QVERIFY(homeDir.isValid());
    QVERIFY(projDir.isValid());

    const QString cfgDir = homeDir.path() + QStringLiteral("/.config/licode");
    UserConfig cfg;
    cfg.localBackend = QStringLiteral("ollama");
    cfg.ollamaUrl = server.baseUrl().toString();
    QString err;
    QVERIFY2(saveProviderSettings(cfg, &err, cfgDir), qPrintable(err));

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("HOME"), homeDir.path());
    env.insert(QStringLiteral("XDG_CONFIG_HOME"), homeDir.path() + QStringLiteral("/.config"));
    env.insert(QStringLiteral("XDG_DATA_HOME"), homeDir.path() + QStringLiteral("/.local/share"));
    env.insert(QStringLiteral("XDG_CACHE_HOME"), homeDir.path() + QStringLiteral("/.cache"));
    env.insert(QStringLiteral("XDG_STATE_HOME"), homeDir.path() + QStringLiteral("/.local/state"));
    proc.setProcessEnvironment(env);
    proc.setWorkingDirectory(projDir.path());
    QSignalSpy procFinished(&proc, &QProcess::finished);
    proc.start(QStringLiteral(LICODE_BIN), {
        QStringLiteral("-p"), QStringLiteral("Say hi"),
        QStringLiteral("--model"), QStringLiteral("ollama:qwen2.5-coder:7b"),
        QStringLiteral("--output-format"), QStringLiteral("json"),
    });
    QVERIFY(procFinished.wait(10000));
    const QByteArray stdoutBytes = proc.readAllStandardOutput();
    const QByteArray stderrBytes = proc.readAllStandardError();
    QVERIFY2(proc.exitCode() == 0, qPrintable(QStringLiteral("exit=%1 stdout=%2 stderr=%3")
                                                  .arg(proc.exitCode())
                                                  .arg(QString::fromUtf8(stdoutBytes), QString::fromUtf8(stderrBytes))));
    const QJsonDocument doc = QJsonDocument::fromJson(stdoutBytes);
    QVERIFY(doc.isObject());
    QCOMPARE(doc.object().value(QStringLiteral("status")).toString(), QStringLiteral("success"));
    QCOMPARE(doc.object().value(QStringLiteral("result")).toString(), QStringLiteral("Hello from local CLI!"));
}

void TestOpenAICompat::testGeminiUsageTracker()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString storagePath = dir.path() + QStringLiteral("/licode/gemini-usage.json");
    const QDateTime t0(QDate(2026, 12, 20), QTime(10, 0, 0), QTimeZone::utc());

    GeminiUsageTracker tracker(storagePath);

    // 1. Unconfigured API key.
    {
        const UsageReport unconf = tracker.buildReport(QStringLiteral("gemini-2.5-flash"), false, t0);
        QVERIFY(!unconf.rateLimitsAvailable);
        QCOMPARE(unconf.rateLimitsUnavailableReason,
                 QStringLiteral("Configure a Gemini API key in Settings \u2192 Models to track Gemini usage."));
        QVERIFY(unconf.limits.isEmpty());
    }

    auto findLimit = [](const UsageReport &r, const QString &model, const QString &kind) -> const UsageLimit * {
        for (const UsageLimit &l : r.limits) {
            if (l.model == model && l.kind == kind)
                return &l;
        }
        return nullptr;
    };

    // 2. RPM / TPM / RPD baseline tracking + severity thresholds (gemini-2.5-flash: 10 RPM / 250000 TPM / 250 RPD).
    for (int i = 0; i < 8; ++i) {
        tracker.recordRequest(QStringLiteral("gemini-2.5-flash"), 20000, 5000, t0.addSecs(i));
    }
    {
        const UsageReport r = tracker.buildReport(QStringLiteral("gemini-2.5-flash"), true, t0.addSecs(10));
        QCOMPARE(r.subscriptionType, QStringLiteral("gemini_api"));
        QVERIFY(r.rateLimitsAvailable);

        const UsageLimit *rpm = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("rpm"));
        const UsageLimit *tpm = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("tpm"));
        const UsageLimit *rpd = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("rpd"));
        QVERIFY(rpm && tpm && rpd);

        QCOMPARE(rpm->windowMinutes, 1);
        QVERIFY(rpm->hasPrecise);
        QCOMPARE(rpm->bucketId, QStringLiteral("gemini-2.5-flash"));
        QCOMPARE(rpm->bucketName, QStringLiteral("gemini-2.5-flash"));
        QCOMPARE(rpm->usedPercent, 80.0); // 8 / 10
        QCOMPARE(rpm->severity, QStringLiteral("warning"));
        QVERIFY(!rpm->resetsAt.isEmpty());

        QCOMPARE(tpm->windowMinutes, 1);
        QCOMPARE(tpm->usedPercent, 80.0); // 200000 / 250000
        QCOMPARE(tpm->severity, QStringLiteral("warning"));

        QCOMPARE(rpd->windowMinutes, 1440);
        QVERIFY(qAbs(rpd->usedPercent - 3.2) < 0.01); // 8 / 250
        QCOMPARE(rpd->severity, QStringLiteral("normal"));
        QCOMPARE(rpd->resetsAt, QStringLiteral("2026-12-21T00:00:00Z"));
    }

    // Add 1 more request -> 9/10 = 90% -> critical.
    tracker.recordRequest(QStringLiteral("gemini-2.5-flash"), 25000, 0, t0.addSecs(11));
    {
        const UsageReport r = tracker.buildReport(QStringLiteral("gemini-2.5-flash"), true, t0.addSecs(12));
        const UsageLimit *rpm = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("rpm"));
        const UsageLimit *tpm = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("tpm"));
        QVERIFY(rpm && tpm);
        QCOMPARE(rpm->usedPercent, 90.0);
        QCOMPARE(rpm->severity, QStringLiteral("critical"));
        QCOMPARE(tpm->usedPercent, 90.0);
        QCOMPARE(tpm->severity, QStringLiteral("critical"));
    }

    // 3. Server x-ratelimit-* header override.
    tracker.recordRateLimitHeaders(
        QStringLiteral("gemini-2.5-flash"), 200,
        {
            {QStringLiteral("x-ratelimit-limit-requests"), QStringLiteral("100")},
            {QStringLiteral("x-ratelimit-remaining-requests"), QStringLiteral("75")},
            {QStringLiteral("x-ratelimit-reset-requests"), QStringLiteral("30s")},
            {QStringLiteral("x-ratelimit-limit-tokens"), QStringLiteral("1000000")},
            {QStringLiteral("x-ratelimit-remaining-tokens"), QStringLiteral("500000")},
            {QStringLiteral("x-ratelimit-reset-tokens"), QStringLiteral("45s")},
        },
        t0.addSecs(15));
    {
        const UsageReport r = tracker.buildReport(QStringLiteral("gemini-2.5-flash"), true, t0.addSecs(20));
        const UsageLimit *rpm = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("rpm"));
        const UsageLimit *tpm = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("tpm"));
        QVERIFY(rpm && tpm);
        QCOMPARE(rpm->usedPercent, 25.0);
        QCOMPARE(rpm->severity, QStringLiteral("normal"));
        QCOMPARE(tpm->usedPercent, 50.0);
        QCOMPARE(tpm->severity, QStringLiteral("normal"));
    }

    // 4. HTTP 429 handling.
    tracker.recordRateLimitHeaders(
        QStringLiteral("gemini-2.5-flash"), 429,
        {{QStringLiteral("retry-after"), QStringLiteral("20")}},
        t0.addSecs(25));
    {
        const UsageReport r = tracker.buildReport(QStringLiteral("gemini-2.5-flash"), true, t0.addSecs(30));
        const UsageLimit *rpm = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("rpm"));
        QVERIFY(rpm);
        QCOMPARE(rpm->usedPercent, 100.0);
        QCOMPARE(rpm->severity, QStringLiteral("critical"));
    }

    // 5. Persistence and 0600 file permissions.
    const QFileInfo fi(storagePath);
    QVERIFY(fi.exists());
    const QFileDevice::Permissions perms = fi.permissions();
    QVERIFY(!(perms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                       | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)));

    GeminiUsageTracker reloaded(storagePath);
    {
        const UsageReport r = reloaded.buildReport(QStringLiteral("gemini-2.5-flash"), true, t0.addSecs(30));
        const UsageLimit *rpm = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("rpm"));
        const UsageLimit *rpd = findLimit(r, QStringLiteral("gemini-2.5-flash"), QStringLiteral("rpd"));
        QVERIFY(rpm && rpd);
        QCOMPARE(rpm->usedPercent, 100.0); // 429 snapshot persisted
        QCOMPARE(rpm->severity, QStringLiteral("critical"));
        QVERIFY(qAbs(rpd->usedPercent - 3.6) < 0.01); // 9 / 250 persisted
    }
}

void TestOpenAICompat::testGeminiSessionRequestUsage()
{
    QTemporaryDir ws;
    QVERIFY(ws.isValid());

    MockHttpServer server;
    QVERIFY(server.start());
    server.handler = [](const MockHttpServer::Request &req, QTcpSocket *sock) {
        if (req.path == QByteArrayLiteral("/v1beta/openai/models")) {
            MockHttpServer::sendJson(sock, 200, QJsonObject{
                {QStringLiteral("data"), QJsonArray{
                     QJsonObject{{QStringLiteral("id"), QStringLiteral("models/gemini-2.5-flash")},
                                 {QStringLiteral("name"), QStringLiteral("Gemini 2.5 Flash")}},
                 }},
            });
            return;
        }
        if (req.path == QByteArrayLiteral("/v1beta/openai/chat/completions")) {
            sock->write(QByteArrayLiteral(
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/event-stream\r\n"
                "x-ratelimit-limit-requests: 10\r\n"
                "x-ratelimit-remaining-requests: 6\r\n"
                "x-ratelimit-reset-requests: 60s\r\n"
                "Connection: close\r\n\r\n"));
            sock->write(QByteArrayLiteral(
                "data: {\"choices\":[{\"delta\":{\"content\":\"Hi!\"},\"finish_reason\":\"stop\"}],"
                "\"usage\":{\"prompt_tokens\":100,\"completion_tokens\":25}}\n\n"));
            sock->write(QByteArrayLiteral("data: [DONE]\n\n"));
            sock->flush();
            sock->disconnectFromHost();
            return;
        }
        MockHttpServer::sendJson(sock, 404, {{QStringLiteral("error"), QStringLiteral("not found")}});
    };

    OpenAICompatOptions opts;
    opts.runtime = Runtime::Gemini;
    opts.workingDirectory = ws.path();
    opts.mode = PermissionMode::Manual;
    opts.model = QStringLiteral("gemini-2.5-flash");
    opts.baseUrl = server.baseUrl(QStringLiteral("/v1beta/openai"));
    opts.apiKey = QStringLiteral("test-gemini-api-key");

    OpenAICompatSession session(opts);
    QSignalSpy readySpy(&session, &AgentSession::ready);
    QSignalSpy usageSpy(&session, &AgentSession::usageReceived);
    QSignalSpy finishedSpy(&session, &AgentSession::turnFinished);

    session.start();
    QVERIFY(readySpy.wait(5000));

    // Request usage while idle.
    QString err;
    QVERIFY2(session.requestUsage(&err), qPrintable(err));
    QVERIFY(usageSpy.wait(5000));
    {
        const UsageReport report = qvariant_cast<UsageReport>(usageSpy.takeFirst().at(0));
        QCOMPARE(report.subscriptionType, QStringLiteral("gemini_api"));
        QVERIFY(report.rateLimitsAvailable);
        QVERIFY(report.limits.size() >= 3);
    }

    // Send a prompt -> live usageReceived emitted with server headers reflected.
    QVERIFY(session.sendPrompt(QStringLiteral("Hello Gemini")));
    QVERIFY(finishedSpy.wait(5000));
    QVERIFY(usageSpy.count() >= 1);
    const UsageReport liveReport = qvariant_cast<UsageReport>(usageSpy.last().at(0));
    QCOMPARE(liveReport.subscriptionType, QStringLiteral("gemini_api"));
    QVERIFY(liveReport.rateLimitsAvailable);
    bool foundRpm = false;
    for (const UsageLimit &l : liveReport.limits) {
        if (l.model == QLatin1String("gemini-2.5-flash") && l.kind == QLatin1String("rpm")) {
            foundRpm = true;
            QCOMPARE(l.usedPercent, 40.0); // (10 - 6) / 10
        }
    }
    QVERIFY(foundRpm);

    QVERIFY(session.rewindToTurn(1, &err));
    QCOMPARE(session.turnCount(), 0);
    QVERIFY(session.sendPrompt(QStringLiteral("Updated Gemini")));
    QVERIFY(finishedSpy.wait(5000));
    QCOMPARE(session.turnCount(), 1);
    for (const Event &e : session.record().events())
        if (e.type == EventType::TurnStarted)
            QCOMPARE(e.data.value(QStringLiteral("text")).toString(), QStringLiteral("Updated Gemini"));
    session.stop();
}

void TestOpenAICompat::testGeminiModelClassification()
{
    const QUrl googleUrl(QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai"), QUrl::StrictMode);
    const QList<OpenAIModelEntry> raw = {
        {QStringLiteral("text-embedding-004"), QStringLiteral("text-embedding-004")},
        {QStringLiteral("imagen-3.0-generate-002"), QStringLiteral("imagen-3.0-generate-002")},
        {QStringLiteral("veo-2.0-generate-001"), QStringLiteral("veo-2.0-generate-001")},
        {QStringLiteral("gemini-2.5-flash-preview-tts"), QStringLiteral("gemini-2.5-flash-preview-tts")},
        {QStringLiteral("gemini-2.5-flash-image"), QStringLiteral("gemini-2.5-flash-image")},
        {QStringLiteral("gemini-2.0-flash-live-001"), QStringLiteral("gemini-2.0-flash-live-001")},
        {QStringLiteral("aqa"), QStringLiteral("aqa")},
        {QStringLiteral("gemini-2.0-flash"), QStringLiteral("gemini-2.0-flash")},
        {QStringLiteral("gemini-2.0-flash-001"), QStringLiteral("gemini-2.0-flash-001")},
        {QStringLiteral("gemini-1.5-pro"), QStringLiteral("gemini-1.5-pro")},
        {QStringLiteral("gemini-2.5-flash-lite"), QStringLiteral("gemini-2.5-flash-lite")},
        {QStringLiteral("gemini-2.5-flash"), QStringLiteral("gemini-2.5-flash")},
        {QStringLiteral("gemini-2.5-pro"), QStringLiteral("gemini-2.5-pro")},
        {QStringLiteral("gemini-2.5-pro-preview-05-06"), QStringLiteral("gemini-2.5-pro-preview-05-06")},
        {QStringLiteral("gemini-2.5-flash-preview"), QStringLiteral("gemini-2.5-flash-preview")}, // same ver as stable -> legacy
        {QStringLiteral("gemini-3-flash-preview"), QStringLiteral("gemini-3-flash-preview")},
        {QStringLiteral("gemini-3.1-pro-preview"), QStringLiteral("gemini-3.1-pro-preview")},
        {QStringLiteral("gemini-flash-latest"), QStringLiteral("gemini-flash-latest")},
        {QStringLiteral("gemma-3-27b-it"), QStringLiteral("gemma-3-27b-it")},
    };

    const QList<ModelInfo> classified = classifyGeminiModels(raw, googleUrl, QStringLiteral("gemini-2.5-flash"));

    QStringList flagshipIds;
    QStringList legacyIds;
    QMap<QString, ModelInfo> byId;
    for (const ModelInfo &m : classified) {
        byId.insert(m.value, m);
        if (m.legacy)
            legacyIds << m.value;
        else
            flagshipIds << m.value;
    }

    // Non-chat modalities are dropped completely.
    QVERIFY(!byId.contains(QStringLiteral("text-embedding-004")));
    QVERIFY(!byId.contains(QStringLiteral("imagen-3.0-generate-002")));
    QVERIFY(!byId.contains(QStringLiteral("veo-2.0-generate-001")));
    QVERIFY(!byId.contains(QStringLiteral("gemini-2.5-flash-preview-tts")));
    QVERIFY(!byId.contains(QStringLiteral("gemini-2.5-flash-image")));
    QVERIFY(!byId.contains(QStringLiteral("gemini-2.0-flash-live-001")));
    QVERIFY(!byId.contains(QStringLiteral("aqa")));

    // Flagship ordering: newest version first, then Pro -> Flash -> Flash-Lite.
    const QStringList expectedFlagship = {
        QStringLiteral("gemini-3.1-pro-preview"),
        QStringLiteral("gemini-3-flash-preview"),
        QStringLiteral("gemini-2.5-pro"),
        QStringLiteral("gemini-2.5-flash"),
        QStringLiteral("gemini-2.5-flash-lite"),
    };
    QCOMPARE(flagshipIds, expectedFlagship);

    // Older generations, same-version previews, dated snapshots, aliases, and Gemma go to Legacy.
    QVERIFY(legacyIds.contains(QStringLiteral("gemini-2.0-flash")));
    QVERIFY(legacyIds.contains(QStringLiteral("gemini-2.0-flash-001")));
    QVERIFY(legacyIds.contains(QStringLiteral("gemini-1.5-pro")));
    QVERIFY(legacyIds.contains(QStringLiteral("gemini-2.5-pro-preview-05-06")));
    QVERIFY(legacyIds.contains(QStringLiteral("gemini-2.5-flash-preview")));
    QVERIFY(legacyIds.contains(QStringLiteral("gemini-flash-latest")));
    QVERIFY(legacyIds.contains(QStringLiteral("gemma-3-27b-it")));

    // Display formatting and default marking.
    QCOMPARE(byId.value(QStringLiteral("gemini-2.5-flash-lite")).displayName, QStringLiteral("Gemini 2.5 Flash-Lite"));
    QCOMPARE(byId.value(QStringLiteral("gemini-3.1-pro-preview")).displayName, QStringLiteral("Gemini 3.1 Pro Preview"));
    QCOMPARE(byId.value(QStringLiteral("gemma-3-27b-it")).displayName, QStringLiteral("Gemma 3 27B IT"));
    QVERIFY(byId.value(QStringLiteral("gemini-2.5-flash")).isDefault);
    QVERIFY(!byId.value(QStringLiteral("gemini-2.5-pro")).isDefault);

    // Non-Google custom proxy passes all entries through as non-legacy.
    const QUrl customProxy(QStringLiteral("https://proxy.example.com/v1"), QUrl::StrictMode);
    const QList<ModelInfo> proxied = classifyGeminiModels(
        {{QStringLiteral("custom-embedding-model"), QStringLiteral("Custom")},
         {QStringLiteral("gemini-2.0-flash"), QStringLiteral("Gemini 2.0")}},
        customProxy, QStringLiteral("custom-embedding-model"));
    QCOMPARE(proxied.size(), 2);
    QVERIFY(!proxied[0].legacy);
    QVERIFY(!proxied[1].legacy);
    QVERIFY(proxied[0].isDefault);

    // Fallback when Google returns non-numeric codename models: never leave flagship empty.
    const QList<ModelInfo> codenames = classifyGeminiModels(
        {{QStringLiteral("gemini-neon"), QStringLiteral("Gemini Neon")},
         {QStringLiteral("gemini-carbon"), QStringLiteral("Gemini Carbon")}},
        googleUrl);
    QCOMPARE(codenames.size(), 2);
    QVERIFY(!codenames[0].legacy);
    QVERIFY(!codenames[1].legacy);

    // Unknown future families: newest version per family is current, older ones are legacy.
    const QList<ModelInfo> future = classifyGeminiModels(
        {{QStringLiteral("gemini-4-argon"), QStringLiteral("Gemini 4 Argon")},
         {QStringLiteral("gemini-4-carbon"), QStringLiteral("Gemini 4 Carbon")},
         {QStringLiteral("gemini-3.5-argon"), QStringLiteral("Gemini 3.5 Argon")},
         {QStringLiteral("gemini-3.8-flash"), QStringLiteral("Gemini 3.8 Flash")},
         {QStringLiteral("gemini-3.7-flash"), QStringLiteral("Gemini 3.7 Flash")},
         {QStringLiteral("gemini-5-neon-preview"), QStringLiteral("Gemini 5 Neon Preview")},
         {QStringLiteral("gemini-5-flash-exp"), QStringLiteral("Gemini 5 Flash Exp")}},
        googleUrl);
    QMap<QString, bool> legacyById;
    for (const ModelInfo &m : future)
        legacyById.insert(m.value, m.legacy);
    QVERIFY(!legacyById.value(QStringLiteral("gemini-4-argon")));
    QVERIFY(!legacyById.value(QStringLiteral("gemini-4-carbon")));
    QVERIFY(legacyById.value(QStringLiteral("gemini-3.5-argon")));
    QVERIFY(!legacyById.value(QStringLiteral("gemini-3.8-flash")));
    QVERIFY(legacyById.value(QStringLiteral("gemini-3.7-flash")));
    QVERIFY(!legacyById.value(QStringLiteral("gemini-5-neon-preview")));
    QVERIFY(legacyById.value(QStringLiteral("gemini-5-flash-exp")));

    // Real IDs observed from the Google API.
    const char *const realIds[] = {
        "gemini-2.5-pro", "gemini-2.5-flash", "gemini-2.5-flash-lite", "gemini-flash-latest",
        "gemini-3-flash-preview", "gemini-3.1-pro-preview", "gemini-3.1-flash-lite",
        "gemini-3.5-flash", "gemini-3.5-flash-lite", "gemini-3.5-transcribe", "gemini-3.6-flash",
        "gemini-3.7-flash", "gemini-3.8-flash", "gemini-4-argon", "gemini-4-carbon",
        "gemini-4-hydrogen", "gemini-4-neon", "gemini-helium", "gemini-4-helium",
        "gemini-nano-banana-3", "lyria-4", "genie-4", "gemma-4-31b-it"};
    QList<OpenAIModelEntry> realEntries;
    for (const char *id : realIds)
        realEntries.append({QString::fromLatin1(id), QString()});
    QMap<QString, bool> realLegacy;
    for (const ModelInfo &m : classifyGeminiModels(realEntries, googleUrl))
        realLegacy.insert(m.value, m.legacy);
    for (const char *id : {"gemini-4-argon", "gemini-4-carbon", "gemini-4-hydrogen", "gemini-4-neon",
                           "gemini-4-helium", "gemini-3.8-flash", "gemini-3.5-flash-lite",
                           "gemini-3.1-pro-preview", "gemini-2.5-pro"})
        QVERIFY2(!realLegacy.value(QString::fromLatin1(id), true), id);
    for (const char *id : {"gemini-3.7-flash", "gemini-3.6-flash", "gemini-3.5-flash",
                           "gemini-3-flash-preview", "gemini-3.1-flash-lite", "gemini-helium"})
        QVERIFY2(realLegacy.value(QString::fromLatin1(id), false), id);
    QVERIFY(!realLegacy.contains(QStringLiteral("gemini-3.5-transcribe")));
    QVERIFY(!realLegacy.contains(QStringLiteral("lyria-4")));
}

QTEST_MAIN(TestOpenAICompat)
#include "test_openai_compat.moc"
