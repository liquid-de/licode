// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "codex/codexhome.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

namespace licode {

QString codexHomeDirectory(const QProcessEnvironment &env)
{
    const QString home = env.value(QStringLiteral("HOME"));
    return home.isEmpty() ? QString() : QDir::cleanPath(home + QStringLiteral("/.codex"));
}

QStringList codexUserTrustedRoots(const QString &codexHome, const QStringList &roots)
{
    QStringList out;
    if (codexHome.isEmpty())
        return out;
    QFile f(codexHome + QStringLiteral("/config.toml"));
    const QFileInfo info(f.fileName());
    if (!info.isFile() || info.size() > 4 * 1024 * 1024 || !f.open(QIODevice::ReadOnly))
        return out;
    const QString text = QString::fromUtf8(f.readAll());
    // [projects."/path"] or [projects.'/path'] (TOML basic or literal key).
    static const QRegularExpression header(QStringLiteral(
        "^\\s*\\[\\s*projects\\s*\\.\\s*(?:\"((?:[^\"\\\\]|\\\\.)*)\"|'([^']*)')\\s*\\]"),
        QRegularExpression::MultilineOption);
    auto it = header.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        QString path = m.captured(1).isNull() ? m.captured(2) : m.captured(1);
        path.replace(QStringLiteral("\\\\"), QStringLiteral("\\")).replace(QStringLiteral("\\\""), QStringLiteral("\""));
        if (!QDir::isAbsolutePath(path))
            continue;
        path = QDir::cleanPath(path);
        for (const QString &root : roots) {
            if (root == path || root.startsWith(path == QLatin1String("/") ? path : path + QLatin1Char('/'))) {
                if (!out.contains(path))
                    out << path;
            }
        }
    }
    return out;
}

} // namespace licode
