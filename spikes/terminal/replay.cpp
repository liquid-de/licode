#include "replay.h"

#include <QFile>

void e07Log(const QString &line)
{
    const QByteArray path = qgetenv("LICODE_E07_LOG");
    if (path.isEmpty())
        return;
    QFile f(QString::fromLocal8Bit(path));
    if (f.open(QIODevice::Append | QIODevice::Text))
        f.write(line.toUtf8() + '\n');
}

static const char *kTurn1 =
    "I will read hello.txt and change the greeting. Reading the file now. "
    "The file contains one line. I need to edit it.";
static const char *kTurn1After = "The edit is complete. hello.txt now says hi.";
static const char *kLong =
    "Tides are the regular rise and fall of sea level caused by the gravitational pull of "
    "the Moon and the Sun and the rotation of the Earth. Most coastlines see two high tides "
    "and two low tides each lunar day. Spring tides happen near new and full moons, when the "
    "Sun and Moon align, and neap tides happen at the quarter moons. Local geography shapes "
    "the range: funnel shaped bays amplify it while enclosed seas barely notice it. Tidal "
    "currents move enormous volumes of water and can be harnessed for power.";

Replay::Replay(QObject *parent)
    : QObject(parent)
{
    const int ms = qEnvironmentVariableIntValue("LICODE_E07_WORD_MS");
    m_timer.setInterval(ms > 0 ? ms : 60);
    connect(&m_timer, &QTimer::timeout, this, &Replay::tick);
}

void Replay::startTurn(const QString &prompt)
{
    if (m_active)
        return;
    ++m_turn;
    e07Log(QStringLiteral("submit %1 %2").arg(m_turn).arg(prompt));
    m_active = true;
    m_pos = 0;
    if (m_turn == 1) {
        m_words = QString::fromLatin1(kTurn1).split(QLatin1Char(' '));
        m_approvalAt = m_words.size();
    } else {
        m_words = QString::fromLatin1(kLong).split(QLatin1Char(' '));
        m_approvalAt = -1;
    }
    m_timer.start();
}

void Replay::tick()
{
    if (m_pos == m_approvalAt) {
        m_timer.stop();
        m_pendingApproval = QStringLiteral("approval-1");
        e07Log(QStringLiteral("approval-requested"));
        Q_EMIT approvalRequested(QStringLiteral("Edit hello.txt: replace \"hello\" with \"hi\""),
                                 {QStringLiteral("allow"), QStringLiteral("deny")});
        return;
    }
    if (m_pos >= m_words.size()) {
        finish(QStringLiteral("completed"));
        return;
    }
    Q_EMIT textDelta((m_pos ? QStringLiteral(" ") : QString()) + m_words.at(m_pos));
    ++m_pos;
}

void Replay::answer(bool allow)
{
    if (m_pendingApproval.isEmpty())
        return;
    m_pendingApproval.clear();
    e07Log(QStringLiteral("answer %1").arg(allow ? QStringLiteral("allow") : QStringLiteral("deny")));
    m_words = QString::fromLatin1(allow ? kTurn1After : "The edit was denied. hello.txt is unchanged.")
                  .split(QLatin1Char(' '));
    m_pos = 0;
    m_approvalAt = -1;
    Q_EMIT textDelta(QStringLiteral("\n"));
    m_timer.start();
}

void Replay::interrupt()
{
    if (!m_active)
        return;
    m_timer.stop();
    if (!m_pendingApproval.isEmpty()) {
        m_pendingApproval.clear();
        Q_EMIT approvalCancelled();
    }
    e07Log(QStringLiteral("interrupt %1").arg(m_turn));
    finish(QStringLiteral("interrupted"));
}

void Replay::finish(const QString &status)
{
    m_timer.stop();
    m_active = false;
    e07Log(QStringLiteral("turn-finished %1 %2").arg(m_turn).arg(status));
    Q_EMIT turnFinished(status);
}
