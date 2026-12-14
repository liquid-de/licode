// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "project.h"

#include <QDialog>
#include <QList>

class QPushButton;

namespace licode::desktop {

// Pre-launch project trust prompt shown whenever a folder contains detected
// project or ancestor configuration sources. Lists each source without
// executing anything and offers Cancel, Open restricted, and (disabled until
// controlled instruction loading is verified) Trust project.
class TrustDialog : public QDialog
{
    Q_OBJECT
public:
    enum class Decision {
        Cancel,
        OpenRestricted,
    };

    explicit TrustDialog(const ProjectLocation &project, const QList<ProjectSource> &sources,
                         QWidget *parent = nullptr);

    Decision decision() const { return m_decision; }
    QPushButton *openRestrictedButton() const { return m_openRestrictedBtn; }
    QPushButton *trustProjectButton() const { return m_trustProjectBtn; }
    QPushButton *cancelButton() const { return m_cancelBtn; }

private:
    Decision m_decision = Decision::Cancel;
    QPushButton *m_openRestrictedBtn = nullptr;
    QPushButton *m_trustProjectBtn = nullptr;
    QPushButton *m_cancelBtn = nullptr;
};

} // namespace licode::desktop
