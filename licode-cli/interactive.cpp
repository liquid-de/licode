// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "interactive.h"

#include "claude/claudechoices.h"

#include "claude/claudesession.h"
#include "claude/claudeversion.h"
#include "diff/workspacesnapshot.h"
#include "diffrender.h"
#include "launch.h"

#include "codex/codexsession.h"
#include "openai/openaicompatession.h"
#include "import/runtimestores.h"
#include "output.h"
#include "redactor.h"
#include "terminal/commandcompleter.h"
#include "terminal/inputdecoder.h"
#include "terminal/lineeditor.h"
#include "terminal/screen.h"
#include "terminal/termio.h"
#include "terminal/textwidth.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSocketNotifier>
#include <QTimer>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <memory>
#include <unistd.h>

namespace licode::cli {

using namespace licode::term;

namespace {

QString sgr(const char *s)
{
    return QString::fromLatin1(s);
}

QString modeTitle(PermissionMode m)
{
    return permissionModeTitle(m);
}

QString effortDescription(ReasoningEffort e)
{
    switch (e) {
    case ReasoningEffort::Low: return QStringLiteral("quick, minimal reasoning");
    case ReasoningEffort::Medium: return QStringLiteral("balanced reasoning");
    case ReasoningEffort::High: return QStringLiteral("deeper reasoning");
    case ReasoningEffort::XHigh: return QStringLiteral("extra high reasoning");
    case ReasoningEffort::Max: return QStringLiteral("maximum reasoning");
    }
    return {};
}

QString usageLimitLabel(const ClaudeUsageLimit &lim)
{
    QString base;
    if (lim.kind == QLatin1String("session") || lim.kind == QLatin1String("five_hour"))
        base = QStringLiteral("Session (5h)");
    else if (lim.kind == QLatin1String("weekly_all") || lim.kind == QLatin1String("seven_day"))
        base = QStringLiteral("Weekly (all)");
    else if (lim.kind == QLatin1String("weekly_sonnet") || lim.kind == QLatin1String("seven_day_sonnet"))
        base = QStringLiteral("Weekly (Sonnet)");
    else if (lim.kind == QLatin1String("weekly_opus") || lim.kind == QLatin1String("seven_day_opus"))
        base = QStringLiteral("Weekly (Opus)");
    else if (lim.kind == QLatin1String("weekly_oauth_apps") || lim.kind == QLatin1String("seven_day_oauth_apps"))
        base = QStringLiteral("Weekly (OAuth apps)");
    else if (lim.kind == QLatin1String("weekly_cowork") || lim.kind == QLatin1String("seven_day_cowork"))
        base = QStringLiteral("Weekly (Cowork)");
    else if (lim.windowMinutes > 0)
        base = QStringLiteral("Limit (%1 min)").arg(lim.windowMinutes);
    else {
        base = sanitizeForTerminal(lim.kind).replace(QLatin1Char('_'), QLatin1Char(' '));
        if (!base.isEmpty())
            base[0] = base.at(0).toUpper();
    }
    if (!lim.bucketId.isEmpty() && lim.bucketId != QLatin1String("codex"))
        base += QStringLiteral(" (%1)").arg(sanitizeForTerminal(lim.bucketName.isEmpty() ? lim.bucketId : lim.bucketName));
    if (!lim.scope.isEmpty())
        base += QStringLiteral(" (%1)").arg(sanitizeForTerminal(lim.scope));
    return base;
}

QString formatPercent(double value, bool precise)
{
    if (precise)
        return QStringLiteral("%1%").arg(value, 0, 'f', 1);
    return QStringLiteral("%1%").arg(qRound(value));
}

QString formatResetTime(const QString &iso)
{
    if (iso.isEmpty())
        return {};
    QDateTime dt = QDateTime::fromString(iso, Qt::ISODateWithMs);
    if (!dt.isValid())
        dt = QDateTime::fromString(iso, Qt::ISODate);
    if (!dt.isValid())
        return {};
    const qint64 secs = QDateTime::currentDateTimeUtc().secsTo(dt.toUTC());
    if (secs <= 0)
        return QStringLiteral("resets soon");
    QString rel;
    if (secs < 60) {
        rel = QStringLiteral("<1m");
    } else if (secs < 3600) {
        rel = QStringLiteral("%1m").arg((secs + 30) / 60);
    } else if (secs < 86400) {
        const qint64 h = secs / 3600;
        const qint64 m = ((secs % 3600) + 30) / 60;
        rel = m > 0 ? QStringLiteral("%1h %2m").arg(h).arg(m) : QStringLiteral("%1h").arg(h);
    } else {
        const qint64 d = secs / 86400;
        const qint64 h = ((secs % 86400) + 1800) / 3600;
        rel = h > 0 ? QStringLiteral("%1d %2h").arg(d).arg(h) : QStringLiteral("%1d").arg(d);
    }
    const QDateTime local = dt.toLocalTime();
    const QString clock = secs < 86400 ? local.toString(QStringLiteral("HH:mm"))
                                       : local.toString(QStringLiteral("ddd HH:mm"));
    return QStringLiteral("resets in %1 (%2)").arg(rel, clock);
}

QString formatMoney(double amount, const QString &currency)
{
    if (currency.isEmpty() || currency.compare(QLatin1String("USD"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("$%1").arg(amount, 0, 'f', 2);
    if (currency.compare(QLatin1String("EUR"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("€%1").arg(amount, 0, 'f', 2);
    if (currency.compare(QLatin1String("GBP"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("£%1").arg(amount, 0, 'f', 2);
    return QStringLiteral("%1 %2").arg(sanitizeForTerminal(currency)).arg(amount, 0, 'f', 2);
}

using Choice = ApprovalOption;

class InteractiveApp : public QObject
{
public:
    InteractiveApp(const Request &req, RuntimeLaunch launch)
        : m_req(req)
        , m_launch(std::move(launch))
        , m_screen([](const QByteArray &b) { termio::write(b); }, termio::columns())
    {
        m_mode = req.mode;
        m_effort = req.effort;
        m_root = m_launch.project.gitRoot.isEmpty() ? m_launch.project.launchDir : m_launch.project.gitRoot;
        m_limits.maxFileBytes = m_launch.config.diffMaxFileBytes > 0 ? m_launch.config.diffMaxFileBytes : m_limits.maxFileBytes;
        m_limits.maxTotalBytes = m_launch.config.diffMaxTotalBytes > 0 ? m_launch.config.diffMaxTotalBytes : m_limits.maxTotalBytes;
        m_escTimer.setSingleShot(true);
        connect(&m_escTimer, &QTimer::timeout, this, [this] { handleKeys(m_decoder.flush()); });
        setupCompleter();
    }

    int run()
    {
        if (!termio::enter()) {
            diagnostic(QStringLiteral("cannot switch the terminal to raw mode"));
            return ExitFailure;
        }
        const int sigFd = termio::installSignalHandlers();
        QSocketNotifier input(STDIN_FILENO, QSocketNotifier::Read);
        connect(&input, &QSocketNotifier::activated, this, [this] { onInput(); });
        std::unique_ptr<QSocketNotifier> signalNotifier;
        if (sigFd >= 0) {
            signalNotifier = std::make_unique<QSocketNotifier>(sigFd, QSocketNotifier::Read);
            connect(signalNotifier.get(), &QSocketNotifier::activated, this, [this, sigFd] {
                char buf[32];
                ssize_t n;
                while ((n = ::read(sigFd, buf, sizeof buf)) > 0) {
                    for (ssize_t i = 0; i < n; ++i)
                        onSignal(int(static_cast<unsigned char>(buf[i])));
                }
            });
        }

        printHeader();
        if (!m_launch.sources.isEmpty()) {
            m_trustPrompt = true;
            printSources();
            render();
        } else {
            begin();
        }
        if (!m_quitting)
            m_loop.exec();
        shutdown();
        return m_exitCode;
    }

private:
    // ---------------------------------------------------------- lifecycle

    void begin()
    {
        m_trustPrompt = false;
        m_state = QStringLiteral("capturing the diff baseline…");
        render();
        // The baseline is taken before Claude starts, so the first turn's
        // edits are all in the Session view.
        m_baseline = WorkspaceSnapshot::capture(m_root, !m_launch.project.gitRoot.isEmpty(),
                                                m_launch.environment.environment, m_limits);
        for (const QString &note : m_baseline.captureNotes())
            m_screen.printText(QStringLiteral("Diff baseline: ") + note, style::dim);
        if (!m_baseline.isGit() && !m_launch.project.gitRoot.isEmpty())
            m_screen.printText(QStringLiteral("Working tree diff unavailable: ") + m_baseline.workingTreeUnavailableReason(),
                               style::dim);
        startSession();
    }

    void startSession()
    {
        // --resume continues the imported conversation once; /clear starts
        // a new one.
        const QString resume = m_resumeUsed ? QString() : m_req.resumeId;
        m_resumeUsed = true;
        const QString model = m_chosenModel.isEmpty() ? m_req.model : m_chosenModel;
        if (m_launch.runtime == Runtime::Codex) {
            CodexRunOptions opts;
            opts.allowBypassPermissions = m_launch.config.allowBypassPermissions;
            opts.executable = m_launch.executable;
            opts.workingDirectory = m_launch.project.launchDir;
            opts.untrustedRoots = m_launch.codexUntrustedRoots;
            opts.extraSkillRoots = m_launch.codexExtraSkillRoots;
            opts.mode = m_mode;
            opts.model = model;
            opts.systemPrompt = m_launch.systemPrompt();
            opts.effort = m_effort;
            opts.forkThreadId = resume;
            opts.environment = m_launch.environment.environment;
            m_session = std::make_unique<CodexSession>(opts);
        } else if (m_launch.runtime == Runtime::Gemini || m_launch.runtime == Runtime::Local) {
            const QString cleanModel = splitQualifiedModel(model).runtime ? splitQualifiedModel(model).model : model;
            const OpenAICompatOptions opts = openAICompatOptionsFromLaunch(m_launch, m_mode, cleanModel, m_launch.systemPrompt(), false);
            m_session = std::make_unique<OpenAICompatSession>(opts);
        } else {
            ClaudeRunOptions opts;
            opts.allowBypassPermissions = m_launch.config.allowBypassPermissions;
            opts.executable = m_launch.executable;
            opts.workingDirectory = m_launch.project.launchDir;
            opts.mode = m_mode;
            opts.model = model;
            opts.systemPrompt = m_launch.systemPrompt();
            opts.effort = m_effort;
            opts.resumeSessionId = resume;
            opts.environment = m_launch.environment.environment;
            m_session = std::make_unique<ClaudeSession>(opts);
        }
        if (!resume.isEmpty())
            note(QStringLiteral("Continuing %1 session %2 (a copy: the original stays as it is).").arg(rt(), resume));
        AgentSession *s = m_session.get();
        connect(s, &AgentSession::eventRecorded, this, [this](const Event &e) { onEvent(e); });
        connect(s, &AgentSession::ready, this, [this] { onReady(); });
        connect(s, &AgentSession::turnFinished, this, [this](const ClaudeTurnOutcome &o) { onTurnFinished(o); });
        connect(s, &AgentSession::approvalRequested, this, [this](const ClaudeApproval &a) { onApproval(a); });
        connect(s, &AgentSession::approvalClosed, this, [this](const QString &id, const QString &reason) {
            onApprovalClosed(id, reason);
        });
        connect(s, &AgentSession::modelChanged, this, [this](const QString &model) {
            note(QStringLiteral("Model: %1").arg(model));
            m_completer.update(m_editor.text(), m_editor.cursor());
            render();
        });
        connect(s, &AgentSession::modeChanged, this, [this](PermissionMode mode) {
            m_mode = mode;
            note(QStringLiteral("Permission mode: %1").arg(modeTitle(mode)));
            m_completer.update(m_editor.text(), m_editor.cursor());
            render();
        });
        connect(s, &AgentSession::effortChanged, this, [this](std::optional<ReasoningEffort> effort) {
            m_effort = effort;
            note(QStringLiteral("Reasoning effort: %1")
                     .arg(effort ? reasoningEffortName(*effort) : QStringLiteral("default")));
            m_completer.update(m_editor.text(), m_editor.cursor());
            render();
        });
        connect(s, &AgentSession::usageReceived, this, [this](const ClaudeUsageReport &report) {
            onUsageReceived(report);
        });
        connect(s, &AgentSession::controlFailed, this, [this](const QString &message) {
            error(message);
            render();
        });
        connect(s, &AgentSession::ended, this, [this](int code, const QString &message) { onEnded(code, message); });
        m_state = QStringLiteral("starting %1…").arg(rt());
        render();
        s->start();
    }

    void quit(int code)
    {
        m_exitCode = code;
        m_quitting = true;
        m_loop.quit();
    }

    void shutdown()
    {
        if (m_session && m_session->state() != AgentSession::State::Ended) {
            m_session->disconnect(this);
            QEventLoop wait;
            connect(m_session.get(), &AgentSession::ended, &wait, &QEventLoop::quit);
            QTimer::singleShot(3000, &wait, &QEventLoop::quit);
            m_session->stop();
            if (m_session->state() != AgentSession::State::Ended)
                wait.exec();
        }
        m_session.reset();
        flushPartial();
        m_screen.clearLive();
        termio::restore();
        if (!m_finalMessage.isEmpty())
            diagnostic(m_finalMessage);
    }

    // --------------------------------------------------------------- input

    void onInput()
    {
        char buf[4096];
        const ssize_t n = ::read(STDIN_FILENO, buf, sizeof buf);
        if (n == 0) {
            quit(m_exitCode); // the terminal closed
            return;
        }
        if (n < 0)
            return;
        handleKeys(m_decoder.feed(QByteArray(buf, int(n))));
        if (m_decoder.hasPending())
            m_escTimer.start(40);
    }

    void onSignal(int sig)
    {
        switch (sig) {
        case SIGWINCH:
            m_screen.setWidth(termio::columns());
            render();
            break;
        case SIGINT:
            ctrlC();
            render();
            break;
        case SIGTERM:
        case SIGHUP:
            quit(128 + sig);
            break;
        case SIGTSTP:
            suspend();
            break;
        case SIGCONT:
            if (!termio::isRaw())
                termio::reenter();
            m_screen.setWidth(termio::columns());
            render();
            break;
        default:
            break;
        }
    }

    void suspend()
    {
        m_screen.clearLive();
        termio::suspend();
        m_screen.setWidth(termio::columns());
        render();
    }

    void handleKeys(const QList<Key> &keys)
    {
        for (const Key &k : keys) {
            if (m_quitting)
                return;
            handleKey(k);
        }
        if (!m_quitting)
            render();
    }

    void handleKey(const Key &k)
    {
        if (m_trustPrompt) {
            if (k.type == Key::Enter || (k.type == Key::Text && (k.text == QLatin1String("o") || k.text == QLatin1String("O")))) {
                note(QStringLiteral("Opened restricted: project configuration stays inactive."));
                begin();
            } else if ((k.type == Key::Text && (k.text == QLatin1String("q") || k.text == QLatin1String("c")))
                       || k.type == Key::Escape || (k.type == Key::Control && (k.ctrl == 'c' || k.ctrl == 'd'))) {
                note(QStringLiteral("Cancelled: %1 was not started.").arg(rt()));
                quit(ExitSuccess);
            }
            return;
        }
        if (!m_approvals.isEmpty() && isQuestionRequest(m_approvals.constFirst())) {
            handleQuestionKey(k);
            return;
        }
        if (!m_approvals.isEmpty() && m_planFeedback) {
            handlePlanFeedbackKey(k);
            return;
        }
        if (!m_approvals.isEmpty() && m_approvals.constFirst().tool == QLatin1String("ExitPlanMode")
            && k.type == Key::Text && k.text == QLatin1String("r")) {
            m_planFeedback = true;
            m_questionEditor.setText({});
            render();
            return;
        }
        // An approval takes its keys at once; the draft stays as typed.
        if (!m_approvals.isEmpty() && k.type == Key::Text && k.text.size() == 1) {
            for (const Choice &c : choicesFor(m_approvals.constFirst())) {
                if (k.text.at(0).toLower() == c.key) {
                    answerApproval(c);
                    return;
                }
            }
        }
        switch (k.type) {
        case Key::Text:
        case Key::Paste:
            m_editor.insert(k.text);
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::Enter:
            if (m_editor.cursor() == m_editor.text().size() && m_editor.text().endsWith(QLatin1Char('\\'))) {
                m_editor.backspace();
                m_editor.insert(QStringLiteral("\n"));
                m_completer.update(m_editor.text(), m_editor.cursor());
            } else {
                const auto act = m_completer.onEnter(m_editor.text(), m_editor.cursor());
                if (act.handled && act.replaceText)
                    m_editor.setText(act.newText);
                m_completer.dismiss(m_editor.text());
                submit();
            }
            break;
        case Key::NewLine:
            m_editor.insert(QStringLiteral("\n"));
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::Backspace:
            m_editor.backspace();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::Delete:
            m_editor.deleteForward();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::Left:
            m_editor.left();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::Right:
            m_editor.right();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::WordLeft:
            m_editor.wordLeft();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::WordRight:
            m_editor.wordRight();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::Home:
            m_editor.lineStart();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::End:
            m_editor.lineEnd();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::KillWordBack:
            m_editor.killWordBack();
            m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::Up:
            if (m_completer.isOpen()) {
                m_completer.selectPrevious();
            } else if (!m_editor.lineUp()) {
                m_editor.historyPrevious();
                m_completer.dismiss(m_editor.text());
            } else {
                m_completer.update(m_editor.text(), m_editor.cursor());
            }
            break;
        case Key::Down:
            if (m_completer.isOpen()) {
                m_completer.selectNext();
            } else if (!m_editor.lineDown()) {
                m_editor.historyNext();
                m_completer.dismiss(m_editor.text());
            } else {
                m_completer.update(m_editor.text(), m_editor.cursor());
            }
            break;
        case Key::Tab: {
            const auto act = m_completer.onTab(m_editor.text(), m_editor.cursor());
            if (act.replaceText) {
                m_editor.setText(act.newText);
                m_completer.update(m_editor.text(), m_editor.cursor());
            }
            break;
        }
        case Key::BackTab:
            if (m_completer.isOpen())
                m_completer.selectPrevious();
            else
                m_completer.update(m_editor.text(), m_editor.cursor());
            break;
        case Key::Escape:
            if (m_completer.isOpen())
                m_completer.dismiss(m_editor.text());
            break;
        case Key::Control:
            switch (k.ctrl) {
            case 'a':
                m_editor.lineStart();
                m_completer.update(m_editor.text(), m_editor.cursor());
                break;
            case 'e':
                m_editor.lineEnd();
                m_completer.update(m_editor.text(), m_editor.cursor());
                break;
            case 'b':
                m_editor.left();
                m_completer.update(m_editor.text(), m_editor.cursor());
                break;
            case 'f':
                m_editor.right();
                m_completer.update(m_editor.text(), m_editor.cursor());
                break;
            case 'k':
                m_editor.killToLineEnd();
                m_completer.update(m_editor.text(), m_editor.cursor());
                break;
            case 'u':
                m_editor.killToLineStart();
                m_completer.update(m_editor.text(), m_editor.cursor());
                break;
            case 'p':
                if (m_completer.isOpen()) {
                    m_completer.selectPrevious();
                } else {
                    m_editor.historyPrevious();
                    m_completer.dismiss(m_editor.text());
                }
                break;
            case 'n':
                if (m_completer.isOpen()) {
                    m_completer.selectNext();
                } else {
                    m_editor.historyNext();
                    m_completer.dismiss(m_editor.text());
                }
                break;
            case 'l': m_screen.clearScreen(); break;
            case 'c': ctrlC(); break;
            case 'd':
                if (m_editor.isEmpty()) {
                    if (m_session && m_session->isTurnActive())
                        note(QStringLiteral("A turn is running: Ctrl+C interrupts it, /exit leaves."));
                    else
                        quit(ExitSuccess);
                } else {
                    m_editor.deleteForward();
                    m_completer.update(m_editor.text(), m_editor.cursor());
                }
                break;
            case 'z': suspend(); break;
            default: break;
            }
            break;
        default:
            break;
        }
    }

    void setupCompleter()
    {
        m_completer.setCommands({
            {QStringLiteral("/help"), QStringLiteral("list commands and keys"), false, {}},
            {QStringLiteral("/model"), QStringLiteral("list or switch model"), true,
             [this](const QString &args) { return completeModelArgs(args); }},
            {QStringLiteral("/effort"), QStringLiteral("show or change reasoning effort"), true,
             [this](const QString &args) { return completeEffortArgs(args); }},
            {QStringLiteral("/permissions"), QStringLiteral("show or change permission mode"), true,
             [this](const QString &args) { return completePermissionsArgs(args); }},
            {QStringLiteral("/plan"), QStringLiteral("switch to Plan mode"), false, {}},
            {QStringLiteral("/diff"), QStringLiteral("show Session or Working tree diff"), true,
             [this](const QString &args) { return completeDiffArgs(args); }},
            {QStringLiteral("/usage"), QStringLiteral("show live usage limits and remaining quota"), false, {}},
            {QStringLiteral("/compact"), QStringLiteral("compact the current context"), false, {}},
            {QStringLiteral("/clear"), QStringLiteral("start a new conversation"), false, {}},
            {QStringLiteral("/exit"), QStringLiteral("leave Licode"), false, {}},
            {QStringLiteral("/quit"), QStringLiteral("alias for /exit"), false, {}},
        });
    }

    QList<ReasoningEffort> activeSupportedEfforts() const
    {
        if (m_session)
            return m_session->supportedEfforts();
        return {ReasoningEffort::Low, ReasoningEffort::Medium, ReasoningEffort::High,
                ReasoningEffort::XHigh, ReasoningEffort::Max};
    }

    QList<CompletionItem> completeEffortArgs(const QString &args) const
    {
        if (args.contains(QLatin1Char(' ')))
            return {};
        const QList<ReasoningEffort> allowed = activeSupportedEfforts();
        QList<CompletionItem> candidates;
        candidates << CompletionItem{{},
                                     QStringLiteral("default"),
                                     !m_effort ? QStringLiteral("current · let the model decide")
                                               : QStringLiteral("let the model decide"),
                                     false,
                                     false};
        for (const QString &name : reasoningEffortNames()) {
            const ReasoningEffort e = *parseReasoningEffort(name);
            const bool supported = allowed.contains(e);
            const bool current = m_effort && *m_effort == e;
            QString desc;
            if (!supported)
                desc = QStringLiteral("unavailable for active model");
            else if (current)
                desc = QStringLiteral("current · ") + effortDescription(e);
            else
                desc = effortDescription(e);
            candidates << CompletionItem{{}, name, desc, false, !supported};
        }
        return CommandCompleter::filterPrefix(QStringLiteral("/effort "), args, candidates);
    }

    QList<CompletionItem> completeModelArgs(const QString &args) const
    {
        if (args.contains(QLatin1Char(' ')) || !m_session || !m_session->modelsReported())
            return {};
        const QString current = currentModel();
        QList<CompletionItem> candidates;
        for (const ClaudeModelInfo &m : m_session->models()) {
            QString desc = m.displayName;
            if (!m.description.isEmpty())
                desc += (desc.isEmpty() ? QString() : QStringLiteral(" · ")) + m.description;
            if (m.value == current)
                desc += (desc.isEmpty() ? QString() : QStringLiteral(" ")) + QStringLiteral("(current)");
            candidates << CompletionItem{{}, m.value, desc, false, false};
        }
        return CommandCompleter::filterPrefix(QStringLiteral("/model "), args, candidates);
    }

    QList<CompletionItem> completePermissionsArgs(const QString &args) const
    {
        if (args.contains(QLatin1Char(' ')))
            return {};
        QList<CompletionItem> candidates;
        for (const QString &name : permissionModeNames()) {
            const PermissionMode m = *parsePermissionMode(name);
            const QString why = modeAvailability(m);
            const QString desc = why.isEmpty()
                ? (m == m_mode ? QStringLiteral("current") : QStringLiteral("available"))
                : QStringLiteral("unavailable: ") + why;
            candidates << CompletionItem{{}, name, desc, false, !why.isEmpty()};
        }
        return CommandCompleter::filterPrefix(QStringLiteral("/permissions "), args, candidates);
    }

    QList<CompletionItem> completeDiffArgs(const QString &args) const
    {
        auto appendCachedFiles = [](QList<CompletionItem> &out, const QList<std::pair<QString, QString>> &files) {
            for (const auto &[path, status] : files)
                out << CompletionItem{{}, path, status, false, false};
        };
        if (args.startsWith(QLatin1String("tree ")) || args.startsWith(QLatin1String("session "))) {
            const bool isTree = args.startsWith(QLatin1String("tree "));
            const QString sub = isTree ? QStringLiteral("tree") : QStringLiteral("session");
            const QString rest = args.mid(sub.size() + 1);
            if (rest.contains(QLatin1Char(' ')))
                return {};
            QList<CompletionItem> candidates{
                {{}, QStringLiteral("all"), QStringLiteral("show full diff for every changed file"), false, false},
            };
            appendCachedFiles(candidates, isTree ? m_lastTreeFiles : m_lastSessionFiles);
            return CommandCompleter::filterPrefix(QStringLiteral("/diff ") + sub + QLatin1Char(' '), rest, candidates);
        }
        if (args.contains(QLatin1Char(' ')))
            return {};
        const bool gitOk = m_baseline.isGit();
        const QString treeDesc = gitOk
            ? QStringLiteral("Working tree diff against Git")
            : QStringLiteral("unavailable: ") + m_baseline.workingTreeUnavailableReason();
        QList<CompletionItem> candidates{
            {{}, QStringLiteral("all"), QStringLiteral("show full diff for every changed file"), false, false},
            {{}, QStringLiteral("tree"), treeDesc, true, !gitOk},
            {{}, QStringLiteral("session"), QStringLiteral("Session diff since Licode started"), true, false},
        };
        appendCachedFiles(candidates, m_lastSessionFiles);
        return CommandCompleter::filterPrefix(QStringLiteral("/diff "), args, candidates);
    }

    void ctrlC()
    {
        if (m_session && m_session->isTurnActive()) {
            if (m_session->state() == AgentSession::State::Interrupting) {
                note(QStringLiteral("Stopping %1…").arg(rt()));
            } else {
                flushPartial();
                printRows({sgr(style::yellow) + QStringLiteral("⏹ Interrupting…")});
            }
            if (!m_queue.isEmpty()) {
                // Queued prompts go back into the editor, not to Claude.
                if (m_editor.isEmpty()) {
                    m_editor.setText(m_queue.join(QLatin1Char('\n')));
                    m_completer.dismiss(m_editor.text());
                }
                m_queue.clear();
            }
            m_session->interrupt();
            return;
        }
        if (m_session && m_session->state() == AgentSession::State::Starting) {
            m_session->interrupt();
            return;
        }
        if (!m_editor.isEmpty()) {
            m_editor.clear();
            m_completer.update(m_editor.text(), m_editor.cursor());
            return;
        }
        if (m_lastCtrlC.isValid() && m_lastCtrlC.elapsed() < 2000) {
            quit(ExitSuccess);
            return;
        }
        m_lastCtrlC.start();
        note(QStringLiteral("Press Ctrl+C again to exit (or Ctrl+D, /exit)."));
    }

    void submit()
    {
        const QString text = m_editor.take();
        m_completer.update(m_editor.text(), m_editor.cursor());
        if (text.trimmed().isEmpty())
            return;
        if (text.startsWith(QLatin1Char('/')) && !text.startsWith(QLatin1String("//"))) {
            printRows({sgr(style::dim) + QStringLiteral("› ") + sgr(style::reset)
                       + m_completer.styleInputRow(sanitizeForTerminal(text.trimmed()))});
            runCommand(text.trimmed());
            return;
        }
        const QString prompt = text.startsWith(QLatin1String("//")) ? text.mid(1) : text;
        if (!m_session || m_session->state() == AgentSession::State::Ended) {
            m_editor.setText(text);
            error(QStringLiteral("%1 is not running. /clear starts a new conversation.").arg(rt()));
            return;
        }
        if (m_session->state() != AgentSession::State::Idle) {
            m_queue << prompt;
            printUserPrompt(prompt, true);
            return;
        }
        printUserPrompt(prompt, false);
        m_session->sendPrompt(prompt);
    }

    // ------------------------------------------------------------ commands

    void runCommand(const QString &line)
    {
        const QStringList words = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QString cmd = words.first();
        const QStringList args = words.mid(1);
        if (cmd == QLatin1String("/help")) {
            showHelp();
        } else if (cmd == QLatin1String("/exit") || cmd == QLatin1String("/quit")) {
            quit(ExitSuccess);
        } else if (cmd == QLatin1String("/model")) {
            commandModel(args);
        } else if (cmd == QLatin1String("/effort")) {
            commandEffort(args);
        } else if (cmd == QLatin1String("/permissions")) {
            commandPermissions(args);
        } else if (cmd == QLatin1String("/plan")) {
            commandPermissions({QStringLiteral("plan")});
        } else if (cmd == QLatin1String("/diff")) {
            commandDiff(args);
        } else if (cmd == QLatin1String("/usage")) {
            commandUsage(args);
        } else if (cmd == QLatin1String("/compact")) {
            QString why;
            if (!args.isEmpty())
                error(QStringLiteral("/compact takes no arguments."));
            else if (!m_session || m_session->state() == AgentSession::State::Ended)
                error(QStringLiteral("No runtime is running."));
            else if (!m_session->requestCompact(&why))
                error(why);
            else
                note(QStringLiteral("Compacting context…"));
        } else if (cmd == QLatin1String("/clear")) {
            commandClear();
        } else {
            error(QStringLiteral("Unknown command %1. /help lists the commands; start a message with // to send it "
                                 "with a leading /.").arg(cmd));
        }
    }

    void showHelp()
    {
        const QStringList lines{
            QStringLiteral("Commands"),
            QStringLiteral("  /model [NAME]              list the models %1 offers, or switch between turns").arg(rt()),
            QStringLiteral("  /effort [LEVEL|default]    show or change reasoning effort between turns"),
            QStringLiteral("  /permissions [MODE]        show or change the permission mode between turns"),
            QStringLiteral("  /plan                      switch to Plan mode"),
            QStringLiteral("  /diff [tree] [N|PATH|all]  Session diff since start; tree: the Git working tree"),
            QStringLiteral("  /usage                     show live usage limits and how much is left"),
            QStringLiteral("  /compact                   compact the current context between turns"),
            QStringLiteral("  /clear                     start a new conversation (the diff baseline stays)"),
            QStringLiteral("  /exit                      leave (also Ctrl+D on an empty prompt)"),
            QStringLiteral("Keys"),
            QStringLiteral("  Enter sends · Alt+Enter, Ctrl+J or a trailing \\ adds a line · Up/Down: history"),
            QStringLiteral("  Tab completes slash commands and arguments · Up/Down selects · Esc closes suggestions"),
            QStringLiteral("  Ctrl+C interrupts a turn (twice: stop the runtime), clears the prompt, or exits when pressed twice"),
            QStringLiteral("  On an approval: y / n / a answer at once and keep what you typed"),
            QStringLiteral("Messages typed during a turn are sent when it ends."),
        };
        QStringList rows;
        for (const QString &l : lines) {
            if (l.startsWith(QLatin1String("  /")))
                rows << QStringLiteral("  ") + m_completer.styleInputRow(l.mid(2));
            else if (l.startsWith(QLatin1Char(' ')))
                rows << l;
            else
                rows << sgr(style::bold) + l;
        }
        printRows(rows);
    }

    void commandEffort(const QStringList &args)
    {
        if (args.isEmpty()) {
            const QList<ReasoningEffort> allowed = activeSupportedEfforts();
            QStringList rows;
            rows << sgr(style::bold) + QStringLiteral("Reasoning effort: ") + sgr(style::reset)
                        + (m_effort ? reasoningEffortName(*m_effort) : QStringLiteral("default (model default)"));
            const QString defaultStatus = !m_effort
                ? QString(sgr(style::green) + QStringLiteral("current") + sgr(style::reset) + sgr(style::dim)
                          + QStringLiteral(" · let the model decide"))
                : QString(sgr(style::dim) + QStringLiteral("let the model decide"));
            rows << QStringLiteral("  %1  %2").arg(QStringLiteral("default"), -10).arg(defaultStatus);
            for (const QString &name : reasoningEffortNames()) {
                const ReasoningEffort e = *parseReasoningEffort(name);
                const bool supported = allowed.contains(e);
                const bool current = m_effort && *m_effort == e;
                QString status;
                if (!supported)
                    status = sgr(style::dim) + QStringLiteral("unavailable for active model");
                else if (current)
                    status = sgr(style::green) + QStringLiteral("current") + sgr(style::reset) + sgr(style::dim)
                        + QStringLiteral(" · ") + effortDescription(e);
                else
                    status = sgr(style::dim) + effortDescription(e);
                rows << QStringLiteral("  %1  %2").arg(name, -10).arg(status);
            }
            rows << sgr(style::dim) + QStringLiteral("Change it between turns: /effort LEVEL (or /effort default)");
            printRows(rows);
            return;
        }
        std::optional<ReasoningEffort> target;
        if (args.first() != QLatin1String("default")) {
            target = parseReasoningEffort(args.first());
            if (!target) {
                error(QStringLiteral("/effort: unknown level \"%1\" (expected default, %2)")
                          .arg(args.first(), reasoningEffortNames().join(QStringLiteral(", "))));
                return;
            }
        }
        if (!m_session || m_session->state() == AgentSession::State::Ended) {
            m_effort = target;
            note(QStringLiteral("Reasoning effort for the next conversation: %1")
                     .arg(m_effort ? reasoningEffortName(*m_effort) : QStringLiteral("default")));
            return;
        }
        QString err;
        if (!m_session->requestEffort(target, &err))
            error(QStringLiteral("/effort: ") + err);
    }

    void commandModel(const QStringList &args)
    {
        if (!m_session || m_session->state() == AgentSession::State::Starting) {
            error(QStringLiteral("%1 is still starting.").arg(rt()));
            return;
        }
        if (args.isEmpty()) {
            QStringList rows;
            rows << sgr(style::bold) + QStringLiteral("Model: ") + sgr(style::reset) + currentModel();
            if (!m_session->modelsReported() || m_session->models().isEmpty()) {
                rows << sgr(style::dim)
                            + QStringLiteral("%1 did not report which models it offers, so /model cannot change it in ").arg(rt()) + QStringLiteral(""
                                             "this session. Start licode with --model NAME instead.");
            } else {
                for (const ClaudeModelInfo &m : m_session->models()) {
                    QString desc = m.displayName;
                    if (!m.description.isEmpty())
                        desc += QStringLiteral(" · ") + m.description;
                    rows << QStringLiteral("  %1  %2").arg(m.value, -26).arg(sgr(style::dim) + sanitizeForTerminal(desc));
                }
                rows << sgr(style::dim) + QStringLiteral("Change it between turns: /model NAME");
            }
            printRows(rows);
            return;
        }
        QString why;
        if (m_session->requestModel(args.first(), &why))
            m_chosenModel = args.first();
        else
            error(QStringLiteral("/model: ") + why);
    }

    QString modeAvailability(PermissionMode m) const
    {
        return interactiveModeUnavailableReason(m_launch.runtime, m, m_launch.config);
    }

    void commandPermissions(const QStringList &args)
    {
        if (args.isEmpty()) {
            QStringList rows;
            rows << sgr(style::bold) + QStringLiteral("Permission mode: ") + sgr(style::reset) + modeTitle(m_mode);
            for (const QString &name : permissionModeNames()) {
                const PermissionMode m = *parsePermissionMode(name);
                const QString why = modeAvailability(m);
                rows << QStringLiteral("  %1  %2").arg(name, -13).arg(
                    why.isEmpty() ? (m == m_mode ? sgr(style::green) + QStringLiteral("current") : QStringLiteral("available"))
                                  : sgr(style::dim) + QStringLiteral("unavailable: ") + why);
            }
            rows << sgr(style::dim) + QStringLiteral("Change it between turns: /permissions MODE (or /plan)");
            printRows(rows);
            return;
        }
        const auto mode = parsePermissionMode(args.first());
        if (!mode) {
            error(QStringLiteral("/permissions: unknown mode \"%1\" (expected %2)")
                      .arg(args.first(), permissionModeNames().join(QStringLiteral(", "))));
            return;
        }
        const QString why = modeAvailability(*mode);
        if (!why.isEmpty()) {
            error(QStringLiteral("/permissions: %1 is unavailable: %2").arg(permissionModeName(*mode), why));
            return;
        }
        if (!m_session || m_session->state() == AgentSession::State::Ended) {
            // Applied when the next conversation starts.
            m_mode = *mode;
            note(QStringLiteral("Permission mode for the next conversation: %1").arg(modeTitle(m_mode)));
            return;
        }
        QString error;
        if (!m_session->requestMode(*mode, &error))
            this->error(QStringLiteral("/permissions: ") + error);
    }

    void commandUsage(const QStringList &args)
    {
        if (!args.isEmpty()) {
            error(QStringLiteral("/usage takes no arguments."));
            return;
        }
        if (!m_session || m_session->state() == AgentSession::State::Ended) {
            error(QStringLiteral("%1 is not running. /clear starts a new conversation.").arg(rt()));
            return;
        }
        QString err;
        if (!m_session->requestUsage(&err)) {
            error(QStringLiteral("/usage: ") + err);
            return;
        }
        note(QStringLiteral("Fetching usage…"));
    }

    void onUsageReceived(const ClaudeUsageReport &report)
    {
        QStringList rows;
        QString header = QStringLiteral("Usage");
        if (!report.subscriptionType.isEmpty()) {
            QString plan = sanitizeForTerminal(report.subscriptionType);
            if (!plan.isEmpty())
                plan[0] = plan.at(0).toUpper();
            header += QStringLiteral(" (%1)").arg(plan);
        }
        rows << sgr(style::bold) + header;

        if (!report.rateLimitsAvailable) {
            const QString why = report.rateLimitsUnavailableReason.isEmpty()
                ? QStringLiteral("not reported for this account")
                : sanitizeForTerminal(report.rateLimitsUnavailableReason);
            rows << QStringLiteral("  ") + sgr(style::dim) + QStringLiteral("Rate limits unavailable: ") + why;
        } else if (report.limits.isEmpty()) {
            rows << QStringLiteral("  ") + sgr(style::dim) + QStringLiteral("No rate limits reported.");
        } else {
            for (const ClaudeUsageLimit &lim : report.limits) {
                const double used = std::clamp(lim.usedPercent, 0.0, 100.0);
                const double left = std::clamp(100.0 - used, 0.0, 100.0);
                const int barWidth = 20;
                const int filled = std::clamp(int(qRound(used / 100.0 * barWidth)), 0, barWidth);
                const QString bar = QString(filled, QChar(0x2588)) + QString(barWidth - filled, QChar(0x2591));
                const char *color = style::green;
                if (lim.severity == QLatin1String("critical") || used >= 90.0)
                    color = style::red;
                else if (lim.severity == QLatin1String("warning") || used >= 75.0)
                    color = style::yellow;
                const bool precise = lim.hasPrecise && std::abs(used - std::round(used)) >= 0.05;
                QString detail = QStringLiteral("%1%2%3 used · %4 left")
                                     .arg(sgr(color), formatPercent(used, precise), sgr(style::reset),
                                          formatPercent(left, precise));
                const QString reset = formatResetTime(lim.resetsAt);
                if (!reset.isEmpty())
                    detail += sgr(style::dim) + QStringLiteral(" · ") + reset;
                rows << QStringLiteral("  %1  %2[%3]%4  %5")
                            .arg(usageLimitLabel(lim), -18)
                            .arg(sgr(color), bar, sgr(style::reset), detail);
            }
        }

        if (report.credits) {
            const UsageCredits &c = *report.credits;
            const QString balance = c.unlimited ? QStringLiteral("unlimited")
                : !c.balance.isEmpty() ? sanitizeForTerminal(c.balance)
                : c.hasCredits ? QStringLiteral("available") : QStringLiteral("0");
            rows << QStringLiteral("  %1  %2").arg(QStringLiteral("Credits"), -18).arg(balance);
        }

        if (report.extraUsage) {
            const ClaudeExtraUsage &eu = *report.extraUsage;
            QString extraLine;
            if (!eu.enabled) {
                extraLine = sgr(style::dim) + QStringLiteral("disabled");
                if (!eu.disabledReason.isEmpty())
                    extraLine += QStringLiteral(" (%1)").arg(sanitizeForTerminal(eu.disabledReason));
            } else if (eu.usedAmount && eu.limitAmount) {
                const double remaining = std::max(0.0, *eu.limitAmount - *eu.usedAmount);
                extraLine = QStringLiteral("%1 / %2 (%3 left)")
                                .arg(formatMoney(*eu.usedAmount, eu.currency),
                                     formatMoney(*eu.limitAmount, eu.currency),
                                     formatMoney(remaining, eu.currency));
                if (eu.spendLimitReached)
                    extraLine += QStringLiteral(" · ") + sgr(style::red) + QStringLiteral("limit reached");
            } else if (eu.usedAmount) {
                extraLine = QStringLiteral("%1 used").arg(formatMoney(*eu.usedAmount, eu.currency));
            } else {
                extraLine = QStringLiteral("enabled");
            }
            rows << QStringLiteral("  %1  %2").arg(QStringLiteral("Extra usage"), -18).arg(extraLine);
        }

        if (report.hasSessionCost) {
            rows << QStringLiteral("  %1  %2%3")
                        .arg(QStringLiteral("This session"), -18)
                        .arg(formatMoney(report.sessionCostUsd, QStringLiteral("USD")),
                             sgr(style::dim) + QStringLiteral(" (estimated by %1)").arg(rt()));
        }

        printRows(rows);
        render();
    }

    void commandClear()
    {
        if (m_session && m_session->isTurnActive()) {
            error(QStringLiteral("/clear: a turn is running; interrupt it first (Ctrl+C)."));
            return;
        }
        if (m_session) {
            m_session->disconnect(this);
            m_session->stop();
            m_session.release()->deleteLater();
        }
        m_approvals.clear();
        m_questionAnswers = {};
        m_planFeedback = false;
        m_questionEditor.setText({});
        m_queue.clear();
        m_toolNames.clear();
        flushPartial();
        printRows({sgr(style::bold) + QStringLiteral("New conversation.") + sgr(style::reset) + sgr(style::dim)
                   + QStringLiteral(" The Session diff still compares with the start of this Licode session.")});
        startSession();
    }

    void commandDiff(const QStringList &argsIn)
    {
        QStringList args = argsIn;
        bool tree = false;
        if (!args.isEmpty() && (args.first() == QLatin1String("tree") || args.first() == QLatin1String("session"))) {
            tree = args.takeFirst() == QLatin1String("tree");
        }
        if (m_trustPrompt) {
            error(QStringLiteral("/diff: the session has not started."));
            return;
        }
        const DiffView view = tree ? m_baseline.workingTreeView() : m_baseline.sessionView();
        auto &cache = tree ? m_lastTreeFiles : m_lastSessionFiles;
        cache.clear();
        QSet<QString> seenPaths;
        for (const FileChange &f : view.files) {
            if (!seenPaths.contains(f.path)) {
                seenPaths.insert(f.path);
                cache.append({f.path, f.status});
            }
        }
        const int width = m_screen.contentWidth();
        if (args.isEmpty()) {
            printRows(renderDiffOverview(view, width));
            return;
        }
        const QString which = args.join(QLatin1Char(' '));
        QList<FileChange> files;
        if (which == QLatin1String("all")) {
            files = view.files;
        } else {
            bool isNumber = false;
            const int n = which.toInt(&isNumber);
            if (isNumber && n >= 1 && n <= view.files.size()) {
                files << view.files.at(n - 1);
            } else {
                QString rel = which;
                if (rel.startsWith(QLatin1String("./")))
                    rel = rel.mid(2);
                // Paths are relative to the work tree; accept launch-folder-relative too.
                const QString fromLaunch = QDir(m_root).relativeFilePath(QDir(m_launch.project.launchDir).absoluteFilePath(rel));
                for (const FileChange &f : view.files) {
                    if (f.path == rel || f.path == fromLaunch)
                        files << f;
                }
            }
        }
        if (files.isEmpty()) {
            if (!view.available)
                printRows(renderDiffOverview(view, width));
            else
                error(QStringLiteral("/diff: no changed file \"%1\" in the %2 view (/diff%3 lists them)")
                          .arg(which, view.name, tree ? QStringLiteral(" tree") : QString()));
            return;
        }
        for (const FileChange &f : files)
            printRows(renderFileDiff(f, width));
    }

    // ------------------------------------------------------------- session

    void onReady()
    {
        m_everReady = true;
        if (!m_initialSent && !m_req.prompt.trimmed().isEmpty()) {
            m_initialSent = true;
            printUserPrompt(m_req.prompt, false);
            m_session->sendPrompt(m_req.prompt);
        }
        sendQueued();
        m_completer.update(m_editor.text(), m_editor.cursor());
        render();
    }

    void sendQueued()
    {
        if (!m_queue.isEmpty() && m_approvals.isEmpty() && m_session && m_session->state() == AgentSession::State::Idle) {
            const QString next = m_queue.takeFirst();
            m_session->sendPrompt(next);
        }
    }

    void onEvent(const Event &e)
    {
        switch (e.type) {
        case EventType::TextDelta:
            appendStream(e.data.value(QStringLiteral("text")).toString());
            break;
        case EventType::Text:
            if (e.data.value(QStringLiteral("streamed")).toBool()) {
                flushPartial();
            } else {
                flushPartial();
                printText(e.data.value(QStringLiteral("text")).toString());
            }
            break;
        case EventType::Compaction: {
            flushPartial();
            QString message = QStringLiteral("Context compacted (%1)").arg(e.data.value(QStringLiteral("trigger")).toString());
            if (e.data.contains(QStringLiteral("tokens_before")) && e.data.contains(QStringLiteral("tokens_after")))
                message += QStringLiteral(" · %1 → %2 tokens").arg(e.data.value(QStringLiteral("tokens_before")).toInteger())
                    .arg(e.data.value(QStringLiteral("tokens_after")).toInteger());
            note(message);
            break;
        }
        case EventType::ToolCall: {
            flushPartial();
            const QString tool = e.data.value(QStringLiteral("tool")).toString();
            m_toolNames.insert(e.data.value(QStringLiteral("tool_use_id")).toString(), tool);
            printRows({sgr(style::cyan) + QStringLiteral("● ") + sgr(style::bold) + sanitizeForTerminal(tool)
                       + sgr(style::reset) + QStringLiteral(" ")
                       + sanitizeForTerminal(toolSummary(tool, e.data.value(QStringLiteral("input")).toObject()))});
            break;
        }
        case EventType::ToolResult:
            printToolResult(e.data);
            break;
        case EventType::ApprovalDenied:
            if (e.data.value(QStringLiteral("decided_by")).toString() == QLatin1String("claude")) {
                const QString reason = e.data.value(QStringLiteral("reason")).toString();
                printRows({sgr(style::yellow) + QStringLiteral("  ⎿ denied by %1").arg(rt())
                           + (reason.isEmpty() ? QString() : QStringLiteral(": ") + sanitizeForTerminal(reason))});
            }
            break;
        default:
            break;
        }
        render();
    }

    void onTurnFinished(const ClaudeTurnOutcome &o)
    {
        flushPartial();
        if (o.status == QLatin1String("interrupted")) {
            printRows({sgr(style::yellow) + QStringLiteral("⏹ Interrupted.")});
        } else if (o.status != QLatin1String("success")) {
            error(o.errorMessage.isEmpty() ? QStringLiteral("The turn ended with an error.") : o.errorMessage);
        }
        printRows({QString()});
        sendQueued();
        m_completer.update(m_editor.text(), m_editor.cursor());
        render();
    }

    void onEnded(int code, const QString &message)
    {
        flushPartial();
        m_approvals.clear();
        m_questionAnswers = {};
        m_planFeedback = false;
        m_questionEditor.setText({});
        if (!m_everReady) {
            // Claude never became ready: leave with the headless exit code.
            m_finalMessage = message.isEmpty() ? QStringLiteral("%1 stopped during startup").arg(rt()) : message;
            const QStringList tail = m_session ? m_session->stderrTail() : QStringList();
            for (const QString &l : tail)
                m_finalMessage += QStringLiteral("\n  claude: ") + l;
            quit(code == 0 ? int(ExitBackendUnavailable) : code);
            return;
        }
        error(QStringLiteral("%1 stopped: %2").arg(rt(), message.isEmpty() ? QStringLiteral("no reason given") : message));
        note(QStringLiteral("/clear starts a new conversation; /diff still works; /exit leaves."));
        render();
    }

    // ----------------------------------------------------------- approvals

    QList<Choice> choicesFor(const ClaudeApproval &a) const { return approvalOptions(a); }

    void onApproval(const ClaudeApproval &a)
    {
        flushPartial();
        QStringList rows;
        rows << sgr(style::yellow) + sgr(style::bold) + QStringLiteral("? ") + QStringLiteral("%1 asks to use ").arg(rt())
                    + sanitizeForTerminal(a.tool) + sgr(style::reset)
                    + (a.description.isEmpty() ? QString() : sgr(style::dim) + QStringLiteral(" · ") + sanitizeForTerminal(a.description));
        for (const QString &line : approvalDetails(a))
            rows << line;
        if (!a.decisionReason.isEmpty())
            rows << sgr(style::dim) + QStringLiteral("    reason: ") + sanitizeForTerminal(a.decisionReason);
        for (const QString &s : a.otherSuggestions)
            rows << sgr(style::dim) + QStringLiteral("    not offered (Licode does not change Claude's settings): ")
                        + sanitizeForTerminal(s);
        printWrappedRows(rows);
        m_approvals << a;
        render();
    }

    void handleQuestionKey(const Key &k)
    {
        const Approval a = m_approvals.constFirst();
        const QJsonArray questions = a.input.value(QStringLiteral("questions")).toArray();
        if (!questionsAnswerable(a)) {
            // Nothing to answer: only Esc skips, so typing doesn't dismiss it.
            if (k.type == Key::Escape)
                answerApproval(choicesFor(a).last());
            else if (k.type == Key::Control && k.ctrl == 'c')
                ctrlC();
            return;
        }
        const QJsonObject q = questions.at(m_questionAnswers.size()).toObject();
        if (k.type == Key::Escape) {
            m_questionAnswers = {};
            m_questionEditor.setText({});
            answerApproval(choicesFor(a).last());
        } else if (k.type == Key::Control && k.ctrl == 'c') {
            ctrlC();
        } else if (k.type == Key::Text || k.type == Key::Paste) {
            m_questionEditor.insert(k.text);
        } else if (k.type == Key::Backspace) {
            m_questionEditor.backspace();
        } else if (k.type == Key::Enter) {
            const QString text = m_questionEditor.text().trimmed();
            if (text.isEmpty() || text.size() > 32768)
                return;
            QJsonArray values;
            const auto options = q.value(QStringLiteral("options")).toArray();
            const QStringList parts = q.value(QStringLiteral("multiSelect")).toBool()
                ? text.split(QLatin1Char(',')) : QStringList{text};
            bool allNumbers = !options.isEmpty();
            for (const QString &part : parts) {
                bool ok = false;
                const int number = part.trimmed().toInt(&ok);
                if (!ok || number < 1 || number > options.size() || values.contains(number - 1)) {
                    allNumbers = false;
                    break;
                }
                values.append(number - 1);
            }
            if (!allNumbers) {
                if (!questionAllowsCustomText(q)) {
                    note(QStringLiteral("Enter option numbers listed for this question."));
                    return;
                }
                values = QJsonArray{text};
            }
            m_questionAnswers.append(values);
            m_questionEditor.setText({});
            if (m_questionAnswers.size() == questions.size()) {
                const QJsonArray answers = m_questionAnswers;
                m_questionAnswers = {};
                if (!questionAnswers(a, answers)) {
                    note(QStringLiteral("Invalid answers. Please answer the questions again."));
                    return;
                }
                m_approvals.takeFirst();
                printRows({sgr(style::green) + QStringLiteral("  ✓ Answers submitted")});
                m_session->answer(a.requestId, ApprovalChoice::Allow, PermissionMode::Manual, answers);
            }
        }
    }

    void answerApproval(const Choice &c, const QString &message = {})
    {
        const ClaudeApproval a = m_approvals.takeFirst();
        m_planFeedback = false;
        QString what = message.isEmpty() ? c.label : QStringLiteral("revise plan: %1").arg(sanitizeForTerminal(message));
        printRows({(c.choice == ApprovalChoice::Deny ? sgr(style::red) + QStringLiteral("  ✗ ") : sgr(style::green) + QStringLiteral("  ✓ "))
                   + what});
        m_session->answer(a.requestId, c.choice, c.mode, {}, message);
        sendQueued();
        render();
    }

    // r on a plan: one line of feedback, sent with "keep planning".
    void handlePlanFeedbackKey(const Key &k)
    {
        if (k.type == Key::Escape) {
            m_planFeedback = false;
            m_questionEditor.setText({});
        } else if (k.type == Key::Control && k.ctrl == 'c') {
            ctrlC();
            return;
        } else if (k.type == Key::Text || k.type == Key::Paste) {
            m_questionEditor.insert(k.text);
        } else if (k.type == Key::Backspace) {
            m_questionEditor.backspace();
        } else if (k.type == Key::Enter) {
            const QString text = m_questionEditor.text().trimmed();
            if (text.isEmpty() || text.size() > 20000)
                return;
            const QList<Choice> choices = choicesFor(m_approvals.constFirst());
            for (const Choice &c : choices) {
                if (c.choice == ApprovalChoice::Deny) {
                    m_questionEditor.setText({});
                    answerApproval(c, text);
                    return;
                }
            }
            return;
        }
        render();
    }

    void onApprovalClosed(const QString &id, const QString &reason)
    {
        for (qsizetype i = 0; i < m_approvals.size(); ++i) {
            if (m_approvals.at(i).requestId == id) {
                if (i == 0) {
                    m_questionAnswers = {};
                    m_planFeedback = false;
                    m_questionEditor.setText({});
                }
                m_approvals.removeAt(i);
                if (reason != QLatin1String("turn_ended") && reason != QLatin1String("runtime_exited"))
                    printRows({sgr(style::dim) + QStringLiteral("  approval request cancelled")
                               + (reason == QLatin1String("cancelled_by_runtime") ? QStringLiteral(" by %1").arg(rt()) : QString())});
                else
                    printRows({sgr(style::dim) + QStringLiteral("  approval request closed")});
                break;
            }
        }
        render();
    }

    QString rel(const QString &path) const
    {
        if (path.isEmpty())
            return path;
        const QString base = m_launch.project.launchDir;
        if (path.startsWith(base + QLatin1Char('/')))
            return path.mid(base.size() + 1);
        return tildePath(path);
    }

    QString toolSummary(const QString &tool, const QJsonObject &in) const
    {
        auto s = [&in](const char *k) { return in.value(QLatin1StringView(k)).toString(); };
        QString out;
        if (tool == QLatin1String("Bash") || tool == QLatin1String("command"))
            out = s("command").section(QLatin1Char('\n'), 0, 0);
        else if (in.value(QStringLiteral("paths")).isArray()) { // Codex file changes
            QStringList paths;
            for (const QJsonValue &p : in.value(QStringLiteral("paths")).toArray())
                paths << rel(p.toString());
            out = paths.join(QStringLiteral(", "));
        }
        else if (in.contains(QStringLiteral("file_path")))
            out = rel(s("file_path"));
        else if (in.contains(QStringLiteral("notebook_path")))
            out = rel(s("notebook_path"));
        else if (in.contains(QStringLiteral("pattern")))
            out = s("pattern") + (in.contains(QStringLiteral("path")) ? QStringLiteral(" in ") + rel(s("path")) : QString());
        else if (in.contains(QStringLiteral("url")))
            out = s("url");
        else if (in.contains(QStringLiteral("query")) && (tool != QLatin1String("web_search") || !s("query").isEmpty()))
            out = s("query");
        else if (tool == QLatin1String("web_search") && in.value(QStringLiteral("queries")).isArray()) {
            QStringList queries;
            for (const QJsonValue &query : in.value(QStringLiteral("queries")).toArray())
                queries << query.toString();
            out = queries.join(QStringLiteral(", "));
        }
        else if (in.contains(QStringLiteral("description")))
            out = s("description");
        return elide(sanitizeForTerminal(out), qMax(20, m_screen.contentWidth() - displayWidth(tool) - 3));
    }

    QStringList approvalDetails(const ClaudeApproval &a) const
    {
        QStringList rows;
        const QJsonObject &in = a.input;
        auto s = [&in](const char *k) { return in.value(QLatin1StringView(k)).toString(); };
        auto block = [&rows](const QString &text, const char *color, const QString &mark, int maxLines) {
            // A final newline ends the last line; it does not start another.
            const QString body = text.endsWith(QLatin1Char('\n')) ? text.chopped(1) : text;
            const QStringList lines = sanitizeForTerminal(body).split(QLatin1Char('\n'));
            for (int i = 0; i < lines.size() && i < maxLines; ++i)
                rows << sgr(color) + QStringLiteral("    ") + mark + lines.at(i);
            if (lines.size() > maxLines)
                rows << sgr(style::dim) + QStringLiteral("    … %1 more lines").arg(lines.size() - maxLines);
        };
        if (a.tool == QLatin1String("Bash") || a.tool == QLatin1String("command") || a.tool == QLatin1String("run_command")) {
            block(s("command"), style::bold, QStringLiteral("$ "), 20);
            if ((a.runtime == Runtime::Codex || a.runtime == Runtime::Gemini || a.runtime == Runtime::Local)
                && !a.decisionReason.isEmpty())
                rows << sgr(style::dim) + QStringLiteral("    ") + sanitizeForTerminal(a.decisionReason);
        } else if (a.tool == QLatin1String("Edit") || a.tool == QLatin1String("edit_file")) {
            const QString path = a.tool == QLatin1String("edit_file") ? s("path") : s("file_path");
            rows << QStringLiteral("    ") + sanitizeForTerminal(rel(path))
                        + (in.value(QStringLiteral("replace_all")).toBool() ? sgr(style::dim) + QStringLiteral(" (every occurrence)")
                                                                            : QString());
            block(a.tool == QLatin1String("edit_file") ? s("old_text") : s("old_string"), style::red, QStringLiteral("- "), 12);
            block(a.tool == QLatin1String("edit_file") ? s("new_text") : s("new_string"), style::green, QStringLiteral("+ "), 12);
        } else if (a.tool == QLatin1String("Write") || a.tool == QLatin1String("write_file")) {
            const QString content = s("content");
            const QString path = a.tool == QLatin1String("write_file") ? s("path") : s("file_path");
            rows << QStringLiteral("    ") + sanitizeForTerminal(rel(path))
                        + sgr(style::dim) + QStringLiteral(" (%1 lines)")
                                 .arg(content.count(QLatin1Char('\n')) + (content.isEmpty() || content.endsWith(QLatin1Char('\n')) ? 0 : 1));
            block(content, style::green, QStringLiteral("+ "), 12);
        } else if (a.tool == QLatin1String("ExitPlanMode")) {
            block(s("plan"), style::reset, QString(), 200);
        } else if (isQuestionRequest(a)) {
            for (const QJsonValue &q : in.value(QStringLiteral("questions")).toArray()) {
                const QJsonObject qo = q.toObject();
                rows << QStringLiteral("    ") + sanitizeForTerminal(qo.value(QStringLiteral("question")).toString());
                int number = 0;
                for (const QJsonValue &o : qo.value(QStringLiteral("options")).toArray()) {
                    const QJsonObject option = o.toObject();
                    rows << sgr(style::dim) + QStringLiteral("      %1. ").arg(++number)
                                + sanitizeForTerminal(option.value(QStringLiteral("label")).toString())
                                + QStringLiteral(" — ") + sanitizeForTerminal(option.value(QStringLiteral("description")).toString());
                }
            }
        } else {
            const QString summary = toolSummary(a.tool, in);
            if (!summary.isEmpty())
                rows << QStringLiteral("    ") + summary;
            else
                block(QString::fromUtf8(QJsonDocument(in).toJson(QJsonDocument::Compact)).left(600), style::dim, QString(), 6);
        }
        return rows;
    }

    void printToolResult(const QJsonObject &d)
    {
        flushPartial();
        if (d.value(QStringLiteral("input")).isObject()) {
            const QString summary = toolSummary(d.value(QStringLiteral("tool")).toString(), d.value(QStringLiteral("input")).toObject());
            if (!summary.isEmpty())
                printRows({sgr(style::dim) + QStringLiteral("  ") + summary});
        }
        const bool isError = d.value(QStringLiteral("is_error")).toBool();
        const QString content = d.value(QStringLiteral("content")).toString();
        QStringList lines = sanitizeForTerminal(content).split(QLatin1Char('\n'));
        while (!lines.isEmpty() && lines.constLast().trimmed().isEmpty())
            lines.removeLast();
        QString first = lines.isEmpty() ? QStringLiteral("(no output)") : lines.first();
        first = elide(first, qMax(20, m_screen.contentWidth() - 6));
        QString row = (isError ? sgr(style::red) : sgr(style::dim)) + QStringLiteral("  ⎿ ") + first;
        if (lines.size() > 1)
            row += sgr(style::dim) + QStringLiteral("  (+%1 lines)").arg(lines.size() - 1);
        if (d.value(QStringLiteral("truncated")).toBool())
            row += sgr(style::dim) + QStringLiteral(" (truncated)");
        printRows({row});
    }

    // -------------------------------------------------------------- output

    void printRows(const QStringList &rows)
    {
        m_screen.print(rows);
    }

    // Rows that may be wider than the terminal: wrapped as plain text with
    // a hanging indent (their styling is dropped).
    void printWrappedRows(const QStringList &rows)
    {
        static const QRegularExpression sgrRe(QStringLiteral("\x1b\\[[0-9;]*m"));
        QStringList out;
        for (const QString &r : rows) {
            if (displayWidth(r) <= m_screen.contentWidth()) {
                out << r;
                continue;
            }
            QString plain = r;
            plain.remove(sgrRe);
            const QStringList wrapped = wrapLine(plain, m_screen.contentWidth() - 4);
            for (qsizetype i = 0; i < wrapped.size(); ++i)
                out << (i == 0 ? wrapped.at(i) : QStringLiteral("    ") + wrapped.at(i));
        }
        m_screen.print(out);
    }

    void printText(const QString &text)
    {
        m_screen.printText(text);
    }

    void printUserPrompt(const QString &prompt, bool queued)
    {
        flushPartial();
        m_screen.printText(prompt, style::bold, sgr(style::cyan) + QStringLiteral("› "), QStringLiteral("  "));
        if (queued)
            printRows({sgr(style::dim) + QStringLiteral("  (queued: sent when the current turn ends)")});
    }

    void note(const QString &text)
    {
        m_screen.printText(text, style::dim);
    }

    void error(const QString &text)
    {
        m_screen.printText(Redactor::redact(text), style::red, QStringLiteral("✗ "), QStringLiteral("  "));
    }

    void appendStream(const QString &text)
    {
        m_partial += text;
        const qsizetype nl = m_partial.lastIndexOf(QLatin1Char('\n'));
        if (nl >= 0) {
            m_screen.printText(m_partial.left(nl));
            m_partial.remove(0, nl + 1);
        }
    }

    void flushPartial()
    {
        if (!m_partial.isEmpty()) {
            m_screen.printText(m_partial);
            m_partial.clear();
        }
    }

    QString currentModel() const
    {
        QString m = m_session ? m_session->model() : QString();
        if (m.isEmpty())
            m = m_chosenModel.isEmpty() ? m_req.model : m_chosenModel;
        return m.isEmpty() ? QStringLiteral("default model") : m;
    }

    void printHeader()
    {
        QStringList rows;
        rows << sgr(style::bold) + QStringLiteral("Licode ") + QStringLiteral(LICODE_VERSION) + sgr(style::reset)
                    + sgr(style::dim) + QStringLiteral(" · %1 ").arg(rt()) + m_launch.version + QStringLiteral(" · ")
                    + sanitizeForTerminal(tildePath(m_launch.project.launchDir));
        rows << sgr(style::dim)
                    + QStringLiteral("Restricted launch: the project's %1 configuration stays inactive. /help lists commands.").arg(rt());
        if (m_launch.versionStatus == VersionStatus::Unverified)
            rows << sgr(style::yellow) + unverifiedVersionNotice(m_launch.runtime, m_launch.version, m_launch.verifiedVersions);
        printRows(rows);
    }

    void printSources()
    {
        QStringList rows;
        rows << sgr(style::yellow) + sgr(style::bold) + QStringLiteral("This folder has configuration %1 would load:").arg(rt())
                    + sgr(style::reset);
        for (const ProjectSource &s : m_launch.sources)
            rows << QStringLiteral("  ") + sanitizeForTerminal(s.path) + sgr(style::dim) + QStringLiteral("  ") + s.kind
                        + (s.executable ? QStringLiteral(" (can run commands or change routing)") : QString());
        rows << sgr(style::dim)
                    + QStringLiteral("Open restricted keeps all of it inactive. Trust project is not available yet: it waits "
                                     "for a check of how project instructions can be loaded without their executable entries.");
        printWrappedRows(rows);
    }

    // ---------------------------------------------------------- live area

    QString stateText() const
    {
        if (m_trustPrompt)
            return QStringLiteral("not started");
        if (!m_session)
            return m_state;
        switch (m_session->state()) {
        case AgentSession::State::NotStarted:
        case AgentSession::State::Starting: return QStringLiteral("starting…");
        case AgentSession::State::Idle:
            if (!m_approvals.isEmpty())
                return QStringLiteral("plan ready · waiting for you");
            return m_queue.isEmpty() ? QStringLiteral("ready") : QStringLiteral("sending…");
        case AgentSession::State::Busy:
            return m_approvals.isEmpty() ? QStringLiteral("working · Ctrl+C interrupts") : QStringLiteral("waiting for you");
        case AgentSession::State::Interrupting: return QStringLiteral("interrupting…");
        case AgentSession::State::Ended: return QStringLiteral("stopped · /clear restarts");
        }
        return {};
    }

    void render()
    {
        if (m_quitting)
            return;
        const int width = m_screen.contentWidth();
        Screen::Live live;

        if (!m_partial.isEmpty()) {
            for (const QString &r : wrapLine(sanitizeForTerminal(m_partial), width))
                live.rows << r;
        }

        if (m_trustPrompt) {
            live.rows << sgr(style::bold) + elide(QStringLiteral("Enter: open restricted · q: cancel"), width);
            live.cursorRow = int(live.rows.size()) - 1;
            live.cursorColumn = qMin(width, displayWidth(live.rows.constLast()));
        } else if (!m_approvals.isEmpty() && isQuestionRequest(m_approvals.constFirst())) {
            const Approval &first = m_approvals.constFirst();
            const QJsonArray questions = first.input.value(QStringLiteral("questions")).toArray();
            const bool answerable = questionsAnswerable(first);
            const QJsonObject q = answerable ? questions.at(m_questionAnswers.size()).toObject() : QJsonObject{};
            if (!answerable) {
                live.rows << sgr(style::yellow) + elide(QStringLiteral("%1 sent a question Licode can't show · Esc skips").arg(rt()), width);
                live.cursorRow = int(live.rows.size()) - 1;
                live.cursorColumn = qMin(width, displayWidth(live.rows.constLast()));
            } else {
                live.rows << sgr(style::yellow) + QStringLiteral("Question %1/%2 · %3")
                    .arg(m_questionAnswers.size() + 1).arg(questions.size()).arg(sanitizeForTerminal(q.value(QStringLiteral("header")).toString()));
                for (const QString &row : wrapLine(sanitizeForTerminal(q.value(QStringLiteral("question")).toString()), width))
                    live.rows << row;
                const bool anyText = questionAllowsCustomText(q);
                const bool hasOptions = !q.value(QStringLiteral("options")).toArray().isEmpty();
                live.rows << elide(QStringLiteral("Enter %1 · Esc skips")
                    .arg(!hasOptions ? QStringLiteral("your answer")
                         : QStringLiteral("option number%1%2")
                               .arg(q.value(QStringLiteral("multiSelect")).toBool() ? QStringLiteral("s separated by commas") : QString(),
                                    anyText ? QStringLiteral(" or custom text") : QString())), width);
                const int top = int(live.rows.size());
                if (q.value(QStringLiteral("isSecret")).toBool()) {
                    live.rows << QStringLiteral("› ") + QString(m_questionEditor.text().size(), QLatin1Char('*'));
                    live.cursorRow = top;
                    live.cursorColumn = qMin(width, int(live.rows.constLast().size()));
                } else {
                    const auto layout = m_questionEditor.layout(QStringLiteral("› "), QStringLiteral("  "), width);
                    live.rows += layout.rows;
                    live.cursorRow = top + layout.cursorRow;
                    live.cursorColumn = layout.cursorColumn;
                }
            }
        } else if (!m_approvals.isEmpty() && m_planFeedback) {
            live.rows << sgr(style::yellow) + sgr(style::bold) + elide(QStringLiteral("What should %1 change in the plan?").arg(rt()), width);
            live.rows << elide(QStringLiteral("Enter sends · Esc back"), width);
            const int top = int(live.rows.size());
            const auto layout = m_questionEditor.layout(QStringLiteral("› "), QStringLiteral("  "), width);
            live.rows += layout.rows;
            live.cursorRow = top + layout.cursorRow;
            live.cursorColumn = layout.cursorColumn;
        } else {
            if (!m_approvals.isEmpty()) {
                const ClaudeApproval &a = m_approvals.constFirst();
                QStringList parts;
                for (const Choice &c : choicesFor(a))
                    parts << QStringLiteral("%1 %2").arg(c.key).arg(c.label);
                if (a.tool == QLatin1String("ExitPlanMode"))
                    parts << QStringLiteral("r revise");
                const QString head = a.tool == QLatin1String("ExitPlanMode")
                    ? QStringLiteral("Start implementing this plan?")
                    : QStringLiteral("Allow %1 %2?").arg(sanitizeForTerminal(a.tool), toolSummary(a.tool, a.input));
                live.rows << sgr(style::yellow) + sgr(style::bold) + elide(head, width);
                QString choices;
                for (const QString &p : parts) {
                    const QString piece = (choices.isEmpty() ? QString() : QStringLiteral(" · ")) + p;
                    if (displayWidth(QString(choices + piece)) > width) {
                        live.rows << sgr(style::yellow) + choices;
                        choices = p;
                    } else {
                        choices += piece;
                    }
                }
                live.rows << sgr(style::yellow) + choices;
            }
            const bool waiting = !m_approvals.isEmpty();
            const LineEditor::Layout layout = m_editor.layout(QStringLiteral("› "), QStringLiteral("  "), width);
            const int top = int(live.rows.size());
            for (int i = 0; i < layout.rows.size(); ++i) {
                QString row = layout.rows.at(i);
                if (i == 0) // colour the prompt marker and any leading slash command
                    row = (waiting ? sgr(style::dim) : sgr(style::cyan) + sgr(style::bold)) + row.left(2) + sgr(style::reset)
                        + m_completer.styleInputRow(row.mid(2));
                live.rows << row;
            }
            live.cursorRow = top + layout.cursorRow;
            live.cursorColumn = layout.cursorColumn;
            if (m_completer.isOpen()) {
                const int maxMenuRows = qBound(3, termio::rows() / 3, 8);
                live.rows += m_completer.render(width, maxMenuRows);
            }
        }

        // The pinned status line: project, runtime, model (and effort if set), mode, state.
        const QString project = QDir(m_launch.project.launchDir).dirName();
        const QString modelLabel = m_effort
            ? QStringLiteral("%1 (%2)").arg(currentModel(), reasoningEffortName(*m_effort))
            : currentModel();
        QString version = m_launch.version;
        if (m_launch.versionStatus == VersionStatus::Unverified)
            version += QStringLiteral(" (not verified)");
        QString status = QStringLiteral(" %1 · %2 %3 · %4 · %5 · %6 ")
                             .arg(project.isEmpty() ? QStringLiteral("/") : project, runtimeName(m_launch.runtime), version, modelLabel,
                                  modeTitle(m_mode), stateText());
        status = elide(sanitizeForTerminal(status), width);
        live.rows << sgr(style::inverse) + status + QString(qMax(0, width - displayWidth(status)), QLatin1Char(' '));
        m_screen.setLive(live);
    }

    Request m_req;
    RuntimeLaunch m_launch;

    QString rt() const { return runtimeTitle(m_launch.runtime); }
    Screen m_screen;
    LineEditor m_editor;
    LineEditor m_questionEditor;
    QJsonArray m_questionAnswers;
    // Typing feedback for the open plan approval (r), sent with "keep planning".
    bool m_planFeedback = false;
    CommandCompleter m_completer;
    InputDecoder m_decoder;
    QTimer m_escTimer;
    QEventLoop m_loop;
    std::unique_ptr<AgentSession> m_session;
    bool m_resumeUsed = false; // --resume applies to the first conversation only
    WorkspaceSnapshot m_baseline;
    DiffLimits m_limits;
    QString m_root;
    PermissionMode m_mode = PermissionMode::Manual;
    std::optional<ReasoningEffort> m_effort;
    QString m_chosenModel;
    QList<ClaudeApproval> m_approvals;
    QStringList m_queue;
    QHash<QString, QString> m_toolNames;
    QList<std::pair<QString, QString>> m_lastSessionFiles;
    QList<std::pair<QString, QString>> m_lastTreeFiles;
    QString m_partial;
    QString m_state;
    QString m_finalMessage;
    QElapsedTimer m_lastCtrlC;
    bool m_trustPrompt = false;
    bool m_quitting = false;
    bool m_everReady = false;
    bool m_initialSent = false;
    int m_exitCode = ExitSuccess;
};

} // namespace

int runInteractive(const Request &req)
{
    if (!::isatty(STDIN_FILENO) || !::isatty(STDOUT_FILENO)) {
        diagnostic(QStringLiteral("interactive use needs a terminal; use -p \"PROMPT\" for unattended runs"));
        return ExitInvalidArguments;
    }
    const Runtime runtime = chooseRuntime(req.runtime, req.model);
    RuntimeLaunch launch = prepareLaunch(runtime, req.directory, req.mode, true);
    if (!launch.ok()) {
        diagnostic(launch.message);
        return launch.code;
    }
    if (!req.resumeId.isEmpty()) {
        QString error;
        if (!findImportedSession(RuntimeStores::fromEnvironment(launch.environment.environment), runtime, req.resumeId, &error)) {
            diagnostic(error);
            return ExitInvalidArguments;
        }
    }
    InteractiveApp app(req, std::move(launch));
    return app.run();
}

} // namespace licode::cli
