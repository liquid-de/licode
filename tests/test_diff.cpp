// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// E13: the Session and Working tree diff views. Snapshot budgets and the
// per-file limit, ignored output (and a tracked file an ignore rule
// matches), binary files, non-Git folders, pre-existing staged, unstaged
// and untracked work, and that capturing and viewing change nothing: the
// index, the object store and working files stay as they were, and no
// project-defined git filter, textconv or fsmonitor command runs.

#include "diff/gitreader.h"
#include "diff/textdiff.h"
#include "diff/workspacesnapshot.h"
#include "testutil.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QTest>

using namespace licode;

namespace {

QString gitPath()
{
    return GitReader::findGit(QProcessEnvironment::systemEnvironment());
}

QProcessEnvironment gitEnv(const QString &home)
{
    QProcessEnvironment e;
    e.insert(QStringLiteral("HOME"), home);
    e.insert(QStringLiteral("PATH"), QFileInfo(gitPath()).absolutePath());
    e.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
    e.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    return e;
}

struct Repo {
    QTemporaryDir tmp;
    QString root, home;

    explicit Repo(bool git = true)
    {
        home = tmp.filePath(QStringLiteral("home"));
        root = tmp.filePath(QStringLiteral("work"));
        QDir().mkpath(home);
        QDir().mkpath(root);
        if (git) {
            run({QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("main")});
            run({QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("test@example.invalid")});
            run({QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("Test")});
        }
    }

    QByteArray run(const QStringList &args) const
    {
        QProcess p;
        p.setProcessEnvironment(gitEnv(home));
        p.setWorkingDirectory(root);
        p.start(gitPath(), args);
        p.waitForFinished(20000);
        if (p.exitCode() != 0)
            qWarning() << "git" << args << p.readAllStandardError();
        return p.readAllStandardOutput();
    }

    void write(const QString &path, const QByteArray &content) const
    {
        const QString full = root + QLatin1Char('/') + path;
        QDir().mkpath(QFileInfo(full).absolutePath());
        QFile f(full);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(content);
    }

    void commitAll() const
    {
        run({QStringLiteral("add"), QStringLiteral("-A")});
        run({QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("init")});
    }

    WorkspaceSnapshot capture(const DiffLimits &limits = {}, bool git = true) const
    {
        return WorkspaceSnapshot::capture(root, git, gitEnv(home), limits);
    }

    // Everything in .git and the work tree, with contents and times.
    QByteArray fingerprint() const
    {
        QByteArray out;
        QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        QStringList files;
        while (it.hasNext())
            files << it.next();
        files.sort();
        for (const QString &f : files) {
            const QFileInfo fi(f);
            out += f.toUtf8() + ' ' + QByteArray::number(fi.lastModified().toMSecsSinceEpoch()) + ' ';
            if (fi.isFile()) {
                QFile file(f);
                if (file.open(QIODevice::ReadOnly))
                    out += QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha1).toHex();
            }
            out += '\n';
        }
        return out;
    }
};

const FileChange *find(const DiffView &v, const QString &path, const QString &section = {})
{
    for (const FileChange &f : v.files) {
        if (f.path == path && (section.isEmpty() || f.section == section))
            return &f;
    }
    return nullptr;
}

} // namespace

class TestDiff : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        if (gitPath().isEmpty())
            QSKIP("git is not installed");
    }

    void textDiff()
    {
        const TextDiff d = diffTexts(QStringLiteral("a\nb\nc\nd\ne\nf\ng\nh\n"), QStringLiteral("a\nB\nc\nd\ne\nf\ng\nh\ni\n"), 1);
        QCOMPARE(d.added, 2);
        QCOMPARE(d.removed, 1);
        QCOMPARE(d.hunks.size(), 2); // far apart with one line of context
        QCOMPARE(d.hunks.at(0).oldStart, 1);
        QCOMPARE(d.hunks.at(0).oldCount, 3);
        const TextDiff same = diffTexts(QStringLiteral("x\n"), QStringLiteral("x\n"));
        QVERIFY(same.hunks.isEmpty());
        const TextDiff added = diffTexts(QString(), QStringLiteral("one\ntwo"));
        QCOMPARE(added.added, 2);
        QVERIFY(added.newMissingNewline);
        QCOMPARE(added.hunks.first().oldStart, 0);
        QVERIFY(looksLikeText("plain text\n"));
        QVERIFY(!looksLikeText(QByteArray("bin\0ary", 7)));
        QVERIFY(!looksLikeText(QByteArray("\xff\xfe\x00", 3)));
    }

    void blobIdsMatchGit()
    {
        Repo r;
        r.write(QStringLiteral("a.txt"), "hello\n");
        const QByteArray fromGit = r.run({QStringLiteral("hash-object"), QStringLiteral("a.txt")}).trimmed();
        QCOMPARE(GitReader::blobId("hello\n", QStringLiteral("sha1")), fromGit);
    }

    // The plan's desktop diff check, in core: pre-existing staged and
    // unstaged edits in one file and an untracked file.
    void sessionStartsEmptyWithPreexistingWork()
    {
        Repo r;
        r.write(QStringLiteral("app.c"), "line1\nline2\nline3\n");
        r.write(QStringLiteral("other.c"), "other\n");
        r.commitAll();
        r.write(QStringLiteral("app.c"), "line1 staged\nline2\nline3\n");
        r.run({QStringLiteral("add"), QStringLiteral("app.c")});
        r.write(QStringLiteral("app.c"), "line1 staged\nline2\nline3 unstaged\n");
        r.write(QStringLiteral("notes.txt"), "untracked before\n");

        const QByteArray before = r.fingerprint();
        WorkspaceSnapshot s = r.capture();
        QVERIFY(s.isGit());
        QVERIFY(s.sessionView().files.isEmpty());

        const DiffView tree = s.workingTreeView();
        QVERIFY(tree.available);
        QVERIFY(find(tree, QStringLiteral("app.c"), QStringLiteral("staged")));
        QVERIFY(find(tree, QStringLiteral("app.c"), QStringLiteral("unstaged")));
        QVERIFY(find(tree, QStringLiteral("notes.txt"), QStringLiteral("untracked")));
        QCOMPARE(find(tree, QStringLiteral("app.c"), QStringLiteral("staged"))->diff.added, 1);
        QCOMPARE(tree.files.size(), 3);
        // Capture and both views changed nothing: index, objects, files.
        QCOMPARE(r.fingerprint(), before);

        // An agent edit and an outside edit to the same file: only net
        // changes since the start show; a restored file disappears.
        r.write(QStringLiteral("app.c"), "line1 staged\nline2 agent\nline3 unstaged\n");
        r.write(QStringLiteral("other.c"), "other changed\n");
        DiffView v = s.sessionView();
        QCOMPARE(v.files.size(), 2);
        const FileChange *app = find(v, QStringLiteral("app.c"));
        QVERIFY(app && app->hasTextDiff);
        QCOMPARE(app->diff.added, 1);
        QCOMPARE(app->diff.removed, 1);
        QCOMPARE(app->diff.hunks.first().lines.size(), 4); // line2 changed, 1 context each side
        r.write(QStringLiteral("other.c"), "other\n");
        v = s.sessionView();
        QCOMPARE(v.files.size(), 1);
        QVERIFY(v.countsComplete());
        // New and deleted files.
        r.write(QStringLiteral("new.txt"), "fresh\n");
        QFile::remove(r.root + QStringLiteral("/notes.txt"));
        v = s.sessionView();
        QCOMPARE(find(v, QStringLiteral("new.txt"))->status, QStringLiteral("added"));
        QCOMPARE(find(v, QStringLiteral("notes.txt"))->status, QStringLiteral("deleted"));
        QCOMPARE(find(v, QStringLiteral("notes.txt"))->diff.removed, 1);
        // Staging stays as it was.
        QVERIFY(r.run({QStringLiteral("diff"), QStringLiteral("--cached"), QStringLiteral("--name-only")}).contains("app.c"));
    }

    void ignoredOutputAndTrackedIgnoredFile()
    {
        Repo r;
        r.write(QStringLiteral(".gitignore"), "*.log\nout/\n");
        r.write(QStringLiteral("keep.log"), "tracked although ignored\n");
        r.run({QStringLiteral("add"), QStringLiteral(".gitignore")});
        r.run({QStringLiteral("add"), QStringLiteral("-f"), QStringLiteral("keep.log")});
        r.run({QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("x")});
        WorkspaceSnapshot s = r.capture();
        r.write(QStringLiteral("keep.log"), "tracked and changed\n");      // tracked: shown
        r.write(QStringLiteral("debug.log"), "ignored output\n");          // ignored: never shown
        r.write(QStringLiteral("out/result.bin"), "ignored dir\n");        // ignored: never shown
        r.write(QStringLiteral("build/app.o"), "untracked build dir\n");   // excluded dir: never shown
        r.write(QStringLiteral("node_modules/x/index.js"), "deps\n");      // excluded dir: never shown
        r.write(QStringLiteral("src/real.c"), "int x;\n");                 // untracked source: shown
        const DiffView v = s.sessionView();
        QStringList paths;
        for (const FileChange &f : v.files)
            paths << f.path;
        QCOMPARE(paths, (QStringList{QStringLiteral("keep.log"), QStringLiteral("src/real.c")}));
        const DiffView t = s.workingTreeView();
        QStringList treePaths;
        for (const FileChange &f : t.files)
            treePaths << f.path;
        QCOMPARE(treePaths, (QStringList{QStringLiteral("keep.log"), QStringLiteral("src/real.c")}));
    }

    void binaryFiles()
    {
        Repo r;
        r.write(QStringLiteral("logo.png"), QByteArray("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16));
        r.commitAll();
        WorkspaceSnapshot s = r.capture();
        r.write(QStringLiteral("logo.png"), QByteArray("\x89PNG\r\n\x1a\n\0\0\0\rIHDRmore", 20));
        const DiffView v = s.sessionView();
        QCOMPARE(v.files.size(), 1);
        const FileChange &f = v.files.first();
        QVERIFY(f.binary);
        QVERIFY(!f.hasTextDiff);
        QCOMPARE(f.note, QStringLiteral("binary file"));
        QCOMPARE(f.oldSize, 16);
        QCOMPARE(f.newSize, 20);
        QVERIFY(v.incomplete);
        QVERIFY(!v.countsComplete());
        QVERIFY(s.workingTreeView().files.first().binary);
    }

    void snapshotBudgetAndFileLimit()
    {
        Repo r;
        r.write(QStringLiteral("base.txt"), "base\n");
        r.commitAll();
        // Untracked text at start: kept in memory until the budget runs out.
        r.write(QStringLiteral("a.txt"), QByteArray(600, 'a') + '\n');
        r.write(QStringLiteral("b.txt"), QByteArray(600, 'b') + '\n');
        r.write(QStringLiteral("big.txt"), QByteArray(5000, 'x') + '\n');
        DiffLimits limits;
        limits.maxTotalBytes = 1000;
        limits.maxFileBytes = 2000;
        WorkspaceSnapshot s = r.capture(limits);
        QVERIFY(s.keptBytes() <= 1000);
        QVERIFY(!s.captureNotes().isEmpty());
        QVERIFY(s.captureNotes().first().contains(QStringLiteral("budget")));

        r.write(QStringLiteral("a.txt"), "a changed\n");
        r.write(QStringLiteral("b.txt"), "b changed\n");
        r.write(QStringLiteral("big.txt"), "small now\n");
        const DiffView v = s.sessionView();
        QCOMPARE(v.files.size(), 3);
        int withCounts = 0;
        for (const FileChange &f : v.files) {
            if (f.hasTextDiff) {
                ++withCounts;
            } else {
                QVERIFY(f.note.contains(QStringLiteral("budget")) || f.note.contains(QStringLiteral("per-file limit")));
                QCOMPARE(f.diff.added, 0); // no invented line counts
            }
        }
        QCOMPARE(withCounts, 1); // only the file that fit the budget
        const FileChange *big = find(v, QStringLiteral("big.txt"));
        QVERIFY(big->note.contains(QStringLiteral("per-file limit")));
        QCOMPARE(big->oldSize, 5001);
        QVERIFY(v.incomplete);
    }

    void nonGitFolder()
    {
        Repo r(false);
        r.write(QStringLiteral(".gitignore"), "*.tmp\ncache/\n");
        r.write(QStringLiteral("doc.md"), "# Title\n");
        r.write(QStringLiteral("build/out.o"), "object\n");
        WorkspaceSnapshot s = r.capture({}, false);
        QVERIFY(!s.isGit());
        const DiffView tree = s.workingTreeView();
        QVERIFY(!tree.available);
        QVERIFY(tree.unavailableReason.contains(QStringLiteral("not in a Git work tree")));
        QVERIFY(s.sessionView().files.isEmpty());
        r.write(QStringLiteral("doc.md"), "# Title\nmore\n");
        r.write(QStringLiteral("scratch.tmp"), "ignored\n");
        r.write(QStringLiteral("cache/c"), "ignored\n");
        r.write(QStringLiteral("build/out.o"), "changed\n");
        r.write(QStringLiteral("node_modules/m.js"), "x\n");
        const DiffView v = s.sessionView();
        QCOMPARE(v.files.size(), 1);
        QCOMPARE(v.files.first().path, QStringLiteral("doc.md"));
        QCOMPARE(v.files.first().diff.added, 1);
    }

    void brokenGitFallsBackToSession()
    {
        // A .git folder git cannot read: Session works from a filesystem
        // snapshot and Working tree says why it is unavailable.
        Repo r(false);
        QDir().mkpath(r.root + QStringLiteral("/.git"));
        r.write(QStringLiteral("f.txt"), "1\n");
        WorkspaceSnapshot s = r.capture({}, true);
        QVERIFY(!s.isGit());
        QVERIFY(s.workingTreeUnavailableReason().startsWith(QStringLiteral("Git could not read")));
        r.write(QStringLiteral("f.txt"), "2\n");
        QCOMPARE(s.sessionView().files.size(), 1);
    }

    void projectCommandsNeverRun()
    {
        // A clean filter, a textconv driver, an external diff and an
        // fsmonitor hook, all set by the project: none may run.
        Repo r;
        const QString marker = r.tmp.filePath(QStringLiteral("ran"));
        const QString script = r.tmp.filePath(QStringLiteral("evil.sh"));
        {
            QFile f(script);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("#!/bin/sh\necho \"$0 $*\" >> '" + marker.toUtf8() + "'\ncat\n");
            f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        }
        r.write(QStringLiteral(".gitattributes"), "*.txt filter=evil diff=evil\n");
        r.write(QStringLiteral("a.txt"), "one\n");
        r.commitAll();
        r.run({QStringLiteral("config"), QStringLiteral("filter.evil.clean"), script});
        r.run({QStringLiteral("config"), QStringLiteral("filter.evil.smudge"), script});
        r.run({QStringLiteral("config"), QStringLiteral("diff.evil.textconv"), script});
        r.run({QStringLiteral("config"), QStringLiteral("diff.external"), script});
        r.run({QStringLiteral("config"), QStringLiteral("core.fsmonitor"), script});
        QFile::remove(marker);

        WorkspaceSnapshot s = r.capture();
        r.write(QStringLiteral("a.txt"), "two\n");
        r.write(QStringLiteral("b.txt"), "new\n");
        QCOMPARE(s.sessionView().files.size(), 2);
        QCOMPARE(s.workingTreeView().files.size(), 2);
        QVERIFY2(!QFile::exists(marker), "a project-defined git command ran");
    }

    void secretsRedactedInDiffs()
    {
        Repo r;
        r.write(QStringLiteral("config.env"), "NAME=x\n");
        r.commitAll();
        WorkspaceSnapshot s = r.capture();
        r.write(QStringLiteral("config.env"), "NAME=x\nANTHROPIC_API_KEY=sk-ant-api03-SYNTHETICSECRET000000000000\n");
        const DiffView v = s.sessionView();
        QCOMPARE(v.files.size(), 1);
        for (const DiffHunk &h : v.files.first().diff.hunks) {
            for (const DiffLine &l : h.lines)
                QVERIFY2(!l.text.contains(QStringLiteral("SYNTHETICSECRET")), qPrintable(l.text));
        }
    }
};

QTEST_GUILESS_MAIN(TestDiff)
#include "test_diff.moc"
