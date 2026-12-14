// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// E11: private configuration permissions and in-memory session boundaries.

#include "config.h"
#include "privatefiles.h"
#include "testutil.h"

#include <QTest>

#include <sys/stat.h>

using namespace licode;
using namespace testutil;

namespace {

mode_t modeOf(const QString &path)
{
    struct stat st{};
    ::stat(QFile::encodeName(path).constData(), &st);
    return st.st_mode & 07777;
}

} // namespace

class TestPrivacy : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void writesPrivateFiles()
    {
        QTemporaryDir tmp;
        const QString dir = tmp.filePath(QStringLiteral("cfg/licode"));
        QString err;
        QVERIFY2(PrivateFiles::writeJson(dir + QStringLiteral("/providers.json"), {{QStringLiteral("a"), 1}}, &err),
                 qPrintable(err));
        QCOMPARE(modeOf(dir), mode_t(0700));
        QCOMPARE(modeOf(dir + QStringLiteral("/providers.json")), mode_t(0600));
        // Rewriting keeps the mode, and no temporary file is left behind.
        QVERIFY(PrivateFiles::writeJson(dir + QStringLiteral("/providers.json"), {{QStringLiteral("a"), 2}}, &err));
        QCOMPARE(modeOf(dir + QStringLiteral("/providers.json")), mode_t(0600));
        QCOMPARE(QDir(dir).entryList(QDir::Files | QDir::Hidden).size(), 1);
    }

    void rejectsWritableByOthers()
    {
        QTemporaryDir tmp;
        const QString dir = tmp.filePath(QStringLiteral("licode"));
        QString err;
        QVERIFY(PrivateFiles::writeJson(dir + QStringLiteral("/providers.json"),
                                        {{QStringLiteral("claude"), QJsonObject{{QStringLiteral("path"), QStringLiteral("/bin/true")}}}},
                                        &err));
        ::chmod(QFile::encodeName(dir + QStringLiteral("/providers.json")).constData(), 0666);
        UserConfig cfg = loadUserConfig(dir);
        QCOMPARE(cfg.problems.size(), 1);
        QVERIFY(cfg.claudePathOverride.isEmpty()); // the override never takes effect
        QVERIFY(!cfg.claudeOverrideSet);

        ::chmod(QFile::encodeName(dir + QStringLiteral("/providers.json")).constData(), 0600);
        ::chmod(QFile::encodeName(dir).constData(), 0777);
        cfg = loadUserConfig(dir);
        QCOMPARE(cfg.problems.size(), 1);
        QVERIFY(cfg.problems.first().message.contains(QStringLiteral("directory")));
        ::chmod(QFile::encodeName(dir).constData(), 0700);
        QVERIFY(loadUserConfig(dir).problems.isEmpty());

        // An existing directory open to others is refused, not silently reused.
        const QString open = tmp.filePath(QStringLiteral("open"));
        QDir().mkpath(open);
        ::chmod(QFile::encodeName(open).constData(), 0777);
        QString openErr;
        QVERIFY(!PrivateFiles::ensureDirectory(open, &openErr));
        QVERIFY(openErr.contains(QStringLiteral("writable by group or others")));
    }

    void rejectsSymlinkedConfig()
    {
        QTemporaryDir tmp;
        const QString dir = tmp.filePath(QStringLiteral("licode"));
        QVERIFY(PrivateFiles::ensureDirectory(dir, nullptr));
        QFile real(tmp.filePath(QStringLiteral("elsewhere.json")));
        QVERIFY(real.open(QIODevice::WriteOnly));
        real.write("{\"allowBypassPermissions\": true}");
        real.close();
        QVERIFY(QFile::link(real.fileName(), dir + QStringLiteral("/settings.json")));
        const UserConfig cfg = loadUserConfig(dir);
        QVERIFY(!cfg.allowBypassPermissions);
        QCOMPARE(cfg.problems.size(), 1);
    }

    void insecureProvidersRefusesRun()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        ::chmod(QFile::encodeName(sb.config + QStringLiteral("/licode/providers.json")).constData(), 0664);
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), recorded("e05-manual-deny.jsonl"));
        // Doctor still searches when providers.json is refused: give it the fake.
        const QString bin = sb.root.filePath(QStringLiteral("bin"));
        QDir().mkpath(bin);
        QVERIFY(QFile::link(fakeClaude(), bin + QStringLiteral("/claude")));
        env.insert(QStringLiteral("PATH"), bin);
        const Run run = runLicode({QStringLiteral("-p"), QStringLiteral("x")}, env, sb.project);
        QCOMPARE(run.exitCode, 5);
        QVERIFY(run.err.contains("writable by group or others"));
        QCOMPARE(runLicode({QStringLiteral("doctor")}, env, sb.project).exitCode, 1);
    }

    // A headless run writes nothing: no Licode files in HOME or XDG folders,
    // and nothing in the project. Session content stays in memory.
    void runLeavesNoFiles()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QFile hello(sb.project + QStringLiteral("/hello.txt"));
        QVERIFY(hello.open(QIODevice::WriteOnly));
        hello.write("hello\n");
        hello.close();
        const QStringList homeBefore = sb.filesUnder(sb.home);
        const QStringList projectBefore = sb.filesUnder(sb.project);
        for (const char *format : {"text", "json", "stream-json"}) {
            QProcessEnvironment env = sb.env();
            env.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), recorded("e05-manual-deny.jsonl"));
            const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--output-format"),
                                     QString::fromLatin1(format)}, env, sb.project);
            QCOMPARE(r.exitCode, 0);
        }
        QCOMPARE(sb.filesUnder(sb.home), homeBefore);
        QCOMPARE(sb.filesUnder(sb.project), projectBefore);
    }

    void doctorWritesNothing()
    {
        Sandbox sb;
        // Without a configured override doctor would probe the real claude in
        // /usr/bin; the fake keeps this test deterministic.
        sb.setClaudePath(fakeClaude());
        const QStringList before = sb.filesUnder(sb.home);
        QCOMPARE(runLicode({QStringLiteral("doctor")}, sb.env(), sb.project).exitCode, 0);
        QCOMPARE(sb.filesUnder(sb.home), before);
    }

    // Synthetic secrets in tool input, tool output, the result and denials
    // never reach stdout or stderr; private reasoning is dropped.
    void outputsAreRedacted()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        for (const char *format : {"text", "json", "stream-json"}) {
            QProcessEnvironment env = sb.env();
            env.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), synthetic("synthetic-secrets.jsonl"));
            const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--output-format"),
                                     QString::fromLatin1(format)}, env, sb.project);
            QCOMPARE(r.exitCode, 0);
            const QByteArray all = r.out + r.err;
            for (const char *secret : {"SYNTHETICSECRET", "hunter2synthetic", "synthAbcdef0123456789", "ghp_SYNTHETIC",
                                       "PRIVATE-REASONING-CANARY"})
                QVERIFY2(!all.contains(secret), qPrintable(QStringLiteral("%1 leaked in %2").arg(QLatin1StringView(secret),
                                                                                              QLatin1StringView(format))));
            QVERIFY(all.contains("[REDACTED]"));
        }
    }

    // The runtime's stderr is kept in memory and only its redacted tail is
    // shown when a run fails without a result.
    void runtimeStderrRedactedOnFailure()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), recorded("e05-manual-deny.jsonl"));
        env.insert(QStringLiteral("FAKE_CLAUDE_MODE"), QStringLiteral("crash"));
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("x")}, env, sb.project);
        QCOMPARE(r.exitCode, 1);
        QVERIFY(r.out.isEmpty());
        QVERIFY(r.err.contains("without a result"));
    }
};

QTEST_GUILESS_MAIN(TestPrivacy)
#include "test_privacy.moc"
