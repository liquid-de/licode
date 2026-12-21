// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "config.h"

#include "privatefiles.h"
#include "redactor.h"
#include "runtimeenvironment.h"

#include <QDir>
#include <QJsonObject>
#include <QLockFile>
#include <QStandardPaths>
#include <QUrl>

namespace licode {

QString configDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/licode");
}

bool isProjectAlwaysTrusted(const QString &projectDirectory, const QString &directory)
{
    const auto saved = PrivateFiles::readJson(directory + QStringLiteral("/trusted-folders.json"));
    return saved.ok && saved.object.value(projectDirectory).toBool();
}

bool setProjectAlwaysTrusted(const QString &projectDirectory, bool trusted, QString *error, const QString &directory)
{
    if (!PrivateFiles::ensureDirectory(directory, error))
        return false;
    const QString path = directory + QStringLiteral("/trusted-folders.json");
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(1000)) {
        *error = QStringLiteral("could not lock trusted-folders.json");
        return false;
    }
    const auto saved = PrivateFiles::readJson(path);
    if (saved.exists && !saved.ok) {
        *error = QStringLiteral("trusted-folders.json %1").arg(saved.problem);
        return false;
    }
    QJsonObject folders = saved.object;
    if (trusted)
        folders.insert(projectDirectory, true);
    else
        folders.remove(projectDirectory);
    return PrivateFiles::writeJson(path, folders, error);
}

PermissionMode projectPermissionMode(const QString &projectDirectory, const QString &directory)
{
    const auto saved = PrivateFiles::readJson(directory + QStringLiteral("/permission-modes.json"));
    return saved.ok ? parsePermissionMode(saved.object.value(projectDirectory).toString()).value_or(PermissionMode::Manual)
                    : PermissionMode::Manual;
}

bool saveProjectPermissionMode(const QString &projectDirectory, PermissionMode mode, QString *error, const QString &directory)
{
    if (!PrivateFiles::ensureDirectory(directory, error))
        return false;
    const QString path = directory + QStringLiteral("/permission-modes.json");
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(1000)) {
        *error = QStringLiteral("could not lock permission-modes.json");
        return false;
    }
    const auto saved = PrivateFiles::readJson(path);
    if (saved.exists && !saved.ok) {
        *error = QStringLiteral("permission-modes.json %1").arg(saved.problem);
        return false;
    }
    QJsonObject folders = saved.object;
    folders.insert(projectDirectory, permissionModeName(mode));
    return PrivateFiles::writeJson(path, folders, error);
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
            } else if (it.key() == QLatin1String("userName")) {
                if (it->isString() && it->toString().size() <= kMaxUserNameChars)
                    cfg.userName = it->toString().trimmed();
                else
                    cfg.warnings << QStringLiteral("settings.json: userName must be a string of at most %1 characters")
                                        .arg(kMaxUserNameChars);
            } else if (it.key() == QLatin1String("imageProvider")) {
                const QString provider = it->toString();
                if (provider == QLatin1String("gpt") || provider == QLatin1String("gemini"))
                    cfg.imageProvider = provider;
                else
                    cfg.problems.append({QStringLiteral("settings.json"), QStringLiteral("imageProvider must be gpt or gemini")});
            } else if (it.key() == QLatin1String("imageProviderFallback")) {
                if (it->isBool())
                    cfg.imageProviderFallback = it->toBool();
                else
                    cfg.problems.append({QStringLiteral("settings.json"), QStringLiteral("imageProviderFallback must be true or false")});
            } else if (it.key() == QLatin1String("shareSystemPrompt")) {
                if (it->isBool())
                    cfg.shareSystemPrompt = it->toBool();
                else
                    cfg.problems.append({QStringLiteral("settings.json"), QStringLiteral("shareSystemPrompt must be true or false")});
            } else if (it.key() == QLatin1String("sessionNaming")) {
                if (it->isBool())
                    cfg.sessionNaming = it->toBool();
                else
                    cfg.problems.append({QStringLiteral("settings.json"), QStringLiteral("sessionNaming must be true or false")});
            } else if (it.key() == QLatin1String("sessionNamingPrompt")) {
                if (it->isString() && it->toString().size() <= kMaxSessionNamingPromptChars)
                    cfg.sessionNamingPrompt = it->toString();
                else
                    cfg.problems.append({QStringLiteral("settings.json"),
                                         QStringLiteral("sessionNamingPrompt must be a string of at most %1 characters")
                                             .arg(kMaxSessionNamingPromptChars)});
            } else if (it.key() == QLatin1String("sharedSystemPrompt") || it.key() == QLatin1String("claudeSystemPrompt")
                       || it.key() == QLatin1String("codexSystemPrompt") || it.key() == QLatin1String("geminiSystemPrompt")
                       || it.key() == QLatin1String("localSystemPrompt")) {
                if (!it->isString() || it->toString().size() > kMaxSystemPromptChars) {
                    cfg.problems.append({QStringLiteral("settings.json"),
                                         QStringLiteral("%1 must be a string of at most %2 characters").arg(it.key()).arg(kMaxSystemPromptChars)});
                } else if (it.key() == QLatin1String("sharedSystemPrompt")) {
                    cfg.sharedSystemPrompt = it->toString();
                } else if (it.key() == QLatin1String("claudeSystemPrompt")) {
                    cfg.claudeSystemPrompt = it->toString();
                } else if (it.key() == QLatin1String("codexSystemPrompt")) {
                    cfg.codexSystemPrompt = it->toString();
                } else if (it.key() == QLatin1String("geminiSystemPrompt")) {
                    cfg.geminiSystemPrompt = it->toString();
                } else {
                    cfg.localSystemPrompt = it->toString();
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
            const bool claude = it.key() == QLatin1String("claude");
            const bool codex = it.key() == QLatin1String("codex");
            const bool gemini = it.key() == QLatin1String("gemini");
            const bool local = it.key() == QLatin1String("local");
            if (!claude && !codex && !gemini && !local) {
                cfg.warnings << QStringLiteral("providers.json: \"%1\" is not used by this release").arg(it.key());
                continue;
            }
            if (!it->isObject()) {
                cfg.problems.append({QStringLiteral("providers.json"),
                                     QStringLiteral("%1 must be a JSON object").arg(it.key())});
                continue;
            }
            const QJsonObject entry = it->toObject();
            if (claude || codex) {
                if (!entry.contains(QStringLiteral("path")))
                    continue;
                (claude ? cfg.claudeOverrideSet : cfg.codexOverrideSet) = true;
                const QJsonValue path = entry.value(QStringLiteral("path"));
                if (path.isString())
                    (claude ? cfg.claudePathOverride : cfg.codexPathOverride) = path.toString();
                else
                    cfg.problems.append({QStringLiteral("providers.json"),
                                         QStringLiteral("%1.path must be a string").arg(it.key())});
            } else if (gemini) {
                auto readStr = [&](const char *k, QString &dst) {
                    const QString key = QString::fromLatin1(k);
                    if (!entry.contains(key))
                        return;
                    const QJsonValue v = entry.value(key);
                    if (v.isString())
                        dst = v.toString().trimmed();
                    else
                        cfg.problems.append({QStringLiteral("providers.json"),
                                             QStringLiteral("gemini.%1 must be a string").arg(key)});
                };
                readStr("apiKey", cfg.geminiApiKey);
                QString baseUrl;
                readStr("baseUrl", baseUrl);
                if (!baseUrl.isEmpty())
                    cfg.geminiBaseUrl = baseUrl;
                QString defaultModel;
                readStr("defaultModel", defaultModel);
                if (!defaultModel.isEmpty())
                    cfg.geminiDefaultModel = defaultModel;
            } else if (local) {
                auto readStr = [&](const char *k, QString &dst) {
                    const QString key = QString::fromLatin1(k);
                    if (!entry.contains(key))
                        return;
                    const QJsonValue v = entry.value(key);
                    if (v.isString())
                        dst = v.toString().trimmed();
                    else
                        cfg.problems.append({QStringLiteral("providers.json"),
                                             QStringLiteral("local.%1 must be a string").arg(key)});
                };
                QString backend;
                readStr("backend", backend);
                if (!backend.isEmpty()) {
                    if (isLocalBackend(backend))
                        cfg.localBackend = backend;
                    else
                        cfg.problems.append({QStringLiteral("providers.json"),
                                             QStringLiteral("local.backend must be \"ollama\" or \"open-webui\"")});
                }
                QString ollamaUrl;
                readStr("ollamaUrl", ollamaUrl);
                if (!ollamaUrl.isEmpty())
                    cfg.ollamaUrl = ollamaUrl;
                QString openWebUiUrl;
                readStr("openWebUiUrl", openWebUiUrl);
                if (!openWebUiUrl.isEmpty())
                    cfg.openWebUiUrl = openWebUiUrl;
                readStr("openWebUiApiKey", cfg.openWebUiApiKey);
                readStr("openTerminalPath", cfg.openTerminalPath);
                readStr("openTerminalUrl", cfg.openTerminalUrl);
                readStr("openTerminalApiKey", cfg.openTerminalApiKey);
                const QJsonValue mpValue = entry.value(QStringLiteral("modelParams"));
                if (entry.contains(QStringLiteral("modelParams")) && !mpValue.isObject()) {
                    cfg.problems.append({QStringLiteral("providers.json"), QStringLiteral("local.modelParams must be an object")});
                } else if (mpValue.isObject()) {
                    const QJsonObject mp = mpValue.toObject();
                    for (auto it = mp.begin(); it != mp.end(); ++it) {
                        const QString model = it.key().trimmed();
                        QString reason;
                        LocalModelParams params;
                        if (model.isEmpty() || model.size() > 256)
                            reason = QStringLiteral("model name must be 1..256 characters");
                        else if (!it.value().isObject())
                            reason = QStringLiteral("must be an object");
                        else
                            parseLocalModelParams(it.value().toObject(), &params, &reason);
                        if (!reason.isEmpty()) {
                            cfg.problems.append({QStringLiteral("providers.json"), QStringLiteral("local.modelParams.%1: %2").arg(it.key(), reason)});
                            continue;
                        }
                        if (!params.isEmpty())
                            cfg.localModelParams.insert(model, params);
                    }
                }
            }
        }
    }

    // Register configured secrets with the redactor so they never leak into events or logs.
    if (!cfg.geminiApiKey.isEmpty())
        Redactor::registerSecret(cfg.geminiApiKey);
    const QString envGeminiKey = qEnvironmentVariable("GEMINI_API_KEY").trimmed();
    if (!envGeminiKey.isEmpty())
        Redactor::registerSecret(envGeminiKey);
    if (!cfg.openWebUiApiKey.isEmpty())
        Redactor::registerSecret(cfg.openWebUiApiKey);
    if (!cfg.openTerminalApiKey.isEmpty())
        Redactor::registerSecret(cfg.openTerminalApiKey);

    return cfg;
}

bool isDesktopAppearance(const QString &value)
{
    return value == QLatin1String("system") || value == QLatin1String("light") || value == QLatin1String("dark");
}

bool saveUserSettings(const UserConfig &config, QString *error, const QString &directory)
{
    QJsonObject obj;
    if (isDesktopAppearance(config.desktopAppearance) && config.desktopAppearance != QLatin1String("system"))
        obj.insert(QStringLiteral("desktopAppearance"), config.desktopAppearance);
    if (!config.userName.trimmed().isEmpty())
        obj.insert(QStringLiteral("userName"), config.userName.trimmed());
    obj.insert(QStringLiteral("allowBypassPermissions"), config.allowBypassPermissions);
    if (config.diffMaxFileBytes > 0)
        obj.insert(QStringLiteral("diffMaxFileBytes"), double(config.diffMaxFileBytes));
    if (config.diffMaxTotalBytes > 0)
        obj.insert(QStringLiteral("diffMaxTotalBytes"), double(config.diffMaxTotalBytes));
    if (config.imageProvider != QLatin1String("gpt"))
        obj.insert(QStringLiteral("imageProvider"), config.imageProvider);
    if (config.imageProviderFallback)
        obj.insert(QStringLiteral("imageProviderFallback"), true);
    if (!config.shareSystemPrompt)
        obj.insert(QStringLiteral("shareSystemPrompt"), false);
    if (!config.sharedSystemPrompt.isEmpty())
        obj.insert(QStringLiteral("sharedSystemPrompt"), config.sharedSystemPrompt);
    if (!config.claudeSystemPrompt.isEmpty())
        obj.insert(QStringLiteral("claudeSystemPrompt"), config.claudeSystemPrompt);
    if (!config.codexSystemPrompt.isEmpty())
        obj.insert(QStringLiteral("codexSystemPrompt"), config.codexSystemPrompt);
    if (!config.geminiSystemPrompt.isEmpty())
        obj.insert(QStringLiteral("geminiSystemPrompt"), config.geminiSystemPrompt);
    if (!config.localSystemPrompt.isEmpty())
        obj.insert(QStringLiteral("localSystemPrompt"), config.localSystemPrompt);
    if (!config.sessionNaming)
        obj.insert(QStringLiteral("sessionNaming"), false);
    if (!config.sessionNamingPrompt.isEmpty())
        obj.insert(QStringLiteral("sessionNamingPrompt"), config.sessionNamingPrompt);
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

bool saveProviderSettings(const UserConfig &config, QString *error, const QString &directory)
{
    if (!isLocalBackend(config.localBackend)) {
        if (error)
            *error = QStringLiteral("localBackend must be \"ollama\" or \"open-webui\"");
        return false;
    }
    for (const auto &[label, url, allowEmpty] : {
             std::tuple{QStringLiteral("geminiBaseUrl"), config.geminiBaseUrl, false},
             std::tuple{QStringLiteral("ollamaUrl"), config.ollamaUrl, false},
             std::tuple{QStringLiteral("openWebUiUrl"), config.openWebUiUrl, false},
             std::tuple{QStringLiteral("openTerminalUrl"), config.openTerminalUrl, true},
         }) {
        const QString urlErr = validateEndpointUrl(url, allowEmpty);
        if (!urlErr.isEmpty()) {
            if (error)
                *error = QStringLiteral("%1: %2").arg(label, urlErr);
            return false;
        }
    }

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

    QJsonObject gemini;
    if (!config.geminiApiKey.trimmed().isEmpty())
        gemini.insert(QStringLiteral("apiKey"), config.geminiApiKey.trimmed());
    if (!config.geminiBaseUrl.trimmed().isEmpty())
        gemini.insert(QStringLiteral("baseUrl"), config.geminiBaseUrl.trimmed());
    if (!config.geminiDefaultModel.trimmed().isEmpty())
        gemini.insert(QStringLiteral("defaultModel"), config.geminiDefaultModel.trimmed());
    obj.insert(QStringLiteral("gemini"), gemini);

    QJsonObject local;
    local.insert(QStringLiteral("backend"), config.localBackend);
    if (!config.ollamaUrl.trimmed().isEmpty())
        local.insert(QStringLiteral("ollamaUrl"), config.ollamaUrl.trimmed());
    if (!config.openWebUiUrl.trimmed().isEmpty())
        local.insert(QStringLiteral("openWebUiUrl"), config.openWebUiUrl.trimmed());
    if (!config.openWebUiApiKey.trimmed().isEmpty())
        local.insert(QStringLiteral("openWebUiApiKey"), config.openWebUiApiKey.trimmed());
    if (!config.openTerminalPath.trimmed().isEmpty())
        local.insert(QStringLiteral("openTerminalPath"), config.openTerminalPath.trimmed());
    if (!config.openTerminalUrl.trimmed().isEmpty())
        local.insert(QStringLiteral("openTerminalUrl"), config.openTerminalUrl.trimmed());
    if (!config.openTerminalApiKey.trimmed().isEmpty())
        local.insert(QStringLiteral("openTerminalApiKey"), config.openTerminalApiKey.trimmed());
    QJsonObject modelParams;
    for (auto it = config.localModelParams.cbegin(); it != config.localModelParams.cend(); ++it) {
        if (!it.key().trimmed().isEmpty() && !it.value().isEmpty())
            modelParams.insert(it.key().trimmed(), localModelParamsToJson(it.value()));
    }
    if (!modelParams.isEmpty())
        local.insert(QStringLiteral("modelParams"), modelParams);
    obj.insert(QStringLiteral("local"), local);

    if (!config.geminiApiKey.trimmed().isEmpty())
        Redactor::registerSecret(config.geminiApiKey.trimmed());
    if (!config.openWebUiApiKey.trimmed().isEmpty())
        Redactor::registerSecret(config.openWebUiApiKey.trimmed());
    if (!config.openTerminalApiKey.trimmed().isEmpty())
        Redactor::registerSecret(config.openTerminalApiKey.trimmed());

    return PrivateFiles::writeJson(filePath, obj, error);
}

QString effectiveGeminiApiKey(const UserConfig &config)
{
    if (!config.geminiApiKey.trimmed().isEmpty())
        return config.geminiApiKey.trimmed();
    return qEnvironmentVariable("GEMINI_API_KEY").trimmed();
}

LocalModelParams effectiveLocalModelParams(const UserConfig &config, const QString &model)
{
    return mergeLocalModelParams(config.localModelParams.value(QStringLiteral("*")),
                                 config.localModelParams.value(model.trimmed()));
}

bool isLocalBackend(const QString &value)
{
    return value == QLatin1String("ollama") || value == QLatin1String("open-webui");
}

QString validateEndpointUrl(const QString &rawUrl, bool allowEmpty)
{
    const QString trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return allowEmpty ? QString() : QStringLiteral("endpoint URL cannot be empty");
    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty())
        return QStringLiteral("invalid URL");
    if (!url.userName().isEmpty() || !url.password().isEmpty())
        return QStringLiteral("URL must not contain embedded credentials");
    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("https"))
        return {};
    if (scheme == QLatin1String("http")) {
        const QString host = url.host().toLower();
        if (host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1")
            || host == QLatin1String("::1") || host == QLatin1String("[::1]"))
            return {};
        return QStringLiteral("http:// is only allowed for loopback hosts (localhost, 127.0.0.1, [::1]); use https:// for remote hosts");
    }
    return QStringLiteral("URL scheme must be https:// (or http:// on loopback)");
}

} // namespace licode
