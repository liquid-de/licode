// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QUrl>

class QNetworkReply;
class QTimer;

namespace licode {

struct OpenTerminalOptions {
    QString workingDirectory;
    QString openTerminalPath;
    QString openTerminalUrl;
    QString openTerminalApiKey;
    QProcessEnvironment environment;
};

// Extra limits for small-context models. 0 means no extra limit.
struct ToolLimits {
    qsizetype maxOutputChars = 0; // every tool result; the head and tail are kept
    int maxReadLines = 0;         // read_file without a range returns at most this many lines
    int maxOverwriteLines = 0;    // write_file refuses to replace a longer existing file
};

// Shortens text to at most maxChars characters plus one marker line
// "[... N characters omitted ...]", keeping about 2/3 from the start and 1/3
// from the end. Cuts at line boundaries where the kept parts contain one.
QString capToolOutput(const QString &text, qsizetype maxChars);

// Executes coding tools (read_file, list_files, search_files, write_file,
// edit_file, run_command) for OpenAICompatSession inside workingDirectory.
// Uses open-terminal when configured or available, with a safe built-in Qt
// fallback scoped to workingDirectory.
class OpenTerminalExecutor : public QObject
{
    Q_OBJECT
public:
    explicit OpenTerminalExecutor(const OpenTerminalOptions &options, QObject *parent = nullptr);
    ~OpenTerminalExecutor() override;

    static QJsonArray toolSchemas();
    static bool isReadOnlyTool(const QString &toolName);
    static bool isEditTool(const QString &toolName);
    static QString discoverOpenTerminal(const QString &overridePath = {});

    bool isPathInsideWorkspace(const QString &rawPath, QString *resolvedPath = nullptr) const;
    QString workingDirectory() const { return m_workingDir; }
    void setLimits(const ToolLimits &limits) { m_limits = limits; }

    void executeTool(const QString &callId, const QString &toolName, const QJsonObject &arguments);
    void cancelActive();
    void stop();

Q_SIGNALS:
    void toolFinished(const QString &callId, bool ok, const QString &output);

private:
    void executeReadFile(const QString &callId, const QJsonObject &args);
    void executeListFiles(const QString &callId, const QJsonObject &args);
    void executeSearchFiles(const QString &callId, const QJsonObject &args);
    void executeWriteFile(const QString &callId, const QJsonObject &args);
    void executeEditFile(const QString &callId, const QJsonObject &args);
    void executeRunCommand(const QString &callId, const QJsonObject &args);

    void runCommandViaQt(const QString &callId, const QString &command);
    void ensureOpenTerminalReady(const QString &callId, const QString &command);
    void probeOpenTerminalApi(const QString &callId, const QString &command, int attempt);
    void runCommandViaOpenTerminal(const QString &callId, const QString &command);

    void finishTool(const QString &callId, bool ok, const QString &output);

    OpenTerminalOptions m_options;
    ToolLimits m_limits;
    QString m_workingDir;
    QString m_openTerminalBin;

    QNetworkAccessManager m_nam;
    QProcess *m_otProcess = nullptr;
    QUrl m_otUrl;
    QString m_otApiKey;
    QString m_otExecPath;
    bool m_otChecked = false;
    bool m_otAvailable = false;

    QPointer<QProcess> m_activeProcess;
    QPointer<QNetworkReply> m_activeReply;
    QPointer<QTimer> m_activeTimer;
    QString m_activeCallId;
};

} // namespace licode
