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
            if (it.key() != QLatin1String("claude")) {
                cfg.warnings << QStringLiteral("providers.json: \"%1\" is not used by this release").arg(it.key());
                continue;
            }
            const QJsonObject claude = it->toObject();
            if (claude.contains(QStringLiteral("path"))) {
                cfg.claudeOverrideSet = true;
                const QJsonValue path = claude.value(QStringLiteral("path"));
                if (path.isString())
                    cfg.claudePathOverride = path.toString();
                else
                    cfg.problems.append({QStringLiteral("providers.json"),
                                         QStringLiteral("claude.path must be a string")});
            }
        }
    }
    return cfg;
}

} // namespace licode
