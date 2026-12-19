// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "config.h"

#include "privatefiles.h"
#include "runtimeenvironment.h"

#include <QDir>
#include <QJsonObject>
#include <QStandardPaths>

namespace licode {

QString configDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/licode");
}

QString configDirectoryProblem(const QStringList &projectRoots, const QString &directory)
{
    if (isOutsideProject(directory, projectRoots))
        return {};
    return QStringLiteral("Licode's configuration folder %1 is not an absolute folder outside the project; "
                          "check HOME and XDG_CONFIG_HOME").arg(directory);
}

UserConfig loadUserConfig(const QString &directory)
{
    UserConfig cfg;
    cfg.directory = directory;

    const auto settings = PrivateFiles::readJson(directory + QStringLiteral("/settings.json"));
    if (settings.exists && !settings.ok) {
        cfg.problems.append({QStringLiteral("settings.json"), settings.problem});
    } else if (settings.ok) {
        for (auto it = settings.object.begin(); it != settings.object.end(); ++it) {
            if (it.key() == QLatin1String("allowBypassPermissions")) {
                if (it->isBool())
                    cfg.allowBypassPermissions = it->toBool();
                else
                    cfg.problems.append({QStringLiteral("settings.json"),
                                         QStringLiteral("allowBypassPermissions must be true or false")});
            } else if (it.key() == QLatin1String("diffMaxFileBytes") || it.key() == QLatin1String("diffMaxTotalBytes")) {
                const double v = it->toDouble(-1);
                if (!it->isDouble() || v < 1 || v > 1e12 || v != double(qint64(v))) {
                    cfg.problems.append({QStringLiteral("settings.json"),
                                         QStringLiteral("%1 must be a positive whole number of bytes").arg(it.key())});
                } else if (it.key() == QLatin1String("diffMaxFileBytes")) {
                    cfg.diffMaxFileBytes = qint64(v);
                } else {
                    cfg.diffMaxTotalBytes = qint64(v);
                }
            } else if (it.key() == QLatin1String("desktopAppearance")) {
                if (it->isString() && isDesktopAppearance(it->toString()))
                    cfg.desktopAppearance = it->toString();
                else
                    cfg.warnings << QStringLiteral("settings.json: desktopAppearance must be \"system\", \"light\" or \"dark\"; "
                                                   "following the system");
            } else {
                cfg.warnings << QStringLiteral("settings.json: unknown key \"%1\" ignored").arg(it.key());
            }
        }
    }

    const auto providers = PrivateFiles::readJson(directory + QStringLiteral("/providers.json"));
    if (providers.exists && !providers.ok) {
        cfg.problems.append({QStringLiteral("providers.json"), providers.problem});
    } else if (providers.ok) {
        for (auto it = providers.object.begin(); it != providers.object.end(); ++it) {
            const bool claude = it.key() == QLatin1String("claude");
            const bool codex = it.key() == QLatin1String("codex");
            if (!claude && !codex) {
                cfg.warnings << QStringLiteral("providers.json: \"%1\" is not used by this release").arg(it.key());
                continue;
            }
            const QJsonObject entry = it->toObject();
            if (!entry.contains(QStringLiteral("path")))
                continue;
            (claude ? cfg.claudeOverrideSet : cfg.codexOverrideSet) = true;
            const QJsonValue path = entry.value(QStringLiteral("path"));
            if (path.isString())
                (claude ? cfg.claudePathOverride : cfg.codexPathOverride) = path.toString();
            else
                cfg.problems.append({QStringLiteral("providers.json"),
                                     QStringLiteral("%1.path must be a string").arg(it.key())});
        }
    }
    return cfg;
}

bool isDesktopAppearance(const QString &value)
{
    return value == QLatin1String("system") || value == QLatin1String("light") || value == QLatin1String("dark");
}

bool saveUserSettings(bool allowBypassPermissions, qint64 diffMaxFileBytes, qint64 diffMaxTotalBytes,
                      const QString &desktopAppearance, QString *error, const QString &directory)
{
    QJsonObject obj;
    if (isDesktopAppearance(desktopAppearance) && desktopAppearance != QLatin1String("system"))
        obj.insert(QStringLiteral("desktopAppearance"), desktopAppearance);
    obj.insert(QStringLiteral("allowBypassPermissions"), allowBypassPermissions);
    if (diffMaxFileBytes > 0)
        obj.insert(QStringLiteral("diffMaxFileBytes"), double(diffMaxFileBytes));
    if (diffMaxTotalBytes > 0)
        obj.insert(QStringLiteral("diffMaxTotalBytes"), double(diffMaxTotalBytes));
    return PrivateFiles::writeJson(directory + QStringLiteral("/settings.json"), obj, error);
}

bool saveClaudeProviderOverride(const QString &claudePath, QString *error, const QString &directory)
{
    return saveProviderOverride(QStringLiteral("claude"), claudePath, error, directory);
}

bool saveProviderOverride(const QString &provider, const QString &path, QString *error, const QString &directory)
{
    const QString filePath = directory + QStringLiteral("/providers.json");
    QJsonObject obj;
    const auto existing = PrivateFiles::readJson(filePath);
    if (existing.ok)
        obj = existing.object;
    else if (existing.exists) {
        if (error)
            *error = QStringLiteral("providers.json %1").arg(existing.problem);
        return false;
    }

    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        obj.remove(provider);
    } else {
        QJsonObject entry = obj.value(provider).toObject();
        entry.insert(QStringLiteral("path"), trimmed);
        obj.insert(provider, entry);
    }
    return PrivateFiles::writeJson(filePath, obj, error);
}

} // namespace licode
