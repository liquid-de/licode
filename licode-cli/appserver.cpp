// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "appserver.h"

#include "claude/claudechoices.h"
#include "claude/claudelaunch.h"
#include "claude/claudeprobe.h"
#include "claude/claudesession.h"
#include "claude/claudeversion.h"
#include "codex/codexprobe.h"
#include "codex/codexsession.h"
#include "codex/codexversion.h"
#include "local/ollamamanager.h"
#include "openai/geminiusagetracker.h"
#include "openai/openaicompatclient.h"
#include "openai/openaicompatession.h"
#include "openai/openterminalexecutor.h"
#include "imagegeneration.h"
#include "sessionnamer.h"
#include "import/runtimestores.h"
#include "config.h"
#include "diff/diffjson.h"
#include "diff/workspacesnapshot.h"
#include "discovery.h"
#include "exitcode.h"
#include "output.h"
#include "privatefiles.h"
#include "project.h"
#include "redactor.h"
#include "runtimeenvironment.h"
#include "sessioncontext.h"
#include "sessionstore.h"
#include "skillsstore.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMap>
#include <QPointer>
#include <QUuid>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QSocketNotifier>
#include <QTemporaryDir>
#include <QUrl>
#include <QThreadPool>
#include <QProcess>
#include <QTimer>
#include <QXmlStreamReader>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <unistd.h>
#include <utility>
#if defined(Q_OS_LINUX)
#include <sys/prctl.h>
#endif

namespace licode::cli {

namespace {

// JSON-RPC error codes. -32xxx below -32000 are the standard ones.
enum RpcError : int {
    ParseError = -32700,
    InvalidRequest = -32600,
    MethodNotFound = -32601,
    InvalidParams = -32602,
    // Licode's own:
    Refused = -32000,        // a check refused it; data: {exit_code, kind, message}
    LaunchRefused = -32001,  // a session could not start; data: {exit_code, kind, message, ...}
    NotInitialized = -32002,
    WrongState = -32003,     // e.g. a prompt while a turn runs; data: {kind, message}
    UnknownSession = -32004,
};

enum class AccountRequest { Usage, Models };

constexpr qsizetype kMaxLineBytes = 16 * 1024 * 1024;
constexpr qsizetype kMaxPromptChars = 1024 * 1024;
constexpr qsizetype kMaxSideQuestionChars = 32 * 1024;
constexpr qsizetype kMaxSideResponseChars = 256 * 1024;
constexpr qsizetype kMaxSideHistory = 50;

int g_signalPipe[2] = {-1, -1};

void onSignal(int sig)
{
    const char c = char(sig);
    const int saved = errno;
    (void)!::write(g_signalPipe[1], &c, 1);
    errno = saved;
}

QString sessionStateName(AgentSession::State s)
{
    switch (s) {
    case AgentSession::State::NotStarted:
    case AgentSession::State::Starting: return QStringLiteral("starting");
    case AgentSession::State::Idle: return QStringLiteral("idle");
    case AgentSession::State::Busy: return QStringLiteral("busy");
    case AgentSession::State::Interrupting: return QStringLiteral("interrupting");
    case AgentSession::State::Ended: return QStringLiteral("ended");
    }
    return QStringLiteral("ended");
}

QJsonValue optionalNumber(const std::optional<double> &v)
{
    return v ? QJsonValue(*v) : QJsonValue(QJsonValue::Null);
}

QJsonObject usageReportToJson(const UsageReport &r)
{
    QJsonArray limits;
    for (const UsageLimit &l : r.limits) {
        limits.append(QJsonObject{{QStringLiteral("kind"), l.kind},
                                  {QStringLiteral("group"), l.group},
                                  {QStringLiteral("scope"), l.scope},
                                  {QStringLiteral("used_percent"), l.usedPercent},
                                  {QStringLiteral("precise"), l.hasPrecise},
                                  {QStringLiteral("severity"), l.severity},
                                  {QStringLiteral("resets_at"), l.resetsAt},
                                  {QStringLiteral("active"), l.isActive},
                                  {QStringLiteral("bucket_id"), l.bucketId},
                                  {QStringLiteral("bucket_name"), l.bucketName},
                                  {QStringLiteral("model"), l.model},
                                  {QStringLiteral("window_minutes"), l.windowMinutes}});
    }
    QJsonObject out{{QStringLiteral("subscription_type"), r.subscriptionType},
                    {QStringLiteral("rate_limits_available"), r.rateLimitsAvailable},
                    {QStringLiteral("rate_limits_unavailable_reason"), r.rateLimitsUnavailableReason},
                    {QStringLiteral("limits"), limits},
                    {QStringLiteral("session_cost_usd"),
                     r.hasSessionCost ? QJsonValue(r.sessionCostUsd) : QJsonValue(QJsonValue::Null)},
                    {QStringLiteral("session_duration_ms"), r.sessionDurationMs},
                    {QStringLiteral("session_api_duration_ms"), r.sessionApiDurationMs}};
    if (r.credits) {
        out.insert(QStringLiteral("credits"), QJsonObject{{QStringLiteral("balance"), r.credits->balance},
                                                         {QStringLiteral("unlimited"), r.credits->unlimited},
                                                         {QStringLiteral("has_credits"), r.credits->hasCredits}});
    }
    if (r.extraUsage) {
        const ClaudeExtraUsage &e = *r.extraUsage;
        out.insert(QStringLiteral("extra_usage"),
                   QJsonObject{{QStringLiteral("enabled"), e.enabled},
                               {QStringLiteral("spend_limit_reached"), e.spendLimitReached},
                               {QStringLiteral("used_amount"), optionalNumber(e.usedAmount)},
                               {QStringLiteral("limit_amount"), optionalNumber(e.limitAmount)},
                               {QStringLiteral("used_percent"), optionalNumber(e.usedPercent)},
                               {QStringLiteral("currency"), e.currency},
                               {QStringLiteral("disabled_reason"), e.disabledReason}});
    }
    return out;
}

QJsonArray sourcesToJson(const QList<ProjectSource> &sources)
{
    QJsonArray out;
    for (const ProjectSource &s : sources)
        out.append(QJsonObject{{QStringLiteral("path"), s.path},
                               {QStringLiteral("kind"), s.kind},
                               {QStringLiteral("executable"), s.executable}});
    return out;
}

// A JSON-RPC failure raised while handling a request.
struct RpcFailure {
    int code;
    QString message;
    QJsonValue data = QJsonValue::Null;
};

RpcFailure refusal(int code, ExitCode exit, const QString &kind, const QString &message, QJsonObject extra = {})
{
    extra.insert(QStringLiteral("exit_code"), int(exit));
    extra.insert(QStringLiteral("kind"), kind);
    extra.insert(QStringLiteral("message"), message);
    return {code, message, extra};
}

RpcFailure wrongState(const QString &kind, const QString &message)
{
    return {WrongState, message, QJsonObject{{QStringLiteral("kind"), kind}, {QStringLiteral("message"), message}}};
}

// Parameter readers. Each throws RpcFailure(InvalidParams) on a bad type.
struct Params {
    QJsonObject o;

    [[noreturn]] static void bad(const QString &why) { throw RpcFailure{InvalidParams, why}; }

    QString string(const char *key, bool required = true, qsizetype maxLength = 4096) const
    {
        const QJsonValue v = o.value(QLatin1StringView(key));
        if (v.isUndefined() || v.isNull()) {
            if (required)
                bad(QStringLiteral("missing \"%1\"").arg(QLatin1StringView(key)));
            return {};
        }
        if (!v.isString())
            bad(QStringLiteral("\"%1\" must be a string").arg(QLatin1StringView(key)));
        const QString s = v.toString();
        if (s.size() > maxLength)
            bad(QStringLiteral("\"%1\" is too long").arg(QLatin1StringView(key)));
        return s;
    }

    std::optional<bool> boolean(const char *key) const
    {
        const QJsonValue v = o.value(QLatin1StringView(key));
        if (v.isUndefined() || v.isNull())
            return std::nullopt;
        if (!v.isBool())
            bad(QStringLiteral("\"%1\" must be true or false").arg(QLatin1StringView(key)));
        return v.toBool();
    }

    std::optional<qint64> integer(const char *key, qint64 min, qint64 max) const
    {
        const QJsonValue v = o.value(QLatin1StringView(key));
        if (v.isUndefined() || v.isNull())
            return std::nullopt;
        const double d = v.toDouble(-1.0);
        if (!v.isDouble() || d != double(qint64(d)) || d < double(min) || d > double(max))
            bad(QStringLiteral("\"%1\" must be a whole number from %2 to %3").arg(QLatin1StringView(key)).arg(min).arg(max));
        return qint64(d);
    }

    PermissionMode mode(const char *key, PermissionMode fallback) const
    {
        const QString name = string(key, false, 64);
        if (name.isEmpty())
            return fallback;
        const auto m = parsePermissionMode(name);
        if (!m)
            bad(QStringLiteral("unknown permission mode \"%1\" (expected %2)")
                    .arg(name, permissionModeNames().join(QStringLiteral(", "))));
        return *m;
    }

    // Accepts only names a runtime takes as a --model value: no option-like
    // or control characters, since it ends up on Claude Code's command line.
    QString model(const char *key, bool required) const
    {
        const QString m = string(key, required, 200);
        static const QRegularExpression valid(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:/\\[\\]@-]*$"));
        if (!m.isEmpty() && !valid.match(m).hasMatch())
            bad(QStringLiteral("\"%1\" is not a valid model name").arg(QLatin1StringView(key)));
        return m;
    }

    // An absolute, existing directory.
    QString directory(const char *key) const
    {
        const QString d = string(key, true, 4096);
        if (!QDir::isAbsolutePath(d))
            bad(QStringLiteral("\"%1\" must be an absolute path").arg(QLatin1StringView(key)));
        const QFileInfo fi(d);
        if (!fi.exists())
            bad(QStringLiteral("\"%1\" does not exist").arg(d));
        if (!fi.isDir())
            bad(QStringLiteral("\"%1\" is not a directory").arg(d));
        return QDir::cleanPath(d);
    }
};

std::optional<ReasoningEffort> effortParam(const Params &p, const char *key, bool *given)
{
    const QJsonValue v = p.o.value(QLatin1StringView(key));
    *given = !v.isUndefined();
    if (v.isUndefined() || v.isNull())
        return std::nullopt;
    if (!v.isString())
        Params::bad(QStringLiteral("\"%1\" must be a string or null").arg(QLatin1StringView(key)));
    const auto e = parseReasoningEffort(v.toString());
    if (!e)
        Params::bad(QStringLiteral("unknown reasoning effort \"%1\" (expected %2)")
                        .arg(v.toString(), reasoningEffortNames().join(QStringLiteral(", "))));
    return e;
}

// turn/start "attachments": pictures (base64, a known image type whose bytes
// match it) and text files (UTF-8 text). Claude's limit for one picture is
// 5 MiB of base64; the total keeps a request well under kMaxLineBytes.
constexpr qsizetype kMaxAttachments = 10;
constexpr qsizetype kMaxImageBase64Chars = 5 * 1024 * 1024;
constexpr qsizetype kMaxAttachmentTextChars = 512 * 1024;
constexpr qsizetype kMaxAttachmentTotalChars = 8 * 1024 * 1024;

bool imageBytesMatch(const QString &mediaType, const QByteArray &b)
{
    if (mediaType == QLatin1String("image/png"))
        return b.startsWith("\x89PNG\r\n\x1a\n");
    if (mediaType == QLatin1String("image/jpeg"))
        return b.startsWith("\xff\xd8\xff");
    if (mediaType == QLatin1String("image/gif"))
        return b.startsWith("GIF87a") || b.startsWith("GIF89a");
    if (mediaType == QLatin1String("image/webp"))
        return b.size() >= 12 && b.startsWith("RIFF") && b.mid(8, 4) == "WEBP";
    return false;
}

QString publishedImageType(const QByteArray &bytes)
{
    if (bytes.isEmpty() || bytes.size() > kMaxPublishedImageBytes)
        return {};
    for (const char *mime : {"image/png", "image/jpeg", "image/webp", "image/gif"}) {
        const QString type = QString::fromLatin1(mime);
        if (imageBytesMatch(type, bytes))
            return type;
    }
    // The renderer displays SVG only in an image element. Reject DTDs before
    // parsing the root so entities cannot bring in content from elsewhere.
    QXmlStreamReader xml(bytes);
    bool svg = false;
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::DTD)
            return {};
        if (token == QXmlStreamReader::StartElement && !svg) {
            if (xml.name() != QLatin1String("svg") || xml.namespaceUri() != QLatin1String("http://www.w3.org/2000/svg"))
                return {};
            svg = true;
        }
    }
    return svg && !xml.hasError() ? QStringLiteral("image/svg+xml") : QString();
}

QList<PromptAttachment> attachmentsParam(const Params &p)
{
    const QJsonValue v = p.o.value(QStringLiteral("attachments"));
    if (v.isUndefined() || v.isNull())
        return {};
    if (!v.isArray())
        Params::bad(QStringLiteral("\"attachments\" must be a list"));
    const QJsonArray list = v.toArray();
    if (list.size() > kMaxAttachments)
        Params::bad(QStringLiteral("at most %1 attachments per prompt").arg(kMaxAttachments));
    QList<PromptAttachment> out;
    qsizetype total = 0;
    for (qsizetype i = 0; i < list.size(); ++i) {
        if (!list.at(i).isObject())
            Params::bad(QStringLiteral("attachment %1 must be an object").arg(i + 1));
        const Params a{list.at(i).toObject()};
        PromptAttachment item;
        // The name reaches the model inside a tag: one line, no quotes.
        QString name = a.string("name", false, 255);
        for (QChar &c : name) {
            if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format
                || c == QLatin1Char('"') || c == QLatin1Char('<') || c == QLatin1Char('>'))
                c = QLatin1Char('_');
        }
        const QString type = a.string("type", true, 16);
        if (type == QLatin1String("image")) {
            item.kind = PromptAttachment::Kind::Image;
            item.mediaType = a.string("media_type", true, 32);
            item.data = a.string("data", true, kMaxImageBase64Chars);
            const auto decoded = QByteArray::fromBase64Encoding(item.data.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded || (*decoded).isEmpty())
                Params::bad(QStringLiteral("attachment %1 is not valid base64").arg(i + 1));
            if (!imageBytesMatch(item.mediaType, *decoded))
                Params::bad(QStringLiteral("attachment %1 is not a PNG, JPEG, GIF or WebP picture of its media_type").arg(i + 1));
            item.bytes = (*decoded).size();
            item.name = name.isEmpty() ? QStringLiteral("image") : name;
        } else if (type == QLatin1String("text")) {
            item.kind = PromptAttachment::Kind::Text;
            item.data = a.string("text", true, kMaxAttachmentTextChars);
            if (item.data.contains(QChar(0)))
                Params::bad(QStringLiteral("attachment %1 is not text").arg(i + 1));
            item.bytes = item.data.toUtf8().size();
            item.name = name.isEmpty() ? QStringLiteral("file.txt") : name;
        } else {
            Params::bad(QStringLiteral("attachment %1 has unknown type \"%2\" (expected image or text)").arg(i + 1).arg(type));
        }
        total += item.data.size();
        if (total > kMaxAttachmentTotalChars)
            Params::bad(QStringLiteral("the attachments are too large together (at most %1 MiB)").arg(kMaxAttachmentTotalChars / (1024 * 1024)));
        out.append(item);
    }
    return out;
}

// HOME, the XDG folders and Licode's config folder must be absolute before
// Licode reads its configuration (the check `licode doctor` and every run
// make first). With no project open, nothing is "inside the project".
QString profileProblem()
{
    const RuntimeEnvironment env = runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {});
    QString problem = env.profileDirectoryError();
    if (problem.isEmpty())
        problem = configDirectoryProblem({});
    return problem;
}

// ----------------------------------------------------------------- server

class AppServer;

// One desktop session: a project (or private scratch folder), its diff
// baseline and the current conversation's runtime process (Claude Code or
// Codex; one runtime per session).
struct SessionMailbox {
    QString label;
    QList<QJsonObject> inbox;
};

// A worker's verify command: its own time limit, the output kept for the
// worker and for status, and how often a failure goes back to the worker.
constexpr int kVerifyTimeoutMs = 10 * 60 * 1000;
constexpr qsizetype kVerifyOutputChars = 6000;
constexpr int kMaxVerifyRetries = 2;

constexpr auto kSessionActions = "start, models, list, list_saved, rename, close, delete, status, send, receive, publish_image, generate_image, image_status, register or unregister";

struct SessionChange {
    QString requestId;
    QString sourceId;
    QString targetId;
    bool deleteSaved;
    std::function<void(const QJsonObject &)> reply;
};

struct ServerSession {
    QString id;
    QString label;
    QString parentId;
    QString creatorId;
    QString capability;
    QString initialPrompt;
    QString title; // an unsaved session's title, set by session/rename (saved ones use saved->title)
    QString lastResult;
    QString lastStatus;
    QString lastErrorKind;    // why the last turn ended with an error, e.g. "tool_loop_limit"
    QString lastErrorMessage;
    QJsonObject lastUsage;
    // Optional `verify` from session start: run after each turn; a failure goes
    // back to the worker as its next prompt, at most kMaxVerifyRetries times.
    QString verifyCommand;
    QString verifyStatus; // "", "running", "retrying", "passed" or "failed"
    QString verifyOutput;
    int verifyExitCode = 0;
    int verifyRetries = 0;
    bool verifyRetryTurn = false;
    std::unique_ptr<QProcess> verifyProcess;
    QList<QJsonObject> inbox;
    QMap<QString, SessionMailbox> subagents;
    RuntimeLaunch launch;
    std::unique_ptr<QTemporaryDir> scratch; // a chat without a project folder
    std::unique_ptr<QTemporaryDir> temporaryImages;
    std::unique_ptr<ImageGeneration> imageJob;
    QJsonObject imageJobStatus;
    WorkspaceSnapshot baseline;
    std::unique_ptr<AgentSession> agent;
    bool trusted = false;
    QString trustedInstructions;
    QString resumeId; // an imported session the first conversation continues
    // A saved session (sessionstore.h): its record, the runtime session the
    // first conversation resumes, and the events of earlier app runs.
    std::optional<SavedSession> saved;
    QString savedResumeId;
    struct Edit {
        QJsonValue id;
        int turn;
        QString text;
        QList<PromptAttachment> attachments;
    };
    std::optional<Edit> edit;
    bool sideQuestionPending = false;
    PermissionMode mode = PermissionMode::Manual;
    QString model;
    std::optional<ReasoningEffort> effort;
    int conversation = 0;
    bool everReady = false;
    std::optional<std::pair<int, QString>> ended;
    // The session panel: the branch last reported, and watches on .git
    // and the memory folder so the client hears of changes.
    GitHead head;
    std::unique_ptr<QFileSystemWatcher> watcher;
    QString memoryDir;
    QStringList pendingSections;
};

class AppServer : public QObject
{
public:
    int run()
    {
        if (::pipe2(g_signalPipe, O_CLOEXEC | O_NONBLOCK) == 0) {
            struct sigaction sa = {};
            sa.sa_handler = onSignal;
            sigemptyset(&sa.sa_mask);
            for (int sig : {SIGTERM, SIGINT, SIGHUP})
                ::sigaction(sig, &sa, nullptr);
            m_signals = std::make_unique<QSocketNotifier>(g_signalPipe[0], QSocketNotifier::Read);
            connect(m_signals.get(), &QSocketNotifier::activated, this, [this] {
                char buf[16];
                while (::read(g_signalPipe[0], buf, sizeof buf) > 0) {
                }
                shutdown(ExitSuccess);
            });
        }
        ::signal(SIGPIPE, SIG_IGN);
#if defined(Q_OS_LINUX)
        // The desktop's main process owns this server: if it dies (even by a
        // crash), stop. Stopping stops every runtime too.
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif

        ::fcntl(STDIN_FILENO, F_SETFL, ::fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
        m_input = std::make_unique<QSocketNotifier>(STDIN_FILENO, QSocketNotifier::Read);
        connect(m_input.get(), &QSocketNotifier::activated, this, [this] { onInput(); });
        m_workers.setMaxThreadCount(4);
        connect(&m_ollama, &OllamaManager::pullProgress, this,
                [this](const QString &pullId, const QString &model, const QString &status,
                       qint64 completed, qint64 total, int percent,
                       bool done, bool ok, const QString &error) {
                    if (done && ok)
                        m_modelLists.erase(Runtime::Local);
                    notify(QStringLiteral("localModels/pullProgress"), {
                        {QStringLiteral("pull_id"), pullId},
                        {QStringLiteral("model"), model},
                        {QStringLiteral("status"), status},
                        {QStringLiteral("completed"), double(completed)},
                        {QStringLiteral("total"), double(total)},
                        {QStringLiteral("percent"), percent},
                        {QStringLiteral("done"), done},
                        {QStringLiteral("ok"), ok},
                        {QStringLiteral("error"), error},
                    });
                });
        startSessionBridge();
        m_loop.exec();
        return m_exitCode;
    }

private:
    // ------------------------------------------------------------ transport

    void startSessionBridge()
    {
        m_bridge.setSocketOptions(QLocalServer::UserAccessOption);
        if (!m_bridge.listen(QStringLiteral("licode-") + QUuid::createUuid().toString(QUuid::WithoutBraces)))
            return;
        connect(&m_bridge, &QLocalServer::newConnection, this, [this] {
            while (QLocalSocket *socket = m_bridge.nextPendingConnection()) {
                socket->setReadBufferSize(kMaxLineBytes + 1);
                connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
                QTimer::singleShot(60000, socket, &QLocalSocket::disconnectFromServer);
                auto receive = [this, socket] {
                    if (!socket->canReadLine()) {
                        if (socket->bytesAvailable() > kMaxLineBytes)
                            socket->disconnectFromServer();
                        return;
                    }
                    socket->disconnect(this);
                    auto reply = [socket = QPointer<QLocalSocket>(socket)](const QJsonObject &message) {
                        if (!socket || socket->state() != QLocalSocket::ConnectedState)
                            return;
                        socket->write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
                        socket->disconnectFromServer();
                    };
                    try {
                        const auto doc = QJsonDocument::fromJson(socket->readLine(kMaxLineBytes + 1));
                        if (!doc.isObject())
                            Params::bad(QStringLiteral("expected a JSON object"));
                        const auto result = agentSessionCommand({doc.object()}, socket, reply);
                        if (!result.isUndefined())
                            reply({{QStringLiteral("result"), result}});
                    } catch (const RpcFailure &failure) {
                        reply({{QStringLiteral("error"), failure.message}});
                    }
                };
                connect(socket, &QLocalSocket::readyRead, this, receive);
                receive();
            }
        });
    }

    static QString sessionDirectoryFilter(const Params &p, bool required)
    {
        const QString directory = p.string("directory", required);
        if (directory.isEmpty() && !required)
            return {};
        if (!QDir::isAbsolutePath(directory))
            Params::bad(QStringLiteral("\"directory\" must be an absolute launch directory"));
        return QDir::cleanPath(directory);
    }

    QJsonValue requestSessionChange(const Params &p, ServerSession &source, bool removeSaved, QLocalSocket *socket,
                                    const std::function<void(const QJsonObject &)> &reply)
    {
        if (source.agent->mode() == PermissionMode::Plan)
            throw RpcFailure{InvalidRequest, QStringLiteral("session changes are unavailable in plan mode")};
        if (m_sessionChange)
            throw wrongState(QStringLiteral("confirmation_pending"), QStringLiteral("another session change is awaiting desktop confirmation"));
        QJsonObject details;
        QString targetId;
        if (removeSaved) {
            const SavedSession saved = savedParam(p);
            targetId = saved.id;
            details = {{QStringLiteral("title"), saved.title},
                       {QStringLiteral("directory"), saved.directory}};
        } else {
            const ServerSession &target = session(p);
            targetId = target.id;
            details = {{QStringLiteral("title"), target.saved ? target.saved->title : target.label},
                       {QStringLiteral("directory"), target.scratch ? QString() : target.launch.project.launchDir}};
        }
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_sessionChange.emplace(SessionChange{id, source.id, targetId, removeSaved, reply});
        connect(socket, &QLocalSocket::disconnected, this, [this, id] {
            if (m_sessionChange && m_sessionChange->requestId == id)
                cancelSessionChange(m_sessionChange->sourceId);
        });
        details.insert(QStringLiteral("request_id"), id);
        details.insert(QStringLiteral("source_id"), source.id);
        details.insert(QStringLiteral("target_id"), targetId);
        details.insert(QStringLiteral("action"), removeSaved ? QStringLiteral("delete") : QStringLiteral("close"));
        notify(QStringLiteral("session/confirmationRequested"), details);
        return QJsonValue::Undefined;
    }

    void cancelSessionChange(const QString &sourceId)
    {
        if (!m_sessionChange || m_sessionChange->sourceId != sourceId)
            return;
        const auto change = std::exchange(m_sessionChange, std::nullopt);
        notify(QStringLiteral("session/confirmationCancelled"), {{QStringLiteral("request_id"), change->requestId}});
        change->reply({{QStringLiteral("error"), QStringLiteral("session change request expired")}});
    }

    QJsonValue answerSessionChange(const Params &p)
    {
        const QString id = p.string("request_id", true, 64);
        const auto approved = p.boolean("approved");
        if (!approved)
            Params::bad(QStringLiteral("missing \"approved\""));
        if (!m_sessionChange || m_sessionChange->requestId != id)
            return QJsonObject{{QStringLiteral("approved"), false}};
        const auto change = std::exchange(m_sessionChange, std::nullopt);
        const auto source = m_sessions.find(change->sourceId);
        QJsonObject result{{QStringLiteral("approved"), false}};
        if (*approved && !m_quitting && source != m_sessions.end()
            && source->second->agent->state() == AgentSession::State::Busy
            && source->second->agent->mode() != PermissionMode::Plan) {
            try {
                if (change->deleteSaved)
                    result = savedDelete({{{QStringLiteral("id"), change->targetId}}}).toObject();
                else
                    result = sessionClose({{{QStringLiteral("session_id"), change->targetId}}}).toObject();
                result.insert(QStringLiteral("approved"), true);
            } catch (const RpcFailure &failure) {
                change->reply({{QStringLiteral("error"), failure.message}});
                throw;
            }
        }
        change->reply({{QStringLiteral("result"), result}});
        return result;
    }

    QString imageDirectory(const ServerSession &s) const
    {
        if (s.saved)
            return SessionStore().imageDirectory(s.saved->id);
        return s.temporaryImages ? s.temporaryImages->path() : QString();
    }

    QJsonObject publishImage(ServerSession &target, const QByteArray &bytes, const QString &caption)
    {
        const QString type = publishedImageType(bytes);
        if (type.isEmpty())
            Params::bad(QStringLiteral("expected a PNG, JPEG, WebP, GIF or SVG image up to 10 MiB"));
        if (!target.saved && !target.temporaryImages) {
            auto dir = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/licode-images-XXXXXX"));
            if (!dir->isValid())
                throw RpcFailure{Refused, QStringLiteral("could not create private image storage")};
            target.temporaryImages = std::move(dir);
        }
        const QString dir = imageDirectory(target);
        QString error;
        if (!PrivateFiles::ensureDirectory(dir, &error))
            throw RpcFailure{Refused, error};
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QJsonObject image{
            {QStringLiteral("id"), id},
            {QStringLiteral("media_type"), type},
            {QStringLiteral("caption"), Redactor::redact(caption)}
        };
        QJsonObject stored = image;
        stored.insert(QStringLiteral("data"), QString::fromLatin1(bytes.toBase64()));
        if (!PrivateFiles::writeJson(dir + QLatin1Char('/') + id + QStringLiteral(".json"), stored, &error))
            throw RpcFailure{Refused, error};
        target.agent->publishImage(image);
        return image;
    }

    ServerSession &imageTarget(const Params &p, ServerSession &source)
    {
        const QString target = p.string("target", false, 16);
        if (target.isEmpty() || target == QLatin1String("self"))
            return source;
        if (target != QLatin1String("parent"))
            Params::bad(QStringLiteral("image target must be self or parent"));
        const auto parent = m_sessions.find(source.creatorId);
        if (parent == m_sessions.end() || source.creatorId != source.parentId
            || !parent->second->agent || parent->second->agent->state() != AgentSession::State::Busy
            || parent->second->agent->mode() == PermissionMode::Plan)
            throw RpcFailure{WrongState, QStringLiteral("the requesting parent turn is unavailable")};
        return *parent->second;
    }

    void cancelImageJob(ServerSession &s)
    {
        if (s.imageJob)
            s.imageJob.release()->deleteLater();
        s.imageJobStatus = {};
    }

    QJsonObject generateImage(const Params &p, ServerSession &target)
    {
        requireSafeProfile();
        if (target.imageJob)
            throw wrongState(QStringLiteral("generation_running"), QStringLiteral("image generation is already running"));
        const QString prompt = p.string("prompt", true, 16000);
        const QString caption = p.string("caption", false, 512);
        if (prompt.trimmed().isEmpty())
            Params::bad(QStringLiteral("image prompt is empty"));
        auto job = std::make_unique<ImageGeneration>(this);
        const QString id = target.id;
        QString error;
        const QString provider = job->start(loadUserConfig(), prompt, &error);
        if (provider.isEmpty())
            throw RpcFailure{Refused, error};
        ImageGeneration *const pending = job.get();
        target.imageJobStatus = {{QStringLiteral("status"), QStringLiteral("running")},
                                 {QStringLiteral("provider"), provider}};
        connect(pending, &ImageGeneration::finished, this, [this, id, pending, caption, provider](const QByteArray &bytes, QString error) {
            const auto it = m_sessions.find(id);
            if (it == m_sessions.end() || it->second->imageJob.get() != pending)
                return;
            ServerSession &target = *it->second;
            target.imageJob.release()->deleteLater();
            if (!target.agent)
                return;
            if (error.isEmpty()) {
                try {
                    const QJsonObject image = publishImage(target, bytes, caption);
                    target.imageJobStatus = {{QStringLiteral("status"), QStringLiteral("completed")},
                                             {QStringLiteral("provider"), provider},
                                             {QStringLiteral("image"), image}};
                } catch (const RpcFailure &failure) {
                    error = failure.message;
                }
            }
            if (!error.isEmpty()) {
                target.imageJobStatus = {{QStringLiteral("status"), QStringLiteral("failed")},
                                         {QStringLiteral("provider"), provider},
                                         {QStringLiteral("error"), error}};
                target.agent->reportImageError(error);
            }
            if (target.saved && target.agent->state() == AgentSession::State::Idle)
                savedTurnFinished(target);
        });
        target.imageJob = std::move(job);
        return target.imageJobStatus;
    }

    QJsonObject readImage(const Params &p)
    {
        const auto &s = session(p);
        const QString id = p.string("id", true, 36);
        const QString dir = imageDirectory(s);
        if (!dir.isEmpty() && isValidSavedSessionId(id)) {
            const auto stored = PrivateFiles::readJson(dir + QLatin1Char('/') + id + QStringLiteral(".json"),
                                                      kMaxPublishedImageBase64 + 4096);
            if (stored.ok)
                return stored.object;
        }
        throw RpcFailure{InvalidParams, QStringLiteral("image is unavailable")};
    }

    QJsonValue agentSessionCommand(const Params &p, QLocalSocket *socket,
                                   const std::function<void(const QJsonObject &)> &reply)
    {
        const QString capability = p.string("capability", true, 64);
        ServerSession *source = nullptr;
        for (const auto &[id, s] : m_sessions) {
            if (!s->capability.isEmpty() && s->capability == capability) {
                source = s.get();
                break;
            }
        }
        const QString action = p.string("action", true, 32);
        const QString agentId = p.string("agent_id", false, 64);
        if (m_quitting || !source || !source->agent)
            throw RpcFailure{InvalidRequest, QStringLiteral("session command requires an active Licode session")};
        const auto state = source->agent->state();
        const bool backgroundSubagent = state == AgentSession::State::Idle
            && (action == QLatin1String("register") || (source->subagents.contains(agentId)
                && (action == QLatin1String("list") || action == QLatin1String("list_saved")
                    || action == QLatin1String("models") || action == QLatin1String("send")
                    || action == QLatin1String("receive") || action == QLatin1String("unregister"))));
        if (state != AgentSession::State::Busy && !backgroundSubagent)
            throw RpcFailure{InvalidRequest, QStringLiteral("session command requires an active Licode turn")};
        if (!agentId.isEmpty() && !source->subagents.contains(agentId))
            Params::bad(QStringLiteral("unknown agent_id for this session"));
        if (action == QLatin1String("generate_image") || action == QLatin1String("image_status")) {
            if (source->agent->mode() == PermissionMode::Plan)
                throw RpcFailure{InvalidRequest, QStringLiteral("image generation is unavailable in plan mode")};
            auto &target = imageTarget(p, *source);
            if (action == QLatin1String("image_status"))
                return target.imageJobStatus;
            return generateImage(p, target);
        }
        if (action == QLatin1String("publish_image")) {
            if (source->agent->mode() == PermissionMode::Plan)
                throw RpcFailure{InvalidRequest, QStringLiteral("image publishing is unavailable in plan mode")};
            const QString data = p.string("data", true, kMaxPublishedImageBase64);
            const auto bytes = QByteArray::fromBase64Encoding(data.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
            if (!bytes)
                Params::bad(QStringLiteral("invalid image data"));
            return publishImage(imageTarget(p, *source), *bytes, p.string("caption", false, 512));
        }
        if (action == QLatin1String("register")) {
            if (source->subagents.size() >= 64)
                throw wrongState(QStringLiteral("too_many_subagents"), QStringLiteral("too many registered subagents"));
            const QString label = p.string("label", false, 128);
            const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            source->subagents.insert(id, {label, {}});
            return QJsonObject{{QStringLiteral("session_id"), source->id}, {QStringLiteral("agent_id"), id}};
        }
        if (action == QLatin1String("unregister")) {
            if (agentId.isEmpty())
                Params::bad(QStringLiteral("agent_id is required"));
            source->subagents.remove(agentId);
            return QJsonObject{{QStringLiteral("unregistered"), true}};
        }
        if (action == QLatin1String("list")) {
            const QString directory = sessionDirectoryFilter(p, false);
            QJsonArray sessions;
            for (const auto &[id, s] : m_sessions) {
                if (!directory.isEmpty() && (s->scratch || directory != s->launch.project.launchDir))
                    continue;
                QJsonArray subagents;
                for (auto it = s->subagents.cbegin(); it != s->subagents.cend(); ++it) {
                    subagents.append(QJsonObject{{QStringLiteral("agent_id"), it.key()},
                                                 {QStringLiteral("label"), it->label}});
                }
                sessions.append(QJsonObject{{QStringLiteral("session_id"), id},
                                            {QStringLiteral("subagents"), subagents},
                                            {QStringLiteral("parent_session_id"), s->parentId},
                                            {QStringLiteral("self"), id == source->id},
                                            {QStringLiteral("label"), s->label},
                                            {QStringLiteral("title"), s->saved ? s->saved->title : s->title},
                                            {QStringLiteral("saved_id"), s->saved ? QJsonValue(s->saved->id) : QJsonValue(QJsonValue::Null)},
                                            {QStringLiteral("runtime"), runtimeName(s->launch.runtime)},
                                            {QStringLiteral("model"), s->agent->model().isEmpty() ? s->model : s->agent->model()},
                                            {QStringLiteral("directory"), s->scratch ? QString() : s->launch.project.launchDir},
                                            {QStringLiteral("state"), sessionStateName(s->agent->state())}});
            }
            return sessions;
        }
        if (action == QLatin1String("list_saved")) {
            requireSafeProfile();
            const QString directory = sessionDirectoryFilter(p, true);
            QJsonArray sessions;
            for (const SavedSession &saved : SessionStore().list()) {
                if (!saved.archived && saved.directory == directory) {
                    sessions.append(QJsonObject{{QStringLiteral("id"), saved.id},
                                                {QStringLiteral("title"), saved.title},
                                                {QStringLiteral("runtime"), runtimeName(saved.runtime)},
                                                {QStringLiteral("model"), saved.model},
                                                {QStringLiteral("directory"), saved.directory}});
                }
            }
            return sessions;
        }
        if (action == QLatin1String("rename")) {
            if (source->agent->mode() == PermissionMode::Plan)
                throw RpcFailure{InvalidRequest, QStringLiteral("session changes are unavailable in plan mode")};
            const RenameTarget target = renameTarget(p);
            const QString title = p.string("title", false, 200);
            if (!title.trimmed().isEmpty())
                return renameNow(target, title);
            generateTitle(target, [reply](const QString &name, const RpcFailure *failure) {
                if (failure)
                    reply({{QStringLiteral("error"), failure->message}});
                else
                    reply({{QStringLiteral("result"), QJsonObject{{QStringLiteral("title"), name}}}});
            });
            return QJsonValue::Undefined;
        }
        if (action == QLatin1String("close")) {
            if (source->agent->mode() == PermissionMode::Plan)
                throw RpcFailure{InvalidRequest, QStringLiteral("session changes are unavailable in plan mode")};
            const QString targetId = session(p).id;
            QJsonObject result = sessionClose({{{QStringLiteral("session_id"), targetId}}}).toObject();
            result.insert(QStringLiteral("approved"), true);
            return result;
        }
        if (action == QLatin1String("delete"))
            return requestSessionChange(p, *source, action == QLatin1String("delete"), socket, reply);
        if (action == QLatin1String("models")) {
            const Runtime runtime = runtimeParam(p, "runtime").value_or(source->launch.runtime);
            requestAccountData(runtime, AccountRequest::Models, [reply](const QJsonObject &result, const QString &error) {
                if (error.isEmpty())
                    reply({{QStringLiteral("result"), result}});
                else
                    reply({{QStringLiteral("error"), error}});
            });
            return QJsonValue::Undefined;
        }
        if (action == QLatin1String("receive")) {
            auto &inbox = agentId.isEmpty() ? source->inbox : source->subagents[agentId].inbox;
            if (inbox.isEmpty())
                return QJsonValue::Null;
            return inbox.takeFirst();
        }
        if (action == QLatin1String("send")) {
            if (source->agent->mode() == PermissionMode::Plan)
                throw RpcFailure{InvalidRequest, QStringLiteral("messaging is unavailable in plan mode")};
            ServerSession &target = session(p);
            AgentSession &agent = liveAgent(target);
            const auto attachments = attachmentsParam(p);
            const QString text = p.string("text", attachments.isEmpty(), kMaxPromptChars);
            if (text.trimmed().isEmpty() && attachments.isEmpty())
                Params::bad(QStringLiteral("\"text\" is empty"));
            QJsonObject message{{QStringLiteral("sender_session_id"), source->id},
                                      {QStringLiteral("text"), text},
                                      {QStringLiteral("attachments"), p.o.value(QStringLiteral("attachments")).toArray()}};
            if (!agentId.isEmpty())
                message.insert(QStringLiteral("sender_agent_id"), agentId);
            const QString recipientAgentId = p.string("recipient_agent_id", false, 64);
            if (!recipientAgentId.isEmpty()) {
                auto recipient = target.subagents.find(recipientAgentId);
                if (recipient == target.subagents.end())
                    Params::bad(QStringLiteral("unknown recipient_agent_id for this session"));
                if (recipient->inbox.size() >= 16)
                    throw wrongState(QStringLiteral("inbox_full"), QStringLiteral("the recipient's inbox is full"));
                recipient->inbox.append(message);
                return QJsonObject{{QStringLiteral("queued"), true}};
            }
            if (agent.state() == AgentSession::State::Idle && target.inbox.isEmpty()
                && agent.sendPrompt(sessionMessagePrompt(message), attachments)) {
                return QJsonObject{{QStringLiteral("turn"), agent.turnCount()}, {QStringLiteral("queued"), false}};
            }
            if (target.inbox.size() >= 16)
                throw wrongState(QStringLiteral("inbox_full"), QStringLiteral("the recipient's inbox is full"));
            target.inbox.append(message);
            return QJsonObject{{QStringLiteral("queued"), true}};
        }
        if (action == QLatin1String("status")) {
            ServerSession &target = session(p);
            if (target.creatorId != source->id && target.parentId != source->id)
                throw RpcFailure{InvalidRequest, QStringLiteral("only sessions you launched or direct children can be accessed")};
            QJsonObject status{{QStringLiteral("session_id"), target.id},
                               {QStringLiteral("state"), sessionStateName(target.agent->state())},
                               {QStringLiteral("status"), target.lastStatus},
                               {QStringLiteral("pending_approvals"), int(target.agent->openApprovals().size())},
                               {QStringLiteral("result"), target.lastResult},
                               {QStringLiteral("ended"), snapshot(target).value(QStringLiteral("ended"))}};
            if (!target.lastErrorKind.isEmpty())
                status.insert(QStringLiteral("error_kind"), target.lastErrorKind);
            if (!target.lastErrorMessage.isEmpty())
                status.insert(QStringLiteral("error_message"), target.lastErrorMessage);
            if (target.verifyProcess)
                status.insert(QStringLiteral("state"), QStringLiteral("verifying"));
            if (!target.verifyCommand.isEmpty()) {
                QJsonObject verify{{QStringLiteral("status"), target.verifyStatus},
                                   {QStringLiteral("retries"), target.verifyRetries}};
                if (target.verifyStatus == QLatin1String("passed") || target.verifyStatus == QLatin1String("failed")
                    || target.verifyStatus == QLatin1String("retrying")) {
                    verify.insert(QStringLiteral("exit_code"), target.verifyExitCode);
                    verify.insert(QStringLiteral("output"), target.verifyOutput);
                }
                status.insert(QStringLiteral("verify"), verify);
            }
            if (target.launch.runtime == Runtime::Local) {
                if (const qint64 used = usedContextTokens(target.lastUsage); used > 0)
                    status.insert(QStringLiteral("context_tokens"), used);
                const auto &params = target.launch.config.localModelParams;
                const LocalModelParams merged = mergeLocalModelParams(params.value(QStringLiteral("*")),
                                                                      params.value(target.agent->model()));
                if (merged.numCtx)
                    status.insert(QStringLiteral("context_limit"), *merged.numCtx);
            }
            return status;
        }
        if (action != QLatin1String("start"))
            Params::bad(QStringLiteral("action must be %1").arg(QLatin1String(kSessionActions)));
        if (source->agent->mode() == PermissionMode::Plan)
            throw RpcFailure{InvalidRequest, QStringLiteral("session launching is unavailable in plan mode")};
        QJsonObject options;
        for (const char *key : {"directory", "scratch", "runtime", "model", "effort", "parent_session_id", "prompt"}) {
            const auto value = p.o.value(QLatin1StringView(key));
            if (!value.isUndefined())
                options.insert(QLatin1StringView(key), value);
        }
        if (!options.contains(QStringLiteral("directory")) && !options.contains(QStringLiteral("scratch"))) {
            if (source->scratch)
                options.insert(QStringLiteral("scratch"), true);
            else
                options.insert(QStringLiteral("directory"), source->launch.project.launchDir);
        }
        if (!options.contains(QStringLiteral("runtime")) && !splitQualifiedModel(p.model("model", false)).runtime)
            options.insert(QStringLiteral("runtime"), runtimeName(source->launch.runtime));
        if (!options.contains(QStringLiteral("parent_session_id")))
            options.insert(QStringLiteral("parent_session_id"), source->id);
        options.insert(QStringLiteral("trust"), QStringLiteral("open_restricted"));
        // Workers inherit the mode, but never Bypass: full access is only
        // ever chosen by the person, per session.
        const PermissionMode inherited = source->agent->mode();
        options.insert(QStringLiteral("mode"), permissionModeName(inherited == PermissionMode::Bypass ? PermissionMode::AcceptEdits : inherited));
        const QString verify = p.string("verify", false, 4096).trimmed();
        ServerSession &created = prepareSession({options}, source->id);
        created.verifyCommand = verify;
        publishState(created);
        created.agent->start();
        return QJsonObject{{QStringLiteral("session_id"), created.id}};
    }

    QString sessionMessagePrompt(const QJsonObject &message) const
    {
        QString sender = message.value(QStringLiteral("sender_session_id")).toString();
        const QString agentId = message.value(QStringLiteral("sender_agent_id")).toString();
        if (!agentId.isEmpty())
            sender += QStringLiteral(" (subagent %1)").arg(agentId);
        return QStringLiteral("Message from Licode session %1:\n%2")
            .arg(sender, message.value(QStringLiteral("text")).toString());
    }

    void deliverSessionMessage(ServerSession &s)
    {
        if (m_quitting || s.inbox.isEmpty() || s.verifyProcess || s.agent->state() != AgentSession::State::Idle
            || !s.agent->openApprovals().isEmpty())
            return;
        const QJsonObject message = s.inbox.first();
        if (s.agent->sendPrompt(sessionMessagePrompt(message), attachmentsParam({message})))
            s.inbox.removeFirst();
    }

    void onInput()
    {
        char buf[65536];
        for (;;) {
            const ssize_t n = ::read(STDIN_FILENO, buf, sizeof buf);
            if (n > 0) {
                m_buffer.append(buf, n);
                qsizetype nl;
                while ((nl = m_buffer.indexOf('\n')) >= 0) {
                    const QByteArray line = m_buffer.left(nl);
                    m_buffer.remove(0, nl + 1);
                    if (!line.trimmed().isEmpty())
                        handleLine(line);
                    if (m_quitting)
                        return;
                }
                if (m_buffer.size() > kMaxLineBytes) {
                    writeMessage({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                  {QStringLiteral("id"), QJsonValue::Null},
                                  {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), int(InvalidRequest)},
                                                                        {QStringLiteral("message"),
                                                                         QStringLiteral("message too large")}}}});
                    shutdown(ExitFailure);
                    return;
                }
                continue;
            }
            if (n == 0) {
                // The client closed our stdin: it is gone or done.
                m_input->setEnabled(false);
                shutdown(ExitSuccess);
                return;
            }
            if (errno == EINTR)
                continue;
            return; // EAGAIN: wait for more
        }
    }

    void writeMessage(const QJsonObject &message)
    {
        if (m_outputBroken)
            return;
        QByteArray bytes = QJsonDocument(message).toJson(QJsonDocument::Compact);
        bytes.append('\n');
        const char *p = bytes.constData();
        qsizetype left = bytes.size();
        while (left > 0) {
            const ssize_t n = ::write(STDOUT_FILENO, p, size_t(left));
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                m_outputBroken = true;
                QTimer::singleShot(0, this, [this] { shutdown(ExitFailure); });
                return;
            }
            p += n;
            left -= n;
        }
    }

    void respond(const QJsonValue &id, const QJsonValue &result)
    {
        writeMessage({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
                      {QStringLiteral("result"), result}});
    }

    void respondError(const QJsonValue &id, const RpcFailure &f)
    {
        QJsonObject error{{QStringLiteral("code"), f.code}, {QStringLiteral("message"), f.message}};
        if (!f.data.isNull())
            error.insert(QStringLiteral("data"), f.data);
        writeMessage({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
                      {QStringLiteral("error"), error}});
    }

    void notify(const QString &method, const QJsonObject &params)
    {
        if (!m_initialized)
            return;
        writeMessage({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("method"), method},
                      {QStringLiteral("params"), params}});
    }

    void handleLine(const QByteArray &line)
    {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            respondError(QJsonValue::Null, {ParseError, QStringLiteral("not a JSON object")});
            return;
        }
        const QJsonObject msg = doc.object();
        const QJsonValue id = msg.value(QStringLiteral("id"));
        const bool hasId = msg.contains(QStringLiteral("id"));
        if (hasId && !id.isString() && !id.isDouble()) {
            respondError(QJsonValue::Null, {InvalidRequest, QStringLiteral("\"id\" must be a string or a number")});
            return;
        }
        if (msg.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0")
            || !msg.value(QStringLiteral("method")).isString()) {
            if (!hasId && (msg.contains(QStringLiteral("result")) || msg.contains(QStringLiteral("error"))))
                return; // a response: the server sends no requests, ignore
            if (hasId)
                respondError(id, {InvalidRequest, QStringLiteral("expected a JSON-RPC 2.0 request")});
            else
                respondError(QJsonValue::Null, {InvalidRequest, QStringLiteral("expected a JSON-RPC 2.0 request")});
            return;
        }
        const QString method = msg.value(QStringLiteral("method")).toString();
        const QJsonValue params = msg.value(QStringLiteral("params"));
        if (!params.isUndefined() && !params.isObject()) {
            if (hasId)
                respondError(id, {InvalidParams, QStringLiteral("\"params\" must be an object")});
            return;
        }
        if (!hasId)
            return; // client notifications: none are defined, ignore
        try {
            if (!m_initialized && method != QLatin1String("initialize"))
                throw RpcFailure{NotInitialized, QStringLiteral("call initialize first")};
            const auto result = dispatch(method, Params{params.toObject()}, id);
            if (result)
                respond(id, *result);
        } catch (const RpcFailure &f) {
            respondError(id, f);
        }
    }

    // Returns the result, or nullopt when the method responded itself.
    std::optional<QJsonValue> dispatch(const QString &m, const Params &p, const QJsonValue &id)
    {
        if (m == QLatin1String("initialize"))
            return initialize(p);
        if (m == QLatin1String("shutdown")) {
            respond(id, QJsonObject{});
            QTimer::singleShot(0, this, [this] { shutdown(ExitSuccess); });
            return std::nullopt;
        }
        if (m == QLatin1String("config/read"))
            return configRead();
        if (m == QLatin1String("config/write"))
            return configWrite(p);
        if (m == QLatin1String("runtime/check"))
            return runtimeCheck(p, id);
        if (m == QLatin1String("runtime/requestUsage"))
            return runtimeRequestUsage(p, id);
        if (m == QLatin1String("developer/setEnabled"))
            return developerSetEnabled(p);
        if (m == QLatin1String("project/inspect"))
            return projectInspect(p);
        if (m == QLatin1String("session/start"))
            return sessionStart(p, id);
        if (m == QLatin1String("session/list"))
            return sessionList();
        if (m == QLatin1String("session/answerConfirmation"))
            return answerSessionChange(p);
        if (m == QLatin1String("session/close"))
            return sessionClose(p);
        if (m == QLatin1String("session/rename"))
            return sessionRename(p, id);
        if (m == QLatin1String("session/setTrust"))
            return sessionSetTrust(p);
        if (m == QLatin1String("session/clear"))
            return sessionClear(p);
        if (m == QLatin1String("session/readImage"))
            return readImage(p);
        if (m == QLatin1String("session/events"))
            return sessionEvents(p);
        if (m == QLatin1String("session/setModel"))
            return sessionSetModel(p);
        if (m == QLatin1String("session/setMode"))
            return sessionSetMode(p);
        if (m == QLatin1String("session/setEffort"))
            return sessionSetEffort(p);
        if (m == QLatin1String("session/compact"))
            return sessionCompact(p);
        if (m == QLatin1String("session/requestUsage"))
            return sessionRequestUsage(p);
        if (m == QLatin1String("session/sideQuestion"))
            return sessionSideQuestion(p);
        if (m == QLatin1String("session/editPrompt"))
            return turnStart(p, id);
        if (m == QLatin1String("turn/start"))
            return turnStart(p);
        if (m == QLatin1String("turn/interrupt"))
            return turnInterrupt(p);
        if (m == QLatin1String("approval/answer"))
            return approvalAnswer(p);
        if (m == QLatin1String("diff/get"))
            return diffGet(p);
        if (m == QLatin1String("import/list"))
            return importList(p, id);
        if (m == QLatin1String("saved/list"))
            return savedList(p);
        if (m == QLatin1String("saved/read"))
            return savedRead(p);
        if (m == QLatin1String("saved/archive"))
            return savedSetArchived(p, true);
        if (m == QLatin1String("saved/restore"))
            return savedSetArchived(p, false);
        if (m == QLatin1String("saved/delete"))
            return savedDelete(p);
        if (m == QLatin1String("recent/list"))
            return recentList();
        if (m == QLatin1String("recent/remove"))
            return recentRemove(p);
        if (m == QLatin1String("import/read"))
            return importRead(p);

        if (m == QLatin1String("context/get"))
            return contextGet(p);
        if (m == QLatin1String("context/read"))
            return contextRead(p);
        if (m == QLatin1String("context/preview"))
            return contextPreview(p);
        if (m == QLatin1String("context/write"))
            return contextWrite(p);
        if (m == QLatin1String("context/delete"))
            return contextDelete(p);
        if (m == QLatin1String("localModels/list"))
            return localModelsList(id);
        if (m == QLatin1String("localModels/pull"))
            return localModelsPull(p);
        if (m == QLatin1String("localModels/cancelPull"))
            return localModelsCancelPull(p);
        if (m == QLatin1String("localModels/delete"))
            return localModelsDelete(p, id);
        if (m == QLatin1String("skills/list"))
            return skillsList();
        if (m == QLatin1String("skills/save"))
            return skillsSave(p);
        if (m == QLatin1String("skills/delete"))
            return skillsDelete(p);
        if (m == QLatin1String("commands/list"))
            return commandsList();
        if (m == QLatin1String("commands/save"))
            return commandsSave(p);
        if (m == QLatin1String("commands/delete"))
            return commandsDelete(p);
        if (m == QLatin1String("openWebUi/previewImport"))
            return openWebUiPreviewImport(p, id);
        if (m == QLatin1String("openWebUi/applyImport"))
            return openWebUiApplyImport(p);
        throw RpcFailure{MethodNotFound, QStringLiteral("unknown method \"%1\"").arg(m)};
    }

    // --------------------------------------------------------------- general

    QJsonValue initialize(const Params &p)
    {
        if (m_initialized)
            throw wrongState(QStringLiteral("already_initialized"), QStringLiteral("initialize was already called"));
        const auto version = p.integer("protocol_version", 0, 1000000);
        if (!version)
            Params::bad(QStringLiteral("missing \"protocol_version\""));
        if (*version != kAppServerProtocolVersion)
            throw RpcFailure{InvalidParams,
                             QStringLiteral("protocol version %1 is not supported").arg(*version),
                             QJsonObject{{QStringLiteral("supported"), QJsonArray{kAppServerProtocolVersion}}}};
        m_developerMode = p.boolean("developer_mode").value_or(false);
        m_initialized = true;
        QJsonArray modes;
        for (const QString &name : permissionModeNames())
            modes.append(QJsonObject{{QStringLiteral("mode"), name},
                                     {QStringLiteral("title"), permissionModeTitle(*parsePermissionMode(name))}});
        return QJsonObject{{QStringLiteral("protocol_version"), kAppServerProtocolVersion},
                           {QStringLiteral("event_schema"), kEventSchemaVersion},
                           {QStringLiteral("server"), QJsonObject{{QStringLiteral("name"), QStringLiteral("licode")},
                                                                  {QStringLiteral("version"),
                                                                   QStringLiteral(LICODE_VERSION)}}},
                           {QStringLiteral("runtimes"), QJsonArray{QStringLiteral("claude"), QStringLiteral("codex")}},
                           {QStringLiteral("tested_versions"),
                            QJsonObject{{QStringLiteral("claude"), QJsonArray::fromStringList(claudeTestedVersions())},
                                        {QStringLiteral("codex"), QJsonArray::fromStringList(codexTestedVersions())}}},
                           {QStringLiteral("permission_modes"), modes},
                           {QStringLiteral("efforts"), QJsonArray::fromStringList(reasoningEffortNames())},
                           {QStringLiteral("developer_mode"), m_developerMode}};
    }

    QJsonValue developerSetEnabled(const Params &p)
    {
        const auto enabled = p.boolean("enabled");
        if (!enabled)
            Params::bad(QStringLiteral("missing \"enabled\""));
        m_developerMode = *enabled;
        return QJsonObject{{QStringLiteral("developer_mode"), m_developerMode}};
    }

    void requireSafeProfile()
    {
        const QString problem = profileProblem();
        if (!problem.isEmpty())
            throw refusal(Refused, ExitTrustUnmet, QStringLiteral("unsafe_runtime_environment"), problem);
    }

    QJsonValue configRead()
    {
        requireSafeProfile();
        const UserConfig c = loadUserConfig();
        QJsonArray problems;
        for (const ConfigProblem &pr : c.problems)
            problems.append(QJsonObject{{QStringLiteral("file"), pr.file}, {QStringLiteral("message"), pr.message}});
        QJsonObject modelParams;
        for (auto it = c.localModelParams.cbegin(); it != c.localModelParams.cend(); ++it)
            modelParams.insert(it.key(), localModelParamsToJson(it.value()));
        return QJsonObject{
            {QStringLiteral("directory"), c.directory},
            {QStringLiteral("allow_bypass_permissions"), c.allowBypassPermissions},
            {QStringLiteral("diff_max_file_bytes"), c.diffMaxFileBytes > 0 ? c.diffMaxFileBytes : DiffLimits{}.maxFileBytes},
            {QStringLiteral("diff_max_total_bytes"),
             c.diffMaxTotalBytes > 0 ? c.diffMaxTotalBytes : DiffLimits{}.maxTotalBytes},
            {QStringLiteral("claude_path"), c.claudeOverrideSet ? c.claudePathOverride : QString()},
            {QStringLiteral("codex_path"), c.codexOverrideSet ? c.codexPathOverride : QString()},
            {QStringLiteral("appearance"), c.desktopAppearance},
            {QStringLiteral("user_name"), c.userName},
            {QStringLiteral("share_system_prompt"), c.shareSystemPrompt},
            {QStringLiteral("shared_system_prompt"), c.sharedSystemPrompt},
            {QStringLiteral("claude_system_prompt"), c.claudeSystemPrompt},
            {QStringLiteral("codex_system_prompt"), c.codexSystemPrompt},
            {QStringLiteral("gemini_system_prompt"), c.geminiSystemPrompt},
            {QStringLiteral("local_system_prompt"), c.localSystemPrompt},
            {QStringLiteral("session_naming"), c.sessionNaming},
            {QStringLiteral("session_naming_prompt"), c.sessionNamingPrompt},
            {QStringLiteral("gemini_api_key_set"), !effectiveGeminiApiKey(c).isEmpty()},
            {QStringLiteral("gemini_api_key_in_config"), !c.geminiApiKey.isEmpty()},
            {QStringLiteral("gemini_base_url"), c.geminiBaseUrl},
            {QStringLiteral("gemini_default_model"), c.geminiDefaultModel},
            {QStringLiteral("image_provider"), c.imageProvider},
            {QStringLiteral("image_provider_fallback"), c.imageProviderFallback},
            {QStringLiteral("local_backend"), c.localBackend},
            {QStringLiteral("ollama_url"), c.ollamaUrl},
            {QStringLiteral("open_webui_url"), c.openWebUiUrl},
            {QStringLiteral("open_webui_api_key_set"), !c.openWebUiApiKey.isEmpty()},
            {QStringLiteral("open_terminal_path"), c.openTerminalPath},
            {QStringLiteral("open_terminal_url"), c.openTerminalUrl},
            {QStringLiteral("open_terminal_api_key_set"), !c.openTerminalApiKey.isEmpty()},
            {QStringLiteral("local_model_params"), modelParams},
            {QStringLiteral("problems"), problems},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(c.warnings)},
        };
    }

    // Sessions copy the settings at launch; the Bypass opt-in must follow
    // later changes, including ones made outside the app-server.
    void applyBypassOptIn(ServerSession &s, bool allowed)
    {
        if (s.launch.config.allowBypassPermissions == allowed)
            return;
        s.launch.config.allowBypassPermissions = allowed;
        if (s.agent)
            s.agent->setBypassPermissionsAllowed(allowed);
        publishState(s);
    }

    void refreshBypassOptIn(ServerSession &s)
    {
        applyBypassOptIn(s, loadUserConfig(s.launch.config.directory).allowBypassPermissions);
    }

    QJsonValue configWrite(const Params &p)
    {
        requireSafeProfile();
        UserConfig c = loadUserConfig();
        c.allowBypassPermissions = p.boolean("allow_bypass_permissions").value_or(c.allowBypassPermissions);
        const qint64 kMax = qint64(1) << 40;
        c.diffMaxFileBytes = p.integer("diff_max_file_bytes", 1024, kMax).value_or(c.diffMaxFileBytes);
        c.diffMaxTotalBytes = p.integer("diff_max_total_bytes", 1024, kMax).value_or(c.diffMaxTotalBytes);
        if (p.o.contains(QStringLiteral("appearance"))) {
            c.desktopAppearance = p.string("appearance", false);
            if (!isDesktopAppearance(c.desktopAppearance))
                Params::bad(QStringLiteral("\"appearance\" must be \"system\", \"light\" or \"dark\""));
        }
        if (p.o.contains(QStringLiteral("user_name")))
            c.userName = p.string("user_name", false, kMaxUserNameChars).trimmed();
        c.shareSystemPrompt = p.boolean("share_system_prompt").value_or(c.shareSystemPrompt);
        if (p.o.contains(QStringLiteral("shared_system_prompt")))
            c.sharedSystemPrompt = p.string("shared_system_prompt", true, kMaxSystemPromptChars);
        if (p.o.contains(QStringLiteral("claude_system_prompt")))
            c.claudeSystemPrompt = p.string("claude_system_prompt", true, kMaxSystemPromptChars);
        if (p.o.contains(QStringLiteral("codex_system_prompt")))
            c.codexSystemPrompt = p.string("codex_system_prompt", true, kMaxSystemPromptChars);
        if (p.o.contains(QStringLiteral("gemini_system_prompt")))
            c.geminiSystemPrompt = p.string("gemini_system_prompt", true, kMaxSystemPromptChars);
        if (p.o.contains(QStringLiteral("local_system_prompt")))
            c.localSystemPrompt = p.string("local_system_prompt", true, kMaxSystemPromptChars);
        c.sessionNaming = p.boolean("session_naming").value_or(c.sessionNaming);
        if (p.o.contains(QStringLiteral("session_naming_prompt")))
            c.sessionNamingPrompt = p.string("session_naming_prompt", true, kMaxSessionNamingPromptChars);
        QString err;
        if (p.o.contains(QStringLiteral("image_provider"))) {
            const QString provider = p.string("image_provider", true, 16);
            if (provider != QLatin1String("gpt") && provider != QLatin1String("gemini"))
                Params::bad(QStringLiteral("image provider must be gpt or gemini"));
            c.imageProvider = provider;
        }
        if (const auto fallback = p.boolean("image_provider_fallback"))
            c.imageProviderFallback = *fallback;
        if (!saveUserSettings(c, &err))
            throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), err);
        for (auto &[id, s] : m_sessions)
            applyBypassOptIn(*s, c.allowBypassPermissions);
        m_modelLists.clear(); // a runtime path or provider setting may have changed
        if (p.o.contains(QStringLiteral("claude_path"))) {
            const QString path = p.string("claude_path", false);
            if (!path.isEmpty() && !QDir::isAbsolutePath(path))
                Params::bad(QStringLiteral("\"claude_path\" must be an absolute path"));
            if (!saveClaudeProviderOverride(path, &err))
                throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), err);
        }
        if (p.o.contains(QStringLiteral("codex_path"))) {
            const QString path = p.string("codex_path", false);
            if (!path.isEmpty() && !QDir::isAbsolutePath(path))
                Params::bad(QStringLiteral("\"codex_path\" must be an absolute path"));
            if (!saveProviderOverride(QStringLiteral("codex"), path, &err))
                throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), err);
        }
        bool providerSettingsTouched = false;
        auto updateProviderStr = [&](const char *key, QString &dst, int maxLen = 2048) {
            if (p.o.contains(QLatin1StringView(key))) {
                dst = p.string(key, false, maxLen);
                providerSettingsTouched = true;
            }
        };
        updateProviderStr("gemini_api_key", c.geminiApiKey, 1024);
        updateProviderStr("gemini_base_url", c.geminiBaseUrl, 1024);
        updateProviderStr("gemini_default_model", c.geminiDefaultModel, 256);
        updateProviderStr("local_backend", c.localBackend, 64);
        updateProviderStr("ollama_url", c.ollamaUrl, 1024);
        updateProviderStr("open_webui_url", c.openWebUiUrl, 1024);
        updateProviderStr("open_webui_api_key", c.openWebUiApiKey, 1024);
        updateProviderStr("open_terminal_path", c.openTerminalPath, 4096);
        updateProviderStr("open_terminal_url", c.openTerminalUrl, 1024);
        updateProviderStr("open_terminal_api_key", c.openTerminalApiKey, 1024);
        if (p.o.contains(QStringLiteral("local_model_params"))) {
            // Replaces the whole map: model id ("*" = every local model) -> params.
            const QJsonValue v = p.o.value(QStringLiteral("local_model_params"));
            if (!v.isObject())
                Params::bad(QStringLiteral("\"local_model_params\" must be an object"));
            const QJsonObject mp = v.toObject();
            if (mp.size() > 256)
                Params::bad(QStringLiteral("\"local_model_params\" has too many models"));
            QMap<QString, LocalModelParams> parsed;
            for (auto it = mp.begin(); it != mp.end(); ++it) {
                const QString model = it.key().trimmed();
                if (model.isEmpty() || model.size() > 256 || !it.value().isObject())
                    Params::bad(QStringLiteral("\"local_model_params\" entries must map a model name to an object"));
                LocalModelParams params;
                QString reason;
                if (!parseLocalModelParams(it.value().toObject(), &params, &reason))
                    Params::bad(QStringLiteral("local_model_params.%1: %2").arg(model, reason));
                if (!params.isEmpty())
                    parsed.insert(model, params);
            }
            c.localModelParams = parsed;
            providerSettingsTouched = true;
        }
        if (providerSettingsTouched) {
            if (!c.openTerminalPath.isEmpty() && !QDir::isAbsolutePath(c.openTerminalPath))
                Params::bad(QStringLiteral("\"open_terminal_path\" must be an absolute path"));
            if (!isLocalBackend(c.localBackend))
                Params::bad(QStringLiteral("\"local_backend\" must be \"ollama\" or \"open-webui\""));
            if (c.geminiBaseUrl.isEmpty())
                c.geminiBaseUrl = QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai");
            if (c.geminiDefaultModel.isEmpty())
                c.geminiDefaultModel = QStringLiteral("gemini-2.5-flash");
            if (c.ollamaUrl.isEmpty())
                c.ollamaUrl = QStringLiteral("http://127.0.0.1:11434");
            if (c.openWebUiUrl.isEmpty())
                c.openWebUiUrl = QStringLiteral("http://127.0.0.1:8080");
            if (!saveProviderSettings(c, &err))
                throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), err);
        }
        return configRead();
    }

    // Discovery, version and sign-in status, as `licode doctor` checks them;
    // `claude_path` / `codex_path` tries an override before it is saved.
    // For Codex the reply also lists the models Codex offers (model/list).
    // The subprocess probes run on a worker thread so fast requests like
    // `saved/list` are not blocked behind them.
    std::optional<QJsonValue> runtimeCheck(const Params &p, const QJsonValue &id)
    {
        requireSafeProfile();
        const Runtime runtime = runtimeParam(p, "runtime").value_or(Runtime::Claude);
        const UserConfig c = loadUserConfig();
        if (runtime == Runtime::Gemini) {
            const QString baseUrl = p.o.contains(QStringLiteral("gemini_base_url"))
                ? p.string("gemini_base_url", false, 1024) : c.geminiBaseUrl;
            const QString apiKey = p.o.contains(QStringLiteral("gemini_api_key"))
                ? p.string("gemini_api_key", false, 1024) : effectiveGeminiApiKey(c);
            QJsonObject out{
                {QStringLiteral("runtime"), QStringLiteral("gemini")},
                {QStringLiteral("endpoint"), baseUrl},
                {QStringLiteral("version"), QStringLiteral("openai-compat")},
                {QStringLiteral("version_status"), QStringLiteral("verified")},
                {QStringLiteral("tested"), true},
                {QStringLiteral("tested_versions"), QJsonArray{}},
            };
            const QString urlErr = validateEndpointUrl(baseUrl);
            if (!urlErr.isEmpty()) {
                out.insert(QStringLiteral("found"), false);
                out.insert(QStringLiteral("auth"), QJsonObject{{QStringLiteral("logged_in"), false},
                                                               {QStringLiteral("auth_method"), QStringLiteral("api_key")},
                                                               {QStringLiteral("error"), urlErr}});
                return out;
            }
            if (apiKey.isEmpty()) {
                out.insert(QStringLiteral("found"), false);
                out.insert(QStringLiteral("auth"), QJsonObject{{QStringLiteral("logged_in"), false},
                                                               {QStringLiteral("auth_method"), QStringLiteral("api_key")},
                                                               {QStringLiteral("error"), QStringLiteral("Gemini API key is not configured")}});
                return out;
            }
            const QUrl parsedBaseUrl(baseUrl, QUrl::StrictMode);
            const QString defaultModel = c.geminiDefaultModel;
            auto *client = new OpenAICompatClient(this);
            connect(client, &OpenAICompatClient::modelsListed, this,
                    [this, id, client, out, parsedBaseUrl, defaultModel](const QList<OpenAIModelEntry> &entries) mutable {
                        client->deleteLater();
                        if (m_quitting)
                            return;
                        const QList<ModelInfo> models = classifyGeminiModels(entries, parsedBaseUrl, defaultModel);
                        out.insert(QStringLiteral("found"), true);
                        out.insert(QStringLiteral("auth"), QJsonObject{{QStringLiteral("logged_in"), true},
                                                                       {QStringLiteral("auth_method"), QStringLiteral("api_key")},
                                                                       {QStringLiteral("error"), QString()}});
                        out.insert(QStringLiteral("models"), modelsToJson(models));
                        out.insert(QStringLiteral("models_reported"), true);
                        respond(id, out);
                    });
            connect(client, &OpenAICompatClient::modelsListFailed, this,
                    [this, id, client, out](const QString &error) mutable {
                        client->deleteLater();
                        if (m_quitting)
                            return;
                        out.insert(QStringLiteral("found"), false);
                        out.insert(QStringLiteral("auth"), QJsonObject{{QStringLiteral("logged_in"), false},
                                                                       {QStringLiteral("auth_method"), QStringLiteral("api_key")},
                                                                       {QStringLiteral("error"), error}});
                        out.insert(QStringLiteral("models"), QJsonArray{});
                        out.insert(QStringLiteral("models_reported"), false);
                        respond(id, out);
                    });
            client->listModels(QUrl(baseUrl, QUrl::StrictMode), apiKey);
            return std::nullopt;
        }
        if (runtime == Runtime::Local) {
            const QString backend = p.o.contains(QStringLiteral("local_backend"))
                ? p.string("local_backend", false, 64) : c.localBackend;
            const QString ollamaUrl = p.o.contains(QStringLiteral("ollama_url"))
                ? p.string("ollama_url", false, 1024) : c.ollamaUrl;
            const QString openWebUiUrl = p.o.contains(QStringLiteral("open_webui_url"))
                ? p.string("open_webui_url", false, 1024) : c.openWebUiUrl;
            const QString openWebUiApiKey = p.o.contains(QStringLiteral("open_webui_api_key"))
                ? p.string("open_webui_api_key", false, 1024) : c.openWebUiApiKey;
            const QString endpoint = backend == QLatin1String("open-webui") ? openWebUiUrl : ollamaUrl;
            const QString otPath = OpenTerminalExecutor::discoverOpenTerminal(c.openTerminalPath);
            QJsonObject out{
                {QStringLiteral("runtime"), QStringLiteral("local")},
                {QStringLiteral("backend"), backend},
                {QStringLiteral("endpoint"), endpoint},
                {QStringLiteral("version"), backend},
                {QStringLiteral("version_status"), QStringLiteral("verified")},
                {QStringLiteral("tested"), true},
                {QStringLiteral("tested_versions"), QJsonArray{}},
                {QStringLiteral("open_terminal_available"), !otPath.isEmpty() || !c.openTerminalUrl.isEmpty()},
                {QStringLiteral("open_terminal_path"), otPath},
            };
            const QString urlErr = validateEndpointUrl(endpoint);
            if (!urlErr.isEmpty()) {
                out.insert(QStringLiteral("found"), false);
                out.insert(QStringLiteral("auth"), QJsonObject{{QStringLiteral("logged_in"), false},
                                                               {QStringLiteral("auth_method"), backend},
                                                               {QStringLiteral("error"), urlErr}});
                return out;
            }
            auto *mgr = new OllamaManager(this);
            mgr->configure(backend, QUrl(ollamaUrl, QUrl::StrictMode),
                           QUrl(openWebUiUrl, QUrl::StrictMode), openWebUiApiKey);
            mgr->listInstalled([this, id, mgr, backend, out](bool reachable, const QList<LocalModelInfo> &installed,
                                                             const QString &error) mutable {
                mgr->deleteLater();
                if (m_quitting)
                    return;
                QList<ModelInfo> models;
                for (const LocalModelInfo &lm : installed) {
                    ModelInfo m;
                    m.value = lm.name;
                    m.resolvedModel = lm.name;
                    m.displayName = lm.name;
                    m.description = lm.parameterSize;
                    m.isDefault = models.isEmpty();
                    models.append(m);
                }
                out.insert(QStringLiteral("found"), reachable);
                out.insert(QStringLiteral("auth"), QJsonObject{{QStringLiteral("logged_in"), reachable},
                                                               {QStringLiteral("auth_method"), backend},
                                                               {QStringLiteral("error"), error}});
                out.insert(QStringLiteral("models"), modelsToJson(models));
                out.insert(QStringLiteral("models_reported"), reachable);
                respond(id, out);
            });
            return std::nullopt;
        }
        const bool codex = runtime == Runtime::Codex;
        bool overrideSet = codex ? c.codexOverrideSet : c.claudeOverrideSet;
        QString overridePath = codex ? c.codexPathOverride : c.claudePathOverride;
        const char *pathKey = codex ? "codex_path" : "claude_path";
        if (p.o.contains(QLatin1StringView(pathKey))) {
            overridePath = p.string(pathKey, false);
            overrideSet = !overridePath.isEmpty();
        }
        QJsonObject out{{QStringLiteral("runtime"), runtimeName(runtime)},
                        {QStringLiteral("tested_versions"),
                         QJsonArray::fromStringList(codex ? codexTestedVersions() : claudeTestedVersions())}};
        const DiscoveryResult found = discoverExecutable(
            DiscoveryOptions::defaults(runtimeName(runtime), {}, overrideSet, overridePath));
        out.insert(QStringLiteral("found"), found.found());
        out.insert(QStringLiteral("path"), found.path);
        out.insert(QStringLiteral("source"), found.source);
        out.insert(QStringLiteral("override_error"), found.overrideError);
        if (!found.found())
            return out;
        const QProcessEnvironment env = runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {}).environment;
        const QString path = found.path;
        m_workers.start([this, id, runtime, codex, path, env, out = std::move(out)]() mutable {
            const RuntimeVersionCheck version = checkRuntimeVersion(runtime, path, env);
            out.insert(QStringLiteral("version_status"), versionStatusName(version.status));
            out.insert(QStringLiteral("tested"), version.status == VersionStatus::Verified);
            if (version.text.isEmpty()) {
                out.insert(QStringLiteral("version_error"), version.error);
            } else {
                out.insert(QStringLiteral("version"), version.text);
                if (version.runnable()) {
                    if (codex) {
                        const CodexAccountProbe auth = probeCodexAccount(path, 20000, env);
                        out.insert(QStringLiteral("auth"),
                                   QJsonObject{{QStringLiteral("logged_in"),
                                                auth.loggedIn ? QJsonValue(*auth.loggedIn) : QJsonValue(QJsonValue::Null)},
                                               {QStringLiteral("auth_method"), auth.accountType},
                                               {QStringLiteral("error"), auth.error}});
                        out.insert(QStringLiteral("models"), modelsToJson(auth.models));
                        out.insert(QStringLiteral("models_reported"), auth.modelsReported);
                    } else {
                        const ClaudeAuthProbe auth = probeClaudeAuth(path, 15000, env);
                        out.insert(QStringLiteral("auth"),
                                   QJsonObject{{QStringLiteral("logged_in"),
                                                auth.loggedIn ? QJsonValue(*auth.loggedIn) : QJsonValue(QJsonValue::Null)},
                                               {QStringLiteral("auth_method"), auth.authMethod},
                                               {QStringLiteral("api_provider"), auth.apiProvider},
                                               {QStringLiteral("error"), auth.error}});
                    }
                }
            }
            QMetaObject::invokeMethod(this, [this, id, out = std::move(out)] {
                if (!m_quitting)
                    respond(id, out);
            }, Qt::QueuedConnection);
        });
        return std::nullopt;
    }

    static std::optional<Runtime> runtimeParam(const Params &p, const char *key)
    {
        const QString name = p.string(key, false, 32);
        if (name.isEmpty())
            return std::nullopt;
        const auto r = parseRuntime(name);
        if (!r)
            Params::bad(QStringLiteral("unknown runtime \"%1\" (expected claude, codex, gemini or local)").arg(name));
        return r;
    }

    static QJsonArray modelsToJson(const QList<ModelInfo> &list)
    {
        QJsonArray models;
        for (const ModelInfo &m : list) {
            QJsonArray se;
            for (ReasoningEffort e : m.supportedEfforts)
                se.append(reasoningEffortName(e));
            models.append(QJsonObject{{QStringLiteral("value"), m.value},
                                      {QStringLiteral("resolved_model"), m.resolvedModel},
                                      {QStringLiteral("display_name"), m.displayName},
                                      {QStringLiteral("description"), m.description},
                                      {QStringLiteral("is_default"), m.isDefault},
                                      {QStringLiteral("supports_effort"), m.supportsEffort},
                                      {QStringLiteral("supported_efforts"), se},
                                      {QStringLiteral("legacy"), m.legacy}});
        }
        return models;
    }

    // --------------------------------------------------------------- import

    // The user's own Claude Code and Codex history and skills, read only
    // and redacted (import/runtimestores.h). Runs on a worker thread so
    // scanning runtime history files does not block other RPC calls.
    std::optional<QJsonValue> importList(const Params &p, const QJsonValue &id)
    {
        requireSafeProfile();
        const QString what = p.string("what", false, 32);
        const std::optional<Runtime> runtime = runtimeParam(p, "runtime");
        if (!what.isEmpty() && what != QLatin1String("sessions") && what != QLatin1String("projects")
            && what != QLatin1String("skills"))
            Params::bad(QStringLiteral("\"what\" must be sessions, projects or skills"));
        const qint64 limit = (what.isEmpty() || what == QLatin1String("sessions"))
            ? p.integer("limit", 1, 5000).value_or(200)
            : 200;
        const bool hideArchived = p.boolean("hide_archived").value_or(false);
        const RuntimeStores stores = RuntimeStores::fromEnvironment(
            runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {}).environment);
        m_workers.start([this, id, what, runtime, limit, hideArchived, stores] {
            QJsonObject result;
            if (what == QLatin1String("skills")) {
                QJsonArray a;
                for (const ImportedSkill &sk : listImportedSkills(stores)) {
                    if (!runtime || sk.availableTo.contains(*runtime))
                        a.append(sk.toJson());
                }
                result = QJsonObject{{QStringLiteral("skills"), a}};
            } else {
                QList<ImportedSession> sessions = listImportedSessions(stores, runtime);
                if (what == QLatin1String("projects")) {
                    QJsonArray a;
                    for (const ImportedProject &pr : importedProjects(sessions))
                        a.append(pr.toJson());
                    result = QJsonObject{{QStringLiteral("projects"), a}};
                } else {
                    if (hideArchived) {
                        QSet<QPair<Runtime, QString>> archived;
                        for (const SavedSession &saved : SessionStore().list()) {
                            if (saved.archived && !saved.runtimeSessionId.isEmpty())
                                archived.insert({saved.runtime, saved.runtimeSessionId});
                        }
                        sessions.removeIf([&archived](const ImportedSession &s) {
                            return archived.contains({s.runtime, s.id});
                        });
                    }
                    QJsonArray a;
                    for (const ImportedSession &se : sessions) {
                        if (a.size() >= limit)
                            break;
                        a.append(se.toJson());
                    }
                    result = QJsonObject{{QStringLiteral("sessions"), a},
                                         {QStringLiteral("total"), int(sessions.size())}};
                }
            }
            QMetaObject::invokeMethod(this, [this, id, result = std::move(result)] {
                if (!m_quitting)
                    respond(id, result);
            }, Qt::QueuedConnection);
        });
        return std::nullopt;
    }

    QJsonValue importRead(const Params &p)
    {
        requireSafeProfile();
        Runtime runtime;
        QString id;
        if (!parseSessionReference(p.string("ref", true, 200), &runtime, &id))
            Params::bad(QStringLiteral("\"ref\" must be RUNTIME:ID"));
        const RuntimeStores stores = RuntimeStores::fromEnvironment(
            runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {}).environment);
        QString error;
        const auto t = readImportedTranscript(stores, runtime, id, &error);
        if (!t)
            throw RpcFailure{InvalidParams, error};
        return t->toJson();
    }

    // ------------------------------------------------------------- projects

    static QJsonObject projectJson(const RuntimeLaunch &l)
    {
        return {{QStringLiteral("launch_dir"), l.project.launchDir}, {QStringLiteral("git_root"), l.project.gitRoot}};
    }

    static QJsonObject trustJson(const RuntimeLaunch &l)
    {
        return {{QStringLiteral("required"), !l.sources.isEmpty() && !isProjectAlwaysTrusted(l.project.launchDir, l.config.directory)},
                {QStringLiteral("options"), QJsonArray{QStringLiteral("open_restricted"), QStringLiteral("trust_project")}},
                {QStringLiteral("trust_project_available"), true},
                {QStringLiteral("trust_project_unavailable_reason"), QString()}};
    }

    // The checks before a start, without starting anything: what the
    // desktop shows before its trust prompt.
    QJsonValue projectInspect(const Params &p)
    {
        const QString dir = p.directory("directory");
        const PermissionMode mode = p.mode("mode", PermissionMode::Manual);
        const Runtime runtime = runtimeParam(p, "runtime").value_or(Runtime::Claude);
        const RuntimeLaunch l = prepareLaunch(runtime, dir, mode, true);
        if (!l.ok())
            return QJsonObject{{QStringLiteral("ok"), false},
                               {QStringLiteral("exit_code"), int(l.code)},
                               {QStringLiteral("kind"), l.kind},
                               {QStringLiteral("message"), l.message}};
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("project"), projectJson(l)},
                           {QStringLiteral("sources"), sourcesToJson(l.sources)},
                           {QStringLiteral("trust"), trustJson(l)},
                           {QStringLiteral("runtime"), QJsonObject{{QStringLiteral("name"), runtimeName(l.runtime)},
                                                                   {QStringLiteral("version"), l.version},
                                                                   {QStringLiteral("version_status"), versionStatusName(l.versionStatus)}}}};
    }

    // ------------------------------------------------------------- sessions

    ServerSession &session(const Params &p)
    {
        const QString id = p.string("session_id", true, 64);
        auto it = m_sessions.find(id);
        if (it == m_sessions.end())
            throw RpcFailure{UnknownSession, QStringLiteral("no session \"%1\"").arg(id)};
        return *it->second;
    }

    QJsonObject snapshot(const ServerSession &s) const
    {
        const AgentSession *c = s.agent.get();
        QJsonArray models;
        QJsonArray efforts;
        QJsonArray approvals;
        QJsonArray rewindTurns;
        if (c) {
            if (c->canRewind() && c->state() == AgentSession::State::Idle)
                for (int turn : c->rewindTurns())
                    rewindTurns.append(turn);
            models = modelsToJson(c->models());
            for (ReasoningEffort e : c->supportedEfforts())
                efforts.append(reasoningEffortName(e));
            for (const Approval &a : c->openApprovals())
                approvals.append(approvalToJson(a));
        }
        QJsonArray modes;
        for (const QString &name : permissionModeNames()) {
            const PermissionMode m = *parsePermissionMode(name);
            const QString why = interactiveModeUnavailableReason(s.launch.runtime, m, s.launch.config);
            modes.append(QJsonObject{{QStringLiteral("mode"), name},
                                     {QStringLiteral("title"), permissionModeTitle(m)},
                                     {QStringLiteral("available"), why.isEmpty()},
                                     {QStringLiteral("reason"), why}});
        }
        const PermissionMode mode = c && c->state() != AgentSession::State::Ended ? c->mode() : s.mode;
        const std::optional<ReasoningEffort> effort = c && c->state() != AgentSession::State::Ended ? c->effort() : s.effort;
        QJsonArray commands = c ? c->commands() : QJsonArray{};
        QSet<QString> seenCommands;
        for (const QJsonValue &v : commands) {
            const QString n = normalizeCommandName(v.toObject().value(QStringLiteral("name")).toString()).toLower();
            if (!n.isEmpty())
                seenCommands.insert(n);
        }
        for (const NativeCommand &nc : listCommands()) {
            if (seenCommands.contains(nc.name.toLower()))
                continue;
            seenCommands.insert(nc.name.toLower());
            QJsonObject entry{
                {QStringLiteral("name"), nc.name},
                {QStringLiteral("description"), nc.description.isEmpty() ? nc.title : nc.description},
            };
            if (!nc.argumentHint.isEmpty())
                entry.insert(QStringLiteral("argument_hint"), nc.argumentHint);
            commands.append(entry);
        }
        QJsonObject out{
            {QStringLiteral("session_id"), s.id},
            {QStringLiteral("label"), s.label},
            {QStringLiteral("parent_session_id"), s.parentId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(s.parentId)},
            {QStringLiteral("creator_session_id"), s.creatorId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(s.creatorId)},
            {QStringLiteral("scratch"), bool(s.scratch)},
            {QStringLiteral("trusted"), s.trusted},
            {QStringLiteral("project"), projectJson(s.launch)},
            {QStringLiteral("sources"), sourcesToJson(s.launch.sources)},
            {QStringLiteral("runtime"), QJsonObject{{QStringLiteral("name"), runtimeName(s.launch.runtime)},
                                                    {QStringLiteral("version"), s.launch.version},
                                                    {QStringLiteral("version_status"), versionStatusName(s.launch.versionStatus)},
                                                    {QStringLiteral("session_id"), c ? c->runtimeSessionId() : QString()}}},
            {QStringLiteral("resumed_from"), s.resumeId.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                                  : QJsonValue(runtimeName(s.launch.runtime) + QLatin1Char(':') + s.resumeId)},
            {QStringLiteral("saved_id"), s.saved ? QJsonValue(s.saved->id) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("title"), s.saved ? s.saved->title : s.title},
            {QStringLiteral("conversation"), s.conversation},
            {QStringLiteral("state"), c ? sessionStateName(c->state()) : QStringLiteral("ended")},
            {QStringLiteral("mode"), permissionModeName(mode)},
            {QStringLiteral("modes"), modes},
            {QStringLiteral("model"), c && !c->model().isEmpty() ? c->model() : s.model},
            {QStringLiteral("models"), models},
            {QStringLiteral("commands"), commands},
            {QStringLiteral("models_reported"), c && c->modelsReported()},
            {QStringLiteral("effort"), effort ? QJsonValue(reasoningEffortName(*effort)) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("supported_efforts"), efforts},
            {QStringLiteral("open_approvals"), approvals},
            {QStringLiteral("turn_count"), c ? c->turnCount() : 0},
            {QStringLiteral("can_rewind"), c && c->canRewind()},
            {QStringLiteral("rewind_turns"), rewindTurns},
            {QStringLiteral("working_tree_available"), s.baseline.workingTreeUnavailableReason().isEmpty()},
            {QStringLiteral("working_tree_unavailable_reason"), s.baseline.workingTreeUnavailableReason()},
            {QStringLiteral("capture_notes"), QJsonArray::fromStringList(s.baseline.captureNotes())},
            {QStringLiteral("ended"), s.ended ? QJsonValue(QJsonObject{{QStringLiteral("exit_code"), s.ended->first},
                                                                       {QStringLiteral("message"), s.ended->second}})
                                              : QJsonValue(QJsonValue::Null)},
        };
        return out;
    }

    void publishState(const ServerSession &s)
    {
        notify(QStringLiteral("session/updated"), {{QStringLiteral("session"), snapshot(s)}});
    }

    std::optional<QJsonValue> sessionStart(const Params &p, const QJsonValue &id)
    {
        ServerSession &ref = prepareSession(p);
        respond(id, QJsonObject{{QStringLiteral("session"), snapshot(ref)}});
        ref.agent->start();
        return std::nullopt;
    }

    ServerSession &prepareSession(const Params &p, const QString &creator = {})
    {
        const bool scratch = p.boolean("scratch").value_or(false);
        QString model = p.model("model", false);
        // "codex:gpt-…" picks the runtime as well as the model.
        std::optional<Runtime> runtimeChoice = runtimeParam(p, "runtime");
        const QualifiedModel qualified = splitQualifiedModel(model);
        if (qualified.runtime) {
            if (runtimeChoice && *runtimeChoice != *qualified.runtime)
                Params::bad(QStringLiteral("\"model\" names a different runtime than \"runtime\""));
            runtimeChoice = qualified.runtime;
            model = qualified.model;
        }
        // "resume": "RUNTIME:ID" continues an imported session (a copy; the
        // original is never written).
        QString resumeId;
        const QString resume = p.string("resume", false, 200);
        // "resume": "saved:ID" continues a session Licode saved, in place.
        std::optional<SavedSession> saved;
        if (resume.startsWith(QLatin1String("saved:"))) {
            requireSafeProfile();
            saved = SessionStore().find(resume.mid(6));
            if (!saved)
                throw RpcFailure{InvalidParams, QStringLiteral("no saved session \"%1\"").arg(resume.mid(6))};
            if (saved->archived)
                throw wrongState(QStringLiteral("session_archived"), QStringLiteral("Restore the archived session before opening it"));
            if (runtimeChoice && *runtimeChoice != saved->runtime)
                Params::bad(QStringLiteral("\"resume\" names a different runtime"));
            runtimeChoice = saved->runtime;
            for (const auto &[id, live] : m_sessions) {
                if (live->saved && live->saved->id == saved->id)
                    throw RpcFailure{InvalidParams, QStringLiteral("saved session is already open")};
            }
        } else if (!resume.isEmpty()) {
            Runtime rr;
            if (!parseSessionReference(resume, &rr, &resumeId))
                Params::bad(QStringLiteral("\"resume\" must be RUNTIME:ID"));
            if (runtimeChoice && *runtimeChoice != rr)
                Params::bad(QStringLiteral("\"resume\" names a different runtime"));
            runtimeChoice = rr;
        }
        const Runtime runtime = runtimeChoice.value_or(Runtime::Claude);
        bool effortGiven = false;
        const std::optional<ReasoningEffort> effort = effortParam(p, "effort", &effortGiven);
        QString trust = p.string("trust", false, 64);
        const bool alwaysTrust = p.boolean("always_trust").value_or(false);
        if (alwaysTrust && trust != QLatin1String("trust_project"))
            Params::bad(QStringLiteral("always_trust requires trust_project"));
        if (!trust.isEmpty() && trust != QLatin1String("open_restricted") && trust != QLatin1String("trust_project"))
            Params::bad(QStringLiteral("unknown trust decision \"%1\" (expected open_restricted or trust_project)").arg(trust));

        auto s = std::make_unique<ServerSession>();
        s->parentId = p.string("parent_session_id", false, 64);
        if (!s->parentId.isEmpty() && !m_sessions.contains(s->parentId))
            throw RpcFailure{UnknownSession, QStringLiteral("parent session does not exist")};
        s->creatorId = creator;
        s->initialPrompt = p.string("prompt", false, kMaxPromptChars);
        QString directory;
        const bool save = saved || p.boolean("save").value_or(false);
        if (save && scratch)
            Params::bad(QStringLiteral("private chats are not saved"));
        if (save && !creator.isEmpty())
            Params::bad(QStringLiteral("agent-launched sessions are not saved"));
        if (scratch) {
            if (p.o.contains(QStringLiteral("directory")))
                Params::bad(QStringLiteral("give either \"directory\" or \"scratch\""));
            // A private, empty folder for a chat without a project; removed
            // when the session closes.
            s->scratch = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/licode-chat-XXXXXX"));
            if (!s->scratch->isValid())
                throw refusal(LaunchRefused, ExitFailure, QStringLiteral("scratch_failed"),
                              QStringLiteral("could not create a private folder for the chat: %1")
                                  .arg(s->scratch->errorString()));
            QFile::setPermissions(s->scratch->path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            directory = s->scratch->path();
        } else {
            directory = p.directory("directory");
            if (saved && QDir::cleanPath(directory) != QDir::cleanPath(saved->directory))
                Params::bad(QStringLiteral("\"directory\" is not the saved session's folder"));
        }

        PermissionMode fallback = PermissionMode::Manual;
        if (!s->parentId.isEmpty()) {
            const ServerSession &parent = *m_sessions.at(s->parentId);
            fallback = parent.agent && parent.agent->state() != AgentSession::State::Ended
                ? parent.agent->mode() : parent.mode;
        } else if (!scratch && !p.o.contains(QStringLiteral("mode"))) {
            const ProjectLocation project = locateProject(directory);
            if (configDirectoryProblem(project.roots()).isEmpty())
                fallback = projectPermissionMode(project.launchDir);
        }
        PermissionMode mode = p.mode("mode", fallback);

        // Exactly the checks `licode -p` and the terminal make (7, 1, 3, 5, 6).
        s->launch = prepareLaunch(runtime, directory, mode, true);
        if (!s->launch.ok() && s->parentId.isEmpty() && !p.o.contains(QStringLiteral("mode"))
            && mode != PermissionMode::Manual
            && (s->launch.code == ExitModeUnsupported || s->launch.code == ExitPermissionFailure)) {
            mode = PermissionMode::Manual;
            s->launch = prepareLaunch(runtime, directory, mode, true);
        }
        if (!s->launch.ok())
            throw refusal(LaunchRefused, s->launch.code, s->launch.kind, s->launch.message);
        if (!resumeId.isEmpty()) {
            QString error;
            if (!findImportedSession(RuntimeStores::fromEnvironment(s->launch.environment.environment), runtime, resumeId,
                                     &error))
                throw RpcFailure{InvalidParams, error};
            s->resumeId = resumeId;
        }
        if (!scratch && trust.isEmpty() && isProjectAlwaysTrusted(s->launch.project.launchDir, s->launch.config.directory))
            trust = QStringLiteral("trust_project");
        // Project configuration Claude Code would load: the person decides,
        // as at the terminal's prompt, before anything starts.
        if (!s->launch.sources.isEmpty()) {
            const QJsonObject extra{{QStringLiteral("sources"), sourcesToJson(s->launch.sources)},
                                    {QStringLiteral("trust"), trustJson(s->launch)}};
            if (trust.isEmpty())
                throw refusal(LaunchRefused, ExitTrustUnmet, QStringLiteral("trust_required"),
                              QStringLiteral("This folder has configuration %1 would load; choose Open "
                                             "restricted or trust project instructions.").arg(runtimeTitle(runtime)),
                              extra);
        }

        if (trust == QLatin1String("trust_project")) {
            if (scratch)
                Params::bad(QStringLiteral("private chats have no project to trust"));
            QString error;
            if (!readProjectInstructions(s->launch.project, s->launch.sources, &s->trustedInstructions, &error))
                throw refusal(LaunchRefused, ExitTrustUnmet, QStringLiteral("trust_unavailable"), error);
            if (alwaysTrust && !setProjectAlwaysTrusted(s->launch.project.launchDir, true, &error, s->launch.config.directory))
                throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), error);
            s->trusted = true;
        }

        s->id = QStringLiteral("s%1").arg(m_nextSession++);
        if (saved) {
            s->savedResumeId = saved->runtimeSessionId;
            s->saved = saved;
        } else if (save) {
            SavedSession record;
            record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            record.directory = s->launch.project.launchDir;
            record.runtime = runtime;
            record.created = record.updated = QDateTime::currentDateTimeUtc();
            s->saved = record;
        }
        if (s->saved) {
            s->saved->mode = permissionModeName(mode);
            s->saved->trusted = trust == QLatin1String("trust_project");
            if (!model.isEmpty())
                s->saved->model = model;
            if (effort)
                s->saved->effort = reasoningEffortName(*effort);
            persistSaved(*s);
        }
        if (!scratch && creator.isEmpty()) {
            QString error;
            if (!touchRecentFolder(s->launch.project.launchDir, &error))
                qWarning("licode app-server: %s", qPrintable(error));
        }
        s->mode = mode;
        s->model = model;
        s->effort = effort;
        if (scratch) {
            s->label = QStringLiteral("Chat %1").arg(++m_nextChat);
        } else {
            s->label = QFileInfo(s->launch.project.launchDir).fileName();
            if (s->label.isEmpty())
                s->label = s->launch.project.launchDir;
        }
        // The Session baseline is captured before Claude starts, so the
        // first turn's edits are all in the Session view.
        DiffLimits limits;
        if (s->launch.config.diffMaxFileBytes > 0)
            limits.maxFileBytes = s->launch.config.diffMaxFileBytes;
        if (s->launch.config.diffMaxTotalBytes > 0)
            limits.maxTotalBytes = s->launch.config.diffMaxTotalBytes;
        const QString root = s->launch.project.gitRoot.isEmpty() ? s->launch.project.launchDir : s->launch.project.gitRoot;
        s->baseline = WorkspaceSnapshot::capture(root, !s->launch.project.gitRoot.isEmpty(),
                                                 s->launch.environment.environment, limits);

        ServerSession &ref = *s;
        m_sessions.emplace(s->id, std::move(s));
        watchContext(ref);
        createAgent(ref);
        return ref;
    }

    void constructAgent(ServerSession &s, bool usageOnly = false)
    {
        // The imported session is continued by the first conversation only;
        // session/clear starts a new one.
        const QString resume = s.conversation == 0 ? s.resumeId : QString();
        const QString savedResume = s.conversation == 0 ? s.savedResumeId : QString();
        s.ended.reset();
        s.lastResult.clear();
        s.lastStatus.clear();
        s.lastErrorKind.clear();
        s.lastErrorMessage.clear();
        s.inbox.clear();
        s.subagents.clear();
        ++s.conversation;
        s.temporaryImages.reset();
        QString systemPrompt = s.launch.systemPrompt();
        if (s.trusted && !s.trustedInstructions.isEmpty()) {
            if (!systemPrompt.isEmpty())
                systemPrompt += QStringLiteral("\n\n");
            systemPrompt += s.trustedInstructions;
        }
        // Local workers run with a small context: they get no session commands,
        // skills or image tools, only their brief and the file tools.
        const bool localWorker = s.launch.runtime == Runtime::Local && !s.creatorId.isEmpty();
        QProcessEnvironment environment = s.launch.environment.environment;
        if (!usageOnly && m_bridge.isListening()) {
            s.capability = QUuid::createUuid().toString(QUuid::WithoutBraces);
            environment.insert(QStringLiteral("LICODE_SESSION_SOCKET"), m_bridge.fullServerName());
            environment.insert(QStringLiteral("LICODE_SESSION_CAPABILITY"), s.capability);
            QString executable = QCoreApplication::applicationFilePath();
            executable.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
            if (!localWorker)
                systemPrompt += QStringLiteral("\n\nLicode sessions: use '%1' session '<JSON object>' during an active turn. "
                    "Always include the word \"session\"; never run bare licode or licode -p, which start a new nested run. "
                    "Example: '%1' session '{\"action\":\"list\"}' (shorthand: '%1' session list). Report only what the command prints. "
                    "Pass these instructions to runtime subagents that need the session commands. "
                    "Actions: {\"action\":\"start\",\"prompt\":\"task\"} launches a nested session in your project; optional directory (absolute), scratch, runtime, model, effort, parent_session_id (empty for top-level), and verify: a sh command Licode runs in the worker's folder after each of its turns; a failure goes back to the worker at most twice. "
                    "Before specifying a model, run {\"action\":\"models\",\"runtime\":\"codex\"} for Codex or use \"claude\" for Claude. Use a returned model value, or omit model to use the runtime default. "
                    "{\"action\":\"list\"} lists live desktop sessions including your own (self=true), with their model and saved_id; optionally filter by absolute directory. "
                    "{\"action\":\"list_saved\",\"directory\":\"/absolute/path\"} lists saved records for that folder. {\"action\":\"rename\",\"session_id\":\"s2\",\"title\":\"Short name\"} renames a live session (or a saved record with \"id\"); omit title to generate a name from its first prompt. {\"action\":\"close\",\"session_id\":\"s2\"} closes a live session and keeps its saved history. "
                    "{\"action\":\"delete\",\"id\":\"saved-record-id\"} deletes saved history and its runtime transcript and closes any associated live session. Close acts immediately; delete waits for desktop confirmation. Use only for user-requested changes, and handle your own session last because closing it stops your turn. "
                    "{\"action\":\"status\",\"session_id\":\"s2\"} returns your worker's state (verifying while verify runs), latest result, error_kind, the verify outcome and, for local models, context_tokens and context_limit; {\"action\":\"send\",\"session_id\":\"s2\",\"text\":\"follow-up\"} messages any session, including parents, siblings and other workers. Messages start a turn when idle or queue while busy. {\"action\":\"receive\"} reads and removes the oldest queued message during your turn (null when empty). Unread messages start a turn when you become idle. Runtime subagents can register a separate inbox with {\"action\":\"register\",\"label\":\"your name\"}; pass its returned agent_id on send and receive. To address a registered subagent, use its session_id and recipient_agent_id from list. Poll receive for your inbox; unregister with your agent_id when finished. "
                    "{\"action\":\"publish_image\",\"path\":\"path/to/image.png\",\"caption\":\"Short description\"} displays an existing PNG, JPEG, WebP, GIF or SVG inline in this chat. Relative paths resolve in the command's working directory. "
                    "{\"action\":\"generate_image\",\"prompt\":\"Describe the image\",\"caption\":\"Short description\"} requests a generated image from the configured provider and displays it inline when ready. "
                    "Use generate_image for AI-generated images so the user's configured image provider is used. Use publish_image for images made by code. "
                    "{\"action\":\"image_status\"} reports the result; generation can continue after your response. "
                    "A Licode child may add \"target\":\"parent\" to put the image in its requesting parent's active turn. "
                    "Workers inherit the launching session permission mode (Bypass becomes Accept edits) with restricted project configuration. Launch workers only when the user requests delegation.").arg(executable);
        }
        if (s.launch.runtime == Runtime::Codex) {
            CodexRunOptions o;
            o.allowBypassPermissions = s.launch.config.allowBypassPermissions;
            o.usageOnly = usageOnly;
            o.requireListedModel = !s.creatorId.isEmpty();
            o.executable = s.launch.executable;
            o.workingDirectory = s.launch.project.launchDir;
            o.untrustedRoots = s.launch.codexUntrustedRoots;
            o.extraSkillRoots = s.launch.codexExtraSkillRoots;
            o.mode = s.mode;
            o.model = s.model;
            o.systemPrompt = systemPrompt;
            o.effort = s.effort;
            o.forkThreadId = resume;
            o.persistThread = s.saved.has_value();
            o.resumeThreadId = savedResume;
            o.environment = environment;
            s.agent = std::make_unique<CodexSession>(o);
        } else if (s.launch.runtime == Runtime::Gemini || s.launch.runtime == Runtime::Local) {
            OpenAICompatOptions o = openAICompatOptionsFromLaunch(s.launch, s.mode, s.model, systemPrompt, false);
            o.environment = environment;
            o.savedSessionId = savedResume;
            o.worker = localWorker;
            if (!usageOnly && !localWorker) {
                o.imageTool = [this, id = s.id](const QString &tool, const QJsonObject &args) -> QPair<bool, QString> {
                    try {
                        auto &source = session({{{QStringLiteral("session_id"), id}}});
                        if (source.agent->mode() == PermissionMode::Plan)
                            throw RpcFailure{InvalidRequest, QStringLiteral("Image tools are unavailable in plan mode")};
                        const Params p{args};
                        auto &target = imageTarget(p, source);
                        QJsonObject result;
                        if (tool == QLatin1String("generate_image"))
                            result = generateImage(p, target);
                        else if (tool == QLatin1String("image_status"))
                            result = target.imageJobStatus;
                        else
                            result = publishImage(target, readWorkspaceImage(source.launch.project.launchDir,
                                                                            p.string("path", true, 4096)),
                                                  p.string("caption", false, 512));
                        return {true, QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact))};
                    } catch (const RpcFailure &failure) {
                        return {false, failure.message};
                    }
                };
            }
            s.agent = std::make_unique<OpenAICompatSession>(o);
        } else {
            ClaudeRunOptions o;
            o.allowBypassPermissions = s.launch.config.allowBypassPermissions;
            o.includePromptSuggestions = !usageOnly;
            o.executable = s.launch.executable;
            o.workingDirectory = s.launch.project.launchDir;
            o.mode = s.mode;
            o.model = s.model;
            o.systemPrompt = systemPrompt;
            o.effort = s.effort;
            o.resumeSessionId = savedResume.isEmpty() ? resume : savedResume;
            o.forkSession = !resume.isEmpty();
            o.persistSession = s.saved.has_value();
            o.environment = environment;
            s.agent = std::make_unique<ClaudeSession>(o);
        }
    }

    void createAgent(ServerSession &s)
    {
        constructAgent(s);
        AgentSession *c = s.agent.get();
        if (s.conversation == 1 && s.saved && s.saved->turns > 0)
            c->restoreHistory(SessionStore().readEvents(s.saved->id, nullptr, s.saved->turns), s.saved->turns);
        const QString id = s.id;
        auto find = [this, id]() -> ServerSession * {
            auto it = m_sessions.find(id);
            return it == m_sessions.end() ? nullptr : it->second.get();
        };
        connect(c, &AgentSession::eventRecorded, this, [this, id, find](const Event &e) {
            if (e.type == EventType::SessionStarted) {
                if (ServerSession *s = find(); s && s->saved)
                    savedConversationStarted(*s);
            }
            if (e.type == EventType::Raw && !m_developerMode)
                return; // unknown runtime messages: Developer mode only
            QJsonObject ev = e.toJson();
            ev.insert(QStringLiteral("session_id"), id);
            notify(QStringLiteral("session/event"), ev);
        });
        if (auto *codex = qobject_cast<CodexSession *>(c)) {
            connect(codex, &CodexSession::imageGenerated, this, [this, find](const QJsonObject &item) {
                ServerSession *s = find();
                if (!s)
                    return;
                const QByteArray bytes = codexImageBytes(item, s->launch.environment.environment);
                if (bytes.isEmpty())
                    return;
                try {
                    publishImage(*s, bytes, {});
                } catch (const RpcFailure &failure) {
                    s->agent->reportImageError(failure.message);
                }
            });
        }
        connect(c, &AgentSession::ready, this, [this, find] {
            if (ServerSession *s = find()) {
                s->everReady = true;
                if (s->saved)
                    savedConversationStarted(*s);
                publishState(*s);
                if (!s->initialPrompt.trimmed().isEmpty()) {
                    const QString prompt = std::exchange(s->initialPrompt, QString());
                    s->agent->sendPrompt(prompt);
                }
                deliverSessionMessage(*s);
            }
        });
        connect(c, &AgentSession::rewindFinished, this, [this, find](const QString &error) {
            if (ServerSession *s = find())
                finishEdit(*s, error);
        });
        connect(c, &AgentSession::turnStarted, this, [this, find] {
            if (ServerSession *s = find()) {
                s->lastResult.clear();
                s->lastStatus.clear();
                s->lastErrorKind.clear();
                s->lastErrorMessage.clear();
                if (!std::exchange(s->verifyRetryTurn, false)) {
                    s->verifyRetries = 0;
                    s->verifyStatus.clear();
                    s->verifyOutput.clear();
                }
                publishState(*s);
            }
        });
        connect(c, &AgentSession::turnFinished, this, [this, find, id](const TurnOutcome &o) {
            cancelSessionChange(id);
            notify(QStringLiteral("turn/finished"),
                   {{QStringLiteral("session_id"), id},
                    {QStringLiteral("status"), o.status},
                    {QStringLiteral("error_kind"), o.errorKind},
                    {QStringLiteral("error_message"), o.errorMessage},
                    {QStringLiteral("usage"), o.usage},
                    {QStringLiteral("denials"), o.denials}});
            if (ServerSession *s = find()) {
                s->lastResult = o.resultText;
                s->lastStatus = o.status;
                s->lastErrorKind = o.errorKind;
                s->lastErrorMessage = o.errorMessage;
                s->lastUsage = o.usage;
                if (s->saved)
                    savedTurnFinished(*s);
                if (!s->verifyCommand.isEmpty() && o.status != QLatin1String("interrupted"))
                    startVerify(*s);
                publishState(*s);
                QTimer::singleShot(0, s->agent.get(), [this, find] {
                    if (ServerSession *recipient = find())
                        deliverSessionMessage(*recipient);
                });
            }
        });
        connect(c, &AgentSession::approvalRequested, this, [this, find, id](const Approval &a) {
            notify(QStringLiteral("approval/requested"),
                   {{QStringLiteral("session_id"), id}, {QStringLiteral("approval"), approvalToJson(a)}});
            if (ServerSession *s = find())
                publishState(*s);
        });
        connect(c, &AgentSession::approvalClosed, this, [this, find, id](const QString &requestId, const QString &reason) {
            notify(QStringLiteral("approval/closed"), {{QStringLiteral("session_id"), id},
                                                       {QStringLiteral("request_id"), requestId},
                                                       {QStringLiteral("reason"), reason}});
            if (ServerSession *s = find()) {
                publishState(*s);
                if (!s->inbox.isEmpty() && s->agent->state() == AgentSession::State::Idle)
                    QTimer::singleShot(0, s->agent.get(), [this, find] {
                        if (ServerSession *recipient = find())
                            deliverSessionMessage(*recipient);
                    });
            }
        });
        auto changed = [this, find] {
            if (ServerSession *s = find()) {
                if (s->agent) {
                    s->mode = s->agent->mode();
                    s->effort = s->agent->effort();
                }
                publishState(*s);
            }
        };
        connect(c, &AgentSession::modelChanged, this, [this, find, changed](const QString &model) {
            if (ServerSession *s = find())
                s->model = model;
            changed();
        });
        connect(c, &AgentSession::modeChanged, this, [this, find, changed](PermissionMode mode) {
            if (ServerSession *s = find())
                rememberPermissionMode(*s, mode);
            changed();
        });
        connect(c, &AgentSession::effortChanged, this, changed);
        connect(c, &AgentSession::usageReceived, this, [this, id](const UsageReport &r) {
            notify(QStringLiteral("session/usage"),
                   {{QStringLiteral("session_id"), id}, {QStringLiteral("report"), usageReportToJson(r)}});
        });
        connect(c, &AgentSession::controlFailed, this, [this, id](const QString &message) {
            notify(QStringLiteral("session/controlFailed"),
                   {{QStringLiteral("session_id"), id}, {QStringLiteral("message"), message}});
        });
        connect(c, &AgentSession::sideQuestionAnswered, this, [this, find, id](const QString &requestId, const QString &answer) {
            if (ServerSession *s = find())
                s->sideQuestionPending = false;
            notify(QStringLiteral("session/sideAnswer"), {{QStringLiteral("session_id"), id},
                                                          {QStringLiteral("request_id"), requestId},
                                                          {QStringLiteral("text"), answer}});
        });
        connect(c, &AgentSession::sideQuestionFailed, this, [this, find, id](const QString &requestId, const QString &message) {
            if (ServerSession *s = find())
                s->sideQuestionPending = false;
            notify(QStringLiteral("session/sideAnswer"), {{QStringLiteral("session_id"), id},
                                                          {QStringLiteral("request_id"), requestId},
                                                          {QStringLiteral("error"), message}});
        });
        connect(c, &AgentSession::ended, this, [this, find, id](int code, const QString &message) {
            cancelSessionChange(id);
            ServerSession *s = find();
            if (!s)
                return;
            cancelImageJob(*s);
            if (s->edit)
                finishEdit(*s, QStringLiteral("Runtime stopped during rewind"));
            // Before Claude was ever ready this is a failed start: the same
            // exit code the terminal and `licode -p` would leave with.
            const int exitCode = !s->everReady && code == 0 ? int(ExitBackendUnavailable) : code;
            s->ended = std::pair{exitCode, message};
            notify(QStringLiteral("session/ended"),
                   {{QStringLiteral("session_id"), id},
                    {QStringLiteral("exit_code"), exitCode},
                    {QStringLiteral("message"), message},
                    {QStringLiteral("during_startup"), !s->everReady},
                    {QStringLiteral("stderr_tail"),
                     QJsonArray::fromStringList(s->agent ? s->agent->stderrTail() : QStringList())}});
            publishState(*s);
        });
    }

    // ---------------------------------------------------- saved sessions

    void persistSaved(const ServerSession &s)
    {
        QString error;
        if (!SessionStore().save(*s.saved, &error))
            qWarning("licode app-server: could not save session: %s", qPrintable(error));
    }

    QString runtimeHome() const
    {
        return runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {}).environment.value(QStringLiteral("HOME"));
    }

    // A conversation is ready: the first one continues the saved runtime
    // session; a later one (session/clear, a trust change) replaces it, so
    // the old runtime copy and events are deleted.
    void savedConversationStarted(ServerSession &s)
    {
        const QString runtimeId = s.agent->runtimeSessionId();
        if (runtimeId.isEmpty() || runtimeId == s.saved->runtimeSessionId)
            return;
        if (!s.saved->runtimeSessionId.isEmpty()) {
            int removed = 0;
            QString error;
            if (!removeRuntimeCopy(s.saved->runtime, s.saved->runtimeSessionId, s.saved->directory, runtimeHome(), &removed, &error))
                qWarning("licode app-server: %s", qPrintable(error));
            s.saved->turns = 0;
            s.saved->title.clear();
            if (!SessionStore().saveEvents(s.saved->id, {}, &error))
                qWarning("licode app-server: %s", qPrintable(error));
            else if (!SessionStore().removeImages(s.saved->id, &error))
                qWarning("licode app-server: %s", qPrintable(error));
        }
        s.saved->runtimeSessionId = runtimeId;
        s.saved->updated = QDateTime::currentDateTimeUtc();
        persistSaved(s);
    }

    void savedTurnFinished(ServerSession &s)
    {
        savedConversationStarted(s);
        const bool untitled = s.saved->title.isEmpty();
        QString firstPrompt;
        QString firstReply;
        int turnsSeen = 0;
        QJsonArray events;
        for (const Event &e : s.agent->record().events()) {
            if (e.type == EventType::Raw)
                continue;
            const QJsonObject ev = e.toJson();
            if (e.type == EventType::TurnStarted && ++turnsSeen == 1)
                firstPrompt = ev.value(QStringLiteral("text")).toString();
            else if (e.type == EventType::Text && turnsSeen == 1 && firstReply.size() < 2000)
                firstReply += ev.value(QStringLiteral("text")).toString() + QLatin1Char('\n');
            events.append(ev);
        }
        if (untitled && !firstPrompt.trimmed().isEmpty()) {
            const QString first = firstPrompt.trimmed().section(QLatin1Char('\n'), 0, 0);
            s.saved->title = Redactor::redact(first).left(120);
            nameSession(s, firstPrompt, firstReply);
        }
        s.saved->turns = s.agent->turnCount();
        s.saved->model = s.agent->model().isEmpty() ? s.saved->model : s.agent->model();
        s.saved->mode = permissionModeName(s.agent->mode());
        if (const auto effort = s.agent->effort())
            s.saved->effort = reasoningEffortName(*effort);
        s.saved->trusted = s.trusted;
        s.saved->updated = QDateTime::currentDateTimeUtc();
        persistSaved(s);
        QString error;
        if (!SessionStore().saveEvents(s.saved->id, events, &error))
            qWarning("licode app-server: could not save session events: %s", qPrintable(error));
    }

    // Replaces the first-prompt title with a generated name, unless the
    // title changed meanwhile (cleared conversation, rewound first turn).
    void nameSession(const ServerSession &s, const QString &prompt, const QString &reply)
    {
        const UserConfig config = loadUserConfig(s.launch.config.directory);
        if (!config.sessionNaming || !s.agent)
            return;
        QString error;
        if (!startNamer(config, s.launch.runtime, s.agent->model(), prompt, reply,
                        [this, savedId = s.saved->id, fallback = s.saved->title](const QString &name) {
                            if (!name.isEmpty())
                                applySessionName({}, savedId, fallback, name);
                        },
                        &error)) {
            qWarning("licode app-server: could not name session: %s", qPrintable(error));
        }
    }

    bool startNamer(const UserConfig &config, Runtime runtime, const QString &localModel, const QString &prompt,
                    const QString &reply, std::function<void(const QString &)> done, QString *error)
    {
        auto *namer = new SessionNamer(this);
        connect(namer, &SessionNamer::finished, this, [namer, done = std::move(done)](const QString &name) {
            namer->deleteLater();
            done(name);
        });
        if (namer->start(config, {runtime, localModel, Redactor::redact(prompt), Redactor::redact(reply)}, error))
            return true;
        namer->deleteLater();
        return false;
    }

    // Sets the title of the live session `sessionId`, or of the saved
    // session `savedId` (live or not), if it is still `fallback`.
    bool applySessionName(const QString &sessionId, const QString &savedId, const QString &fallback, const QString &name)
    {
        ServerSession *live = nullptr;
        for (const auto &[id, s] : m_sessions) {
            if (savedId.isEmpty() ? id == sessionId : (s->saved && s->saved->id == savedId)) {
                live = s.get();
                break;
            }
        }
        if (live) {
            QString &title = live->saved ? live->saved->title : live->title;
            if (title != fallback)
                return false;
            title = name;
            publishState(*live);
            if (!live->saved)
                return true;
            persistSaved(*live);
            notify(QStringLiteral("saved/changed"), {});
            return true;
        }
        if (savedId.isEmpty())
            return false;
        std::optional<SavedSession> saved = SessionStore().find(savedId);
        if (!saved || saved->title != fallback)
            return false;
        saved->title = name;
        QString error;
        if (!SessionStore().save(*saved, &error)) {
            qWarning("licode app-server: could not save session: %s", qPrintable(error));
            return false;
        }
        notify(QStringLiteral("saved/changed"), {});
        return true;
    }

    // A live session ("session_id") or a saved one ("id"); a saved session
    // that is open is renamed through its live session.
    struct RenameTarget {
        QString sessionId;
        QString savedId;
        QString title;
        Runtime runtime = Runtime::Claude;
        QString model;
        QString configDirectory;
        QString firstPrompt;
        QString firstReply;
    };

    RenameTarget renameTarget(const Params &p)
    {
        RenameTarget t;
        QJsonArray events;
        const ServerSession *live = nullptr;
        if (p.o.contains(QStringLiteral("session_id"))) {
            live = &session(p);
        } else {
            const SavedSession saved = savedParam(p);
            for (const auto &[id, s] : m_sessions) {
                if (s->saved && s->saved->id == saved.id)
                    live = s.get();
            }
            if (!live) {
                t.savedId = saved.id;
                t.title = saved.title;
                t.runtime = saved.runtime;
                t.model = saved.model;
                t.configDirectory = configDirectory();
                events = SessionStore().readEvents(saved.id, nullptr, 1);
            }
        }
        if (live) {
            t.sessionId = live->id;
            t.savedId = live->saved ? live->saved->id : QString();
            t.title = live->saved ? live->saved->title : live->title;
            t.runtime = live->launch.runtime;
            t.model = live->agent && !live->agent->model().isEmpty() ? live->agent->model() : live->model;
            t.configDirectory = live->launch.config.directory;
            if (live->agent) {
                for (const Event &e : live->agent->record().events())
                    events.append(e.toJson());
            }
        }
        int turns = 0;
        for (const QJsonValue &v : std::as_const(events)) {
            const QJsonObject ev = v.toObject();
            const QString type = ev.value(QStringLiteral("type")).toString();
            if (type == QLatin1String("turn_started")) {
                if (++turns > 1)
                    break;
                t.firstPrompt = ev.value(QStringLiteral("text")).toString();
            } else if (type == QLatin1String("text") && turns == 1 && t.firstReply.size() < 2000) {
                t.firstReply += ev.value(QStringLiteral("text")).toString() + QLatin1Char('\n');
            }
        }
        return t;
    }

    QJsonObject renameNow(const RenameTarget &t, const QString &title)
    {
        const QString name = Redactor::redact(title.simplified()).left(120);
        if (name.isEmpty())
            Params::bad(QStringLiteral("\"title\" is empty"));
        if (!applySessionName(t.sessionId, t.savedId, t.title, name))
            throw wrongState(QStringLiteral("rename_failed"), QStringLiteral("the session changed or could not be saved"));
        return QJsonObject{{QStringLiteral("title"), name}};
    }

    // Generates a name from the first exchange (whatever the sessionNaming
    // setting: this is an explicit request) and applies it.
    void generateTitle(const RenameTarget &t, std::function<void(const QString &, const RpcFailure *)> done)
    {
        if (t.firstPrompt.trimmed().isEmpty())
            throw wrongState(QStringLiteral("nothing_to_name"), QStringLiteral("the session has no prompt to name it from"));
        QString error;
        const bool started = startNamer(loadUserConfig(t.configDirectory), t.runtime, t.model, t.firstPrompt, t.firstReply,
                                        [this, t, done](const QString &name) {
                                            if (name.isEmpty()) {
                                                const RpcFailure f = wrongState(QStringLiteral("naming_failed"),
                                                                                QStringLiteral("the provider returned no name"));
                                                done({}, &f);
                                            } else if (!applySessionName(t.sessionId, t.savedId, t.title, name)) {
                                                const RpcFailure f = wrongState(QStringLiteral("rename_failed"),
                                                                                QStringLiteral("the session changed or could not be saved"));
                                                done({}, &f);
                                            } else {
                                                done(name, nullptr);
                                            }
                                        },
                                        &error);
        if (!started)
            throw wrongState(QStringLiteral("naming_failed"), error);
    }

    // session/rename: `session_id` (live) or `id` (saved), and `title`;
    // without a title a name is generated and the reply waits for it.
    std::optional<QJsonValue> sessionRename(const Params &p, const QJsonValue &id)
    {
        const RenameTarget target = renameTarget(p);
        const QString title = p.string("title", false, 200);
        if (!title.trimmed().isEmpty())
            return renameNow(target, title);
        generateTitle(target, [this, id](const QString &name, const RpcFailure *failure) {
            if (failure)
                respondError(id, *failure);
            else
                respond(id, QJsonObject{{QStringLiteral("title"), name}});
        });
        return std::nullopt;
    }

    QJsonObject savedJson(const SavedSession &saved) const
    {
        QJsonObject o = saved.toJson();
        o.insert(QStringLiteral("directory_exists"), QFileInfo(saved.directory).isDir());
        QString live;
        for (const auto &[id, s] : m_sessions) {
            if (s->saved && s->saved->id == saved.id)
                live = id;
        }
        o.insert(QStringLiteral("session_id"), live.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(live));
        return o;
    }

    QJsonValue savedList(const Params &p)
    {
        requireSafeProfile();
        const bool archived = p.boolean("archived").value_or(false);
        QJsonArray out;
        for (const SavedSession &saved : SessionStore().list()) {
            if (saved.archived == archived)
                out.append(savedJson(saved));
        }
        return QJsonObject{{QStringLiteral("sessions"), out}};
    }

    SavedSession savedParam(const Params &p)
    {
        requireSafeProfile();
        const QString id = p.string("id", true, 64);
        const auto saved = SessionStore().find(id);
        if (!saved)
            throw RpcFailure{InvalidParams, QStringLiteral("no saved session \"%1\"").arg(id)};
        return *saved;
    }

    QJsonValue savedRead(const Params &p)
    {
        const SavedSession saved = savedParam(p);
        bool truncated = false;
        const QJsonArray events = SessionStore().readEvents(saved.id, &truncated, saved.turns);
        return QJsonObject{{QStringLiteral("session"), savedJson(saved)},
                           {QStringLiteral("events"), events},
                           {QStringLiteral("truncated"), truncated}};
    }

    QJsonValue savedSetArchived(const Params &p, bool archived)
    {
        SavedSession saved = savedParam(p);
        if (saved.archived == archived)
            return QJsonObject{{QStringLiteral("session"), savedJson(saved)}};

        ServerSession *live = nullptr;
        if (archived) {
            for (const auto &[id, session] : m_sessions) {
                if (!session->saved || session->saved->id != saved.id)
                    continue;
                const auto state = session->agent ? session->agent->state() : AgentSession::State::Ended;
                if ((state != AgentSession::State::Idle && state != AgentSession::State::Ended)
                    || session->edit || session->verifyProcess || session->imageJob || session->sideQuestionPending) {
                    throw wrongState(QStringLiteral("session_active"), QStringLiteral("Wait for the session to finish before archiving it"));
                }
                live = session.get();
                break;
            }
        }
        saved.archived = archived;
        QString error;
        if (!SessionStore().save(saved, &error))
            throw refusal(Refused, ExitFailure, archived ? QStringLiteral("archive_failed") : QStringLiteral("restore_failed"), error);
        if (live)
            removeSession(*live);
        notify(QStringLiteral("saved/changed"), {});
        return QJsonObject{{QStringLiteral("session"), savedJson(saved)}};
    }

    // Deletes the record, its events and the runtime's copy. A live session
    // using it is closed first.
    QJsonValue savedDelete(const Params &p)
    {
        const SavedSession saved = savedParam(p);
        QStringList live;
        for (const auto &[id, s] : m_sessions) {
            if (s->saved && s->saved->id == saved.id)
                live << id;
        }
        QString runtimeId = saved.runtimeSessionId;
        for (const QString &id : live) {
            ServerSession &s = *m_sessions.at(id);
            if (s.agent && !s.agent->runtimeSessionId().isEmpty())
                runtimeId = s.agent->runtimeSessionId();
            removeSession(s);
            notify(QStringLiteral("session/ended"), {{QStringLiteral("session_id"), id},
                                                     {QStringLiteral("exit_code"), 0},
                                                     {QStringLiteral("message"), QStringLiteral("deleted")},
                                                     {QStringLiteral("during_startup"), false},
                                                     {QStringLiteral("stderr_tail"), QJsonArray{}}});
        }
        int removed = 0;
        QString error;
        const bool runtimeOk = removeRuntimeCopy(saved.runtime, runtimeId, saved.directory, runtimeHome(), &removed, &error);
        if (!SessionStore().remove(saved.id, &error))
            throw refusal(Refused, ExitFailure, QStringLiteral("delete_failed"), error);
        notify(QStringLiteral("saved/changed"), {});
        return QJsonObject{{QStringLiteral("deleted"), true},
                           {QStringLiteral("closed"), QJsonArray::fromStringList(live)},
                           {QStringLiteral("runtime_copy_removed"), runtimeOk},
                           {QStringLiteral("runtime_files_removed"), removed},
                           {QStringLiteral("error"), runtimeOk ? QString() : error}};
    }

    QJsonValue recentList()
    {
        requireSafeProfile();
        QJsonArray out;
        for (const RecentFolder &f : readRecentFolders()) {
            out.append(QJsonObject{{QStringLiteral("path"), f.path},
                                   {QStringLiteral("display"), licode::tildePath(f.path, QDir::homePath())},
                                   {QStringLiteral("exists"), QFileInfo(f.path).isDir()},
                                   {QStringLiteral("last_used"), f.lastUsed.toString(Qt::ISODateWithMs)}});
        }
        return QJsonObject{{QStringLiteral("folders"), out}};
    }

    QJsonValue recentRemove(const Params &p)
    {
        requireSafeProfile();
        const QString path = p.string("path", true, 4096);
        QString error;
        if (!removeRecentFolder(path, &error))
            throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), error);
        return recentList();
    }

    QJsonValue sessionList()
    {
        QJsonArray out;
        for (const auto &[id, s] : m_sessions)
            out.append(snapshot(*s));
        return QJsonObject{{QStringLiteral("sessions"), out}};
    }

    QJsonValue sessionClose(const Params &p)
    {
        removeSession(session(p));
        return QJsonObject{{QStringLiteral("closed"), true}};
    }

    void removeSession(ServerSession &s)
    {
        const QString id = s.id;
        stopAgent(s);
        m_sessions.erase(id); // removes a scratch folder with it
        notify(QStringLiteral("session/closed"), {{QStringLiteral("session_id"), id}});
    }

    void cancelVerify(ServerSession &s)
    {
        if (!s.verifyProcess)
            return;
        s.verifyProcess->disconnect(this);
        s.verifyProcess->kill();
        s.verifyProcess->waitForFinished(1000);
        s.verifyProcess.reset();
        if (s.verifyStatus == QLatin1String("running"))
            s.verifyStatus.clear();
    }

    // Runs the session's verify command in its folder. Pass: done. Fail: the
    // output goes back to the worker, or after kMaxVerifyRetries the turn's
    // status becomes error/verify_failed.
    void startVerify(ServerSession &s)
    {
        cancelVerify(s);
        s.verifyStatus = QStringLiteral("running");
        auto *proc = new QProcess;
        s.verifyProcess.reset(proc);
        proc->setWorkingDirectory(s.launch.project.launchDir);
        proc->setProcessEnvironment(s.launch.environment.environment);
        proc->setProcessChannelMode(QProcess::MergedChannels);
        const QString id = s.id;
        auto output = std::make_shared<QByteArray>();
        auto timedOut = std::make_shared<bool>(false);
        connect(proc, &QProcess::readyRead, this, [proc, output] {
            output->append(proc->readAll());
            constexpr qsizetype kKeep = 256 * 1024; // the end matters most
            if (output->size() > 2 * kKeep)
                output->remove(0, output->size() - kKeep);
        });
        QTimer::singleShot(kVerifyTimeoutMs, proc, [proc, timedOut] {
            *timedOut = true;
            proc->kill();
        });
        auto done = [this, id, proc, output, timedOut](bool passed, int exitCode, const QString &note) {
            auto it = m_sessions.find(id);
            if (m_quitting || it == m_sessions.end() || it->second->verifyProcess.get() != proc)
                return;
            ServerSession &s = *it->second;
            output->append(proc->readAll());
            s.verifyProcess.release()->deleteLater();
            QString text = QString::fromUtf8(*output);
            if (!note.isEmpty())
                text += (text.isEmpty() || text.endsWith(QLatin1Char('\n')) ? QString() : QStringLiteral("\n")) + note;
            s.verifyOutput = Redactor::redact(capToolOutput(text, kVerifyOutputChars));
            s.verifyExitCode = exitCode;
            if (passed) {
                s.verifyStatus = QStringLiteral("passed");
            } else if (s.verifyRetries < kMaxVerifyRetries && s.lastErrorKind != QLatin1String("context_full")
                       && s.agent && s.agent->state() == AgentSession::State::Idle
                       && s.agent->openApprovals().isEmpty()) {
                s.verifyStatus = QStringLiteral("retrying");
                s.verifyRetryTurn = true;
                ++s.verifyRetries;
                const QString prompt = QStringLiteral("VERIFY failed (exit code %1): %2\n\nOutput:\n%3\n\n"
                                                      "Fix only your own change, then run VERIFY again and reply in the required format.")
                                           .arg(exitCode).arg(s.verifyCommand, s.verifyOutput);
                if (s.agent->sendPrompt(prompt)) {
                    publishState(s);
                    return;
                }
                s.verifyRetryTurn = false;
                --s.verifyRetries;
                s.verifyStatus = QStringLiteral("failed");
            } else {
                s.verifyStatus = QStringLiteral("failed");
            }
            if (s.verifyStatus == QLatin1String("failed") && s.lastStatus != QLatin1String("error")) {
                s.lastStatus = QStringLiteral("error");
                s.lastErrorKind = QStringLiteral("verify_failed");
                s.lastErrorMessage = QStringLiteral("VERIFY failed with exit code %1 after %2 retries").arg(exitCode).arg(s.verifyRetries);
            }
            publishState(s);
            deliverSessionMessage(s);
        };
        connect(proc, &QProcess::finished, this, [done, timedOut](int exitCode, QProcess::ExitStatus status) {
            if (*timedOut)
                done(false, -1, QStringLiteral("[verify timed out after %1 seconds]").arg(kVerifyTimeoutMs / 1000));
            else
                done(status == QProcess::NormalExit && exitCode == 0, status == QProcess::NormalExit ? exitCode : -1, {});
        });
        connect(proc, &QProcess::errorOccurred, this, [done](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
                done(false, -1, QStringLiteral("[verify could not start]"));
        });
        proc->start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), s.verifyCommand});
    }

    void stopAgent(ServerSession &s)
    {
        s.sideQuestionPending = false;
        cancelVerify(s);
        if (s.edit)
            finishEdit(s, QStringLiteral("Session closed during rewind"));
        cancelSessionChange(s.id);
        cancelImageJob(s);
        if (!s.agent)
            return;
        s.agent->disconnect(this);
        s.agent->stop();
        if (s.agent->state() != AgentSession::State::Ended) {
            // Let it exit in its own time; the destructor kills it if needed.
            AgentSession *raw = s.agent.release();
            connect(raw, &AgentSession::ended, raw, &QObject::deleteLater);
            QTimer::singleShot(5000, raw, &QObject::deleteLater);
            m_stopping.insert(raw);
            connect(raw, &QObject::destroyed, this, [this, raw] { m_stopping.remove(raw); });
        } else {
            s.agent.reset();
        }
    }

    // A new conversation in the same session, as /clear in the terminal:
    // the Session diff still compares with the session's start.
    QJsonValue sessionClear(const Params &p)
    {
        ServerSession &s = session(p);
        if (s.edit || (s.agent && s.agent->isTurnActive()))
            throw wrongState(QStringLiteral("turn_active"), QStringLiteral("a turn is running; interrupt it first"));
        if (s.agent && s.agent->state() != AgentSession::State::Ended) {
            s.mode = s.agent->mode();
            s.effort = s.agent->effort();
        }
        stopAgent(s);
        s.everReady = false;
        createAgent(s);
        notify(QStringLiteral("session/cleared"), {{QStringLiteral("session_id"), s.id},
                                                   {QStringLiteral("conversation"), s.conversation}});
        s.agent->start();
        return QJsonObject{{QStringLiteral("session"), snapshot(s)}};
    }

    QJsonValue sessionSetTrust(const Params &p)
    {
        ServerSession &s = session(p);
        const QString decision = p.string("trust", true, 64);
        if (decision != QLatin1String("trust_project") && decision != QLatin1String("open_restricted"))
            Params::bad(QStringLiteral("unknown trust decision"));
        if (s.scratch)
            Params::bad(QStringLiteral("private chats have no project to trust"));
        if (s.agent && s.agent->state() != AgentSession::State::Idle && s.agent->state() != AgentSession::State::Ended)
            throw wrongState(QStringLiteral("turn_active"), QStringLiteral("wait until the conversation is idle"));
        const bool trusted = decision == QLatin1String("trust_project");
        if (trusted == s.trusted)
            return QJsonObject{{QStringLiteral("session"), snapshot(s)}};
        const PermissionMode mode = s.agent && s.agent->state() != AgentSession::State::Ended ? s.agent->mode() : s.mode;
        RuntimeLaunch launch = prepareLaunch(s.launch.runtime, s.launch.project.launchDir, mode, true);
        if (!launch.ok())
            throw refusal(LaunchRefused, launch.code, launch.kind, launch.message);
        QString instructions;
        QString error;
        if (trusted && !readProjectInstructions(launch.project, launch.sources, &instructions, &error))
            throw refusal(LaunchRefused, ExitTrustUnmet, QStringLiteral("trust_unavailable"), error);
        if (!trusted && isProjectAlwaysTrusted(launch.project.launchDir, launch.config.directory)
            && !setProjectAlwaysTrusted(launch.project.launchDir, false, &error, launch.config.directory))
            throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), error);
        if (s.agent && !s.agent->model().isEmpty())
            s.model = s.agent->model();
        s.launch = std::move(launch);
        s.trusted = trusted;
        s.trustedInstructions = instructions;
        return sessionClear(p);
    }

    QJsonValue sessionEvents(const Params &p)
    {
        ServerSession &s = session(p);
        QJsonArray out;
        if (s.agent) {
            for (const Event &e : s.agent->record().events()) {
                if (e.type == EventType::Raw && !m_developerMode)
                    continue;
                QJsonObject ev = e.toJson();
                ev.insert(QStringLiteral("session_id"), s.id);
                out.append(ev);
            }
        }
        return QJsonObject{{QStringLiteral("session_id"), s.id}, {QStringLiteral("conversation"), s.conversation},
                           {QStringLiteral("events"), out}};
    }

    AgentSession &liveAgent(ServerSession &s)
    {
        if (!s.agent || s.agent->state() == AgentSession::State::Ended)
            throw wrongState(QStringLiteral("session_ended"),
                             QStringLiteral("%1 has stopped; clear the session to start a new conversation").arg(runtimeTitle(s.launch.runtime)));
        return *s.agent;
    }

    QJsonValue sessionSetModel(const Params &p)
    {
        ServerSession &s = session(p);
        QString model = p.model("model", true);
        // A model of another runtime needs a new session (a new chat).
        const QualifiedModel q = splitQualifiedModel(model);
        if (q.runtime) {
            if (*q.runtime != s.launch.runtime)
                throw wrongState(QStringLiteral("model_unavailable"),
                                 QStringLiteral("%1 models need a new chat: this session runs %2")
                                     .arg(runtimeTitle(*q.runtime), runtimeTitle(s.launch.runtime)));
            model = q.model;
        }
        QString why;
        if (!liveAgent(s).requestModel(model, &why))
            throw wrongState(QStringLiteral("model_unavailable"), why);
        return QJsonObject{{QStringLiteral("requested"), model}};
    }

    void rememberPermissionMode(const ServerSession &s, PermissionMode mode)
    {
        if (s.scratch)
            return;
        QString error;
        if (!saveProjectPermissionMode(s.launch.project.launchDir, mode, &error, s.launch.config.directory))
            notify(QStringLiteral("session/controlFailed"),
                   {{QStringLiteral("session_id"), s.id}, {QStringLiteral("message"), error}});
    }

    QJsonValue sessionSetMode(const Params &p)
    {
        ServerSession &s = session(p);
        const QString name = p.string("mode", true, 64);
        const auto mode = parsePermissionMode(name);
        if (!mode)
            Params::bad(QStringLiteral("unknown permission mode \"%1\"").arg(name));
        // The terminal's /permissions checks, including the Bypass opt-in.
        refreshBypassOptIn(s);
        const QString why = interactiveModeUnavailableReason(s.launch.runtime, *mode, s.launch.config);
        if (!why.isEmpty())
            throw refusal(Refused, *mode == PermissionMode::Bypass ? ExitPermissionFailure : ExitModeUnsupported,
                          QStringLiteral("mode_unavailable"),
                          QStringLiteral("%1 is unavailable: %2").arg(permissionModeTitle(*mode), why));
        if (!s.agent || s.agent->state() == AgentSession::State::Ended) {
            s.mode = *mode; // for the next conversation
            rememberPermissionMode(s, *mode);
            publishState(s);
            return QJsonObject{{QStringLiteral("requested"), name}, {QStringLiteral("applies"), QStringLiteral("next_conversation")}};
        }
        QString error;
        if (!s.agent->requestMode(*mode, &error))
            throw wrongState(QStringLiteral("mode_change_refused"), error);
        return QJsonObject{{QStringLiteral("requested"), name}, {QStringLiteral("applies"), QStringLiteral("now")}};
    }

    QJsonValue sessionSetEffort(const Params &p)
    {
        ServerSession &s = session(p);
        bool given = false;
        const std::optional<ReasoningEffort> effort = effortParam(p, "effort", &given);
        if (!given)
            Params::bad(QStringLiteral("missing \"effort\" (a level or null for the default)"));
        QString why;
        if (!liveAgent(s).requestEffort(effort, &why))
            throw wrongState(QStringLiteral("effort_unavailable"), why);
        return QJsonObject{{QStringLiteral("requested"),
                            effort ? QJsonValue(reasoningEffortName(*effort)) : QJsonValue(QJsonValue::Null)}};
    }

    QJsonValue sessionCompact(const Params &p)
    {
        ServerSession &s = session(p);
        AgentSession &agent = liveAgent(s);
        QString error;
        if (!agent.requestCompact(&error))
            throw wrongState(QStringLiteral("compaction_unavailable"), error);
        return QJsonObject{{QStringLiteral("turn"), agent.turnCount()}};
    }

    std::optional<QJsonValue> runtimeRequestUsage(const Params &p, const QJsonValue &id)
    {
        const Runtime runtime = runtimeParam(p, "runtime").value_or(Runtime::Claude);
        if (runtime == Runtime::Gemini) {
            requireSafeProfile();
            const UserConfig cfg = loadUserConfig();
            const bool apiKeyConfigured = !effectiveGeminiApiKey(cfg).isEmpty();
            const QString defaultModel = cfg.geminiDefaultModel.trimmed().isEmpty()
                ? QStringLiteral("gemini-2.5-flash")
                : cfg.geminiDefaultModel.trimmed();
            const UsageReport report = GeminiUsageTracker::instance().buildReport(defaultModel, apiKeyConfigured);
            QList<ModelInfo> models = {
                {QStringLiteral("gemini-2.5-flash"), QStringLiteral("gemini-2.5-flash"),
                 QStringLiteral("Gemini 2.5 Flash"), QStringLiteral("Fast, capable multimodal coding model"),
                 defaultModel == QLatin1String("gemini-2.5-flash"), false, {}},
                {QStringLiteral("gemini-2.5-pro"), QStringLiteral("gemini-2.5-pro"),
                 QStringLiteral("Gemini 2.5 Pro"), QStringLiteral("High-reasoning Gemini model"),
                 defaultModel == QLatin1String("gemini-2.5-pro"), false, {}},
                {QStringLiteral("gemini-2.0-flash"), QStringLiteral("gemini-2.0-flash"),
                 QStringLiteral("Gemini 2.0 Flash"), QStringLiteral("Lightweight Gemini Flash model"),
                 defaultModel == QLatin1String("gemini-2.0-flash"), false, {}},
            };
            bool hasDefault = false;
            for (const ModelInfo &m : models) {
                if (m.value == defaultModel) {
                    hasDefault = true;
                    break;
                }
            }
            if (!hasDefault) {
                models.prepend({defaultModel, defaultModel, defaultModel, QString(), true, false, {}});
            }
            return QJsonObject{
                {QStringLiteral("report"), usageReportToJson(report)},
                {QStringLiteral("models"), modelsToJson(models)},
            };
        }
        requestAccountData(runtime, AccountRequest::Usage, [this, id](const QJsonObject &result, const QString &error) {
            if (error.isEmpty())
                respond(id, result);
            else
                respondError(id, wrongState(QStringLiteral("usage_unavailable"), error));
        });
        return std::nullopt;
    }

    // The temporary restricted runtime receives no prompt and is removed afterwards.
    void requestAccountData(Runtime runtime, AccountRequest request,
                            std::function<void(const QJsonObject &, const QString &)> reply)
    {
        const auto key = std::pair{runtime, request};
        const bool modelsOnly = request == AccountRequest::Models;
        // A model list is reused for a while: workers often ask for it in
        // a row, and each query starts the runtime.
        constexpr qint64 kModelListReuseMs = 5 * 60 * 1000;
        if (modelsOnly) {
            const auto cached = m_modelLists.find(runtime);
            if (cached != m_modelLists.end() && cached->second.age.isValid()
                && !cached->second.age.hasExpired(kModelListReuseMs)) {
                reply(cached->second.result, {});
                return;
            }
        }
        // Callers asking while a request runs share its answer.
        if (m_accountSessions.contains(key)) {
            m_accountWaiters[key].append(std::move(reply));
            return;
        }
        auto s = std::make_unique<ServerSession>();
        // Like runtime/check, run account queries from the filesystem root,
        // independent of project configuration and temporary folder ancestry.
        s->launch = prepareLaunch(runtime, QDir::rootPath(), PermissionMode::Manual, true);
        if (!s->launch.ok())
            throw refusal(LaunchRefused, s->launch.code, s->launch.kind, s->launch.message);
        constructAgent(*s, true);
        AgentSession *agent = s->agent.get();
        m_accountSessions.emplace(key, std::move(s));
        auto finish = [this, key, modelsOnly, runtime, reply = std::move(reply), agent](const QJsonObject &result, const QString &error) {
            QTimer::singleShot(0, this, [this, key, modelsOnly, runtime, reply, agent = QPointer<AgentSession>(agent), result, error] {
                auto it = m_accountSessions.find(key);
                if (m_quitting || it == m_accountSessions.end() || it->second->agent.get() != agent)
                    return;
                stopAgent(*it->second);
                m_accountSessions.erase(it);
                const QList<AccountReply> waiters = m_accountWaiters.take(key);
                if (modelsOnly && error.isEmpty()) {
                    ModelListCache &cache = m_modelLists[runtime];
                    cache.result = result;
                    cache.age.start();
                }
                reply(result, error);
                for (const AccountReply &waiter : waiters)
                    waiter(result, error);
            });
        };
        connect(agent, &AgentSession::ready, this, [runtime, modelsOnly, agent, finish] {
            if (modelsOnly) {
                if (agent->modelsReported()) {
                    finish({{QStringLiteral("runtime"), runtimeName(runtime)},
                            {QStringLiteral("models"), modelsToJson(agent->models())}}, {});
                } else {
                    finish({}, QStringLiteral("%1 did not report available models").arg(runtimeTitle(runtime)));
                }
                return;
            }
            QString why;
            if (!agent->requestUsage(&why))
                finish({}, why);
        });
        connect(agent, &AgentSession::usageReceived, this, [agent, finish](const UsageReport &report) {
            finish({{QStringLiteral("report"), usageReportToJson(report)},
                    {QStringLiteral("models"), modelsToJson(agent->models())}}, {});
        });
        connect(agent, &AgentSession::controlFailed, this, [finish](const QString &message) { finish({}, message); });
        connect(agent, &AgentSession::ended, this, [modelsOnly, finish](int, const QString &message) {
            finish({}, !message.isEmpty() ? message
                       : modelsOnly ? QStringLiteral("runtime stopped before reporting models")
                                    : QStringLiteral("runtime stopped before reporting usage"));
        });
        QTimer::singleShot(45000, agent, [modelsOnly, finish] {
            finish({}, modelsOnly ? QStringLiteral("model list request timed out") : QStringLiteral("usage request timed out"));
        });
        agent->start();
    }

    QJsonValue sessionRequestUsage(const Params &p)
    {
        ServerSession &s = session(p);
        QString why;
        if (!liveAgent(s).requestUsage(&why))
            throw wrongState(QStringLiteral("usage_unavailable"), why);
        return QJsonObject{{QStringLiteral("requested"), true}};
    }

    // `/btw`: a question about the conversation that does not join it. The
    // client keeps the earlier side questions and sends them as `history`.
    QJsonValue sessionSideQuestion(const Params &p)
    {
        ServerSession &s = session(p);
        const QString text = p.string("text", true, kMaxSideQuestionChars);
        if (text.trimmed().isEmpty())
            Params::bad(QStringLiteral("\"text\" is empty"));
        QList<SideExchange> history;
        const QJsonValue h = p.o.value(QStringLiteral("history"));
        if (!h.isUndefined() && !h.isNull()) {
            if (!h.isArray() || h.toArray().size() > kMaxSideHistory)
                Params::bad(QStringLiteral("\"history\" must be a list of at most %1 entries").arg(kMaxSideHistory));
            for (const QJsonValue &v : h.toArray()) {
                const QJsonObject e = v.toObject();
                const QJsonValue q = e.value(QStringLiteral("question"));
                const QJsonValue r = e.value(QStringLiteral("response"));
                if (!v.isObject() || e.size() != 2 || !q.isString() || !r.isString()
                    || q.toString().size() > kMaxSideQuestionChars || r.toString().size() > kMaxSideResponseChars)
                    Params::bad(QStringLiteral("a \"history\" entry must be {question, response} strings"));
                history.append({q.toString(), r.toString()});
            }
        }
        const QString requestId = QStringLiteral("side-%1").arg(++m_nextSideQuestion);
        QString why;
        if (!liveAgent(s).askSideQuestion(requestId, text, history, &why))
            throw wrongState(QStringLiteral("side_question_unavailable"), why);
        s.sideQuestionPending = true;
        return QJsonObject{{QStringLiteral("request_id"), requestId}};
    }

    void finishEdit(ServerSession &s, const QString &error)
    {
        if (!s.edit)
            return;
        const auto edit = std::move(*s.edit);
        s.edit.reset();
        if (!error.isEmpty()) {
            respondError(edit.id, wrongState(QStringLiteral("rewind_failed"), error));
            publishState(s);
            return;
        }
        notify(QStringLiteral("session/rewound"), {{QStringLiteral("session_id"), s.id},
                                                  {QStringLiteral("turn"), edit.turn},
                                                  {QStringLiteral("conversation"), s.conversation}});
        if (s.saved) {
            if (edit.turn == 1)
                s.saved->title.clear();
            savedTurnFinished(s);
        }
        if (!s.agent->sendPrompt(edit.text, edit.attachments)) {
            respondError(edit.id, wrongState(QStringLiteral("not_idle"), QStringLiteral("the prompt was not accepted")));
            publishState(s);
            return;
        }
        respond(edit.id, QJsonObject{{QStringLiteral("session"), snapshot(s)}});
    }

    std::optional<QJsonValue> turnStart(const Params &p, std::optional<QJsonValue> editId = {})
    {
        ServerSession &s = session(p);
        if (editId && (s.edit || (s.agent && s.agent->isTurnActive())))
            throw wrongState(QStringLiteral("turn_active"), QStringLiteral("wait until the turn finishes"));
        const QList<PromptAttachment> attachments = attachmentsParam(p);
        const QString text = p.string("text", attachments.isEmpty(), kMaxPromptChars);
        if (text.trimmed().isEmpty() && attachments.isEmpty())
            Params::bad(QStringLiteral("\"text\" is empty"));
        AgentSession &c = liveAgent(s);
        if (c.state() != AgentSession::State::Idle)
            throw wrongState(QStringLiteral("not_idle"),
                             QStringLiteral("%1 is %2; send the prompt when it is idle")
                                 .arg(runtimeTitle(c.runtime()), sessionStateName(c.state())));
        QString promptText = text;
        if (text.trimmed().startsWith(QLatin1Char('/'))) {
            // Only expand native Licode commands that do not shadow a runtime-provided command.
            const QString trimmed = text.trimmed();
            qsizetype splitAt = 1;
            while (splitAt < trimmed.size() && !trimmed.at(splitAt).isSpace())
                ++splitAt;
            const QString token = trimmed.mid(1, splitAt - 1).toLower();
            bool isRuntimeCommand = false;
            for (const QJsonValue &v : c.commands()) {
                if (normalizeCommandName(v.toObject().value(QStringLiteral("name")).toString()).toLower() == token) {
                    isRuntimeCommand = true;
                    break;
                }
            }
            if (!isRuntimeCommand)
                promptText = expandCommandText(text, listCommands());
        }
        if (editId) {
            const auto turn = p.integer("turn", 1, std::numeric_limits<int>::max());
            if (!turn)
                Params::bad(QStringLiteral("missing turn"));
            const auto conversation = p.integer("conversation", 1, std::numeric_limits<int>::max());
            if ((conversation && *conversation != s.conversation) || !c.canRewind() || !c.rewindTurns().contains(*turn))
                throw wrongState(QStringLiteral("rewind_unavailable"), QStringLiteral("cannot edit this turn"));
            if (promptText.trimmed().isEmpty() && attachments.isEmpty())
                Params::bad(QStringLiteral("empty expanded prompt"));
            s.edit = ServerSession::Edit{*editId, int(*turn), promptText, attachments};
            QString error;
            if (!c.rewindToTurn(*turn, &error)) {
                s.edit.reset();
                throw wrongState(QStringLiteral("rewind_unavailable"), error);
            }
            if (s.edit)
                publishState(s);
            return std::nullopt;
        }
        if (!c.sendPrompt(promptText, attachments))
            throw wrongState(QStringLiteral("not_idle"), QStringLiteral("the prompt was not accepted"));
        return QJsonObject{{QStringLiteral("turn"), c.turnCount()}};
    }

    QJsonValue turnInterrupt(const Params &p)
    {
        ServerSession &s = session(p);
        AgentSession &c = liveAgent(s);
        const auto turn = p.integer("turn", 1, std::numeric_limits<int>::max());
        if (!c.isTurnActive() || (turn && *turn != c.turnCount()))
            throw wrongState(QStringLiteral("no_turn"), QStringLiteral("the requested turn is no longer running"));
        if (!turn || c.state() != AgentSession::State::Interrupting) {
            cancelImageJob(s);
            c.interrupt();
            if (c.state() == AgentSession::State::Interrupting)
                publishState(s);
        }
        return QJsonObject{{QStringLiteral("state"), sessionStateName(c.state())}};
    }

    QJsonValue approvalAnswer(const Params &p)
    {
        ServerSession &s = session(p);
        const QString requestId = p.string("request_id", true, 256);
        const QString decisionName = p.string("decision", true, 64);
        const auto choice = parseApprovalChoice(decisionName);
        if (!choice)
            Params::bad(QStringLiteral("unknown decision \"%1\" (expected allow, deny or allow_and_switch_mode)")
                            .arg(decisionName));
        PermissionMode mode = PermissionMode::Manual;
        if (*choice == ApprovalChoice::AllowAndSwitchMode) {
            const QString m = p.string("mode", true, 64);
            const auto parsed = parsePermissionMode(m);
            if (!parsed)
                Params::bad(QStringLiteral("unknown permission mode \"%1\"").arg(m));
            mode = *parsed;
        }
        if (!s.agent)
            throw wrongState(QStringLiteral("approval_closed"), QStringLiteral("the request is no longer open"));
        std::optional<Approval> open;
        for (const Approval &a : s.agent->openApprovals()) {
            if (a.requestId == requestId)
                open = a;
        }
        // A late answer is never sent: the request was answered, cancelled
        // or its turn ended.
        if (!open)
            throw wrongState(QStringLiteral("approval_closed"), QStringLiteral("the request is no longer open"));
        const QList<ApprovalOption> offered = approvalOptions(*open); // `option` points into it
        const ApprovalOption *option = findApprovalOption(offered, *choice, mode);
        if (!option)
            Params::bad(QStringLiteral("\"%1\" is not one of the answers this request offers").arg(decisionName));
        // A mode switch must still be allowed with this configuration.
        if (*choice == ApprovalChoice::AllowAndSwitchMode) {
            refreshBypassOptIn(s);
            const QString why = interactiveModeUnavailableReason(s.launch.runtime, mode, s.launch.config);
            if (!why.isEmpty())
                throw refusal(Refused, ExitModeUnsupported, QStringLiteral("mode_unavailable"), why);
        }
        const QJsonArray answers = p.o.value(QStringLiteral("answers")).toArray();
        if (isQuestionRequest(*open) && *choice == ApprovalChoice::Allow && !questionAnswers(*open, answers))
            Params::bad(QStringLiteral("Provide a valid answer for each question"));
        // Feedback for the runtime, with a denial only (e.g. how to revise a plan).
        const QString message = p.string("message", false, 20000);
        if (!message.isEmpty() && option->choice != ApprovalChoice::Deny)
            Params::bad(QStringLiteral("\"message\" is only accepted with \"deny\""));
        if (!s.agent->answer(requestId, option->choice, option->mode, answers, message))
            Params::bad(QStringLiteral("Provide a valid answer for the request"));
        return QJsonObject{{QStringLiteral("decision"), approvalChoiceName(option->choice)}};
    }

    QJsonValue diffGet(const Params &p)
    {
        ServerSession &s = session(p);
        const QString view = p.string("view", false, 32);
        if (view.isEmpty() || view == QLatin1String("session"))
            return diffViewToJson(s.baseline.sessionView());
        if (view == QLatin1String("working_tree"))
            return diffViewToJson(s.baseline.workingTreeView());
        Params::bad(QStringLiteral("unknown view \"%1\" (expected session or working_tree)").arg(view));
    }

    // ------------------------------------------------------------- context

    static QString runtimeHome(const ServerSession &s)
    {
        return s.launch.environment.environment.value(QStringLiteral("HOME"));
    }

    SessionContext sessionContext(const ServerSession &s) const
    {
        SessionContextInput in;
        in.project = s.launch.project;
        // Only s.launch and s.scratch: the panel does not depend on the
        // runtime process. Looked at again each time, so a file added since
        // the start is listed too.
        in.runtime = runtimeName(s.launch.runtime);
        if (s.scratch)
            in.sources = {};
        else if (s.launch.runtime == Runtime::Codex)
            in.sources = inspectCodexSources(s.launch.project);
        else if (s.launch.runtime == Runtime::Claude)
            in.sources = inspectClaudeSources(s.launch.project);
        else
            in.sources = {};
        in.home = runtimeHome(s);
        in.scratch = bool(s.scratch);
        in.trusted = s.trusted;
        return collectSessionContext(in);
    }

    static QJsonObject contextFileJson(const ContextFile &f)
    {
        return {{QStringLiteral("id"), f.id},
                {QStringLiteral("section"), f.section},
                {QStringLiteral("scope"), f.scope},
                {QStringLiteral("runtime"), f.runtime},
                {QStringLiteral("kind"), f.kind},
                {QStringLiteral("display"), f.display},
                {QStringLiteral("exists"), f.exists},
                {QStringLiteral("status"), f.status},
                {QStringLiteral("reason"), f.reason},
                {QStringLiteral("size"), f.size},
                {QStringLiteral("title"), f.title},
                {QStringLiteral("description"), f.description},
                {QStringLiteral("deletable"), f.deletable}};
    }

    static QJsonValue gitJson(const GitHead &g, const QString &root, const QString &home)
    {
        if (!g.repository)
            return QJsonValue::Null;
        return QJsonObject{{QStringLiteral("root_display"), Redactor::redact(licode::tildePath(root, home))},
                           {QStringLiteral("state"), !g.branch.isEmpty() ? QStringLiteral("branch")
                                                     : !g.detachedAt.isEmpty() ? QStringLiteral("detached")
                                                                               : QStringLiteral("unknown")},
                           {QStringLiteral("branch"), g.branch},
                           {QStringLiteral("detached_at"), g.detachedAt}};
    }

    QJsonValue contextGet(const Params &p)
    {
        ServerSession &s = session(p);
        const SessionContext ctx = sessionContext(s);
        const QString home = QFileInfo(runtimeHome(s)).canonicalFilePath();
        s.head = readGitHead(s.launch.project.gitRoot);
        QJsonArray instructions;
        for (const ContextFile &f : ctx.instructions)
            instructions.append(contextFileJson(f));
        QJsonArray memory;
        for (const ContextFile &f : ctx.memory)
            memory.append(contextFileJson(f));
        QJsonArray servers;
        for (const ConnectorInfo &k : ctx.connectors)
            servers.append(QJsonObject{{QStringLiteral("name"), k.name},
                                       {QStringLiteral("transport"), k.transport},
                                       {QStringLiteral("scope"), k.scope},
                                       {QStringLiteral("source"), k.source},
                                       {QStringLiteral("status"), k.status},
                                       {QStringLiteral("reason"), k.reason}});
        const QString folder = s.launch.project.launchDir;
        return QJsonObject{
            {QStringLiteral("session_id"), s.id},
            {QStringLiteral("environment"),
             QJsonObject{{QStringLiteral("runtime"), QJsonObject{{QStringLiteral("name"), runtimeName(s.launch.runtime)},
                                                                 {QStringLiteral("title"), runtimeTitle(s.launch.runtime)},
                                                                 {QStringLiteral("version"), s.launch.version}}},
                         // Environment profiles arrive with a later milestone.
                         {QStringLiteral("profile"), QJsonValue::Null},
                         {QStringLiteral("launch"), s.trusted ? QStringLiteral("trusted") : QStringLiteral("restricted")},
                         {QStringLiteral("scratch"), bool(s.scratch)},
                         {QStringLiteral("folder"), Redactor::redact(folder)},
                         {QStringLiteral("folder_display"),
                          s.scratch ? QStringLiteral("Private chat folder") : Redactor::redact(licode::tildePath(folder, home))},
                         {QStringLiteral("git"), gitJson(s.head, s.launch.project.gitRoot, home)}}},
            {QStringLiteral("instructions"), instructions},
            {QStringLiteral("can_add_user_instructions"), ctx.canAddUserInstructions},
            {QStringLiteral("memory"),
             QJsonObject{{QStringLiteral("folder_display"), Redactor::redact(licode::tildePath(ctx.memoryDir, home))},
                         {QStringLiteral("exists"), ctx.memoryDirExists},
                         {QStringLiteral("status"), ctx.memoryStatus},
                         {QStringLiteral("reason"), ctx.memoryReason},
                         {QStringLiteral("entries"), memory}}},
            {QStringLiteral("connectors"),
             QJsonObject{{QStringLiteral("servers"), servers},
                         {QStringLiteral("notes"), QJsonArray::fromStringList(ctx.connectorNotes)}}},
        };
    }

    // A file the panel lists, by its id; nothing else can be named.
    ContextFile contextFile(const ServerSession &s, const Params &p, bool forWrite)
    {
        const QString id = p.string("id", true, 4096);
        const SessionContext ctx = sessionContext(s);
        const ContextFile *f = ctx.find(id);
        if (!f)
            throw wrongState(QStringLiteral("unknown_file"), QStringLiteral("\"%1\" is not one of this session's instruction or memory files").arg(id));
        if (forWrite && !f->exists && f->id != QLatin1String("user/CLAUDE.md"))
            throw wrongState(QStringLiteral("changed_on_disk"), QStringLiteral("%1 no longer exists").arg(f->display));
        return *f;
    }

    static QByteArray shaParam(const Params &p)
    {
        const QString sha = p.string("base_sha256", true, 64);
        static const QRegularExpression hex(QStringLiteral("^([0-9a-f]{64})?$"));
        if (!hex.match(sha).hasMatch())
            Params::bad(QStringLiteral("\"base_sha256\" must be a SHA-256 in hex, or \"\" for a new file"));
        return sha.toLatin1();
    }

    QString contentParam(const Params &p)
    {
        const QString content = p.string("content", true, kMaxContextFileBytes);
        if (content.toUtf8().size() > kMaxContextFileBytes)
            Params::bad(QStringLiteral("\"content\" is too long"));
        return content;
    }

    QJsonValue contextRead(const Params &p)
    {
        ServerSession &s = session(p);
        const ContextFile f = contextFile(s, p, false);
        const ContextFileContent c = readContextFile(f);
        if (!c.ok)
            throw wrongState(QStringLiteral("unreadable"), Redactor::redact(c.error));
        return QJsonObject{{QStringLiteral("file"), contextFileJson(f)},
                           {QStringLiteral("content"), c.content},
                           {QStringLiteral("sha256"), QString::fromLatin1(c.sha256)},
                           {QStringLiteral("redacted"), c.redacted},
                           {QStringLiteral("editable"), c.editable},
                           {QStringLiteral("not_editable_reason"), c.notEditableReason}};
    }

    // The diff a save would make, for the person to confirm first.
    QJsonValue contextPreview(const Params &p)
    {
        ServerSession &s = session(p);
        const ContextFile f = contextFile(s, p, true);
        const QString content = contentParam(p);
        const ContextFileContent now = readContextFile(f);
        if (!now.ok)
            throw wrongState(QStringLiteral("unreadable"), Redactor::redact(now.error));
        if (!now.editable && f.exists)
            throw wrongState(QStringLiteral("not_editable"), now.notEditableReason);
        if (p.o.contains(QStringLiteral("base_sha256")) && shaParam(p) != now.sha256)
            throw wrongState(QStringLiteral("changed_on_disk"),
                             QStringLiteral("%1 changed since it was opened; open it again to see the new version").arg(f.display));
        const TextDiff d = diffTexts(now.content, Redactor::redact(content));
        QJsonArray hunks;
        for (const DiffHunk &h : d.hunks) {
            QJsonArray lines;
            for (const DiffLine &l : h.lines)
                lines.append(QJsonArray{QString(QLatin1Char(l.kind)), l.text});
            hunks.append(QJsonObject{{QStringLiteral("old_start"), h.oldStart}, {QStringLiteral("old_count"), h.oldCount},
                                     {QStringLiteral("new_start"), h.newStart}, {QStringLiteral("new_count"), h.newCount},
                                     {QStringLiteral("lines"), lines}});
        }
        return QJsonObject{{QStringLiteral("file"), contextFileJson(f)},
                           {QStringLiteral("creates"), !f.exists},
                           {QStringLiteral("unchanged"), f.exists && d.hunks.isEmpty() && d.complete},
                           {QStringLiteral("complete"), d.complete},
                           {QStringLiteral("added"), d.complete ? QJsonValue(d.added) : QJsonValue(QJsonValue::Null)},
                           {QStringLiteral("removed"), d.complete ? QJsonValue(d.removed) : QJsonValue(QJsonValue::Null)},
                           {QStringLiteral("hunks"), hunks},
                           {QStringLiteral("trust_unchanged"), f.scope == QLatin1String("project")}};
    }

    QJsonValue contextWrite(const Params &p)
    {
        ServerSession &s = session(p);
        const ContextFile f = contextFile(s, p, true);
        const QString content = contentParam(p);
        const ContextWriteResult r = writeContextFile(f, content, shaParam(p));
        if (!r.ok)
            throw wrongState(r.kind, Redactor::redact(r.message));
        // Trust is not touched: the file is listed again with its status.
        const SessionContext ctx = sessionContext(s);
        const ContextFile *now = ctx.find(f.id);
        return QJsonObject{{QStringLiteral("file"), now ? contextFileJson(*now) : contextFileJson(f)},
                           {QStringLiteral("sha256"), QString::fromLatin1(r.sha256)}};
    }

    QJsonValue contextDelete(const Params &p)
    {
        ServerSession &s = session(p);
        const ContextFile f = contextFile(s, p, true);
        if (f.section != QLatin1String("memory"))
            throw wrongState(QStringLiteral("not_editable"), QStringLiteral("only memory entries can be deleted"));
        const ContextWriteResult r = deleteContextFile(f, shaParam(p));
        if (!r.ok)
            throw wrongState(r.kind, Redactor::redact(r.message));
        return QJsonObject{{QStringLiteral("deleted"), f.id}};
    }

    // Tells the client when the branch changes, or the memory folder does.
    void watchContext(ServerSession &s)
    {
        s.head = readGitHead(s.launch.project.gitRoot);
        s.watcher = std::make_unique<QFileSystemWatcher>();
        if (!s.head.headFile.isEmpty()) {
            // Git replaces HEAD by renaming: watch its folder as well.
            s.watcher->addPath(QFileInfo(s.head.headFile).absolutePath());
            if (QFileInfo::exists(s.head.headFile))
                s.watcher->addPath(s.head.headFile);
        }
        s.memoryDir = sessionContext(s).memoryDir;
        if (!s.memoryDir.isEmpty() && QFileInfo(s.memoryDir).isDir())
            s.watcher->addPath(s.memoryDir);
        const QString id = s.id;
        auto changed = [this, id](const QString &path) {
            auto it = m_sessions.find(id);
            if (it == m_sessions.end())
                return;
            ServerSession &ss = *it->second;
            if (!ss.head.headFile.isEmpty() && QFileInfo::exists(ss.head.headFile)
                && !ss.watcher->files().contains(ss.head.headFile))
                ss.watcher->addPath(ss.head.headFile);
            if (path == ss.memoryDir) {
                if (!ss.pendingSections.contains(QStringLiteral("memory")))
                    ss.pendingSections << QStringLiteral("memory");
            } else {
                const GitHead now = readGitHead(ss.launch.project.gitRoot);
                if (now.branch == ss.head.branch && now.detachedAt == ss.head.detachedAt)
                    return;
                ss.head = now;
                if (!ss.pendingSections.contains(QStringLiteral("environment")))
                    ss.pendingSections << QStringLiteral("environment");
            }
            // One notification for a burst of changes.
            QTimer::singleShot(150, this, [this, id] {
                auto it2 = m_sessions.find(id);
                if (it2 == m_sessions.end() || it2->second->pendingSections.isEmpty())
                    return;
                const QStringList sections = std::exchange(it2->second->pendingSections, {});
                notify(QStringLiteral("session/contextChanged"),
                       {{QStringLiteral("session_id"), id}, {QStringLiteral("sections"), QJsonArray::fromStringList(sections)}});
            });
        };
        connect(s.watcher.get(), &QFileSystemWatcher::fileChanged, this, changed);
        connect(s.watcher.get(), &QFileSystemWatcher::directoryChanged, this, changed);
    }

    // ------------------------------------------------------------- shutdown

    void shutdown(int code)
    {
        if (m_quitting)
            return;
        m_quitting = true;
        m_exitCode = code;
        if (m_input)
            m_input->setEnabled(false);
        m_workers.clear();
        for (auto &[id, s] : m_sessions)
            cancelVerify(*s);
        // Stop every runtime: close its stdin, wait briefly, then kill.
        QList<AgentSession *> running;
        for (auto &[id, s] : m_sessions) {
            if (s->agent && s->agent->state() != AgentSession::State::Ended) {
                s->agent->disconnect(this);
                running << s->agent.get();
            }
        }
        for (auto &[key, s] : m_accountSessions) {
            if (s->agent->state() != AgentSession::State::Ended) {
                s->agent->disconnect(this);
                running << s->agent.get();
            }
        }
        running += QList<AgentSession *>(m_stopping.begin(), m_stopping.end());
        if (!running.isEmpty()) {
            QEventLoop wait;
            int left = int(running.size());
            for (AgentSession *c : running) {
                connect(c, &AgentSession::ended, &wait, [&left, &wait] {
                    if (--left <= 0)
                        wait.quit();
                });
            }
            QTimer::singleShot(3000, &wait, &QEventLoop::quit);
            for (AgentSession *c : running)
                c->stop();
            bool any = false;
            for (AgentSession *c : running)
                any |= c->state() != AgentSession::State::Ended;
            if (any)
                wait.exec();
        }
        m_ollama.abortAll();
        m_accountSessions.clear();
        m_sessions.clear(); // kills what is left and removes scratch folders
        m_loop.quit();
    }

    QLocalServer m_bridge;
    QEventLoop m_loop;
    std::unique_ptr<QSocketNotifier> m_input;
    std::unique_ptr<QSocketNotifier> m_signals;
    QByteArray m_buffer;
    bool m_initialized = false;
    bool m_developerMode = false;
    bool m_quitting = false;
    bool m_outputBroken = false;
    int m_exitCode = ExitSuccess;
    int m_nextSession = 1;
    qint64 m_nextSideQuestion = 0;
    int m_nextChat = 0;
    std::map<QString, std::unique_ptr<ServerSession>> m_sessions;
    std::optional<SessionChange> m_sessionChange;
    std::map<std::pair<Runtime, AccountRequest>, std::unique_ptr<ServerSession>> m_accountSessions;
    using AccountReply = std::function<void(const QJsonObject &, const QString &)>;
    QMap<std::pair<Runtime, AccountRequest>, QList<AccountReply>> m_accountWaiters;
    struct ModelListCache {
        QJsonObject result;
        QElapsedTimer age;
    };
    std::map<Runtime, ModelListCache> m_modelLists;
    QSet<AgentSession *> m_stopping;
    void configureOllamaFromConfig()
    {
        const UserConfig c = loadUserConfig();
        m_ollama.configure(c.localBackend, QUrl(c.ollamaUrl, QUrl::StrictMode),
                           QUrl(c.openWebUiUrl, QUrl::StrictMode), c.openWebUiApiKey);
    }

    static QJsonArray catalogModelsToJson(const QList<CatalogModelInfo> &catalog)
    {
        QJsonArray arr;
        for (const CatalogModelInfo &m : catalog) {
            arr.append(QJsonObject{
                {QStringLiteral("name"), m.name},
                {QStringLiteral("display_name"), m.displayName},
                {QStringLiteral("family"), m.family},
                {QStringLiteral("parameter_size"), m.parameterSize},
                {QStringLiteral("download_size"), m.downloadSize},
                {QStringLiteral("category"), m.category},
                {QStringLiteral("description"), m.description},
                {QStringLiteral("supports_tools"), m.supportsTools},
                {QStringLiteral("supports_vision"), m.supportsVision},
            });
        }
        return arr;
    }

    static QJsonArray localModelsToJson(const QList<LocalModelInfo> &models)
    {
        QJsonArray arr;
        for (const LocalModelInfo &m : models) {
            arr.append(QJsonObject{
                {QStringLiteral("name"), m.name},
                {QStringLiteral("size_bytes"), double(m.sizeBytes)},
                {QStringLiteral("parameter_size"), m.parameterSize},
                {QStringLiteral("quantization"), m.quantization},
                {QStringLiteral("family"), m.family},
                {QStringLiteral("modified_at"), m.modifiedAt},
                {QStringLiteral("supports_tools"), m.supportsTools},
                {QStringLiteral("supports_vision"), m.supportsVision},
            });
        }
        return arr;
    }

    std::optional<QJsonValue> localModelsList(const QJsonValue &id)
    {
        requireSafeProfile();
        const UserConfig c = loadUserConfig();
        configureOllamaFromConfig();
        const QString backend = c.localBackend;
        const QString otPath = OpenTerminalExecutor::discoverOpenTerminal(c.openTerminalPath);
        const bool otAvail = !otPath.isEmpty() || !c.openTerminalUrl.isEmpty();
        const QJsonArray catalog = catalogModelsToJson(OllamaManager::curatedCatalog());

        m_ollama.listInstalled([this, id, backend, otAvail, otPath, catalog](bool reachable,
                                                                             const QList<LocalModelInfo> &installed,
                                                                             const QString &error) {
            if (m_quitting)
                return;
            respond(id, QJsonObject{
                {QStringLiteral("backend"), backend},
                {QStringLiteral("reachable"), reachable},
                {QStringLiteral("error"), error},
                {QStringLiteral("open_terminal_available"), otAvail},
                {QStringLiteral("open_terminal_path"), otPath},
                {QStringLiteral("installed"), localModelsToJson(installed)},
                {QStringLiteral("catalog"), catalog},
            });
        });
        return std::nullopt;
    }

    QJsonValue localModelsPull(const Params &p)
    {
        requireSafeProfile();
        const QString model = p.model("model", true);
        configureOllamaFromConfig();
        const QString pullId = m_ollama.startPull(model);
        return QJsonObject{
            {QStringLiteral("pull_id"), pullId},
            {QStringLiteral("model"), model},
        };
    }

    QJsonValue localModelsCancelPull(const Params &p)
    {
        requireSafeProfile();
        const QString pullId = p.string("pull_id", true, 64);
        const bool cancelled = m_ollama.cancelPull(pullId);
        return QJsonObject{{QStringLiteral("cancelled"), cancelled}};
    }

    std::optional<QJsonValue> localModelsDelete(const Params &p, const QJsonValue &id)
    {
        requireSafeProfile();
        const QString model = p.model("model", true);
        configureOllamaFromConfig();
        m_ollama.deleteModel(model, [this, id, model](bool ok, const QString &error) {
            if (m_quitting)
                return;
            if (!ok) {
                respondError(id, refusal(Refused, ExitFailure, QStringLiteral("delete_failed"), error));
                return;
            }
            m_modelLists.erase(Runtime::Local);
            respond(id, QJsonObject{{QStringLiteral("deleted"), true}, {QStringLiteral("model"), model}});
        });
        return std::nullopt;
    }

    // --------------------------------------------------- skills & commands

    static QJsonObject skillToJson(const NativeSkill &s)
    {
        return QJsonObject{
            {QStringLiteral("slug"), s.slug},
            {QStringLiteral("name"), s.name},
            {QStringLiteral("description"), s.description},
            {QStringLiteral("content"), s.content},
            {QStringLiteral("enabled"), s.enabled},
            {QStringLiteral("source"), s.source},
        };
    }

    static QJsonObject commandToJson(const NativeCommand &c)
    {
        return QJsonObject{
            {QStringLiteral("name"), c.name},
            {QStringLiteral("title"), c.title},
            {QStringLiteral("description"), c.description},
            {QStringLiteral("content"), c.content},
            {QStringLiteral("argument_hint"), c.argumentHint},
            {QStringLiteral("source"), c.source},
        };
    }

    static QJsonObject previewToJson(const OpenWebUiImportPreview &preview)
    {
        QJsonArray skillsArr;
        for (const OpenWebUiImportPreview::SkillCandidate &cand : preview.skills) {
            QJsonObject o = skillToJson(cand.skill);
            o.insert(QStringLiteral("conflict"), cand.conflict);
            skillsArr.append(o);
        }
        QJsonArray commandsArr;
        for (const OpenWebUiImportPreview::CommandCandidate &cand : preview.commands) {
            QJsonObject o = commandToJson(cand.command);
            o.insert(QStringLiteral("conflict"), cand.conflict);
            commandsArr.append(o);
        }
        return QJsonObject{
            {QStringLiteral("skills"), skillsArr},
            {QStringLiteral("commands"), commandsArr},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(preview.warnings)},
        };
    }

    void publishAllSessionSnapshots()
    {
        for (const auto &[_, s] : m_sessions)
            publishState(*s);
    }

    QJsonValue skillsList()
    {
        requireSafeProfile();
        QJsonArray arr;
        for (const NativeSkill &s : listSkills())
            arr.append(skillToJson(s));
        return QJsonObject{{QStringLiteral("skills"), arr}};
    }

    QJsonValue skillsSave(const Params &p)
    {
        requireSafeProfile();
        NativeSkill skill;
        skill.slug = p.string("slug", false, kMaxSkillSlugChars);
        skill.name = p.string("name", true, kMaxSkillNameChars);
        skill.description = p.string("description", false, kMaxSkillDescriptionChars);
        skill.content = p.string("content", true, kMaxSkillContentChars);
        skill.enabled = p.boolean("enabled").value_or(true);
        skill.source = p.string("source", false, 64);
        if (skill.source.isEmpty())
            skill.source = QStringLiteral("local");

        QString err;
        if (!saveSkill(skill, &err))
            throw refusal(Refused, ExitFailure, QStringLiteral("skill_save_failed"), err);
        return QJsonObject{{QStringLiteral("skill"), skillToJson(skill)}};
    }

    QJsonValue skillsDelete(const Params &p)
    {
        requireSafeProfile();
        const QString slug = p.string("slug", true, kMaxSkillSlugChars);
        QString err;
        if (!deleteSkill(slug, &err))
            throw refusal(Refused, ExitFailure, QStringLiteral("skill_delete_failed"), err);
        return QJsonObject{{QStringLiteral("deleted"), true}, {QStringLiteral("slug"), normalizeSkillSlug(slug)}};
    }

    QJsonValue commandsList()
    {
        requireSafeProfile();
        QJsonArray arr;
        for (const NativeCommand &c : listCommands())
            arr.append(commandToJson(c));
        return QJsonObject{{QStringLiteral("commands"), arr}};
    }

    QJsonValue commandsSave(const Params &p)
    {
        requireSafeProfile();
        NativeCommand cmd;
        cmd.name = p.string("name", true, kMaxCommandNameChars);
        cmd.title = p.string("title", false, kMaxCommandTitleChars);
        cmd.description = p.string("description", false, kMaxCommandDescriptionChars);
        cmd.content = p.string("content", true, kMaxCommandContentChars);
        cmd.argumentHint = p.string("argument_hint", false, kMaxCommandHintChars);
        cmd.source = p.string("source", false, 64);
        if (cmd.source.isEmpty())
            cmd.source = QStringLiteral("local");

        QString err;
        if (!saveCommand(cmd, &err))
            throw refusal(Refused, ExitFailure, QStringLiteral("command_save_failed"), err);
        publishAllSessionSnapshots();
        return QJsonObject{{QStringLiteral("command"), commandToJson(cmd)}};
    }

    QJsonValue commandsDelete(const Params &p)
    {
        requireSafeProfile();
        const QString name = p.string("name", true, kMaxCommandNameChars);
        QString err;
        if (!deleteCommand(name, &err))
            throw refusal(Refused, ExitFailure, QStringLiteral("command_delete_failed"), err);
        publishAllSessionSnapshots();
        return QJsonObject{{QStringLiteral("deleted"), true}, {QStringLiteral("name"), normalizeCommandName(name)}};
    }

    std::optional<QJsonValue> openWebUiPreviewImport(const Params &p, const QJsonValue &id)
    {
        requireSafeProfile();
        const QString source = p.string("source", true, 32);
        const QList<NativeSkill> existingSkills = listSkills();
        const QList<NativeCommand> existingCommands = listCommands();

        if (source == QLatin1String("json")) {
            const QString jsonStr = p.string("json", true, 2 * 1024 * 1024);
            QString err;
            const OpenWebUiImportPreview preview = parseOpenWebUiExportJson(
                jsonStr.toUtf8(), existingSkills, existingCommands, &err);
            if (!err.isEmpty())
                throw refusal(Refused, ExitFailure, QStringLiteral("invalid_import_json"), err);
            return previewToJson(preview);
        }

        if (source != QLatin1String("server"))
            Params::bad(QStringLiteral("\"source\" must be \"server\" or \"json\""));

        const UserConfig cfg = loadUserConfig();
        const QString urlOverride = p.string("url", false, 4096).trimmed();
        const QString keyOverride = p.string("api_key", false, 4096).trimmed();
        const QString targetUrl = urlOverride.isEmpty() ? cfg.openWebUiUrl : urlOverride;
        const QString targetKey = keyOverride.isEmpty() ? cfg.openWebUiApiKey : keyOverride;

        const QString urlErr = validateEndpointUrl(targetUrl);
        if (!urlErr.isEmpty())
            throw refusal(Refused, ExitFailure, QStringLiteral("invalid_endpoint"),
                          QStringLiteral("Open WebUI URL: %1").arg(urlErr));

        m_openWebUiImporter.fetchPreview(
            QUrl(targetUrl, QUrl::StrictMode), targetKey, existingSkills, existingCommands,
            [this, id](bool ok, const OpenWebUiImportPreview &preview, const QString &error) {
                if (m_quitting)
                    return;
                if (!ok) {
                    respondError(id, refusal(Refused, ExitFailure, QStringLiteral("import_fetch_failed"), error));
                    return;
                }
                respond(id, previewToJson(preview));
            });
        return std::nullopt;
    }

    QJsonValue openWebUiApplyImport(const Params &p)
    {
        requireSafeProfile();
        const bool overwrite = p.boolean("overwrite").value_or(false);

        const QJsonValue skillsVal = p.o.value(QStringLiteral("skills"));
        const QJsonValue commandsVal = p.o.value(QStringLiteral("commands"));
        if (!skillsVal.isUndefined() && !skillsVal.isNull() && !skillsVal.isArray())
            Params::bad(QStringLiteral("\"skills\" must be an array"));
        if (!commandsVal.isUndefined() && !commandsVal.isNull() && !commandsVal.isArray())
            Params::bad(QStringLiteral("\"commands\" must be an array"));

        const QJsonArray skillsArr = skillsVal.toArray();
        const QJsonArray commandsArr = commandsVal.toArray();
        if (skillsArr.size() > 200 || commandsArr.size() > 200)
            Params::bad(QStringLiteral("too many items to import at once"));

        QSet<QString> existingSkillSlugs;
        for (const NativeSkill &s : listSkills())
            existingSkillSlugs.insert(s.slug);
        QSet<QString> existingCommandNames;
        for (const NativeCommand &c : listCommands())
            existingCommandNames.insert(c.name.toLower());

        int importedSkills = 0;
        int importedCommands = 0;
        int skipped = 0;

        for (const QJsonValue &v : skillsArr) {
            if (!v.isObject())
                continue;
            const QJsonObject o = v.toObject();
            NativeSkill skill;
            skill.slug = normalizeSkillSlug(o.value(QStringLiteral("slug")).toString());
            skill.name = Redactor::redact(o.value(QStringLiteral("name")).toString()).trimmed();
            if (skill.slug.isEmpty())
                skill.slug = normalizeSkillSlug(skill.name);
            skill.description = Redactor::redact(o.value(QStringLiteral("description")).toString());
            skill.content = Redactor::redact(o.value(QStringLiteral("content")).toString());
            skill.enabled = o.value(QStringLiteral("enabled")).toBool(true);
            skill.source = QStringLiteral("open-webui");

            if (skill.slug.isEmpty() || skill.name.isEmpty() || skill.content.trimmed().isEmpty()) {
                ++skipped;
                continue;
            }
            if (!overwrite && existingSkillSlugs.contains(skill.slug)) {
                ++skipped;
                continue;
            }
            QString err;
            if (saveSkill(skill, &err)) {
                existingSkillSlugs.insert(skill.slug);
                ++importedSkills;
            } else {
                ++skipped;
            }
        }

        for (const QJsonValue &v : commandsArr) {
            if (!v.isObject())
                continue;
            const QJsonObject o = v.toObject();
            NativeCommand cmd;
            cmd.name = normalizeCommandName(o.value(QStringLiteral("name")).toString());
            cmd.title = Redactor::redact(o.value(QStringLiteral("title")).toString());
            cmd.description = Redactor::redact(o.value(QStringLiteral("description")).toString());
            cmd.content = Redactor::redact(o.value(QStringLiteral("content")).toString());
            cmd.argumentHint = Redactor::redact(o.value(QStringLiteral("argument_hint")).toString());
            cmd.source = QStringLiteral("open-webui");

            if (cmd.name.isEmpty() || cmd.content.trimmed().isEmpty()) {
                ++skipped;
                continue;
            }
            if (!overwrite && existingCommandNames.contains(cmd.name.toLower())) {
                ++skipped;
                continue;
            }
            QString err;
            if (saveCommand(cmd, &err)) {
                existingCommandNames.insert(cmd.name.toLower());
                ++importedCommands;
            } else {
                ++skipped;
            }
        }

        if (importedCommands > 0)
            publishAllSessionSnapshots();

        return QJsonObject{
            {QStringLiteral("imported_skills"), importedSkills},
            {QStringLiteral("imported_commands"), importedCommands},
            {QStringLiteral("skipped"), skipped},
        };
    }

    QThreadPool m_workers;
    OllamaManager m_ollama;
    OpenWebUiImporter m_openWebUiImporter;
};

} // namespace

int runSessionCommand(const QStringList &arguments)
{
    // Bare parameterless actions (`licode session list`) are accepted as shorthand;
    // trailing flags such as --json are ignored.
    static const QStringList bareActions{QStringLiteral("list"), QStringLiteral("models"), QStringLiteral("receive")};
    const bool bare = !arguments.isEmpty() && bareActions.contains(arguments.first());
    if (!bare && (arguments.size() != 1 || arguments.first() == QLatin1String("--help"))) {
        diagnostic(QStringLiteral("Usage: licode session '<JSON object with action %1>', e.g. licode session '{\"action\":\"list\"}'").arg(QLatin1String(kSessionActions)));
        return arguments == QStringList{QStringLiteral("--help")} ? ExitSuccess : ExitInvalidArguments;
    }
    const auto doc = bare ? QJsonDocument(QJsonObject{{QStringLiteral("action"), arguments.first()}})
                          : QJsonDocument::fromJson(arguments.first().toUtf8());
    if (!doc.isObject()) {
        diagnostic(QStringLiteral("Expected a JSON object"));
        return ExitInvalidArguments;
    }
    const QString path = qEnvironmentVariable("LICODE_SESSION_SOCKET");
    const QString capability = qEnvironmentVariable("LICODE_SESSION_CAPABILITY");
    if (path.isEmpty() || capability.isEmpty()) {
        diagnostic(QStringLiteral("No active Licode session connection"));
        return ExitFailure;
    }
    QLocalSocket socket;
    socket.connectToServer(path);
    if (!socket.waitForConnected(5000)) {
        diagnostic(socket.errorString());
        return ExitFailure;
    }
    QJsonObject request = doc.object();
    if (request.value(QStringLiteral("action")).toString() == QLatin1String("publish_image")) {
        // Read inside the runtime's command sandbox. The desktop process
        // never opens a model-supplied path.
        const QByteArray bytes = readImageFile(request.take(QStringLiteral("path")).toString());
        if (bytes.isEmpty() || bytes.size() > kMaxPublishedImageBytes) {
            diagnostic(QStringLiteral("Could not read the image file (maximum 10 MiB)"));
            return ExitFailure;
        }
        request.insert(QStringLiteral("data"), QString::fromLatin1(bytes.toBase64()));
    }
    request.insert(QStringLiteral("capability"), capability);
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    while (socket.bytesToWrite() && socket.waitForBytesWritten(5000)) {}
    while (!socket.canReadLine() && socket.waitForReadyRead(120000)) {}
    const QByteArray line = socket.readLine();
    const auto reply = QJsonDocument::fromJson(line);
    if (!reply.isObject()) {
        diagnostic(QStringLiteral("No valid response from Licode"));
        return ExitFailure;
    }
    writeStdout(line);
    return reply.object().contains(QStringLiteral("error")) ? ExitFailure : ExitSuccess;
}

int runAppServer(const Request &)
{
    AppServer server;
    return server.run();
}

} // namespace licode::cli
