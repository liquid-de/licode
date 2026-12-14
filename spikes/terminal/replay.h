// Shared recorded conversation for the E07 terminal prototypes.
//
// Both prototypes drive the same Replay on Qt's event loop, so differences in
// behavior come from the terminal layer alone. Turn 1 streams text, raises one
// approval request and finishes after the answer. Later turns stream a long
// reply that the user can interrupt.
//
// Every user-visible decision is appended to $LICODE_E07_LOG (one line each)
// so a pty driver can assert on behavior without parsing the screen.
#pragma once

#include <QObject>
#include <QStringList>
#include <QTimer>

class Replay : public QObject {
    Q_OBJECT
public:
    explicit Replay(QObject *parent = nullptr);

    bool turnActive() const { return m_active; }
    bool approvalPending() const { return !m_pendingApproval.isEmpty(); }

public Q_SLOTS:
    void startTurn(const QString &prompt);
    void answer(bool allow);
    void interrupt();

Q_SIGNALS:
    void textDelta(const QString &text);
    void approvalRequested(const QString &summary, const QStringList &choices);
    void approvalCancelled();
    void turnFinished(const QString &status);

private:
    void tick();
    void finish(const QString &status);

    QTimer m_timer;
    QStringList m_words;
    int m_pos = 0;
    int m_approvalAt = -1;
    int m_turn = 0;
    bool m_active = false;
    QString m_pendingApproval;
};

// Append one line to $LICODE_E07_LOG, if set.
void e07Log(const QString &line);
