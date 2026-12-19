// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "runtimeenvironment.h"

#include "project.h"

#include <QDir>
#include <QFile>
#include <deque>
#include <filesystem>
#include <optional>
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

bool isProfileDirectory(const QString &name)
{
    return name == QLatin1String("HOME") || name.startsWith(QLatin1String("XDG_"));
}

// Resolves every symbolic link along `input`, including dangling links
// and links to paths that do not exist yet (XDG folders often don't), the
// way the kernel would once the missing parts are created.
std::optional<std::filesystem::path> resolveAllLinks(const std::filesystem::path &input)
{
    namespace fs = std::filesystem;
    const fs::path relative = input.relative_path(); // iterators must come from one object
    std::deque<fs::path> parts(relative.begin(), relative.end());
    fs::path result = "/";
    int links = 0;
    while (!parts.empty()) {
        const fs::path part = parts.front();
        parts.pop_front();
        if (part.empty() || part == ".")
            continue;
        if (part == "..") {
            result = result.parent_path();
            continue;
        }
        const fs::path next = result / part;
        std::error_code error;
        if (fs::is_symlink(fs::symlink_status(next, error))) {
            if (++links > 40)
                return std::nullopt; // a loop
            const fs::path target = fs::read_symlink(next, error);
            if (error)
                return std::nullopt;
            if (target.is_absolute())
                result = "/";
            const fs::path targetParts = target.relative_path();
            parts.insert(parts.begin(), targetParts.begin(), targetParts.end());
            continue;
        }
        result = next;
    }
    return result;
}

// Variables worth telling the user about when they are dropped: they would
// select a provider, carry a credential or change how the runtime runs.
bool affectsRuntime(const QString &name)
{
    static const QRegularExpression re(QStringLiteral(
        "^(ANTHROPIC_.*|CLAUDE.*|CODEX_.*|OPENAI_.*|ACCESS_TOKEN|RUST_LOG|DISABLE_.*|MCP_.*|NODE_.*|NPM_CONFIG_.*|BUN_.*|AWS_.*|GOOGLE_.*|"
        "CLOUD_ML_REGION|VERTEX_.*|HTTPS?_PROXY|ALL_PROXY|NO_PROXY|https?_proxy|all_proxy|no_proxy|"
        "SSL_CERT_.*|NODE_EXTRA_CA_CERTS|OTEL_.*|LD_PRELOAD|LD_LIBRARY_PATH)$"));
    return re.match(name).hasMatch();
}

} // namespace

bool isOutsideProject(const QString &path, const QStringList &projectRoots)
{
    if (path.isEmpty() || !QDir::isAbsolutePath(path) || isInsideAny(path, projectRoots))
        return false;
    const auto resolved = resolveAllLinks(QFile::encodeName(path).constData());
    return resolved && !isInsideAny(QFile::decodeName(resolved->c_str()), projectRoots);
}

RuntimeEnvironment runtimeEnvironment(const QProcessEnvironment &source, const QStringList &projectRoots)
{
    RuntimeEnvironment out;
    const QStringList &allow = runtimeEnvironmentAllowlist();
    const QStringList keys = source.keys();
    for (const QString &key : keys) {
        if (key == QLatin1String("PATH"))
            continue;
        if (allow.contains(key) || key.startsWith(QLatin1String("LC_"))) {
            const QString value = source.value(key);
            if (isProfileDirectory(key) && value.isEmpty())
                continue;
            if (isProfileDirectory(key) && !isOutsideProject(value, projectRoots))
                out.invalidProfileDirectories << key;
            else
                out.environment.insert(key, value);
        } else if (affectsRuntime(key)) {
            out.droppedRuntimeVariables << key;
        }
    }
    if (source.value(QStringLiteral("HOME")).isEmpty()) {
        const QString home = accountHomeDirectory();
        if (isOutsideProject(home, projectRoots))
            out.environment.insert(QStringLiteral("HOME"), home);
        else
            out.invalidProfileDirectories << QStringLiteral("HOME");
    }
    out.invalidProfileDirectories.sort();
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

QString RuntimeEnvironment::profileDirectoryError() const
{
    if (invalidProfileDirectories.isEmpty())
        return {};
    return QStringLiteral("these environment variables must point to absolute directories outside the project: %1")
        .arg(invalidProfileDirectories.join(QStringLiteral(", ")));
}

QProcessEnvironment defaultRuntimeEnvironment()
{
    return runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {}).environment;
}

} // namespace licode
