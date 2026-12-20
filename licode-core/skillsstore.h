// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "config.h"

#include <QByteArray>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <functional>

namespace licode {

inline constexpr qsizetype kMaxSkillSlugChars = 64;
inline constexpr qsizetype kMaxSkillNameChars = 128;
inline constexpr qsizetype kMaxSkillDescriptionChars = 512;
inline constexpr qsizetype kMaxSkillContentChars = 65536;
inline constexpr qsizetype kMaxCommandNameChars = 64;
inline constexpr qsizetype kMaxCommandTitleChars = 128;
inline constexpr qsizetype kMaxCommandDescriptionChars = 512;
inline constexpr qsizetype kMaxCommandHintChars = 128;
inline constexpr qsizetype kMaxCommandContentChars = 32768;

struct NativeSkill {
    QString slug;        // directory name under skills/<slug>/SKILL.md
    QString name;        // human-readable display name
    QString description; // short summary
    QString content;     // markdown body
    bool enabled = true;
    QString source = QStringLiteral("local"); // "local" or "open-webui"
};

struct NativeCommand {
    QString name;         // normalized without leading '/', e.g. "review"
    QString title;        // optional display title
    QString description;  // short summary for autocomplete
    QString content;      // prompt template
    QString argumentHint; // optional hint, e.g. "<file>"
    QString source = QStringLiteral("local"); // "local" or "open-webui"
};

struct OpenWebUiImportPreview {
    struct SkillCandidate {
        NativeSkill skill;
        bool conflict = false;
    };
    struct CommandCandidate {
        NativeCommand command;
        bool conflict = false;
    };

    QList<SkillCandidate> skills;
    QList<CommandCandidate> commands;
    QStringList warnings;
};

QString normalizeSkillSlug(const QString &raw);
QString normalizeCommandName(const QString &raw);

QString skillsDirectory(const QString &configDir = configDirectory());
QString commandsFilePath(const QString &configDir = configDirectory());

QList<NativeSkill> listSkills(const QString &configDir = configDirectory());
bool saveSkill(NativeSkill &skill, QString *error, const QString &configDir = configDirectory());
bool deleteSkill(const QString &slug, QString *error, const QString &configDir = configDirectory());

QList<NativeCommand> listCommands(const QString &configDir = configDirectory());
bool saveCommand(NativeCommand &command, QString *error, const QString &configDir = configDirectory());
bool deleteCommand(const QString &name, QString *error, const QString &configDir = configDirectory());

// If text starts with `/<name>` matching a native Licode command, substitutes
// `{{input}}` / `{{PROMPT}}` / `{{CLIPBOARD}}` (or appends trailing arguments)
// and returns the expanded prompt text. Otherwise returns text unchanged.
QString expandCommandText(const QString &text, const QList<NativeCommand> &commands, bool *matched = nullptr);

// Formats enabled native skills into a `<skills>` block suitable for appending
// to an OpenAI-compatible system prompt. Returns empty when no skills are enabled.
QString formatEnabledSkillsForSystemPrompt(const QList<NativeSkill> &skills);

// Parses an Open WebUI exported JSON document (prompts array, skills array,
// or object containing `prompts` / `skills` / `data` / `items`).
OpenWebUiImportPreview parseOpenWebUiExportJson(const QByteArray &jsonBytes,
                                                const QList<NativeSkill> &existingSkills,
                                                const QList<NativeCommand> &existingCommands,
                                                QString *error = nullptr);

// Async HTTP client that fetches prompts and skills from a live Open WebUI
// instance (`GET /api/v1/prompts/` and `GET /api/v1/skills/`).
class OpenWebUiImporter : public QObject
{
    Q_OBJECT
public:
    explicit OpenWebUiImporter(QObject *parent = nullptr);

    using PreviewCallback =
        std::function<void(bool ok, const OpenWebUiImportPreview &preview, const QString &error)>;

    void fetchPreview(const QUrl &baseUrl,
                      const QString &apiKey,
                      const QList<NativeSkill> &existingSkills,
                      const QList<NativeCommand> &existingCommands,
                      PreviewCallback callback);

private:
    QNetworkAccessManager m_nam;
};

} // namespace licode
