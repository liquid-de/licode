// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"

#include <QObject>
#include <QString>

#include <memory>

class QTemporaryDir;

namespace licode {
struct UserConfig;
}

namespace licode::cli {

// Names a saved session after its first turn with one short request to the
// session's own runtime: Claude Haiku, Codex's default model at low effort,
// Gemini's default model, or the session's local model. Claude and Codex run
// tool-less (as far as the runtime allows) in an empty scratch folder, with
// no session persistence.
class SessionNamer final : public QObject
{
    Q_OBJECT

public:
    struct Request {
        Runtime runtime = Runtime::Claude;
        QString localModel; // the session's model, used for Runtime::Local
        QString prompt;     // the first user prompt
        QString reply;      // the first assistant reply, may be empty
    };

    explicit SessionNamer(QObject *parent);
    ~SessionNamer() override;

    // False (with `error`) when no request could be started.
    bool start(const UserConfig &config, const Request &request, QString *error);

    static QString systemPrompt(const QString &userRules);
    static QString userMessage(const QString &prompt, const QString &reply);
    // The first usable line of the model's answer as a one-line name of at
    // most kMaxNameChars, redacted. Empty when nothing usable is left.
    static QString cleanName(const QString &answer);

    static constexpr qsizetype kMaxNameChars = 60;

Q_SIGNALS:
    // Emitted once; `name` is empty when naming failed.
    void finished(const QString &name);

private:
    bool startClaude(const QString &system, const QString &message, QString *error);
    bool startCodex(const QString &system, const QString &message, QString *error);
    bool startApi(const UserConfig &config, const Request &request, const QString &system, const QString &message,
                  QString *error);
    void complete(const QString &answer);

    std::unique_ptr<QTemporaryDir> m_scratch;
    bool m_finished = false;
};

} // namespace licode::cli
