// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "theme.h"

#include <KConfigGroup>
#include <KConfigWatcher>
#include <KSharedConfig>

#include <QApplication>
#include <QEvent>
#include <QPalette>
#include <QStyleHints>

static KSharedConfig::Ptr globals()
{
    static const KSharedConfig::Ptr config = KSharedConfig::openConfig(QStringLiteral("kdeglobals"), KConfig::NoGlobals);
    return config;
}

Theme *Theme::self()
{
    static Theme *instance = new Theme(qApp);
    return instance;
}

Theme::Theme(QObject *parent)
    : QObject(parent)
{
    const KConfigGroup g(KSharedConfig::openConfig(), QStringLiteral("Appearance"));
    m_mode = static_cast<Mode>(g.readEntry("ThemeMode", 0));
    m_reduceTransparency = g.readEntry("ReduceTransparency", false);
    m_translucentSidebar = g.readEntry("TranslucentSidebar", true);
    qApp->installEventFilter(this);
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &Theme::recompute);
    if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
        static const KConfigWatcher::Ptr watcher = KConfigWatcher::create(globals());
        connect(watcher.data(), &KConfigWatcher::configChanged, this, [this](const KConfigGroup &group) {
            if (group.name() == QLatin1String("General") || group.name().startsWith(QLatin1String("Colors:")))
                recompute();
        });
    }
    recompute();
}

void Theme::setMode(Mode mode)
{
    if (m_mode == mode)
        return;
    m_mode = mode;
    KConfigGroup g(KSharedConfig::openConfig(), QStringLiteral("Appearance"));
    g.writeEntry("ThemeMode", int(mode));
    g.sync();
    recompute();
}

void Theme::setReduceTransparency(bool on)
{
    if (m_reduceTransparency == on)
        return;
    m_reduceTransparency = on;
    KConfigGroup g(KSharedConfig::openConfig(), QStringLiteral("Appearance"));
    g.writeEntry("ReduceTransparency", on);
    g.sync();
    Q_EMIT changed();
}

void Theme::setTranslucentSidebar(bool on)
{
    if (m_translucentSidebar == on)
        return;
    m_translucentSidebar = on;
    KConfigGroup g(KSharedConfig::openConfig(), QStringLiteral("Appearance"));
    g.writeEntry("TranslucentSidebar", on);
    g.sync();
    Q_EMIT changed();
}

bool Theme::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == qApp && event->type() == QEvent::ApplicationPaletteChange)
        recompute();
    return QObject::eventFilter(watched, event);
}

void Theme::recompute()
{
    bool dark;
    switch (m_mode) {
    case Mode::Light:
        dark = false;
        break;
    case Mode::Dark:
        dark = true;
        break;
    case Mode::System:
    default: {
        const QColor bg = QApplication::palette().color(QPalette::Window);
        dark = bg.lightnessF() < 0.5;
        break;
    }
    }

    globals()->reparseConfiguration();
    const KConfigGroup general = globals()->group(QStringLiteral("General"));
    QColor accent;
    if (!general.readEntry("accentColorFromWallpaper", false))
        accent = general.readEntry("AccentColor", QColor());
    if (!accent.isValid())
        accent = globals()->group(QStringLiteral("Colors:View")).readEntry("DecorationFocus", QColor());

    if (m_dark == dark && m_accent == accent)
        return;
    m_dark = dark;
    m_accent = accent;
    Q_EMIT changed();
}

QColor Theme::windowBg() const
{
    return m_dark ? QColor(22, 22, 24) : QColor(255, 255, 255);
}

QColor Theme::sidebarBg() const
{
    if (!translucentSidebar())
        return m_dark ? QColor(32, 32, 35) : QColor(242, 242, 245);
    return m_dark ? QColor(34, 34, 38, 175) : QColor(234, 234, 238, 175);
}

QColor Theme::sidebarBorder() const
{
    return m_dark ? QColor(255, 255, 255, 18) : QColor(0, 0, 0, 26);
}

QColor Theme::text() const
{
    return m_dark ? QColor(255, 255, 255, 232) : QColor(20, 20, 22, 232);
}

QColor Theme::secondaryText() const
{
    return m_dark ? QColor(255, 255, 255, 138) : QColor(0, 0, 0, 128);
}

QColor Theme::tertiaryText() const
{
    return m_dark ? QColor(255, 255, 255, 86) : QColor(0, 0, 0, 78);
}

QColor Theme::accent() const
{
    if (m_accent.isValid())
        return m_accent;
    const QColor h = QApplication::palette().color(QPalette::Active, QPalette::Highlight);
    return h.isValid() ? h : (m_dark ? QColor(10, 132, 255) : QColor(0, 122, 255));
}

QColor Theme::selection() const
{
    return accent();
}

QColor Theme::selectionInactive() const
{
    return m_dark ? QColor(255, 255, 255, 36) : QColor(0, 0, 0, 26);
}

QColor Theme::hover() const
{
    return m_dark ? QColor(255, 255, 255, 18) : QColor(0, 0, 0, 11);
}

QColor Theme::separator() const
{
    return m_dark ? QColor(255, 255, 255, 22) : QColor(0, 0, 0, 20);
}

QColor Theme::pillBg() const
{
    return m_dark ? QColor(52, 52, 56, 235) : QColor(255, 255, 255, 235);
}

QColor Theme::pillBorder() const
{
    return m_dark ? QColor(255, 255, 255, 28) : QColor(0, 0, 0, 24);
}

QColor Theme::glassTint() const
{
    return m_dark ? QColor(36, 36, 40, 72) : QColor(255, 255, 255, 64);
}

QColor Theme::sidebarSelection() const
{
    return m_dark ? QColor(255, 255, 255, 26) : QColor(0, 0, 0, 18);
}

QColor Theme::cardBg() const
{
    return m_dark ? QColor(255, 255, 255, 14) : QColor(0, 0, 0, 9);
}

QColor Theme::cardBorder() const
{
    return m_dark ? QColor(255, 255, 255, 22) : QColor(0, 0, 0, 18);
}

QColor Theme::rowSeparator() const
{
    return m_dark ? QColor(255, 255, 255, 18) : QColor(0, 0, 0, 16);
}

QColor Theme::controlBg() const
{
    return m_dark ? QColor(255, 255, 255, 22) : QColor(0, 0, 0, 12);
}

QColor Theme::controlBorder() const
{
    return m_dark ? QColor(255, 255, 255, 30) : QColor(0, 0, 0, 24);
}

QColor Theme::errorBorder() const
{
    return m_dark ? QColor(255, 95, 86, 160) : QColor(215, 50, 45, 150);
}

QColor Theme::errorBg() const
{
    return m_dark ? QColor(255, 69, 58, 24) : QColor(255, 59, 48, 16);
}

static QString rgba(const QColor &c)
{
    return QStringLiteral("rgba(%1,%2,%3,%4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
}

QString Theme::styleSheet() const
{
    const QColor userBubble = m_dark ? QColor(255, 255, 255, 22) : QColor(0, 0, 0, 13);
    const QColor composerBg = m_dark ? QColor(34, 34, 37) : QColor(246, 246, 248);

    QString s = QStringLiteral(R"(
#LiquidContent, #LicodeWelcome, #LicodeSessionView, #LicodeTranscript, #LicodeTranscriptContainer {
    background: transparent;
    color: %TEXT%;
}
#LiquidTitle {
    color: %TEXT%;
    font-weight: 600;
    font-size: 12pt;
    background: transparent;
    padding-left: 6px;
}
#LicodeWelcomeTitle {
    color: %TEXT%;
    font-weight: 700;
    font-size: 22pt;
    background: transparent;
}
#LicodeSecondaryText {
    color: %SEC%;
    background: transparent;
}
#LicodeSidebarSection {
    color: %TERT%;
    font-weight: 600;
    font-size: 9pt;
    background: transparent;
    padding: 10px 8px 4px 8px;
}
#LicodeNavButton {
    background: transparent;
    border: none;
    border-radius: 8px;
    color: %TEXT%;
    text-align: left;
    padding: 7px 10px;
    font-weight: 500;
}
#LicodeNavButton:hover {
    background: %HOVER%;
}
#LicodeSessionList {
    background: transparent;
    border: none;
    outline: none;
    color: %TEXT%;
}
#LicodeSessionList::item {
    border-radius: 8px;
    padding: 6px 10px;
    margin: 1px 4px 1px 0px;
    color: %TEXT%;
}
#LicodeSessionList::item:hover {
    background: %HOVER%;
}
#LicodeSessionList::item:selected {
    background: %SIDE_SEL%;
    color: %TEXT%;
}
QFrame[licodeCardRole="user"] {
    background: %USER_BUBBLE%;
    border: none;
    border-radius: 16px;
}
QFrame[licodeCardRole="assistant"] {
    background: transparent;
    border: none;
}
QFrame[licodeCardRole="tool"] {
    background: transparent;
    border: none;
}
QFrame[licodeCardRole="default"] {
    background: %CARD_BG%;
    border: 1px solid %CARD_BORDER%;
    border-radius: 12px;
}
QFrame[licodeCardRole="error"] {
    background: %ERR_BG%;
    border: 1px solid %ERR_BORDER%;
    border-radius: 12px;
}
#licodeApprovalCard {
    background: %COMPOSER_BG%;
    border: 1px solid %CARD_BORDER%;
    border-radius: 14px;
}
#LicodeComposerBox {
    background: %COMPOSER_BG%;
    border: 1px solid %CARD_BORDER%;
    border-radius: 16px;
}
#LicodeComposerInput {
    background: transparent;
    border: none;
    color: %TEXT%;
    selection-background-color: %ACCENT%;
}
#LicodePrimaryButton {
    background: %TEXT%;
    color: %WIN_BG%;
    border: none;
    border-radius: 14px;
    padding: 6px 16px;
    font-weight: 600;
}
#LicodePrimaryButton:disabled {
    background: %CTRL_BG%;
    color: %SEC%;
}
#LicodePillAllowButton {
    background: %CTRL_BG%;
    color: %TEXT%;
    border: 1px solid %CTRL_BORDER%;
    border-radius: 14px;
    padding: 5px 16px;
    font-weight: 600;
}
#LicodePillAllowButton:hover {
    background: %SIDE_SEL%;
}
#LicodeSecondaryButton {
    background: %CTRL_BG%;
    color: %TEXT%;
    border: 1px solid %CTRL_BORDER%;
    border-radius: 14px;
    padding: 6px 14px;
}
#LicodeSecondaryButton:hover {
    background: %HOVER%;
}
#LicodeDangerButton {
    background: %ERR_BG%;
    color: %TEXT%;
    border: 1px solid %ERR_BORDER%;
    border-radius: 14px;
    padding: 5px 14px;
    font-weight: 600;
}
#LicodePicker {
    background: transparent;
    color: %SEC%;
    border: none;
    border-radius: 8px;
    padding: 4px 8px;
}
#LicodePicker:hover {
    background: %HOVER%;
    color: %TEXT%;
}
#LicodePicker:disabled {
    color: %TERT%;
}
#LicodeDiffPanel, #LicodeDeveloperPanel {
    background: transparent;
    border-left: 1px solid %SEP%;
    color: %TEXT%;
}
#LicodeDeveloperPanel {
    border-left: none;
    border-top: 1px solid %SEP%;
}
#LicodeMonoView {
    background: %CARD_BG%;
    color: %TEXT%;
    border: 1px solid %CARD_BORDER%;
    border-radius: 10px;
}
#LicodeList {
    background: %CARD_BG%;
    color: %TEXT%;
    border: 1px solid %CARD_BORDER%;
    border-radius: 10px;
    outline: none;
}
#LicodeList::item {
    padding: 4px 8px;
    border-radius: 6px;
}
#LicodeList::item:selected {
    background: %SIDE_SEL%;
    color: %TEXT%;
}
QSplitter::handle {
    background: %SEP%;
}
QScrollBar:vertical {
    background: transparent;
    width: 7px;
    margin: 2px 1px;
}
QScrollBar::handle:vertical {
    background: %CTRL_BORDER%;
    border-radius: 3px;
    min-height: 24px;
}
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
    background: transparent;
    height: 0px;
}
)");

    s.replace(QStringLiteral("%TEXT%"), rgba(text()));
    s.replace(QStringLiteral("%WIN_BG%"), rgba(windowBg()));
    s.replace(QStringLiteral("%SEC%"), rgba(secondaryText()));
    s.replace(QStringLiteral("%TERT%"), rgba(tertiaryText()));
    s.replace(QStringLiteral("%HOVER%"), rgba(hover()));
    s.replace(QStringLiteral("%SIDE_SEL%"), rgba(sidebarSelection()));
    s.replace(QStringLiteral("%CTRL_BG%"), rgba(controlBg()));
    s.replace(QStringLiteral("%CTRL_BORDER%"), rgba(controlBorder()));
    s.replace(QStringLiteral("%CARD_BG%"), rgba(cardBg()));
    s.replace(QStringLiteral("%CARD_BORDER%"), rgba(cardBorder()));
    s.replace(QStringLiteral("%ACCENT%"), rgba(accent()));
    s.replace(QStringLiteral("%ERR_BG%"), rgba(errorBg()));
    s.replace(QStringLiteral("%ERR_BORDER%"), rgba(errorBorder()));
    s.replace(QStringLiteral("%SEP%"), rgba(separator()));
    s.replace(QStringLiteral("%USER_BUBBLE%"), rgba(userBubble));
    s.replace(QStringLiteral("%COMPOSER_BG%"), rgba(composerBg));
    return s;
}
