// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "appserver.h"

#include "claude/claudechoices.h"
#include "claude/claudelaunch.h"
#include "claude/claudeprobe.h"
#include "claude/claudesession.h"
#include "claude/claudeversion.h"
#include "config.h"
#include "diff/diffjson.h"
#include "diff/workspacesnapshot.h"
#include "discovery.h"
#include "exitcode.h"
#include "output.h"
#include "project.h"
#include "redactor.h"
#include "runtimeenvironment.h"
#include "sessioncontext.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSocketNotifier>
#include <QTemporaryDir>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <map>
#include <memory>
#include <unistd.h>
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

constexpr qsizetype kMaxLineBytes = 16 * 1024 * 1024;
constexpr qsizetype kMaxPromptChars = 1024 * 1024;

int g_signalPipe[2] = {-1, -1};

void onSignal(int sig)
{
    const char c = char(sig);
    const int saved = errno;
    (void)!::write(g_signalPipe[1], &c, 1);
    errno = saved;
}

QString sessionStateName(ClaudeSession::State s)
{
    switch (s) {
    case ClaudeSession::State::NotStarted:
    case ClaudeSession::State::Starting: return QStringLiteral("starting");
    case ClaudeSession::State::Idle: return QStringLiteral("idle");
    case ClaudeSession::State::Busy: return QStringLiteral("busy");
    case ClaudeSession::State::Interrupting: return QStringLiteral("interrupting");
    case ClaudeSession::State::Ended: return QStringLiteral("ended");
    }
    return QStringLiteral("ended");
}

QJsonValue optionalNumber(const std::optional<double> &v)
{
    return v ? QJsonValue(*v) : QJsonValue(QJsonValue::Null);
}

QJsonObject usageReportToJson(const ClaudeUsageReport &r)
{
    QJsonArray limits;
    for (const ClaudeUsageLimit &l : r.limits) {
        limits.append(QJsonObject{{QStringLiteral("kind"), l.kind},
                                  {QStringLiteral("group"), l.group},
                                  {QStringLiteral("scope"), l.scope},
                                  {QStringLiteral("used_percent"), l.usedPercent},
                                  {QStringLiteral("precise"), l.hasPrecise},
                                  {QStringLiteral("severity"), l.severity},
                                  {QStringLiteral("resets_at"), l.resetsAt},
                                  {QStringLiteral("active"), l.isActive}});
    }
    QJsonObject out{{QStringLiteral("subscription_type"), r.subscriptionType},
                    {QStringLiteral("rate_limits_available"), r.rateLimitsAvailable},
                    {QStringLiteral("rate_limits_unavailable_reason"), r.rateLimitsUnavailableReason},
                    {QStringLiteral("limits"), limits},
                    {QStringLiteral("session_cost_usd"),
                     r.hasSessionCost ? QJsonValue(r.sessionCostUsd) : QJsonValue(QJsonValue::Null)},
                    {QStringLiteral("session_duration_ms"), r.sessionDurationMs},
                    {QStringLiteral("session_api_duration_ms"), r.sessionApiDurationMs}};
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

const QString kTrustProjectUnavailable = QStringLiteral(
    "Trust project is not available yet: it waits for a check of how project instructions can be loaded "
    "without their executable entries. Open restricted keeps all of this configuration inactive.");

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
// baseline and the current conversation's Claude Code process.
struct ServerSession {
    QString id;
    QString label;
    ClaudeLaunch launch;
    std::unique_ptr<QTemporaryDir> scratch; // a chat without a project folder
    WorkspaceSnapshot baseline;
    std::unique_ptr<ClaudeSession> claude;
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
        m_loop.exec();
        return m_exitCode;
    }

private:
    // ------------------------------------------------------------ transport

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
            return runtimeCheck(p);
        if (m == QLatin1String("developer/setEnabled"))
            return developerSetEnabled(p);
        if (m == QLatin1String("project/inspect"))
            return projectInspect(p);
        if (m == QLatin1String("session/start"))
            return sessionStart(p, id);
        if (m == QLatin1String("session/list"))
            return sessionList();
        if (m == QLatin1String("session/close"))
            return sessionClose(p);
        if (m == QLatin1String("session/clear"))
            return sessionClear(p);
        if (m == QLatin1String("session/events"))
            return sessionEvents(p);
        if (m == QLatin1String("session/setModel"))
            return sessionSetModel(p);
        if (m == QLatin1String("session/setMode"))
            return sessionSetMode(p);
        if (m == QLatin1String("session/setEffort"))
            return sessionSetEffort(p);
        if (m == QLatin1String("session/requestUsage"))
            return sessionRequestUsage(p);
        if (m == QLatin1String("turn/start"))
            return turnStart(p);
        if (m == QLatin1String("turn/interrupt"))
            return turnInterrupt(p);
        if (m == QLatin1String("approval/answer"))
            return approvalAnswer(p);
        if (m == QLatin1String("diff/get"))
            return diffGet(p);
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
                           {QStringLiteral("runtimes"), QJsonArray{QStringLiteral("claude")}},
                           {QStringLiteral("tested_versions"),
                            QJsonObject{{QStringLiteral("claude"), QJsonArray::fromStringList(claudeTestedVersions())}}},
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
        return QJsonObject{
            {QStringLiteral("directory"), c.directory},
            {QStringLiteral("allow_bypass_permissions"), c.allowBypassPermissions},
            {QStringLiteral("diff_max_file_bytes"), c.diffMaxFileBytes > 0 ? c.diffMaxFileBytes : DiffLimits{}.maxFileBytes},
            {QStringLiteral("diff_max_total_bytes"),
             c.diffMaxTotalBytes > 0 ? c.diffMaxTotalBytes : DiffLimits{}.maxTotalBytes},
            {QStringLiteral("claude_path"), c.claudeOverrideSet ? c.claudePathOverride : QString()},
            {QStringLiteral("appearance"), c.desktopAppearance},
            {QStringLiteral("problems"), problems},
            {QStringLiteral("warnings"), QJsonArray::fromStringList(c.warnings)},
        };
    }

    QJsonValue configWrite(const Params &p)
    {
        requireSafeProfile();
        const UserConfig c = loadUserConfig();
        const bool bypass = p.boolean("allow_bypass_permissions").value_or(c.allowBypassPermissions);
        const qint64 kMax = qint64(1) << 40;
        const qint64 maxFile = p.integer("diff_max_file_bytes", 1024, kMax).value_or(c.diffMaxFileBytes);
        const qint64 maxTotal = p.integer("diff_max_total_bytes", 1024, kMax).value_or(c.diffMaxTotalBytes);
        QString appearance = c.desktopAppearance;
        if (p.o.contains(QStringLiteral("appearance"))) {
            appearance = p.string("appearance", false);
            if (!isDesktopAppearance(appearance))
                Params::bad(QStringLiteral("\"appearance\" must be \"system\", \"light\" or \"dark\""));
        }
        QString err;
        if (!saveUserSettings(bypass, maxFile, maxTotal, appearance, &err))
            throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), err);
        if (p.o.contains(QStringLiteral("claude_path"))) {
            const QString path = p.string("claude_path", false);
            if (!path.isEmpty() && !QDir::isAbsolutePath(path))
                Params::bad(QStringLiteral("\"claude_path\" must be an absolute path"));
            if (!saveClaudeProviderOverride(path, &err))
                throw refusal(Refused, ExitFailure, QStringLiteral("config_error"), err);
        }
        return configRead();
    }

    // Discovery, version and sign-in status, as `licode doctor` checks them;
    // `claude_path` tries an override before it is saved.
    QJsonValue runtimeCheck(const Params &p)
    {
        requireSafeProfile();
        const UserConfig c = loadUserConfig();
        bool overrideSet = c.claudeOverrideSet;
        QString overridePath = c.claudePathOverride;
        if (p.o.contains(QStringLiteral("claude_path"))) {
            overridePath = p.string("claude_path", false);
            overrideSet = !overridePath.isEmpty();
        }
        QJsonObject out{{QStringLiteral("runtime"), QStringLiteral("claude")},
                        {QStringLiteral("tested_versions"), QJsonArray::fromStringList(claudeTestedVersions())}};
        const DiscoveryResult found = discoverExecutable(
            DiscoveryOptions::defaults(QStringLiteral("claude"), {}, overrideSet, overridePath));
        out.insert(QStringLiteral("found"), found.found());
        out.insert(QStringLiteral("path"), found.path);
        out.insert(QStringLiteral("source"), found.source);
        out.insert(QStringLiteral("override_error"), found.overrideError);
        if (!found.found())
            return out;
        const RuntimeEnvironment env = runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {});
        const ClaudeVersionProbe ver = probeClaudeVersion(found.path, 15000, env.environment);
        if (!ver.version) {
            out.insert(QStringLiteral("version_error"), ver.error);
            return out;
        }
        out.insert(QStringLiteral("version"), ver.version->text());
        out.insert(QStringLiteral("tested"), isClaudeVersionTested(*ver.version));
        const ClaudeAuthProbe auth = probeClaudeAuth(found.path, 15000, env.environment);
        out.insert(QStringLiteral("auth"),
                   QJsonObject{{QStringLiteral("logged_in"),
                                auth.loggedIn ? QJsonValue(*auth.loggedIn) : QJsonValue(QJsonValue::Null)},
                               {QStringLiteral("auth_method"), auth.authMethod},
                               {QStringLiteral("api_provider"), auth.apiProvider},
                               {QStringLiteral("error"), auth.error}});
        return out;
    }

    // ------------------------------------------------------------- projects

    static QJsonObject projectJson(const ClaudeLaunch &l)
    {
        return {{QStringLiteral("launch_dir"), l.project.launchDir}, {QStringLiteral("git_root"), l.project.gitRoot}};
    }

    static QJsonObject trustJson(const ClaudeLaunch &l)
    {
        return {{QStringLiteral("required"), !l.sources.isEmpty()},
                {QStringLiteral("options"), QJsonArray{QStringLiteral("open_restricted")}},
                {QStringLiteral("trust_project_available"), false},
                {QStringLiteral("trust_project_unavailable_reason"), kTrustProjectUnavailable}};
    }

    // The checks before a start, without starting anything: what the
    // desktop shows before its trust prompt.
    QJsonValue projectInspect(const Params &p)
    {
        const QString dir = p.directory("directory");
        const PermissionMode mode = p.mode("mode", PermissionMode::Manual);
        const ClaudeLaunch l = prepareClaudeLaunch(dir, mode, true);
        if (!l.ok())
            return QJsonObject{{QStringLiteral("ok"), false},
                               {QStringLiteral("exit_code"), int(l.code)},
                               {QStringLiteral("kind"), l.kind},
                               {QStringLiteral("message"), l.message}};
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("project"), projectJson(l)},
                           {QStringLiteral("sources"), sourcesToJson(l.sources)},
                           {QStringLiteral("trust"), trustJson(l)},
                           {QStringLiteral("runtime"), QJsonObject{{QStringLiteral("name"), QStringLiteral("claude")},
                                                                   {QStringLiteral("version"), l.version}}}};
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
        const ClaudeSession *c = s.claude.get();
        QJsonArray models;
        QJsonArray efforts;
        QJsonArray approvals;
        if (c) {
            for (const ClaudeModelInfo &m : c->models()) {
                QJsonArray se;
                for (ReasoningEffort e : m.supportedEfforts)
                    se.append(reasoningEffortName(e));
                models.append(QJsonObject{{QStringLiteral("value"), m.value},
                                          {QStringLiteral("resolved_model"), m.resolvedModel},
                                          {QStringLiteral("display_name"), m.displayName},
                                          {QStringLiteral("description"), m.description},
                                          {QStringLiteral("supports_effort"), m.supportsEffort},
                                          {QStringLiteral("supported_efforts"), se}});
            }
            for (ReasoningEffort e : c->supportedEfforts())
                efforts.append(reasoningEffortName(e));
            for (const ClaudeApproval &a : c->openApprovals())
                approvals.append(approvalToJson(a));
        }
        QJsonArray modes;
        for (const QString &name : permissionModeNames()) {
            const PermissionMode m = *parsePermissionMode(name);
            const QString why = interactiveModeUnavailableReason(m, s.launch.config);
            modes.append(QJsonObject{{QStringLiteral("mode"), name},
                                     {QStringLiteral("title"), permissionModeTitle(m)},
                                     {QStringLiteral("available"), why.isEmpty()},
                                     {QStringLiteral("reason"), why}});
        }
        const PermissionMode mode = c && c->state() != ClaudeSession::State::Ended ? c->mode() : s.mode;
        const std::optional<ReasoningEffort> effort = c && c->state() != ClaudeSession::State::Ended ? c->effort() : s.effort;
        QJsonObject out{
            {QStringLiteral("session_id"), s.id},
            {QStringLiteral("label"), s.label},
            {QStringLiteral("scratch"), bool(s.scratch)},
            {QStringLiteral("project"), projectJson(s.launch)},
            {QStringLiteral("sources"), sourcesToJson(s.launch.sources)},
            {QStringLiteral("runtime"), QJsonObject{{QStringLiteral("name"), QStringLiteral("claude")},
                                                    {QStringLiteral("version"), s.launch.version}}},
            {QStringLiteral("conversation"), s.conversation},
            {QStringLiteral("state"), c ? sessionStateName(c->state()) : QStringLiteral("ended")},
            {QStringLiteral("mode"), permissionModeName(mode)},
            {QStringLiteral("modes"), modes},
            {QStringLiteral("model"), c && !c->model().isEmpty() ? c->model() : s.model},
            {QStringLiteral("models"), models},
            {QStringLiteral("models_reported"), c && c->modelsReported()},
            {QStringLiteral("effort"), effort ? QJsonValue(reasoningEffortName(*effort)) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("supported_efforts"), efforts},
            {QStringLiteral("open_approvals"), approvals},
            {QStringLiteral("turn_count"), c ? c->turnCount() : 0},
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
        const bool scratch = p.boolean("scratch").value_or(false);
        const PermissionMode mode = p.mode("mode", PermissionMode::Manual);
        const QString model = p.model("model", false);
        bool effortGiven = false;
        const std::optional<ReasoningEffort> effort = effortParam(p, "effort", &effortGiven);
        const QString trust = p.string("trust", false, 64);
        if (!trust.isEmpty() && trust != QLatin1String("open_restricted") && trust != QLatin1String("trust_project"))
            Params::bad(QStringLiteral("unknown trust decision \"%1\" (expected open_restricted)").arg(trust));

        auto s = std::make_unique<ServerSession>();
        QString directory;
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
        }

        // Exactly the checks `licode -p` and the terminal make (7, 1, 3, 5, 6).
        s->launch = prepareClaudeLaunch(directory, mode, true);
        if (!s->launch.ok())
            throw refusal(LaunchRefused, s->launch.code, s->launch.kind, s->launch.message);
        // Project configuration Claude Code would load: the person decides,
        // as at the terminal's prompt, before anything starts.
        if (!s->launch.sources.isEmpty()) {
            const QJsonObject extra{{QStringLiteral("sources"), sourcesToJson(s->launch.sources)},
                                    {QStringLiteral("trust"), trustJson(s->launch)}};
            if (trust.isEmpty())
                throw refusal(LaunchRefused, ExitTrustUnmet, QStringLiteral("trust_required"),
                              QStringLiteral("This folder has configuration Claude Code would load; choose Open "
                                             "restricted to keep it inactive."),
                              extra);
            if (trust == QLatin1String("trust_project"))
                throw refusal(LaunchRefused, ExitTrustUnmet, QStringLiteral("trust_unavailable"),
                              kTrustProjectUnavailable, extra);
        }

        s->id = QStringLiteral("s%1").arg(m_nextSession++);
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
        createClaude(ref);
        // The client learns the session before any of its events.
        respond(id, QJsonObject{{QStringLiteral("session"), snapshot(ref)}});
        ref.claude->start();
        return std::nullopt;
    }

    void createClaude(ServerSession &s)
    {
        ClaudeRunOptions o;
        o.executable = s.launch.executable;
        o.workingDirectory = s.launch.project.launchDir;
        o.mode = s.mode;
        o.model = s.model;
        o.effort = s.effort;
        o.environment = s.launch.environment.environment;
        s.ended.reset();
        ++s.conversation;
        s.claude = std::make_unique<ClaudeSession>(o);
        ClaudeSession *c = s.claude.get();
        const QString id = s.id;
        auto find = [this, id]() -> ServerSession * {
            auto it = m_sessions.find(id);
            return it == m_sessions.end() ? nullptr : it->second.get();
        };
        connect(c, &ClaudeSession::eventRecorded, this, [this, id](const Event &e) {
            if (e.type == EventType::Raw && !m_developerMode)
                return; // unknown runtime messages: Developer mode only
            QJsonObject ev = e.toJson();
            ev.insert(QStringLiteral("session_id"), id);
            notify(QStringLiteral("session/event"), ev);
        });
        connect(c, &ClaudeSession::ready, this, [this, find] {
            if (ServerSession *s = find()) {
                s->everReady = true;
                publishState(*s);
            }
        });
        connect(c, &ClaudeSession::turnStarted, this, [this, find] {
            if (ServerSession *s = find())
                publishState(*s);
        });
        connect(c, &ClaudeSession::turnFinished, this, [this, find, id](const ClaudeTurnOutcome &o) {
            notify(QStringLiteral("turn/finished"),
                   {{QStringLiteral("session_id"), id},
                    {QStringLiteral("status"), o.status},
                    {QStringLiteral("error_kind"), o.errorKind},
                    {QStringLiteral("error_message"), o.errorMessage},
                    {QStringLiteral("usage"), o.usage},
                    {QStringLiteral("denials"), o.denials}});
            if (ServerSession *s = find())
                publishState(*s);
        });
        connect(c, &ClaudeSession::approvalRequested, this, [this, find, id](const ClaudeApproval &a) {
            notify(QStringLiteral("approval/requested"),
                   {{QStringLiteral("session_id"), id}, {QStringLiteral("approval"), approvalToJson(a)}});
            if (ServerSession *s = find())
                publishState(*s);
        });
        connect(c, &ClaudeSession::approvalClosed, this, [this, find, id](const QString &requestId, const QString &reason) {
            notify(QStringLiteral("approval/closed"), {{QStringLiteral("session_id"), id},
                                                       {QStringLiteral("request_id"), requestId},
                                                       {QStringLiteral("reason"), reason}});
            if (ServerSession *s = find())
                publishState(*s);
        });
        auto changed = [this, find] {
            if (ServerSession *s = find()) {
                if (s->claude) {
                    s->mode = s->claude->mode();
                    s->effort = s->claude->effort();
                }
                publishState(*s);
            }
        };
        connect(c, &ClaudeSession::modelChanged, this, [this, find, changed](const QString &model) {
            if (ServerSession *s = find())
                s->model = model;
            changed();
        });
        connect(c, &ClaudeSession::modeChanged, this, changed);
        connect(c, &ClaudeSession::effortChanged, this, changed);
        connect(c, &ClaudeSession::usageReceived, this, [this, id](const ClaudeUsageReport &r) {
            notify(QStringLiteral("session/usage"),
                   {{QStringLiteral("session_id"), id}, {QStringLiteral("report"), usageReportToJson(r)}});
        });
        connect(c, &ClaudeSession::controlFailed, this, [this, id](const QString &message) {
            notify(QStringLiteral("session/controlFailed"),
                   {{QStringLiteral("session_id"), id}, {QStringLiteral("message"), message}});
        });
        connect(c, &ClaudeSession::ended, this, [this, find, id](int code, const QString &message) {
            ServerSession *s = find();
            if (!s)
                return;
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
                     QJsonArray::fromStringList(s->claude ? s->claude->stderrTail() : QStringList())}});
            publishState(*s);
        });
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
        ServerSession &s = session(p);
        const QString id = s.id;
        stopClaude(s);
        m_sessions.erase(id); // removes a scratch folder with it
        return QJsonObject{{QStringLiteral("closed"), true}};
    }

    void stopClaude(ServerSession &s)
    {
        if (!s.claude)
            return;
        s.claude->disconnect(this);
        s.claude->stop();
        if (s.claude->state() != ClaudeSession::State::Ended) {
            // Let it exit in its own time; the destructor kills it if needed.
            ClaudeSession *raw = s.claude.release();
            connect(raw, &ClaudeSession::ended, raw, &QObject::deleteLater);
            QTimer::singleShot(5000, raw, &QObject::deleteLater);
            m_stopping.insert(raw);
            connect(raw, &QObject::destroyed, this, [this, raw] { m_stopping.remove(raw); });
        } else {
            s.claude.reset();
        }
    }

    // A new conversation in the same session, as /clear in the terminal:
    // the Session diff still compares with the session's start.
    QJsonValue sessionClear(const Params &p)
    {
        ServerSession &s = session(p);
        if (s.claude && s.claude->isTurnActive())
            throw wrongState(QStringLiteral("turn_active"), QStringLiteral("a turn is running; interrupt it first"));
        if (s.claude && s.claude->state() != ClaudeSession::State::Ended) {
            s.mode = s.claude->mode();
            s.effort = s.claude->effort();
        }
        stopClaude(s);
        s.everReady = false;
        createClaude(s);
        notify(QStringLiteral("session/cleared"), {{QStringLiteral("session_id"), s.id},
                                                   {QStringLiteral("conversation"), s.conversation}});
        s.claude->start();
        return QJsonObject{{QStringLiteral("session"), snapshot(s)}};
    }

    QJsonValue sessionEvents(const Params &p)
    {
        ServerSession &s = session(p);
        QJsonArray out;
        if (s.claude) {
            for (const Event &e : s.claude->record().events()) {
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

    ClaudeSession &liveClaude(ServerSession &s)
    {
        if (!s.claude || s.claude->state() == ClaudeSession::State::Ended)
            throw wrongState(QStringLiteral("session_ended"),
                             QStringLiteral("Claude Code has stopped; clear the session to start a new conversation"));
        return *s.claude;
    }

    QJsonValue sessionSetModel(const Params &p)
    {
        ServerSession &s = session(p);
        const QString model = p.model("model", true);
        QString why;
        if (!liveClaude(s).requestModel(model, &why))
            throw wrongState(QStringLiteral("model_unavailable"), why);
        return QJsonObject{{QStringLiteral("requested"), model}};
    }

    QJsonValue sessionSetMode(const Params &p)
    {
        ServerSession &s = session(p);
        const QString name = p.string("mode", true, 64);
        const auto mode = parsePermissionMode(name);
        if (!mode)
            Params::bad(QStringLiteral("unknown permission mode \"%1\"").arg(name));
        // The terminal's /permissions checks, including the Bypass opt-in.
        const QString why = interactiveModeUnavailableReason(*mode, s.launch.config);
        if (!why.isEmpty())
            throw refusal(Refused, *mode == PermissionMode::Bypass ? ExitPermissionFailure : ExitModeUnsupported,
                          QStringLiteral("mode_unavailable"),
                          QStringLiteral("%1 is unavailable: %2").arg(permissionModeTitle(*mode), why));
        if (!s.claude || s.claude->state() == ClaudeSession::State::Ended) {
            s.mode = *mode; // for the next conversation
            publishState(s);
            return QJsonObject{{QStringLiteral("requested"), name}, {QStringLiteral("applies"), QStringLiteral("next_conversation")}};
        }
        QString error;
        if (!s.claude->requestMode(*mode, &error))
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
        if (!liveClaude(s).requestEffort(effort, &why))
            throw wrongState(QStringLiteral("effort_unavailable"), why);
        return QJsonObject{{QStringLiteral("requested"),
                            effort ? QJsonValue(reasoningEffortName(*effort)) : QJsonValue(QJsonValue::Null)}};
    }

    QJsonValue sessionRequestUsage(const Params &p)
    {
        ServerSession &s = session(p);
        QString why;
        if (!liveClaude(s).requestUsage(&why))
            throw wrongState(QStringLiteral("usage_unavailable"), why);
        return QJsonObject{{QStringLiteral("requested"), true}};
    }

    QJsonValue turnStart(const Params &p)
    {
        ServerSession &s = session(p);
        const QString text = p.string("text", true, kMaxPromptChars);
        if (text.trimmed().isEmpty())
            Params::bad(QStringLiteral("\"text\" is empty"));
        ClaudeSession &c = liveClaude(s);
        if (c.state() != ClaudeSession::State::Idle)
            throw wrongState(QStringLiteral("not_idle"),
                             QStringLiteral("Claude Code is %1; send the prompt when it is idle")
                                 .arg(sessionStateName(c.state())));
        if (!c.sendPrompt(text))
            throw wrongState(QStringLiteral("not_idle"), QStringLiteral("the prompt was not accepted"));
        return QJsonObject{{QStringLiteral("turn"), c.turnCount()}};
    }

    QJsonValue turnInterrupt(const Params &p)
    {
        ServerSession &s = session(p);
        ClaudeSession &c = liveClaude(s);
        if (!c.isTurnActive())
            throw wrongState(QStringLiteral("no_turn"), QStringLiteral("no turn is running"));
        c.interrupt();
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
        if (!s.claude)
            throw wrongState(QStringLiteral("approval_closed"), QStringLiteral("the request is no longer open"));
        std::optional<ClaudeApproval> open;
        for (const ClaudeApproval &a : s.claude->openApprovals()) {
            if (a.requestId == requestId)
                open = a;
        }
        // A late answer is never sent: the request was answered, cancelled
        // or its turn ended.
        if (!open)
            throw wrongState(QStringLiteral("approval_closed"), QStringLiteral("the request is no longer open"));
        const ApprovalOption *option = findApprovalOption(approvalOptions(*open), *choice, mode);
        if (!option)
            Params::bad(QStringLiteral("\"%1\" is not one of the answers this request offers").arg(decisionName));
        // A mode switch must still be allowed with this configuration.
        if (*choice == ApprovalChoice::AllowAndSwitchMode) {
            const QString why = interactiveModeUnavailableReason(mode, s.launch.config);
            if (!why.isEmpty())
                throw refusal(Refused, ExitModeUnsupported, QStringLiteral("mode_unavailable"), why);
        }
        s.claude->answer(requestId, option->choice, option->mode);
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
        in.sources = s.scratch ? QList<ProjectSource>() : inspectClaudeSources(s.launch.project);
        in.home = runtimeHome(s);
        in.scratch = bool(s.scratch);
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
             QJsonObject{{QStringLiteral("runtime"), QJsonObject{{QStringLiteral("name"), QStringLiteral("claude")},
                                                                 {QStringLiteral("title"), QStringLiteral("Claude Code")},
                                                                 {QStringLiteral("version"), s.launch.version}}},
                         // Environment profiles arrive with a later milestone.
                         {QStringLiteral("profile"), QJsonValue::Null},
                         {QStringLiteral("launch"), QStringLiteral("restricted")},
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
        // Stop every runtime: close its stdin, wait briefly, then kill.
        QList<ClaudeSession *> running;
        for (auto &[id, s] : m_sessions) {
            if (s->claude && s->claude->state() != ClaudeSession::State::Ended) {
                s->claude->disconnect(this);
                running << s->claude.get();
            }
        }
        running += QList<ClaudeSession *>(m_stopping.begin(), m_stopping.end());
        if (!running.isEmpty()) {
            QEventLoop wait;
            int left = int(running.size());
            for (ClaudeSession *c : running) {
                connect(c, &ClaudeSession::ended, &wait, [&left, &wait] {
                    if (--left <= 0)
                        wait.quit();
                });
            }
            QTimer::singleShot(3000, &wait, &QEventLoop::quit);
            for (ClaudeSession *c : running)
                c->stop();
            bool any = false;
            for (ClaudeSession *c : running)
                any |= c->state() != ClaudeSession::State::Ended;
            if (any)
                wait.exec();
        }
        m_sessions.clear(); // kills what is left and removes scratch folders
        m_loop.quit();
    }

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
    int m_nextChat = 0;
    std::map<QString, std::unique_ptr<ServerSession>> m_sessions;
    QSet<ClaudeSession *> m_stopping;
};

} // namespace

int runAppServer(const Request &)
{
    AppServer server;
    return server.run();
}

} // namespace licode::cli
