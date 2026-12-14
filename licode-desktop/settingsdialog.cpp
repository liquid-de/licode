// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "settingsdialog.h"

#include "claude/claudeprobe.h"
#include "claude/claudeversion.h"
#include "config.h"
#include "discovery.h"
#include "runtimeenvironment.h"
#include "theme/icons.h"
#include "theme/theme.h"
#include "window/chrome.h"
#include "window/framelesshelper.h"

#include <KLocalizedString>

#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QWindow>

namespace licode::desktop {

namespace {

// Compact macOS-style traffic light dots for frameless dialogs (close active,
// minimize/maximize muted as on macOS modal sheets/dialogs).
class DialogTrafficLights : public QWidget
{
public:
    explicit DialogTrafficLights(QDialog *dlg, QWidget *parent = nullptr)
        : QWidget(parent)
        , m_dialog(dlg)
    {
        setFixedSize(62, 20);
        setMouseTracking(true);
        setAttribute(Qt::WA_TranslucentBackground);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool dark = Theme::self()->isDark();
        const QColor muted = dark ? QColor(255, 255, 255, 36) : QColor(0, 0, 0, 28);
        const QColor red = QColor(255, 95, 87);
        const QColor colors[3] = {red, muted, muted};

        for (int i = 0; i < 3; ++i) {
            const qreal cx = 7.0 + i * 21.0;
            const qreal cy = 10.0;
            p.setPen(Qt::NoPen);
            p.setBrush(colors[i]);
            p.drawEllipse(QPointF(cx, cy), 6.5, 6.5);
            if (i == 0 && m_hoverClose) {
                QPen xpen(QColor(80, 15, 12), 1.4, Qt::SolidLine, Qt::RoundCap);
                p.setPen(xpen);
                p.drawLine(QPointF(cx - 2.6, cy - 2.6), QPointF(cx + 2.6, cy + 2.6));
                p.drawLine(QPointF(cx + 2.6, cy - 2.6), QPointF(cx - 2.6, cy + 2.6));
            }
        }
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        const bool h = e->position().x() < 16.0;
        if (h != m_hoverClose) {
            m_hoverClose = h;
            update();
        }
    }

    void leaveEvent(QEvent *) override
    {
        if (m_hoverClose) {
            m_hoverClose = false;
            update();
        }
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && e->position().x() < 16.0) {
            m_dialog->reject();
            e->accept();
        }
    }

private:
    QDialog *m_dialog = nullptr;
    bool m_hoverClose = false;
};

QFrame *makeCard(QWidget *parent)
{
    auto *card = new QFrame(parent);
    card->setProperty("licodeCardRole", QStringLiteral("default"));
    card->setFrameShape(QFrame::StyledPanel);
    return card;
}

QLabel *makeSectionHeading(const QString &text, QWidget *parent)
{
    auto *lbl = new QLabel(text, parent);
    QFont f = lbl->font();
    f.setBold(true);
    lbl->setFont(f);
    return lbl;
}

} // namespace

SettingsDialog::SettingsDialog(const QString &configDir, QWidget *parent)
    : QDialog(parent)
    , m_configDir(configDir.isEmpty() ? configDirectory() : configDir)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setWindowFlag(Qt::FramelessWindowHint);
    setWindowTitle(i18n("Settings"));
    setMinimumSize(680, 480);
    resize(740, 520);

    m_frameless = new FramelessHelper(this);
    buildUi();
    loadFromDisk();
}

void SettingsDialog::buildUi()
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    m_root = new RootFrame(this);
    outer->addWidget(m_root);

    // --- Left translucent vibrancy sidebar ---
    m_sidebarPanel = new SidebarPanel(m_root);
    auto *sl = new QVBoxLayout(m_sidebarPanel);
    sl->setContentsMargins(14, 16, 8, 14);
    sl->setSpacing(12);

    auto *lights = new DialogTrafficLights(this, m_sidebarPanel);
    sl->addWidget(lights, 0, Qt::AlignLeft);

    auto *secLabel = new QLabel(i18n("Settings"), m_sidebarPanel);
    secLabel->setObjectName(QStringLiteral("LicodeSidebarSection"));
    sl->addWidget(secLabel);

    m_navList = new QListWidget(m_sidebarPanel);
    m_navList->setObjectName(QStringLiteral("LicodeSessionList"));
    m_navList->setFrameShape(QFrame::NoFrame);
    m_navList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    const QList<QPair<QString, QString>> sections = {
        {QStringLiteral("network-server"), i18n("Providers")},
        {QStringLiteral("security-high"), i18n("Permissions & Diffs")},
        {QStringLiteral("preferences-desktop-theme"), i18n("Appearance")},
    };
    for (const auto &sec : sections) {
        auto *item = new QListWidgetItem(sec.second, m_navList);
        item->setIcon(QIcon(Icons::tinted(sec.first, Theme::self()->text(), 16, devicePixelRatioF())));
    }
    sl->addWidget(m_navList, 1);

    // --- Right content pane ---
    m_content = new QWidget(m_root);
    m_content->setObjectName(QStringLiteral("LiquidContent"));
    m_content->setAttribute(Qt::WA_TranslucentBackground);

    auto *cl = new QVBoxLayout(m_content);
    cl->setContentsMargins(24, 16, 24, 18);
    cl->setSpacing(14);

    m_pageTitle = new QLabel(i18n("Providers"), m_content);
    m_pageTitle->setObjectName(QStringLiteral("LiquidTitle"));
    cl->addWidget(m_pageTitle);

    m_stack = new QStackedWidget(m_content);
    m_stack->addWidget(createProvidersPage());
    m_stack->addWidget(createPermissionsPage());
    m_stack->addWidget(createAppearancePage());
    cl->addWidget(m_stack, 1);

    auto *footer = new QHBoxLayout;
    footer->setSpacing(10);
    footer->addStretch(1);

    auto *cancelBtn = new QPushButton(i18n("Cancel"), m_content);
    cancelBtn->setObjectName(QStringLiteral("LicodeSecondaryButton"));
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    footer->addWidget(cancelBtn);

    auto *saveBtn = new QPushButton(i18n("Save"), m_content);
    saveBtn->setObjectName(QStringLiteral("LicodePrimaryButton"));
    saveBtn->setDefault(true);
    connect(saveBtn, &QPushButton::clicked, this, [this]() {
        if (saveToDisk()) {
            Q_EMIT settingsSaved();
            accept();
        }
    });
    footer->addWidget(saveBtn);
    cl->addLayout(footer);

    connect(m_navList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < m_stack->count()) {
            m_stack->setCurrentIndex(row);
            if (QListWidgetItem *it = m_navList->item(row))
                m_pageTitle->setText(it->text());
        }
    });
    m_navList->setCurrentRow(0);

    connect(m_root, &RootFrame::resized, this, &SettingsDialog::layoutChrome);
    connect(Theme::self(), &Theme::changed, this, [this]() {
        layoutChrome();
        update();
    });
}

QWidget *SettingsDialog::createProvidersPage()
{
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->viewport()->setAutoFillBackground(false);
    scroll->viewport()->setAttribute(Qt::WA_TranslucentBackground);

    auto *body = new QWidget;
    body->setAttribute(Qt::WA_TranslucentBackground);
    auto *vbox = new QVBoxLayout(body);
    vbox->setContentsMargins(0, 0, 4, 0);
    vbox->setSpacing(12);

    // Claude Code card
    QFrame *claudeCard = makeCard(body);
    auto *cv = new QVBoxLayout(claudeCard);
    cv->setContentsMargins(16, 14, 16, 14);
    cv->setSpacing(10);

    auto *hdrRow = new QHBoxLayout;
    hdrRow->addWidget(makeSectionHeading(i18n("Claude Code"), claudeCard));
    hdrRow->addStretch(1);
    auto *checkBtn = new QPushButton(i18n("Check Connection"), claudeCard);
    checkBtn->setObjectName(QStringLiteral("LicodePillAllowButton"));
    connect(checkBtn, &QPushButton::clicked, this, &SettingsDialog::probeClaude);
    hdrRow->addWidget(checkBtn);
    cv->addLayout(hdrRow);

    auto *form = new QFormLayout;
    form->setSpacing(8);

    auto *pathRow = new QHBoxLayout;
    pathRow->setSpacing(6);
    m_claudePathEdit = new QLineEdit(claudeCard);
    m_claudePathEdit->setPlaceholderText(i18n("Automatic (PATH and standard locations)"));
    pathRow->addWidget(m_claudePathEdit, 1);

    auto *browseBtn = new QPushButton(i18n("Browse…"), claudeCard);
    browseBtn->setObjectName(QStringLiteral("LicodeSecondaryButton"));
    connect(browseBtn, &QPushButton::clicked, this, [this]() {
        const QString file = QFileDialog::getOpenFileName(this, i18n("Select Claude Code Executable"));
        if (!file.isEmpty())
            m_claudePathEdit->setText(file);
    });
    pathRow->addWidget(browseBtn);

    auto *clearBtn = new QPushButton(i18n("Clear"), claudeCard);
    clearBtn->setObjectName(QStringLiteral("LicodeSecondaryButton"));
    connect(clearBtn, &QPushButton::clicked, m_claudePathEdit, &QLineEdit::clear);
    pathRow->addWidget(clearBtn);
    form->addRow(i18n("Executable:"), pathRow);

    m_claudeStatusLabel = new QLabel(i18n("Not checked yet"), claudeCard);
    m_claudeStatusLabel->setWordWrap(true);
    m_claudeStatusLabel->setTextFormat(Qt::PlainText);
    form->addRow(i18n("Status:"), m_claudeStatusLabel);

    m_claudeVersionLabel = new QLabel(QStringLiteral("—"), claudeCard);
    m_claudeVersionLabel->setWordWrap(true);
    m_claudeVersionLabel->setTextFormat(Qt::PlainText);
    form->addRow(i18n("Version:"), m_claudeVersionLabel);

    m_claudeAuthLabel = new QLabel(QStringLiteral("—"), claudeCard);
    m_claudeAuthLabel->setWordWrap(true);
    m_claudeAuthLabel->setTextFormat(Qt::PlainText);
    form->addRow(i18n("Authentication:"), m_claudeAuthLabel);

    cv->addLayout(form);

    auto *loginHint = new QLabel(
        i18n("Licode uses your existing Claude Code sign-in ('claude auth login') and never reads credential files."),
        claudeCard);
    loginHint->setObjectName(QStringLiteral("LicodeSecondaryText"));
    loginHint->setWordWrap(true);
    cv->addWidget(loginHint);

    vbox->addWidget(claudeCard);

    // Codex card
    QFrame *codexCard = makeCard(body);
    auto *xv = new QVBoxLayout(codexCard);
    xv->setContentsMargins(16, 14, 16, 14);
    xv->setSpacing(6);
    xv->addWidget(makeSectionHeading(i18n("Codex"), codexCard));
    auto *codexNote = new QLabel(
        i18n("Codex app-server support and Sign in with ChatGPT arrive in milestone 0.2."), codexCard);
    codexNote->setObjectName(QStringLiteral("LicodeSecondaryText"));
    codexNote->setWordWrap(true);
    xv->addWidget(codexNote);
    vbox->addWidget(codexCard);

    vbox->addStretch(1);
    scroll->setWidget(body);
    return scroll;
}

QWidget *SettingsDialog::createPermissionsPage()
{
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->viewport()->setAutoFillBackground(false);
    scroll->viewport()->setAttribute(Qt::WA_TranslucentBackground);

    auto *body = new QWidget;
    body->setAttribute(Qt::WA_TranslucentBackground);
    auto *vbox = new QVBoxLayout(body);
    vbox->setContentsMargins(0, 0, 4, 0);
    vbox->setSpacing(12);

    QFrame *permCard = makeCard(body);
    auto *pv = new QVBoxLayout(permCard);
    pv->setContentsMargins(16, 14, 16, 14);
    pv->setSpacing(8);
    pv->addWidget(makeSectionHeading(i18n("Permission Modes"), permCard));

    m_allowBypassCheck = new QCheckBox(i18n("Allow bypass permissions mode"), permCard);
    pv->addWidget(m_allowBypassCheck);

    auto *bypassNote = new QLabel(
        i18n("Off by default. Even when enabled here, Bypass remains unavailable in 0.1 until its "
             "execution guarantees are verified for Claude Code."),
        permCard);
    bypassNote->setObjectName(QStringLiteral("LicodeSecondaryText"));
    bypassNote->setWordWrap(true);
    pv->addWidget(bypassNote);
    vbox->addWidget(permCard);

    QFrame *diffCard = makeCard(body);
    auto *dv = new QVBoxLayout(diffCard);
    dv->setContentsMargins(16, 14, 16, 14);
    dv->setSpacing(8);
    dv->addWidget(makeSectionHeading(i18n("Session Diff Snapshot Limits"), diffCard));

    auto *diffForm = new QFormLayout;
    diffForm->setSpacing(8);
    m_diffMaxFileMiB = new QSpinBox(diffCard);
    m_diffMaxFileMiB->setRange(1, 256);
    m_diffMaxFileMiB->setSuffix(i18n(" MiB"));
    m_diffMaxFileMiB->setValue(1);
    diffForm->addRow(i18n("Max file size:"), m_diffMaxFileMiB);

    m_diffMaxTotalMiB = new QSpinBox(diffCard);
    m_diffMaxTotalMiB->setRange(1, 2048);
    m_diffMaxTotalMiB->setSuffix(i18n(" MiB"));
    m_diffMaxTotalMiB->setValue(64);
    diffForm->addRow(i18n("Max total memory:"), m_diffMaxTotalMiB);
    dv->addLayout(diffForm);
    vbox->addWidget(diffCard);

    m_configProblemsLabel = new QLabel(body);
    m_configProblemsLabel->setWordWrap(true);
    m_configProblemsLabel->setTextFormat(Qt::PlainText);
    m_configProblemsLabel->setVisible(false);
    vbox->addWidget(m_configProblemsLabel);

    vbox->addStretch(1);
    scroll->setWidget(body);
    return scroll;
}

QWidget *SettingsDialog::createAppearancePage()
{
    auto *body = new QWidget;
    body->setAttribute(Qt::WA_TranslucentBackground);
    auto *vbox = new QVBoxLayout(body);
    vbox->setContentsMargins(0, 0, 4, 0);
    vbox->setSpacing(12);

    QFrame *card = makeCard(body);
    auto *cv = new QVBoxLayout(card);
    cv->setContentsMargins(16, 14, 16, 14);
    cv->setSpacing(10);
    cv->addWidget(makeSectionHeading(i18n("Liquid Glass & Theme"), card));

    auto *form = new QFormLayout;
    m_themeModeCombo = new QComboBox(card);
    m_themeModeCombo->setObjectName(QStringLiteral("LicodePicker"));
    m_themeModeCombo->addItem(i18n("System"), int(Theme::Mode::System));
    m_themeModeCombo->addItem(i18n("Light"), int(Theme::Mode::Light));
    m_themeModeCombo->addItem(i18n("Dark"), int(Theme::Mode::Dark));
    m_themeModeCombo->setCurrentIndex(int(Theme::self()->mode()));
    connect(m_themeModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        Theme::self()->setMode(static_cast<Theme::Mode>(m_themeModeCombo->itemData(idx).toInt()));
    });
    form->addRow(i18n("Color scheme:"), m_themeModeCombo);
    cv->addLayout(form);

    m_translucentSidebarCheck = new QCheckBox(i18n("Translucent vibrancy sidebar"), card);
    m_translucentSidebarCheck->setChecked(Theme::self()->translucentSidebar());
    connect(m_translucentSidebarCheck, &QCheckBox::toggled, Theme::self(), &Theme::setTranslucentSidebar);
    cv->addWidget(m_translucentSidebarCheck);

    m_reduceTransparencyCheck = new QCheckBox(i18n("Reduce transparency (disable glass shader)"), card);
    m_reduceTransparencyCheck->setChecked(Theme::self()->reduceTransparency());
    connect(m_reduceTransparencyCheck, &QCheckBox::toggled, Theme::self(), &Theme::setReduceTransparency);
    cv->addWidget(m_reduceTransparencyCheck);

    vbox->addWidget(card);
    vbox->addStretch(1);
    return body;
}

void SettingsDialog::layoutChrome()
{
    const int W = m_root->width();
    const int H = m_root->height();
    const int sbW = 200;
    const QRect sb(0, 0, sbW, H);
    m_sidebarPanel->setGeometry(sb);
    m_root->setHole(sb, 0);

    if (Theme::self()->translucentSidebar()) {
        QPainterPath win;
        win.addRoundedRect(QRectF(0, 0, W, H), Theme::windowRadius, Theme::windowRadius);
        QPainterPath side;
        side.addRect(QRectF(sb));
        m_frameless->setBlurRegion(QRegion(win.intersected(side).toFillPolygon().toPolygon()));
    } else {
        m_frameless->setBlurRegion({});
    }
    m_content->setGeometry(sb.right() + 1, 0, std::max(0, W - sb.right() - 1), H);
}

void SettingsDialog::showEvent(QShowEvent *e)
{
    QDialog::showEvent(e);
    layoutChrome();
    m_frameless->updateShadow();
}

void SettingsDialog::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton && e->position().y() < Theme::toolbarHeight) {
        if (QWindow *w = windowHandle())
            w->startSystemMove();
    }
    QDialog::mousePressEvent(e);
}

void SettingsDialog::loadFromDisk()
{
    const UserConfig cfg = loadUserConfig(m_configDir);
    m_claudePathEdit->setText(cfg.claudeOverrideSet ? cfg.claudePathOverride : QString());
    m_allowBypassCheck->setChecked(cfg.allowBypassPermissions);
    m_diffMaxFileMiB->setValue(cfg.diffMaxFileBytes > 0 ? int(qMax<qint64>(1, cfg.diffMaxFileBytes / (1024 * 1024))) : 1);
    m_diffMaxTotalMiB->setValue(cfg.diffMaxTotalBytes > 0 ? int(qMax<qint64>(1, cfg.diffMaxTotalBytes / (1024 * 1024))) : 64);

    if (!cfg.problems.isEmpty()) {
        QStringList lines;
        for (const ConfigProblem &p : cfg.problems)
            lines << QStringLiteral("%1: %2").arg(p.file, p.message);
        m_configProblemsLabel->setText(i18n("Configuration issues:\n%1", lines.join(QLatin1Char('\n'))));
        m_configProblemsLabel->setVisible(true);
    } else {
        m_configProblemsLabel->setVisible(false);
    }
}

void SettingsDialog::probeClaude()
{
    const QString overridePath = m_claudePathEdit->text().trimmed();
    const bool overrideSet = !overridePath.isEmpty();

    const DiscoveryResult found = discoverExecutable(
        DiscoveryOptions::defaults(QStringLiteral("claude"), {}, overrideSet, overridePath));

    if (!found.overrideError.isEmpty()) {
        m_claudeStatusLabel->setText(i18n("Invalid override: %1", found.overrideError));
        m_claudeVersionLabel->setText(QStringLiteral("—"));
        m_claudeAuthLabel->setText(QStringLiteral("—"));
        return;
    }

    if (!found.found()) {
        m_claudeStatusLabel->setText(i18n("Not found in PATH or standard locations"));
        m_claudeVersionLabel->setText(QStringLiteral("—"));
        m_claudeAuthLabel->setText(QStringLiteral("—"));
        return;
    }

    m_claudeStatusLabel->setText(i18n("Found (%1): %2", found.source, found.path));

    const RuntimeEnvironment env = runtimeEnvironment(QProcessEnvironment::systemEnvironment(), {});
    const ClaudeVersionProbe ver = probeClaudeVersion(found.path, 10000, env.environment);
    if (!ver.version) {
        m_claudeVersionLabel->setText(i18n("Error reading version: %1", ver.error));
        m_claudeAuthLabel->setText(QStringLiteral("—"));
        return;
    }

    if (isClaudeVersionTested(*ver.version)) {
        m_claudeVersionLabel->setText(i18n("%1 (verified)", ver.version->text()));
    } else {
        m_claudeVersionLabel->setText(i18n("%1 (unverified; supported: %2)",
                                           ver.version->text(),
                                           claudeTestedVersions().join(QStringLiteral(", "))));
    }

    const ClaudeAuthProbe auth = probeClaudeAuth(found.path, 10000, env.environment);
    if (!auth.loggedIn.has_value()) {
        m_claudeAuthLabel->setText(i18n("Unknown (%1)", auth.error));
    } else if (!*auth.loggedIn) {
        m_claudeAuthLabel->setText(i18n("Not signed in (run 'claude auth login')"));
    } else {
        QStringList info;
        info << i18n("Signed in");
        if (!auth.authMethod.isEmpty())
            info << auth.authMethod;
        if (!auth.apiProvider.isEmpty())
            info << auth.apiProvider;
        m_claudeAuthLabel->setText(info.join(QStringLiteral(" · ")));
    }
}

bool SettingsDialog::saveToDisk()
{
    QString err;
    const qint64 maxFile = qint64(m_diffMaxFileMiB->value()) * 1024 * 1024;
    const qint64 maxTotal = qint64(m_diffMaxTotalMiB->value()) * 1024 * 1024;
    if (!saveUserSettings(m_allowBypassCheck->isChecked(), maxFile, maxTotal, &err, m_configDir)) {
        QMessageBox::warning(this, i18n("Could Not Save Settings"), err);
        return false;
    }
    if (!saveClaudeProviderOverride(m_claudePathEdit->text().trimmed(), &err, m_configDir)) {
        QMessageBox::warning(this, i18n("Could Not Save Provider Settings"), err);
        return false;
    }
    return true;
}

} // namespace licode::desktop
