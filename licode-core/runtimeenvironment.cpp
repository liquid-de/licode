// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "runtimeenvironment.h"

#include "project.h"

#include <QDir>
#include <QRegularExpression>

namespace licode {

const QStringList &runtimeEnvironmentAllowlist()
{
    static const QStringList names{
        QStringLiteral("HOME"),           QStringLiteral("USER"),
        QStringLiteral("LOGNAME"),        QStringLiteral("LANG"),
        QStringLiteral("LANGUAGE"),       QStringLiteral("TERM"),
        QStringLiteral("SHELL"),          QStringLiteral("TZ"),
        QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("XDG_CONFIG_HOME"),
        QStringLiteral("XDG_DATA_HOME"),  QStringLiteral("XDG_CACHE_HOME"),
        QStringLiteral("XDG_STATE_HOME"), QStringLiteral("DBUS_SESSION_BUS_ADDRESS"),
    };
    return names;
}

namespace {

// Variables worth telling the user about when they are dropped: they would
// select a provider, carry a credential or change how the runtime runs.
bool affectsRuntime(const QString &name)
{
    static const QRegularExpression re(QStringLiteral(
        "^(ANTHROPIC_.*|CLAUDE.*|DISABLE_.*|MCP_.*|NODE_.*|NPM_CONFIG_.*|BUN_.*|AWS_.*|GOOGLE_.*|"
        "CLOUD_ML_REGION|VERTEX_.*|HTTPS?_PROXY|ALL_PROXY|NO_PROXY|https?_proxy|all_proxy|no_proxy|"
        "SSL_CERT_.*|NODE_EXTRA_CA_CERTS|OTEL_.*|LD_PRELOAD|LD_LIBRARY_PATH)$"));
    return re.match(name).hasMatch();
}

} // namespace

RuntimeEnvironment runtimeEnvironment(const QProcessEnvironment &source, const QStringList &projectRoots)
{
    RuntimeEnvironment out;
    const QStringList &allow = runtimeEnvironmentAllowlist();
    const QStringList keys = source.keys();
    for (const QString &key : keys) {
        if (key == QLatin1String("PATH"))
            continue;
        if (allow.contains(key) || key.startsWith(QLatin1String("LC_")))
            out.environment.insert(key, source.value(key));
        else if (affectsRuntime(key))
            out.droppedRuntimeVariables << key;
    }
    out.droppedRuntimeVariables.sort();
    if (!out.environment.contains(QStringLiteral("TERM")))
        out.environment.insert(QStringLiteral("TERM"), QStringLiteral("dumb"));

    QStringList path;
    for (const QString &entry : source.value(QStringLiteral("PATH")).split(QLatin1Char(':'))) {
        if (entry.isEmpty() || QDir::isRelativePath(entry) || isInsideAny(entry, projectRoots)) {
            out.droppedPathEntries << entry;
            continue;
        }
        if (!path.contains(entry))
            path << entry;
    }
    if (path.isEmpty())
        path = {QStringLiteral("/usr/local/bin"), QStringLiteral("/usr/bin"), QStringLiteral("/bin")};
    out.environment.insert(QStringLiteral("PATH"), path.join(QLatin1Char(':')));
    return out;
}

QProcessEnvironment defaultRuntimeEnvironment()
{
    return runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {}).environment;
}

} // namespace licode
