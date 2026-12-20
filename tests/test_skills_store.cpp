// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "skillsstore.h"
#include "redactor.h"

#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <sys/stat.h>

using namespace licode;

namespace {

mode_t fileMode(const QString &path)
{
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0)
        return 0;
    return st.st_mode & 0777;
}

class MockOpenWebUiServer : public QObject
{
    Q_OBJECT
public:
    explicit MockOpenWebUiServer(QObject *parent = nullptr)
        : QObject(parent)
        , m_server(this)
    {
        connect(&m_server, &QTcpServer::newConnection, this, &MockOpenWebUiServer::onConnection);
    }

    bool start()
    {
        return m_server.listen(QHostAddress::LocalHost, 0);
    }

    QUrl baseUrl() const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()), QUrl::StrictMode);
    }

    QString expectedBearer;
    int promptsStatus = 200;
    QByteArray promptsBody = QByteArrayLiteral("[]");
    int skillsStatus = 200;
    QByteArray skillsBody = QByteArrayLiteral("[]");
    QStringList seenAuthHeaders;
    QStringList seenPaths;

private:
    void onConnection()
    {
        while (QTcpSocket *sock = m_server.nextPendingConnection()) {
            auto buf = std::make_shared<QByteArray>();
            connect(sock, &QTcpSocket::readyRead, this, [this, sock, buf]() {
                buf->append(sock->readAll());
                const qsizetype hdrEnd = buf->indexOf("\r\n\r\n");
                if (hdrEnd == -1)
                    return;

                const QByteArray headerBlock = buf->left(hdrEnd);
                const QList<QByteArray> lines = headerBlock.split('\n');
                if (lines.isEmpty())
                    return;
                const QList<QByteArray> reqLine = lines.first().trimmed().split(' ');
                const QString path = reqLine.size() >= 2 ? QString::fromUtf8(reqLine.at(1)) : QString();
                seenPaths.append(path);

                QString authHeader;
                for (qsizetype i = 1; i < lines.size(); ++i) {
                    const QByteArray line = lines.at(i).trimmed();
                    const qsizetype colon = line.indexOf(':');
                    if (colon > 0 && line.left(colon).toLower() == "authorization")
                        authHeader = QString::fromUtf8(line.mid(colon + 1).trimmed());
                }
                seenAuthHeaders.append(authHeader);

                int status = 404;
                QByteArray body = QByteArrayLiteral("{\"detail\":\"not found\"}");
                if (!expectedBearer.isEmpty() && authHeader != QStringLiteral("Bearer ") + expectedBearer) {
                    status = 401;
                    body = QByteArrayLiteral("{\"detail\":\"unauthorized\"}");
                } else if (path == QLatin1String("/api/v1/prompts/")) {
                    status = promptsStatus;
                    body = promptsBody;
                } else if (path == QLatin1String("/api/v1/skills/")) {
                    status = skillsStatus;
                    body = skillsBody;
                }

                const QByteArray statusText = status == 200 ? QByteArrayLiteral("OK")
                    : (status == 401 ? QByteArrayLiteral("Unauthorized") : QByteArrayLiteral("Not Found"));
                QByteArray resp = QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(status) + QByteArrayLiteral(" ")
                    + statusText + QByteArrayLiteral("\r\nContent-Type: application/json\r\nContent-Length: ")
                    + QByteArray::number(body.size()) + QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + body;
                sock->write(resp);
                sock->disconnectFromHost();
            });
            connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    }

    QTcpServer m_server;
};

} // namespace

class TestSkillsStore : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void skillCrudAndPermissions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cfgDir = dir.path() + QStringLiteral("/licode");

        NativeSkill s1;
        s1.name = QStringLiteral("Code Review");
        s1.description = QStringLiteral("Thorough code review checklist");
        s1.content = QStringLiteral("# Review\nCheck edge cases and error handling.");
        s1.enabled = true;

        QString err;
        QVERIFY2(saveSkill(s1, &err, cfgDir), qPrintable(err));
        QCOMPARE(s1.slug, QStringLiteral("code-review"));

        const QString skillFile = cfgDir + QStringLiteral("/skills/code-review/SKILL.md");
        QVERIFY(QFileInfo::exists(skillFile));
        QCOMPARE(fileMode(cfgDir), mode_t(0700));
        QCOMPARE(fileMode(cfgDir + QStringLiteral("/skills")), mode_t(0700));
        QCOMPARE(fileMode(cfgDir + QStringLiteral("/skills/code-review")), mode_t(0700));
        QCOMPARE(fileMode(skillFile), mode_t(0600));

        NativeSkill s2;
        s2.name = QStringLiteral("Disabled Skill");
        s2.description = QStringLiteral("Should not appear in prompt");
        s2.content = QStringLiteral("Never inject this.");
        s2.enabled = false;
        QVERIFY2(saveSkill(s2, &err, cfgDir), qPrintable(err));

        const QList<NativeSkill> listed = listSkills(cfgDir);
        QCOMPARE(listed.size(), 2);
        QCOMPARE(listed.at(0).slug, QStringLiteral("code-review"));
        QCOMPARE(listed.at(0).enabled, true);
        QVERIFY(listed.at(0).content.contains(QStringLiteral("Check edge cases")));
        QCOMPARE(listed.at(1).slug, QStringLiteral("disabled-skill"));
        QCOMPARE(listed.at(1).enabled, false);

        const QString sysBlock = formatEnabledSkillsForSystemPrompt(listed);
        QVERIFY(sysBlock.contains(QStringLiteral("<skills>")));
        QVERIFY(sysBlock.contains(QStringLiteral("Code Review")));
        QVERIFY(!sysBlock.contains(QStringLiteral("Disabled Skill")));

        QVERIFY2(deleteSkill(QStringLiteral("code-review"), &err, cfgDir), qPrintable(err));
        QCOMPARE(listSkills(cfgDir).size(), 1);
    }

    void commandCrudAndPermissions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cfgDir = dir.path() + QStringLiteral("/licode");

        NativeCommand c1;
        c1.name = QStringLiteral("/review");
        c1.title = QStringLiteral("Code Review");
        c1.description = QStringLiteral("Review changes");
        c1.argumentHint = QStringLiteral("<file>");
        c1.content = QStringLiteral("Please review {{input}} carefully.");

        QString err;
        QVERIFY2(saveCommand(c1, &err, cfgDir), qPrintable(err));
        QCOMPARE(c1.name, QStringLiteral("review"));
        QCOMPARE(fileMode(commandsFilePath(cfgDir)), mode_t(0600));

        const QList<NativeCommand> listed = listCommands(cfgDir);
        QCOMPARE(listed.size(), 1);
        QCOMPARE(listed.first().name, QStringLiteral("review"));
        QCOMPARE(listed.first().argumentHint, QStringLiteral("<file>"));

        QVERIFY2(deleteCommand(QStringLiteral("review"), &err, cfgDir), qPrintable(err));
        QVERIFY(listCommands(cfgDir).isEmpty());
    }

    void commandExpansion()
    {
        NativeCommand c1;
        c1.name = QStringLiteral("review");
        c1.content = QStringLiteral("Review this target: {{input}}");

        NativeCommand c2;
        c2.name = QStringLiteral("summarize");
        c2.content = QStringLiteral("Summarize the following:");

        NativeCommand c3;
        c3.name = QStringLiteral("clip");
        c3.content = QStringLiteral("Explain: {{CLIPBOARD}} / {{PROMPT}}");

        const QList<NativeCommand> cmds = {c1, c2, c3};

        bool matched = false;
        QCOMPARE(expandCommandText(QStringLiteral("/review src/main.cpp"), cmds, &matched),
                 QStringLiteral("Review this target: src/main.cpp"));
        QVERIFY(matched);

        QCOMPARE(expandCommandText(QStringLiteral("/summarize some long text"), cmds, &matched),
                 QStringLiteral("Summarize the following:\n\nsome long text"));
        QVERIFY(matched);

        QCOMPARE(expandCommandText(QStringLiteral("/clip foo bar"), cmds, &matched),
                 QStringLiteral("Explain: foo bar / foo bar"));
        QVERIFY(matched);

        QCOMPARE(expandCommandText(QStringLiteral("/unknown arg"), cmds, &matched),
                 QStringLiteral("/unknown arg"));
        QVERIFY(!matched);

        QCOMPARE(expandCommandText(QStringLiteral("plain prompt"), cmds, &matched),
                 QStringLiteral("plain prompt"));
        QVERIFY(!matched);
    }

    void openWebUiTemplateVariables()
    {
        NativeCommand c;
        c.name = QStringLiteral("orchestrate");
        c.content = QStringLiteral("Mode: {{routing | select:options=[\"auto (a)\",\"light (b)\"]:default=\"auto (a)\"}}\nTask:\n{{task | textarea:required}}\nNotes: {{notes | textarea}}\nAgain: {{ task }} on {{CURRENT_DATE}}");
        bool matched = false;
        QCOMPARE(expandCommandText(QStringLiteral("/orchestrate fix the bug"), {c}, &matched),
                 QStringLiteral("Mode: auto (a)\nTask:\nfix the bug\nNotes: \nAgain: fix the bug on {{CURRENT_DATE}}"));
        QVERIFY(matched);
    }

    void openWebUiCurrentExportFormat()
    {
        // Shapes of current Open WebUI prompt and skill exports.
        const QByteArray prompts("[{\"id\":\"b5\",\"command\":\"orchestrate\",\"name\":\"orchestrate\",\"content\":\"Routing: {{routing | select:options=[\\\"x\\\"]:default=\\\"x\\\"}}\\nTask:\\n{{task | textarea:required}}\",\"is_active\":true}]");
        QString err;
        OpenWebUiImportPreview p = parseOpenWebUiExportJson(prompts, {}, {}, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(p.commands.size(), 1);
        QCOMPARE(p.commands.first().command.name, QStringLiteral("orchestrate"));
        QCOMPARE(p.commands.first().command.argumentHint, QStringLiteral("<task>"));

        const QByteArray skills("[{\"id\":\"task-orchestrator\",\"name\":\"Task Orchestrator\",\"description\":\"Plans tasks.\",\"files\":[{\"path\":\"SKILL.md\",\"content\":\"---\\nname: task-orchestrator\\ndescription: From frontmatter.\\n---\\n\\n# Task Orchestrator\\n\\nBody text.\"}],\"is_active\":true},{\"id\":\"no-desc\",\"name\":\"No Desc\",\"files\":[{\"path\":\"notes/SKILL.md\",\"content\":\"---\\ndescription: Only here.\\n---\\nBody two.\"}],\"is_active\":false},{\"id\":\"empty\",\"name\":\"Empty\",\"files\":[]}]");
        p = parseOpenWebUiExportJson(skills, {}, {}, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(p.skills.size(), 2);
        const NativeSkill &a = p.skills.at(0).skill;
        QCOMPARE(a.slug, QStringLiteral("task-orchestrator"));
        QCOMPARE(a.name, QStringLiteral("Task Orchestrator"));
        QCOMPARE(a.description, QStringLiteral("Plans tasks."));
        QCOMPARE(a.content, QStringLiteral("# Task Orchestrator\n\nBody text."));
        const NativeSkill &b = p.skills.at(1).skill;
        QCOMPARE(b.description, QStringLiteral("Only here."));
        QCOMPARE(b.content, QStringLiteral("Body two."));
        QVERIFY(!b.enabled);
    }

    void openWebUiJsonImportAndRedaction()
    {
        NativeSkill existingSkill;
        existingSkill.slug = QStringLiteral("cpp-style");
        existingSkill.name = QStringLiteral("C++ Style");

        NativeCommand existingCmd;
        existingCmd.name = QStringLiteral("review");

        const QByteArray json = QByteArrayLiteral(R"({
            "prompts": [
                {
                    "command": "/review",
                    "title": "Code Review",
                    "content": "Review {{input}} using key sk-1234567890abcdefghijklmnop"
                },
                {
                    "command": "/refactor",
                    "title": "Refactor",
                    "content": "Refactor {{PROMPT}}"
                }
            ],
            "skills": [
                {
                    "id": "cpp-style",
                    "name": "C++ Style",
                    "description": "Strict C++20",
                    "content": "Avoid raw pointers."
                },
                {
                    "id": "security",
                    "name": "Security Audit",
                    "description": "Check OWASP",
                    "content": "Check auth and input validation."
                }
            ]
        })");

        QString err;
        const OpenWebUiImportPreview preview =
            parseOpenWebUiExportJson(json, {existingSkill}, {existingCmd}, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(preview.commands.size(), 2);
        QCOMPARE(preview.skills.size(), 2);

        QCOMPARE(preview.commands.at(0).command.name, QStringLiteral("review"));
        QVERIFY(preview.commands.at(0).conflict);
        QVERIFY(!preview.commands.at(0).command.content.contains(QStringLiteral("sk-1234567890")));
        QVERIFY(preview.commands.at(0).command.content.contains(Redactor::kMask));

        QCOMPARE(preview.commands.at(1).command.name, QStringLiteral("refactor"));
        QVERIFY(!preview.commands.at(1).conflict);

        QCOMPARE(preview.skills.at(0).skill.slug, QStringLiteral("cpp-style"));
        QVERIFY(preview.skills.at(0).conflict);
        QCOMPARE(preview.skills.at(1).skill.slug, QStringLiteral("security"));
        QVERIFY(!preview.skills.at(1).conflict);
    }

    void openWebUiLiveImporter()
    {
        MockOpenWebUiServer server;
        QVERIFY(server.start());
        server.expectedBearer = QStringLiteral("test-token-123");
        server.promptsBody = QByteArrayLiteral(R"([
            {"command": "/fix", "title": "Fix Bug", "content": "Fix: {{input}}"}
        ])");
        server.skillsBody = QByteArrayLiteral(R"([
            {"id": "qt-expert", "name": "Qt Expert", "description": "Qt6 best practices", "content": "Use QStringLiteral."}
        ])");

        OpenWebUiImporter importer;
        bool called = false;
        bool okResult = false;
        OpenWebUiImportPreview previewResult;
        QString errResult;

        QEventLoop loop;
        QTimer::singleShot(5000, &loop, &QEventLoop::quit);
        importer.fetchPreview(server.baseUrl(), QStringLiteral("test-token-123"), {}, {},
                              [&](bool ok, const OpenWebUiImportPreview &preview, const QString &error) {
                                  called = true;
                                  okResult = ok;
                                  previewResult = preview;
                                  errResult = error;
                                  loop.quit();
                              });
        loop.exec();

        QVERIFY(called);
        QVERIFY2(okResult, qPrintable(errResult));
        QCOMPARE(previewResult.commands.size(), 1);
        QCOMPARE(previewResult.commands.first().command.name, QStringLiteral("fix"));
        QCOMPARE(previewResult.skills.size(), 1);
        QCOMPARE(previewResult.skills.first().skill.slug, QStringLiteral("qt-expert"));
        QVERIFY(previewResult.warnings.isEmpty());

        // Test graceful handling when /api/v1/skills/ returns 404
        server.skillsStatus = 404;
        called = false;
        okResult = false;
        previewResult = {};
        errResult.clear();

        QEventLoop loop2;
        QTimer::singleShot(5000, &loop2, &QEventLoop::quit);
        importer.fetchPreview(server.baseUrl(), QStringLiteral("test-token-123"), {}, {},
                              [&](bool ok, const OpenWebUiImportPreview &preview, const QString &error) {
                                  called = true;
                                  okResult = ok;
                                  previewResult = preview;
                                  errResult = error;
                                  loop2.quit();
                              });
        loop2.exec();

        QVERIFY(called);
        QVERIFY2(okResult, qPrintable(errResult));
        QCOMPARE(previewResult.commands.size(), 1);
        QVERIFY(previewResult.skills.isEmpty());
        QVERIFY(!previewResult.warnings.isEmpty());
    }
};

QTEST_MAIN(TestSkillsStore)
#include "test_skills_store.moc"
