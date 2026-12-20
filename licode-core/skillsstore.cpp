// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "skillsstore.h"

#include "privatefiles.h"
#include "redactor.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <optional>
#include <sys/stat.h>

namespace licode {

namespace {

constexpr qint64 kMaxSkillFileBytes = 256 * 1024;
constexpr qint64 kMaxCommandsFileBytes = 2 * 1024 * 1024;
constexpr int kImportRequestTimeoutMs = 15000;

QString capLength(const QString &s, qsizetype maxChars)
{
    return s.size() > maxChars ? s.left(maxChars) : s;
}

QString sanitizeSingleLine(const QString &s, qsizetype maxChars)
{
    QString out = s;
    out.replace(QLatin1Char('\r'), QLatin1Char(' '));
    out.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return capLength(out.trimmed(), maxChars);
}

QString yamlEscape(const QString &value)
{
    QString escaped;
    escaped.reserve(value.size() + 8);
    escaped.append(QLatin1Char('"'));
    for (QChar ch : value) {
        if (ch == QLatin1Char('\\'))
            escaped.append(QStringLiteral("\\\\"));
        else if (ch == QLatin1Char('"'))
            escaped.append(QStringLiteral("\\\""));
        else if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r'))
            escaped.append(QLatin1Char(' '));
        else
            escaped.append(ch);
    }
    escaped.append(QLatin1Char('"'));
    return escaped;
}

QString yamlUnescape(const QString &raw)
{
    const QString t = raw.trimmed();
    if (t.size() >= 2 && t.startsWith(QLatin1Char('"')) && t.endsWith(QLatin1Char('"'))) {
        QString out;
        out.reserve(t.size() - 2);
        for (qsizetype i = 1; i + 1 < t.size(); ++i) {
            if (t.at(i) == QLatin1Char('\\') && i + 2 < t.size()) {
                ++i;
                const QChar next = t.at(i);
                if (next == QLatin1Char('n'))
                    out.append(QLatin1Char('\n'));
                else if (next == QLatin1Char('t'))
                    out.append(QLatin1Char('\t'));
                else
                    out.append(next);
            } else {
                out.append(t.at(i));
            }
        }
        return out;
    }
    if (t.size() >= 2 && t.startsWith(QLatin1Char('\'')) && t.endsWith(QLatin1Char('\''))) {
        QString inner = t.mid(1, t.size() - 2);
        inner.replace(QStringLiteral("''"), QStringLiteral("'"));
        return inner;
    }
    return t;
}

QString serializeSkillMarkdown(const NativeSkill &skill)
{
    QString out;
    out += QStringLiteral("---\n");
    out += QStringLiteral("name: ") + yamlEscape(sanitizeSingleLine(skill.name, kMaxSkillNameChars)) + QLatin1Char('\n');
    out += QStringLiteral("description: ") + yamlEscape(sanitizeSingleLine(skill.description, kMaxSkillDescriptionChars))
        + QLatin1Char('\n');
    out += QStringLiteral("enabled: ") + (skill.enabled ? QStringLiteral("true") : QStringLiteral("false"))
        + QLatin1Char('\n');
    const QString src = skill.source.trimmed().isEmpty() ? QStringLiteral("local") : skill.source.trimmed();
    out += QStringLiteral("source: ") + yamlEscape(sanitizeSingleLine(src, 64)) + QLatin1Char('\n');
    out += QStringLiteral("---\n\n");
    out += capLength(skill.content, kMaxSkillContentChars);
    if (!out.endsWith(QLatin1Char('\n')))
        out += QLatin1Char('\n');
    return out;
}

NativeSkill parseSkillMarkdown(const QString &slug, const QString &raw)
{
    NativeSkill skill;
    skill.slug = slug;
    skill.name = slug;
    skill.enabled = true;
    skill.source = QStringLiteral("local");

    QString text = raw;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

    if (text.startsWith(QStringLiteral("---\n"))) {
        const qsizetype endIdx = text.indexOf(QStringLiteral("\n---"), 4);
        if (endIdx != -1) {
            const QString frontmatter = text.mid(4, endIdx - 4);
            qsizetype bodyStart = endIdx + 4;
            if (bodyStart < text.size() && text.at(bodyStart) == QLatin1Char('\n'))
                ++bodyStart;
            while (bodyStart < text.size() && text.at(bodyStart) == QLatin1Char('\n'))
                ++bodyStart;
            skill.content = capLength(text.mid(bodyStart), kMaxSkillContentChars);

            const QStringList lines = frontmatter.split(QLatin1Char('\n'));
            for (const QString &line : lines) {
                const qsizetype colon = line.indexOf(QLatin1Char(':'));
                if (colon <= 0)
                    continue;
                const QString key = line.left(colon).trimmed().toLower();
                const QString val = yamlUnescape(line.mid(colon + 1));
                if (key == QLatin1String("name") && !val.isEmpty())
                    skill.name = sanitizeSingleLine(val, kMaxSkillNameChars);
                else if (key == QLatin1String("description"))
                    skill.description = sanitizeSingleLine(val, kMaxSkillDescriptionChars);
                else if (key == QLatin1String("enabled"))
                    skill.enabled = (val.trimmed().toLower() != QLatin1String("false"));
                else if (key == QLatin1String("source") && !val.isEmpty())
                    skill.source = sanitizeSingleLine(val, 64);
            }
            return skill;
        }
    }

    skill.content = capLength(text, kMaxSkillContentChars);
    return skill;
}

QString xmlAttrEscape(const QString &value)
{
    QString out = value;
    out.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
    out.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
    out.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
    out.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
    return out;
}

bool writeCommandsList(const QList<NativeCommand> &commands, QString *error, const QString &configDir)
{
    QJsonArray arr;
    for (const NativeCommand &cmd : commands) {
        arr.append(QJsonObject{
            {QStringLiteral("name"), cmd.name},
            {QStringLiteral("title"), cmd.title},
            {QStringLiteral("description"), cmd.description},
            {QStringLiteral("content"), cmd.content},
            {QStringLiteral("argument_hint"), cmd.argumentHint},
            {QStringLiteral("source"), cmd.source.isEmpty() ? QStringLiteral("local") : cmd.source},
        });
    }
    const QJsonObject root{
        {QStringLiteral("version"), 1},
        {QStringLiteral("commands"), arr},
    };
    return PrivateFiles::writeJson(commandsFilePath(configDir), root, error);
}

QString redactAndCap(const QString &text, qsizetype maxChars, bool singleLine)
{
    const QString redacted = Redactor::redact(text);
    return singleLine ? sanitizeSingleLine(redacted, maxChars) : capLength(redacted, maxChars);
}

// Open WebUI prompt variables: {{name}} or {{name | type:options}}, where
// options may hold default="..." (select:options=[...]:default="x").
const QRegularExpression &templateVariablePattern()
{
    static const QRegularExpression re(QStringLiteral(R"(\{\{\s*([A-Za-z_][A-Za-z0-9_ ]*?)\s*(?:\|([^{}]*))?\}\})"));
    return re;
}

bool isArgumentPlaceholder(const QString &name)
{
    const QString n = name.toLower();
    return n == QLatin1String("input") || n == QLatin1String("prompt") || n == QLatin1String("clipboard");
}

bool isSystemVariable(const QString &name)
{
    // Open WebUI fills these itself (CURRENT_DATE, USER_NAME, ...).
    return name == name.toUpper() && !isArgumentPlaceholder(name);
}

std::optional<QString> templateDefault(const QString &options)
{
    static const QRegularExpression re(QStringLiteral(R"re(default\s*=\s*"([^"]*)")re"));
    const QRegularExpressionMatch m = re.match(options);
    if (m.hasMatch())
        return m.captured(1);
    return std::nullopt;
}

// The variable the command's arguments fill: the first one without a default.
QString commandArgumentVariable(const QString &content)
{
    auto it = templateVariablePattern().globalMatch(content);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString name = m.captured(1).trimmed();
        if (isArgumentPlaceholder(name) || isSystemVariable(name))
            continue;
        if (!templateDefault(m.captured(2)))
            return name;
    }
    return {};
}

void collectOpenWebUiItem(const QJsonObject &obj,
                          bool forceSkill,
                          bool forceCommand,
                          const QSet<QString> &existingSkillSlugs,
                          const QSet<QString> &existingCommandNames,
                          QSet<QString> &seenSkillSlugs,
                          QSet<QString> &seenCommandNames,
                          OpenWebUiImportPreview &preview)
{
    const bool hasCommandField = obj.contains(QStringLiteral("command"))
        && obj.value(QStringLiteral("command")).isString()
        && !obj.value(QStringLiteral("command")).toString().trimmed().isEmpty();

    const bool isCommand = forceCommand || (!forceSkill && hasCommandField);
    if (isCommand) {
        QString rawCmd = obj.value(QStringLiteral("command")).toString();
        if (rawCmd.trimmed().isEmpty())
            rawCmd = obj.value(QStringLiteral("name")).toString();
        const QString name = normalizeCommandName(rawCmd);
        const QString content = redactAndCap(obj.value(QStringLiteral("content")).toString(),
                                             kMaxCommandContentChars, false);
        if (name.isEmpty() || content.trimmed().isEmpty())
            return;
        const QString key = name.toLower();
        if (seenCommandNames.contains(key))
            return;
        seenCommandNames.insert(key);

        NativeCommand cmd;
        cmd.name = name;
        cmd.title = redactAndCap(obj.value(QStringLiteral("title")).toString(), kMaxCommandTitleChars, true);
        QString desc = obj.value(QStringLiteral("description")).toString();
        if (desc.trimmed().isEmpty())
            desc = cmd.title;
        cmd.description = redactAndCap(desc, kMaxCommandDescriptionChars, true);
        cmd.content = content;
        cmd.argumentHint = redactAndCap(obj.value(QStringLiteral("argument_hint")).toString(),
                                        kMaxCommandHintChars, true);
        if (cmd.argumentHint.isEmpty()) {
            const QString arg = commandArgumentVariable(cmd.content);
            if (!arg.isEmpty())
                cmd.argumentHint = sanitizeSingleLine(QLatin1Char('<') + arg + QLatin1Char('>'), kMaxCommandHintChars);
        }
        cmd.source = QStringLiteral("open-webui");

        OpenWebUiImportPreview::CommandCandidate cand;
        cand.command = cmd;
        cand.conflict = existingCommandNames.contains(key);
        preview.commands.append(cand);
        return;
    }

    // Skill item
    const QString rawId = obj.value(QStringLiteral("id")).toString();
    const QString rawName = obj.value(QStringLiteral("name")).toString();
    const QString rawTitle = obj.value(QStringLiteral("title")).toString();
    const QString nameSource = !rawName.trimmed().isEmpty()
        ? rawName
        : (!rawTitle.trimmed().isEmpty() ? rawTitle : rawId);
    const QString slugSource = !rawId.trimmed().isEmpty() ? rawId : nameSource;

    const QString slug = normalizeSkillSlug(slugSource);
    QString rawContent = obj.value(QStringLiteral("content")).toString();
    QString rawDescription = obj.value(QStringLiteral("description")).toString();
    if (rawContent.trimmed().isEmpty()) {
        // Newer Open WebUI exports keep the text in files[]: a SKILL.md with
        // frontmatter. Use SKILL.md, or the only file there is.
        const QJsonArray files = obj.value(QStringLiteral("files")).toArray();
        QString fileText;
        for (const QJsonValue &f : files) {
            const QString path = f.toObject().value(QStringLiteral("path")).toString();
            if (QFileInfo(path).fileName().compare(QStringLiteral("SKILL.md"), Qt::CaseInsensitive) == 0) {
                fileText = f.toObject().value(QStringLiteral("content")).toString();
                break;
            }
        }
        if (fileText.isEmpty() && files.size() == 1)
            fileText = files.first().toObject().value(QStringLiteral("content")).toString();
        if (!fileText.trimmed().isEmpty()) {
            const NativeSkill fromFile = parseSkillMarkdown(slug, fileText);
            rawContent = fromFile.content;
            if (rawDescription.trimmed().isEmpty())
                rawDescription = fromFile.description;
        }
    }
    const QString content = redactAndCap(rawContent, kMaxSkillContentChars, false);
    if (slug.isEmpty() || content.trimmed().isEmpty())
        return;
    if (seenSkillSlugs.contains(slug))
        return;
    seenSkillSlugs.insert(slug);

    NativeSkill skill;
    skill.slug = slug;
    skill.name = redactAndCap(nameSource, kMaxSkillNameChars, true);
    if (skill.name.isEmpty())
        skill.name = slug;
    skill.description = redactAndCap(rawDescription, kMaxSkillDescriptionChars, true);
    skill.content = content;
    skill.enabled = obj.value(QStringLiteral("is_active")).toBool(true);
    skill.source = QStringLiteral("open-webui");

    OpenWebUiImportPreview::SkillCandidate cand;
    cand.skill = skill;
    cand.conflict = existingSkillSlugs.contains(slug);
    preview.skills.append(cand);
}

void collectOpenWebUiJsonValue(const QJsonValue &root,
                               bool forceSkill,
                               bool forceCommand,
                               const QSet<QString> &existingSkillSlugs,
                               const QSet<QString> &existingCommandNames,
                               QSet<QString> &seenSkillSlugs,
                               QSet<QString> &seenCommandNames,
                               OpenWebUiImportPreview &preview)
{
    if (root.isArray()) {
        const QJsonArray arr = root.toArray();
        for (const QJsonValue &v : arr) {
            if (v.isObject()) {
                collectOpenWebUiItem(v.toObject(), forceSkill, forceCommand,
                                     existingSkillSlugs, existingCommandNames,
                                     seenSkillSlugs, seenCommandNames, preview);
            }
        }
        return;
    }
    if (root.isObject()) {
        const QJsonObject obj = root.toObject();
        bool foundContainer = false;
        if (obj.value(QStringLiteral("prompts")).isArray()) {
            foundContainer = true;
            collectOpenWebUiJsonValue(obj.value(QStringLiteral("prompts")), false, true,
                                      existingSkillSlugs, existingCommandNames,
                                      seenSkillSlugs, seenCommandNames, preview);
        }
        if (obj.value(QStringLiteral("commands")).isArray()) {
            foundContainer = true;
            collectOpenWebUiJsonValue(obj.value(QStringLiteral("commands")), false, true,
                                      existingSkillSlugs, existingCommandNames,
                                      seenSkillSlugs, seenCommandNames, preview);
        }
        if (obj.value(QStringLiteral("skills")).isArray()) {
            foundContainer = true;
            collectOpenWebUiJsonValue(obj.value(QStringLiteral("skills")), true, false,
                                      existingSkillSlugs, existingCommandNames,
                                      seenSkillSlugs, seenCommandNames, preview);
        }
        if (obj.value(QStringLiteral("data")).isArray()) {
            foundContainer = true;
            collectOpenWebUiJsonValue(obj.value(QStringLiteral("data")), forceSkill, forceCommand,
                                      existingSkillSlugs, existingCommandNames,
                                      seenSkillSlugs, seenCommandNames, preview);
        }
        if (obj.value(QStringLiteral("items")).isArray()) {
            foundContainer = true;
            collectOpenWebUiJsonValue(obj.value(QStringLiteral("items")), forceSkill, forceCommand,
                                      existingSkillSlugs, existingCommandNames,
                                      seenSkillSlugs, seenCommandNames, preview);
        }
        if (!foundContainer) {
            collectOpenWebUiItem(obj, forceSkill, forceCommand,
                                 existingSkillSlugs, existingCommandNames,
                                 seenSkillSlugs, seenCommandNames, preview);
        }
    }
}

QUrl joinEndpoint(const QUrl &base, const QString &suffix)
{
    QUrl url = base;
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    url.setPath(path + suffix);
    return url;
}

} // namespace

QString normalizeSkillSlug(const QString &raw)
{
    QString out;
    out.reserve(qMin(raw.size(), kMaxSkillSlugChars));
    bool prevDash = false;
    for (QChar ch : raw.trimmed().toLower()) {
        if ((ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
            || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
            || ch == QLatin1Char('_')) {
            out.append(ch);
            prevDash = false;
        } else if (ch == QLatin1Char('-') || ch.isSpace() || ch == QLatin1Char('/') || ch == QLatin1Char('.')) {
            if (!out.isEmpty() && !prevDash) {
                out.append(QLatin1Char('-'));
                prevDash = true;
            }
        }
        if (out.size() >= kMaxSkillSlugChars)
            break;
    }
    while (out.endsWith(QLatin1Char('-')) || out.endsWith(QLatin1Char('_')))
        out.chop(1);
    while (out.startsWith(QLatin1Char('-')) || out.startsWith(QLatin1Char('_')))
        out.remove(0, 1);
    return out;
}

QString normalizeCommandName(const QString &raw)
{
    QString t = raw.trimmed();
    while (t.startsWith(QLatin1Char('/')))
        t.remove(0, 1);
    QString out;
    out.reserve(qMin(t.size(), kMaxCommandNameChars));
    bool prevDash = false;
    for (QChar ch : t) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char(':')
            || ch == QLatin1Char('.') || ch == QLatin1Char('-')) {
            out.append(ch);
            prevDash = (ch == QLatin1Char('-'));
        } else if (ch.isSpace()) {
            if (!out.isEmpty() && !prevDash) {
                out.append(QLatin1Char('-'));
                prevDash = true;
            }
        }
        if (out.size() >= kMaxCommandNameChars)
            break;
    }
    while (out.endsWith(QLatin1Char('-')))
        out.chop(1);
    return out;
}

QString skillsDirectory(const QString &configDir)
{
    return configDir + QStringLiteral("/skills");
}

QString commandsFilePath(const QString &configDir)
{
    return configDir + QStringLiteral("/commands.json");
}

QList<NativeSkill> listSkills(const QString &configDir)
{
    QList<NativeSkill> skills;
    const QString root = skillsDirectory(configDir);
    if (!QFileInfo(root).isDir())
        return skills;
    if (!PrivateFiles::privacyProblem(root, true).isEmpty())
        return skills;

    const QDir dir(root);
    const QStringList entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &entry : entries) {
        const QString slug = normalizeSkillSlug(entry);
        if (slug.isEmpty() || slug != entry)
            continue;
        const QString skillDir = dir.filePath(entry);
        if (!PrivateFiles::privacyProblem(skillDir, true).isEmpty())
            continue;
        const QString skillFile = skillDir + QStringLiteral("/SKILL.md");
        if (!QFileInfo::exists(skillFile))
            continue;
        if (!PrivateFiles::privacyProblem(skillFile, false).isEmpty())
            continue;
        QFile f(skillFile);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QString raw = QString::fromUtf8(f.read(kMaxSkillFileBytes));
        skills.append(parseSkillMarkdown(slug, raw));
    }

    std::sort(skills.begin(), skills.end(), [](const NativeSkill &a, const NativeSkill &b) {
        const int cmp = a.name.compare(b.name, Qt::CaseInsensitive);
        return cmp != 0 ? cmp < 0 : a.slug < b.slug;
    });
    return skills;
}

bool saveSkill(NativeSkill &skill, QString *error, const QString &configDir)
{
    skill.name = sanitizeSingleLine(skill.name, kMaxSkillNameChars);
    if (skill.name.isEmpty()) {
        if (error)
            *error = QStringLiteral("Skill name cannot be empty");
        return false;
    }
    const QString slug = normalizeSkillSlug(skill.slug.isEmpty() ? skill.name : skill.slug);
    if (slug.isEmpty()) {
        if (error)
            *error = QStringLiteral("Skill slug cannot be empty");
        return false;
    }
    skill.slug = slug;
    skill.description = sanitizeSingleLine(skill.description, kMaxSkillDescriptionChars);
    skill.content = capLength(skill.content, kMaxSkillContentChars);
    if (skill.source.trimmed().isEmpty())
        skill.source = QStringLiteral("local");
    else
        skill.source = sanitizeSingleLine(skill.source, 64);

    if (!PrivateFiles::ensureDirectory(configDir, error))
        return false;
    const QString root = skillsDirectory(configDir);
    if (!PrivateFiles::ensureDirectory(root, error))
        return false;
    const QString skillDir = root + QLatin1Char('/') + slug;
    if (!PrivateFiles::ensureDirectory(skillDir, error))
        return false;

    const QString filePath = skillDir + QStringLiteral("/SKILL.md");
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("%1: %2").arg(filePath, file.errorString());
        return false;
    }
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(serializeSkillMarkdown(skill).toUtf8());
    if (!file.commit()) {
        if (error)
            *error = QStringLiteral("%1: %2").arg(filePath, file.errorString());
        return false;
    }
    ::chmod(QFile::encodeName(filePath).constData(), 0600);
    return true;
}

bool deleteSkill(const QString &slug, QString *error, const QString &configDir)
{
    const QString norm = normalizeSkillSlug(slug);
    if (norm.isEmpty() || norm != slug.trimmed()) {
        if (error)
            *error = QStringLiteral("Invalid skill slug");
        return false;
    }
    const QString root = skillsDirectory(configDir);
    const QString skillDir = root + QLatin1Char('/') + norm;
    if (!QFileInfo::exists(skillDir)) {
        if (error)
            *error = QStringLiteral("Skill \"%1\" not found").arg(norm);
        return false;
    }
    if (!PrivateFiles::privacyProblem(skillDir, true).isEmpty()) {
        if (error)
            *error = QStringLiteral("Skill directory is not private");
        return false;
    }
    const QString filePath = skillDir + QStringLiteral("/SKILL.md");
    if (QFileInfo::exists(filePath) && !QFile::remove(filePath)) {
        if (error)
            *error = QStringLiteral("Could not remove %1").arg(filePath);
        return false;
    }
    QDir(root).rmdir(norm);
    return true;
}

QList<NativeCommand> listCommands(const QString &configDir)
{
    QList<NativeCommand> commands;
    const PrivateFiles::ReadResult res = PrivateFiles::readJson(commandsFilePath(configDir), kMaxCommandsFileBytes);
    if (!res.ok)
        return commands;

    const QJsonArray arr = res.object.value(QStringLiteral("commands")).toArray();
    QSet<QString> seen;
    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        const QJsonObject o = v.toObject();
        const QString name = normalizeCommandName(o.value(QStringLiteral("name")).toString());
        if (name.isEmpty())
            continue;
        const QString key = name.toLower();
        if (seen.contains(key))
            continue;
        seen.insert(key);

        NativeCommand cmd;
        cmd.name = name;
        cmd.title = sanitizeSingleLine(o.value(QStringLiteral("title")).toString(), kMaxCommandTitleChars);
        cmd.description = sanitizeSingleLine(o.value(QStringLiteral("description")).toString(),
                                             kMaxCommandDescriptionChars);
        cmd.content = capLength(o.value(QStringLiteral("content")).toString(), kMaxCommandContentChars);
        cmd.argumentHint = sanitizeSingleLine(o.value(QStringLiteral("argument_hint")).toString(),
                                              kMaxCommandHintChars);
        const QString src = o.value(QStringLiteral("source")).toString();
        cmd.source = src.trimmed().isEmpty() ? QStringLiteral("local") : sanitizeSingleLine(src, 64);
        commands.append(cmd);
    }

    std::sort(commands.begin(), commands.end(), [](const NativeCommand &a, const NativeCommand &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return commands;
}

bool saveCommand(NativeCommand &command, QString *error, const QString &configDir)
{
    command.name = normalizeCommandName(command.name);
    if (command.name.isEmpty()) {
        if (error)
            *error = QStringLiteral("Command name cannot be empty");
        return false;
    }
    command.title = sanitizeSingleLine(command.title, kMaxCommandTitleChars);
    command.description = sanitizeSingleLine(command.description, kMaxCommandDescriptionChars);
    command.content = capLength(command.content, kMaxCommandContentChars);
    if (command.content.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("Command content cannot be empty");
        return false;
    }
    command.argumentHint = sanitizeSingleLine(command.argumentHint, kMaxCommandHintChars);
    command.source = command.source.trimmed().isEmpty() ? QStringLiteral("local")
                                                        : sanitizeSingleLine(command.source, 64);

    if (!PrivateFiles::ensureDirectory(configDir, error))
        return false;

    QList<NativeCommand> commands = listCommands(configDir);
    bool replaced = false;
    for (NativeCommand &existing : commands) {
        if (existing.name.compare(command.name, Qt::CaseInsensitive) == 0) {
            existing = command;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        commands.append(command);

    std::sort(commands.begin(), commands.end(), [](const NativeCommand &a, const NativeCommand &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return writeCommandsList(commands, error, configDir);
}

bool deleteCommand(const QString &name, QString *error, const QString &configDir)
{
    const QString norm = normalizeCommandName(name);
    if (norm.isEmpty()) {
        if (error)
            *error = QStringLiteral("Invalid command name");
        return false;
    }
    QList<NativeCommand> commands = listCommands(configDir);
    const qsizetype before = commands.size();
    commands.removeIf([&norm](const NativeCommand &c) {
        return c.name.compare(norm, Qt::CaseInsensitive) == 0;
    });
    if (commands.size() == before) {
        if (error)
            *error = QStringLiteral("Command \"/%1\" not found").arg(norm);
        return false;
    }
    return writeCommandsList(commands, error, configDir);
}

QString expandCommandText(const QString &text, const QList<NativeCommand> &commands, bool *matched)
{
    if (matched)
        *matched = false;
    const QString trimmed = text.trimmed();
    if (!trimmed.startsWith(QLatin1Char('/')) || trimmed.size() < 2)
        return text;

    qsizetype splitAt = 1;
    while (splitAt < trimmed.size() && !trimmed.at(splitAt).isSpace())
        ++splitAt;

    const QString token = trimmed.mid(1, splitAt - 1);
    const QString args = trimmed.mid(splitAt).trimmed();

    for (const NativeCommand &cmd : commands) {
        if (cmd.name.compare(token, Qt::CaseInsensitive) != 0)
            continue;
        if (matched)
            *matched = true;

        // {{input}}/{{prompt}}/{{clipboard}} and the first variable without a
        // default take the arguments; other variables take their default or
        // become empty. Unknown upper-case names (Open WebUI system variables
        // like {{CURRENT_DATE}}) are left alone.
        const QString argVariable = commandArgumentVariable(cmd.content);
        bool replacedPlaceholder = false;
        QString out;
        qsizetype last = 0;
        auto it = templateVariablePattern().globalMatch(cmd.content);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            const QString name = m.captured(1).trimmed();
            out += cmd.content.mid(last, m.capturedStart() - last);
            last = m.capturedEnd();
            if (isArgumentPlaceholder(name) || name == argVariable) {
                out += args;
                replacedPlaceholder = true;
            } else if (isSystemVariable(name)) {
                out += m.captured(0);
            } else {
                out += templateDefault(m.captured(2)).value_or(QString());
            }
        }
        out += cmd.content.mid(last);
        if (!replacedPlaceholder && !args.isEmpty())
            out += QStringLiteral("\n\n") + args;
        return out;
    }
    return text;
}

QString formatEnabledSkillsForSystemPrompt(const QList<NativeSkill> &skills)
{
    QStringList blocks;
    for (const NativeSkill &skill : skills) {
        if (!skill.enabled || skill.content.trimmed().isEmpty())
            continue;
        QString attrs = QStringLiteral("name=\"") + xmlAttrEscape(skill.name) + QLatin1Char('"');
        if (!skill.description.trimmed().isEmpty())
            attrs += QStringLiteral(" description=\"") + xmlAttrEscape(skill.description) + QLatin1Char('"');
        blocks.append(QStringLiteral("<skill ") + attrs + QStringLiteral(">\n")
                      + skill.content.trimmed()
                      + QStringLiteral("\n</skill>"));
    }
    if (blocks.isEmpty())
        return {};
    return QStringLiteral("<skills>\n") + blocks.join(QStringLiteral("\n\n")) + QStringLiteral("\n</skills>");
}

OpenWebUiImportPreview parseOpenWebUiExportJson(const QByteArray &jsonBytes,
                                                const QList<NativeSkill> &existingSkills,
                                                const QList<NativeCommand> &existingCommands,
                                                QString *error)
{
    OpenWebUiImportPreview preview;
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || doc.isNull()) {
        if (error)
            *error = QStringLiteral("Invalid JSON: %1").arg(parseErr.errorString());
        return preview;
    }

    QSet<QString> existingSkillSlugs;
    for (const NativeSkill &s : existingSkills)
        existingSkillSlugs.insert(s.slug);
    QSet<QString> existingCommandNames;
    for (const NativeCommand &c : existingCommands)
        existingCommandNames.insert(c.name.toLower());

    QSet<QString> seenSkillSlugs;
    QSet<QString> seenCommandNames;

    if (doc.isArray()) {
        collectOpenWebUiJsonValue(doc.array(), false, false,
                                  existingSkillSlugs, existingCommandNames,
                                  seenSkillSlugs, seenCommandNames, preview);
    } else if (doc.isObject()) {
        collectOpenWebUiJsonValue(doc.object(), false, false,
                                  existingSkillSlugs, existingCommandNames,
                                  seenSkillSlugs, seenCommandNames, preview);
    } else {
        if (error)
            *error = QStringLiteral("JSON root must be an array or object");
    }

    return preview;
}

OpenWebUiImporter::OpenWebUiImporter(QObject *parent)
    : QObject(parent)
    , m_nam(this)
{
}

void OpenWebUiImporter::fetchPreview(const QUrl &baseUrl,
                                     const QString &apiKey,
                                     const QList<NativeSkill> &existingSkills,
                                     const QList<NativeCommand> &existingCommands,
                                     PreviewCallback callback)
{
    const QString urlErr = validateEndpointUrl(baseUrl.toString());
    if (!urlErr.isEmpty()) {
        if (callback)
            callback(false, {}, QStringLiteral("Open WebUI URL: %1").arg(urlErr));
        return;
    }

    struct State {
        int remaining = 2;
        bool promptsDone = false;
        bool skillsDone = false;
        bool promptsOk = false;
        bool skillsOk = false;
        int promptsStatus = 0;
        int skillsStatus = 0;
        QString promptsError;
        QString skillsError;
        QByteArray promptsBody;
        QByteArray skillsBody;
        QList<NativeSkill> existingSkills;
        QList<NativeCommand> existingCommands;
        PreviewCallback callback;
    };

    auto state = std::make_shared<State>();
    state->existingSkills = existingSkills;
    state->existingCommands = existingCommands;
    state->callback = std::move(callback);

    auto finishIfReady = [state]() {
        if (state->remaining > 0)
            return;

        if (!state->promptsOk && !state->skillsOk) {
            QString msg = !state->promptsError.isEmpty() ? state->promptsError : state->skillsError;
            if (msg.isEmpty())
                msg = QStringLiteral("Could not fetch prompts or skills from Open WebUI");
            if (state->callback)
                state->callback(false, {}, Redactor::redact(msg));
            return;
        }

        OpenWebUiImportPreview preview;
        QSet<QString> existingSkillSlugs;
        for (const NativeSkill &s : state->existingSkills)
            existingSkillSlugs.insert(s.slug);
        QSet<QString> existingCommandNames;
        for (const NativeCommand &c : state->existingCommands)
            existingCommandNames.insert(c.name.toLower());
        QSet<QString> seenSkillSlugs;
        QSet<QString> seenCommandNames;

        if (state->promptsOk) {
            if (!state->promptsBody.trimmed().isEmpty()) {
                QJsonParseError err{};
                const QJsonDocument doc = QJsonDocument::fromJson(state->promptsBody, &err);
                if (err.error == QJsonParseError::NoError) {
                    const QJsonValue root = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
                    collectOpenWebUiJsonValue(root, false, true,
                                              existingSkillSlugs, existingCommandNames,
                                              seenSkillSlugs, seenCommandNames, preview);
                } else {
                    preview.warnings.append(QStringLiteral("Prompts endpoint returned invalid JSON"));
                }
            }
        } else if (state->promptsStatus == 404 || state->promptsStatus == 405) {
            preview.warnings.append(QStringLiteral("Open WebUI /api/v1/prompts/ endpoint not available on this server"));
        } else if (!state->promptsError.isEmpty()) {
            preview.warnings.append(QStringLiteral("Prompts: %1").arg(Redactor::redact(state->promptsError)));
        }

        if (state->skillsOk) {
            if (!state->skillsBody.trimmed().isEmpty()) {
                QJsonParseError err{};
                const QJsonDocument doc = QJsonDocument::fromJson(state->skillsBody, &err);
                if (err.error == QJsonParseError::NoError) {
                    const QJsonValue root = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
                    collectOpenWebUiJsonValue(root, true, false,
                                              existingSkillSlugs, existingCommandNames,
                                              seenSkillSlugs, seenCommandNames, preview);
                } else {
                    preview.warnings.append(QStringLiteral("Skills endpoint returned invalid JSON"));
                }
            }
        } else if (state->skillsStatus == 404 || state->skillsStatus == 405) {
            preview.warnings.append(QStringLiteral("Open WebUI /api/v1/skills/ endpoint not available on this server"));
        } else if (!state->skillsError.isEmpty()) {
            preview.warnings.append(QStringLiteral("Skills: %1").arg(Redactor::redact(state->skillsError)));
        }

        if (state->callback)
            state->callback(true, preview, {});
    };

    auto startGet = [this, &baseUrl, &apiKey, state, finishIfReady](const QString &suffix, bool isPrompts) {
        QNetworkRequest req(joinEndpoint(baseUrl, suffix));
        req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("licode"));
        req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
        if (!apiKey.trimmed().isEmpty()) {
            req.setRawHeader(QByteArrayLiteral("Authorization"),
                             QByteArrayLiteral("Bearer ") + apiKey.trimmed().toUtf8());
        }
        req.setTransferTimeout(kImportRequestTimeoutMs);

        QNetworkReply *reply = m_nam.get(req);
        connect(reply, &QNetworkReply::finished, this, [reply, state, isPrompts, finishIfReady]() {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray body = reply->readAll();
            const bool ok = (reply->error() == QNetworkReply::NoError && status >= 200 && status < 300);
            QString errMsg;
            if (!ok) {
                if (status == 401 || status == 403)
                    errMsg = QStringLiteral("Authentication failed (HTTP %1) — check your Open WebUI API key").arg(status);
                else if (status > 0)
                    errMsg = QStringLiteral("HTTP %1: %2").arg(status).arg(reply->errorString());
                else
                    errMsg = reply->errorString();
            }
            reply->deleteLater();

            if (isPrompts) {
                state->promptsDone = true;
                state->promptsOk = ok;
                state->promptsStatus = status;
                state->promptsBody = body;
                state->promptsError = errMsg;
            } else {
                state->skillsDone = true;
                state->skillsOk = ok;
                state->skillsStatus = status;
                state->skillsBody = body;
                state->skillsError = errMsg;
            }
            --state->remaining;
            finishIfReady();
        });
    };

    startGet(QStringLiteral("/api/v1/prompts/"), true);
    startGet(QStringLiteral("/api/v1/skills/"), false);
}

} // namespace licode
