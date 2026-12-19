// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"
#include "codex/codexversion.h"
#include "runtimeenvironment.h"

#include <QList>
#include <QProcessEnvironment>
#include <QString>
#include <optional>

namespace licode {

// Read-only checks of an installed Codex, run from the filesystem root.
struct CodexVersionProbe {
    bool ran = false;
    std::optional<CodexVersion> version;
    QString rawOutput; // first line, redacted
    QString error;
};

// `account/read` and `model/list` over a short `codex app-server` exchange.
// Neither reads the credential store itself nor contacts a model. Only
// `account.type` and `requiresOpenaiAuth` are read from account/read: its
// email, plan and workspace fields are never stored or shown.
struct CodexAccountProbe {
    bool ran = false;
    std::optional<bool> loggedIn; // an account is present
    QString accountType;          // "chatgpt", "apiKey", "amazonBedrock", "gcp"
    bool requiresOpenaiAuth = false;
    QList<ModelInfo> models;
    bool modelsReported = false;
    QString error;
};

CodexVersionProbe probeCodexVersion(const QString &executable, int timeoutMs = 15000,
                                    const QProcessEnvironment &env = defaultRuntimeEnvironment());
CodexAccountProbe probeCodexAccount(const QString &executable, int timeoutMs = 20000,
                                    const QProcessEnvironment &env = defaultRuntimeEnvironment());

// Parses a model/list result's `data` into Licode's model list (hidden
// models left out). Shared by the probe and CodexSession.
QList<ModelInfo> parseCodexModelList(const QJsonObject &result);

} // namespace licode
