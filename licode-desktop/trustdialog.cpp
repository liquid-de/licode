// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "trustdialog.h"

#include <KLocalizedString>

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace licode::desktop {

TrustDialog::TrustDialog(const ProjectLocation &project, const QList<ProjectSource> &sources, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(i18n("Project Configuration Detected"));
    setMinimumSize(560, 360);

    auto *vbox = new QVBoxLayout(this);
    vbox->setSpacing(10);

    auto *intro = new QLabel(
        i18n("Project folder:\n%1\n\n"
             "Licode found project or ancestor configuration that Claude Code would load by default. "
             "Opening restricted keeps these sources inactive so hooks, MCP servers, helpers and "
             "environment overrides cannot run.",
             project.launchDir),
        this);
    intro->setWordWrap(true);
    intro->setTextFormat(Qt::PlainText);
    vbox->addWidget(intro);

    auto *tree = new QTreeWidget(this);
    tree->setColumnCount(3);
    tree->setHeaderLabels({i18n("Path"), i18n("Kind"), i18n("Execution risk")});
    tree->setRootIsDecorated(false);
    tree->setAlternatingRowColors(true);
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);

    for (const ProjectSource &s : sources) {
        auto *item = new QTreeWidgetItem(tree);
        item->setText(0, s.path);
        item->setText(1, s.kind);
        item->setText(2, s.executable ? i18n("Executable / routing") : i18n("Instructions / settings"));
    }
    vbox->addWidget(tree, 1);

    auto *trustNote = new QLabel(
        i18n("Trust project is unavailable in 0.1 until selective loading of project instructions without "
             "unapproved executables is verified."),
        this);
    trustNote->setWordWrap(true);
    trustNote->setForegroundRole(QPalette::PlaceholderText);
    vbox->addWidget(trustNote);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch(1);

    m_cancelBtn = new QPushButton(i18n("Cancel"), this);
    connect(m_cancelBtn, &QPushButton::clicked, this, [this]() {
        m_decision = Decision::Cancel;
        reject();
    });
    buttons->addWidget(m_cancelBtn);

    m_trustProjectBtn = new QPushButton(i18n("Trust project"), this);
    m_trustProjectBtn->setEnabled(false);
    m_trustProjectBtn->setToolTip(
        i18n("Unavailable in 0.1: controlled loading of project instructions is not yet verified."));
    buttons->addWidget(m_trustProjectBtn);

    m_openRestrictedBtn = new QPushButton(i18n("Open restricted"), this);
    m_openRestrictedBtn->setDefault(true);
    connect(m_openRestrictedBtn, &QPushButton::clicked, this, [this]() {
        m_decision = Decision::OpenRestricted;
        accept();
    });
    buttons->addWidget(m_openRestrictedBtn);

    vbox->addLayout(buttons);
}

} // namespace licode::desktop
