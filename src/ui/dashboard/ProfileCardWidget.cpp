#include "ui/dashboard/ProfileCardWidget.hpp"
#include "core/IdeLauncher.hpp"
#include "core/timezone_reset.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QDateTime>
#include <QMenu>
#include <QAction>
#include <QPoint>
#include <QPainter>
#include <QPainterPath>
#include <QConicalGradient>
#include <QPen>
#include <algorithm>
#include <cmath>

QWidget *ProfileCardWidget::createCompactMeter(const QString &windowTitle, WindowMeterUi &ui)
{
    auto *colWidget = new QWidget(this);
    colWidget->setObjectName(QStringLiteral("MeterCol"));
    colWidget->setStyleSheet(QStringLiteral("QWidget#MeterCol { background: transparent; border: none; }"));
    auto *colLayout = new QVBoxLayout(colWidget);
    colLayout->setContentsMargins(0, 0, 0, 0);
    colLayout->setSpacing(2);

    auto *labelRow = new QHBoxLayout();
    labelRow->setContentsMargins(0, 0, 0, 0);
    labelRow->setSpacing(3);

    auto *titleLabel = new QLabel(windowTitle, colWidget);
    titleLabel->setObjectName(QStringLiteral("MeterTitleLabel"));
    titleLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    titleLabel->setStyleSheet(QStringLiteral("font-size: 11px; background: transparent; border: none;"));

    ui.valueLabel = new QLabel(QStringLiteral("--"), colWidget);
    ui.valueLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    ui.valueLabel->setStyleSheet(QStringLiteral("font-size: 11px; font-weight: 600; color: #E2E8F0; background: transparent; border: none;"));

    labelRow->addWidget(titleLabel, 0, Qt::AlignVCenter);
    labelRow->addStretch();
    labelRow->addWidget(ui.valueLabel, 0, Qt::AlignVCenter);

    ui.progressBar = new QProgressBar(colWidget);
    ui.progressBar->setFixedHeight(5);
    ui.progressBar->setRange(0, 100);
    ui.progressBar->setValue(0);
    ui.progressBar->setTextVisible(false);

    colLayout->addLayout(labelRow);
    colLayout->addWidget(ui.progressBar);
    return colWidget;
}

ProfileCardWidget::ProfileCardWidget(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("ProfileCardWidget"));

    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(12, 9, 12, 9);
    mainLayout->setSpacing(6);

    auto *headerLayout = new QHBoxLayout();
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(4);

    m_labelTitle = new QLabel(QStringLiteral("Account"), this);
    m_labelTitle->setTextFormat(Qt::PlainText);
    m_labelTitle->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_labelTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 14px; color: #FFFFFF; padding: 0px;"));

    m_providerBadge = new QLabel(QStringLiteral("CODEX"), this);
    m_providerBadge->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_providerBadge->setAlignment(Qt::AlignCenter);
    m_providerBadge->hide();

    m_activeBadge = new QLabel(QStringLiteral("ACTIVE"), this);
    m_activeBadge->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_activeBadge->setAlignment(Qt::AlignCenter);
    m_activeBadge->setStyleSheet(QStringLiteral(
        "font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #1D4ED8; color: #DBEAFE;"
    ));
    m_activeBadge->hide();

    m_tierBadge = new QLabel(this);
    m_tierBadge->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_tierBadge->setAlignment(Qt::AlignCenter);
    m_tierBadge->hide();

    m_badgeStatus = new QLabel(QStringLiteral("NO DATA"), this);
    m_badgeStatus->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_badgeStatus->setAlignment(Qt::AlignCenter);
    m_badgeStatus->setStyleSheet(QStringLiteral(
        "font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #334155; color: #CBD5E1;"
    ));

    headerLayout->addWidget(m_labelTitle, 1, Qt::AlignVCenter);
    headerLayout->addWidget(m_providerBadge, 0, Qt::AlignVCenter);
    headerLayout->addWidget(m_activeBadge, 0, Qt::AlignVCenter);
    headerLayout->addWidget(m_tierBadge, 0, Qt::AlignVCenter);
    headerLayout->addWidget(m_badgeStatus, 0, Qt::AlignVCenter);

    m_geminiPanel = new QFrame(this);
    m_geminiPanel->setObjectName(QStringLiteral("PoolPanel"));
    auto *geminiLayout = new QHBoxLayout(m_geminiPanel);
    geminiLayout->setContentsMargins(7, 4, 7, 4);
    geminiLayout->setSpacing(8);
    geminiLayout->addWidget(createCompactMeter(QStringLiteral("5-hour quota"), m_geminiFiveHourUi), 1);
    geminiLayout->addWidget(createCompactMeter(QStringLiteral("7-day quota"), m_geminiWeeklyUi), 1);

    applyCardBaseStylesheet();

    auto *footerLayout = new QHBoxLayout();
    footerLayout->setContentsMargins(0, 0, 0, 0);
    footerLayout->setSpacing(4);

    m_syncStateLabel = new QLabel(QStringLiteral("No data"), this);
    m_syncStateLabel->setTextFormat(Qt::PlainText);
    m_syncStateLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_syncStateLabel->setStyleSheet(QStringLiteral("color: #94A3B8; font-size: 9px; font-weight: 600; padding: 0px;"));

    m_actionBtn = new QPushButton(QStringLiteral("Switch (IDE)"), this);
    m_actionBtn->setMinimumHeight(27);
    m_actionBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_actionBtn->setCursor(Qt::PointingHandCursor);
    m_actionBtn->setToolTip(QStringLiteral("Switch Antigravity accounts"));
    m_actionBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #1E3A8A;"
        "  border: 1px solid #3B82F6;"
        "  border-top-left-radius: 4px;"
        "  border-bottom-left-radius: 4px;"
        "  border-top-right-radius: 0px;"
        "  border-bottom-right-radius: 0px;"
        "  color: #EFF6FF;"
        "  padding: 1px 6px;"
        "  font-size: 9px;"
        "  font-weight: 600;"
        "}"
        "QPushButton:hover { background-color: #1D4ED8; border-color: #60A5FA; }"
    ));
    connect(m_actionBtn, &QPushButton::clicked, this, [this]() {
        const bool isCodex = (m_provider == QStringLiteral("codex"));
        const bool isClaude = (m_provider == QStringLiteral("claude"));
        if (isClaude) {
            emit switchProfileRequested(
                m_accountEmail,
                m_needsClaudeSignIn ? QStringLiteral("claude_signin") : QStringLiteral("claude_open"));
        } else if (m_needsCodexSignIn) {
            emit switchProfileRequested(m_accountEmail, QStringLiteral("codex_signin"));
        } else if (isCodex && m_isLive && m_liveSurface.isEmpty()) {
            emit switchProfileRequested(m_accountEmail, QStringLiteral("codex_cli"));
        } else if (m_isLive) {
            QString targetSurface = m_liveSurface;
            if (isCodex) {
                if (targetSurface.isEmpty()) {
                    targetSurface = QStringLiteral("codex_app");
                }
            } else if (m_liveSurfaces.contains(m_preferredSurface)) {
                targetSurface = m_preferredSurface;
            }
            emit focusLiveProfileRequested(m_accountEmail, targetSurface);
        } else if (isCodex) {
            emit switchProfileRequested(m_accountEmail, QStringLiteral("codex_default"));
        } else {
            emit switchProfileRequested(m_accountEmail, m_preferredSurface);
        }
    });

    m_surfaceMenuBtn = new QPushButton(QStringLiteral("\u25BE"), this);
    m_surfaceMenuBtn->setFixedSize(27, 27);
    m_surfaceMenuBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_surfaceMenuBtn->setCursor(Qt::PointingHandCursor);
    m_surfaceMenuBtn->setToolTip(QStringLiteral("More account actions"));
    m_surfaceMenuBtn->setAccessibleName(QStringLiteral("More account actions"));
    m_surfaceMenuBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #1E3A8A;"
        "  border: 1px solid #3B82F6;"
        "  border-left: none;"
        "  border-top-left-radius: 0px;"
        "  border-bottom-left-radius: 0px;"
        "  border-top-right-radius: 4px;"
        "  border-bottom-right-radius: 4px;"
        "  color: #EFF6FF;"
        "  padding: 0px;"
        "  font-size: 9px;"
        "  font-weight: 700;"
        "}"
        "QPushButton:hover { background-color: #1D4ED8; border-color: #60A5FA; }"
    ));
    connect(m_surfaceMenuBtn, &QPushButton::clicked, this, &ProfileCardWidget::showSwitchSurfaceMenu);

    auto *actionSplitLayout = new QHBoxLayout();
    actionSplitLayout->setContentsMargins(0, 0, 0, 0);
    actionSplitLayout->setSpacing(0);
    actionSplitLayout->addWidget(m_actionBtn);
    actionSplitLayout->addWidget(m_surfaceMenuBtn);

    footerLayout->addWidget(m_syncStateLabel, 0, Qt::AlignVCenter);
    footerLayout->addStretch();
    footerLayout->addLayout(actionSplitLayout);

    mainLayout->addLayout(headerLayout);
    mainLayout->addWidget(m_geminiPanel);
    mainLayout->addLayout(footerLayout);

    connect(&m_countdownTimer, &QTimer::timeout, this, &ProfileCardWidget::updateCountdown);
}

void ProfileCardWidget::applyCardBaseStylesheet()
{
    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);
    const QString bgColor = m_isLive ? palette.cardLiveBg : palette.cardBg;
    const QString borderColor = m_isLive ? palette.cardLiveStaticBorder : palette.cardBorder;
    const QString textColor = palette.text();
    m_labelTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 14px; color: %1; padding: 0px;").arg(textColor));
    const QString mutedLabelCss = palette.monochrome
        ? QStringLiteral("QWidget#MeterCol QLabel { color: #A1A1AA; }")
        : QString();

    setStyleSheet(QStringLiteral(
        "QFrame#ProfileCardWidget {"
        "  background-color: %1;"
        "  border: 1px solid %2;"
        "  border-radius: 7px;"
        "}"
        "QLabel {"
        "  color: %4;"
        "}"
        "%5"
        "QProgressBar {"
        "  background-color: %3;"
        "  border: none;"
        "  border-radius: 1px;"
        "}"
    ).arg(bgColor, borderColor, palette.progressBg, textColor, mutedLabelCss));

    if (m_geminiPanel) {
        m_geminiPanel->setStyleSheet(QStringLiteral(
            "QFrame#PoolPanel {"
            "  background-color: %1;"
            "  border: 1px solid %2;"
            "  border-radius: 5px;"
            "}"
        ).arg(palette.meterPanelBg, palette.meterPanelBorder));
    }
}

void ProfileCardWidget::setTheme(const QString &themeId, double phaseDegrees)
{
    const QString normalized = WidgetThemes::normalizeId(themeId);
    m_chromaPhase = phaseDegrees;
    if (m_themeId != normalized) {
        m_themeId = normalized;
        applyCardBaseStylesheet();
        applyDynamicWidgetStyles();
        updateCountdown();
    }
    if (isVisible()) {
        update();
    }
}

QString ProfileCardWidget::themeId() const
{
    return m_themeId;
}

void ProfileCardWidget::setChromaMode(bool enabled, double phaseDegrees)
{
    setTheme(enabled ? QStringLiteral("chroma") : QStringLiteral("slate"), phaseDegrees);
}

void ProfileCardWidget::setChromaPhase(double phaseDegrees)
{
    m_chromaPhase = phaseDegrees;
    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);
    if (palette.animatedBorder && m_isLive && isVisible()) {
        update();
    }
}

bool ProfileCardWidget::isChromaMode() const
{
    return WidgetThemes::paletteForId(m_themeId).animatedBorder;
}

void ProfileCardWidget::paintEvent(QPaintEvent *event)
{
    QFrame::paintEvent(event);
    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);
    if (!palette.animatedBorder || !m_isLive || width() <= 4 || height() <= 4) {
        return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF bounds = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);
    const QConicalGradient gradient = WidgetThemes::buildConicalGradient(bounds.center(), m_chromaPhase, palette);

    QPen pen(QBrush(gradient), 1.5);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(bounds, 6.5, 6.5);
}

void ProfileCardWidget::showEvent(QShowEvent *event)
{
    QFrame::showEvent(event);
    updateCountdown();
    if (!m_countdownTimer.isActive()) {
        m_countdownTimer.start(1000);
    }
}

void ProfileCardWidget::hideEvent(QHideEvent *event)
{
    m_countdownTimer.stop();
    QFrame::hideEvent(event);
}

void ProfileCardWidget::updateWindowMeter(const WindowMeterUi &ui, const QuotaWindowSnapshot &win, int64_t nowSec)
{
    if (!ui.valueLabel || !ui.progressBar) {
        return;
    }

    const auto &palette = WidgetThemes::paletteForId(m_themeId);
    const bool mono = palette.monochrome;

    if (!win.hasData) {
        ui.valueLabel->setText(QStringLiteral("--"));
        ui.valueLabel->setStyleSheet(QStringLiteral(
            "font-size: 9px; font-weight: 600; color: %1; background: transparent; border: none;"
        ).arg(palette.mutedText()));
        ui.progressBar->setValue(0);
        ui.progressBar->setStyleSheet(QStringLiteral(
            "QProgressBar::chunk { background-color: %1; border-radius: 1px; }"
        ).arg(mono ? QStringLiteral("#3F3F46") : QStringLiteral("#334155")));
        return;
    }

    const int pct = std::clamp(static_cast<int>(std::lround(win.remainingFraction * 100.0)), 0, 100);
    QString text = QStringLiteral("%1%").arg(pct);

    if (!win.resetTimeIso.isEmpty()) {
        const QDateTime resetDt = QDateTime::fromString(win.resetTimeIso, Qt::ISODate);
        if (resetDt.isValid()) {
            const int64_t secsLeft = resetDt.toUTC().toSecsSinceEpoch() - nowSec;
            if (secsLeft > 0) {
                text += QStringLiteral(" \u00B7 %1").arg(TimezoneReset::formatCompactRemaining(secsLeft));
            }
        }
    }

    ui.valueLabel->setText(text);
    ui.valueLabel->setStyleSheet(QStringLiteral(
        "font-size: 9px; font-weight: 600; color: %1; background: transparent; border: none;"
    ).arg(palette.text()));
    ui.progressBar->setValue(pct);

    QString chunkColor;
    if (mono) {
        if (pct > 50) {
            chunkColor = QStringLiteral("#F4F4F5");
        } else if (pct > 20) {
            chunkColor = QStringLiteral("#A1A1AA");
        } else {
            chunkColor = QStringLiteral("#52525B");
        }
    } else {
        if (pct > 50) {
            chunkColor = QStringLiteral("#10B981");
        } else if (pct > 20) {
            chunkColor = QStringLiteral("#F59E0B");
        } else {
            chunkColor = QStringLiteral("#EF4444");
        }
    }
    ui.progressBar->setStyleSheet(QStringLiteral("QProgressBar::chunk { background-color: %1; border-radius: 1px; }").arg(chunkColor));
}

void ProfileCardWidget::applyDynamicWidgetStyles()
{
    const auto &palette = WidgetThemes::paletteForId(m_themeId);
    const bool mono = palette.monochrome;
    const bool isCodex = (m_provider == QStringLiteral("codex"));
    const bool isClaude = (m_provider == QStringLiteral("claude"));

    if (m_providerBadge) {
        if (isCodex) {
            m_providerBadge->setText(QStringLiteral("CODEX"));
            m_providerBadge->setStyleSheet(
                mono
                    ? QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 4px; border-radius: 7px; background-color: #3F3F46; color: #FAFAFA;")
                    : QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 4px; border-radius: 7px; background-color: #0E7490; color: #ECFEFF;")
            );
            m_providerBadge->setToolTip(
                m_accountStructure == QStringLiteral("workspace")
                    ? QStringLiteral("ChatGPT / Codex Team Workspace")
                    : QStringLiteral("ChatGPT / Codex Personal Account")
            );
            m_providerBadge->show();
        } else if (isClaude) {
            m_providerBadge->setText(QStringLiteral("CLAUDE"));
            m_providerBadge->setStyleSheet(
                mono
                    ? QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 4px; border-radius: 7px; background-color: #3F3F46; color: #FAFAFA;")
                    : QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 4px; border-radius: 7px; background-color: #9A3412; color: #FFEDD5;")
            );
            m_providerBadge->setToolTip(QStringLiteral("Claude Code Account"));
            m_providerBadge->show();
        } else {
            m_providerBadge->hide();
        }
    }

    if (m_activeBadge) {
        m_activeBadge->setStyleSheet(
            mono
                ? QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #F4F4F5; color: #09090B;")
                : QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #1D4ED8; color: #DBEAFE;")
        );
    }

    if (m_tierBadge) {
        QString tierText;
        QString tierBg;
        QString tierFg;
        if (m_effectiveTier == QStringLiteral("ultra")) {
            tierText = QStringLiteral("ULTRA");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#4C1D95");
            tierFg = mono ? QStringLiteral("#F4F4F5") : QStringLiteral("#EDE9FE");
        } else if (m_effectiveTier == QStringLiteral("enterprise")) {
            tierText = QStringLiteral("ENT");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#4C1D95");
            tierFg = mono ? QStringLiteral("#F4F4F5") : QStringLiteral("#EDE9FE");
        } else if (m_effectiveTier == QStringLiteral("max")) {
            tierText = QStringLiteral("MAX");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#6D28D9");
            tierFg = mono ? QStringLiteral("#F4F4F5") : QStringLiteral("#F3E8FF");
        } else if (m_effectiveTier == QStringLiteral("team")) {
            tierText = QStringLiteral("TEAM");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#3730A3");
            tierFg = mono ? QStringLiteral("#F4F4F5") : QStringLiteral("#E0E7FF");
        } else if (m_effectiveTier == QStringLiteral("business")) {
            tierText = QStringLiteral("BIZ");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#3730A3");
            tierFg = mono ? QStringLiteral("#F4F4F5") : QStringLiteral("#E0E7FF");
        } else if (m_effectiveTier == QStringLiteral("edu")) {
            tierText = QStringLiteral("EDU");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#1E3A8A");
            tierFg = mono ? QStringLiteral("#E4E4E7") : QStringLiteral("#DBEAFE");
        } else if (m_effectiveTier == QStringLiteral("k12")) {
            tierText = QStringLiteral("K12");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#1E3A8A");
            tierFg = mono ? QStringLiteral("#E4E4E7") : QStringLiteral("#DBEAFE");
        } else if (m_effectiveTier == QStringLiteral("plus")) {
            tierText = QStringLiteral("PLUS");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#065F46");
            tierFg = mono ? QStringLiteral("#F4F4F5") : QStringLiteral("#D1FAE5");
        } else if (m_effectiveTier == QStringLiteral("pro")) {
            tierText = QStringLiteral("PRO");
            tierBg = mono ? QStringLiteral("#27272A") : QStringLiteral("#1E3A8A");
            tierFg = mono ? QStringLiteral("#E4E4E7") : QStringLiteral("#DBEAFE");
        } else if (m_effectiveTier == QStringLiteral("free")) {
            tierText = QStringLiteral("FREE");
            tierBg = mono ? QStringLiteral("#18181B") : QStringLiteral("#334155");
            tierFg = mono ? QStringLiteral("#A1A1AA") : QStringLiteral("#E2E8F0");
        }

        if (!tierText.isEmpty()) {
            m_tierBadge->setText(tierText);
            m_tierBadge->setStyleSheet(QStringLiteral(
                "font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: %1; color: %2;"
            ).arg(tierBg, tierFg));
            m_tierBadge->show();
        } else {
            m_tierBadge->hide();
        }
    }

    if (m_badgeStatus) {
        if (m_needsCodexSignIn || m_needsClaudeSignIn || m_syncState == QStringLiteral("sign_in_required")) {
            m_badgeStatus->setText(QStringLiteral("SIGN IN"));
            m_badgeStatus->setStyleSheet(
                mono
                    ? QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #18181B; color: #A1A1AA; border: 1px solid #52525B;")
                    : QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #78350F; color: #FEF3C7;")
            );
        } else if (m_agHasData && m_worstGeminiFraction <= 0.0) {
            m_badgeStatus->setText(QStringLiteral("COOLDOWN"));
            m_badgeStatus->setStyleSheet(
                mono
                    ? QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #09090B; color: #A1A1AA; border: 1px solid #52525B;")
                    : QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #991B1B; color: #FEE2E2;")
            );
        } else if (m_agHasData && m_worstGeminiFraction < 0.20) {
            m_badgeStatus->setText(QStringLiteral("LOW"));
            m_badgeStatus->setStyleSheet(
                mono
                    ? QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #1C1C20; color: #E4E4E7; border: 1px solid #71717A;")
                    : QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #92400E; color: #FEF3C7;")
            );
        } else if (!m_agHasData &&
                   (m_syncState == QStringLiteral("no_data") ||
                    m_syncState == QStringLiteral("sync_error"))) {
            m_badgeStatus->setText(QStringLiteral("NO DATA"));
            m_badgeStatus->setStyleSheet(
                mono
                    ? QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #18181B; color: #71717A;")
                    : QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #334155; color: #CBD5E1;")
            );
        } else {
            m_badgeStatus->setText(QStringLiteral("READY"));
            m_badgeStatus->setStyleSheet(
                mono
                    ? QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #27272A; color: #FAFAFA;")
                    : QStringLiteral("font-weight: 700; font-size: 8px; padding: 1px 5px; border-radius: 7px; background-color: #065F46; color: #D1FAE5;")
            );
        }
    }

    if (m_actionBtn && m_surfaceMenuBtn) {
        // Always keep the account action menu accessible (including Save current Antigravity sign-in on live cards).
        const bool showMenu = true;
        QString btnBg;
        QString btnBorder;
        QString btnText;
        QString hoverBg;
        QString hoverBorder;

        if (mono) {
            if (m_isLive) {
                btnBg = QStringLiteral("#F4F4F5");
                btnBorder = QStringLiteral("#E4E4E7");
                btnText = QStringLiteral("#09090B");
                hoverBg = QStringLiteral("#FFFFFF");
                hoverBorder = QStringLiteral("#FFFFFF");
            } else {
                btnBg = QStringLiteral("#18181B");
                btnBorder = QStringLiteral("#52525B");
                btnText = QStringLiteral("#E4E4E7");
                hoverBg = QStringLiteral("#27272A");
                hoverBorder = QStringLiteral("#A1A1AA");
            }
        } else {
            if (m_isLive) {
                btnBg = QStringLiteral("#064E3B");
                btnBorder = QStringLiteral("#10B981");
                btnText = QStringLiteral("#D1FAE5");
                hoverBg = QStringLiteral("#065F46");
                hoverBorder = QStringLiteral("#34D399");
            } else {
                btnBg = QStringLiteral("#1E3A8A");
                btnBorder = QStringLiteral("#3B82F6");
                btnText = QStringLiteral("#EFF6FF");
                hoverBg = QStringLiteral("#1D4ED8");
                hoverBorder = QStringLiteral("#60A5FA");
            }
        }

        if (showMenu) {
            m_surfaceMenuBtn->show();
            m_actionBtn->setStyleSheet(QStringLiteral(
                "QPushButton {"
                "  background-color: %1;"
                "  border: 1px solid %2;"
                "  border-top-left-radius: 4px;"
                "  border-bottom-left-radius: 4px;"
                "  border-top-right-radius: 0px;"
                "  border-bottom-right-radius: 0px;"
                "  color: %3;"
                "  padding: 1px 6px;"
                "  font-size: 9px;"
                "  font-weight: 600;"
                "}"
                "QPushButton:hover { background-color: %4; border-color: %5; }"
            ).arg(btnBg, btnBorder, btnText, hoverBg, hoverBorder));
            m_surfaceMenuBtn->setStyleSheet(QStringLiteral(
                "QPushButton {"
                "  background-color: %1;"
                "  border: 1px solid %2;"
                "  border-left: none;"
                "  border-top-left-radius: 0px;"
                "  border-bottom-left-radius: 0px;"
                "  border-top-right-radius: 4px;"
                "  border-bottom-right-radius: 4px;"
                "  color: %3;"
                "  padding: 0px;"
                "  font-size: 9px;"
                "  font-weight: 700;"
                "}"
                "QPushButton:hover { background-color: %4; border-color: %5; }"
            ).arg(btnBg, btnBorder, btnText, hoverBg, hoverBorder));
        } else {
            m_surfaceMenuBtn->hide();
            m_actionBtn->setStyleSheet(QStringLiteral(
                "QPushButton {"
                "  background-color: %1;"
                "  border: 1px solid %2;"
                "  border-radius: 4px;"
                "  color: %3;"
                "  padding: 1px 6px;"
                "  font-size: 9px;"
                "  font-weight: 600;"
                "}"
                "QPushButton:hover { background-color: %4; border-color: %5; }"
            ).arg(btnBg, btnBorder, btnText, hoverBg, hoverBorder));
        }
    }
}

void ProfileCardWidget::updateSnapshot(const ProfileSnapshot &snapshot,
                                       int64_t nextResetEpoch,
                                       bool isLive,
                                       const QString &liveSurface,
                                       const QString &preferredSurface,
                                       const QStringList &liveSurfaces)
{
    Q_UNUSED(nextResetEpoch);

    const bool isCodex = snapshot.isCodex();
    const bool isClaude = snapshot.isClaude();
    m_needsCodexSignIn = snapshot.needsCodexSignIn();
    m_needsClaudeSignIn = isClaude && snapshot.syncState == QStringLiteral("sign_in_required");
    m_signInSaved = snapshot.hasAntigravitySignIn();
    m_provider = isCodex ? QStringLiteral("codex")
                         : (isClaude ? QStringLiteral("claude") : QStringLiteral("gemini"));
    m_displayEmail = snapshot.visibleEmail();
    m_providerAccountId = snapshot.providerAccountId;
    m_accountStructure = snapshot.accountStructure;
    m_workspaceName = snapshot.workspaceName;
    m_isLive = isLive;
    m_liveSurface = liveSurface.trimmed().toLower();
    m_liveSurfaces.clear();
    for (const QString &s : liveSurfaces) {
        const QString cleaned = s.trimmed().toLower();
        if (!cleaned.isEmpty() && !m_liveSurfaces.contains(cleaned)) {
            m_liveSurfaces.append(cleaned);
        }
    }
    if (!m_liveSurface.isEmpty() && !m_liveSurfaces.contains(m_liveSurface)) {
        m_liveSurfaces.append(m_liveSurface);
    }
    if (m_liveSurface.isEmpty() && !m_liveSurfaces.isEmpty()) {
        m_liveSurface = m_liveSurfaces.first();
    }

    m_preferredSurface = IdeLauncher::surfaceToSetting(
        IdeLauncher::surfaceFromSetting(preferredSurface, AntigravitySurface::Ide)
    );

    if (m_activeBadge) {
        if (m_isLive) {
            if (isClaude) {
                m_activeBadge->setText(QStringLiteral("SELECTED"));
                m_activeBadge->setToolTip(QStringLiteral("Last opened Claude Code account"));
            } else if (isCodex) {
                if (m_liveSurfaces.size() >= 2) {
                    m_activeBadge->setText(QStringLiteral("LIVE (%1)").arg(m_liveSurfaces.size()));
                    m_activeBadge->setToolTip(QStringLiteral("Active in ChatGPT Codex App and Codex CLI"));
                } else if (m_liveSurface == QStringLiteral("codex_cli")) {
                    m_activeBadge->setText(QStringLiteral("IN CLI"));
                    m_activeBadge->setToolTip(QStringLiteral("Active in Codex CLI"));
                } else if (m_liveSurface == QStringLiteral("codex_app")) {
                    m_activeBadge->setText(QStringLiteral("IN APP"));
                    m_activeBadge->setToolTip(QStringLiteral("Active in ChatGPT Codex App"));
                } else {
                    m_activeBadge->setText(QStringLiteral("DEFAULT"));
                    m_activeBadge->setToolTip(QStringLiteral("Default sign-in for new Codex sessions"));
                }
            } else {
                if (m_liveSurfaces.size() >= 2) {
                    QStringList names;
                    for (const QString &surfStr : std::as_const(m_liveSurfaces)) {
                        names.append(IdeLauncher::surfaceDisplayName(IdeLauncher::surfaceFromSetting(surfStr, AntigravitySurface::Ide)));
                    }
                    m_activeBadge->setText(QStringLiteral("LIVE (%1)").arg(m_liveSurfaces.size()));
                    m_activeBadge->setToolTip(QStringLiteral("Live in %1").arg(names.join(QStringLiteral(", "))));
                } else if (m_liveSurface == QStringLiteral("app")) {
                    m_activeBadge->setText(QStringLiteral("IN APP"));
                    m_activeBadge->setToolTip(QStringLiteral("Live in Antigravity App"));
                } else if (m_liveSurface == QStringLiteral("ide")) {
                    m_activeBadge->setText(QStringLiteral("IN IDE"));
                    m_activeBadge->setToolTip(QStringLiteral("Live in Antigravity IDE"));
                } else if (m_liveSurface == QStringLiteral("vscode")) {
                    m_activeBadge->setText(QStringLiteral("VS CODE"));
                    m_activeBadge->setToolTip(QStringLiteral("Live in VS Code"));
                } else {
                    m_activeBadge->setText(QStringLiteral("ACTIVE"));
                    m_activeBadge->setToolTip(QString());
                }
            }
            m_activeBadge->show();
        } else {
            m_activeBadge->hide();
        }
    }

    if (m_actionBtn && m_surfaceMenuBtn) {
        if (isClaude) {
            if (m_needsClaudeSignIn) {
                m_actionBtn->setText(QStringLiteral("Sign In"));
                m_actionBtn->setToolTip(QStringLiteral("Sign in to Claude Code for this account"));
            } else {
                m_actionBtn->setText(QStringLiteral("Open Claude"));
                m_actionBtn->setToolTip(QStringLiteral("Open a new Claude Code terminal with this account"));
            }
        } else if (isCodex) {
            if (m_needsCodexSignIn) {
                m_actionBtn->setText(QStringLiteral("Sign In"));
                m_actionBtn->setToolTip(QStringLiteral("Sign in with the same ChatGPT account and workspace to reconnect this profile"));
            } else if (m_isLive && m_liveSurface.isEmpty()) {
                m_actionBtn->setText(QStringLiteral("Open Codex CLI"));
                m_actionBtn->setToolTip(QStringLiteral("Open a new Codex terminal with this account"));
            } else if (m_isLive) {
                const CodexSurface surf = IdeLauncher::codexSurfaceFromSetting(m_liveSurface, CodexSurface::DesktopApp);
                m_actionBtn->setText(QStringLiteral("Focus %1").arg(IdeLauncher::codexSurfaceShortName(surf)));
                m_actionBtn->setToolTip(QStringLiteral("Bring %1 to the front").arg(IdeLauncher::codexSurfaceDisplayName(surf)));
            } else {
                m_actionBtn->setText(QStringLiteral("Switch account"));
                m_actionBtn->setToolTip(QStringLiteral("Use this account for new Codex sessions"));
            }
        } else {
            if (m_isLive) {
                const QString primarySurf = m_liveSurfaces.contains(m_preferredSurface) ? m_preferredSurface : m_liveSurface;
                if (!primarySurf.isEmpty()) {
                    const AntigravitySurface surf = IdeLauncher::surfaceFromSetting(primarySurf, AntigravitySurface::Ide);
                    m_actionBtn->setText(QStringLiteral("Focus %1").arg(IdeLauncher::surfaceShortName(surf)));
                    m_actionBtn->setToolTip(QStringLiteral("Bring this account's %1 window to the front").arg(IdeLauncher::surfaceDisplayName(surf)));
                } else {
                    m_actionBtn->setText(QStringLiteral("Focus"));
                    m_actionBtn->setToolTip(QStringLiteral("Bring this account's Antigravity window to the front"));
                }
            } else {
                const AntigravitySurface prefSurf = IdeLauncher::surfaceFromSetting(m_preferredSurface, AntigravitySurface::Ide);
                m_actionBtn->setText(QStringLiteral("Switch (%1)").arg(IdeLauncher::surfaceShortName(prefSurf)));
                m_actionBtn->setToolTip(m_signInSaved && prefSurf != AntigravitySurface::VsCode
                    ? QStringLiteral("Restore the saved sign-in. Save your work first. Antigravity may restart.")
                    : QStringLiteral("Copy email and open %1 to switch accounts").arg(IdeLauncher::surfaceDisplayName(prefSurf)));
            }
        }
    }

    const QString rawLabel = snapshot.label.trimmed().isEmpty() ? m_displayEmail : snapshot.label.trimmed();
    QString titleText = rawLabel;
    if (isCodex && snapshot.accountStructure == QStringLiteral("workspace") && !snapshot.displayEmail.isEmpty()) {
        titleText = QStringLiteral("%1 · %2").arg(snapshot.displayEmail, rawLabel);
    }
    const int maxTitleLen = (isCodex || isClaude) ? 27 : 31;
    if (titleText.length() > maxTitleLen) {
        titleText = titleText.left(maxTitleLen - 3) + QStringLiteral("...");
    }
    m_labelTitle->setText(titleText);

    QString fullTooltip = m_displayEmail.isEmpty()
        ? rawLabel
        : QStringLiteral("%1 (%2)").arg(rawLabel, m_displayEmail);
    if (isCodex && !snapshot.accountStructure.trimmed().isEmpty()) {
        const QString scopeText = (snapshot.accountStructure == QStringLiteral("workspace"))
            ? QStringLiteral("Workspace")
            : QStringLiteral("Personal");
        fullTooltip += QStringLiteral(" \u00B7 %1").arg(scopeText);
    }
    if (m_signInSaved) {
        fullTooltip += QStringLiteral("\nAntigravity sign-in saved on this PC");
    }
    m_labelTitle->setToolTip(fullTooltip);
    setToolTip(fullTooltip);

    m_accountEmail = snapshot.accountEmail;
    m_syncState = m_needsCodexSignIn ? QStringLiteral("sign_in_required") : snapshot.syncState;
    m_syncError = snapshot.syncError;
    m_lastSyncedEpoch = snapshot.lastSyncedEpoch;
    m_agHasData = snapshot.agHasData;
    m_lowestRemainingFraction = snapshot.lowestRemainingFraction;

    m_geminiFiveHour = snapshot.geminiFiveHour;
    m_geminiWeekly = snapshot.geminiWeekly;
    m_effectiveTier = snapshot.effectiveTier();

    double worstGeminiFraction = 1.0;
    auto checkWindow = [&](const QuotaWindowSnapshot &w) {
        if (w.hasData && w.remainingFraction < worstGeminiFraction) {
            worstGeminiFraction = w.remainingFraction;
        }
    };
    checkWindow(snapshot.geminiFiveHour);
    checkWindow(snapshot.geminiWeekly);
    if (!snapshot.geminiFiveHour.hasData && !snapshot.geminiWeekly.hasData && snapshot.agHasData) {
        worstGeminiFraction = snapshot.lowestRemainingFraction;
    }
    m_worstGeminiFraction = worstGeminiFraction;

    applyCardBaseStylesheet();
    applyDynamicWidgetStyles();
    if (isVisible()) {
        update();
    }

    updateCountdown();
}

void ProfileCardWidget::updateCountdown()
{
    const int64_t nowSec = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    const auto &palette = WidgetThemes::paletteForId(m_themeId);
    const bool mono = palette.monochrome;

    updateWindowMeter(m_geminiFiveHourUi, m_geminiFiveHour, nowSec);
    updateWindowMeter(m_geminiWeeklyUi, m_geminiWeekly, nowSec);

    const bool isCodex = m_provider == QStringLiteral("codex");
    const bool isClaude = m_provider == QStringLiteral("claude");
    if ((m_isLive && !m_needsCodexSignIn && !m_needsClaudeSignIn) ||
        (!isCodex && !isClaude && m_syncState == QStringLiteral("active"))) {
        QString label;
        QString tooltip;
        if (isClaude) {
            label = QStringLiteral("Selected");
            tooltip = QStringLiteral("Last opened Claude Code account");
        } else if (isCodex) {
            if (m_liveSurfaces.size() >= 2) {
                label = QStringLiteral("Active \u00B7 App & CLI");
                tooltip = QStringLiteral("Active in ChatGPT Codex App and Codex CLI");
            } else if (m_liveSurface == QStringLiteral("codex_cli")) {
                label = QStringLiteral("Active in CLI");
            } else if (m_liveSurface == QStringLiteral("codex_app")) {
                label = QStringLiteral("Active in Codex App");
            } else {
                label = QStringLiteral("Default sign-in");
            }
        } else if (m_liveSurfaces.size() >= 2) {
            QStringList shortNames;
            QStringList fullNames;
            for (const QString &surfStr : std::as_const(m_liveSurfaces)) {
                const AntigravitySurface surf = IdeLauncher::surfaceFromSetting(surfStr, AntigravitySurface::Ide);
                shortNames.append(IdeLauncher::surfaceShortName(surf));
                fullNames.append(IdeLauncher::surfaceDisplayName(surf));
            }
            if (shortNames.size() == 2) {
                label = QStringLiteral("Live \u00B7 %1 & %2").arg(shortNames[0], shortNames[1]);
            } else {
                label = QStringLiteral("Live \u00B7 %1 apps").arg(shortNames.size());
            }
            tooltip = QStringLiteral("Live in %1").arg(fullNames.join(QStringLiteral(", ")));
        } else if (m_liveSurface == QStringLiteral("app")) {
            label = QStringLiteral("Live in App");
        } else if (m_liveSurface == QStringLiteral("ide")) {
            label = QStringLiteral("Live in IDE");
        } else if (m_liveSurface == QStringLiteral("vscode")) {
            label = QStringLiteral("Live in VS Code");
        } else {
            label = QStringLiteral("Live");
        }
        if (m_lastSyncedEpoch > 0) {
            label += QStringLiteral(" \u00B7 %1").arg(TimezoneReset::formatRelativeAge(nowSec - m_lastSyncedEpoch));
        }
        m_syncStateLabel->setText(label);
        m_syncStateLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 9px; font-weight: 600; padding: 0px;")
            .arg(palette.light ? QStringLiteral("#047857") : (mono ? QStringLiteral("#F4F4F5") : QStringLiteral("#10B981"))));
        m_syncStateLabel->setToolTip(tooltip);
    } else if (m_syncState == QStringLiteral("background")) {
        QString label = QStringLiteral("Background");
        if (m_lastSyncedEpoch > 0) {
            label += QStringLiteral(" \u00B7 %1").arg(TimezoneReset::formatRelativeAge(nowSec - m_lastSyncedEpoch));
        }
        m_syncStateLabel->setText(label);
        m_syncStateLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 9px; font-weight: 600; padding: 0px;")
            .arg(palette.light ? QStringLiteral("#1D4ED8") : (mono ? QStringLiteral("#D4D4D8") : QStringLiteral("#60A5FA"))));
        m_syncStateLabel->setToolTip(QString());
    } else if (m_syncState == QStringLiteral("idle")) {
        QString label = m_signInSaved ? QStringLiteral("Sign-in saved") : QStringLiteral("Not active");
        if (m_lastSyncedEpoch > 0) {
            label += QStringLiteral(" \u00B7 %1").arg(TimezoneReset::formatRelativeAge(nowSec - m_lastSyncedEpoch));
        }
        m_syncStateLabel->setText(label);
        m_syncStateLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 9px; font-weight: 600; padding: 0px;")
            .arg(palette.mutedText()));
        m_syncStateLabel->setToolTip(m_actionBtn->toolTip());
    } else if (m_syncState == QStringLiteral("sync_error")) {
        QString label = QStringLiteral("Sync error");
        if (!m_syncError.isEmpty()) {
            QString detail = m_syncError;
            if (detail.length() > 22) {
                detail = detail.left(19) + QStringLiteral("...");
            }
            label += QStringLiteral(" \u00B7 %1").arg(detail);
        }
        m_syncStateLabel->setText(label);
        m_syncStateLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 9px; font-weight: 600; padding: 0px;")
            .arg(palette.light ? QStringLiteral("#B91C1C") : (mono ? QStringLiteral("#A1A1AA") : QStringLiteral("#F87171"))));
        m_syncStateLabel->setToolTip(m_syncError);
    } else if (m_syncState == QStringLiteral("sign_in_required")) {
        QString label = QStringLiteral("Sign in required");
        if (!m_syncError.isEmpty() && m_syncError != QStringLiteral("Sign in required")) {
            QString detail = m_syncError;
            if (detail.length() > 18) {
                detail = detail.left(15) + QStringLiteral("...");
            }
            label += QStringLiteral(" \u00B7 %1").arg(detail);
        }
        m_syncStateLabel->setText(label);
        m_syncStateLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 9px; font-weight: 600; padding: 0px;")
            .arg(palette.light ? QStringLiteral("#92400E") : (mono ? QStringLiteral("#A1A1AA") : QStringLiteral("#F59E0B"))));
        m_syncStateLabel->setToolTip(m_syncError);
    } else {
        m_syncStateLabel->setText(m_signInSaved ? QStringLiteral("Sign-in saved") : QStringLiteral("No data"));
        m_syncStateLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 9px; font-weight: 600; padding: 0px;")
            .arg(palette.mutedText()));
        m_syncStateLabel->setToolTip(QString());
    }
}

void ProfileCardWidget::showSwitchSurfaceMenu()
{
    if (!m_actionBtn) {
        return;
    }

    const QString keyForAccount = m_accountEmail;
    const QString email = m_displayEmail.isEmpty() ? keyForAccount : m_displayEmail;
    auto *menu = new QMenu(this);
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    menu->setStyleSheet(QStringLiteral(
        "QMenu {"
        "  background-color: #1E202E;"
        "  color: #E2E8F0;"
        "  border: 1px solid #334155;"
        "  border-radius: 6px;"
        "  padding: 4px;"
        "}"
        "QMenu::item {"
        "  padding: 6px 16px;"
        "  border-radius: 4px;"
        "  font-size: 11px;"
        "}"
        "QMenu::item:selected { background-color: #2D3043; }"
        "QMenu::separator { height: 1px; background-color: #334155; margin: 4px 8px; }"
    ));

    static const AntigravitySurface allSurfaces[] = {
        AntigravitySurface::App,
        AntigravitySurface::Ide,
        AntigravitySurface::VsCode
    };

    if (m_provider == QStringLiteral("claude")) {
        auto *openAct = menu->addAction(QStringLiteral("Open Claude Code"));
        connect(openAct, &QAction::triggered, this, [this, keyForAccount]() {
            emit switchProfileRequested(keyForAccount, QStringLiteral("claude_open"));
        });
        auto *signInAct = menu->addAction(QStringLiteral("Sign in again…"));
        connect(signInAct, &QAction::triggered, this, [this, keyForAccount]() {
            emit switchProfileRequested(keyForAccount, QStringLiteral("claude_signin"));
        });
        menu->addSeparator();
        auto *addAct = menu->addAction(QStringLiteral("Add another Claude Code account…"));
        connect(addAct, &QAction::triggered, this, [this, keyForAccount]() {
            emit switchProfileRequested(keyForAccount, QStringLiteral("claude_add"));
        });
        if (!email.isEmpty() && !email.startsWith(QStringLiteral("claude:"), Qt::CaseInsensitive)) {
            auto *copyAct = menu->addAction(QStringLiteral("Copy Email"));
            connect(copyAct, &QAction::triggered, this, [this, email]() {
                emit copyEmailRequested(email);
            });
        }
        auto *removeAct = menu->addAction(QStringLiteral("Remove Account"));
        connect(removeAct, &QAction::triggered, this, [this, keyForAccount]() {
            emit removeProfileRequested(keyForAccount);
        });
        menu->popup(m_actionBtn->mapToGlobal(QPoint(0, m_actionBtn->height() + 2)));
        return;
    }

    if (m_provider == QStringLiteral("codex")) {
        static const CodexSurface allCodexSurfaces[] = {
            CodexSurface::DesktopApp,
            CodexSurface::Cli,
            CodexSurface::VsCode
        };
        if (!m_needsCodexSignIn) {
            for (const CodexSurface surf : allCodexSurfaces) {
                const QString key = IdeLauncher::codexSurfaceToSetting(surf);
                auto *act = menu->addAction((m_isLive ? QStringLiteral("Open %1") : QStringLiteral("Switch and open %1"))
                    .arg(IdeLauncher::codexSurfaceDisplayName(surf)));
                connect(act, &QAction::triggered, this, [this, keyForAccount, key]() {
                    emit switchProfileRequested(keyForAccount, key);
                });
            }
        } else {
            auto *signInAct = menu->addAction(QStringLiteral("Sign in with ChatGPT…"));
            connect(signInAct, &QAction::triggered, this, [this, keyForAccount]() {
                emit switchProfileRequested(keyForAccount, QStringLiteral("codex_signin"));
            });
        }

        menu->addSeparator();
        auto *reAuthAct = menu->addAction(QStringLiteral("Add another Codex account…"));
        connect(reAuthAct, &QAction::triggered, this, [this, keyForAccount]() {
            emit switchProfileRequested(keyForAccount, QStringLiteral("codex_signin"));
        });
        auto *copyAct = menu->addAction(QStringLiteral("Copy Email"));
        connect(copyAct, &QAction::triggered, this, [this, email]() {
            emit copyEmailRequested(email);
        });
        auto *removeAct = menu->addAction(QStringLiteral("Remove Account"));
        connect(removeAct, &QAction::triggered, this, [this, keyForAccount]() {
            emit removeProfileRequested(keyForAccount);
        });
        menu->popup(m_actionBtn->mapToGlobal(QPoint(0, m_actionBtn->height() + 2)));
        return;
    }

    if (m_isLive && !m_liveSurfaces.isEmpty()) {
        for (const AntigravitySurface surf : allSurfaces) {
            const QString key = IdeLauncher::surfaceToSetting(surf);
            if (!m_liveSurfaces.contains(key)) {
                continue;
            }
            auto *focusAct = menu->addAction(QStringLiteral("Focus %1").arg(IdeLauncher::surfaceDisplayName(surf)));
            connect(focusAct, &QAction::triggered, this, [this, keyForAccount, key]() {
                emit focusLiveProfileRequested(keyForAccount, key);
            });
        }

        bool addedSeparator = false;
        for (const AntigravitySurface surf : allSurfaces) {
            const QString key = IdeLauncher::surfaceToSetting(surf);
            if (m_liveSurfaces.contains(key)) {
                continue;
            }
            if (!addedSeparator) {
                menu->addSeparator();
                addedSeparator = true;
            }
            auto *switchAct = menu->addAction(QStringLiteral("Switch in %1").arg(IdeLauncher::surfaceDisplayName(surf)));
            connect(switchAct, &QAction::triggered, this, [this, keyForAccount, key]() {
                emit switchProfileRequested(keyForAccount, key);
            });
        }
    } else {
        for (const AntigravitySurface surf : allSurfaces) {
            const QString key = IdeLauncher::surfaceToSetting(surf);
            auto *switchAct = menu->addAction(QStringLiteral("Switch in %1").arg(IdeLauncher::surfaceDisplayName(surf)));
            switchAct->setCheckable(true);
            switchAct->setChecked(m_preferredSurface == key);
            connect(switchAct, &QAction::triggered, this, [this, keyForAccount, key]() {
                emit switchProfileRequested(keyForAccount, key);
            });
        }
    }

    menu->addSeparator();

#ifdef Q_OS_WIN
    if (m_isLive && (m_liveSurfaces.contains(QStringLiteral("app")) ||
        (m_liveSurfaces.contains(QStringLiteral("ide")) &&
         IdeLauncher::antigravityIdeSharesSignIn(IdeLauncher::findAntigravityIdeExecutable())))) {
        auto *saveAct = menu->addAction(QStringLiteral("Save current Antigravity sign-in…"));
        connect(saveAct, &QAction::triggered, this, &ProfileCardWidget::saveAntigravityRequested);
    }
#endif
    auto *copyAct = menu->addAction(QStringLiteral("Copy Email"));
    connect(copyAct, &QAction::triggered, this, [this, keyForAccount]() {
        emit copyEmailRequested(keyForAccount);
    });
    auto *removeAct = menu->addAction(QStringLiteral("Remove Account"));
    connect(removeAct, &QAction::triggered, this, [this, keyForAccount]() {
        emit removeProfileRequested(keyForAccount);
    });

    menu->popup(m_actionBtn->mapToGlobal(QPoint(0, m_actionBtn->height() + 2)));
}

QString ProfileCardWidget::activeBadgeText() const
{
    return m_activeBadge ? m_activeBadge->text() : QString();
}

bool ProfileCardWidget::isActiveBadgeVisible() const
{
    return m_activeBadge ? !m_activeBadge->isHidden() : false;
}

QString ProfileCardWidget::providerBadgeText() const
{
    return m_providerBadge ? m_providerBadge->text() : QString();
}

bool ProfileCardWidget::isProviderBadgeVisible() const
{
    return m_providerBadge ? !m_providerBadge->isHidden() : false;
}

QString ProfileCardWidget::tierBadgeText() const
{
    return m_tierBadge ? m_tierBadge->text() : QString();
}

QString ProfileCardWidget::statusBadgeText() const
{
    return m_badgeStatus ? m_badgeStatus->text() : QString();
}

QString ProfileCardWidget::actionButtonText() const
{
    return m_actionBtn ? m_actionBtn->text() : QString();
}

bool ProfileCardWidget::isSurfaceMenuButtonVisible() const
{
    return m_surfaceMenuBtn ? !m_surfaceMenuBtn->isHidden() : false;
}

QString ProfileCardWidget::syncStateText() const
{
    return m_syncStateLabel ? m_syncStateLabel->text() : QString();
}
