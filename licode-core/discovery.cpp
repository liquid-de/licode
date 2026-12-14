// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "discovery.h"

#include "project.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

namespace licode {

DiscoveryOptions DiscoveryOptions::defaults(const QString &name, const QStringList &projectRoots,
                                            bool overrideSet, const QString &overridePath)
{
    DiscoveryOptions o;
    o.name = name;
    o.overrideSet = overrideSet;
    o.overridePath = overridePath;
    o.projectRoots = projectRoots;
    const QString path = qEnvironmentVariable("PATH");
    if (!path.isNull())
        o.pathEntries = path.split(QLatin1Char(':'));
    // The account's home, not $HOME, which the launching shell can point anywhere.
    const QString home = accountHomeDirectory();
    if (!home.isEmpty())
        o.fallbackDirs = {home + QStringLiteral("/.local/bin"), home + QStringLiteral("/.npm-global/bin")};
    o.fallbackDirs << QStringLiteral("/usr/local/bin") << QStringLiteral("/usr/bin");
    return o;
}

static QString checkExecutableFile(const QString &path)
{
    const QFileInfo info(path);
    if (!info.exists())
        return QStringLiteral("does not exist");
    if (info.isDir())
        return QStringLiteral("is a directory");
    if (!info.isExecutable())
        return QStringLiteral("is not executable");
    return {};
}

DiscoveryResult discoverExecutable(const DiscoveryOptions &o)
{
    DiscoveryResult r;

    if (o.overrideSet) {
        const QString p = o.overridePath;
        QString problem;
        if (p.isEmpty())
            problem = QStringLiteral("is empty");
        else if (!QDir::isAbsolutePath(p))
            problem = QStringLiteral("is not an absolute path");
        else if (problem = checkExecutableFile(p); problem.isEmpty() && isInsideAny(p, o.projectRoots))
            problem = QStringLiteral("is inside the project");
        if (!problem.isEmpty()) {
            r.overrideError = QStringLiteral("override %1 %2").arg(p.isEmpty() ? QStringLiteral("\"\"") : p, problem);
            r.considered.append({p, problem});
            return r;
        }
        r.path = QDir::cleanPath(p);
        r.resolvedPath = QFileInfo(p).canonicalFilePath();
        r.source = QStringLiteral("override");
        r.considered.append({r.path, {}});
        return r;
    }

    QStringList seen;
    auto tryDir = [&](const QString &dir, const QString &source) -> bool {
        if (dir.isEmpty()) {
            r.considered.append({QStringLiteral("(empty %1 entry)").arg(source), QStringLiteral("skipped: empty entry")});
            return false;
        }
        if (!QDir::isAbsolutePath(dir)) {
            r.considered.append({dir, QStringLiteral("skipped: relative %1 entry").arg(source)});
            return false;
        }
        const QString clean = QDir::cleanPath(dir);
        if (seen.contains(clean))
            return false;
        seen << clean;
        const QString found = QStandardPaths::findExecutable(o.name, {clean});
        if (found.isEmpty())
            return false;
        if (isInsideAny(found, o.projectRoots)) {
            r.considered.append({found, QStringLiteral("rejected: inside the project")});
            return false;
        }
        r.path = found;
        r.resolvedPath = QFileInfo(found).canonicalFilePath();
        r.source = source;
        r.considered.append({found, {}});
        return true;
    };

    for (const QString &dir : o.pathEntries) {
        if (tryDir(dir, QStringLiteral("PATH")))
            return r;
    }
    for (const QString &dir : o.fallbackDirs) {
        if (tryDir(dir, QStringLiteral("fallback")))
            return r;
    }
    return r;
}

} // namespace licode
