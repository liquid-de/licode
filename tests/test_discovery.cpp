// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// E09: filtered executable search paths, override errors, symlinks and
// `licode doctor` exit codes 0, 1 and 2.

#include "discovery.h"
#include "project.h"
#include "testutil.h"

#include <QFile>
#include <QTest>

using namespace licode;
using namespace testutil;

namespace {

QString makeExecutable(const QString &dir, const QString &name = QStringLiteral("claude"))
{
    QDir().mkpath(dir);
    const QString path = dir + QLatin1Char('/') + name;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return {};
    f.write("#!/bin/sh\nexit 0\n");
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return path;
}

DiscoveryOptions options(const QStringList &path, const QStringList &fallback, const QStringList &roots)
{
    DiscoveryOptions o;
    o.name = QStringLiteral("claude");
    o.pathEntries = path;
    o.fallbackDirs = fallback;
    o.projectRoots = roots;
    return o;
}

} // namespace

class TestDiscovery : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void pathThenFallback()
    {
        QTemporaryDir tmp;
        const QString a = tmp.filePath(QStringLiteral("a")), b = tmp.filePath(QStringLiteral("b"));
        makeExecutable(b);
        QDir().mkpath(a);
        const auto r = discoverExecutable(options({a}, {b}, {}));
        QCOMPARE(r.path, b + QStringLiteral("/claude"));
        QCOMPARE(r.source, QStringLiteral("fallback"));
    }

    void skipsEmptyAndRelativeEntries()
    {
        QTemporaryDir tmp;
        const QString good = tmp.filePath(QStringLiteral("good"));
        makeExecutable(good);
        // A relative entry that would match from the current directory.
        makeExecutable(QDir::currentPath() + QStringLiteral("/relbin"));
        const auto r = discoverExecutable(options({QString(), QStringLiteral("relbin"), good}, {}, {}));
        QDir(QDir::currentPath() + QStringLiteral("/relbin")).removeRecursively();
        QCOMPARE(r.path, good + QStringLiteral("/claude"));
        bool sawEmpty = false, sawRelative = false;
        for (const auto &c : r.considered) {
            sawEmpty |= c.rejection.contains(QStringLiteral("empty"));
            sawRelative |= c.rejection.contains(QStringLiteral("relative"));
        }
        QVERIFY(sawEmpty && sawRelative);
    }

    void rejectsProjectLocalCandidate()
    {
        QTemporaryDir tmp;
        const QString project = tmp.filePath(QStringLiteral("proj"));
        const QString inProject = project + QStringLiteral("/node_modules/.bin");
        const QString outside = tmp.filePath(QStringLiteral("usr-bin"));
        makeExecutable(inProject);
        makeExecutable(outside);
        const auto r = discoverExecutable(options({inProject, outside}, {}, {QFileInfo(project).canonicalFilePath()}));
        QCOMPARE(r.path, outside + QStringLiteral("/claude"));
        QCOMPARE(r.considered.first().rejection, QStringLiteral("rejected: inside the project"));
    }

    void rejectsSymlinkIntoProject()
    {
        QTemporaryDir tmp;
        const QString project = tmp.filePath(QStringLiteral("proj"));
        const QString target = makeExecutable(project + QStringLiteral("/tools"));
        const QString linkDir = tmp.filePath(QStringLiteral("linkbin"));
        QDir().mkpath(linkDir);
        QVERIFY(QFile::link(target, linkDir + QStringLiteral("/claude")));
        const auto r = discoverExecutable(options({linkDir}, {}, {QFileInfo(project).canonicalFilePath()}));
        QVERIFY(!r.found());
        QCOMPARE(r.considered.size(), 1);
        QVERIFY(r.considered.first().rejection.contains(QStringLiteral("inside the project")));
    }

    void rejectsSymlinkedDirectoryIntoProject()
    {
        QTemporaryDir tmp;
        const QString project = tmp.filePath(QStringLiteral("proj"));
        makeExecutable(project + QStringLiteral("/bin"));
        const QString link = tmp.filePath(QStringLiteral("bin-link"));
        QVERIFY(QFile::link(project + QStringLiteral("/bin"), link));
        const auto r = discoverExecutable(options({link}, {}, {QFileInfo(project).canonicalFilePath()}));
        QVERIFY(!r.found());
    }

    void acceptsSymlinkOutsideProject()
    {
        QTemporaryDir tmp;
        const QString target = makeExecutable(tmp.filePath(QStringLiteral("opt/claude-code/bin")));
        const QString linkDir = tmp.filePath(QStringLiteral("usr/bin"));
        QDir().mkpath(linkDir);
        QVERIFY(QFile::link(target, linkDir + QStringLiteral("/claude")));
        const auto r = discoverExecutable(options({linkDir}, {}, {tmp.filePath(QStringLiteral("proj"))}));
        QCOMPARE(r.path, linkDir + QStringLiteral("/claude"));
        QCOMPARE(r.resolvedPath, QFileInfo(target).canonicalFilePath());
    }

    void overrideErrors_data()
    {
        QTest::addColumn<QString>("override");
        QTest::addColumn<QString>("problem");
        QTest::newRow("empty") << QString() << QStringLiteral("is empty");
        QTest::newRow("relative") << QStringLiteral("bin/claude") << QStringLiteral("is not an absolute path");
        QTest::newRow("missing") << QStringLiteral("/no/such/claude") << QStringLiteral("does not exist");
        QTest::newRow("directory") << QStringLiteral("/tmp") << QStringLiteral("is a directory");
    }

    void overrideErrors()
    {
        QFETCH(QString, override);
        QFETCH(QString, problem);
        QTemporaryDir tmp;
        const QString fallback = tmp.filePath(QStringLiteral("bin"));
        makeExecutable(fallback);
        DiscoveryOptions o = options({}, {fallback}, {});
        o.overrideSet = true;
        o.overridePath = override;
        const auto r = discoverExecutable(o);
        QVERIFY2(r.overrideError.contains(problem), qPrintable(r.overrideError));
        QVERIFY(!r.found()); // an invalid override never falls back to a search
    }

    void overrideInsideProjectRejected()
    {
        QTemporaryDir tmp;
        const QString project = tmp.filePath(QStringLiteral("proj"));
        const QString exe = makeExecutable(project + QStringLiteral("/bin"));
        DiscoveryOptions o = options({}, {}, {QFileInfo(project).canonicalFilePath()});
        o.overrideSet = true;
        o.overridePath = exe;
        QVERIFY(discoverExecutable(o).overrideError.contains(QStringLiteral("inside the project")));
    }

    void nonExecutableSkipped()
    {
        QTemporaryDir tmp;
        const QString dir = tmp.filePath(QStringLiteral("bin"));
        QDir().mkpath(dir);
        QFile f(dir + QStringLiteral("/claude"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QVERIFY(!discoverExecutable(options({dir}, {}, {})).found());
    }

    void projectRootsIncludeGitRoot()
    {
        QTemporaryDir tmp;
        const QString repo = tmp.filePath(QStringLiteral("repo"));
        QDir().mkpath(repo + QStringLiteral("/.git"));
        QDir().mkpath(repo + QStringLiteral("/sub/dir"));
        const ProjectLocation loc = locateProject(repo + QStringLiteral("/sub/dir"));
        QCOMPARE(loc.gitRoot, QFileInfo(repo).canonicalFilePath());
        QVERIFY(loc.roots().contains(loc.gitRoot));
        QVERIFY(isInsideAny(repo + QStringLiteral("/tools/claude"), loc.roots()));
    }

    // From a subfolder, the project's local settings, rules, skills,
    // commands and subagents still load (capabilities.md, E01).
    void sourcesFromSubfolder()
    {
        QTemporaryDir tmp;
        const QString repo = tmp.filePath(QStringLiteral("repo"));
        for (const char *d : {"/.git", "/.claude/rules", "/.claude/skills", "/.claude/commands", "/.claude/agents", "/nested/.claude"})
            QDir().mkpath(repo + QLatin1StringView(d));
        for (const char *f : {"/.claude/settings.local.json", "/.claude/settings.json", "/.mcp.json", "/nested/.claude/settings.json"}) {
            QFile file(repo + QLatin1StringView(f));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QStringList paths;
        for (const ProjectSource &s : inspectClaudeSources(locateProject(repo + QStringLiteral("/nested"))))
            paths << s.path;
        for (const char *expected : {".claude/settings.json", "../.claude/settings.local.json", "../.claude/rules",
                                     "../.claude/skills", "../.claude/commands", "../.claude/agents", "../.mcp.json"})
            QVERIFY2(paths.contains(QLatin1StringView(expected)), expected);
        // The project's shared settings do not apply from a subfolder.
        QVERIFY(!paths.contains(QStringLiteral("../.claude/settings.json")));
    }

    void homeIsNeverAProjectRoot()
    {
        ProjectLocation loc;
        // The account's home, whatever $HOME says (CI often sets a temporary one).
        loc.launchDir = accountHomeDirectory();
        QVERIFY(!loc.launchDir.isEmpty());
        loc.gitRoot = QStringLiteral("/");
        QVERIFY(loc.roots().isEmpty());
    }

    // ---- licode doctor exit codes -------------------------------------------

    void doctorUsable()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, sb.env(), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject j = r.json();
        QCOMPARE(j.value(QStringLiteral("usable_backends")).toArray().first().toString(), QStringLiteral("claude"));
        const QJsonObject claude = j.value(QStringLiteral("backends")).toObject().value(QStringLiteral("claude")).toObject();
        QCOMPARE(claude.value(QStringLiteral("source")).toString(), QStringLiteral("override"));
        QCOMPARE(claude.value(QStringLiteral("version_status")).toString(), QStringLiteral("verified"));
        QVERIFY(claude.value(QStringLiteral("auth")).toObject().value(QStringLiteral("logged_in")).toBool());
        // Account details from `claude auth status` are never shown.
        QVERIFY(!r.out.contains("example.invalid"));
        QVERIFY(!r.out.contains("Example Org"));
        // Probes ran from the filesystem root, not the project.
        for (const QJsonObject &l : sb.fakeLog()) {
            if (l.contains(QStringLiteral("cwd")))
                QCOMPARE(l.value(QStringLiteral("cwd")).toString(), QStringLiteral("/"));
        }
    }

    void doctorTextOutput()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode({QStringLiteral("doctor")}, sb.env(), sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(r.out.contains("Result: usable: Claude Code, Codex."));
        QVERIFY(r.err.isEmpty());
    }

    void doctorFindsOnFilteredPath()
    {
        Sandbox sb;
        const QString bin = sb.root.filePath(QStringLiteral("bin"));
        QDir().mkpath(bin);
        QVERIFY(QFile::link(fakeClaude(), bin + QStringLiteral("/claude")));
        // A project-local claude earlier on PATH is rejected.
        const QString local = sb.project + QStringLiteral("/node_modules/.bin");
        QDir().mkpath(local);
        QVERIFY(QFile::link(fakeClaude(), local + QStringLiteral("/claude")));
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("PATH"), local + QStringLiteral(":relative/bin::") + bin);
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, env, sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject claude = r.json().value(QStringLiteral("backends")).toObject().value(QStringLiteral("claude")).toObject();
        QCOMPARE(claude.value(QStringLiteral("path")).toString(), bin + QStringLiteral("/claude"));
        QCOMPARE(claude.value(QStringLiteral("source")).toString(), QStringLiteral("PATH"));
        QVERIFY(QJsonDocument(claude.value(QStringLiteral("considered")).toArray()).toJson().contains("inside the project"));
    }

    void doctorInvalidOverride()
    {
        Sandbox sb;
        sb.setClaudePath(QStringLiteral("/no/such/claude"));
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, sb.env(), sb.project);
        QCOMPARE(r.exitCode, 1);
        QVERIFY(r.json().value(QStringLiteral("critical_configuration_error")).toBool());
    }

    void doctorUnverifiedVersion()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("FAKE_CLAUDE_VERSION"), QStringLiteral("2.1.999 (Claude Code)"));
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, env, sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject claude = r.json().value(QStringLiteral("backends")).toObject().value(QStringLiteral("claude")).toObject();
        QCOMPARE(claude.value(QStringLiteral("version_status")).toString(), QStringLiteral("unverified"));
        QCOMPARE(claude.value(QStringLiteral("status")).toString(), QStringLiteral("usable"));
        bool warned = false;
        for (const QJsonValue &value : r.json().value(QStringLiteral("findings")).toArray()) {
            const QJsonObject finding = value.toObject();
            warned |= finding.value(QStringLiteral("severity")).toString() == QLatin1String("warning")
                && finding.value(QStringLiteral("message")).toString().contains(QStringLiteral("not verified with Licode"));
        }
        QVERIFY(warned);
    }

    void doctorNotSignedIn()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("FAKE_CLAUDE_AUTH"), QStringLiteral("{\"loggedIn\":false}"));
        QCOMPARE(runLicode({QStringLiteral("doctor")}, env, sb.project).exitCode, 1);
    }

    void doctorUnknownAuthIsAWarning()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("FAKE_CLAUDE_AUTH"), QStringLiteral("not json"));
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, env, sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(r.out.contains("sign-in status unknown"));
    }

    void doctorBadArguments()
    {
        Sandbox sb;
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--frobnicate")}, sb.env(), sb.project);
        QCOMPARE(r.exitCode, 2);
        QVERIFY(r.out.isEmpty());
        QVERIFY(!r.err.isEmpty());
    }

    void doctorSubcommandBeatsFolderName()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QDir().mkpath(sb.project + QStringLiteral("/doctor"));
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, sb.env(), sb.project);
        QCOMPARE(r.json().value(QStringLiteral("type")).toString(), QStringLiteral("doctor"));
    }
};

QTEST_GUILESS_MAIN(TestDiscovery)
#include "test_discovery.moc"
