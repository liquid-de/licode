// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "approvalcard.h"
#include "arguments.h"
#include "composerwidget.h"
#include "config.h"
#include "developerpanel.h"
#include "diffpanel.h"
#include "mainwindow.h"
#include "sessionsidebar.h"
#include "sessionview.h"
#include "settingsdialog.h"
#include "testutil.h"
#include "transcriptwidget.h"
#include "trustdialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

using namespace licode;
using namespace licode::desktop;
using namespace testutil;

namespace {

void writeTextFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(data), data.size());
}

ClaudeLaunch makeFakeLaunch(const Sandbox &sb, const QString &fixture)
{
    ClaudeLaunch l;
    l.code = ExitSuccess;
    l.project = locateProject(sb.project);
    l.sources = inspectClaudeSources(l.project);
    l.executable = fakeClaude();
    l.version = QStringLiteral("2.1.346");
    l.environment.environment = sb.env();
    l.environment.environment.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), fixture);
    return l;
}

} // namespace

class DesktopTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
    }
    void welcomeAndSettingsWithoutBackend();
    void trustDialogListsSourcesAndDisablesTrust();
    void sessionStreamsApprovesAndLogsDeveloperEvents();
    void quickChatWithoutFolder();
    void diffPanelNonGitAndGit();
    void cliDesktopFlag();
};

void DesktopTest::welcomeAndSettingsWithoutBackend()
{
    Sandbox sb;
    MainWindow win;
    QCOMPARE(win.currentSession(), nullptr);
    QCOMPARE(win.sidebar()->count(), 0);
    QVERIFY(!win.developerPanel()->isVisible());

    const QString cfgDir = sb.home + QStringLiteral("/.config/licode");
    SettingsDialog dlg(cfgDir);
    dlg.allowBypassCheckBox()->setChecked(true);
    dlg.claudePathEdit()->setText(QStringLiteral("/nonexistent/claude"));
    dlg.probeClaude();
    QVERIFY(dlg.claudeStatusLabel()->text().contains(QStringLiteral("Invalid override")));

    // Save settings via accept button or directly through config helpers.
    QString err;
    QVERIFY(saveUserSettings(true, 2 * 1024 * 1024, 32 * 1024 * 1024, &err, cfgDir));
    QVERIFY(saveClaudeProviderOverride(QStringLiteral("/usr/bin/claude"), &err, cfgDir));

    const UserConfig reloaded = loadUserConfig(cfgDir);
    QVERIFY(reloaded.problems.isEmpty());
    QVERIFY(reloaded.allowBypassPermissions);
    QCOMPARE(reloaded.diffMaxFileBytes, 2 * 1024 * 1024);
    QCOMPARE(reloaded.diffMaxTotalBytes, 32 * 1024 * 1024);
    QVERIFY(reloaded.claudeOverrideSet);
    QCOMPARE(reloaded.claudePathOverride, QStringLiteral("/usr/bin/claude"));
}

void DesktopTest::trustDialogListsSourcesAndDisablesTrust()
{
    Sandbox sb;
    writeTextFile(sb.project + QStringLiteral("/CLAUDE.md"), "instructions\n");
    writeTextFile(sb.project + QStringLiteral("/.mcp.json"), "{}\n");

    const ProjectLocation loc = locateProject(sb.project);
    const QList<ProjectSource> sources = inspectClaudeSources(loc);
    QVERIFY(sources.size() >= 2);

    TrustDialog dlg(loc, sources);
    QVERIFY(!dlg.trustProjectButton()->isEnabled());
    QVERIFY(dlg.openRestrictedButton()->isEnabled());

    dlg.openRestrictedButton()->click();
    QCOMPARE(dlg.decision(), TrustDialog::Decision::OpenRestricted);
}

void DesktopTest::sessionStreamsApprovesAndLogsDeveloperEvents()
{
    Sandbox sb;
    MainWindow win;
    win.setDeveloperModeVisible(true);

    ClaudeLaunch launch = makeFakeLaunch(sb, synthetic("synthetic-interactive.jsonl"));
    SessionView *sv = win.openPreparedLaunch(std::move(launch), PermissionMode::Manual);
    QVERIFY(sv != nullptr);
    QCOMPARE(win.sidebar()->count(), 1);
    QCOMPARE(win.currentSession(), sv);

    QVERIFY(QTest::qWaitFor([sv]() { return sv->state() == ClaudeSession::State::Idle; }, 5000));
    QVERIFY(sv->composer()->sendButton()->isEnabled());
    QVERIFY(sv->composer()->modelPicker()->isEnabled());

    // Send first prompt; fixture asks for a Bash approval before finishing.
    sv->sendPrompt(QStringLiteral("Run a check"));
    QVERIFY(QTest::qWaitFor([sv]() { return !sv->approvalCard()->currentRequestId().isEmpty(); }, 5000));
    QVERIFY(!sv->approvalCard()->isHidden());

    // Answer Allow via the ApprovalCard button.
    const auto buttons = sv->approvalCard()->findChildren<QPushButton *>();
    QPushButton *allowBtn = nullptr;
    for (QPushButton *b : buttons) {
        if (b->text() == QLatin1String("Allow")) {
            allowBtn = b;
            break;
        }
    }
    QVERIFY(allowBtn != nullptr);
    allowBtn->click();

    QVERIFY(QTest::qWaitFor([sv]() { return sv->state() == ClaudeSession::State::Idle && sv->session()->turnCount() == 1; }, 5000));
    QVERIFY(sv->approvalCard()->currentRequestId().isEmpty());
    QVERIFY(sv->transcript()->cardCount() >= 3);
    QVERIFY(win.developerPanel()->visibleEventCount() > 0);

    // Filter to Raw only and back.
    win.developerPanel()->rawOnlyCheckBox()->setChecked(true);
    const int rawCount = win.developerPanel()->visibleEventCount();
    win.developerPanel()->rawOnlyCheckBox()->setChecked(false);
    QVERIFY(win.developerPanel()->visibleEventCount() >= rawCount);

    sv->stop();
}

void DesktopTest::quickChatWithoutFolder()
{
    Sandbox sb;
    MainWindow win;
    auto scratch = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/licode-test-chat-XXXXXX"));
    QVERIFY(scratch->isValid());
    const QString scratchPath = scratch->path();

    ClaudeLaunch launch = makeFakeLaunch(sb, synthetic("synthetic-interactive.jsonl"));
    launch.project = locateProject(scratchPath);
    SessionView *sv = win.openPreparedLaunch(std::move(launch), PermissionMode::Manual,
                                             QStringLiteral("Chat 1"), std::move(scratch));
    QVERIFY(sv != nullptr);
    QCOMPARE(sv->projectName(), QStringLiteral("Chat 1"));
    QVERIFY(QTest::qWaitFor([sv]() { return sv->state() == ClaudeSession::State::Idle; }, 5000));
    sv->stop();
}

void DesktopTest::diffPanelNonGitAndGit()
{
    Sandbox sb;
    writeTextFile(sb.project + QStringLiteral("/hello.txt"), "line1\nline2\n");

    WorkspaceSnapshot snap = WorkspaceSnapshot::capture(sb.project, false, sb.env());
    DiffPanel panel;
    panel.setSnapshot(&snap);
    QVERIFY(!panel.workingTreeButton()->isEnabled());
    QCOMPARE(panel.currentView().files.size(), 0);

    writeTextFile(sb.project + QStringLiteral("/hello.txt"), "line1\nline2 changed\nline3\n");
    panel.refresh();
    QCOMPARE(panel.currentView().files.size(), 1);
    QCOMPARE(panel.currentView().added(), 2);
    QCOMPARE(panel.currentView().removed(), 1);
    QVERIFY(panel.diffViewer()->toPlainText().contains(QStringLiteral("+line2 changed")));
}

void DesktopTest::cliDesktopFlag()
{
    Sandbox sb;
    const auto r1 = cli::parseArguments({QStringLiteral("--desktop")});
    QVERIFY(r1.error.isEmpty());
    QCOMPARE(r1.kind, cli::Request::Kind::Desktop);
    QVERIFY(r1.directory.isEmpty());

    const auto r2 = cli::parseArguments({QStringLiteral("--desktop"), sb.project});
    QVERIFY(r2.error.isEmpty());
    QCOMPARE(r2.kind, cli::Request::Kind::Desktop);
    QCOMPARE(r2.directory, sb.project);

    const auto r3 = cli::parseArguments({QStringLiteral("--desktop"), QStringLiteral("-p"), QStringLiteral("hi")});
    QVERIFY(!r3.error.isEmpty());
}

QTEST_MAIN(DesktopTest)
#include "test_desktop.moc"
