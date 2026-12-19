// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Reading the user's own Claude Code and Codex stores (0.2): synthetic
// copies from tests/fixtures/stores (make_stores.py), never real data.
// The stores are untrusted input and are never modified.

#include "import/runtimestores.h"

#include "testutil.h"

#include <QCryptographicHash>
#include <QDirIterator>

using namespace licode;
using namespace testutil;

namespace {

const QString kClaudeId = QStringLiteral("11111111-2222-4333-8444-555555555555");
const QString kClaudeId2 = QStringLiteral("66666666-7777-4888-9999-000000000000");
const QString kCodexId = QStringLiteral("01a2b3c4-0000-7000-8000-00000000c0de");

void copyTree(const QString &from, const QString &to)
{
    QDirIterator it(from, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString src = it.next();
        const QString dst = to + QLatin1Char('/') + QDir(from).relativeFilePath(src);
        QDir().mkpath(QFileInfo(dst).path());
        QVERIFY(QFile::copy(src, dst));
    }
}

// Every file under `dir` with its content hash.
QMap<QString, QByteArray> treeHashes(const QString &dir)
{
    QMap<QString, QByteArray> out;
    QDirIterator it(dir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        QFile f(p);
        QByteArray h;
        if (QFileInfo(p).isFile() && f.open(QIODevice::ReadOnly))
            h = QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
        out.insert(p, h + QByteArray::number(QFileInfo(p).lastModified().toMSecsSinceEpoch()));
    }
    return out;
}

struct Stores {
    Sandbox sb;
    RuntimeStores stores;

    Stores()
    {
        const QString src = synthetic("stores");
        copyTree(src + QStringLiteral("/claude"), sb.home + QStringLiteral("/.claude"));
        copyTree(src + QStringLiteral("/codex"), sb.home + QStringLiteral("/.codex"));
        copyTree(src + QStringLiteral("/agents"), sb.home + QStringLiteral("/.agents"));
        QProcessEnvironment e;
        e.insert(QStringLiteral("HOME"), sb.home);
        stores = RuntimeStores::fromEnvironment(e);
    }
};

const QStringList kNeverShown = {
    QStringLiteral("SYNTHETICSTORESECRET"), QStringLiteral("SYNTHETICCODEXSECRET"), QStringLiteral("LABELLEDSECRET"),
    QStringLiteral("synthetic.person@example.invalid"), QStringLiteral("Synthetic Org"),
    QStringLiteral("PRIVATE-REASONING-MARKER"), QStringLiteral("ENCRYPTED-MARKER"), QStringLiteral("SIDECHAIN-MARKER"),
    QStringLiteral("FILE-HISTORY-MARKER"), QStringLiteral("DEVELOPER-MARKER"), QStringLiteral("ENVCTX-MARKER"),
    QStringLiteral("EVENT-MARKER"), QStringLiteral("IGNORED-MARKER"), QStringLiteral("BAD-ID-MARKER"),
    QStringLiteral("TOOL-RESULT-MARKER"), QStringLiteral("FUNCTION-OUTPUT-MARKER"), QStringLiteral("\x1b"),
};

void verifyNothingSensitive(const QByteArray &text)
{
    for (const QString &marker : kNeverShown)
        QVERIFY2(!text.contains(marker.toUtf8()), qPrintable(QStringLiteral("leaked: ") + marker));
}

} // namespace

class TestImport : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void listsSessionsOfBothRuntimes()
    {
        Stores s;
        const QList<ImportedSession> list = listImportedSessions(s.stores);
        QCOMPARE(list.size(), 3);
        // Most recent first.
        QCOMPARE(list.at(0).runtime, Runtime::Codex);
        QCOMPARE(list.at(0).id, kCodexId);
        QCOMPARE(list.at(0).title, QStringLiteral("Config loader rename")); // session_index name
        QCOMPARE(list.at(0).project, QStringLiteral("/synthetic/projects/alpha"));
        QVERIFY(!list.at(0).projectExists);
        QCOMPARE(list.at(0).model, QStringLiteral("gpt-synthetic-6"));
        QCOMPARE(list.at(0).runtimeVersion, QStringLiteral("0.178.0"));
        QCOMPARE(list.at(0).messages, 2);

        QCOMPARE(list.at(1).runtime, Runtime::Claude);
        QCOMPARE(list.at(1).id, kClaudeId);
        QCOMPARE(list.at(1).title, QStringLiteral("Login bug")); // custom-title
        QCOMPARE(list.at(1).messages, 3);                         // wrappers, tool results, sidechains not counted
        QCOMPARE(list.at(1).model, QStringLiteral("claude-synthetic-5"));
        QCOMPARE(list.at(2).id, kClaudeId2);
        QCOMPARE(list.at(2).title, QStringLiteral("Add a README"));

        QCOMPARE(listImportedSessions(s.stores, Runtime::Claude).size(), 2);
        QCOMPARE(listImportedSessions(s.stores, Runtime::Codex).size(), 1);
        // A second listing comes from the cache and is the same.
        QCOMPARE(listImportedSessions(s.stores).size(), 3);
    }

    void claudeTranscriptIsRedactedAndFiltered()
    {
        Stores s;
        QString error;
        const auto t = readImportedTranscript(s.stores, Runtime::Claude, kClaudeId, &error);
        QVERIFY2(t, qPrintable(error));
        QStringList roles;
        for (const TranscriptEntry &e : t->entries)
            roles << e.role;
        QCOMPARE(roles, (QStringList{QStringLiteral("user"), QStringLiteral("assistant"), QStringLiteral("tool"),
                                     QStringLiteral("assistant")}));
        QVERIFY(t->entries.at(0).text.startsWith(QStringLiteral("Fix the login bug. My key is ")));
        QVERIFY(t->entries.at(0).text.contains(QStringLiteral("[REDACTED")));
        QCOMPARE(t->entries.at(2).tool, QStringLiteral("Read"));
        QVERIFY(t->entries.at(2).text.contains(QStringLiteral("login.py")));
        // Escape sequences are dropped.
        QCOMPARE(t->entries.at(3).text, QStringLiteral("Fixed: the session cookie was not [31mrenewed[0m."));
        verifyNothingSensitive(QJsonDocument(t->toJson()).toJson());
    }

    void codexTranscriptIsRedactedAndFiltered()
    {
        Stores s;
        QString error;
        const auto t = readImportedTranscript(s.stores, Runtime::Codex, kCodexId, &error);
        QVERIFY2(t, qPrintable(error));
        QCOMPARE(t->entries.size(), 3);
        QCOMPARE(t->entries.at(0).role, QStringLiteral("user"));
        QVERIFY(t->entries.at(0).text.startsWith(QStringLiteral("Rename the config loader.")));
        QCOMPARE(t->entries.at(1).role, QStringLiteral("tool"));
        QCOMPARE(t->entries.at(1).tool, QStringLiteral("shell"));
        QVERIFY(t->entries.at(1).text.contains(QStringLiteral("load_config")));
        QCOMPARE(t->entries.at(2).text, QStringLiteral("Renamed load_config to read_config."));
        verifyNothingSensitive(QJsonDocument(t->toJson()).toJson());
    }

    void rejectsBadIds()
    {
        Stores s;
        QString error;
        QVERIFY(!readImportedTranscript(s.stores, Runtime::Claude, QStringLiteral("../../etc/passwd"), &error));
        QVERIFY(!readImportedTranscript(s.stores, Runtime::Claude, QStringLiteral("not a session"), &error));
        QVERIFY(!readImportedTranscript(s.stores, Runtime::Codex, QStringLiteral("no-such-thread"), &error));
        Runtime r;
        QString id;
        QVERIFY(parseSessionReference(QStringLiteral("codex:") + kCodexId, &r, &id));
        QCOMPARE(r, Runtime::Codex);
        QVERIFY(!parseSessionReference(QStringLiteral("gemini:abc"), &r, &id));
        QVERIFY(!parseSessionReference(QStringLiteral("claude:../x"), &r, &id));
        QVERIFY(!parseSessionReference(QStringLiteral("claude:"), &r, &id));
    }

    void symlinksAreNotFollowed()
    {
        Stores s;
        // A link in the store pointing outside it is ignored.
        QTemporaryDir outside;
        QFile f(outside.filePath(QStringLiteral("secret.jsonl")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(R"({"type":"user","sessionId":"77777777-7777-4777-8777-777777777777","cwd":"/x","message":{"content":"OUTSIDE-MARKER"}})" "\n");
        f.close();
        QVERIFY(QFile::link(f.fileName(), s.sb.home + QStringLiteral("/.claude/projects/-synthetic-projects-alpha/"
                                                                     "77777777-7777-4777-8777-777777777777.jsonl")));
        QVERIFY(QFile::link(outside.path(), s.sb.home + QStringLiteral("/.codex/sessions/2026/11/linked")));
        for (const ImportedSession &se : listImportedSessions(s.stores))
            QVERIFY(se.id != QLatin1String("77777777-7777-4777-8777-777777777777"));
        QString error;
        QVERIFY(!readImportedTranscript(s.stores, Runtime::Claude, QStringLiteral("77777777-7777-4777-8777-777777777777"), &error));
    }

    void storesAreNeverModified()
    {
        Stores s;
        const auto before = treeHashes(s.sb.home);
        QString error;
        listImportedSessions(s.stores);
        readImportedTranscript(s.stores, Runtime::Claude, kClaudeId, &error);
        readImportedTranscript(s.stores, Runtime::Codex, kCodexId, &error);
        listImportedSkills(s.stores);
        for (const char *what : {"sessions", "projects", "skills"})
            runLicode({QStringLiteral("import"), QString::fromLatin1(what), QStringLiteral("--json")}, s.sb.env(), s.sb.project);
        runLicode({QStringLiteral("import"), QStringLiteral("show"), QStringLiteral("claude:") + kClaudeId}, s.sb.env(),
                  s.sb.project);
        QCOMPARE(treeHashes(s.sb.home), before);
    }

    void projectsComeFromSessions()
    {
        Stores s;
        const QList<ImportedProject> projects = importedProjects(listImportedSessions(s.stores));
        QCOMPARE(projects.size(), 2);
        QCOMPARE(projects.at(0).path, QStringLiteral("/synthetic/projects/alpha"));
        QCOMPARE(projects.at(0).sessions, 2);
        QCOMPARE(projects.at(0).runtimes.size(), 2);
        QCOMPARE(projects.at(1).path, QStringLiteral("/synthetic/projects/beta"));
    }

    void listsUserSkills()
    {
        Stores s;
        const QList<ImportedSkill> skills = listImportedSkills(s.stores);
        QCOMPARE(skills.size(), 3);
        QMap<QString, ImportedSkill> byName;
        for (const ImportedSkill &sk : skills)
            byName.insert(sk.name, sk);
        // ~/.claude/skills: Claude Code loads it, and Licode offers it to Codex.
        QCOMPARE(byName.value(QStringLiteral("release-notes")).availableTo,
                 (QList<Runtime>{Runtime::Claude, Runtime::Codex}));
        QCOMPARE(byName.value(QStringLiteral("lint-fix")).availableTo, QList<Runtime>{Runtime::Codex});
        QCOMPARE(byName.value(QStringLiteral("db-migrate")).availableTo, QList<Runtime>{Runtime::Codex});
        QVERIFY(byName.value(QStringLiteral("db-migrate")).description.contains(QStringLiteral("[REDACTED")));
        QVERIFY(!byName.value(QStringLiteral("db-migrate")).description.contains(QStringLiteral("SYNTHETICSTORESECRET")));
    }

    void cliListsAndShows()
    {
        Stores s;
        Run r = runLicode({QStringLiteral("import"), QStringLiteral("sessions"), QStringLiteral("--json")}, s.sb.env(),
                          s.sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonArray sessions = r.json().value(QStringLiteral("sessions")).toArray();
        QCOMPARE(sessions.size(), 3);
        QCOMPARE(sessions.at(0).toObject().value(QStringLiteral("ref")).toString(), QStringLiteral("codex:") + kCodexId);
        verifyNothingSensitive(r.out);

        r = runLicode({QStringLiteral("import")}, s.sb.env(), s.sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(r.out.contains("Login bug"));
        QVERIFY(r.out.contains((QStringLiteral("codex:") + kCodexId).toUtf8()));
        verifyNothingSensitive(r.out);

        r = runLicode({QStringLiteral("import"), QStringLiteral("sessions"), QStringLiteral("--runtime"),
                       QStringLiteral("codex"), QStringLiteral("--json")},
                      s.sb.env(), s.sb.project);
        QCOMPARE(r.json().value(QStringLiteral("sessions")).toArray().size(), 1);

        r = runLicode({QStringLiteral("import"), QStringLiteral("show"), QStringLiteral("codex:") + kCodexId},
                      s.sb.env(), s.sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(r.out.contains("Renamed load_config to read_config."));
        QVERIFY(r.out.contains((QStringLiteral("licode --resume codex:") + kCodexId).toUtf8()));
        verifyNothingSensitive(r.out);

        r = runLicode({QStringLiteral("import"), QStringLiteral("projects")}, s.sb.env(), s.sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(r.out.contains("/synthetic/projects/alpha (missing)"));

        r = runLicode({QStringLiteral("import"), QStringLiteral("skills"), QStringLiteral("--json")}, s.sb.env(),
                      s.sb.project);
        QCOMPARE(r.json().value(QStringLiteral("skills")).toArray().size(), 3);
        verifyNothingSensitive(r.out);

        r = runLicode({QStringLiteral("import"), QStringLiteral("show"), QStringLiteral("claude:nope")}, s.sb.env(),
                      s.sb.project);
        QCOMPARE(r.exitCode, 2);
        r = runLicode({QStringLiteral("import"), QStringLiteral("show"), QStringLiteral("bogus")}, s.sb.env(), s.sb.project);
        QCOMPARE(r.exitCode, 2);
    }

    void emptyStores()
    {
        Sandbox sb;
        const Run r = runLicode({QStringLiteral("import")}, sb.env(), sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(r.out.contains("No Claude Code or Codex sessions found."));
    }
};

QTEST_GUILESS_MAIN(TestImport)
#include "test_import.moc"
