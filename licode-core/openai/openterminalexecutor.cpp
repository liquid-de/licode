// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "openai/openterminalexecutor.h"

#include "openai/openaicompatclient.h"
#include "redactor.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTimer>
#include <QUuid>

namespace licode {

namespace {

constexpr qint64 kMaxReadBytes = 256 * 1024;
constexpr qsizetype kMaxOutputChars = 128 * 1024;
constexpr int kMaxListEntries = 500;
constexpr int kMaxSearchMatches = 200;
constexpr int kCommandTimeoutMs = 60000;

QJsonObject makeToolSchema(const QString &name, const QString &description,
                           const QJsonObject &properties, const QStringList &required)
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"), QJsonObject{
             {QStringLiteral("name"), name},
             {QStringLiteral("description"), description},
             {QStringLiteral("parameters"), QJsonObject{
                  {QStringLiteral("type"), QStringLiteral("object")},
                  {QStringLiteral("properties"), properties},
                  {QStringLiteral("required"), QJsonArray::fromStringList(required)},
              }},
         }},
    };
}

bool shouldSkipDir(const QString &name)
{
    return name == QLatin1String(".git") || name == QLatin1String("node_modules")
        || name == QLatin1String(".hg") || name == QLatin1String(".svn");
}

quint16 pickEphemeralPort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0))
        return 0;
    const quint16 port = probe.serverPort();
    probe.close();
    return port;
}

} // namespace

QString capToolOutput(const QString &text, qsizetype maxChars)
{
    if (text.size() <= maxChars)
        return text;
    if (maxChars <= 0)
        return QStringLiteral("[... %1 characters omitted ...]").arg(text.size());
    QString head = text.left(maxChars * 2 / 3);
    QString tail = text.right(maxChars - head.size());
    if (const qsizetype nl = head.lastIndexOf(QLatin1Char('\n')); nl > 0)
        head.truncate(nl + 1);
    if (const qsizetype nl = tail.indexOf(QLatin1Char('\n')); nl >= 0 && nl < tail.size() - 1)
        tail.remove(0, nl + 1);
    if (!head.isEmpty() && head.back().isHighSurrogate())
        head.chop(1);
    if (!tail.isEmpty() && tail.front().isLowSurrogate())
        tail.remove(0, 1);
    const qsizetype omitted = text.size() - head.size() - tail.size();
    if (!head.isEmpty() && !head.endsWith(QLatin1Char('\n')))
        head += QLatin1Char('\n');
    return head + QStringLiteral("[... %1 characters omitted ...]\n").arg(omitted) + tail;
}

OpenTerminalExecutor::OpenTerminalExecutor(const OpenTerminalOptions &options, QObject *parent)
    : QObject(parent)
    , m_options(options)
{
    const QFileInfo fi(options.workingDirectory.isEmpty() ? QDir::currentPath() : options.workingDirectory);
    m_workingDir = fi.exists() ? fi.canonicalFilePath() : QDir::cleanPath(fi.absoluteFilePath());
    m_openTerminalBin = discoverOpenTerminal(options.openTerminalPath);
}

OpenTerminalExecutor::~OpenTerminalExecutor()
{
    stop();
}

QJsonArray OpenTerminalExecutor::toolSchemas()
{
    QJsonArray tools;
    tools.append(makeToolSchema(
        QStringLiteral("read_file"),
        QStringLiteral("Read a file in the project workspace. Each output line starts with its line number and \": \"; "
                       "that prefix is not part of the file. Pass start_line/end_line for large files."),
        QJsonObject{
            {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                 {QStringLiteral("description"), QStringLiteral("Relative or absolute path to the file.")}}},
            {QStringLiteral("start_line"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                                                       {QStringLiteral("description"), QStringLiteral("Optional 1-based starting line number.")}}},
            {QStringLiteral("end_line"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                                                     {QStringLiteral("description"), QStringLiteral("Optional 1-based ending line number (inclusive).")}}},
        },
        {QStringLiteral("path")}));

    tools.append(makeToolSchema(
        QStringLiteral("list_files"),
        QStringLiteral("List files in the project workspace directory."),
        QJsonObject{
            {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                 {QStringLiteral("description"), QStringLiteral("Optional directory path (defaults to workspace root).")}}},
            {QStringLiteral("pattern"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                    {QStringLiteral("description"), QStringLiteral("Optional glob pattern (e.g. '*.cpp').")}}},
        },
        {}));

    tools.append(makeToolSchema(
        QStringLiteral("search_files"),
        QStringLiteral("Search for text across files in the project workspace."),
        QJsonObject{
            {QStringLiteral("query"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                  {QStringLiteral("description"), QStringLiteral("Text to search for.")}}},
            {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                 {QStringLiteral("description"), QStringLiteral("Optional subdirectory or file path.")}}},
        },
        {QStringLiteral("query")}));

    tools.append(makeToolSchema(
        QStringLiteral("write_file"),
        QStringLiteral("Create a new file with the given content. To change an existing file, use edit_file."),
        QJsonObject{
            {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                 {QStringLiteral("description"), QStringLiteral("Path to the file to write.")}}},
            {QStringLiteral("content"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                    {QStringLiteral("description"), QStringLiteral("Full file content to write.")}}},
        },
        {QStringLiteral("path"), QStringLiteral("content")}));

    tools.append(makeToolSchema(
        QStringLiteral("edit_file"),
        QStringLiteral("Replace one exact, unique text snippet in an existing file. new_text replaces old_text "
                       "entirely: to insert code, repeat the old_text line in new_text."),
        QJsonObject{
            {QStringLiteral("path"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                 {QStringLiteral("description"), QStringLiteral("Path to the file to edit.")}}},
            {QStringLiteral("old_text"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                     {QStringLiteral("description"), QStringLiteral("Exact existing text to replace, without the line-number prefixes read_file adds. "
                                                                             "Must match exactly once; include a full line with an identifier.")}}},
            {QStringLiteral("new_text"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                     {QStringLiteral("description"), QStringLiteral("Replacement text.")}}},
        },
        {QStringLiteral("path"), QStringLiteral("old_text"), QStringLiteral("new_text")}));

    tools.append(makeToolSchema(
        QStringLiteral("run_command"),
        QStringLiteral("Run a POSIX sh command in the project workspace directory. Times out after 60 seconds."),
        QJsonObject{
            {QStringLiteral("command"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                                    {QStringLiteral("description"), QStringLiteral("Shell command to execute.")}}},
        },
        {QStringLiteral("command")}));

    return tools;
}

bool OpenTerminalExecutor::isReadOnlyTool(const QString &toolName)
{
    return toolName == QLatin1String("read_file") || toolName == QLatin1String("list_files")
        || toolName == QLatin1String("search_files");
}

bool OpenTerminalExecutor::isEditTool(const QString &toolName)
{
    return toolName == QLatin1String("write_file") || toolName == QLatin1String("edit_file");
}

QString OpenTerminalExecutor::discoverOpenTerminal(const QString &overridePath)
{
    if (!overridePath.trimmed().isEmpty()) {
        const QFileInfo fi(overridePath.trimmed());
        if (fi.isFile() && fi.isExecutable())
            return fi.absoluteFilePath();
    }
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("open-terminal"));
    if (!onPath.isEmpty())
        return onPath;
    const QString localBin = QDir::homePath() + QStringLiteral("/.local/bin/open-terminal");
    const QFileInfo fi(localBin);
    if (fi.isFile() && fi.isExecutable())
        return fi.absoluteFilePath();
    return {};
}

bool OpenTerminalExecutor::isPathInsideWorkspace(const QString &rawPath, QString *resolvedPath) const
{
    const QString trimmed = rawPath.trimmed();
    QString candidate;
    if (trimmed.isEmpty() || trimmed == QLatin1String("."))
        candidate = m_workingDir;
    else if (QDir::isAbsolutePath(trimmed))
        candidate = QDir::cleanPath(trimmed);
    else
        candidate = QDir::cleanPath(m_workingDir + QLatin1Char('/') + trimmed);

    // Resolve symlinks on the nearest existing ancestor so new files inside
    // workspace are still checked accurately.
    QFileInfo fi(candidate);
    QString canonical;
    if (fi.exists()) {
        canonical = fi.canonicalFilePath();
    } else {
        QStringList tail;
        QDir cur(candidate);
        QString probe = candidate;
        while (!probe.isEmpty() && probe != QLatin1String("/")) {
            QFileInfo pfi(probe);
            if (pfi.exists()) {
                canonical = pfi.canonicalFilePath();
                break;
            }
            tail.prepend(pfi.fileName());
            const QString parent = pfi.path();
            if (parent == probe)
                break;
            probe = parent;
        }
        if (canonical.isEmpty())
            canonical = candidate;
        else if (!tail.isEmpty())
            canonical = QDir::cleanPath(canonical + QLatin1Char('/') + tail.join(QLatin1Char('/')));
    }

    if (resolvedPath)
        *resolvedPath = canonical;

    if (m_workingDir == QLatin1String("/"))
        return canonical.startsWith(QLatin1Char('/'));
    return canonical == m_workingDir || canonical.startsWith(m_workingDir + QLatin1Char('/'));
}

void OpenTerminalExecutor::executeTool(const QString &callId, const QString &toolName, const QJsonObject &arguments)
{
    m_activeCallId = callId;
    if (toolName == QLatin1String("read_file")) {
        executeReadFile(callId, arguments);
    } else if (toolName == QLatin1String("list_files")) {
        executeListFiles(callId, arguments);
    } else if (toolName == QLatin1String("search_files")) {
        executeSearchFiles(callId, arguments);
    } else if (toolName == QLatin1String("write_file")) {
        executeWriteFile(callId, arguments);
    } else if (toolName == QLatin1String("edit_file")) {
        executeEditFile(callId, arguments);
    } else if (toolName == QLatin1String("run_command")) {
        executeRunCommand(callId, arguments);
    } else {
        finishTool(callId, false, QStringLiteral("Unknown tool: %1").arg(toolName));
    }
}

void OpenTerminalExecutor::cancelActive()
{
    m_activeCallId.clear();
    if (m_activeTimer) {
        m_activeTimer->stop();
        m_activeTimer->deleteLater();
        m_activeTimer = nullptr;
    }
    if (m_activeReply) {
        QNetworkReply *r = m_activeReply;
        m_activeReply = nullptr;
        r->disconnect(this);
        r->abort();
        r->deleteLater();
    }
    if (m_activeProcess) {
        QProcess *p = m_activeProcess;
        m_activeProcess = nullptr;
        p->disconnect(this);
        if (p->state() != QProcess::NotRunning) {
            p->terminate();
            if (!p->waitForFinished(1000)) {
                p->kill();
                p->waitForFinished(1000);
            }
        }
        p->deleteLater();
    }
}

void OpenTerminalExecutor::stop()
{
    cancelActive();
    if (m_otProcess) {
        QProcess *ot = m_otProcess;
        m_otProcess = nullptr;
        ot->disconnect(this);
        if (ot->state() != QProcess::NotRunning) {
            ot->terminate();
            if (!ot->waitForFinished(1500)) {
                ot->kill();
                ot->waitForFinished(1000);
            }
        }
        ot->deleteLater();
    }
    m_otAvailable = false;
    m_otChecked = false;
}

void OpenTerminalExecutor::finishTool(const QString &callId, bool ok, const QString &output)
{
    const qsizetype limit = m_limits.maxOutputChars > 0 ? qMin(m_limits.maxOutputChars, kMaxOutputChars) : kMaxOutputChars;
    const QString redacted = Redactor::redact(capToolOutput(output, limit));
    QTimer::singleShot(0, this, [this, callId, ok, redacted] {
        Q_EMIT toolFinished(callId, ok, redacted);
    });
}

void OpenTerminalExecutor::executeReadFile(const QString &callId, const QJsonObject &args)
{
    const QString rawPath = args.value(QStringLiteral("path")).toString();
    if (rawPath.trimmed().isEmpty()) {
        finishTool(callId, false, QStringLiteral("Missing required parameter: path"));
        return;
    }
    QString resolved;
    isPathInsideWorkspace(rawPath, &resolved);
    QFile file(resolved);
    if (!file.exists()) {
        finishTool(callId, false, QStringLiteral("File not found: %1").arg(rawPath));
        return;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        finishTool(callId, false, QStringLiteral("Cannot open %1: %2").arg(rawPath, file.errorString()));
        return;
    }
    const QByteArray bytes = file.read(kMaxReadBytes + 1);
    const bool truncated = bytes.size() > kMaxReadBytes;
    const QString text = QString::fromUtf8(truncated ? bytes.left(kMaxReadBytes) : bytes);
    QStringList lines = text.split(QLatin1Char('\n'));
    if (lines.size() > 1 && lines.last().isEmpty())
        lines.removeLast(); // the final newline does not start another line

    const int startLine = qMax(1, args.value(QStringLiteral("start_line")).toInt(1));
    int endLine = args.contains(QStringLiteral("end_line"))
        ? qMin(int(lines.size()), args.value(QStringLiteral("end_line")).toInt(int(lines.size())))
        : int(lines.size());
    int moreLines = 0;
    if (m_limits.maxReadLines > 0 && !args.contains(QStringLiteral("start_line"))
        && !args.contains(QStringLiteral("end_line")) && lines.size() > m_limits.maxReadLines) {
        endLine = m_limits.maxReadLines;
        moreLines = int(lines.size()) - endLine;
    }

    QString out;
    for (int i = startLine; i <= endLine && i <= lines.size(); ++i)
        out += QStringLiteral("%1: %2\n").arg(i).arg(lines.at(i - 1));
    if (moreLines > 0)
        out += QStringLiteral("[%1 more lines; call read_file with start_line=%2 to continue]\n").arg(moreLines).arg(endLine + 1);
    else if (truncated)
        out += QStringLiteral("... [file truncated at 256 KB]\n");
    finishTool(callId, true, out);
}

void OpenTerminalExecutor::executeListFiles(const QString &callId, const QJsonObject &args)
{
    const QString rawPath = args.value(QStringLiteral("path")).toString();
    const QString pattern = args.value(QStringLiteral("pattern")).toString().trimmed();
    QString resolved;
    isPathInsideWorkspace(rawPath, &resolved);

    QFileInfo rootFi(resolved);
    if (!rootFi.exists() || !rootFi.isDir()) {
        finishTool(callId, false, QStringLiteral("Directory not found: %1").arg(rawPath.isEmpty() ? QStringLiteral(".") : rawPath));
        return;
    }

    QRegularExpression globRe;
    if (!pattern.isEmpty())
        globRe = QRegularExpression::fromWildcard(pattern, Qt::CaseInsensitive);

    QStringList entries;
    QDir rootDir(resolved);
    QList<QString> queue{resolved};
    while (!queue.isEmpty() && entries.size() < kMaxListEntries) {
        const QString dirPath = queue.takeFirst();
        QDir dir(dirPath);
        const QFileInfoList items = dir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &fi : items) {
            if (fi.isDir()) {
                if (!shouldSkipDir(fi.fileName()))
                    queue.append(fi.absoluteFilePath());
                continue;
            }
            const QString rel = rootDir.relativeFilePath(fi.absoluteFilePath());
            if (!pattern.isEmpty() && !globRe.match(fi.fileName()).hasMatch() && !globRe.match(rel).hasMatch())
                continue;
            entries.append(rel);
            if (entries.size() >= kMaxListEntries)
                break;
        }
    }
    QString out = entries.join(QLatin1Char('\n'));
    if (entries.size() >= kMaxListEntries)
        out += QStringLiteral("\n... [truncated at %1 files]").arg(kMaxListEntries);
    finishTool(callId, true, out.isEmpty() ? QStringLiteral("(no files found)") : out);
}

void OpenTerminalExecutor::executeSearchFiles(const QString &callId, const QJsonObject &args)
{
    const QString query = args.value(QStringLiteral("query")).toString();
    if (query.isEmpty()) {
        finishTool(callId, false, QStringLiteral("Missing required parameter: query"));
        return;
    }
    const QString rawPath = args.value(QStringLiteral("path")).toString();
    QString resolved;
    isPathInsideWorkspace(rawPath, &resolved);

    QFileInfo rootFi(resolved);
    if (!rootFi.exists()) {
        finishTool(callId, false, QStringLiteral("Path not found: %1").arg(rawPath));
        return;
    }

    QDir wsDir(m_workingDir);
    QStringList matches;
    auto searchOneFile = [&](const QString &filePath) {
        QFile f(filePath);
        if (f.size() > 512 * 1024 || !f.open(QIODevice::ReadOnly))
            return;
        const QByteArray bytes = f.readAll();
        if (bytes.contains('\0'))
            return; // skip binary files
        const QStringList lines = QString::fromUtf8(bytes).split(QLatin1Char('\n'));
        const QString rel = wsDir.relativeFilePath(filePath);
        for (int i = 0; i < lines.size() && matches.size() < kMaxSearchMatches; ++i) {
            if (lines.at(i).contains(query, Qt::CaseInsensitive))
                matches.append(QStringLiteral("%1:%2: %3").arg(rel).arg(i + 1).arg(lines.at(i).left(240)));
        }
    };

    if (rootFi.isFile()) {
        searchOneFile(rootFi.absoluteFilePath());
    } else {
        QList<QString> queue{resolved};
        while (!queue.isEmpty() && matches.size() < kMaxSearchMatches) {
            const QString dirPath = queue.takeFirst();
            QDir dir(dirPath);
            for (const QFileInfo &fi : dir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDir::Name)) {
                if (fi.isDir()) {
                    if (!shouldSkipDir(fi.fileName()))
                        queue.append(fi.absoluteFilePath());
                } else {
                    searchOneFile(fi.absoluteFilePath());
                    if (matches.size() >= kMaxSearchMatches)
                        break;
                }
            }
        }
    }

    QString out = matches.join(QLatin1Char('\n'));
    if (matches.size() >= kMaxSearchMatches)
        out += QStringLiteral("\n... [truncated at %1 matches]").arg(kMaxSearchMatches);
    finishTool(callId, true, out.isEmpty() ? QStringLiteral("(no matches)") : out);
}

void OpenTerminalExecutor::executeWriteFile(const QString &callId, const QJsonObject &args)
{
    const QString rawPath = args.value(QStringLiteral("path")).toString();
    const QString content = args.value(QStringLiteral("content")).toString();
    if (rawPath.trimmed().isEmpty()) {
        finishTool(callId, false, QStringLiteral("Missing required parameter: path"));
        return;
    }
    QString resolved;
    isPathInsideWorkspace(rawPath, &resolved);

    const QFileInfo fi(resolved);
    if (m_limits.maxOverwriteLines > 0 && fi.isFile()) {
        QFile existing(resolved);
        if (existing.open(QIODevice::ReadOnly)) {
            const qsizetype lineCount = existing.read(kMaxReadBytes).count('\n');
            if (lineCount > m_limits.maxOverwriteLines) {
                finishTool(callId, false, QStringLiteral("Refused: %1 already has %2 lines. Change existing files with edit_file.")
                                              .arg(rawPath).arg(lineCount));
                return;
            }
        }
    }
    if (!QDir().mkpath(fi.path())) {
        finishTool(callId, false, QStringLiteral("Cannot create parent directory for %1").arg(rawPath));
        return;
    }
    QSaveFile out(resolved);
    if (!out.open(QIODevice::WriteOnly)) {
        finishTool(callId, false, QStringLiteral("Cannot open %1 for writing: %2").arg(rawPath, out.errorString()));
        return;
    }
    const QByteArray bytes = content.toUtf8();
    if (out.write(bytes) != bytes.size() || !out.commit()) {
        finishTool(callId, false, QStringLiteral("Failed to write %1: %2").arg(rawPath, out.errorString()));
        return;
    }
    finishTool(callId, true, QStringLiteral("Wrote %1 bytes to %2").arg(bytes.size()).arg(rawPath));
}

void OpenTerminalExecutor::executeEditFile(const QString &callId, const QJsonObject &args)
{
    const QString rawPath = args.value(QStringLiteral("path")).toString();
    const QString oldText = args.value(QStringLiteral("old_text")).toString();
    const QString newText = args.value(QStringLiteral("new_text")).toString();
    if (rawPath.trimmed().isEmpty() || oldText.isEmpty()) {
        finishTool(callId, false, QStringLiteral("Missing required parameters: path and old_text"));
        return;
    }
    QString resolved;
    isPathInsideWorkspace(rawPath, &resolved);

    QFile in(resolved);
    if (!in.exists() || !in.open(QIODevice::ReadOnly)) {
        finishTool(callId, false, QStringLiteral("Cannot open %1: %2").arg(rawPath, in.errorString()));
        return;
    }
    QString text = QString::fromUtf8(in.readAll());
    in.close();

    const qsizetype first = text.indexOf(oldText);
    if (first < 0) {
        finishTool(callId, false, QStringLiteral("old_text not found in %1").arg(rawPath));
        return;
    }
    if (text.indexOf(oldText, first + oldText.size()) >= 0) {
        finishTool(callId, false, QStringLiteral("old_text matched multiple locations in %1; provide more context").arg(rawPath));
        return;
    }
    text.replace(first, oldText.size(), newText);

    QSaveFile out(resolved);
    if (!out.open(QIODevice::WriteOnly)) {
        finishTool(callId, false, QStringLiteral("Cannot write %1: %2").arg(rawPath, out.errorString()));
        return;
    }
    const QByteArray bytes = text.toUtf8();
    if (out.write(bytes) != bytes.size() || !out.commit()) {
        finishTool(callId, false, QStringLiteral("Failed to save %1: %2").arg(rawPath, out.errorString()));
        return;
    }
    finishTool(callId, true, QStringLiteral("Edited %1").arg(rawPath));
}

void OpenTerminalExecutor::executeRunCommand(const QString &callId, const QJsonObject &args)
{
    const QString command = args.value(QStringLiteral("command")).toString().trimmed();
    if (command.isEmpty()) {
        finishTool(callId, false, QStringLiteral("Missing required parameter: command"));
        return;
    }

    if (m_otAvailable && !m_otExecPath.isEmpty()) {
        runCommandViaOpenTerminal(callId, command);
        return;
    }
    if (!m_otChecked && (!m_options.openTerminalUrl.trimmed().isEmpty() || !m_openTerminalBin.isEmpty())) {
        ensureOpenTerminalReady(callId, command);
        return;
    }
    runCommandViaQt(callId, command);
}

void OpenTerminalExecutor::ensureOpenTerminalReady(const QString &callId, const QString &command)
{
    m_otChecked = true;
    if (!m_options.openTerminalUrl.trimmed().isEmpty()) {
        m_otUrl = QUrl(m_options.openTerminalUrl.trimmed(), QUrl::StrictMode);
        m_otApiKey = m_options.openTerminalApiKey;
        probeOpenTerminalApi(callId, command, 0);
        return;
    }

    const quint16 port = pickEphemeralPort();
    if (port == 0 || m_openTerminalBin.isEmpty()) {
        runCommandViaQt(callId, command);
        return;
    }

    m_otApiKey = QUuid::createUuid().toString(QUuid::WithoutBraces);
    Redactor::registerSecret(m_otApiKey);
    m_otUrl = QUrl(QStringLiteral("http://127.0.0.1:%1").arg(port));

    m_otProcess = new QProcess(this);
    m_otProcess->setWorkingDirectory(m_workingDir);
    if (!m_options.environment.isEmpty())
        m_otProcess->setProcessEnvironment(m_options.environment);
    m_otProcess->setProgram(m_openTerminalBin);
    m_otProcess->setArguments({
        QStringLiteral("run"),
        QStringLiteral("--cwd"), m_workingDir,
        QStringLiteral("--host"), QStringLiteral("127.0.0.1"),
        QStringLiteral("--port"), QString::number(port),
        QStringLiteral("--api-key"), m_otApiKey,
        QStringLiteral("--isolated"),
    });
    m_otProcess->start();
    if (!m_otProcess->waitForStarted(1500)) {
        m_otProcess->deleteLater();
        m_otProcess = nullptr;
        runCommandViaQt(callId, command);
        return;
    }
    QTimer::singleShot(250, this, [this, callId, command] {
        if (m_activeCallId == callId)
            probeOpenTerminalApi(callId, command, 0);
    });
}

void OpenTerminalExecutor::probeOpenTerminalApi(const QString &callId, const QString &command, int attempt)
{
    if (m_activeCallId != callId)
        return;
    QNetworkRequest req(OpenAICompatClient::endpointUrl(m_otUrl, QStringLiteral("/openapi.json")));
    if (!m_otApiKey.isEmpty())
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer ") + m_otApiKey.toUtf8());
    req.setTransferTimeout(1500);

    m_activeReply = m_nam.get(req);
    connect(m_activeReply, &QNetworkReply::finished, this, [this, callId, command, attempt] {
        QNetworkReply *reply = m_activeReply;
        m_activeReply = nullptr;
        if (!reply)
            return;
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError err = reply->error();
        reply->deleteLater();

        if (m_activeCallId != callId)
            return;

        if (err == QNetworkReply::NoError && status >= 200 && status < 300) {
            const QJsonObject paths = QJsonDocument::fromJson(body).object().value(QStringLiteral("paths")).toObject();
            for (const QString &candidate : {QStringLiteral("/execute"), QStringLiteral("/run"),
                                             QStringLiteral("/api/execute"), QStringLiteral("/api/v1/execute")}) {
                if (paths.contains(candidate)) {
                    m_otExecPath = candidate;
                    m_otAvailable = true;
                    runCommandViaOpenTerminal(callId, command);
                    return;
                }
            }
            // Open Terminal responded but had no recognized exec route; fall back to Qt.
            runCommandViaQt(callId, command);
            return;
        }

        if (attempt < 5 && m_otProcess && m_otProcess->state() == QProcess::Running) {
            QTimer::singleShot(250, this, [this, callId, command, attempt] {
                if (m_activeCallId == callId)
                    probeOpenTerminalApi(callId, command, attempt + 1);
            });
            return;
        }
        runCommandViaQt(callId, command);
    });
}

void OpenTerminalExecutor::runCommandViaOpenTerminal(const QString &callId, const QString &command)
{
    QNetworkRequest req(OpenAICompatClient::endpointUrl(m_otUrl, m_otExecPath));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!m_otApiKey.isEmpty())
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer ") + m_otApiKey.toUtf8());
    req.setTransferTimeout(kCommandTimeoutMs);

    const QJsonObject body{{QStringLiteral("command"), command}, {QStringLiteral("cwd"), m_workingDir}};
    m_activeReply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(m_activeReply, &QNetworkReply::finished, this, [this, callId, command] {
        QNetworkReply *reply = m_activeReply;
        m_activeReply = nullptr;
        if (!reply)
            return;
        const QByteArray data = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError err = reply->error();
        reply->deleteLater();

        if (m_activeCallId != callId)
            return;

        if (err != QNetworkReply::NoError || status >= 400) {
            // Fall back transparently to local Qt execution if open-terminal failed.
            m_otAvailable = false;
            runCommandViaQt(callId, command);
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(data);
        if (doc.isObject()) {
            const QJsonObject obj = doc.object();
            QString out;
            const QJsonValue outputValue = obj.value(QStringLiteral("output"));
            if (outputValue.isArray()) {
                // Open Terminal returns output as an array of {type, data} entries.
                for (const QJsonValue &entry : outputValue.toArray())
                    out += entry.toObject().value(QStringLiteral("data")).toString();
            } else {
                out = outputValue.toString();
            }
            const QString stdoutStr = obj.value(QStringLiteral("stdout")).toString();
            const QString stderrStr = obj.value(QStringLiteral("stderr")).toString();
            const int exitCode = obj.value(QStringLiteral("exit_code")).toInt(
                obj.value(QStringLiteral("returncode")).toInt(0));
            QString combined = !out.isEmpty() ? out : (stdoutStr + stderrStr);
            if (combined.isEmpty())
                combined = QStringLiteral("(exit code %1)").arg(exitCode);
            else if (exitCode != 0)
                combined += QStringLiteral("\n[exit code %1]").arg(exitCode);
            finishTool(callId, exitCode == 0, combined);
            return;
        }
        finishTool(callId, true, QString::fromUtf8(data));
    });
}

void OpenTerminalExecutor::runCommandViaQt(const QString &callId, const QString &command)
{
    auto *proc = new QProcess(this);
    m_activeProcess = proc;
    proc->setWorkingDirectory(m_workingDir);
    if (!m_options.environment.isEmpty())
        proc->setProcessEnvironment(m_options.environment);
    proc->setProcessChannelMode(QProcess::MergedChannels);

    auto *timer = new QTimer(this);
    m_activeTimer = timer;
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, callId, proc] {
        if (m_activeProcess != proc || m_activeCallId != callId)
            return;
        proc->kill();
        finishTool(callId, false, QStringLiteral("Command timed out after %1 seconds").arg(kCommandTimeoutMs / 1000));
    });

    connect(proc, &QProcess::finished, this, [this, callId, proc](int exitCode, QProcess::ExitStatus exitStatus) {
        if (m_activeTimer) {
            m_activeTimer->stop();
            m_activeTimer->deleteLater();
            m_activeTimer = nullptr;
        }
        const QByteArray outputBytes = proc->readAllStandardOutput();
        if (m_activeProcess == proc)
            m_activeProcess = nullptr;
        proc->deleteLater();

        if (m_activeCallId != callId)
            return;
        m_activeCallId.clear();

        QString text = QString::fromUtf8(outputBytes);
        const bool ok = exitStatus == QProcess::NormalExit && exitCode == 0;
        if (text.isEmpty())
            text = QStringLiteral("(exit code %1)").arg(exitCode);
        else if (!ok)
            text += QStringLiteral("\n[exit code %1]").arg(exitCode);
        finishTool(callId, ok, text);
    });

    connect(proc, &QProcess::errorOccurred, this, [this, callId, proc](QProcess::ProcessError) {
        if (proc->state() == QProcess::NotRunning && m_activeProcess == proc && m_activeCallId == callId) {
            if (m_activeTimer) {
                m_activeTimer->stop();
                m_activeTimer->deleteLater();
                m_activeTimer = nullptr;
            }
            const QString err = proc->errorString();
            m_activeProcess = nullptr;
            m_activeCallId.clear();
            proc->deleteLater();
            finishTool(callId, false, QStringLiteral("Failed to start command: %1").arg(err));
        }
    });

    timer->start(kCommandTimeoutMs);
    proc->start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), command});
}

} // namespace licode
