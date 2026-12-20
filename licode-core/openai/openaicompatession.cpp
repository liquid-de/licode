// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "openai/openaicompatession.h"

#include "exitcode.h"
#include "openai/geminiusagetracker.h"
#include "skillsstore.h"

#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <utility>

namespace licode {

namespace {

constexpr int kMaxToolRoundsPerTurn = 25;
// Identical consecutive tool-call steps allowed before the turn is stopped
// (the first repeat gets a warning, the next one ends the turn).
constexpr int kMaxIdenticalToolRepeats = 2;
// A local model's turn stops once a step used this share of num_ctx: beyond it
// the backend silently drops the start of the conversation (system prompt and task).
constexpr int kContextFullPercent = 80;

QString describeToolCall(const QString &tool, const QJsonObject &args, bool outsideWorkspace)
{
    QString desc;
    if (tool == QLatin1String("run_command")) {
        desc = QStringLiteral("Run command: %1").arg(args.value(QStringLiteral("command")).toString());
    } else if (tool == QLatin1String("write_file")) {
        desc = QStringLiteral("Write file: %1").arg(args.value(QStringLiteral("path")).toString());
    } else if (tool == QLatin1String("edit_file")) {
        desc = QStringLiteral("Edit file: %1").arg(args.value(QStringLiteral("path")).toString());
    } else if (tool == QLatin1String("read_file")) {
        desc = QStringLiteral("Read file: %1").arg(args.value(QStringLiteral("path")).toString());
    } else if (tool == QLatin1String("list_files")) {
        desc = QStringLiteral("List files: %1").arg(args.value(QStringLiteral("path")).toString(QStringLiteral(".")));
    } else if (tool == QLatin1String("search_files")) {
        desc = QStringLiteral("Search files for \"%1\"").arg(args.value(QStringLiteral("query")).toString());
    } else {
        desc = QStringLiteral("Run tool %1").arg(tool);
    }
    if (outsideWorkspace)
        desc += QStringLiteral(" (outside workspace)");
    return Redactor::redact(desc);
}

QList<ModelInfo> defaultGeminiModels()
{
    return {
        {QStringLiteral("gemini-2.5-pro"), QStringLiteral("gemini-2.5-pro"),
         QStringLiteral("Gemini 2.5 Pro"), QStringLiteral("High-reasoning Gemini model"), false, false, {}, false},
        {QStringLiteral("gemini-2.5-flash"), QStringLiteral("gemini-2.5-flash"),
         QStringLiteral("Gemini 2.5 Flash"), QStringLiteral("Fast, capable multimodal coding model"), true, false, {}, false},
        {QStringLiteral("gemini-2.0-flash"), QStringLiteral("gemini-2.0-flash"),
         QStringLiteral("Gemini 2.0 Flash"), QStringLiteral("Lightweight Gemini Flash model"), false, false, {}, true},
    };
}

struct GeminiVersion {
    int major = -1;
    int minor = -1;

    bool valid() const { return major >= 0; }
    bool operator==(const GeminiVersion &o) const { return major == o.major && minor == o.minor; }
    bool operator>(const GeminiVersion &o) const
    {
        if (major != o.major)
            return major > o.major;
        return minor > o.minor;
    }
};

bool isDroppedGeminiModelId(const QString &lowerId)
{
    static const QStringList kDroppedKeywords = {
        QStringLiteral("embedding"),
        QStringLiteral("imagen"),
        QStringLiteral("veo"),
        QStringLiteral("tts"),
        QStringLiteral("audio"),
        QStringLiteral("live"),
        QStringLiteral("image"),
        QStringLiteral("robotics"),
        QStringLiteral("computer-use"),
        QStringLiteral("deep-research"),
        QStringLiteral("aqa"),
        QStringLiteral("bisection"),
        QStringLiteral("customtools"),
        QStringLiteral("learnlm"),
        QStringLiteral("transcribe"),
        QStringLiteral("translate"),
        QStringLiteral("lyria"),
        QStringLiteral("genie"),
        QStringLiteral("banana"),
    };
    for (const QString &kw : kDroppedKeywords) {
        if (lowerId.contains(kw))
            return true;
    }
    return false;
}

int geminiTierRank(const QString &tier)
{
    if (tier == QLatin1String("pro"))
        return 0;
    if (tier == QLatin1String("flash"))
        return 1;
    if (tier == QLatin1String("flash-lite"))
        return 2;
    return 3;
}

QString formatGeminiDisplayName(const QString &id, const QString &rawDisplay)
{
    if (!rawDisplay.trimmed().isEmpty() && rawDisplay.trimmed().compare(id, Qt::CaseInsensitive) != 0)
        return rawDisplay.trimmed();

    static const QRegularExpression kSizeToken(QStringLiteral("^\\d+(?:\\.\\d+)?[bm]$"),
                                               QRegularExpression::CaseInsensitiveOption);
    const QStringList parts = id.split(QLatin1Char('-'), Qt::SkipEmptyParts);
    QStringList out;
    out.reserve(parts.size());
    for (int i = 0; i < parts.size(); ++i) {
        const QString &p = parts.at(i);
        const QString lower = p.toLower();
        if (lower == QLatin1String("lite") && !out.isEmpty() && out.last() == QLatin1String("Flash")) {
            out.last() = QStringLiteral("Flash-Lite");
            continue;
        }
        if (lower == QLatin1String("it") || kSizeToken.match(p).hasMatch()) {
            out.append(p.toUpper());
        } else if (!p.isEmpty() && p.at(0).isLetter()) {
            out.append(p.at(0).toUpper() + p.mid(1));
        } else {
            out.append(p);
        }
    }
    return out.isEmpty() ? id : out.join(QLatin1Char(' '));
}

QString flagshipGeminiDescription(const QString &tier, bool preview)
{
    if (tier == QLatin1String("pro"))
        return preview ? QStringLiteral("Next-gen high-reasoning preview") : QStringLiteral("High-reasoning Gemini model");
    if (tier == QLatin1String("flash"))
        return preview ? QStringLiteral("Next-gen fast coding preview") : QStringLiteral("Fast, capable multimodal coding model");
    if (tier == QLatin1String("flash-lite"))
        return preview ? QStringLiteral("Next-gen lightweight preview") : QStringLiteral("Lightweight, low-latency Gemini model");
    return {};
}

GeminiVersion extractLeadingVersion(const QString &lowerId)
{
    static const QRegularExpression kVer(QStringLiteral("(?:^|-)(\\d+)(?:\\.(\\d+))?(?:-|$)"));
    const QRegularExpressionMatch m = kVer.match(lowerId);
    if (!m.hasMatch())
        return {};
    return {m.captured(1).toInt(), m.captured(2).isEmpty() ? 0 : m.captured(2).toInt()};
}

} // namespace

QList<ModelInfo> classifyGeminiModels(const QList<OpenAIModelEntry> &entries,
                                      const QUrl &baseUrl,
                                      const QString &configuredDefault)
{
    const QString defaultId = configuredDefault.trimmed();
    const bool isGoogleApi = baseUrl.isEmpty()
        || baseUrl.host().compare(QLatin1String("generativelanguage.googleapis.com"), Qt::CaseInsensitive) == 0;

    QList<OpenAIModelEntry> deduped;
    deduped.reserve(entries.size());
    QSet<QString> seen;
    for (const OpenAIModelEntry &e : entries) {
        const QString id = e.id.trimmed();
        if (id.isEmpty() || seen.contains(id))
            continue;
        seen.insert(id);
        deduped.append({id, e.displayName.trimmed()});
    }

    if (!isGoogleApi) {
        QList<ModelInfo> out;
        out.reserve(deduped.size());
        for (const OpenAIModelEntry &e : deduped) {
            ModelInfo info;
            info.value = e.id;
            info.resolvedModel = e.id;
            info.displayName = e.displayName.isEmpty() ? e.id : e.displayName;
            info.isDefault = !defaultId.isEmpty() && e.id == defaultId;
            out.append(info);
        }
        return out;
    }

    struct Candidate {
        OpenAIModelEntry entry;
        QString lowerId;
        bool canonical = false;
        GeminiVersion version;
        QString tier;
        bool preview = false;
        bool legacy = true;
    };

    static const QRegularExpression kCanonical(
        QStringLiteral("^gemini-(\\d+)(?:\\.(\\d+))?-([a-z]+(?:-[a-z]+)*?)(?:-(preview))?$"));
    // Alias/experimental suffixes are never a versioned flagship.
    static const QRegularExpression kNonFlagshipFamily(
        QStringLiteral("(?:^|-)(?:exp|experimental|latest|it|thinking)(?:-|$)"));

    QList<Candidate> candidates;
    candidates.reserve(deduped.size());
    QMap<QString, GeminiVersion> maxStable;
    QMap<QString, GeminiVersion> maxPreview;

    for (const OpenAIModelEntry &e : deduped) {
        const QString lower = e.id.toLower();
        if (isDroppedGeminiModelId(lower))
            continue;

        Candidate c;
        c.entry = e;
        c.lowerId = lower;
        const QRegularExpressionMatch m = kCanonical.match(lower);
        // "tier" is the model family: whatever follows the version (pro, flash, flash-lite,
        // or any future codename). The newest version per family is the current one.
        if (m.hasMatch() && !kNonFlagshipFamily.match(m.captured(3)).hasMatch()) {
            c.canonical = true;
            c.version = {m.captured(1).toInt(), m.captured(2).isEmpty() ? 0 : m.captured(2).toInt()};
            c.tier = m.captured(3);
            c.preview = !m.captured(4).isEmpty();
            auto &bucket = c.preview ? maxPreview[c.tier] : maxStable[c.tier];
            if (!bucket.valid() || c.version > bucket)
                bucket = c.version;
        } else {
            c.version = extractLeadingVersion(lower);
        }
        candidates.append(c);
    }

    int flagshipCount = 0;
    for (Candidate &c : candidates) {
        if (!c.canonical)
            continue;
        const GeminiVersion stableTop = maxStable.value(c.tier);
        const GeminiVersion previewTop = maxPreview.value(c.tier);
        if (!c.preview && stableTop.valid() && c.version == stableTop) {
            c.legacy = false;
            ++flagshipCount;
        } else if (c.preview && previewTop.valid() && c.version == previewTop
                   && (!stableTop.valid() || c.version > stableTop)) {
            c.legacy = false;
            ++flagshipCount;
        }
    }

    // Safety fallback if Google changes model naming completely: keep gemini-* non-legacy.
    if (flagshipCount == 0) {
        for (Candidate &c : candidates) {
            if (c.lowerId.startsWith(QLatin1String("gemini-"))) {
                c.legacy = false;
                ++flagshipCount;
            }
        }
    }

    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
        if (a.legacy != b.legacy)
            return !a.legacy;
        if (!a.legacy) {
            if (!(a.version == b.version))
                return a.version > b.version;
            const int ra = geminiTierRank(a.tier);
            const int rb = geminiTierRank(b.tier);
            if (ra != rb)
                return ra < rb;
            if (a.preview != b.preview)
                return !a.preview;
            return a.lowerId < b.lowerId;
        }
        const bool aGem = a.lowerId.startsWith(QLatin1String("gemini-"));
        const bool bGem = b.lowerId.startsWith(QLatin1String("gemini-"));
        if (aGem != bGem)
            return aGem;
        if (!(a.version == b.version))
            return a.version > b.version;
        return a.lowerId < b.lowerId;
    });

    QList<ModelInfo> models;
    models.reserve(candidates.size());
    bool anyDefault = false;
    for (const Candidate &c : candidates) {
        ModelInfo info;
        info.value = c.entry.id;
        info.resolvedModel = c.entry.id;
        info.displayName = formatGeminiDisplayName(c.entry.id, c.entry.displayName);
        if (!c.legacy && c.canonical)
            info.description = flagshipGeminiDescription(c.tier, c.preview);
        info.legacy = c.legacy;
        if (!defaultId.isEmpty() && c.entry.id == defaultId) {
            info.isDefault = true;
            anyDefault = true;
        }
        models.append(info);
    }

    if (!anyDefault && !models.isEmpty()) {
        for (ModelInfo &m : models) {
            if (m.value == QLatin1String("gemini-2.5-flash")) {
                m.isDefault = true;
                anyDefault = true;
                break;
            }
        }
    }
    if (!anyDefault && !models.isEmpty()) {
        for (int i = 0; i < candidates.size(); ++i) {
            if (!candidates.at(i).legacy && candidates.at(i).tier == QLatin1String("flash")) {
                models[i].isDefault = true;
                anyDefault = true;
                break;
            }
        }
    }
    if (!anyDefault && !models.isEmpty())
        models[0].isDefault = true;

    return models;
}

qint64 usedContextTokens(const QJsonObject &usage)
{
    const auto count = [&usage](const char *openAiKey, const char *ollamaKey) {
        const QJsonValue v = usage.value(QLatin1StringView(openAiKey));
        return v.isDouble() ? v.toInteger(0) : usage.value(QLatin1StringView(ollamaKey)).toInteger(0);
    };
    return count("prompt_tokens", "prompt_eval_count") + count("completion_tokens", "eval_count");
}

OpenAICompatOptions openAICompatOptionsFromLaunch(const RuntimeLaunch &launch, PermissionMode mode,
                                                  const QString &model, const QString &systemPrompt,
                                                  bool headless)
{
    OpenAICompatOptions o;
    o.runtime = launch.runtime;
    o.allowBypassPermissions = launch.config.allowBypassPermissions;
    o.headless = headless;
    o.workingDirectory = launch.project.launchDir;
    o.mode = mode;
    o.model = model;
    o.systemPrompt = systemPrompt;
    o.localBackend = launch.config.localBackend;
    o.localModelParams = launch.config.localModelParams;
    o.ollamaUrl = QUrl(launch.config.ollamaUrl, QUrl::StrictMode);
    o.openWebUiUrl = QUrl(launch.config.openWebUiUrl, QUrl::StrictMode);
    o.openWebUiApiKey = launch.config.openWebUiApiKey;
    o.openTerminalPath = !launch.openTerminalExecutable.isEmpty() ? launch.openTerminalExecutable
                                                                  : launch.config.openTerminalPath;
    o.openTerminalUrl = launch.config.openTerminalUrl;
    o.openTerminalApiKey = launch.config.openTerminalApiKey;
    o.environment = launch.environment.environment;

    if (launch.runtime == Runtime::Gemini) {
        o.baseUrl = QUrl(launch.config.geminiBaseUrl, QUrl::StrictMode);
        o.apiKey = effectiveGeminiApiKey(launch.config);
        if (o.model.isEmpty())
            o.model = launch.config.geminiDefaultModel;
    } else if (launch.config.localBackend == QLatin1String("open-webui")) {
        o.baseUrl = OpenAICompatClient::endpointUrl(o.openWebUiUrl, QStringLiteral("/api"));
        o.apiKey = launch.config.openWebUiApiKey;
    } else {
        o.baseUrl = OpenAICompatClient::endpointUrl(o.ollamaUrl, QStringLiteral("/v1"));
    }
    return o;
}

OpenAICompatSession::OpenAICompatSession(const OpenAICompatOptions &options, QObject *parent)
    : AgentSession(parent)
    , m_options(options)
    , m_client(this)
    , m_ollama(this)
    , m_executor(OpenTerminalOptions{
          options.workingDirectory,
          options.openTerminalPath,
          options.openTerminalUrl,
          options.openTerminalApiKey,
          options.environment,
      }, this)
    , m_mode(options.mode)
    , m_allowBypass(options.allowBypassPermissions)
    , m_model(options.model.trimmed())
    , m_sessionId(options.savedSessionId.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : options.savedSessionId)
{
    m_ollama.configure(options.localBackend, options.ollamaUrl, options.openWebUiUrl, options.openWebUiApiKey);

    connect(&m_sideClient, &OpenAICompatClient::chatFinished, this,
            [this](const QString &, const QString &fullText, const QList<OpenAIToolCall> &) {
                const QString id = std::exchange(m_sideId, QString());
                if (id.isEmpty())
                    return;
                const QString answer = Redactor::redact(fullText).trimmed();
                if (answer.isEmpty())
                    Q_EMIT sideQuestionFailed(id, QStringLiteral("The model gave no answer"));
                else
                    Q_EMIT sideQuestionAnswered(id, answer);
            });
    connect(&m_sideClient, &OpenAICompatClient::chatFailed, this,
            [this](const QString &, const QString &message, int) {
                const QString id = std::exchange(m_sideId, QString());
                if (!id.isEmpty())
                    Q_EMIT sideQuestionFailed(id, Redactor::redact(message).left(500));
            });

    connect(&m_client, &OpenAICompatClient::textDelta, this, [this](const QString &delta) {
        if (m_state != State::Busy || m_compacting)
            return;
        const QString safe = m_streamRedactor.push(delta);
        if (!safe.isEmpty())
            recordEvent(EventType::TextDelta, {{QStringLiteral("text"), safe}});
    });

    connect(&m_client, &OpenAICompatClient::usageReceived, this, [this](const QJsonObject &usage) {
        m_turnUsage = usage;
        m_stepUsage = usage;
        recordEvent(EventType::Usage, {{QStringLiteral("usage"), usage}});
    });

    connect(&m_client, &OpenAICompatClient::rateLimitObserved, this,
            [this](int httpStatus, const QMap<QString, QString> &headers) {
                if (m_options.runtime != Runtime::Gemini)
                    return;
                GeminiUsageTracker::instance().recordRateLimitHeaders(m_model, httpStatus, headers);
            });

    connect(&m_client, &OpenAICompatClient::chatFinished, this,
            [this](const QString &, const QString &fullText, const QList<OpenAIToolCall> &toolCalls) {
                if (m_state != State::Busy)
                    return;

                if (m_options.runtime == Runtime::Gemini) {
                    const qint64 promptTokens = m_stepUsage.value(QStringLiteral("prompt_tokens")).toInteger(0);
                    const qint64 completionTokens = m_stepUsage.value(QStringLiteral("completion_tokens")).toInteger(0);
                    GeminiUsageTracker::instance().recordRequest(m_model, promptTokens, completionTokens);
                    Q_EMIT usageReceived(GeminiUsageTracker::instance().buildReport(m_model, !m_options.apiKey.isEmpty()));
                }

                const QString tail = m_streamRedactor.finish();
                if (!m_compacting && !tail.isEmpty())
                    recordEvent(EventType::TextDelta, {{QStringLiteral("text"), tail}});

                const QString safeText = Redactor::redact(fullText);

                if (m_compacting) {
                    m_compacting = false;
                    m_messages = QJsonArray{};
                    if (!safeText.isEmpty()) {
                        const QString summary = QStringLiteral("Previous conversation summary:\n") + safeText;
                        m_messages.append(QJsonObject{
                            {QStringLiteral("role"), QStringLiteral("assistant")},
                            {QStringLiteral("content"), summary},
                        });
                    }
                    recordEvent(EventType::Compaction, {{QStringLiteral("trigger"), QStringLiteral("manual")}});
                    if (!safeText.isEmpty())
                        recordEvent(EventType::Text, {{QStringLiteral("text"), safeText}});
                    finishTurn(QStringLiteral("success"), safeText);
                    return;
                }

                if (!safeText.isEmpty())
                    recordEvent(EventType::Text, {{QStringLiteral("text"), safeText},
                                                  {QStringLiteral("streamed"), true}});

                // Append assistant turn to conversation history.
                QJsonObject assistantMsg{{QStringLiteral("role"), QStringLiteral("assistant")}};
                if (!fullText.isEmpty())
                    assistantMsg.insert(QStringLiteral("content"), fullText);
                else
                    assistantMsg.insert(QStringLiteral("content"), QJsonValue::Null);

                if (!toolCalls.isEmpty()) {
                    QJsonArray tcArr;
                    for (const OpenAIToolCall &tc : toolCalls) {
                        QJsonObject call{
                            {QStringLiteral("id"), tc.id},
                            {QStringLiteral("type"), QStringLiteral("function")},
                            {QStringLiteral("function"), QJsonObject{
                                 {QStringLiteral("name"), tc.name},
                                 {QStringLiteral("arguments"), tc.arguments.isEmpty() ? QStringLiteral("{}") : tc.arguments},
                             }},
                        };
                        if (!tc.extraContent.isEmpty())
                            call.insert(QStringLiteral("extra_content"), tc.extraContent);
                        tcArr.append(call);
                    }
                    assistantMsg.insert(QStringLiteral("tool_calls"), tcArr);
                }
                m_messages.append(assistantMsg);

                if (toolCalls.isEmpty()) {
                    finishTurn(QStringLiteral("success"), safeText);
                    return;
                }

                m_pendingTools.clear();
                QString signature;
                for (const OpenAIToolCall &tc : toolCalls) {
                    PendingTool pt;
                    pt.call = tc;
                    const QJsonDocument argsDoc = QJsonDocument::fromJson(tc.arguments.toUtf8());
                    if (argsDoc.isObject())
                        pt.parsedArgs = argsDoc.object();
                    m_pendingTools.append(pt);
                    // Parsed and re-serialised so key order and whitespace do not matter.
                    signature += tc.name + QLatin1Char('\n')
                        + (argsDoc.isObject() ? QString::fromUtf8(QJsonDocument(pt.parsedArgs).toJson(QJsonDocument::Compact))
                                              : tc.arguments)
                        + QLatin1Char('\n');
                }
                if (signature == m_lastToolSignature) {
                    ++m_toolRepeats;
                } else {
                    m_lastToolSignature = signature;
                    m_toolRepeats = 0;
                }
                if (m_toolRepeats >= kMaxIdenticalToolRepeats) {
                    // Every call needs a result, or the next request is invalid.
                    for (const PendingTool &pt : std::as_const(m_pendingTools)) {
                        m_messages.append(QJsonObject{
                            {QStringLiteral("role"), QStringLiteral("tool")},
                            {QStringLiteral("tool_call_id"), pt.call.id},
                            {QStringLiteral("content"), QStringLiteral("Not run: identical to the previous calls.")},
                        });
                    }
                    finishTurn(QStringLiteral("error"), safeText, QStringLiteral("repeated_tool_call"),
                               QStringLiteral("Stopped: the model repeated the same tool call %1 times in a row")
                                   .arg(m_toolRepeats + 1));
                    return;
                }
                if (const int limit = contextLimit(); limit > 0) {
                    const qint64 used = usedContextTokens(m_stepUsage);
                    if (used * 100 >= qint64(limit) * kContextFullPercent) {
                        for (const PendingTool &pt : std::as_const(m_pendingTools)) {
                            m_messages.append(QJsonObject{
                                {QStringLiteral("role"), QStringLiteral("tool")},
                                {QStringLiteral("tool_call_id"), pt.call.id},
                                {QStringLiteral("content"), QStringLiteral("Not run: the context window is nearly full.")},
                            });
                        }
                        finishTurn(QStringLiteral("error"), safeText, QStringLiteral("context_full"),
                                   QStringLiteral("Stopped: %1 of %2 context tokens used").arg(used).arg(limit));
                        return;
                    }
                }
                m_repeatNudgePending = m_toolRepeats > 0;
                m_toolIndex = 0;
                processNextTool();
            });

    connect(&m_client, &OpenAICompatClient::chatFailed, this,
            [this](const QString &errorKind, const QString &message, int) {
                if (m_state != State::Busy)
                    return;
                m_streamRedactor.finish();

                if (errorKind == QLatin1String("tools_unsupported") && !m_toolsDisabled && !m_retriedWithoutTools && !m_compacting) {
                    m_toolsDisabled = true;
                    m_retriedWithoutTools = true;
                    recordEvent(EventType::Text,
                                {{QStringLiteral("text"),
                                  QStringLiteral("Note: this model does not support tool calling; continuing in chat-only mode.")}});
                    startModelStep();
                    return;
                }

                m_compacting = false;
                if (m_options.runtime == Runtime::Gemini)
                    Q_EMIT usageReceived(GeminiUsageTracker::instance().buildReport(m_model, !m_options.apiKey.isEmpty()));
                recordEvent(EventType::Error, {{QStringLiteral("kind"), errorKind}, {QStringLiteral("message"), message}});
                finishTurn(QStringLiteral("error"), {}, errorKind, message);
            });

    connect(&m_executor, &OpenTerminalExecutor::toolFinished, this,
            [this](const QString &callId, bool ok, const QString &output) {
                if (m_state != State::Busy || m_toolIndex >= m_pendingTools.size())
                    return;
                const PendingTool &cur = m_pendingTools.at(m_toolIndex);
                if (cur.call.id != callId)
                    return;
                appendToolResultAndContinue(callId, cur.call.name, ok, output);
            });
}

OpenAICompatSession::~OpenAICompatSession()
{
    m_client.abort();
    m_executor.stop();
}

QString OpenAICompatSession::runtimeVersion() const
{
    if (m_options.runtime == Runtime::Gemini)
        return QStringLiteral("openai-compat");
    return m_options.localBackend;
}

QList<Approval> OpenAICompatSession::openApprovals() const
{
    if (m_openApproval)
        return {*m_openApproval};
    return {};
}

void OpenAICompatSession::recordEvent(EventType type, QJsonObject data)
{
    appendEvent(type, std::move(data));
}

void OpenAICompatSession::start()
{
    if (m_state != State::NotStarted)
        return;
    m_state = State::Starting;

    if (m_options.runtime == Runtime::Local && m_options.localBackend == QLatin1String("ollama")) {
        m_ollama.listInstalled([this](bool reachable, const QList<LocalModelInfo> &installed, const QString &error) {
            if (m_state != State::Starting)
                return;
            if (!reachable) {
                failStartup(QStringLiteral("Cannot connect to Ollama at %1: %2")
                                .arg(m_options.ollamaUrl.toString(), error));
                return;
            }
            QList<ModelInfo> models;
            for (const LocalModelInfo &m : installed) {
                ModelInfo info;
                info.value = m.name;
                info.resolvedModel = m.name;
                info.displayName = m.name;
                QStringList desc;
                if (!m.parameterSize.isEmpty())
                    desc << m.parameterSize;
                if (!m.quantization.isEmpty())
                    desc << m.quantization;
                info.description = desc.join(QStringLiteral(" · "));
                info.isDefault = models.isEmpty();
                models.append(info);
            }
            if (models.isEmpty() && m_model.isEmpty()) {
                failStartup(QStringLiteral("No local models installed in Ollama. Install one in Settings -> Models or run `ollama pull qwen2.5-coder:7b`."));
                return;
            }
            finishStartup(models);
        });
        return;
    }

    // Gemini or Open WebUI: list models via OpenAI-compatible GET /models.
    connect(&m_client, &OpenAICompatClient::modelsListed, this, [this](const QList<OpenAIModelEntry> &entries) {
        if (m_state != State::Starting)
            return;
        QList<ModelInfo> models;
        if (m_options.runtime == Runtime::Gemini) {
            models = classifyGeminiModels(entries, m_options.baseUrl, m_model);
            if (models.isEmpty())
                models = defaultGeminiModels();
        } else {
            for (const OpenAIModelEntry &e : entries) {
                ModelInfo info;
                info.value = e.id;
                info.resolvedModel = e.id;
                info.displayName = e.displayName;
                models.append(info);
            }
        }
        finishStartup(models);
    }, Qt::SingleShotConnection);

    connect(&m_client, &OpenAICompatClient::modelsListFailed, this, [this](const QString &error) {
        if (m_state != State::Starting)
            return;
        failStartup(QStringLiteral("Cannot connect to %1 at %2: %3")
                        .arg(runtimeTitle(m_options.runtime), m_options.baseUrl.toString(), error));
    }, Qt::SingleShotConnection);

    m_client.listModels(m_options.baseUrl, m_options.apiKey);
}

void OpenAICompatSession::finishStartup(const QList<ModelInfo> &models)
{
    m_models = models;
    m_modelsReported = true;
    if (m_model.isEmpty()) {
        for (const ModelInfo &m : m_models) {
            if (m.isDefault) {
                m_model = m.value;
                break;
            }
        }
        if (m_model.isEmpty() && !m_models.isEmpty())
            m_model = m_models.first().value;
        if (m_model.isEmpty() && m_options.runtime == Runtime::Gemini)
            m_model = QStringLiteral("gemini-2.5-flash");
    }

    m_state = State::Idle;
    recordEvent(EventType::SessionStarted, {
        {QStringLiteral("runtime"), runtimeName(m_options.runtime)},
        {QStringLiteral("model"), m_model},
        {QStringLiteral("permission_mode"), permissionModeName(m_mode)},
        {QStringLiteral("runtime_session_id"), m_sessionId},
    });
    Q_EMIT ready();
}

void OpenAICompatSession::failStartup(const QString &error)
{
    m_state = State::Ended;
    const QString safe = Redactor::redact(error);
    recordEvent(EventType::Error, {{QStringLiteral("kind"), QStringLiteral("backend_unavailable")},
                                   {QStringLiteral("message"), safe}});
    recordEvent(EventType::RuntimeExited, {{QStringLiteral("exit_code"), int(ExitBackendUnavailable)},
                                           {QStringLiteral("message"), safe}});
    Q_EMIT ended(ExitBackendUnavailable, safe);
}

bool OpenAICompatSession::rewindToTurn(int turn, QString *error)
{
    if (m_state != State::Idle || !m_rewindPoints.contains(turn)) {
        if (error)
            *error = QStringLiteral("No message history for that turn");
        return false;
    }
    const qsizetype size = m_rewindPoints.value(turn).toInteger();
    while (m_messages.size() > size)
        m_messages.removeLast();
    completeRewind(turn);
    return true;
}

bool OpenAICompatSession::sendPrompt(const QString &text, const QList<PromptAttachment> &attachments)
{
    if (m_state != State::Idle)
        return false;

    ++m_turns;
    m_rewindPoints.insert(m_turns, m_messages.size());
    m_state = State::Busy;
    m_turnUsage = QJsonObject{};
    m_stepUsage = QJsonObject{};
    m_turnDenials = 0;
    m_toolRounds = 0;
    m_lastToolSignature.clear();
    m_toolRepeats = 0;
    m_repeatNudgePending = false;
    m_retriedWithoutTools = false;
    m_compacting = false;

    QJsonObject evData{{QStringLiteral("turn"), m_turns}, {QStringLiteral("text"), Redactor::redact(text)}};
    if (!attachments.isEmpty())
        evData.insert(QStringLiteral("attachments"), attachmentSummaries(attachments));
    recordEvent(EventType::TurnStarted, evData);
    Q_EMIT turnStarted();

    // Build user message (supporting both text and image attachments).
    QString combinedText = text;
    bool hasImages = false;
    for (const PromptAttachment &a : attachments) {
        if (a.kind == PromptAttachment::Kind::Text) {
            if (!combinedText.isEmpty())
                combinedText += QStringLiteral("\n\n");
            combinedText += attachmentText(a);
        } else {
            hasImages = true;
        }
    }

    if (hasImages) {
        QJsonArray parts;
        if (!combinedText.isEmpty())
            parts.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                     {QStringLiteral("text"), combinedText}});
        for (const PromptAttachment &a : attachments) {
            if (a.kind == PromptAttachment::Kind::Image) {
                const QString uri = QStringLiteral("data:%1;base64,%2").arg(a.mediaType, a.data);
                parts.append(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("image_url")},
                    {QStringLiteral("image_url"), QJsonObject{{QStringLiteral("url"), uri}}},
                });
            }
        }
        m_messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                      {QStringLiteral("content"), parts}});
    } else {
        m_messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                      {QStringLiteral("content"), combinedText}});
    }

    startModelStep();
    return true;
}

bool OpenAICompatSession::requestCompact(QString *error)
{
    if (m_state != State::Idle) {
        if (error)
            *error = QStringLiteral("cannot compact while a turn is running");
        return false;
    }
    if (m_messages.size() < 4) {
        if (error)
            *error = QStringLiteral("conversation is too short to compact");
        return false;
    }

    ++m_turns;
    m_state = State::Busy;
    m_turnUsage = QJsonObject{};
    m_stepUsage = QJsonObject{};
    m_turnDenials = 0;
    m_toolRounds = 0;
    m_lastToolSignature.clear();
    m_toolRepeats = 0;
    m_repeatNudgePending = false;
    m_compacting = true;
    recordEvent(EventType::TurnStarted, {{QStringLiteral("turn"), m_turns}, {QStringLiteral("text"), QStringLiteral("/compact")}});
    Q_EMIT turnStarted();

    QJsonArray reqMessages = buildRequestMessages();
    reqMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"),
         QStringLiteral("Summarize the conversation so far into a concise handoff covering decisions, modified files, and remaining tasks.")},
    });

    OpenAIChatRequest req;
    req.baseUrl = m_options.baseUrl;
    req.apiKey = m_options.apiKey;
    req.model = m_model;
    req.extraBody = requestParams();
    req.messages = reqMessages;
    req.stream = true;
    m_client.sendChatCompletion(req);
    return true;
}

QJsonArray OpenAICompatSession::buildRequestMessages() const
{
    QJsonArray out;
    QString sys = m_options.systemPrompt.trimmed();
    if (!m_toolsDisabled) {
        const QString toolNote = QStringLiteral(
            "You are a coding assistant working in %1. Use the provided tools to inspect and edit files or run commands when needed.")
                                     .arg(m_executor.workingDirectory());
        sys = sys.isEmpty() ? toolNote : (sys + QStringLiteral("\n\n") + toolNote);
    }
    if (m_mode == PermissionMode::Plan) {
        sys += QStringLiteral("\n\nYou are currently in Plan mode. Only read-only inspection tools are permitted; do not attempt to modify files or run commands.");
    }
    const QString skillsBlock = m_options.worker ? QString() : formatEnabledSkillsForSystemPrompt(listSkills());
    if (!skillsBlock.isEmpty()) {
        sys = sys.isEmpty() ? skillsBlock : (sys + QStringLiteral("\n\n") + skillsBlock);
    }
    if (!sys.isEmpty()) {
        out.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                               {QStringLiteral("content"), sys}});
    }
    for (const QJsonValue &v : m_messages)
        out.append(v);
    return out;
}

QJsonArray sideQuestionMessages(const QString &systemPrompt, const QJsonArray &conversation,
                                const QList<SideExchange> &history, const QString &question)
{
    constexpr qsizetype kMaxArguments = 1000;
    constexpr qsizetype kMaxResult = 4000;
    auto cut = [](const QString &text, qsizetype max) {
        return text.size() > max ? text.left(max) + QStringLiteral(" [...]") : text;
    };
    QJsonArray out;
    auto add = [&out](const QString &role, const QJsonValue &content) {
        if (content.isString() && content.toString().trimmed().isEmpty())
            return;
        if (!out.isEmpty()) {
            QJsonObject last = out.last().toObject();
            const QJsonValue previous = last.value(QStringLiteral("content"));
            if (last.value(QStringLiteral("role")).toString() == role && previous.isString() && content.isString()) {
                last.insert(QStringLiteral("content"), QString(previous.toString() + QStringLiteral("\n\n") + content.toString()));
                out.replace(out.size() - 1, last);
                return;
            }
        }
        out.append(QJsonObject{{QStringLiteral("role"), role}, {QStringLiteral("content"), content}});
    };

    QString sys = systemPrompt.trimmed();
    const QString note = QStringLiteral(
        "The user is asking a quick side question about the conversation below while the work goes on. "
        "Answer it briefly and directly from what the conversation shows. You have no tools for this answer, "
        "and neither the question nor the answer becomes part of the conversation.");
    sys = sys.isEmpty() ? note : sys + QStringLiteral("\n\n") + note;
    out.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), sys}});

    QHash<QString, QString> toolNames; // tool_call_id -> name
    for (const QJsonValue &v : conversation) {
        const QJsonObject m = v.toObject();
        const QString role = m.value(QStringLiteral("role")).toString();
        const QJsonValue content = m.value(QStringLiteral("content"));
        if (role == QLatin1String("tool")) {
            const QString id = m.value(QStringLiteral("tool_call_id")).toString();
            add(QStringLiteral("assistant"), QStringLiteral("[Result of %1]\n%2")
                                                 .arg(toolNames.value(id, QStringLiteral("tool")),
                                                      cut(content.toString(), kMaxResult)));
        } else if (role == QLatin1String("assistant")) {
            QStringList parts;
            if (content.isString())
                parts << content.toString();
            for (const QJsonValue &c : m.value(QStringLiteral("tool_calls")).toArray()) {
                const QJsonObject call = c.toObject();
                const QJsonObject fn = call.value(QStringLiteral("function")).toObject();
                const QString name = fn.value(QStringLiteral("name")).toString();
                toolNames.insert(call.value(QStringLiteral("id")).toString(), name);
                parts << QStringLiteral("[Called %1 %2]").arg(name, cut(fn.value(QStringLiteral("arguments")).toString(), kMaxArguments));
            }
            parts.removeAll(QString());
            add(QStringLiteral("assistant"), parts.join(QStringLiteral("\n")));
        } else if (role == QLatin1String("user")) {
            add(QStringLiteral("user"), content);
        }
    }
    for (const SideExchange &e : history) {
        add(QStringLiteral("user"), e.question);
        add(QStringLiteral("assistant"), e.response);
    }
    add(QStringLiteral("user"), question);
    return out;
}

static bool isImageTool(const QString &tool)
{
    return tool == QLatin1String("generate_image") || tool == QLatin1String("publish_image")
        || tool == QLatin1String("image_status");
}

static QJsonObject imageToolSchema(const QString &name, const QString &description, const QString &required = {})
{
    const QJsonObject stringType{{QStringLiteral("type"), QStringLiteral("string")}};
    QJsonObject properties;
    QJsonArray requiredFields;
    if (!required.isEmpty()) {
        properties = {{required, stringType}, {QStringLiteral("caption"), stringType},
                      {QStringLiteral("target"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                           {QStringLiteral("enum"), QJsonArray{QStringLiteral("self"), QStringLiteral("parent")}}}}};
        requiredFields.append(required);
    }
    const QJsonObject parameters{{QStringLiteral("type"), QStringLiteral("object")},
                                 {QStringLiteral("properties"), properties}, {QStringLiteral("required"), requiredFields}};
    return {{QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), name}, {QStringLiteral("description"), description},
                                                    {QStringLiteral("parameters"), parameters}}}};
}

int OpenAICompatSession::contextLimit() const
{
    if (m_options.runtime != Runtime::Local)
        return 0;
    const LocalModelParams params = mergeLocalModelParams(m_options.localModelParams.value(QStringLiteral("*")),
                                                          m_options.localModelParams.value(m_model));
    return params.numCtx.value_or(0);
}

QJsonObject OpenAICompatSession::requestParams() const
{
    if (m_options.runtime != Runtime::Local)
        return {};
    const LocalModelParams params = mergeLocalModelParams(m_options.localModelParams.value(QStringLiteral("*")),
                                                          m_options.localModelParams.value(m_model));
    return localModelParamsRequestFields(params, m_options.localBackend);
}

void OpenAICompatSession::startModelStep()
{
    if (m_state != State::Busy)
        return;

    m_stepUsage = QJsonObject{};
    OpenAIChatRequest req;
    req.baseUrl = m_options.baseUrl;
    req.apiKey = m_options.apiKey;
    req.model = m_model;
    req.extraBody = requestParams();
    req.messages = buildRequestMessages();
    if (!m_toolsDisabled) {
        req.tools = OpenTerminalExecutor::toolSchemas();
        if (m_options.imageTool && m_mode != PermissionMode::Plan) {
            req.tools.append(imageToolSchema(QStringLiteral("publish_image"),
                QStringLiteral("Display a local workspace image inline. Use for exact charts and diagrams made with code."), QStringLiteral("path")));
            req.tools.append(imageToolSchema(QStringLiteral("generate_image"),
                QStringLiteral("Generate and display an AI image with the user's preferred image provider."), QStringLiteral("prompt")));
            req.tools.append(imageToolSchema(QStringLiteral("image_status"), QStringLiteral("Check your latest image generation request.")));
        }
    }
    req.stream = true;
    m_client.sendChatCompletion(req);
}

void OpenAICompatSession::processNextTool()
{
    if (m_state != State::Busy)
        return;
    if (m_toolIndex >= m_pendingTools.size()) {
        m_pendingTools.clear();
        m_toolIndex = 0;
        ++m_toolRounds;
        if (m_toolRounds > kMaxToolRoundsPerTurn) {
            finishTurn(QStringLiteral("error"), {}, QStringLiteral("tool_loop_limit"),
                       QStringLiteral("Stopped after %1 tool rounds in one turn").arg(kMaxToolRoundsPerTurn));
            return;
        }
        if (m_repeatNudgePending) {
            m_repeatNudgePending = false;
            m_messages.append(QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"),
                 QStringLiteral("Note: you just repeated your previous tool call exactly, and its result is above. "
                                "Do not repeat it again: change your approach, or stop and report what is blocking you.")},
            });
        }
        startModelStep();
        return;
    }

    const PendingTool &pt = m_pendingTools.at(m_toolIndex);
    const QString &tool = pt.call.name;
    const QJsonObject &args = pt.parsedArgs;

    recordEvent(EventType::ToolCall, {
        {QStringLiteral("tool_use_id"), pt.call.id},
        {QStringLiteral("tool"), tool},
        {QStringLiteral("input"), Redactor::redact(args)},
    });

    bool outsideWorkspace = false;
    if (args.contains(QStringLiteral("path"))) {
        const QString pathArg = args.value(QStringLiteral("path")).toString();
        if (!pathArg.trimmed().isEmpty())
            outsideWorkspace = !m_executor.isPathInsideWorkspace(pathArg);
    }

    const bool imageTool = m_options.imageTool && isImageTool(tool);
    const bool readOnly = OpenTerminalExecutor::isReadOnlyTool(tool)
        || (imageTool && tool != QLatin1String("generate_image"));
    const bool editTool = OpenTerminalExecutor::isEditTool(tool);

    bool autoAllow = false;
    bool autoDeny = false;
    QString denyReason;

    switch (m_mode) {
    case PermissionMode::Plan:
        if (readOnly && !outsideWorkspace && !imageTool) {
            autoAllow = true;
        } else {
            autoDeny = true;
            denyReason = QStringLiteral("Denied: Plan mode blocks mutating tools, shell commands, and paths outside the workspace.");
        }
        break;
    case PermissionMode::Bypass:
    case PermissionMode::Auto:
        autoAllow = true;
        break;
    case PermissionMode::AcceptEdits:
        if ((readOnly || editTool) && !outsideWorkspace)
            autoAllow = true;
        break;
    case PermissionMode::Manual:
        if (readOnly && !outsideWorkspace)
            autoAllow = true;
        break;
    }

    if (autoAllow) {
        executeCurrentTool();
        return;
    }

    if (autoDeny || m_options.headless) {
        const QString reason = autoDeny ? denyReason
                                        : QStringLiteral("Denied: headless run cannot prompt for approval.");
        ++m_turnDenials;
        recordEvent(EventType::ApprovalDenied, {
            {QStringLiteral("tool_use_id"), pt.call.id},
            {QStringLiteral("tool"), tool},
            {QStringLiteral("input"), Redactor::redact(args)},
            {QStringLiteral("reason"), reason},
        });
        appendToolResultAndContinue(pt.call.id, tool, false, reason);
        return;
    }

    Approval a;
    a.runtime = m_options.runtime;
    a.requestId = QStringLiteral("req-%1").arg(m_nextApprovalId++);
    a.toolUseId = pt.call.id;
    a.tool = tool;
    a.description = describeToolCall(tool, args, outsideWorkspace);
    a.decisionReason = outsideWorkspace
        ? QStringLiteral("Target path is outside the project workspace")
        : QStringLiteral("Requires approval in %1 mode").arg(permissionModeName(m_mode));
    a.input = Redactor::redact(args).toObject();

    m_openApproval = a;
    recordEvent(EventType::ApprovalRequested, {
        {QStringLiteral("request_id"), a.requestId},
        {QStringLiteral("tool_use_id"), a.toolUseId},
        {QStringLiteral("tool"), a.tool},
        {QStringLiteral("description"), a.description},
        {QStringLiteral("input"), a.input},
    });
    Q_EMIT approvalRequested(a);
}

void OpenAICompatSession::executeCurrentTool()
{
    if (m_toolIndex >= m_pendingTools.size())
        return;
    const PendingTool &pt = m_pendingTools.at(m_toolIndex);
    if (m_options.imageTool && isImageTool(pt.call.name)) {
        const QString tool = pt.call.name;
        const QString id = pt.call.id;
        QJsonObject args = pt.parsedArgs;
        if (tool == QLatin1String("publish_image")) {
            QString path;
            if (!m_executor.isPathInsideWorkspace(args.value(QStringLiteral("path")).toString(), &path)) {
                appendToolResultAndContinue(id, tool, false, QStringLiteral("The image must be in the local workspace."));
                return;
            }
            args.insert(QStringLiteral("path"), path);
        }
        const auto [ok, output] = m_options.imageTool(tool, args);
        appendToolResultAndContinue(id, tool, ok, output);
        return;
    }
    ToolLimits limits;
    if (m_options.runtime == Runtime::Local) {
        // About 1/16 of the context per tool result (4 characters per token).
        const int ctx = contextLimit();
        limits.maxOutputChars = ctx > 0 ? qBound(2000, ctx / 4, 32000) : 8000;
        limits.maxReadLines = 300;
        limits.maxOverwriteLines = 80;
    }
    m_executor.setLimits(limits);
    m_executor.executeTool(pt.call.id, pt.call.name, pt.parsedArgs);
}

void OpenAICompatSession::appendToolResultAndContinue(const QString &callId, const QString &toolName,
                                                      bool ok, const QString &output)
{
    const QString safe = Redactor::redact(output);
    recordEvent(EventType::ToolResult, {
        {QStringLiteral("tool_use_id"), callId},
        {QStringLiteral("tool"), toolName},
        {QStringLiteral("is_error"), !ok},
        {QStringLiteral("content"), safe},
    });

    m_messages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("tool")},
        {QStringLiteral("tool_call_id"), callId},
        {QStringLiteral("content"), safe},
    });

    ++m_toolIndex;
    processNextTool();
}

bool OpenAICompatSession::answer(const QString &requestId, ApprovalChoice choice,
                                 PermissionMode mode, const QJsonArray &, const QString &)
{
    if (!m_openApproval || m_openApproval->requestId != requestId)
        return false;

    const Approval approval = *m_openApproval;
    m_openApproval.reset();

    if (choice == ApprovalChoice::Allow || choice == ApprovalChoice::AllowAndSwitchMode) {
        recordEvent(EventType::ApprovalAllowed, {
            {QStringLiteral("request_id"), approval.requestId},
            {QStringLiteral("tool_use_id"), approval.toolUseId},
            {QStringLiteral("tool"), approval.tool},
        });
        Q_EMIT approvalClosed(approval.requestId, QStringLiteral("allowed"));

        if (choice == ApprovalChoice::AllowAndSwitchMode) {
            if (mode != PermissionMode::Bypass || m_allowBypass) {
                m_mode = mode;
                recordEvent(EventType::ModeChanged, {{QStringLiteral("permission_mode"), permissionModeName(m_mode)}});
                Q_EMIT modeChanged(m_mode);
            }
        }
        executeCurrentTool();
        return true;
    }

    ++m_turnDenials;
    recordEvent(EventType::ApprovalDenied, {
        {QStringLiteral("request_id"), approval.requestId},
        {QStringLiteral("tool_use_id"), approval.toolUseId},
        {QStringLiteral("tool"), approval.tool},
        {QStringLiteral("input"), approval.input},
        {QStringLiteral("reason"), QStringLiteral("Denied by user")},
    });
    Q_EMIT approvalClosed(approval.requestId, QStringLiteral("denied"));
    appendToolResultAndContinue(approval.toolUseId, approval.tool, false,
                                QStringLiteral("The user denied this tool call."));
    return true;
}

void OpenAICompatSession::closeOpenApproval(const QString &reason)
{
    if (!m_openApproval)
        return;
    const QString id = m_openApproval->requestId;
    m_openApproval.reset();
    recordEvent(EventType::ApprovalCancelled, {{QStringLiteral("request_id"), id}, {QStringLiteral("reason"), reason}});
    Q_EMIT approvalClosed(id, reason);
}

void OpenAICompatSession::finishTurn(const QString &status, const QString &resultText,
                                     const QString &errorKind, const QString &errorMessage)
{
    closeOpenApproval(QStringLiteral("turn_ended"));
    m_pendingTools.clear();
    m_toolIndex = 0;

    TurnOutcome outcome;
    outcome.status = status;
    outcome.errorKind = errorKind;
    outcome.errorMessage = Redactor::redact(errorMessage);
    outcome.usage = m_turnUsage;
    outcome.denials = m_turnDenials;
    outcome.denialsComplete = true;
    outcome.resultText = Redactor::redact(resultText);

    if (m_state != State::Ended)
        m_state = State::Idle;

    QJsonObject ev{{QStringLiteral("status"), outcome.status}};
    if (!outcome.errorKind.isEmpty())
        ev.insert(QStringLiteral("error_kind"), outcome.errorKind);
    if (!outcome.errorMessage.isEmpty())
        ev.insert(QStringLiteral("error_message"), outcome.errorMessage);
    if (!outcome.usage.isEmpty())
        ev.insert(QStringLiteral("usage"), outcome.usage);
    recordEvent(EventType::TurnCompleted, ev);
    Q_EMIT turnFinished(outcome);
}

void OpenAICompatSession::interrupt()
{
    if (m_state == State::Interrupting) {
        stop();
        return;
    }
    if (m_state != State::Busy)
        return;
    m_state = State::Interrupting;
    m_client.abort();
    m_executor.cancelActive();
    closeOpenApproval(QStringLiteral("interrupted"));
    finishTurn(QStringLiteral("interrupted"), {}, QStringLiteral("interrupted"), QStringLiteral("Turn interrupted"));
}

bool OpenAICompatSession::requestModel(const QString &value, QString *error)
{
    if (m_state != State::Idle) {
        if (error)
            *error = QStringLiteral("cannot change model while a turn is running");
        return false;
    }
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty()) {
        if (error)
            *error = QStringLiteral("model name cannot be empty");
        return false;
    }
    m_model = trimmed;
    m_toolsDisabled = false;
    recordEvent(EventType::ModelChanged, {{QStringLiteral("model"), m_model}});
    Q_EMIT modelChanged(m_model);
    return true;
}

bool OpenAICompatSession::requestMode(PermissionMode mode, QString *error)
{
    if (m_state != State::Idle) {
        if (error)
            *error = QStringLiteral("cannot change permission mode while a turn is running");
        return false;
    }
    if (mode == PermissionMode::Bypass && !m_allowBypass) {
        if (error)
            *error = QStringLiteral("Bypass permissions needs \"allowBypassPermissions\": true in settings.json");
        return false;
    }
    m_mode = mode;
    recordEvent(EventType::ModeChanged, {{QStringLiteral("permission_mode"), permissionModeName(m_mode)}});
    Q_EMIT modeChanged(m_mode);
    return true;
}

void OpenAICompatSession::setBypassPermissionsAllowed(bool allowed)
{
    m_allowBypass = allowed;
}

bool OpenAICompatSession::requestEffort(std::optional<ReasoningEffort>, QString *error)
{
    if (error)
        *error = QStringLiteral("reasoning effort is not supported by %1").arg(runtimeTitle(m_options.runtime));
    return false;
}

bool OpenAICompatSession::requestUsage(QString *error)
{
    if (m_state != State::Idle) {
        if (error)
            *error = QStringLiteral("usage cannot be requested while a turn is running");
        return false;
    }
    UsageReport report;
    if (m_options.runtime == Runtime::Gemini) {
        report = GeminiUsageTracker::instance().buildReport(m_model, !m_options.apiKey.isEmpty());
    } else {
        report.subscriptionType = runtimeTitle(m_options.runtime);
        report.rateLimitsAvailable = false;
        report.rateLimitsUnavailableReason = QStringLiteral("Rate limits are not reported for %1").arg(runtimeTitle(m_options.runtime));
    }
    QTimer::singleShot(0, this, [this, report] { Q_EMIT usageReceived(report); });
    return true;
}

bool OpenAICompatSession::askSideQuestion(const QString &id, const QString &question,
                                          const QList<SideExchange> &history, QString *error)
{
    auto refuse = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (m_state != State::Idle && m_state != State::Busy)
        return refuse(m_state == State::Ended ? QStringLiteral("the session has ended")
                                              : QStringLiteral("side questions need a running conversation"));
    if (!m_sideId.isEmpty())
        return refuse(QStringLiteral("a side question is already being answered"));
    m_sideId = id;
    OpenAIChatRequest req;
    req.baseUrl = m_options.baseUrl;
    req.apiKey = m_options.apiKey;
    req.model = m_model;
    req.messages = sideQuestionMessages(m_options.systemPrompt, m_messages, history, question);
    req.stream = true;
    m_sideClient.sendChatCompletion(req);
    return true;
}

void OpenAICompatSession::stop()
{
    if (m_state == State::Ended)
        return;
    m_sideClient.abort();
    if (const QString id = std::exchange(m_sideId, QString()); !id.isEmpty())
        Q_EMIT sideQuestionFailed(id, QStringLiteral("The session ended before answering"));
    m_client.abort();
    m_ollama.abortAll();
    m_executor.stop();
    closeOpenApproval(QStringLiteral("runtime_exited"));
    m_state = State::Ended;
    recordEvent(EventType::RuntimeExited, {{QStringLiteral("exit_code"), 0}});
    Q_EMIT ended(0, {});
}

} // namespace licode
