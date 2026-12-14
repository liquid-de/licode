// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudelaunch.h"
#include "permissionmode.h"

#include <QHash>
#include <QMainWindow>
#include <QPointer>
#include <QTemporaryDir>

#include <memory>

class FramelessHelper;
class QAction;
class QSplitter;
class QStackedWidget;
class RootFrame;
class SidebarHandle;
class SidebarPanel;
class ToolbarArea;
class WindowButtons;

namespace licode::desktop {

class DeveloperPanel;
class DiffPanel;
class SessionSidebar;
class SessionView;
class UsageDialog;

// Main desktop window for Licode (0.1c): frameless Liquid Glass window with
// macOS Tahoe traffic lights, translucent vibrancy sidebar, unified glass
// toolbar over scrolling content, approval cards, diff views, and in-memory
// Developer mode inspector.
class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    // Starts a new chat without selecting a project folder (runs in an isolated
    // temporary scratch folder cleaned up when the session closes).
    SessionView *newChat(PermissionMode mode = PermissionMode::Manual);
    SessionView *openProject(const QString &directory, PermissionMode mode = PermissionMode::Manual,
                             bool showTrustPrompt = true);
    SessionView *openPreparedLaunch(ClaudeLaunch launch, PermissionMode mode = PermissionMode::Manual,
                                    const QString &displayName = {},
                                    std::unique_ptr<QTemporaryDir> scratchDir = nullptr);

    SessionView *currentSession() const;
    SessionSidebar *sidebar() const { return m_sidebar; }
    DiffPanel *diffPanel() const { return m_diffPanel; }
    DeveloperPanel *developerPanel() const { return m_developerPanel; }

    void openSettings(const QString &configDir = {});
    void setDeveloperModeVisible(bool visible);
    void setDiffPanelVisible(bool visible);

protected:
    void showEvent(QShowEvent *e) override;
    void changeEvent(QEvent *e) override;
    void closeEvent(QCloseEvent *e) override;

private:
    void buildUi();
    void layoutChrome();
    void updateToolbarInset();
    QWidget *createWelcomePage();
    void onSessionSelected(int id);
    void onOpenProjectDialog();
    void onClearSession();
    void onShowUsage();
    void updateWindowState();

    FramelessHelper *m_frameless = nullptr;
    RootFrame *m_root = nullptr;
    SidebarPanel *m_sidebarPanel = nullptr;
    SidebarHandle *m_sidebarHandle = nullptr;
    WindowButtons *m_windowButtons = nullptr;
    QWidget *m_content = nullptr;
    QSplitter *m_contentSplitter = nullptr;
    ToolbarArea *m_toolbar = nullptr;

    SessionSidebar *m_sidebar = nullptr;
    QStackedWidget *m_stack = nullptr;
    QWidget *m_welcomePage = nullptr;
    DiffPanel *m_diffPanel = nullptr;
    DeveloperPanel *m_developerPanel = nullptr;

    QAction *m_newChatAction = nullptr;
    QAction *m_openAction = nullptr;
    QAction *m_clearAction = nullptr;
    QAction *m_usageAction = nullptr;
    QAction *m_diffToggleAction = nullptr;
    QAction *m_devToggleAction = nullptr;
    QAction *m_settingsAction = nullptr;

    QHash<int, SessionView *> m_sessions;
    int m_nextSessionId = 1;
    int m_sidebarWidth = 240;
    int m_dragStartWidth = 0;
    int m_dragStartX = -1;
    QPointer<UsageDialog> m_usageDialog;
};

} // namespace licode::desktop
