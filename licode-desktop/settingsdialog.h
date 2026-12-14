// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QDialog>

class FramelessHelper;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QSpinBox;
class QStackedWidget;
class RootFrame;
class SidebarPanel;

namespace licode::desktop {

// Custom frameless Liquid Glass settings window matching MainWindow and the
// Liquid Desktop aesthetic: translucent vibrancy sidebar (Providers,
// Permissions & Diffs, Appearance), rounded grouped cards, and pill controls.
// Works even with no backend installed and writes settings.json / providers.json
// privately (0700/0600).
class SettingsDialog : public QDialog
{
    Q_OBJECT
public:
    explicit SettingsDialog(const QString &configDir = {}, QWidget *parent = nullptr);

    void probeClaude();

    QLineEdit *claudePathEdit() const { return m_claudePathEdit; }
    QLabel *claudeStatusLabel() const { return m_claudeStatusLabel; }
    QCheckBox *allowBypassCheckBox() const { return m_allowBypassCheck; }

Q_SIGNALS:
    void settingsSaved();

protected:
    void showEvent(QShowEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;

private:
    void buildUi();
    void layoutChrome();
    QWidget *createProvidersPage();
    QWidget *createPermissionsPage();
    QWidget *createAppearancePage();
    void loadFromDisk();
    bool saveToDisk();

    QString m_configDir;

    FramelessHelper *m_frameless = nullptr;
    RootFrame *m_root = nullptr;
    SidebarPanel *m_sidebarPanel = nullptr;
    QWidget *m_content = nullptr;
    QListWidget *m_navList = nullptr;
    QLabel *m_pageTitle = nullptr;
    QStackedWidget *m_stack = nullptr;

    QLineEdit *m_claudePathEdit = nullptr;
    QLabel *m_claudeStatusLabel = nullptr;
    QLabel *m_claudeVersionLabel = nullptr;
    QLabel *m_claudeAuthLabel = nullptr;
    QLabel *m_configProblemsLabel = nullptr;

    QCheckBox *m_allowBypassCheck = nullptr;
    QSpinBox *m_diffMaxFileMiB = nullptr;
    QSpinBox *m_diffMaxTotalMiB = nullptr;

    QComboBox *m_themeModeCombo = nullptr;
    QCheckBox *m_translucentSidebarCheck = nullptr;
    QCheckBox *m_reduceTransparencyCheck = nullptr;
};

} // namespace licode::desktop
