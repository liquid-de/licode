// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "mainwindow.h"

#include "developerpanel.h"
#include "diffpanel.h"
#include "sessionsidebar.h"
#include "sessionview.h"
#include "settingsdialog.h"
#include "theme/theme.h"
#include "transcriptwidget.h"
#include "trustdialog.h"
#include "usagedialog.h"
#include "window/chrome.h"
#include "window/framelesshelper.h"
#include "window/toolbararea.h"
#include "window/windowbuttons.h"

#include <KConfigGroup>
#include <KLocalizedString>
#include <KSharedConfig>

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <sys/stat.h>

namespace licode::desktop {

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setWindowFlag(Qt::FramelessWindowHint);
    setObjectName(QStringLiteral("LicodeWindow"));
    setWindowTitle(i18n("Licode"));
    setMinimumSize(860, 560);
    m_frameless = new FramelessHelper(this);

    const KConfigGroup ui(KSharedConfig::openConfig(), QStringLiteral("UI"));
    m_sidebarWidth = std::clamp(ui.readEntry("SidebarWidth", 240), 200, 360);
    resize(ui.readEntry("WindowSize", QSize(1240, 800)));

    buildUi();
}

MainWindow::~MainWindow()
{
    for (SessionView *sv : m_sessions)
        sv->stop();
}

void MainWindow::buildUi()
{
    m_root = new RootFrame(this);
    setCentralWidget(m_root);

    // --- Actions & shortcuts ---
    m_newChatAction = new QAction(QIcon::fromTheme(QStringLiteral("list-add")), i18n("New Chat"), this);
    m_newChatAction->setShortcut(QKeySequence::New);
    addAction(m_newChatAction);
    connect(m_newChatAction, &QAction::triggered, this, [this]() { newChat(); });

    m_openAction = new QAction(QIcon::fromTheme(QStringLiteral("folder-open")), i18n("Open Project…"), this);
    m_openAction->setShortcut(QKeySequence::Open);
    addAction(m_openAction);
    connect(m_openAction, &QAction::triggered, this, &MainWindow::onOpenProjectDialog);

    m_clearAction = new QAction(QIcon::fromTheme(QStringLiteral("edit-clear")), i18n("Clear / Restart Session"), this);
    addAction(m_clearAction);
    connect(m_clearAction, &QAction::triggered, this, &MainWindow::onClearSession);

    m_diffToggleAction = new QAction(QIcon::fromTheme(QStringLiteral("vcs-diff")), i18n("Toggle Diff Panel"), this);
    m_diffToggleAction->setCheckable(true);
    m_diffToggleAction->setChecked(false);
    m_diffToggleAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+D")));
    addAction(m_diffToggleAction);
    connect(m_diffToggleAction, &QAction::toggled, this, &MainWindow::setDiffPanelVisible);

    m_usageAction = new QAction(QIcon::fromTheme(QStringLiteral("view-statistics")), i18n("Usage Limits…"), this);
    addAction(m_usageAction);
    connect(m_usageAction, &QAction::triggered, this, &MainWindow::onShowUsage);

    m_devToggleAction = new QAction(QIcon::fromTheme(QStringLiteral("tools-report-bug")), i18n("Developer Mode"), this);
    m_devToggleAction->setCheckable(true);
    m_devToggleAction->setChecked(false);
    m_devToggleAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+D")));
    addAction(m_devToggleAction);
    connect(m_devToggleAction, &QAction::toggled, this, &MainWindow::setDeveloperModeVisible);

    m_settingsAction = new QAction(QIcon::fromTheme(QStringLiteral("configure")), i18n("Settings…"), this);
    m_settingsAction->setShortcut(QKeySequence::Preferences);
    addAction(m_settingsAction);
    connect(m_settingsAction, &QAction::triggered, this, [this]() { openSettings(); });

    auto *quitSc = new QShortcut(QKeySequence::Quit, this);
    connect(quitSc, &QShortcut::activated, this, &QWidget::close);
    auto *closeSc = new QShortcut(QKeySequence::Close, this);
    connect(closeSc, &QShortcut::activated, this, &QWidget::close);

    // --- Content area (right of translucent sidebar) ---
    m_content = new QWidget(m_root);
    m_content->setObjectName(QStringLiteral("LiquidContent"));
    m_content->setAttribute(Qt::WA_TranslucentBackground);

    auto *cl = new QVBoxLayout(m_content);
    cl->setContentsMargins(0, 0, 0, 0);
    cl->setSpacing(0);

    m_contentSplitter = new QSplitter(Qt::Horizontal, m_content);
    m_contentSplitter->setHandleWidth(1);

    auto *centerSplitter = new QSplitter(Qt::Vertical, m_contentSplitter);
    centerSplitter->setHandleWidth(1);

    m_stack = new QStackedWidget(centerSplitter);
    m_welcomePage = createWelcomePage();
    m_stack->addWidget(m_welcomePage);

    m_developerPanel = new DeveloperPanel(centerSplitter);
    m_developerPanel->setVisible(false);

    centerSplitter->setStretchFactor(0, 3);
    centerSplitter->setStretchFactor(1, 1);

    m_diffPanel = new DiffPanel(m_contentSplitter);
    m_diffPanel->setVisible(false);

    m_contentSplitter->setStretchFactor(0, 3);
    m_contentSplitter->setStretchFactor(1, 1);
    cl->addWidget(m_contentSplitter);

    // Unified Liquid Glass toolbar overlaid on top of m_content: minimal title
    // on the left and a compact glass action pill on the right.
    m_toolbar = new ToolbarArea(m_content);
    m_toolbar->setBackdropSource(m_contentSplitter);
    m_toolbar->setTitle(i18n("Licode"));

    auto *diffBtn = new PillButton;
    diffBtn->setAction(m_diffToggleAction);
    diffBtn->setIconName(QStringLiteral("vcs-diff"));

    auto *usageBtn = new PillButton;
    usageBtn->setAction(m_usageAction);
    usageBtn->setIconName(QStringLiteral("view-statistics"));

    auto *devBtn = new PillButton;
    devBtn->setAction(m_devToggleAction);
    devBtn->setIconName(QStringLiteral("tools-report-bug"));

    auto *clearBtn = new PillButton;
    clearBtn->setAction(m_clearAction);
    clearBtn->setIconName(QStringLiteral("edit-clear"));

    QWidget *trailingPill = m_toolbar->addPill({diffBtn, usageBtn, devBtn, clearBtn});
    m_toolbar->trailingLayout()->addWidget(trailingPill);
    m_toolbar->raise();

    // --- Translucent sidebar panel ---
    m_sidebarPanel = new SidebarPanel(m_root);
    auto *sl = new QVBoxLayout(m_sidebarPanel);
    sl->setContentsMargins(10, Theme::toolbarHeight + 4, 4, 10);
    sl->setSpacing(0);
    m_sidebar = new SessionSidebar(m_sidebarPanel);
    sl->addWidget(m_sidebar, 1);

    connect(m_sidebar, &SessionSidebar::sessionSelected, this, &MainWindow::onSessionSelected);
    connect(m_sidebar, &SessionSidebar::newChatRequested, this, [this]() { newChat(); });
    connect(m_sidebar, &SessionSidebar::openProjectRequested, this, &MainWindow::onOpenProjectDialog);
    connect(m_sidebar, &SessionSidebar::settingsRequested, this, [this]() { openSettings(); });

    m_sidebarHandle = new SidebarHandle(m_root);
    connect(m_sidebarHandle, &SidebarHandle::dragged, this, [this](int gx) {
        if (m_dragStartX < 0) {
            m_dragStartX = gx;
            m_dragStartWidth = m_sidebarWidth;
        }
        m_sidebarWidth = std::clamp(m_dragStartWidth + gx - m_dragStartX, 200, 360);
        layoutChrome();
    });
    connect(m_sidebarHandle, &SidebarHandle::released, this, [this]() {
        m_dragStartX = -1;
    });

    m_windowButtons = new WindowButtons(this, m_root);
    m_windowButtons->raise();

    connect(m_root, &RootFrame::resized, this, &MainWindow::layoutChrome);
    auto applyTheme = [this]() {
        const QString css = Theme::self()->styleSheet();
        if (qApp->styleSheet() != css)
            qApp->setStyleSheet(css);
        layoutChrome();
        update();
    };
    connect(Theme::self(), &Theme::changed, this, applyTheme);
    applyTheme();
    updateWindowState();
}

void MainWindow::layoutChrome()
{
    const int W = m_root->width();
    const int H = m_root->height();
    const QRect sb(0, 0, m_sidebarWidth + Theme::sidebarInset, H);
    m_sidebarPanel->setGeometry(sb);
    m_sidebarHandle->setGeometry(sb.right() - 3, sb.top() + Theme::toolbarHeight, 8, H - Theme::toolbarHeight);
    m_sidebarHandle->raise();
    m_root->setHole(sb, 0);

    if (Theme::self()->translucentSidebar()) {
        const qreal r = (isMaximized() || isFullScreen()) ? 0 : Theme::windowRadius;
        QPainterPath win;
        win.addRoundedRect(QRectF(0, 0, W, H), r, r);
        QPainterPath side;
        side.addRect(QRectF(sb));
        m_frameless->setBlurRegion(QRegion(win.intersected(side).toFillPolygon().toPolygon()));
    } else {
        m_frameless->setBlurRegion({});
    }

    m_windowButtons->resize(m_windowButtons->sizeHint());
    m_windowButtons->placeFirstCentre(QPoint(Theme::trafficLightInset, Theme::trafficLightInset));
    m_windowButtons->raise();

    m_content->setGeometry(sb.right() + 1, 0, std::max(0, W - sb.right() - 1), H);
    updateToolbarInset();
}

void MainWindow::updateToolbarInset()
{
    const int h = Theme::toolbarHeight;
    m_toolbar->setGeometry(0, 0, m_content->width(), h);
    m_toolbar->raise();
    m_diffPanel->setTopInset(h);
    for (SessionView *sv : m_sessions) {
        if (sv)
            sv->setTopInset(h);
    }
    m_toolbar->refreshBackdrop();
}

void MainWindow::showEvent(QShowEvent *e)
{
    QMainWindow::showEvent(e);
    layoutChrome();
    m_frameless->updateShadow();
}

void MainWindow::changeEvent(QEvent *e)
{
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::WindowStateChange) {
        layoutChrome();
        update();
    }
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    KConfigGroup ui(KSharedConfig::openConfig(), QStringLiteral("UI"));
    ui.writeEntry("SidebarWidth", m_sidebarWidth);
    if (!isMaximized() && !isFullScreen())
        ui.writeEntry("WindowSize", size());
    ui.sync();
    QMainWindow::closeEvent(e);
}

QWidget *MainWindow::createWelcomePage()
{
    auto *page = new QWidget(this);
    page->setObjectName(QStringLiteral("LicodeWelcome"));
    auto *vbox = new QVBoxLayout(page);
    vbox->setContentsMargins(32, Theme::toolbarHeight + 32, 32, 32);
    vbox->addStretch(1);

    auto *title = new QLabel(i18n("Licode"), page);
    title->setObjectName(QStringLiteral("LicodeWelcomeTitle"));
    title->setAlignment(Qt::AlignCenter);
    vbox->addWidget(title);

    auto *subtitle = new QLabel(
        i18n("Supervised coding-agent client for Claude Code.\n"
             "Start a new chat right away, open a project folder, or configure providers in Settings."),
        page);
    subtitle->setObjectName(QStringLiteral("LicodeSecondaryText"));
    subtitle->setAlignment(Qt::AlignCenter);
    subtitle->setWordWrap(true);
    vbox->addWidget(subtitle);

    vbox->addSpacing(16);

    auto *btnRow = new QHBoxLayout;
    btnRow->setSpacing(10);
    btnRow->addStretch(1);

    auto *chatBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")), i18n("New Chat"), page);
    chatBtn->setObjectName(QStringLiteral("LicodePrimaryButton"));
    connect(chatBtn, &QPushButton::clicked, this, [this]() { newChat(); });
    btnRow->addWidget(chatBtn);

    auto *openBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("folder-open")), i18n("Open Project Folder…"), page);
    openBtn->setObjectName(QStringLiteral("LicodeSecondaryButton"));
    connect(openBtn, &QPushButton::clicked, this, &MainWindow::onOpenProjectDialog);
    btnRow->addWidget(openBtn);

    auto *settingsBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("configure")), i18n("Provider Settings…"), page);
    settingsBtn->setObjectName(QStringLiteral("LicodeSecondaryButton"));
    connect(settingsBtn, &QPushButton::clicked, this, [this]() { openSettings(); });
    btnRow->addWidget(settingsBtn);

    btnRow->addStretch(1);
    vbox->addLayout(btnRow);
    vbox->addStretch(2);
    return page;
}

void MainWindow::onOpenProjectDialog()
{
    const QString dir = QFileDialog::getExistingDirectory(this, i18n("Open Project Folder"), QDir::currentPath());
    if (!dir.isEmpty())
        openProject(dir);
}

SessionView *MainWindow::newChat(PermissionMode mode)
{
    auto scratch = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/licode-chat-XXXXXX"));
    if (!scratch->isValid()) {
        QMessageBox::warning(this, i18n("Cannot Start Chat"),
                             i18n("Could not create a temporary working folder for the chat session."));
        return nullptr;
    }
    ::chmod(QFile::encodeName(scratch->path()).constData(), 0700);

    ClaudeLaunch launch = prepareClaudeLaunch(scratch->path(), mode, true);
    if (!launch.ok()) {
        QMessageBox box(QMessageBox::Warning, i18n("Cannot Start Session"), launch.message, QMessageBox::Ok, this);
        QPushButton *settingsBtn = box.addButton(i18n("Open Provider Settings…"), QMessageBox::ActionRole);
        box.exec();
        if (box.clickedButton() == settingsBtn)
            openSettings();
        return nullptr;
    }

    const QString label = i18n("Chat %1", m_nextSessionId);
    return openPreparedLaunch(std::move(launch), mode, label, std::move(scratch));
}

SessionView *MainWindow::openProject(const QString &directory, PermissionMode mode, bool showTrustPrompt)
{
    ClaudeLaunch launch = prepareClaudeLaunch(directory, mode, true);
    if (!launch.ok()) {
        QMessageBox box(QMessageBox::Warning, i18n("Cannot Start Session"), launch.message, QMessageBox::Ok, this);
        QPushButton *settingsBtn = box.addButton(i18n("Open Provider Settings…"), QMessageBox::ActionRole);
        box.exec();
        if (box.clickedButton() == settingsBtn)
            openSettings();
        return nullptr;
    }

    if (showTrustPrompt && !launch.sources.isEmpty()) {
        TrustDialog dlg(launch.project, launch.sources, this);
        if (dlg.exec() != QDialog::Accepted || dlg.decision() != TrustDialog::Decision::OpenRestricted)
            return nullptr;
    }

    return openPreparedLaunch(std::move(launch), mode);
}

SessionView *MainWindow::openPreparedLaunch(ClaudeLaunch launch, PermissionMode mode,
                                            const QString &displayName,
                                            std::unique_ptr<QTemporaryDir> scratchDir)
{
    const bool isProject = (scratchDir == nullptr);
    const int id = m_nextSessionId++;
    auto *view = new SessionView(id, std::move(launch), mode, displayName, std::move(scratchDir), m_stack);
    view->setTopInset(Theme::toolbarHeight);
    m_sessions.insert(id, view);
    m_stack->addWidget(view);

    connect(view->transcript()->verticalScrollBar(), &QScrollBar::valueChanged,
            m_toolbar, &ToolbarArea::refreshBackdrop);

    connect(view, &SessionView::statusChanged, this, [this](int sid) {
        if (SessionView *sv = m_sessions.value(sid)) {
            m_sidebar->updateSessionItem(sid, sv->projectName(), sv->statusSummary());
            if (sv == currentSession())
                m_toolbar->setTitle(QStringLiteral("%1 — %2").arg(sv->projectName(), sv->statusSummary()));
        }
    });

    connect(view, &SessionView::eventRecorded, this, [this, view](const Event &ev) {
        if (view == currentSession()) {
            m_developerPanel->appendEvent(ev);
            m_toolbar->refreshBackdrop();
        }
    });

    connect(view, &SessionView::diffMayHaveChanged, this, [this, view]() {
        if (view == currentSession() && m_diffPanel->isVisible())
            m_diffPanel->refresh();
    });

    connect(view, &SessionView::usageReceived, this, [this](const ClaudeUsageReport &report) {
        if (m_usageDialog)
            m_usageDialog->setReport(report);
    });

    connect(view, &SessionView::usageFailed, this, [this](const QString &msg) {
        if (m_usageDialog)
            m_usageDialog->setError(msg);
    });

    m_sidebar->addSessionItem(id, view->projectName(), view->statusSummary(), isProject);
    onSessionSelected(id);
    view->start();
    return view;
}

void MainWindow::onSessionSelected(int id)
{
    SessionView *sv = m_sessions.value(id, nullptr);
    if (!sv) {
        m_stack->setCurrentWidget(m_welcomePage);
        m_diffPanel->setSnapshot(nullptr);
        m_developerPanel->clearEvents();
        m_toolbar->setTitle(i18n("Licode"));
    } else {
        m_stack->setCurrentWidget(sv);
        m_diffPanel->setSnapshot(sv->snapshot());
        m_developerPanel->setEvents(sv->events());
        m_toolbar->setTitle(QStringLiteral("%1 — %2").arg(sv->projectName(), sv->statusSummary()));
    }
    updateWindowState();
    m_toolbar->refreshBackdrop();
}

SessionView *MainWindow::currentSession() const
{
    return qobject_cast<SessionView *>(m_stack->currentWidget());
}

void MainWindow::onClearSession()
{
    if (SessionView *sv = currentSession()) {
        m_developerPanel->clearEvents();
        sv->clearAndRestart();
    }
}

void MainWindow::onShowUsage()
{
    SessionView *sv = currentSession();
    if (!sv)
        return;
    if (!m_usageDialog) {
        m_usageDialog = new UsageDialog(this);
        m_usageDialog->setAttribute(Qt::WA_DeleteOnClose);
    }
    m_usageDialog->setLoading();
    m_usageDialog->show();
    m_usageDialog->raise();
    sv->requestUsage();
}

void MainWindow::openSettings(const QString &configDir)
{
    SettingsDialog dlg(configDir, this);
    dlg.exec();
}

void MainWindow::setDeveloperModeVisible(bool visible)
{
    m_developerPanel->setVisible(visible);
    if (m_devToggleAction && m_devToggleAction->isChecked() != visible)
        m_devToggleAction->setChecked(visible);
    m_toolbar->refreshBackdrop();
}

void MainWindow::setDiffPanelVisible(bool visible)
{
    m_diffPanel->setVisible(visible);
    if (m_diffToggleAction && m_diffToggleAction->isChecked() != visible)
        m_diffToggleAction->setChecked(visible);
    if (visible)
        m_diffPanel->refresh();
    m_toolbar->refreshBackdrop();
}

void MainWindow::updateWindowState()
{
    const bool hasSession = currentSession() != nullptr;
    m_clearAction->setEnabled(hasSession);
    m_usageAction->setEnabled(hasSession);
}

} // namespace licode::desktop
