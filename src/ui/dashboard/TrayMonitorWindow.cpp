#include "ui/dashboard/TrayMonitorWindow.hpp"
#include "collectors/claude/ClaudeUsageClient.hpp"
#include "collectors/codex/CodexResetClient.hpp"
#include "collectors/codex/CodexUsageClient.hpp"
#include "core/DefaultPaths.hpp"
#include "core/IdeLauncher.hpp"
#include "ui/accounts/ClaudeAccountsWidget.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QPainter>
#include <QPainterPath>
#include <QConicalGradient>
#include <QLinearGradient>
#include <QPixmap>
#include <QPaintEvent>
#include <QShowEvent>
#include <QHideEvent>
#include <QContextMenuEvent>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QMessageBox>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QLocale>
#include <QScreen>
#include <QCursor>
#include <QProcess>
#include <QScopeGuard>
#include <QScrollArea>
#include <QInputDialog>
#include <QTemporaryDir>
#include <QThread>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace {
constexpr int dashboardWidth = 448;
const QString appTitle = QStringLiteral("Universal Agent Switcher");

AntigravitySurface resolveInstalledSurface(const QString &savedValue)
{
    const AntigravitySurface fallback = IdeLauncher::defaultPreferredSurface();
    const AntigravitySurface parsed = IdeLauncher::surfaceFromSetting(savedValue, fallback);
    if (!IdeLauncher::findExecutableForSurface(parsed).isEmpty()) {
        return parsed;
    }
    return fallback;
}
}

TrayMonitorWindow::TrayMonitorWindow(std::shared_ptr<QuotaStore> store,
                                     QWidget *parent,
                                     bool enableBackgroundCollectors)
    : QWidget(parent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool)
    , m_store(std::move(store))
    , m_antigravity(*m_store)
    , m_quotaPreferences(QuotaPreferences::load(*m_store))
{
    setWindowTitle(appTitle);
    setAttribute(Qt::WA_TranslucentBackground, true);
    m_poller = std::make_unique<AntigravityPoller>(m_store, this);
    m_telemetryServer = std::make_unique<CliTelemetryServer>(m_store, 4318, this);

    setupPopupWindow();
    setupTray();

    connect(&m_antigravity, &AntigravitySwitcher::saved, this, [this](const QString &email) {
        if (m_quotaPreferences.refreshSavedAntigravity) {
            m_poller->poll_antigravity_now();
        }
        const auto message = QStringLiteral("Saved the Antigravity sign-in for %1 on this PC.").arg(email);
        if (m_settingsDialog && m_settingsDialog->isVisible()) {
            m_settingsDialog->syncAccountRows();
            QMessageBox::information(m_settingsDialog, QStringLiteral("Antigravity"), message);
        }
        reloadQuotas();
        showActivityBanner(message, QStringLiteral("success"), 8000);
    });
    connect(&m_antigravity, &AntigravitySwitcher::failed, this, [this](const QString &message) {
        if (m_settingsDialog && m_settingsDialog->isVisible()) {
            QMessageBox::warning(m_settingsDialog, QStringLiteral("Antigravity"), message);
        }
        showActivityBanner(message, QStringLiteral("warning"), 10000);
    });
    connect(&m_antigravity, &AntigravitySwitcher::switched, this, [this](const QString &email, AntigravitySurface surface) {
        m_pendingSwitchEmail = m_pendingSwitchLabel = email;
        m_pendingSwitchSurface = IdeLauncher::surfaceToSetting(surface);
        m_pendingSwitchDeadlineEpoch = QDateTime::currentSecsSinceEpoch() + 120;
        const auto result = IdeLauncher::openOrFocusSurface(surface);
        const bool opened = result.action != SwitchAction::Failed;
        showActivityBanner(opened ? QStringLiteral("Selected %1. Checking the live Antigravity account…").arg(email)
                                  : QStringLiteral("Selected %1. Open %2 to use it.").arg(email, IdeLauncher::surfaceDisplayName(surface)),
                           QStringLiteral("info"), 9000);
    });

    connect(m_poller.get(), &AntigravityPoller::quotas_updated, this, &TrayMonitorWindow::reloadQuotas);
    connect(m_poller.get(), &AntigravityPoller::codex_quotas_updated, this, [this]() {
        if (m_codexReset && m_quotaPreferences.autoResetCodex && !m_codexLogin
            && !m_codexSwitchThread && m_codexReset->check()) {
            return;
        }
        maybeSwitchCodex();
    });
    connect(m_poller.get(), &AntigravityPoller::poll_completed, this, [this]() {
        if (m_refreshBtn) {
            m_refreshBtn->setText(QStringLiteral("Refresh"));
            m_refreshBtn->setEnabled(true);
        }
        reloadQuotas();
#ifdef Q_OS_WIN
        if (m_pendingSwitchEmail.isEmpty() && (!m_settingsDialog || !m_settingsDialog->isVisible()) &&
            !QApplication::activeModalWidget() &&
            m_antigravity.maybeAutoSwitch(m_poller->liveSessions(), m_quotaPreferences)) {
            showActivityBanner(QStringLiteral("Antigravity quota reached the limit. Switching saved accounts…"),
                               QStringLiteral("info"), 15000);
        }
#endif
    });
    connect(m_poller.get(), &AntigravityPoller::profile_auto_added, this, [this](const QString &email) {
        QString display = email;
        if (m_store) {
            const auto rec = m_store->get_profile(email);
            if (rec.has_value()) {
                if (!rec->label.trimmed().isEmpty()) {
                    display = rec->label.trimmed();
                } else if (!rec->displayEmail.trimmed().isEmpty()) {
                    display = rec->displayEmail.trimmed();
                }
            }
        }
        showActivityBanner(QStringLiteral("Added %1 automatically.").arg(display), QStringLiteral("success"), 4000);
        if (m_settingsDialog && m_settingsDialog->isVisible()) {
            m_settingsDialog->syncAccountRows();
        }
        reloadQuotas();
    });
    connect(m_poller.get(), &AntigravityPoller::remote_ssh_status_changed, this, &TrayMonitorWindow::onRemoteSshStatusChanged);
    connect(m_telemetryServer.get(), &CliTelemetryServer::usageUpdated, this, &TrayMonitorWindow::reloadQuotas);

    connect(&m_chromaTimer, &QTimer::timeout, this, [this]() {
        m_chromaPhase = std::fmod(m_chromaPhase + 2.2, 360.0);
        update();
        for (auto *card : m_cardWidgets) {
            if (card) {
                card->setChromaPhase(m_chromaPhase);
            }
        }
    });
    m_chromaTimer.setInterval(33);

    connect(&m_refreshTimer, &QTimer::timeout, this, &TrayMonitorWindow::reloadQuotas);
    const QDir codexProfiles(DefaultPaths::codexProfilesRootDir());
    for (const auto &folder : codexProfiles.entryList({QStringLiteral(".signin-*")}, QDir::Dirs | QDir::Hidden | QDir::NoSymLinks)) {
        const auto path = codexProfiles.filePath(folder + QStringLiteral("/auth.json"));
        if (QFileInfo(path).isFile() && !QFileInfo(path).isSymLink()) {
            QTimer::singleShot(0, this, [this, path] { completeCodexSignIn(path, 40); });
        }
    }
    if (enableBackgroundCollectors) {
        m_codexReset = std::make_unique<CodexResetClient>(m_store);
        connect(m_codexReset.get(), &CodexResetClient::completed, this, [this](bool redeemed) {
            if (redeemed) {
                showActivityBanner(QStringLiteral("Redeemed a free Codex quota reset."), QStringLiteral("success"), 6000);
                m_poller->poll_now();
            } else {
                maybeSwitchCodex();
            }
        });
        m_resetTracker = std::make_unique<ResetTracker>();
        connect(&m_resetAgeTimer, &QTimer::timeout, this, &TrayMonitorWindow::updateResetTrackers);
        connect(m_resetTracker.get(), &ResetTracker::updated, this, &TrayMonitorWindow::updateResetTrackers);
        connect(m_resetTracker.get(), &ResetTracker::antigravityResetAnnounced,
                m_poller.get(), &AntigravityPoller::poll_antigravity_now);
        m_poller->start();
        if (!m_telemetryServer->start()) {
            showActivityBanner(QStringLiteral("Gemini CLI usage tracking could not start. Port 4318 is unavailable."),
                               QStringLiteral("warning"), 7000);
        }
        m_refreshTimer.start(2000);
    }

    QString pinnedVal;
    if (m_store->get_setting(QStringLiteral("widget_pinned"), pinnedVal)) {
        setPinned(pinnedVal == QStringLiteral("1"));
    } else {
        setPinned(true);
    }

    QString themeVal;
    if (m_store->get_setting(QStringLiteral("widget_theme"), themeVal)) {
        m_themeId = WidgetThemes::normalizeId(themeVal);
    } else {
        m_themeId = WidgetThemes::defaultThemeId();
    }

    QString edgeSnapVal;
    if (m_store->get_setting(QStringLiteral("widget_edge_snap"), edgeSnapVal)) {
        m_edgeSnapEnabled = (edgeSnapVal != QStringLiteral("0"));
    } else {
        m_edgeSnapEnabled = true;
    }

    QString snapEdgesVal;
    if (m_store->get_setting(QStringLiteral("widget_snap_edges"), snapEdgesVal) && !snapEdgesVal.isEmpty()) {
        bool okSnap = false;
        const int parsedEdges = snapEdgesVal.toInt(&okSnap);
        if (okSnap && parsedEdges >= 0 && parsedEdges <= 15) {
            m_snappedEdges = parsedEdges;
        }
    }

    QString opacityVal;
    if (m_store->get_setting(QStringLiteral("widget_unfocused_opacity"), opacityVal)) {
        bool okOpacity = false;
        const int parsedOpacity = opacityVal.toInt(&okOpacity);
        if (okOpacity) {
            m_unfocusedOpacityPercent = std::clamp(parsedOpacity, 25, 100);
        }
    }

    QString posXStr;
    QString posYStr;
    if (m_store->get_setting(QStringLiteral("widget_pos_x"), posXStr) &&
        m_store->get_setting(QStringLiteral("widget_pos_y"), posYStr) &&
        !posXStr.isEmpty() && !posYStr.isEmpty()) {
        bool okX = false;
        bool okY = false;
        const int px = posXStr.toInt(&okX);
        const int py = posYStr.toInt(&okY);
        if (okX && okY) {
            m_hasCustomPosition = true;
            m_customPosition = QPoint(px, py);
        }
    }

    QString savedSurface;
    if (m_store->get_setting(QStringLiteral("preferred_surface"), savedSurface)) {
        m_preferredSurface = resolveInstalledSurface(savedSurface);
    } else {
        m_preferredSurface = IdeLauncher::defaultPreferredSurface();
    }

    QString filterVal;
    if (m_store->get_setting(QStringLiteral("widget_provider_filter"), filterVal)) {
        const QString cleanFilter = filterVal.trimmed().toLower();
        if (cleanFilter == QStringLiteral("gemini") || cleanFilter == QStringLiteral("codex") ||
            cleanFilter == QStringLiteral("claude")) {
            m_providerFilter = cleanFilter;
        } else {
            m_providerFilter = QStringLiteral("all");
        }
    }

    QString collapsedVal;
    if (m_store->get_setting(QStringLiteral("widget_collapsed"), collapsedVal) && collapsedVal == QStringLiteral("1")) {
        setCollapsed(true);
    }

    applyWindowTheme();
    updateEffectiveOpacity();

    if (m_resetTracker) {
        m_resetTracker->configure(ResetTrackers::load(*m_store), m_quotaPreferences.refreshSeconds);
    }
    reloadQuotas();
}

TrayMonitorWindow::~TrayMonitorWindow()
{
    m_chromaTimer.stop();
    m_refreshTimer.stop();
    if (m_codexSwitchThread) {
        m_codexSwitchThread->requestInterruption();
        m_codexSwitchThread->wait();
    }
    if (m_codexLogin) {
        m_codexLogin->blockSignals(true);
        m_codexLogin->kill();
        m_codexLogin->waitForFinished(1000);
    }
    if (m_poller) {
        m_poller->stop();
    }
    if (m_telemetryServer) {
        m_telemetryServer->stop();
    }
}

void TrayMonitorWindow::setupPopupWindow()
{
    setFixedWidth(dashboardWidth);
    setMinimumHeight(36);

    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(12, 12, 12, 12);
    mainLayout->setSpacing(8);

    m_headerBar = new QWidget(this);
    m_headerBar->setObjectName(QStringLiteral("HeaderBar"));
    m_headerBar->setCursor(Qt::OpenHandCursor);
    m_headerBar->setStyleSheet(QStringLiteral("QWidget#HeaderBar { background: transparent; border: none; }"));
    auto *row1Layout = new QHBoxLayout(m_headerBar);
    row1Layout->setContentsMargins(0, 0, 0, 0);
    row1Layout->setSpacing(5);

    auto *iconLabel = new QLabel(m_headerBar);
    iconLabel->setFixedSize(20, 20);
    const QPixmap iconPix(QStringLiteral(":/icons/app_icon.png"));
    if (!iconPix.isNull()) {
        iconLabel->setPixmap(iconPix.scaled(20, 20, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    iconLabel->setStyleSheet(QStringLiteral("border: none; background: transparent;"));

    m_titleLabel = new QLabel(appTitle, m_headerBar);
    m_titleLabel->setTextFormat(Qt::PlainText);

    m_statusPillLabel = new QLabel(QStringLiteral("1/1"), m_headerBar);
    m_statusPillLabel->setAlignment(Qt::AlignCenter);
    m_statusPillLabel->setStyleSheet(QStringLiteral(
        "font-weight: 700; font-size: 10px; padding: 1px 6px; min-height: 16px; border-radius: 8px; background-color: #065F46; color: #D1FAE5; border: none;"
    ));

    m_collapseBtn = new QPushButton(QStringLiteral("\u2212"), m_headerBar);
    m_collapseBtn->setObjectName(QStringLiteral("IconControl"));
    m_collapseBtn->setFixedSize(28, 28);
    m_collapseBtn->setAccessibleName(QStringLiteral("Collapse or expand accounts"));
    m_collapseBtn->setCursor(Qt::PointingHandCursor);
    m_collapseBtn->setToolTip(QStringLiteral("Collapse to mini bar"));
    connect(m_collapseBtn, &QPushButton::clicked, this, &TrayMonitorWindow::toggleCollapsed);

    m_pinBtn = new QPushButton(QStringLiteral("Pin"), m_headerBar);
    m_pinBtn->setObjectName(QStringLiteral("IconControl"));
    m_pinBtn->setFixedSize(34, 28);
    m_pinBtn->setCursor(Qt::PointingHandCursor);
    m_pinBtn->setToolTip(QStringLiteral("Keep floating on top"));
    connect(m_pinBtn, &QPushButton::clicked, this, &TrayMonitorWindow::togglePinned);

    m_closeBtn = new QPushButton(QStringLiteral("\u00D7"), m_headerBar);
    m_closeBtn->setObjectName(QStringLiteral("IconControl"));
    m_closeBtn->setFixedSize(28, 28);
    m_closeBtn->setAccessibleName(QStringLiteral("Close dashboard"));
    m_closeBtn->setCursor(Qt::PointingHandCursor);
    m_closeBtn->setToolTip(QStringLiteral("Close dashboard"));
    connect(m_closeBtn, &QPushButton::clicked, this, &QWidget::close);

    row1Layout->addWidget(iconLabel, 0, Qt::AlignVCenter);
    row1Layout->addWidget(m_titleLabel, 0, Qt::AlignVCenter);
    row1Layout->addStretch();
    row1Layout->addWidget(m_statusPillLabel, 0, Qt::AlignVCenter);
    row1Layout->addWidget(m_collapseBtn, 0, Qt::AlignVCenter);
    row1Layout->addWidget(m_pinBtn, 0, Qt::AlignVCenter);
    row1Layout->addWidget(m_closeBtn, 0, Qt::AlignVCenter);

    m_toolbarWidget = new QWidget(this);
    m_toolbarWidget->setObjectName(QStringLiteral("ToolbarWidget"));
    m_toolbarWidget->setStyleSheet(QStringLiteral("QWidget#ToolbarWidget { background: transparent; border: none; }"));
    auto *row2Layout = new QHBoxLayout(m_toolbarWidget);
    row2Layout->setContentsMargins(0, 0, 0, 0);
    row2Layout->setSpacing(4);

    m_switchBestBtn = new QPushButton(QStringLiteral("Most quota"), m_toolbarWidget);
    m_switchBestBtn->setCursor(Qt::PointingHandCursor);
    m_switchBestBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_switchBestBtn->setToolTip(QStringLiteral("Switch to the Gemini account with the most quota"));
    m_switchBestBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #1E3A8A;"
        "  border: 1px solid #3B82F6;"
        "  border-radius: 5px;"
        "  color: #EFF6FF;"
        "  font-size: 10px;"
        "  font-weight: 700;"
        "  padding: 2px 6px;"
        "  min-height: 22px;"
        "}"
        "QPushButton:hover { background-color: #1D4ED8; border-color: #60A5FA; }"
    ));
    m_switchBestBtn->hide();
    connect(m_switchBestBtn, &QPushButton::clicked, this, &TrayMonitorWindow::switchToBestProfile);

    m_signInBtn = new QPushButton(QStringLiteral("Add account"), m_toolbarWidget);
    m_signInBtn->setObjectName(QStringLiteral("PrimaryAction"));
    m_signInBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_signInBtn->setToolTip(QStringLiteral("Add a Gemini, Codex, or Claude Code account"));
    connect(m_signInBtn, &QPushButton::clicked, this, &TrayMonitorWindow::showSignInMenu);

    auto *configureBtn = new QPushButton(QStringLiteral("Settings"), m_toolbarWidget);
    configureBtn->setObjectName(QStringLiteral("HeaderAction"));
    configureBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(configureBtn, &QPushButton::clicked, this, &TrayMonitorWindow::openSettings);

    m_refreshBtn = new QPushButton(QStringLiteral("Refresh"), m_toolbarWidget);
    m_refreshBtn->setObjectName(QStringLiteral("HeaderAction"));
    m_refreshBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(m_refreshBtn, &QPushButton::clicked, this, [this]() {
        if (m_resetTracker) {
            m_resetTracker->refresh();
        }
        m_lastWarnedSshHost.clear();
        if (m_refreshBtn) {
            m_refreshBtn->setText(QStringLiteral("Syncing..."));
            m_refreshBtn->setEnabled(false);
        }
        if (m_poller) {
            m_poller->poll_now();
        }
        reloadQuotas();
        QTimer::singleShot(4000, this, [this]() {
            if (m_refreshBtn && !m_refreshBtn->isEnabled()) {
                m_refreshBtn->setText(QStringLiteral("Refresh"));
                m_refreshBtn->setEnabled(true);
            }
        });
    });

    row2Layout->addWidget(m_signInBtn);
    row2Layout->addWidget(m_refreshBtn);
    row2Layout->addWidget(m_switchBestBtn);
    row2Layout->addWidget(configureBtn);

    m_filterBarWidget = new QWidget(this);
    m_filterBarWidget->setObjectName(QStringLiteral("FilterBarWidget"));
    m_filterBarWidget->setStyleSheet(QStringLiteral("QWidget#FilterBarWidget { background: transparent; border: none; }"));
    auto *filterLayout = new QHBoxLayout(m_filterBarWidget);
    filterLayout->setContentsMargins(0, 0, 0, 0);
    filterLayout->setSpacing(4);

    m_filterAllBtn = new QPushButton(QStringLiteral("Overview"), m_filterBarWidget);
    m_filterAllBtn->setCursor(Qt::PointingHandCursor);
    m_filterAllBtn->setMinimumHeight(30);
    connect(m_filterAllBtn, &QPushButton::clicked, this, [this]() {
        setProviderFilter(QStringLiteral("all"));
    });

    m_filterGeminiBtn = new QPushButton(QStringLiteral("Gemini"), m_filterBarWidget);
    m_filterGeminiBtn->setCursor(Qt::PointingHandCursor);
    m_filterGeminiBtn->setMinimumHeight(30);
    connect(m_filterGeminiBtn, &QPushButton::clicked, this, [this]() {
        setProviderFilter(QStringLiteral("gemini"));
    });

    m_filterCodexBtn = new QPushButton(QStringLiteral("Codex"), m_filterBarWidget);
    m_filterCodexBtn->setCursor(Qt::PointingHandCursor);
    m_filterCodexBtn->setMinimumHeight(30);
    connect(m_filterCodexBtn, &QPushButton::clicked, this, [this]() {
        setProviderFilter(QStringLiteral("codex"));
    });

    m_filterClaudeBtn = new QPushButton(QStringLiteral("Claude Code"), m_filterBarWidget);
    m_filterClaudeBtn->setMinimumHeight(30);
    m_filterClaudeBtn->setCursor(Qt::PointingHandCursor);
    connect(m_filterClaudeBtn, &QPushButton::clicked, this, [this]() {
        setProviderFilter(QStringLiteral("claude"));
    });

    filterLayout->addWidget(m_filterAllBtn, 1);
    filterLayout->addWidget(m_filterGeminiBtn, 1);
    filterLayout->addWidget(m_filterCodexBtn, 1);
    filterLayout->addWidget(m_filterClaudeBtn, 1);

    m_activityBanner = new QLabel(this);
    m_activityBanner->setTextFormat(Qt::PlainText);
    m_activityBanner->setWordWrap(true);
    m_activityBanner->setStyleSheet(QStringLiteral(
        "background-color: #1E293B; border: 1px solid #3B82F6; border-radius: 5px; "
        "color: #E2E8F0; padding: 4px 6px; font-size: 10px;"
    ));
    m_activityBanner->hide();

    m_bannerHideTimer = new QTimer(this);
    m_bannerHideTimer->setSingleShot(true);
    connect(m_bannerHideTimer, &QTimer::timeout, this, [this]() {
        if (m_activityBanner) {
            m_activityBanner->hide();
            if (isVisible()) {
                position_near_tray();
            }
        }
    });

    mainLayout->addWidget(m_headerBar);
    mainLayout->addWidget(m_filterBarWidget);
    mainLayout->addWidget(m_toolbarWidget);
    mainLayout->addWidget(m_activityBanner);

    m_resetPanel = new QFrame(this);
    m_resetPanel->setObjectName(QStringLiteral("ResetTrackerPanel"));
    auto *resetLayout = new QVBoxLayout(m_resetPanel);
    resetLayout->setContentsMargins(9, 7, 9, 7);
    resetLayout->setSpacing(4);
    auto *resetTitle = new QLabel(QStringLiteral("Public reset announcements"), m_resetPanel);
    resetTitle->setObjectName(QStringLiteral("ResetTrackerTitle"));
    resetLayout->addWidget(resetTitle);
    for (size_t i = 0; i < m_resetLabels.size(); ++i) {
        auto *label = new QLabel(m_resetPanel);
        label->setObjectName(ResetTrackers::sources[i].id + QStringLiteral("ResetTracker"));
        label->setTextFormat(Qt::RichText);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
        label->setOpenExternalLinks(true);
        m_resetLabels[i] = label;
        resetLayout->addWidget(label);
    }
    m_resetPanel->hide();
    mainLayout->addWidget(m_resetPanel);

    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setMinimumHeight(0);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    m_cardsContainer = new QWidget();
    m_cardsContainer->setObjectName(QStringLiteral("CardContainer"));
    m_cardsContainer->setStyleSheet(QStringLiteral("background: transparent;"));

    m_cardsLayout = new QVBoxLayout(m_cardsContainer);
    m_cardsLayout->setContentsMargins(0, 0, 0, 0);
    m_cardsLayout->setSpacing(5);

    m_emptyStateWidget = new QWidget(m_cardsContainer);
    auto *emptyLayout = new QVBoxLayout(m_emptyStateWidget);
    emptyLayout->setContentsMargins(10, 14, 10, 14);
    emptyLayout->setSpacing(6);
    emptyLayout->setAlignment(Qt::AlignCenter);

    m_emptyStateText = new QLabel(m_emptyStateWidget);
    m_emptyStateText->setAlignment(Qt::AlignCenter);
    m_emptyStateText->setWordWrap(true);
    emptyLayout->addWidget(m_emptyStateText);

    m_cardsLayout->addWidget(m_emptyStateWidget);
    m_emptyStateWidget->hide();

    m_scrollArea->setWidget(m_cardsContainer);
    mainLayout->addWidget(m_scrollArea, 1);
    m_claudeAccounts = new ClaudeAccountsWidget(m_store, this);
    m_claudeAccounts->hide();
    connect(m_claudeAccounts, &ClaudeAccountsWidget::accountsChanged, this, [this]() {
        if (m_settingsDialog && m_settingsDialog->isVisible()) {
            m_settingsDialog->syncAccountRows();
        }
        if (m_poller) {
            m_poller->poll_now();
        }
        reloadQuotas();
    });
    connect(m_claudeAccounts, &ClaudeAccountsWidget::statusMessage, this, [this](const QString &msg, bool warning) {
        showActivityBanner(msg, warning ? QStringLiteral("warning") : QStringLiteral("success"), 6000);
    });
}

void TrayMonitorWindow::setupTray()
{
    m_trayIcon = new QSystemTrayIcon(this);
    m_trayIcon->setIcon(QIcon(QStringLiteral(":/icons/app_icon.png")));
    setToolTip(appTitle);

    m_trayMenu = new QMenu(this);
    m_trayMenu->setStyleSheet(QStringLiteral(
        "QMenu {"
        "  background-color: #1E202E;"
        "  color: #E2E8F0;"
        "  border: 1px solid #334155;"
        "  border-radius: 8px;"
        "  padding: 6px;"
        "}"
        "QMenu::item {"
        "  padding: 8px 30px;"
        "  border-radius: 4px;"
        "}"
        "QMenu::item:selected { background-color: #334155; color: #F8FAFC; }"
        "QMenu::item:disabled { color: #94A3B8; }"
        "QMenu::separator { height: 1px; background-color: #334155; margin: 5px 8px; }"
    ));

    auto *showAction = m_trayMenu->addAction(QStringLiteral("Open dashboard"), this, &TrayMonitorWindow::showWidget);
    m_trayMenu->setDefaultAction(showAction);
    m_trayMenu->addAction(QStringLiteral("Settings…"), this, &TrayMonitorWindow::openSettings);
    m_trayMenu->addSeparator();

    auto *codexMenu = m_trayMenu->addMenu(QStringLiteral("Switch Codex account"));
    auto *geminiMenu = m_trayMenu->addMenu(QStringLiteral("Switch Gemini account"));
    auto *claudeMenu = m_trayMenu->addMenu(QStringLiteral("Switch Claude Code account"));
    connect(m_trayMenu, &QMenu::aboutToShow, this, [this, codexMenu, geminiMenu, claudeMenu]() {
        const auto snapshots = m_store->load_snapshots();
        const auto liveSessions = m_poller->liveSessions();
        rebuildAccountMenu(codexMenu, QStringLiteral("codex"), snapshots, liveSessions);
        rebuildAccountMenu(geminiMenu, QStringLiteral("gemini"), snapshots, liveSessions);
        rebuildAccountMenu(claudeMenu, QStringLiteral("claude"), snapshots, liveSessions);
    });

    m_trayMenu->addSeparator();

    m_trayMenu->addAction(QStringLiteral("Open Gemini CLI terminal"), this, &TrayMonitorWindow::launchBestCli);
    m_trayMenu->addAction(QStringLiteral("Refresh quotas"), this, [this]() {
        if (m_resetTracker) {
            m_resetTracker->refresh();
        }
        m_lastWarnedSshHost.clear();
        if (m_poller) {
            m_poller->poll_now();
        }
        reloadQuotas();
    });

    m_trayMenu->addSeparator();

    m_trayMenu->addAction(QStringLiteral("Quit %1").arg(appTitle), qApp, &QCoreApplication::quit);

    m_trayIcon->setContextMenu(m_trayMenu);
    connect(m_trayIcon, &QSystemTrayIcon::activated, this, &TrayMonitorWindow::onTrayIconActivated);

    updateTrayIcon(1, 1, 1.0);
    m_trayIcon->show();
}

void TrayMonitorWindow::updateTrayIcon(int readyCount, int totalCount, double avgFraction)
{
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);

    QColor ringColor;
    if (totalCount > 0 && readyCount == totalCount && avgFraction > 0.5) {
        ringColor = QColor(16, 185, 129);
    } else if (readyCount > 0 && avgFraction > 0.2) {
        ringColor = QColor(245, 158, 11);
    } else {
        ringColor = QColor(239, 68, 68);
    }

    QPen bgPen(QColor(40, 44, 60), 6);
    painter.setPen(bgPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(6, 6, 52, 52);

    QPen ringPen(ringColor, 6);
    ringPen.setCapStyle(Qt::RoundCap);
    painter.setPen(ringPen);

    const int spanAngle = totalCount > 0 ? static_cast<int>(-(readyCount * 360.0 * 16.0) / totalCount) : 0;
    painter.drawArc(6, 6, 52, 52, 90 * 16, spanAngle);

    painter.setPen(QColor(255, 255, 255));
    QFont font = painter.font();
    if (readyCount >= 10) {
        font.setPixelSize(16);
    } else {
        font.setPixelSize(22);
    }
    font.setBold(true);
    painter.setFont(font);

    painter.drawText(QRect(0, 0, 64, 64), Qt::AlignCenter, QString::number(readyCount));
    painter.end();

    if (m_trayIcon) {
        m_trayIcon->setIcon(QIcon(pixmap));
        m_trayIcon->setToolTip(QStringLiteral("%1 (%2 of %3 available)").arg(appTitle).arg(readyCount).arg(totalCount));
    }
}

void TrayMonitorWindow::updateResetTrackers()
{
    if (!m_resetTracker) {
        return;
    }
    bool showPanel = false;
    const QLocale locale;
    const auto now = QDateTime::currentDateTimeUtc();
    const auto localTime = [&locale](const QDateTime &time) {
        return locale.toString(time.toLocalTime(), QLocale::ShortFormat).toHtmlEscaped();
    };
    for (size_t i = 0; i < m_resetLabels.size(); ++i) {
        const auto &source = ResetTrackers::sources[i];
        const auto &preference = m_resetTracker->preference(i);
        auto *label = m_resetLabels[i];
        const bool visible = !m_isCollapsed && preference.enabled
            && (m_providerFilter == QStringLiteral("all") || m_providerFilter == source.id);
        label->setVisible(visible);
        if (!visible) {
            continue;
        }
        showPanel = true;
        const auto &status = m_resetTracker->status(i);
        const auto &reset = status.announcement;
        QStringList parts;
        if (reset.lastReset.isValid()) {
            parts.append((reset.banked ? QStringLiteral("Banked reset %1") : QStringLiteral("Reported reset %1"))
                             .arg(localTime(reset.lastReset)));
            const auto elapsed = ResetTrackers::formatAge(reset.lastReset, now);
            if (!elapsed.isEmpty()) {
                parts.append(elapsed);
            }
            if (reset.banked && reset.redeemBy.isValid()) {
                const bool expired = reset.redeemBy <= now;
                parts.append((expired ? QStringLiteral("Expired %1") : QStringLiteral("Redeem by %1"))
                                 .arg(localTime(reset.redeemBy)));
            }
            if (source.provider == ResetTrackers::Provider::Antigravity) {
                parts.append(QStringLiteral("Account reset times can differ"));
            }
        }
        if (reset.scheduledReset.isValid()) {
            parts.append(QStringLiteral("Scheduled for %1").arg(localTime(reset.scheduledReset)));
        }
        if (!status.error.isEmpty()) {
            parts.append(parts.isEmpty() ? status.error : QStringLiteral("Refresh failed"));
        } else if (parts.isEmpty()) {
            parts.append(status.loading ? QStringLiteral("Checking…") : QStringLiteral("Waiting for tracker data"));
        }
        const auto attribution = preference.customUrl.isEmpty()
            ? QStringLiteral("<a style=\"color:%1\" href=\"%2\">%3</a>")
                  .arg(WidgetThemes::paletteForId(m_themeId).light ? QStringLiteral("#1D4ED8") : QStringLiteral("#93C5FD"),
                       source.website.toString(), source.website.host())
            : QStringLiteral("Custom API");
        const auto text = QStringLiteral("<b>%1</b> · %2<br>%3")
                              .arg(source.label, attribution, parts.join(QStringLiteral(" · ")));
        if (text != label->text()) {
            label->setText(text);
        }
    }
    m_resetPanel->setVisible(showPanel);
    // Keep the age current without making extra requests to the announcement feeds.
    if (!showPanel || !isVisible()) {
        m_resetAgeTimer.stop();
    } else if (!m_resetAgeTimer.isActive()) {
        m_resetAgeTimer.start(1000);
    }
    if (isVisible() && !m_isDragging) {
        position_near_tray();
    }
}

void TrayMonitorWindow::reloadQuotas()
{
    if (!m_store) {
        return;
    }

    const auto snapshots = m_store->load_snapshots();
    const int64_t nextReset = QuotaStore::next_midnight_pacific();
    const int64_t nowSec = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    const auto liveSessions = m_poller ? m_poller->liveSessions() : QHash<QString, LiveAccountSession>{};

    int geminiCount = 0;
    int codexCount = 0;
    int claudeCount = 0;
    const bool showClaude = m_providerFilter == QStringLiteral("claude");
    std::vector<ProfileSnapshot> visibleSnapshots;
    visibleSnapshots.reserve(snapshots.size());
    for (const auto &snap : snapshots) {
        if (snap.isCodex()) {
            codexCount++;
        } else if (snap.isClaude()) {
            claudeCount++;
        } else {
            geminiCount++;
        }
        if (m_providerFilter == QStringLiteral("gemini") && !snap.isGemini()) {
            continue;
        }
        if (m_providerFilter == QStringLiteral("codex") && !snap.isCodex()) {
            continue;
        }
        if (showClaude && !snap.isClaude()) {
            continue;
        }
        visibleSnapshots.push_back(snap);
    }

    m_filterBarWidget->setVisible(!m_isCollapsed);
    if (m_claudeAccounts) {
        m_claudeAccounts->setVisible(false);
    }
    m_scrollArea->setVisible(!m_isCollapsed);
    m_statusPillLabel->setVisible(true);
    m_signInBtn->setVisible(true);
    m_refreshBtn->setVisible(true);
    updateProviderFilterStyles(static_cast<int>(snapshots.size()), geminiCount, codexCount, claudeCount);

    if (!m_pendingSwitchEmail.isEmpty()) {
        const auto pendingIt = liveSessions.constFind(m_pendingSwitchEmail.trimmed().toLower());
        const bool targetSurfaceMatched = (pendingIt != liveSessions.constEnd()) &&
            (m_pendingSwitchSurface.isEmpty() ||
             pendingIt->surfaces.contains(m_pendingSwitchSurface) ||
             pendingIt->surface.compare(m_pendingSwitchSurface, Qt::CaseInsensitive) == 0);
        if (targetSurfaceMatched) {
            const QString resolvedSurfStr = !m_pendingSwitchSurface.isEmpty() ? m_pendingSwitchSurface : pendingIt->surface;
            QString confirmedSurfDisplay;
            if (resolvedSurfStr.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
                confirmedSurfDisplay = IdeLauncher::codexSurfaceDisplayName(
                    IdeLauncher::codexSurfaceFromSetting(resolvedSurfStr, CodexSurface::DesktopApp)
                );
            } else {
                const AntigravitySurface surf = IdeLauncher::surfaceFromSetting(resolvedSurfStr, m_preferredSurface);
                confirmedSurfDisplay = IdeLauncher::surfaceDisplayName(surf);
            }
            const QString confirmedLabel = m_pendingSwitchLabel.isEmpty() ? m_pendingSwitchEmail : m_pendingSwitchLabel;
            m_pendingSwitchEmail.clear();
            m_pendingSwitchLabel.clear();
            m_pendingSwitchSurface.clear();
            m_pendingSwitchDeadlineEpoch = 0;
            showActivityBanner(
                QStringLiteral("Switched! %1 is now live in %2.")
                    .arg(confirmedLabel, confirmedSurfDisplay),
                QStringLiteral("success"),
                4500
            );
        } else if (m_pendingSwitchDeadlineEpoch > 0 && nowSec > m_pendingSwitchDeadlineEpoch) {
            if (m_pendingSwitchSurface != QStringLiteral("vscode")) {
                showActivityBanner(QStringLiteral("Could not confirm the live Antigravity account. Check it in the client."),
                                   QStringLiteral("warning"), 8000);
            }
            m_pendingSwitchEmail.clear();
            m_pendingSwitchLabel.clear();
            m_pendingSwitchSurface.clear();
            m_pendingSwitchDeadlineEpoch = 0;
        }
    }

    if (m_switchBestBtn) {
        const bool showBest = (m_providerFilter == QStringLiteral("codex"))
            ? (codexCount >= 2)
            : (showClaude ? (claudeCount >= 2) : (geminiCount >= 2));
        m_switchBestBtn->setVisible(showBest);
        m_switchBestBtn->setToolTip(
            (m_providerFilter == QStringLiteral("codex"))
                ? QStringLiteral("Switch to the ChatGPT / Codex account with the most quota")
                : (showClaude
                    ? QStringLiteral("Open the Claude Code account with the most quota")
                    : QStringLiteral("Switch to the Gemini account with the most quota"))
        );
    }

    QStringList liveSummaryParts;
    const QString preferredSurfaceStr = IdeLauncher::surfaceToSetting(m_preferredSurface);

    if (visibleSnapshots.empty()) {
        const QString provider = m_providerFilter == QStringLiteral("codex") ? QStringLiteral("Codex") :
            m_providerFilter == QStringLiteral("gemini") ? QStringLiteral("Gemini") :
            showClaude ? QStringLiteral("Claude Code") : QString();
        m_emptyStateText->setText(provider.isEmpty()
            ? QStringLiteral("Use Add account to get started.")
            : QStringLiteral("No %1 accounts yet. Use Add account to get started.").arg(provider));
        m_emptyStateWidget->show();
        for (auto *card : m_cardWidgets) {
            m_cardsLayout->removeWidget(card);
            card->hide();
            card->deleteLater();
        }
        m_cardWidgets.clear();
    } else {
        const auto activeCodex = codexCount > 0 ? CodexUsageClient::readActiveAuth() : CodexAuthSnapshot{};
        const QString selectedClaudeKey = claudeCount > 0 ? ClaudeUsageClient::selectedProfileKey(*m_store) : QString();
        m_emptyStateWidget->hide();
        while (m_cardWidgets.size() < visibleSnapshots.size()) {
            auto *card = new ProfileCardWidget(m_cardsContainer);
            card->setTheme(m_themeId, m_chromaPhase);
            connect(card, &ProfileCardWidget::focusLiveProfileRequested, this, &TrayMonitorWindow::focusLiveProfile);
            connect(card, &ProfileCardWidget::switchProfileRequested, this, &TrayMonitorWindow::switchToProfile);
            connect(card, &ProfileCardWidget::copyEmailRequested, this, &TrayMonitorWindow::copyProfileEmail);
            connect(card, &ProfileCardWidget::saveAntigravityRequested, this, &TrayMonitorWindow::saveAntigravitySignIn);
            connect(card, &ProfileCardWidget::removeProfileRequested, this, &TrayMonitorWindow::removeProfile);
            m_cardWidgets.push_back(card);
            m_cardsLayout->addWidget(card);
        }
        while (m_cardWidgets.size() > visibleSnapshots.size()) {
            auto *card = m_cardWidgets.back();
            m_cardWidgets.pop_back();
            m_cardsLayout->removeWidget(card);
            card->hide();
            card->deleteLater();
        }

        for (size_t i = 0; i < visibleSnapshots.size(); ++i) {
            const auto &snap = visibleSnapshots[i];
            const auto liveIt = liveSessions.constFind(snap.accountEmail.toLower());
            const bool isLive = snap.isCodex()
                ? activeCodex.valid && snap.accountEmail == CodexParser::profileKey(activeCodex)
                : (snap.isClaude()
                    ? (!selectedClaudeKey.isEmpty() && snap.accountEmail.compare(selectedClaudeKey, Qt::CaseInsensitive) == 0)
                    : (liveIt != liveSessions.constEnd() || snap.syncState == QStringLiteral("active")));
            const QString liveSurface = (liveIt != liveSessions.constEnd()) ? liveIt->surface : QString();
            const QStringList liveSurfaces = (liveIt != liveSessions.constEnd()) ? liveIt->surfaces : QStringList{};
            m_cardWidgets[i]->updateSnapshot(snap, nextReset, isLive, liveSurface, preferredSurfaceStr, liveSurfaces);
            m_cardWidgets[i]->show();

            if (isLive) {
                const QString label = snap.label.trimmed().isEmpty()
                    ? snap.visibleEmail()
                    : snap.label.trimmed();
                QStringList shortSurfNames;
                for (const QString &surfStr : liveSurfaces) {
                    if (snap.isClaude() || surfStr.startsWith(QStringLiteral("claude_"), Qt::CaseInsensitive)) {
                        shortSurfNames.append(QStringLiteral("Claude"));
                    } else if (snap.isCodex() || surfStr.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
                        shortSurfNames.append(IdeLauncher::codexSurfaceShortName(
                            IdeLauncher::codexSurfaceFromSetting(surfStr, CodexSurface::DesktopApp)
                        ));
                    } else {
                        const AntigravitySurface surf = IdeLauncher::surfaceFromSetting(surfStr, m_preferredSurface);
                        shortSurfNames.append(IdeLauncher::surfaceShortName(surf));
                    }
                }
                if (shortSurfNames.isEmpty() && !liveSurface.isEmpty()) {
                    if (snap.isClaude() || liveSurface.startsWith(QStringLiteral("claude_"), Qt::CaseInsensitive)) {
                        shortSurfNames.append(QStringLiteral("Claude"));
                    } else if (snap.isCodex() || liveSurface.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
                        shortSurfNames.append(IdeLauncher::codexSurfaceShortName(
                            IdeLauncher::codexSurfaceFromSetting(liveSurface, CodexSurface::DesktopApp)
                        ));
                    } else {
                        const AntigravitySurface surf = IdeLauncher::surfaceFromSetting(liveSurface, m_preferredSurface);
                        shortSurfNames.append(IdeLauncher::surfaceShortName(surf));
                    }
                }
                if (!shortSurfNames.isEmpty()) {
                    liveSummaryParts.append(QStringLiteral("%1 (%2)").arg(label, shortSurfNames.join(QStringLiteral(", "))));
                } else {
                    liveSummaryParts.append(label);
                }
            }
        }
    }

    int readyCount = 0;
    double totalFraction = 0.0;
    const ProfileSnapshot *summaryProfile = nullptr;
    for (const auto &snap : snapshots) {
        if (!summaryProfile && (liveSessions.contains(snap.accountEmail.toLower()) || snap.syncState == QStringLiteral("active"))) {
            summaryProfile = &snap;
        }

        double worstGeminiFraction = 1.0;
        auto checkWindow = [&](const QuotaWindowSnapshot &w) {
            if (w.hasData && w.remainingFraction < worstGeminiFraction) {
                worstGeminiFraction = w.remainingFraction;
            }
        };
        checkWindow(snap.geminiFiveHour);
        checkWindow(snap.geminiWeekly);
        if (!snap.geminiFiveHour.hasData &&
            !snap.geminiWeekly.hasData &&
            snap.agHasData) {
            worstGeminiFraction = snap.lowestRemainingFraction;
        }

        const bool syncBlocked = snap.needsCodexSignIn() ||
            snap.syncState == QStringLiteral("sign_in_required") ||
            (!snap.agHasData && snap.syncState == QStringLiteral("sync_error"));
        const bool isAvailable = (!snap.agHasData || worstGeminiFraction > 0.0) && !syncBlocked;
        if (isAvailable) {
            readyCount++;
        }
        totalFraction += worstGeminiFraction;
    }

    int visibleReadyCount = 0;
    double visibleTotalFraction = 0.0;
    for (const auto &snap : visibleSnapshots) {
        double worstVisibleFraction = 1.0;
        if (snap.geminiFiveHour.hasData && snap.geminiFiveHour.remainingFraction < worstVisibleFraction) {
            worstVisibleFraction = snap.geminiFiveHour.remainingFraction;
        }
        if (snap.geminiWeekly.hasData && snap.geminiWeekly.remainingFraction < worstVisibleFraction) {
            worstVisibleFraction = snap.geminiWeekly.remainingFraction;
        }
        if (!snap.geminiFiveHour.hasData && !snap.geminiWeekly.hasData && snap.agHasData) {
            worstVisibleFraction = snap.lowestRemainingFraction;
        }
        const bool syncBlocked = snap.needsCodexSignIn() ||
            snap.syncState == QStringLiteral("sign_in_required") ||
            (!snap.agHasData && snap.syncState == QStringLiteral("sync_error"));
        if ((!snap.agHasData || worstVisibleFraction > 0.0) && !syncBlocked) {
            visibleReadyCount++;
        }
        visibleTotalFraction += worstVisibleFraction;
    }

    if (!summaryProfile && !snapshots.empty()) {
        summaryProfile = &snapshots.front();
    }

    const int total = static_cast<int>(snapshots.size());
    const double avgFraction = total > 0 ? (totalFraction / total) : 0.0;
    const int visibleTotal = static_cast<int>(visibleSnapshots.size());
    const double visibleAvgFraction = visibleTotal > 0 ? (visibleTotalFraction / visibleTotal) : 0.0;
    m_lastReadyCount = visibleReadyCount;
    m_lastTotalCount = visibleTotal;
    m_lastAvgFraction = visibleAvgFraction;

    if (summaryProfile && (summaryProfile->geminiFiveHour.hasData || summaryProfile->geminiWeekly.hasData)) {
        QString shortName = summaryProfile->label.trimmed().isEmpty()
            ? summaryProfile->visibleEmail()
            : summaryProfile->label.trimmed();
        if (shortName.length() > 11) {
            shortName = shortName.left(9) + QStringLiteral("..");
        }
        const QString fiveTxt = summaryProfile->geminiFiveHour.hasData
            ? QStringLiteral("%1%").arg(std::clamp(static_cast<int>(std::lround(summaryProfile->geminiFiveHour.remainingFraction * 100.0)), 0, 100))
            : QStringLiteral("--");
        const QString weekTxt = summaryProfile->geminiWeekly.hasData
            ? QStringLiteral("%1%").arg(std::clamp(static_cast<int>(std::lround(summaryProfile->geminiWeekly.remainingFraction * 100.0)), 0, 100))
            : QStringLiteral("--");
        m_collapsedSummaryText = QStringLiteral("%1 \u00B7 5h %2 \u00B7 7d %3").arg(shortName, fiveTxt, weekTxt);
    } else {
        m_collapsedSummaryText = QStringLiteral("Pool \u00B7 %1/%2 Ready").arg(readyCount).arg(total);
    }

    updateTrayIcon(readyCount, total, avgFraction);
    if (m_trayIcon) {
        if (!liveSummaryParts.isEmpty()) {
            m_trayIcon->setToolTip(
                QStringLiteral("%1 (%2/%3 ready) \u2014 %4")
                    .arg(appTitle)
                    .arg(readyCount)
                    .arg(total)
                    .arg(liveSummaryParts.join(QStringLiteral(", ")))
            );
        } else {
            m_trayIcon->setToolTip(
                QStringLiteral("%1 (%2/%3 ready)")
                    .arg(appTitle)
                    .arg(readyCount)
                    .arg(total)
            );
        }
    }

    updateHeaderSummary();
    updateStatusPillStyle(visibleReadyCount, visibleTotal, visibleAvgFraction);

    if (isVisible()) {
        position_near_tray();
    }
}

void TrayMonitorWindow::updateHeaderSummary()
{
    if (!m_titleLabel) {
        return;
    }

    if (m_isCollapsed) {
        m_titleLabel->setText(m_collapsedSummaryText.isEmpty()
            ? QStringLiteral("Pool \u00B7 %1/%2 Ready").arg(m_lastReadyCount).arg(m_lastTotalCount)
            : m_collapsedSummaryText);
    } else {
        m_titleLabel->setText(appTitle);
    }
    m_titleLabel->setStyleSheet(QStringLiteral("font-size: %1px; font-weight: 700; color: %2; border: none; background: transparent;")
        .arg(m_isCollapsed ? 11 : 17).arg(WidgetThemes::paletteForId(m_themeId).text()));
}

void TrayMonitorWindow::onTrayIconActivated(QSystemTrayIcon::ActivationReason reason)
{
    if (reason == QSystemTrayIcon::Trigger) {
        togglePopup();
    }
}

void TrayMonitorWindow::togglePopup()
{
    if (isVisible()) {
        hide();
    } else {
        showWidget();
    }
}

QPoint TrayMonitorWindow::calculateBottomRightPosition(const QRect &availableGeometry, int windowWidth, int windowHeight, int margin)
{
    const int targetX = availableGeometry.x() + availableGeometry.width() - windowWidth - margin;
    const int targetY = availableGeometry.y() + availableGeometry.height() - windowHeight - margin;
    return QPoint(targetX, targetY);
}

QPoint TrayMonitorWindow::snapToScreenEdges(const QPoint &desiredPos,
                                            const QSize &windowSize,
                                            const QRect &availableGeometry,
                                            int snapThreshold,
                                            int edgeMargin)
{
    const int minX = availableGeometry.x();
    const int maxX = std::max(minX, availableGeometry.x() + availableGeometry.width() - windowSize.width());
    const int minY = availableGeometry.y();
    const int maxY = std::max(minY, availableGeometry.y() + availableGeometry.height() - windowSize.height());

    int x = std::clamp(desiredPos.x(), minX, maxX);
    int y = std::clamp(desiredPos.y(), minY, maxY);

    if ((x - minX) <= snapThreshold) {
        x = std::min(maxX, minX + edgeMargin);
    } else if ((maxX - x) <= snapThreshold) {
        x = std::max(minX, maxX - edgeMargin);
    }

    if ((y - minY) <= snapThreshold) {
        y = std::min(maxY, minY + edgeMargin);
    } else if ((maxY - y) <= snapThreshold) {
        y = std::max(minY, maxY - edgeMargin);
    }

    return QPoint(x, y);
}

int TrayMonitorWindow::detectSnappedEdges(const QPoint &pos,
                                          const QSize &windowSize,
                                          const QRect &availableGeometry,
                                          int tolerance)
{
    int mask = 0;
    if (std::abs(pos.x() - availableGeometry.x()) <= tolerance) {
        mask |= 1;
    } else if (std::abs((availableGeometry.x() + availableGeometry.width()) - (pos.x() + windowSize.width())) <= tolerance) {
        mask |= 2;
    }

    if (std::abs(pos.y() - availableGeometry.y()) <= tolerance) {
        mask |= 4;
    } else if (std::abs((availableGeometry.y() + availableGeometry.height()) - (pos.y() + windowSize.height())) <= tolerance) {
        mask |= 8;
    }
    return mask;
}

QPoint TrayMonitorWindow::clampToAvailableScreen(const QPoint &desiredPos, const QSize &windowSize) const
{
    QScreen *screen = QGuiApplication::screenAt(desiredPos + QPoint(windowSize.width() / 2, windowSize.height() / 2));
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    if (!screen) {
        return desiredPos;
    }
    const QRect avail = screen->availableGeometry();
    const int maxX = std::max(avail.x(), avail.x() + avail.width() - windowSize.width());
    const int maxY = std::max(avail.y(), avail.y() + avail.height() - windowSize.height());
    const int clampedX = std::clamp(desiredPos.x(), avail.x(), maxX);
    const int clampedY = std::clamp(desiredPos.y(), avail.y(), maxY);
    return QPoint(clampedX, clampedY);
}

QPoint TrayMonitorWindow::snapPositionForScreen(const QPoint &desiredPos, const QSize &windowSize) const
{
    QScreen *screen = QGuiApplication::screenAt(desiredPos + QPoint(windowSize.width() / 2, windowSize.height() / 2));
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    if (!screen) {
        return desiredPos;
    }
    return snapToScreenEdges(desiredPos, windowSize, screen->availableGeometry(), 28, 6);
}

QPoint TrayMonitorWindow::applyStickyEdgesToPosition(const QPoint &basePos, const QSize &windowSize, const QRect &avail) const
{
    const int minX = avail.x();
    const int maxX = std::max(minX, avail.x() + avail.width() - windowSize.width());
    const int minY = avail.y();
    const int maxY = std::max(minY, avail.y() + avail.height() - windowSize.height());

    int x = std::clamp(basePos.x(), minX, maxX);
    int y = std::clamp(basePos.y(), minY, maxY);

    if (m_edgeSnapEnabled && m_snappedEdges != 0) {
        const int edgeMargin = 6;
        if (m_snappedEdges & 1) {
            x = std::min(maxX, minX + edgeMargin);
        } else if (m_snappedEdges & 2) {
            x = std::max(minX, maxX - edgeMargin);
        }
        if (m_snappedEdges & 4) {
            y = std::min(maxY, minY + edgeMargin);
        } else if (m_snappedEdges & 8) {
            y = std::max(minY, maxY - edgeMargin);
        }
    }

    return QPoint(x, y);
}

void TrayMonitorWindow::position_near_tray()
{
    if (m_positioning) {
        return;
    }
    m_positioning = true;
    const auto resetPositioning = qScopeGuard([this] { m_positioning = false; });

    QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen) {
        return;
    }
    const QRect avail = screen->availableGeometry();

    if (m_cardsContainer && m_cardsContainer->layout()) {
        m_cardsContainer->layout()->activate();
    }
    if (layout()) {
        layout()->activate();
    }

    int desiredHeight = layout()->sizeHint().height();
    if (!m_scrollArea->isHidden()) {
        desiredHeight += m_cardsContainer->sizeHint().height() - m_scrollArea->sizeHint().height() + 8;
    }

    const int targetHeight = qBound(36, desiredHeight, std::max(36, std::min(avail.height() - 24, 600)));
    if (targetHeight != height()) {
        resize(width(), targetHeight);
    }

    if (m_hasCustomPosition) {
        QScreen *targetScreen = QGuiApplication::screenAt(m_customPosition + QPoint(width() / 2, height() / 2));
        const QRect targetAvail = targetScreen ? targetScreen->availableGeometry() : avail;
        const QPoint settled = applyStickyEdgesToPosition(m_customPosition, size(), targetAvail);
        m_customPosition = settled;
        move(settled);
    } else {
        const QPoint pos = calculateBottomRightPosition(avail, width(), height(), 12);
        move(pos);
    }
}

void TrayMonitorWindow::positionAtBottomRight()
{
    position_near_tray();
}

void TrayMonitorWindow::showWidget()
{
    position_near_tray();
    show();
    raise();
    activateWindow();
}

void TrayMonitorWindow::updatePinButtonStyle()
{
    if (!m_pinBtn) {
        return;
    }
    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);
    const bool mono = palette.monochrome;
    if (m_isPinned) {
        m_pinBtn->setText(QStringLiteral("Pin"));
        m_pinBtn->setToolTip(QStringLiteral("Floating on top (click to auto-hide)"));
        if (mono) {
            m_pinBtn->setStyleSheet(QStringLiteral(
                "QPushButton#IconControl {"
                "  background-color: #F4F4F5;"
                "  border: 1px solid #FFFFFF;"
                "  color: #09090B;"
                "  border-radius: 5px;"
                "  padding: 0px;"
                "  font-size: 9px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#IconControl:hover { background-color: #FFFFFF; color: #09090B; }"
            ));
        } else {
            m_pinBtn->setStyleSheet(QStringLiteral(
                "QPushButton#IconControl {"
                "  background-color: #065F46;"
                "  border: 1px solid #10B981;"
                "  color: #D1FAE5;"
                "  border-radius: 5px;"
                "  padding: 0px;"
                "  font-size: 9px;"
                "  font-weight: 700;"
                "}"
                "QPushButton#IconControl:hover { background-color: #059669; color: #FFFFFF; }"
            ));
        }
    } else {
        m_pinBtn->setText(QStringLiteral("Pin"));
        m_pinBtn->setToolTip(QStringLiteral("Keep floating on top"));
        m_pinBtn->setStyleSheet(QStringLiteral(
            "QPushButton#IconControl {"
            "  background-color: %1;"
            "  border: 1px solid %2;"
            "  color: %3;"
            "  border-radius: 5px;"
            "  padding: 0px;"
            "  font-size: 9px;"
            "  font-weight: 700;"
            "}"
            "QPushButton#IconControl:hover { background-color: %4; border-color: %5; }"
        ).arg(
            palette.buttonBg,
            palette.buttonBorder,
            palette.mutedText(),
            palette.buttonHoverBg,
            palette.buttonHoverBorder
        ));
    }
}

void TrayMonitorWindow::updateStatusPillStyle(int readyCount, int totalCount, double avgFraction)
{
    if (!m_statusPillLabel) {
        return;
    }
    m_statusPillLabel->setText(QStringLiteral("%1/%2").arg(readyCount).arg(totalCount));
    const bool mono = WidgetThemes::paletteForId(m_themeId).monochrome;
    if (mono) {
        m_statusPillLabel->setStyleSheet(QStringLiteral(
            "font-weight: 700; font-size: 10px; padding: 1px 6px; min-height: 16px; border-radius: 8px; background-color: #27272A; color: #FAFAFA; border: 1px solid #52525B;"
        ));
        return;
    }
    if (totalCount > 0 && readyCount == totalCount && avgFraction > 0.5) {
        m_statusPillLabel->setStyleSheet(QStringLiteral(
            "font-weight: 700; font-size: 10px; padding: 1px 6px; min-height: 16px; border-radius: 8px; background-color: #065F46; color: #D1FAE5; border: none;"
        ));
    } else if (readyCount > 0 && avgFraction > 0.2) {
        m_statusPillLabel->setStyleSheet(QStringLiteral(
            "font-weight: 700; font-size: 10px; padding: 1px 6px; min-height: 16px; border-radius: 8px; background-color: #92400E; color: #FEF3C7; border: none;"
        ));
    } else {
        m_statusPillLabel->setStyleSheet(QStringLiteral(
            "font-weight: 700; font-size: 10px; padding: 1px 6px; min-height: 16px; border-radius: 8px; background-color: #991B1B; color: #FEE2E2; border: none;"
        ));
    }
}

void TrayMonitorWindow::setPinned(bool pinned)
{
    m_isPinned = pinned;
    updatePinButtonStyle();
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_pinned"), m_isPinned ? QStringLiteral("1") : QStringLiteral("0"));
    }
}

void TrayMonitorWindow::togglePinned()
{
    setPinned(!m_isPinned);
}

bool TrayMonitorWindow::isCollapsed() const
{
    return m_isCollapsed;
}

void TrayMonitorWindow::setCollapsed(bool collapsed)
{
    m_isCollapsed = collapsed;
    if (m_toolbarWidget) {
        m_toolbarWidget->setVisible(!m_isCollapsed);
    }
    if (m_filterBarWidget) {
        m_filterBarWidget->setVisible(!m_isCollapsed);
    }
    if (m_scrollArea) {
        m_scrollArea->setVisible(!m_isCollapsed);
    }
    if (m_claudeAccounts) {
        m_claudeAccounts->setVisible(false);
    }
    if (m_isCollapsed && m_activityBanner) {
        m_activityBanner->hide();
    }
    updateResetTrackers();
    if (m_collapseBtn) {
        m_collapseBtn->setText(m_isCollapsed ? QStringLiteral("+") : QStringLiteral("\u2212"));
        m_collapseBtn->setToolTip(m_isCollapsed ? QStringLiteral("Expand accounts") : QStringLiteral("Collapse to mini bar"));
    }
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_collapsed"), m_isCollapsed ? QStringLiteral("1") : QStringLiteral("0"));
    }
    updateHeaderSummary();
    position_near_tray();
}

void TrayMonitorWindow::toggleCollapsed()
{
    setCollapsed(!m_isCollapsed);
}

void TrayMonitorWindow::setFloatingPosition(const QPoint &pos)
{
    m_hasCustomPosition = true;
    m_customPosition = m_edgeSnapEnabled
        ? snapPositionForScreen(pos, size())
        : clampToAvailableScreen(pos, size());
    QScreen *screen = QGuiApplication::screenAt(m_customPosition + QPoint(width() / 2, height() / 2));
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    m_snappedEdges = (m_edgeSnapEnabled && screen)
        ? detectSnappedEdges(m_customPosition, size(), screen->availableGeometry(), 10)
        : 0;
    move(m_customPosition);
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_pos_x"), QString::number(m_customPosition.x()));
        m_store->set_setting(QStringLiteral("widget_pos_y"), QString::number(m_customPosition.y()));
        m_store->set_setting(QStringLiteral("widget_snap_edges"), QString::number(m_snappedEdges));
    }
}

void TrayMonitorWindow::resetFloatingPosition()
{
    m_hasCustomPosition = false;
    m_customPosition = QPoint();
    m_snappedEdges = 0;
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_pos_x"), QString());
        m_store->set_setting(QStringLiteral("widget_pos_y"), QString());
        m_store->set_setting(QStringLiteral("widget_snap_edges"), QString());
    }
    position_near_tray();
}

void TrayMonitorWindow::snapToCorner(Qt::Corner corner)
{
    QScreen *screen = QGuiApplication::screenAt(pos() + QPoint(width() / 2, height() / 2));
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    if (!screen) {
        return;
    }

    const QRect avail = screen->availableGeometry();
    const int margin = 6;
    const int leftX = avail.x() + margin;
    const int rightX = std::max(avail.x(), avail.x() + avail.width() - width() - margin);
    const int topY = avail.y() + margin;
    const int bottomY = std::max(avail.y(), avail.y() + avail.height() - height() - margin);

    QPoint target;
    int edges = 0;
    switch (corner) {
    case Qt::TopLeftCorner:
        target = QPoint(leftX, topY);
        edges = 1 | 4;
        break;
    case Qt::TopRightCorner:
        target = QPoint(rightX, topY);
        edges = 2 | 4;
        break;
    case Qt::BottomLeftCorner:
        target = QPoint(leftX, bottomY);
        edges = 1 | 8;
        break;
    case Qt::BottomRightCorner:
    default:
        target = QPoint(rightX, bottomY);
        edges = 2 | 8;
        break;
    }

    m_hasCustomPosition = true;
    m_customPosition = target;
    m_snappedEdges = edges;
    move(target);
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_pos_x"), QString::number(target.x()));
        m_store->set_setting(QStringLiteral("widget_pos_y"), QString::number(target.y()));
        m_store->set_setting(QStringLiteral("widget_snap_edges"), QString::number(m_snappedEdges));
    }
}

QString TrayMonitorWindow::themeId() const
{
    return m_themeId;
}

bool TrayMonitorWindow::isChromaThemeEnabled() const
{
    return WidgetThemes::paletteForId(m_themeId).animatedBorder;
}

void TrayMonitorWindow::setThemeId(const QString &themeId)
{
    m_themeId = WidgetThemes::normalizeId(themeId);
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_theme"), m_themeId);
    }
    applyWindowTheme();
}

void TrayMonitorWindow::setChromaTheme(bool enabled)
{
    setThemeId(enabled ? QStringLiteral("chroma") : QStringLiteral("slate"));
}

bool TrayMonitorWindow::isEdgeSnapEnabled() const
{
    return m_edgeSnapEnabled;
}

void TrayMonitorWindow::setEdgeSnapEnabled(bool enabled)
{
    m_edgeSnapEnabled = enabled;
    if (!m_edgeSnapEnabled) {
        m_snappedEdges = 0;
    }
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_edge_snap"), m_edgeSnapEnabled ? QStringLiteral("1") : QStringLiteral("0"));
        if (!m_edgeSnapEnabled) {
            m_store->set_setting(QStringLiteral("widget_snap_edges"), QString());
        }
    }
}

int TrayMonitorWindow::unfocusedOpacityPercent() const
{
    return m_unfocusedOpacityPercent;
}

void TrayMonitorWindow::setUnfocusedOpacityPercent(int percent)
{
    m_unfocusedOpacityPercent = std::clamp(percent, 25, 100);
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_unfocused_opacity"), QString::number(m_unfocusedOpacityPercent));
    }
    updateEffectiveOpacity();
}

double TrayMonitorWindow::effectiveTargetOpacity() const
{
    if (m_isHovered || m_isFocused || m_isDragging || QApplication::activePopupWidget() != nullptr) {
        return 1.0;
    }
    return static_cast<double>(std::clamp(m_unfocusedOpacityPercent, 25, 100)) / 100.0;
}

void TrayMonitorWindow::updateEffectiveOpacity()
{
    setWindowOpacity(effectiveTargetOpacity());
}

void TrayMonitorWindow::applyWindowTheme()
{
    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);

    setStyleSheet(QStringLiteral(
        "TrayMonitorWindow {"
        "  background: transparent;"
        "  border: none;"
        "}"
        "QScrollArea {"
        "  background: transparent;"
        "  border: none;"
        "}"
        "QScrollBar:vertical {"
        "  width: 5px;"
        "  background: transparent;"
        "  margin: 0px;"
        "}"
        "QScrollBar::handle:vertical {"
        "  background: %2;"
        "  border-radius: 2px;"
        "  min-height: 18px;"
        "}"
        "QScrollBar::handle:vertical:hover { background: %4; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QFrame#ResetTrackerPanel { background: %1; border: 1px solid %2; border-radius: 6px; }"
        "QFrame#ResetTrackerPanel QLabel { color: %6; font-size: 11px; border: none; }"
        "QLabel#ResetTrackerTitle { font-weight: 700; }"
        "QPushButton#HeaderAction {"
        "  background-color: %1;"
        "  border: 1px solid %2;"
        "  border-radius: 5px;"
        "  color: %6;"
        "  padding: 2px 6px;"
        "  min-height: 26px;"
        "  font-size: 12px;"
        "  font-weight: 600;"
        "}"
        "QPushButton#HeaderAction:hover { background-color: %3; border-color: %4; }"
        "%5"
        "QPushButton#PrimaryAction { min-height: 26px; font-size: 12px; }"
        "QPushButton#IconControl {"
        "  background-color: %1;"
        "  border: 1px solid %2;"
        "  border-radius: 5px;"
        "  color: %6;"
        "  padding: 0px;"
        "  font-size: 11px;"
        "  font-weight: 700;"
        "}"
        "QPushButton#IconControl:hover { background-color: %3; border-color: %4; }"
    ).arg(palette.buttonBg, palette.buttonBorder, palette.buttonHoverBg, palette.buttonHoverBorder,
          palette.primaryButtonCss, palette.text()));

    m_emptyStateWidget->setStyleSheet(QStringLiteral("background: %1; border: 1px dashed %2; border-radius: 7px;")
        .arg(palette.cardBg, palette.cardBorder));
    m_emptyStateText->setStyleSheet(QStringLiteral("font-size: 13px; color: %1; border: none; background: transparent;")
        .arg(palette.text()));
    m_claudeAccounts->setTheme(m_themeId);
    updateHeaderSummary();
    updateResetTrackers();

    if (m_switchBestBtn) {
        if (palette.monochrome) {
            m_switchBestBtn->setStyleSheet(QStringLiteral(
                "QPushButton {"
                "  background-color: #27272A;"
                "  border: 1px solid #71717A;"
                "  border-radius: 5px;"
                "  color: #FAFAFA;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "}"
                "QPushButton:hover { background-color: #3F3F46; border-color: #D4D4D8; }"
            ));
        } else {
            m_switchBestBtn->setStyleSheet(QStringLiteral(
                "QPushButton {"
                "  background-color: #1E3A8A;"
                "  border: 1px solid #3B82F6;"
                "  border-radius: 5px;"
                "  color: #EFF6FF;"
                "  font-size: 10px;"
                "  font-weight: 700;"
                "  padding: 2px 6px;"
                "  min-height: 22px;"
                "}"
                "QPushButton:hover { background-color: #1D4ED8; border-color: #60A5FA; }"
            ));
        }
    }

    updatePinButtonStyle();
    updateStatusPillStyle(m_lastReadyCount, m_lastTotalCount, m_lastAvgFraction);
    updateProviderFilterStyles();

    for (auto *card : m_cardWidgets) {
        if (card) {
            card->setTheme(m_themeId, m_chromaPhase);
        }
    }

    if (palette.animatedBorder && isVisible()) {
        if (!m_chromaTimer.isActive()) {
            m_chromaTimer.start();
        }
    } else {
        m_chromaTimer.stop();
    }
    update();
}

void TrayMonitorWindow::launchBestCli()
{
    if (!m_store) {
        return;
    }

    if (!ProfileSelector::selectOptimalProfile(m_store->load_snapshots())) {
        showWidget();
        showActivityBanner(QStringLiteral("No Gemini CLI account has a configured home folder and available quota."),
                           QStringLiteral("warning"), 5000);
        return;
    }

#ifdef Q_OS_WIN
    const auto filename = QStringLiteral("gemini-pool.exe");
#else
    const auto filename = QStringLiteral("gemini-pool");
#endif
    const auto cli = QDir(QCoreApplication::applicationDirPath()).filePath(filename);
    if (!QFileInfo(cli).isExecutable() || !IdeLauncher::launchAgentTerminal(cli, {})) {
        showWidget();
        showActivityBanner(QStringLiteral("Could not open the bundled Gemini CLI launcher in a terminal."),
                           QStringLiteral("warning"), 5000);
    }
}

void TrayMonitorWindow::showActivityBanner(const QString &text, const QString &kind, int timeoutMs)
{
    if (!m_activityBanner) {
        return;
    }

    if (WidgetThemes::paletteForId(m_themeId).monochrome) {
        m_activityBanner->setStyleSheet(QStringLiteral(
            "background-color: #18181B; border: 1px solid #52525B; border-radius: 6px; "
            "color: #F4F4F5; padding: 6px 8px; font-size: 11px; font-weight: 600;"
        ));
    } else if (kind == QStringLiteral("success")) {
        m_activityBanner->setStyleSheet(QStringLiteral(
            "background-color: #064E3B; border: 1px solid #10B981; border-radius: 6px; "
            "color: #D1FAE5; padding: 6px 8px; font-size: 11px; font-weight: 600;"
        ));
    } else if (kind == QStringLiteral("warning")) {
        m_activityBanner->setStyleSheet(QStringLiteral(
            "background-color: #78350F; border: 1px solid #F59E0B; border-radius: 6px; "
            "color: #FEF3C7; padding: 6px 8px; font-size: 11px;"
        ));
    } else if (kind == QStringLiteral("error")) {
        m_activityBanner->setStyleSheet(QStringLiteral(
            "background-color: #7F1D1D; border: 1px solid #EF4444; border-radius: 6px; "
            "color: #FEE2E2; padding: 6px 8px; font-size: 11px;"
        ));
    } else {
        m_activityBanner->setStyleSheet(QStringLiteral(
            "background-color: #1E293B; border: 1px solid #3B82F6; border-radius: 6px; "
            "color: #E2E8F0; padding: 6px 8px; font-size: 11px;"
        ));
    }

    if (m_isCollapsed) {
        return;
    }

    m_activityBanner->setText(text);
    m_activityBanner->show();
    if (isVisible()) {
        position_near_tray();
    }
    if (m_bannerHideTimer) {
        if (timeoutMs > 0) {
            m_bannerHideTimer->start(timeoutMs);
        } else {
            m_bannerHideTimer->stop();
        }
    }
}

void TrayMonitorWindow::updateProviderFilterStyles(int allCount, int geminiCount, int codexCount, int claudeCount)
{
    if (!m_filterAllBtn || !m_filterGeminiBtn || !m_filterCodexBtn) {
        return;
    }

    if (allCount >= 0) {
        m_filterAllBtn->setText(QStringLiteral("Overview"));
    }
    if (geminiCount >= 0) {
        m_filterGeminiBtn->setText(QStringLiteral("Gemini (%1)").arg(geminiCount));
    }
    if (codexCount >= 0) {
        m_filterCodexBtn->setText(QStringLiteral("Codex (%1)").arg(codexCount));
    }
    if (claudeCount >= 0 && m_filterClaudeBtn) {
        m_filterClaudeBtn->setText(QStringLiteral("Claude (%1)").arg(claudeCount));
    }

    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);
    const bool mono = palette.monochrome;

    auto styleBtn = [&](QPushButton *btn, bool selected) {
        if (!btn) {
            return;
        }
        if (selected) {
            if (mono) {
                btn->setStyleSheet(QStringLiteral(
                    "QPushButton { background-color: #F4F4F5; border: 1px solid #FFFFFF; border-radius: 5px; color: #09090B; font-size: 12px; font-weight: 700; padding: 2px 5px; }"
                ));
            } else {
                btn->setStyleSheet(QStringLiteral(
                    "QPushButton { background-color: #1D4ED8; border: 1px solid #3B82F6; border-radius: 5px; color: #FFFFFF; font-size: 12px; font-weight: 700; padding: 2px 5px; }"
                ));
            }
        } else {
            btn->setStyleSheet(QStringLiteral(
                "QPushButton { background-color: %1; border: 1px solid %2; border-radius: 5px; color: %3; font-size: 12px; font-weight: 600; padding: 2px 5px; }"
                "QPushButton:hover { background-color: %4; border-color: %5; }"
            ).arg(
                palette.buttonBg,
                palette.buttonBorder,
                palette.mutedText(),
                palette.buttonHoverBg,
                palette.buttonHoverBorder
            ));
        }
        btn->setCheckable(true);
        btn->setChecked(selected);
    };

    styleBtn(m_filterAllBtn, m_providerFilter == QStringLiteral("all"));
    styleBtn(m_filterGeminiBtn, m_providerFilter == QStringLiteral("gemini"));
    styleBtn(m_filterCodexBtn, m_providerFilter == QStringLiteral("codex"));
    styleBtn(m_filterClaudeBtn, m_providerFilter == QStringLiteral("claude"));
}

void TrayMonitorWindow::setProviderFilter(const QString &providerFilter)
{
    const QString norm = providerFilter.trimmed().toLower();
    if (norm == QStringLiteral("gemini") || norm == QStringLiteral("codex") || norm == QStringLiteral("claude")) {
        m_providerFilter = norm;
    } else {
        m_providerFilter = QStringLiteral("all");
    }
    if (m_store) {
        m_store->set_setting(QStringLiteral("widget_provider_filter"), m_providerFilter);
    }
    reloadQuotas();
    updateResetTrackers();
}

QString TrayMonitorWindow::providerFilter() const
{
    return m_providerFilter;
}

void TrayMonitorWindow::showSignInMenu()
{
    QMenu menu(this);
    menu.setStyleSheet(QStringLiteral(
        "QMenu {"
        "  background-color: #1E202E;"
        "  color: #E2E8F0;"
        "  border: 1px solid #334155;"
        "  border-radius: 6px;"
        "  padding: 4px;"
        "}"
        "QMenu::item {"
        "  padding: 6px 14px;"
        "  border-radius: 4px;"
        "  font-size: 11px;"
        "}"
        "QMenu::item:selected { background-color: #2D3043; }"
    ));

    if (m_providerFilter == QStringLiteral("all") || m_providerFilter == QStringLiteral("gemini")) {
        auto *geminiAct = menu.addAction(QStringLiteral("Gemini · Sign in"));
        connect(geminiAct, &QAction::triggered, this, &TrayMonitorWindow::startSignInNewAccount);
#ifdef Q_OS_WIN
        menu.addAction(QStringLiteral("Gemini · Save current Antigravity sign-in…"), this,
                       &TrayMonitorWindow::saveAntigravitySignIn)->setEnabled(!m_antigravity.busy());
#endif
    }
    if (m_providerFilter == QStringLiteral("all") || m_providerFilter == QStringLiteral("codex")) {
        auto *codexAct = menu.addAction(QStringLiteral("Codex · Sign in with ChatGPT"));
        connect(codexAct, &QAction::triggered, this, [this]() {
            startSignInCodexAccount();
        });
        auto *currentAct = menu.addAction(QStringLiteral("Codex · Use current sign-in"));
        connect(currentAct, &QAction::triggered, this, [this]() {
            importCodexLogin(QDir(DefaultPaths::defaultCodexHome()).filePath(QStringLiteral("auth.json")));
        });
        auto *importAct = menu.addAction(QStringLiteral("Codex · Import sign-in file…"));
        connect(importAct, &QAction::triggered, this, [this]() {
            const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Import Codex sign-in"),
                QString(), QStringLiteral("Codex sign-in (*.json)"));
            if (!path.isEmpty()) {
                importCodexLogin(path);
            }
        });
    }
    if (m_providerFilter == QStringLiteral("all") || m_providerFilter == QStringLiteral("claude")) {
        auto *claudeAddAct = menu.addAction(QStringLiteral("Claude Code · Sign in to another account…"));
        connect(claudeAddAct, &QAction::triggered, this, [this]() {
            if (m_claudeAccounts) {
                m_claudeAccounts->reloadAccounts();
                m_claudeAccounts->addAccount();
            }
        });
        auto *claudeCurrentAct = menu.addAction(QStringLiteral("Claude Code · Use current sign-in"));
        connect(claudeCurrentAct, &QAction::triggered, this, [this]() {
            if (m_claudeAccounts) {
                m_claudeAccounts->reloadAccounts();
                m_claudeAccounts->useCurrentLogin();
            }
        });
    }

    if (auto *anchorBtn = qobject_cast<QPushButton *>(sender())) {
        menu.exec(anchorBtn->mapToGlobal(QPoint(0, anchorBtn->height() + 2)));
        return;
    }
    if (m_signInBtn) {
        menu.exec(m_signInBtn->mapToGlobal(QPoint(0, m_signInBtn->height() + 2)));
        return;
    }
    menu.exec(QCursor::pos());
}

void TrayMonitorWindow::saveAntigravitySignIn()
{
    if (m_antigravity.busy()) {
        return;
    }
    QStringList addresses;
    const bool sharedIde = IdeLauncher::antigravityIdeSharesSignIn(IdeLauncher::findAntigravityIdeExecutable());
    const auto sessions = m_poller->liveSessions();
    for (const auto &session : sessions) {
        if (session.surfaceHostPids.value(QStringLiteral("app")) ||
            (sharedIde && session.surfaceHostPids.value(QStringLiteral("ide")))) {
            addresses.append(session.accountEmail);
        }
    }

    QWidget *parent = m_settingsDialog && m_settingsDialog->isVisible() ? static_cast<QWidget *>(m_settingsDialog) : this;
    QInputDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("Save current Antigravity sign-in"));
    dialog.setLabelText(QStringLiteral("Confirm the email shown in Antigravity App or IDE 2.6+.\n"
                                       "This saves or replaces its sign-in in Windows Credential Manager.\n"
                                       "Switching later can restart both clients and updates an initialized agy CLI."));
    dialog.setOkButtonText(QStringLiteral("Save"));
    dialog.setTextValue(addresses.size() == 1 ? addresses.first() : QString());
    if (dialog.exec() == QDialog::Accepted) {
        m_antigravity.saveCurrent(dialog.textValue());
    }
}

void TrayMonitorWindow::startSignInCodexAccount(const QString &hintLabel)
{
    if (m_codexSwitchThread) {
        showActivityBanner(QStringLiteral("A Codex account switch is in progress."), QStringLiteral("info"), 5000);
        return;
    }
    if (m_codexLogin) {
        showActivityBanner(QStringLiteral("A Codex sign-in is already open in your browser."), QStringLiteral("info"), 6000);
        return;
    }

    const QString root = DefaultPaths::codexProfilesRootDir();
    QDir().mkpath(root);
    auto directory = std::make_shared<QTemporaryDir>(QDir(root).filePath(QStringLiteral(".signin-XXXXXX")));
    if (!directory->isValid()) {
        showActivityBanner(QStringLiteral("Could not prepare a folder for Codex sign-in."), QStringLiteral("error"), 6000);
        return;
    }
    auto *process = new QProcess(this);
    if (!IdeLauncher::configureCodexLogin(*process, directory->path())) {
        delete process;
        showActivityBanner(QStringLiteral("Install Codex CLI to sign in through your browser."), QStringLiteral("error"), 6000);
        return;
    }
    m_codexLogin = process;
    const QString hintPart = hintLabel.trimmed().isEmpty()
        ? QString()
        : QStringLiteral(" for %1").arg(hintLabel.trimmed());
    showActivityBanner(QStringLiteral("Finish Codex sign-in%1 in your browser.").arg(hintPart), QStringLiteral("info"), 90000);
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_codexLogin = nullptr;
            process->deleteLater();
            showActivityBanner(QStringLiteral("Could not start Codex sign-in."), QStringLiteral("error"), 7000);
        }
    });
    connect(process, &QProcess::finished, this, [this, process, directory](int code, QProcess::ExitStatus status) {
        m_codexLogin = nullptr;
        process->deleteLater();
        if (status != QProcess::NormalExit || code != 0) {
            showActivityBanner(QStringLiteral("Codex sign-in ended before completing. You can try again."),
                               QStringLiteral("warning"), 7000);
            return;
        }
        const QString path = QDir(directory->path()).filePath(QStringLiteral("auth.json"));
        if (QFileInfo(path).isFile()) {
            directory->setAutoRemove(false);
        }
        completeCodexSignIn(path, 40);
    });
    QTimer::singleShot(300000, process, [process]() { process->kill(); });
    process->start();
}

bool TrayMonitorWindow::importCodexLogin(const QString &path, QWidget *dialogParent)
{
    QString error;
    if (!CodexUsageClient::importAuthFile(*m_store, path, error)) {
        if (dialogParent) {
            QMessageBox::warning(dialogParent, QStringLiteral("Codex sign-in"), error);
        } else {
            showActivityBanner(error, QStringLiteral("warning"), 8000);
        }
        return false;
    }
    codexLoginSaved();
    return true;
}

void TrayMonitorWindow::completeCodexSignIn(const QString &path, int retries)
{
    QString error;
    bool busy = false;
    if (CodexUsageClient::importAuthFile(*m_store, path, error, DefaultPaths::codexProfilesRootDir(), &busy)) {
        QFile::remove(path);
        QDir().rmdir(QFileInfo(path).absolutePath());
        codexLoginSaved();
    } else if (busy && retries > 0) {
        QTimer::singleShot(500, this, [this, path, retries] { completeCodexSignIn(path, retries - 1); });
    } else {
        showActivityBanner(error, QStringLiteral("warning"), 8000);
    }
}

void TrayMonitorWindow::codexLoginSaved()
{
    if (m_settingsDialog && m_settingsDialog->isVisible()) {
        m_settingsDialog->syncAccountRows();
    }
    setProviderFilter(QStringLiteral("codex"));
    if (m_poller) {
        m_poller->poll_now();
    }
    showActivityBanner(QStringLiteral("Codex sign-in saved."), QStringLiteral("success"), 7000);
}

void TrayMonitorWindow::startSignInNewAccount()
{
    if (!m_store) {
        return;
    }

    const QString surfName = IdeLauncher::surfaceDisplayName(m_preferredSurface);
    const SwitchResult res = IdeLauncher::openOrFocusSurface(m_preferredSurface);
    if (res.action == SwitchAction::Failed) {
        showActivityBanner(
            res.errorMessage.isEmpty() ? QStringLiteral("%1 was not found.").arg(surfName) : res.errorMessage,
            QStringLiteral("error"),
            6000
        );
        return;
    }

    showActivityBanner(
#ifdef Q_OS_WIN
        QStringLiteral("Sign in to %1. For one-click switching, choose Save current Antigravity sign-in under Add account.").arg(surfName),
#else
        QStringLiteral("Sign in with another Google account in %1.").arg(surfName),
#endif
        QStringLiteral("info"),
        90000
    );

    QTimer::singleShot(3000, this, [this]() {
        if (m_poller) {
            m_poller->poll_now();
        }
    });
}

void TrayMonitorWindow::rebuildAccountMenu(QMenu *menu, const QString &provider,
                                           const std::vector<ProfileSnapshot> &snapshots,
                                           const QHash<QString, LiveAccountSession> &liveSessions)
{
    menu->clear();

    const bool isCodex = provider == QStringLiteral("codex");
    const bool isClaude = provider == QStringLiteral("claude");
    auto matchesProvider = [&](const ProfileSnapshot &snap) {
        if (isCodex) {
            return snap.isCodex();
        }
        if (isClaude) {
            return snap.isClaude();
        }
        return snap.isGemini();
    };

    const auto accountCount = std::count_if(snapshots.cbegin(), snapshots.cend(), matchesProvider);
    if (accountCount == 0) {
        menu->addAction(QStringLiteral("No accounts added"))->setEnabled(false);
        return;
    }
    if (accountCount >= 2) {
        menu->addAction(QStringLiteral("Use best available account"), this, [this, provider]() {
            switchToBestProfileForProvider(provider);
        });
        menu->addSeparator();
    }

    const QString selectedClaudeKey = isClaude && m_store
        ? ClaudeUsageClient::selectedProfileKey(*m_store)
        : QString();

    for (const auto &snap : snapshots) {
        if (!matchesProvider(snap)) {
            continue;
        }

        QString itemText = snap.label.trimmed().isEmpty() ? snap.visibleEmail() : snap.label.trimmed();
        if (isCodex && snap.accountStructure == QStringLiteral("workspace") && !snap.displayEmail.isEmpty()) {
            itemText += QStringLiteral(" (%1)").arg(snap.displayEmail);
        }
        itemText.replace(u'&', QStringLiteral("&&"));
        const auto liveIt = liveSessions.constFind(snap.accountEmail.toLower());
        if (!isClaude && liveIt != liveSessions.constEnd()) {
            QStringList surfaces = liveIt->surfaces;
            if (surfaces.isEmpty() && !liveIt->surface.isEmpty()) {
                surfaces.append(liveIt->surface);
            }
            for (QString &surface : surfaces) {
                if (isCodex || surface.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
                    surface = IdeLauncher::codexSurfaceShortName(
                        IdeLauncher::codexSurfaceFromSetting(surface, CodexSurface::DesktopApp));
                } else {
                    surface = IdeLauncher::surfaceShortName(IdeLauncher::surfaceFromSetting(surface, m_preferredSurface));
                }
            }
            if (!surfaces.isEmpty()) {
                itemText += QStringLiteral(" [%1]").arg(surfaces.join(QStringLiteral(", ")));
            }
        }

        if (snap.geminiFiveHour.hasData || snap.geminiWeekly.hasData) {
            const auto quotaText = [](const QuotaWindowSnapshot &window) {
                const int percent = std::clamp(static_cast<int>(std::lround(window.remainingFraction * 100.0)), 0, 100);
                return window.hasData ? QStringLiteral("%1%").arg(percent) : QStringLiteral("\u2013");
            };
            itemText += QStringLiteral("  \u00B7  5h %1  \u00B7  7d %2")
                            .arg(quotaText(snap.geminiFiveHour), quotaText(snap.geminiWeekly));
        } else if (snap.agHasData) {
            const int percent = std::clamp(static_cast<int>(std::lround(snap.lowestRemainingFraction * 100.0)), 0, 100);
            itemText += QStringLiteral("  \u00B7  %1% left").arg(percent);
        } else {
            itemText += QStringLiteral("  \u00B7  Quota unavailable");
        }

        auto *action = menu->addAction(itemText, this, [this, email = snap.accountEmail]() {
            switchToProfile(email);
        });
        action->setCheckable(true);
        const bool isChecked = isClaude
            ? (!selectedClaudeKey.isEmpty() && snap.accountEmail.compare(selectedClaudeKey, Qt::CaseInsensitive) == 0)
            : (liveIt != liveSessions.constEnd() || snap.syncState == QStringLiteral("active"));
        action->setChecked(isChecked);
    }
}

void TrayMonitorWindow::focusLiveProfile(const QString &accountEmail, const QString &surfaceStr)
{
    QString displayLabel = accountEmail;
    std::optional<ProfileSnapshot> targetSnap;
    if (m_store && !accountEmail.isEmpty()) {
        const auto snapshots = m_store->load_snapshots();
        for (const auto &snap : snapshots) {
            if (snap.accountEmail.compare(accountEmail, Qt::CaseInsensitive) == 0) {
                targetSnap = snap;
                if (!snap.label.trimmed().isEmpty()) {
                    displayLabel = snap.label.trimmed();
                } else {
                    displayLabel = snap.visibleEmail();
                }
                break;
            }
        }
    }
    if (displayLabel.isEmpty()) {
        displayLabel = QStringLiteral("profile");
    }

    if (targetSnap && targetSnap->isClaude()) {
        switchToProfile(accountEmail, QStringLiteral("claude_open"));
        return;
    }

    const auto liveSession = m_poller ? m_poller->liveSessionForEmail(accountEmail) : std::nullopt;
    if ((targetSnap && targetSnap->isCodex()) || surfaceStr.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
        const QString effectiveSurfStr = !surfaceStr.trimmed().isEmpty()
            ? surfaceStr.trimmed()
            : (liveSession.has_value() && !liveSession->surface.isEmpty() ? liveSession->surface : QStringLiteral("codex_app"));
        const CodexSurface codexSurf = IdeLauncher::codexSurfaceFromSetting(effectiveSurfStr, CodexSurface::DesktopApp);
        const QString surfKey = IdeLauncher::codexSurfaceToSetting(codexSurf);
        const uint32_t hostPid = liveSession.has_value()
            ? liveSession->surfaceHostPids.value(surfKey, liveSession->hostPid)
            : 0;
        const QString homeDir = targetSnap ? targetSnap->agUserDir : QString();
        const SwitchResult res = IdeLauncher::openOrFocusCodexSurface(codexSurf, hostPid, homeDir);
        const QString surfName = IdeLauncher::codexSurfaceDisplayName(codexSurf);

        if (res.action == SwitchAction::Failed) {
            showActivityBanner(
                res.errorMessage.isEmpty() ? QStringLiteral("Failed to open %1.").arg(surfName) : res.errorMessage,
                QStringLiteral("error"),
                6000
            );
            return;
        }
        if (res.action == SwitchAction::FocusedExisting) {
            showActivityBanner(QStringLiteral("Focused %1 (%2).").arg(surfName, displayLabel), QStringLiteral("success"), 3500);
        } else {
            showActivityBanner(QStringLiteral("Opened %1 (%2).").arg(surfName, displayLabel), QStringLiteral("info"), 4500);
        }
        return;
    }

    AntigravitySurface surface = m_preferredSurface;
    if (!surfaceStr.trimmed().isEmpty()) {
        surface = IdeLauncher::surfaceFromSetting(surfaceStr, m_preferredSurface);
    } else if (liveSession.has_value() && !liveSession->surface.isEmpty()) {
        surface = IdeLauncher::surfaceFromSetting(liveSession->surface, m_preferredSurface);
    }

    const QString surfaceKey = IdeLauncher::surfaceToSetting(surface);
    const uint32_t hostPid = liveSession.has_value()
        ? liveSession->surfaceHostPids.value(surfaceKey, liveSession->hostPid)
        : 0;
    const SwitchResult res = IdeLauncher::openOrFocusSurface(surface, hostPid);
    const QString surfName = IdeLauncher::surfaceDisplayName(surface);

    if (res.action == SwitchAction::Failed) {
        showActivityBanner(
            res.errorMessage.isEmpty() ? QStringLiteral("Failed to open %1.").arg(surfName) : res.errorMessage,
            QStringLiteral("error"),
            6000
        );
        return;
    }

    if (res.action == SwitchAction::FocusedExisting) {
        showActivityBanner(QStringLiteral("Focused %1 for %2.").arg(surfName, displayLabel), QStringLiteral("success"), 3500);
    } else {
        showActivityBanner(QStringLiteral("Opened %1.").arg(surfName), QStringLiteral("info"), 4500);
    }
}

void TrayMonitorWindow::switchToProfile(const QString &accountEmail, const QString &surfaceStr)
{
    switchProfile(accountEmail, surfaceStr, true);
}

void TrayMonitorWindow::switchProfile(const QString &accountEmail, const QString &surfaceStr, bool manual)
{
    QString displayLabel = accountEmail;
    std::optional<ProfileSnapshot> targetSnap;
    if (m_store && !accountEmail.isEmpty()) {
        const auto snapshots = m_store->load_snapshots();
        for (const auto &snap : snapshots) {
            if (snap.accountEmail.compare(accountEmail, Qt::CaseInsensitive) == 0) {
                targetSnap = snap;
                if (!snap.label.trimmed().isEmpty()) {
                    displayLabel = snap.label.trimmed();
                } else {
                    displayLabel = snap.visibleEmail();
                }
                break;
            }
        }
    }
    if (displayLabel.isEmpty()) {
        displayLabel = QStringLiteral("profile");
    }

    if (!targetSnap) {
        showActivityBanner(QStringLiteral("This account is no longer available."), QStringLiteral("warning"), 5000);
        return;
    }
    if (targetSnap->isClaude()) {
        if (surfaceStr.trimmed().compare(QStringLiteral("claude_add"), Qt::CaseInsensitive) == 0) {
            if (m_claudeAccounts) {
                m_claudeAccounts->reloadAccounts();
                m_claudeAccounts->addAccount();
            }
            return;
        }
        const bool signIn = surfaceStr.trimmed().compare(QStringLiteral("claude_signin"), Qt::CaseInsensitive) == 0 ||
                            targetSnap->syncState == QStringLiteral("sign_in_required");
        const QString claudeExe = IdeLauncher::findClaudeCliExecutable();
        if (claudeExe.isEmpty()) {
            showActivityBanner(QStringLiteral("Install Claude Code to open this account."), QStringLiteral("error"), 6000);
            return;
        }
        const QStringList args = signIn
            ? QStringList{QStringLiteral("auth"), QStringLiteral("login")}
            : QStringList{};
        if (targetSnap->agUserDir.isEmpty() ||
            !IdeLauncher::launchAgentTerminal(claudeExe, args, QStringLiteral("CLAUDE_CONFIG_DIR"), targetSnap->agUserDir)) {
            showActivityBanner(QStringLiteral("Could not open Claude Code. Check that Claude Code and a terminal are installed."),
                               QStringLiteral("error"), 6000);
            return;
        }
        if (signIn) {
            showActivityBanner(QStringLiteral("Finish signing in to Claude Code for %1 in the terminal, then click Refresh.")
                                   .arg(displayLabel), QStringLiteral("info"), 12000);
        } else {
            ClaudeUsageClient::setSelectedAccount(*m_store, targetSnap->accountEmail);
            if (m_settingsDialog && m_settingsDialog->isVisible()) {
                m_settingsDialog->syncAccountRows();
            }
            reloadQuotas();
            showActivityBanner(QStringLiteral("Opened Claude Code for %1.").arg(displayLabel), QStringLiteral("success"), 4500);
        }
        return;
    }
    if (targetSnap->isCodex()) {
        if (m_codexSwitchThread) {
            showActivityBanner(QStringLiteral("A Codex account switch is in progress."), QStringLiteral("info"), 5000);
            return;
        }
        if (surfaceStr.trimmed().compare(QStringLiteral("codex_signin"), Qt::CaseInsensitive) == 0 ||
            targetSnap->needsCodexSignIn()) {
            if (manual) {
                startSignInCodexAccount(displayLabel);
            }
            return;
        }

        const auto surface = IdeLauncher::codexSurfaceFromSetting(surfaceStr);
        const bool restart = manual ? m_quotaPreferences.restartCodexDesktop : m_quotaPreferences.restartOnAutoSwitch;
        if (restart && surface == CodexSurface::DesktopApp && !m_codexLogin) {
            struct Outcome {
                bool switched{false};
                bool restart{false};
                QString error;
            };
            const auto outcome = std::make_shared<Outcome>();
            const auto folder = targetSnap->agUserDir;
            const auto profileKey = targetSnap->accountEmail;
            const bool force = manual && m_quotaPreferences.forceRestartCodexDesktop;
            auto *worker = QThread::create([outcome, folder, profileKey, force] {
                outcome->switched = CodexUsageClient::switchActiveCodexProfile(
                    folder, profileKey, outcome->error, DefaultPaths::codexProfilesRootDir(), [outcome, force](QString &error) {
                        const auto closed = IdeLauncher::closeCodexDesktop(error, force);
                        outcome->restart = closed.value_or(false);
                        if (QThread::currentThread()->isInterruptionRequested()) {
                            error = QStringLiteral("The Codex account switch was cancelled.");
                            return false;
                        }
                        return closed.has_value();
                    });
            });
            m_codexSwitchThread = worker;
            if (m_codexReset) {
                m_codexReset->cancel();
            }
            worker->setParent(this);
            connect(worker, &QThread::finished, this, [this, outcome, displayLabel, surfaceStr] {
                m_codexSwitchThread = nullptr;
                if (outcome->switched) {
                    finishCodexSwitch(displayLabel, surfaceStr, outcome->restart);
                    return;
                }
                if (outcome->restart) {
                    IdeLauncher::openOrFocusCodexSurface(CodexSurface::DesktopApp, 0, DefaultPaths::defaultCodexHome());
                }
                showActivityBanner(outcome->error, QStringLiteral("warning"), 8000);
            });
            connect(worker, &QThread::finished, worker, &QObject::deleteLater);
            showActivityBanner(QStringLiteral("Switching Codex to %1…").arg(displayLabel), QStringLiteral("info"), 8000);
            worker->start();
            return;
        }
        QString switchErr;
        if (!CodexUsageClient::switchActiveCodexProfile(targetSnap->agUserDir, targetSnap->accountEmail, switchErr)) {
            showActivityBanner(
                switchErr.isEmpty() ? QStringLiteral("Could not switch Codex profile.") : switchErr,
                QStringLiteral("warning"),
                6000
            );
            return;
        }

        finishCodexSwitch(displayLabel, surfaceStr, false);
        return;
    }

    if (m_antigravity.busy()) {
        showActivityBanner(QStringLiteral("An Antigravity account operation is in progress."), QStringLiteral("info"), 5000);
        return;
    }
    const auto liveSession = m_poller ? m_poller->liveSessionForEmail(accountEmail) : std::nullopt;
    if (liveSession.has_value()) {
        const QString prefKey = IdeLauncher::surfaceToSetting(m_preferredSurface);
        if (surfaceStr.trimmed().isEmpty()) {
            const QString focusKey = liveSession->surfaces.contains(prefKey) ? prefKey : liveSession->surface;
            focusLiveProfile(accountEmail, focusKey);
            return;
        }
        const QString reqKey = IdeLauncher::surfaceToSetting(
            IdeLauncher::surfaceFromSetting(surfaceStr, m_preferredSurface)
        );
        if (liveSession->surfaces.contains(reqKey) ||
            (!liveSession->surface.isEmpty() && reqKey.compare(liveSession->surface, Qt::CaseInsensitive) == 0)) {
            focusLiveProfile(accountEmail, reqKey);
            return;
        }
    }

    const AntigravitySurface targetSurface = surfaceStr.trimmed().isEmpty()
        ? m_preferredSurface
        : IdeLauncher::surfaceFromSetting(surfaceStr, m_preferredSurface);
    m_preferredSurface = targetSurface;
    if (m_store) {
        m_store->set_setting(QStringLiteral("preferred_surface"), IdeLauncher::surfaceToSetting(targetSurface));
    }

    m_pendingSwitchEmail.clear();
#ifdef Q_OS_WIN
    if (manual && targetSnap->hasAntigravitySignIn()) {
        AntigravitySurface switchSurface = targetSurface;
        const bool ideShares = IdeLauncher::antigravityIdeSharesSignIn(IdeLauncher::findAntigravityIdeExecutable());
        if (switchSurface == AntigravitySurface::Ide && !ideShares && !IdeLauncher::findAntigravityAppExecutable().isEmpty()) {
            switchSurface = AntigravitySurface::App;
            m_preferredSurface = switchSurface;
            if (m_store) {
                m_store->set_setting(QStringLiteral("preferred_surface"), IdeLauncher::surfaceToSetting(switchSurface));
            }
        }
        if (switchSurface == AntigravitySurface::App ||
            (switchSurface == AntigravitySurface::Ide && ideShares)) {
            QString liveDesktopEmail;
            bool ambiguousDesktop = false;
            if (m_poller) {
                for (const auto &sess : m_poller->liveSessions()) {
                    if (sess.surfaceHostPids.value(QStringLiteral("app")) > 0 ||
                        sess.surfaceHostPids.value(QStringLiteral("ide")) > 0) {
                        if (liveDesktopEmail.isEmpty()) {
                            liveDesktopEmail = sess.accountEmail;
                        } else if (liveDesktopEmail.compare(sess.accountEmail, Qt::CaseInsensitive) != 0) {
                            ambiguousDesktop = true;
                        }
                    }
                }
            }
            showActivityBanner(QStringLiteral("Switching Antigravity to %1…").arg(displayLabel), QStringLiteral("info"), 15000);
            m_antigravity.switchAccount(accountEmail, switchSurface, ambiguousDesktop ? QString() : liveDesktopEmail);
            return;
        }
    }
#endif

    if (!accountEmail.isEmpty()) {
        if (auto *clipboard = QGuiApplication::clipboard()) {
            clipboard->setText(accountEmail);
        }
    }

    const QString surfName = IdeLauncher::surfaceDisplayName(targetSurface);
    const SwitchResult res = IdeLauncher::openOrFocusSurface(targetSurface);
    if (res.action == SwitchAction::Failed) {
        const QString errBase = res.errorMessage.isEmpty()
            ? QStringLiteral("Could not open %1.").arg(surfName)
            : res.errorMessage;
        showActivityBanner(
            QStringLiteral("%1 Email %2 was copied to your clipboard.").arg(errBase, accountEmail),
            QStringLiteral("error"),
            6000
        );
        reloadQuotas();
        return;
    }

    m_pendingSwitchEmail = accountEmail;
    m_pendingSwitchLabel = displayLabel;
    m_pendingSwitchSurface = IdeLauncher::surfaceToSetting(targetSurface);
    m_pendingSwitchDeadlineEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch() + 120;

    if (res.action == SwitchAction::FocusedExisting) {
        showActivityBanner(
            QStringLiteral("Copied %1 \u2014 sign out and switch accounts in %2.").arg(accountEmail, surfName),
            QStringLiteral("info"),
            15000
        );
    } else {
        showActivityBanner(
            QStringLiteral("Opened %2 and copied %1 \u2014 sign in through its account menu.").arg(accountEmail, surfName),
            QStringLiteral("info"),
            15000
        );
    }

    reloadQuotas();

    QTimer::singleShot(2000, this, [this]() {
        if (m_poller) {
            m_poller->poll_now();
        }
    });
}

void TrayMonitorWindow::switchToBestProfile()
{
    const QString provider = (m_providerFilter == QStringLiteral("codex") || m_providerFilter == QStringLiteral("claude"))
        ? m_providerFilter
        : QStringLiteral("gemini");
    switchToBestProfileForProvider(provider);
}

void TrayMonitorWindow::switchToBestProfileForProvider(const QString &provider)
{
    if (!m_store) {
        return;
    }

    const auto snapshots = m_store->load_snapshots();
    const auto liveSessions = m_poller ? m_poller->liveSessions() : QHash<QString, LiveAccountSession>{};
    const bool isCodex = provider == QStringLiteral("codex");
    const bool isClaude = provider == QStringLiteral("claude");

    QString currentLiveEmail;
    if (isClaude) {
        currentLiveEmail = ClaudeUsageClient::selectedProfileKey(*m_store);
    } else {
        for (const auto &snap : snapshots) {
            if ((isCodex ? snap.isCodex() : snap.isGemini()) &&
                (liveSessions.contains(snap.accountEmail.toLower()) || snap.syncState == QStringLiteral("active"))) {
                currentLiveEmail = snap.accountEmail;
                break;
            }
        }
    }

    const auto best = IdeLauncher::selectBestIdeProfile(snapshots, currentLiveEmail, provider);
    if (!best.has_value()) {
        showActivityBanner(isCodex ? QStringLiteral("No signed-in Codex account has quota available.")
                                   : (isClaude ? QStringLiteral("No signed-in Claude Code account has quota available.")
                                               : QStringLiteral("All profiles are currently on cooldown.")),
                           QStringLiteral("warning"), 4000);
        return;
    }

    switchToProfile(best->accountEmail, QString());
}

void TrayMonitorWindow::finishCodexSwitch(const QString &label, const QString &surface, bool restartDesktop)
{
    m_lastCodexSwitch.start();
    const bool setDefault = surface.isEmpty() || surface == QStringLiteral("codex_default");
    if (setDefault && !restartDesktop) {
        showActivityBanner(QStringLiteral("%1 is the default Codex account. Restart any open Codex sessions to apply it.")
                               .arg(label), QStringLiteral("success"), 8000);
    } else {
        const auto codexSurface = IdeLauncher::codexSurfaceFromSetting(surface);
        const auto result = IdeLauncher::openOrFocusCodexSurface(codexSurface, 0, DefaultPaths::defaultCodexHome());
        const auto name = IdeLauncher::codexSurfaceDisplayName(codexSurface);
        if (result.action == SwitchAction::Failed) {
            showActivityBanner(QStringLiteral("%1 is the default Codex account. %2").arg(label, result.errorMessage),
                               QStringLiteral("warning"), 6000);
        } else if (result.action == SwitchAction::LaunchedNew && (restartDesktop || codexSurface == CodexSurface::Cli)) {
            showActivityBanner(QStringLiteral("Switched active Codex profile to %1 and opened %2.").arg(label, name),
                               QStringLiteral("success"), 5000);
        } else {
            showActivityBanner(QStringLiteral("%1 is the default Codex account. Restart %2 if it was already open.")
                                   .arg(label, name), QStringLiteral("info"), 8000);
        }
    }
    if (m_poller) {
        m_poller->poll_now();
    }
    reloadQuotas();
}

void TrayMonitorWindow::maybeSwitchCodex()
{
    if (!m_quotaPreferences.autoSwitchCodex || m_codexLogin || m_codexSwitchThread) {
        return;
    }
    if (m_lastCodexSwitch.isValid() && m_lastCodexSwitch.elapsed() < m_quotaPreferences.refreshSeconds * 1000) {
        return;
    }
    const auto active = CodexUsageClient::readActiveAuth();
    if (!active.valid) {
        return;
    }
    if (const auto best = CodexUsageClient::selectAutoSwitchProfile(
            m_store->load_snapshots(), CodexParser::profileKey(active), m_quotaPreferences)) {
        switchProfile(best->accountEmail, QStringLiteral("codex_default"), false);
    }
}

void TrayMonitorWindow::copyProfileEmail(const QString &accountEmail)
{
    if (accountEmail.trimmed().isEmpty()) {
        return;
    }
    QString toCopy = accountEmail.trimmed();
    if (m_store) {
        const auto rec = m_store->get_profile(accountEmail);
        if (rec.has_value() && !rec->displayEmail.trimmed().isEmpty()) {
            toCopy = rec->displayEmail.trimmed();
        }
    }
    if (auto *clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(toCopy);
    }
    showActivityBanner(QStringLiteral("Copied %1 to clipboard.").arg(toCopy), QStringLiteral("info"), 3000);
}

void TrayMonitorWindow::removeProfile(const QString &accountEmail)
{
    if (!m_store || accountEmail.trimmed().isEmpty()) {
        return;
    }

    QString removedLabel = accountEmail.trimmed();
    bool isCodex = accountEmail.trimmed().startsWith(QStringLiteral("codex:"), Qt::CaseInsensitive);
    bool isClaude = accountEmail.trimmed().startsWith(QStringLiteral("claude:"), Qt::CaseInsensitive);
    QString aid;

    const auto existing = m_store->get_profile(accountEmail);
    if (existing.has_value()) {
        if (!existing->label.trimmed().isEmpty()) {
            removedLabel = existing->label.trimmed();
        }
        isCodex = isCodex || (existing->provider.trimmed().compare(QStringLiteral("codex"), Qt::CaseInsensitive) == 0);
        isClaude = isClaude || (existing->provider.trimmed().compare(QStringLiteral("claude"), Qt::CaseInsensitive) == 0);
        aid = existing->providerAccountId;
    }

    const bool removed = isCodex
        ? m_store->dismiss_codex_account(accountEmail, aid) && m_store->delete_profile(accountEmail)
        : (isClaude
            ? ClaudeUsageClient::removeAccount(*m_store, accountEmail)
            : (!m_antigravity.busy() && AntigravitySwitcher::removeProfile(*m_store, accountEmail)));
    if (!removed) {
        showActivityBanner(QStringLiteral("Could not remove this account."), QStringLiteral("error"), 5000);
        return;
    }
    if (isCodex) {
        CodexUsageClient::removeCachedProfileDir(accountEmail);
    }
    if (isClaude && m_claudeAccounts) {
        m_claudeAccounts->reloadAccounts();
    }
    if (m_settingsDialog && m_settingsDialog->isVisible()) {
        m_settingsDialog->syncAccountRows();
    }
    reloadQuotas();
    showActivityBanner(QStringLiteral("Removed %1.").arg(removedLabel), QStringLiteral("info"), 3500);
}

void TrayMonitorWindow::openSettings()
{
    if (m_settingsDialog && m_settingsDialog->isVisible()) {
        m_settingsDialog->raise();
        m_settingsDialog->activateWindow();
        return;
    }
    if (!m_settingsDialog) {
        m_settingsDialog = new ProfileSettingsDialog(m_store, this);
        connect(m_settingsDialog, &ProfileSettingsDialog::profilesUpdated, this, [this]() {
            m_lastWarnedSshHost.clear();
            if (m_store) {
                m_quotaPreferences = QuotaPreferences::load(*m_store);
                if (m_codexReset && !m_quotaPreferences.autoResetCodex) {
                    m_codexReset->cancel();
                }
                if (m_resetTracker) {
                    m_resetTracker->configure(ResetTrackers::load(*m_store), m_quotaPreferences.refreshSeconds);
                }
                QString preferredSurface;
                m_store->get_setting(QStringLiteral("preferred_surface"), preferredSurface);
                m_preferredSurface = resolveInstalledSurface(preferredSurface);
                QString themeVal;
                if (m_store->get_setting(QStringLiteral("widget_theme"), themeVal)) {
                    setThemeId(themeVal);
                }
                QString snapVal;
                if (m_store->get_setting(QStringLiteral("widget_edge_snap"), snapVal)) {
                    setEdgeSnapEnabled(snapVal != QStringLiteral("0"));
                }
                QString opVal;
                if (m_store->get_setting(QStringLiteral("widget_unfocused_opacity"), opVal)) {
                    bool okOp = false;
                    const int pct = opVal.toInt(&okOp);
                    if (okOp) {
                        setUnfocusedOpacityPercent(pct);
                    }
                }
                QString value;
                if (m_store->get_setting(QStringLiteral("widget_pinned"), value)) {
                    setPinned(value == QStringLiteral("1"));
                }
                if (m_store->get_setting(QStringLiteral("widget_collapsed"), value)) {
                    setCollapsed(value == QStringLiteral("1"));
                }
                if (m_store->get_setting(QStringLiteral("widget_provider_filter"), value) && value != m_providerFilter) {
                    setProviderFilter(value);
                }
            }
            if (m_poller) {
                m_poller->poll_now();
            }
            reloadQuotas();
        });
        connect(m_settingsDialog, &ProfileSettingsDialog::saveAntigravityRequested, this, &TrayMonitorWindow::saveAntigravitySignIn);
        connect(m_settingsDialog, &ProfileSettingsDialog::signInNewAccountRequested, this, &TrayMonitorWindow::startSignInNewAccount);
        connect(m_settingsDialog, &ProfileSettingsDialog::codexSignInRequested, this, [this]() {
            startSignInCodexAccount();
        });
        connect(m_settingsDialog, &ProfileSettingsDialog::codexImportRequested, this, [this](const QString &path) {
            importCodexLogin(path, m_settingsDialog);
        });
        connect(m_settingsDialog, &ProfileSettingsDialog::accountsDiscovered, this, &TrayMonitorWindow::reloadQuotas);
        auto *settingsClaude = m_settingsDialog->claudeAccounts();
        connect(settingsClaude, &ClaudeAccountsWidget::accountsChanged, this, [this]() {
            if (m_claudeAccounts) {
                m_claudeAccounts->reloadAccounts();
            }
            if (m_poller) {
                m_poller->poll_now();
            }
            reloadQuotas();
        });
        connect(m_claudeAccounts, &ClaudeAccountsWidget::accountsChanged, settingsClaude, &ClaudeAccountsWidget::reloadAccounts);
        connect(m_settingsDialog, &ProfileSettingsDialog::dashboardPositionRequested, this, &TrayMonitorWindow::snapToCorner);
        connect(m_settingsDialog, &ProfileSettingsDialog::resetDashboardPositionRequested, this, &TrayMonitorWindow::resetFloatingPosition);
        connect(m_settingsDialog, &ProfileSettingsDialog::checkRemoteSshRequested,
                m_poller.get(), &AntigravityPoller::poll_remote_ssh_now);
    } else {
        m_settingsDialog->reloadFromStore();
    }

    if (m_poller) {
        m_settingsDialog->setRemoteSshStatuses(m_poller->remoteSshStatuses());
    }
    m_settingsDialog->show();
    m_settingsDialog->raise();
    m_settingsDialog->activateWindow();
}

void TrayMonitorWindow::onRemoteSshStatusChanged()
{
    if (!m_poller) {
        return;
    }

    const auto statuses = m_poller->remoteSshStatuses();
    if (m_settingsDialog && m_settingsDialog->isVisible()) {
        m_settingsDialog->setRemoteSshStatuses(statuses);
    }
    QString warnHost;
    for (const auto &st : statuses) {
        if (st.authRequired) {
            warnHost = st.host;
            break;
        }
    }

    if (!warnHost.isEmpty()) {
        if (m_lastWarnedSshHost != warnHost) {
            m_lastWarnedSshHost = warnHost;
            showActivityBanner(
                QStringLiteral("VS Code Remote-SSH (%1) needs SSH key sign-in for live tracking.").arg(warnHost),
                QStringLiteral("warning"),
                9000
            );
        }
        return;
    }

    if (!m_lastWarnedSshHost.isEmpty()) {
        for (const auto &st : statuses) {
            if (st.host == m_lastWarnedSshHost && st.connected) {
                m_lastWarnedSshHost.clear();
                break;
            }
        }
    }

}

void TrayMonitorWindow::closeEvent(QCloseEvent *event)
{
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        event->accept();
        QApplication::quit();
        return;
    }
    event->ignore();
    hide();
}

void TrayMonitorWindow::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (isVisible()) {
        positionAtBottomRight();
    }
}

void TrayMonitorWindow::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::ActivationChange) {
        m_isFocused = isActiveWindow();
        if (!m_isPinned && !m_isFocused && QSystemTrayIcon::isSystemTrayAvailable() &&
            !QApplication::activePopupWidget() && !QApplication::activeModalWidget()) {
            hide();
        }
        updateEffectiveOpacity();
    }
    QWidget::changeEvent(event);
}

void TrayMonitorWindow::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateResetTrackers();
    m_isFocused = isActiveWindow();
    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);
    if (palette.animatedBorder && !m_chromaTimer.isActive()) {
        m_chromaTimer.start();
    }
    updateEffectiveOpacity();
}

void TrayMonitorWindow::hideEvent(QHideEvent *event)
{
    m_resetAgeTimer.stop();
    m_chromaTimer.stop();
    m_isHovered = false;
    m_isFocused = false;
    QWidget::hideEvent(event);
}

void TrayMonitorWindow::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    if (width() <= 4 || height() <= 4) {
        return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);
    const QRectF frameRect = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);

    QPainterPath bgPath;
    bgPath.addRoundedRect(frameRect, 10.0, 10.0);
    painter.fillPath(bgPath, palette.windowBg);

    if (palette.animatedBorder) {
        const QConicalGradient gradient = WidgetThemes::buildConicalGradient(frameRect.center(), m_chromaPhase, palette);
        painter.setPen(QPen(QBrush(gradient), 2.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(frameRect, 10.0, 10.0);

        if (!m_isCollapsed && m_headerBar) {
            const int accentY = m_headerBar->geometry().bottom() + 2;
            const QLinearGradient accentGrad = WidgetThemes::buildHeaderAccentGradient(10.0, width() - 10.0, accentY, m_chromaPhase, palette);
            painter.setPen(QPen(QBrush(accentGrad), 1.5));
            painter.drawLine(QPointF(10.0, accentY), QPointF(width() - 10.0, accentY));
        }
    } else {
        painter.setPen(QPen(palette.windowStaticBorder, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(frameRect, 10.0, 10.0);
    }
}

void TrayMonitorWindow::contextMenuEvent(QContextMenuEvent *event)
{
    if (m_trayMenu) {
        updateEffectiveOpacity();
        m_trayMenu->exec(event->globalPos());
        updateEffectiveOpacity();
        event->accept();
        return;
    }
    QWidget::contextMenuEvent(event);
}

void TrayMonitorWindow::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_isDragging = true;
        m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
        setCursor(Qt::ClosedHandCursor);
        updateEffectiveOpacity();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TrayMonitorWindow::mouseMoveEvent(QMouseEvent *event)
{
    if (m_isDragging && (event->buttons() & Qt::LeftButton)) {
        const QPoint rawTarget = event->globalPosition().toPoint() - m_dragOffset;
        const QPoint target = m_edgeSnapEnabled
            ? snapPositionForScreen(rawTarget, size())
            : clampToAvailableScreen(rawTarget, size());
        move(target);
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void TrayMonitorWindow::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_isDragging && event->button() == Qt::LeftButton) {
        m_isDragging = false;
        unsetCursor();
        const QPoint finalPos = m_edgeSnapEnabled
            ? snapPositionForScreen(pos(), size())
            : clampToAvailableScreen(pos(), size());
        move(finalPos);
        m_hasCustomPosition = true;
        m_customPosition = finalPos;

        QScreen *screen = QGuiApplication::screenAt(finalPos + QPoint(width() / 2, height() / 2));
        if (!screen) {
            screen = QGuiApplication::primaryScreen();
        }
        m_snappedEdges = (m_edgeSnapEnabled && screen)
            ? detectSnappedEdges(finalPos, size(), screen->availableGeometry(), 10)
            : 0;

        if (m_store) {
            m_store->set_setting(QStringLiteral("widget_pos_x"), QString::number(m_customPosition.x()));
            m_store->set_setting(QStringLiteral("widget_pos_y"), QString::number(m_customPosition.y()));
            m_store->set_setting(QStringLiteral("widget_snap_edges"), QString::number(m_snappedEdges));
        }
        updateEffectiveOpacity();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void TrayMonitorWindow::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && event->position().y() <= 32.0) {
        toggleCollapsed();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void TrayMonitorWindow::enterEvent(QEnterEvent *event)
{
    m_isHovered = true;
    updateEffectiveOpacity();
    QWidget::enterEvent(event);
}

void TrayMonitorWindow::leaveEvent(QEvent *event)
{
    m_isHovered = false;
    updateEffectiveOpacity();
    QWidget::leaveEvent(event);
}
