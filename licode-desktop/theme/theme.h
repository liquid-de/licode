// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QColor>
#include <QObject>

// Liquid Desktop Environment colour tokens and stylesheet for Licode.
// Light/dark follows the active KDE colour scheme (unless overridden) and
// updates live when Plasma's palette or accent changes.
class Theme : public QObject
{
    Q_OBJECT
public:
    enum class Mode { System, Light, Dark };

    static Theme *self();

    bool isDark() const { return m_dark; }
    Mode mode() const { return m_mode; }
    void setMode(Mode mode);

    bool reduceTransparency() const { return m_reduceTransparency; }
    void setReduceTransparency(bool on);
    bool translucentSidebar() const { return m_translucentSidebar && !m_reduceTransparency; }
    void setTranslucentSidebar(bool on);

    // Tokens (matching Scouter and Liquid Settings)
    QColor windowBg() const;
    QColor sidebarBg() const;
    QColor sidebarBorder() const;
    QColor text() const;
    QColor secondaryText() const;
    QColor tertiaryText() const;
    QColor accent() const;
    QColor selection() const;
    QColor selectionInactive() const;
    QColor hover() const;
    QColor separator() const;
    QColor pillBg() const;
    QColor pillBorder() const;
    QColor glassTint() const;
    QColor sidebarSelection() const;
    QColor cardBg() const;
    QColor cardBorder() const;
    QColor rowSeparator() const;
    QColor controlBg() const;
    QColor controlBorder() const;
    QColor errorBorder() const;
    QColor errorBg() const;

    static constexpr int windowRadius = 16;
    static constexpr int sidebarRadius = 14;
    static constexpr int sidebarInset = 8;
    // macOS Tahoe unified toolbar (same as Scouter & Liquid Settings): 52 px tall,
    // traffic lights centred in it (first centre at 26 px from left/top).
    static constexpr int toolbarHeight = 52;
    static constexpr int trafficLightDiameter = 14;
    static constexpr int trafficLightPitch = 23;
    static constexpr int trafficLightInset = toolbarHeight / 2;
    static constexpr int toolbarPillHeight = 34;
    static constexpr int cardRadius = 10;

    QString styleSheet() const;

Q_SIGNALS:
    void changed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    explicit Theme(QObject *parent = nullptr);
    void recompute();

    Mode m_mode = Mode::System;
    bool m_dark = false;
    bool m_reduceTransparency = false;
    bool m_translucentSidebar = true;
    QColor m_accent;
};
