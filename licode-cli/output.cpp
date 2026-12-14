// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "output.h"

#include "redactor.h"

#include <QDir>
#include <QJsonDocument>

#include <cerrno>
#include <unistd.h>

namespace licode::cli {

static void writeAll(int fd, const QByteArray &bytes)
{
    const char *p = bytes.constData();
    qsizetype left = bytes.size();
    while (left > 0) {
        const ssize_t n = ::write(fd, p, size_t(left));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return; // closed pipe: nothing useful left to do
        }
        p += n;
        left -= n;
    }
}

void writeStdout(const QByteArray &bytes)
{
    writeAll(STDOUT_FILENO, bytes);
}

void writeJsonLine(const QJsonObject &object)
{
    writeAll(STDOUT_FILENO, QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n');
}

void diagnostic(const QString &message)
{
    writeAll(STDERR_FILENO, (QStringLiteral("licode: ") + Redactor::redact(message) + QLatin1Char('\n')).toUtf8());
}

void diagnosticRaw(const QString &text)
{
    writeAll(STDERR_FILENO, Redactor::redact(text).toUtf8());
}

QString tildePath(const QString &path)
{
    const QString home = QDir::homePath();
    if (path == home)
        return QStringLiteral("~");
    if (path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

} // namespace licode::cli
