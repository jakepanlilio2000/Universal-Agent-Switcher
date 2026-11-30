#include "ui/dashboard/TrayMonitorWindow.hpp"
#include "collectors/codex/CodexUsageClient.hpp"
#include "core/AutostartManager.hpp"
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
#include <QFileDialog>
#include <QMessageBox>
#include <QFileInfo>
#include <QGuiApplication>
#include <QScreen>
#include <QCursor>
#include <QProcess>
#include <QScrollArea>
#include <QTemporaryDir>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace {
constexpr int dashboardWidth = 448;
const QString appTitle = QStringLiteral("Universal Agent Switcher");
}

TrayMonitorWindow::TrayMonitorWindow(std::shared_ptr<QuotaStore> store,
                                     QWidget *parent,
                                     bool enableBackgroundCollectors)
    : QWidget(parent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool)
    , m_store(std::move(store))
    , m_quotaPreferences(QuotaPreferences::load(*m_store))
{
    setWindowTitle(appTitle);
    setAttribute(Qt::WA_TranslucentBackground, true);
    m_poller = std::make_unique<AntigravityPoller>(m_store, this);
    m_telemetryServer = std::make_unique<CliTelemetryServer>(m_store, 4318, this);

    setupPopupWindow();
    setupTray();

    connect(m_poller.get(), &AntigravityPoller::quotas_updated, this, [this]() {
        reloadQuotas();
        maybeSwitchCodex();
    });
    connect(m_poller.get(), &AntigravityPoller::poll_completed, this, [this]() {
        if (m_refreshBtn) {
            m_refreshBtn->setText(QStringLiteral("Refresh"));
            m_refreshBtn->setEnabled(true);
        }
        reloadQuotas();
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
        reloadQuotas();
    });
    connect(m_poller.get(), &AntigravityPoller::remote_ssh_status_changed, this, &TrayMonitorWindow::onRemoteSshStatusChanged);
    connect(m_telemetryServer.get(), &CliTelemetryServer::eventIngested, this, &TrayMonitorWindow::reloadQuotas);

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
    if (enableBackgroundCollectors) {
        m_poller->start();
        m_telemetryServer->start();
        m_refreshTimer.start(2000);
    }

    QString autostartInit;
    if (enableBackgroundCollectors && !m_store->get_setting(QStringLiteral("autostart_initialized"), autostartInit)) {
        AutostartManager::set_enabled(true);
        m_store->set_setting(QStringLiteral("autostart_initialized"), QStringLiteral("1"));
    } else if (enableBackgroundCollectors) {
        AutostartManager::sync_executable_path();
    }

    if (m_autostartAction) {
        m_autostartAction->setChecked(AutostartManager::is_enabled());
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
        m_preferredSurface = IdeLauncher::surfaceFromSetting(savedSurface, IdeLauncher::defaultPreferredSurface());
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

    syncThemeMenuChecks();
    if (m_edgeSnapAction) {
        m_edgeSnapAction->setChecked(m_edgeSnapEnabled);
    }
    syncOpacityMenuChecks();
    applyWindowTheme();
    updateEffectiveOpacity();

    reloadQuotas();
}

TrayMonitorWindow::~TrayMonitorWindow()
{
    m_chromaTimer.stop();
    m_refreshTimer.stop();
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
    applyWindowTheme();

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
    m_closeBtn->setAccessibleName(QStringLiteral("Hide to system tray"));
    m_closeBtn->setCursor(Qt::PointingHandCursor);
    m_closeBtn->setToolTip(QStringLiteral("Hide to system tray"));
    connect(m_closeBtn, &QPushButton::clicked, this, &TrayMonitorWindow::hide);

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
    m_emptyStateWidget->setStyleSheet(QStringLiteral(
        "QWidget {"
        "  background-color: #1E202E;"
        "  border: 1px dashed #334155;"
        "  border-radius: 7px;"
        "}"
    ));
    auto *emptyLayout = new QVBoxLayout(m_emptyStateWidget);
    emptyLayout->setContentsMargins(10, 14, 10, 14);
    emptyLayout->setSpacing(6);
    emptyLayout->setAlignment(Qt::AlignCenter);

    m_emptyStateText = new QLabel(m_emptyStateWidget);
    m_emptyStateText->setAlignment(Qt::AlignCenter);
    m_emptyStateText->setWordWrap(true);
    m_emptyStateText->setStyleSheet(QStringLiteral("font-size: 13px; color: #D0D7E6; border: none; background: transparent;"));
    emptyLayout->addWidget(m_emptyStateText);

    m_cardsLayout->addWidget(m_emptyStateWidget);
    m_emptyStateWidget->hide();

    m_scrollArea->setWidget(m_cardsContainer);
    mainLayout->addWidget(m_scrollArea, 1);
    m_claudeAccounts = new ClaudeAccountsWidget(m_store, this);
    m_claudeAccounts->hide();
    mainLayout->addWidget(m_claudeAccounts, 1);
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
        "  border-radius: 6px;"
        "  padding: 4px;"
        "}"
        "QMenu::item {"
        "  padding: 6px 20px;"
        "  border-radius: 4px;"
        "}"
        "QMenu::item:selected { background-color: #2D3043; }"
        "QMenu::separator { height: 1px; background-color: #334155; margin: 4px 8px; }"
    ));

    auto *showAction = m_trayMenu->addAction(QStringLiteral("Open dashboard"));
    connect(showAction, &QAction::triggered, this, &TrayMonitorWindow::showWidget);

    auto *claudeAction = m_trayMenu->addAction(QStringLiteral("Claude Code accounts"));
    connect(claudeAction, &QAction::triggered, this, [this]() {
        setCollapsed(false);
        setProviderFilter(QStringLiteral("claude"));
        showWidget();
    });

    m_switchProfileMenu = m_trayMenu->addMenu(QStringLiteral("Switch Profile"));
    m_switchProfileMenu->setStyleSheet(QStringLiteral(
        "QMenu {"
        "  background-color: #1E202E;"
        "  color: #E2E8F0;"
        "  border: 1px solid #334155;"
        "  border-radius: 6px;"
        "  padding: 4px;"
        "}"
        "QMenu::item {"
        "  padding: 6px 20px;"
        "  border-radius: 4px;"
        "}"
        "QMenu::item:selected { background-color: #2D3043; }"
        "QMenu::separator { height: 1px; background-color: #334155; margin: 4px 8px; }"
    ));

    m_pinAction = m_trayMenu->addAction(QStringLiteral("Keep Floating on Top"));
    m_pinAction->setCheckable(true);
    m_pinAction->setChecked(m_isPinned);
    connect(m_pinAction, &QAction::toggled, this, &TrayMonitorWindow::setPinned);

    m_collapseAction = m_trayMenu->addAction(QStringLiteral("Compact Mini Bar"));
    m_collapseAction->setCheckable(true);
    m_collapseAction->setChecked(m_isCollapsed);
    connect(m_collapseAction, &QAction::toggled, this, &TrayMonitorWindow::setCollapsed);

    m_themeMenu = m_trayMenu->addMenu(QStringLiteral("Theme"));
    m_themeMenu->setStyleSheet(QStringLiteral(
        "QMenu {"
        "  background-color: #1E202E;"
        "  color: #E2E8F0;"
        "  border: 1px solid #334155;"
        "  border-radius: 6px;"
        "  padding: 4px;"
        "}"
        "QMenu::item {"
        "  padding: 6px 20px;"
        "  border-radius: 4px;"
        "}"
        "QMenu::item:selected { background-color: #2D3043; }"
    ));
    m_themeActions.clear();
    for (const auto &theme : WidgetThemes::allThemes()) {
        QAction *themeAct = m_themeMenu->addAction(theme.displayName);
        themeAct->setCheckable(true);
        themeAct->setData(theme.id);
        themeAct->setChecked(m_themeId == theme.id);
        const QString idCopy = theme.id;
        connect(themeAct, &QAction::triggered, this, [this, idCopy]() {
            setThemeId(idCopy);
        });
        m_themeActions.append(themeAct);
    }

    m_edgeSnapAction = m_trayMenu->addAction(QStringLiteral("Snap to Screen Edges"));
    m_edgeSnapAction->setCheckable(true);
    m_edgeSnapAction->setChecked(m_edgeSnapEnabled);
    connect(m_edgeSnapAction, &QAction::toggled, this, &TrayMonitorWindow::setEdgeSnapEnabled);

    m_opacityMenu = m_trayMenu->addMenu(QStringLiteral("Unfocused Opacity"));
    m_opacityMenu->setStyleSheet(QStringLiteral(
        "QMenu {"
        "  background-color: #1E202E;"
        "  color: #E2E8F0;"
        "  border: 1px solid #334155;"
        "  border-radius: 6px;"
        "  padding: 4px;"
        "}"
        "QMenu::item {"
        "  padding: 6px 20px;"
        "  border-radius: 4px;"
        "}"
        "QMenu::item:selected { background-color: #2D3043; }"
    ));
    m_opacityPresetActions.clear();
    static const int opacityPresets[] = {30, 45, 55, 75, 90, 100};
    for (int pct : opacityPresets) {
        QAction *presetAct = m_opacityMenu->addAction(
            pct == 100 ? QStringLiteral("100% (Always Solid)") : QStringLiteral("%1%").arg(pct)
        );
        presetAct->setCheckable(true);
        presetAct->setData(pct);
        presetAct->setChecked(m_unfocusedOpacityPercent == pct);
        connect(presetAct, &QAction::triggered, this, [this, pct]() {
            setUnfocusedOpacityPercent(pct);
        });
        m_opacityPresetActions.append(presetAct);
    }

    auto *snapMenu = m_trayMenu->addMenu(QStringLiteral("Snap to Edge"));
    snapMenu->setStyleSheet(m_opacityMenu->styleSheet());
    connect(snapMenu->addAction(QStringLiteral("Top Left")), &QAction::triggered, this, [this]() {
        snapToCorner(Qt::TopLeftCorner);
    });
    connect(snapMenu->addAction(QStringLiteral("Top Right")), &QAction::triggered, this, [this]() {
        snapToCorner(Qt::TopRightCorner);
    });
    connect(snapMenu->addAction(QStringLiteral("Bottom Left")), &QAction::triggered, this, [this]() {
        snapToCorner(Qt::BottomLeftCorner);
    });
    connect(snapMenu->addAction(QStringLiteral("Bottom Right")), &QAction::triggered, this, [this]() {
        snapToCorner(Qt::BottomRightCorner);
    });
    snapMenu->addSeparator();
    connect(snapMenu->addAction(QStringLiteral("Reset Floating Position")), &QAction::triggered, this, &TrayMonitorWindow::resetFloatingPosition);

    auto *resetPosAction = m_trayMenu->addAction(QStringLiteral("Reset Floating Position"));
    connect(resetPosAction, &QAction::triggered, this, &TrayMonitorWindow::resetFloatingPosition);

    m_autostartAction = m_trayMenu->addAction(QStringLiteral("Start automatically with Windows"));
    m_autostartAction->setCheckable(true);
    m_autostartAction->setChecked(AutostartManager::is_enabled());
    connect(m_autostartAction, &QAction::toggled, this, [](bool checked) {
        AutostartManager::set_enabled(checked);
    });

    auto *launchAction = m_trayMenu->addAction(QStringLiteral("Launch Best CLI"));
    connect(launchAction, &QAction::triggered, this, &TrayMonitorWindow::launchBestCli);

    auto *configAction = m_trayMenu->addAction(QStringLiteral("Configure Profiles..."));
    connect(configAction, &QAction::triggered, this, &TrayMonitorWindow::openSettings);

    auto *refreshAction = m_trayMenu->addAction(QStringLiteral("Refresh Now"));
    connect(refreshAction, &QAction::triggered, this, [this]() {
        m_lastWarnedSshHost.clear();
        if (m_poller) {
            m_poller->poll_now();
        }
        reloadQuotas();
    });

    m_trayMenu->addSeparator();

    auto *quitAction = m_trayMenu->addAction(QStringLiteral("Quit"));
    connect(quitAction, &QAction::triggered, qApp, &QCoreApplication::quit);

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
    const bool showClaude = m_providerFilter == QStringLiteral("claude");
    std::vector<ProfileSnapshot> visibleSnapshots;
    visibleSnapshots.reserve(snapshots.size());
    for (const auto &snap : snapshots) {
        if (snap.isCodex()) {
            codexCount++;
        } else {
            geminiCount++;
        }
        if (showClaude || (m_providerFilter == QStringLiteral("gemini") && snap.isCodex())) {
            continue;
        }
        if (m_providerFilter == QStringLiteral("codex") && !snap.isCodex()) {
            continue;
        }
        visibleSnapshots.push_back(snap);
    }

    m_filterBarWidget->setVisible(!m_isCollapsed);
    m_claudeAccounts->setVisible(!m_isCollapsed && showClaude);
    m_scrollArea->setVisible(!m_isCollapsed && !showClaude);
    m_statusPillLabel->setVisible(!showClaude);
    m_signInBtn->setVisible(!showClaude);
    m_refreshBtn->setVisible(!showClaude);
    updateProviderFilterStyles(static_cast<int>(snapshots.size()), geminiCount, codexCount);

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
            m_pendingSwitchEmail.clear();
            m_pendingSwitchLabel.clear();
            m_pendingSwitchSurface.clear();
            m_pendingSwitchDeadlineEpoch = 0;
        }
    }

    if (m_switchBestBtn) {
        const bool showBest = !showClaude && (m_providerFilter == QStringLiteral("codex") ? codexCount >= 2 : geminiCount >= 2);
        m_switchBestBtn->setVisible(showBest);
        m_switchBestBtn->setToolTip(
            (m_providerFilter == QStringLiteral("codex"))
                ? QStringLiteral("Switch to the ChatGPT / Codex account with the most quota")
                : QStringLiteral("Switch to the Gemini account with the most quota")
        );
    }

    QStringList liveSummaryParts;
    const QString preferredSurfaceStr = IdeLauncher::surfaceToSetting(m_preferredSurface);

    if (visibleSnapshots.empty()) {
        const QString provider = m_providerFilter == QStringLiteral("codex") ? QStringLiteral("Codex") :
            m_providerFilter == QStringLiteral("gemini") ? QStringLiteral("Gemini") : QString();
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
        m_emptyStateWidget->hide();
        while (m_cardWidgets.size() < visibleSnapshots.size()) {
            auto *card = new ProfileCardWidget(m_cardsContainer);
            card->setTheme(m_themeId, m_chromaPhase);
            connect(card, &ProfileCardWidget::focusLiveProfileRequested, this, &TrayMonitorWindow::focusLiveProfile);
            connect(card, &ProfileCardWidget::switchProfileRequested, this, &TrayMonitorWindow::switchToProfile);
            connect(card, &ProfileCardWidget::copyEmailRequested, this, &TrayMonitorWindow::copyProfileEmail);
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
                ? activeCodex.valid && snap.providerAccountId.compare(activeCodex.accountId, Qt::CaseInsensitive) == 0
                : liveIt != liveSessions.constEnd() || snap.syncState == QStringLiteral("active");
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
                    if (snap.isCodex() || surfStr.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
                        shortSurfNames.append(IdeLauncher::codexSurfaceShortName(
                            IdeLauncher::codexSurfaceFromSetting(surfStr, CodexSurface::DesktopApp)
                        ));
                    } else {
                        const AntigravitySurface surf = IdeLauncher::surfaceFromSetting(surfStr, m_preferredSurface);
                        shortSurfNames.append(IdeLauncher::surfaceShortName(surf));
                    }
                }
                if (shortSurfNames.isEmpty() && !liveSurface.isEmpty()) {
                    if (snap.isCodex() || liveSurface.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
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

    rebuildSwitchProfileMenu(snapshots, liveSessions);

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

        const bool syncBlocked = !snap.agHasData &&
                                 (snap.syncState == QStringLiteral("sign_in_required") ||
                                  snap.syncState == QStringLiteral("sync_error"));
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
        const bool syncBlocked = !snap.agHasData &&
                                 (snap.syncState == QStringLiteral("sign_in_required") ||
                                  snap.syncState == QStringLiteral("sync_error"));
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
        m_collapsedSummaryText = QStringLiteral("%1 \u00B7 5h %2 \u00B7 Wk %3").arg(shortName, fiveTxt, weekTxt);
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
        m_titleLabel->setStyleSheet(QStringLiteral("font-size: 11px; font-weight: 700; color: #FFFFFF; border: none; background: transparent;"));
    } else {
        m_titleLabel->setText(appTitle);
        m_titleLabel->setStyleSheet(QStringLiteral("font-size: 17px; font-weight: 700; color: #FFFFFF; border: none; background: transparent;"));
    }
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

    resize(width(), qBound(36, desiredHeight, std::max(36, std::min(avail.height() - 24, 600))));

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
            "QPushButton#IconControl:hover { background-color: %4; border-color: %5; color: #FFFFFF; }"
        ).arg(
            palette.buttonBg,
            palette.buttonBorder,
            mono ? QStringLiteral("#A1A1AA") : QStringLiteral("#94A3B8"),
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
    if (m_pinAction && m_pinAction->isChecked() != m_isPinned) {
        m_pinAction->setChecked(m_isPinned);
    }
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
        m_scrollArea->setVisible(!m_isCollapsed && m_providerFilter != QStringLiteral("claude"));
    }
    if (m_claudeAccounts) {
        m_claudeAccounts->setVisible(!m_isCollapsed && m_providerFilter == QStringLiteral("claude"));
    }
    if (m_isCollapsed && m_activityBanner) {
        m_activityBanner->hide();
    }
    if (m_collapseBtn) {
        m_collapseBtn->setText(m_isCollapsed ? QStringLiteral("+") : QStringLiteral("\u2212"));
        m_collapseBtn->setToolTip(m_isCollapsed ? QStringLiteral("Expand accounts") : QStringLiteral("Collapse to mini bar"));
    }
    if (m_collapseAction && m_collapseAction->isChecked() != m_isCollapsed) {
        m_collapseAction->setChecked(m_isCollapsed);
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
    syncThemeMenuChecks();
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
    if (m_edgeSnapAction && m_edgeSnapAction->isChecked() != m_edgeSnapEnabled) {
        m_edgeSnapAction->setChecked(m_edgeSnapEnabled);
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
    syncOpacityMenuChecks();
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

void TrayMonitorWindow::syncOpacityMenuChecks()
{
    for (QAction *act : std::as_const(m_opacityPresetActions)) {
        if (act) {
            act->setChecked(act->data().toInt() == m_unfocusedOpacityPercent);
        }
    }
}

void TrayMonitorWindow::syncThemeMenuChecks()
{
    for (QAction *act : std::as_const(m_themeActions)) {
        if (act) {
            act->setChecked(act->data().toString() == m_themeId);
        }
    }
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
        "QPushButton#HeaderAction {"
        "  background-color: %1;"
        "  border: 1px solid %2;"
        "  border-radius: 5px;"
        "  color: #E2E8F0;"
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
        "  color: #CBD5E1;"
        "  padding: 0px;"
        "  font-size: 11px;"
        "  font-weight: 700;"
        "}"
        "QPushButton#IconControl:hover { background-color: %3; border-color: %4; color: #FFFFFF; }"
    ).arg(palette.buttonBg, palette.buttonBorder, palette.buttonHoverBg, palette.buttonHoverBorder, palette.primaryButtonCss));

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

    const auto snapshots = m_store->load_snapshots();
    const auto optimal = ProfileSelector::selectOptimalProfile(snapshots);

    if (!optimal.has_value()) {
        return;
    }

#ifdef Q_OS_WIN
    const QString homeDir = optimal->geminiCliHome;
    const QString cmdText = QStringLiteral(
        "set GEMINI_CLI_HOME=%1 && "
        "set GEMINI_TELEMETRY_ENABLED=true && "
        "set GEMINI_TELEMETRY_TARGET=local && "
        "set GEMINI_TELEMETRY_OTLP_ENDPOINT=http://127.0.0.1:4318 && "
        "set GEMINI_TELEMETRY_OTLP_PROTOCOL=http && "
        "set GEMINI_TELEMETRY_TRACES_ENABLED=true && "
        "title Gemini CLI [%2] && echo Connected to profile: %2 && echo."
    )
        .arg(homeDir)
        .arg(optimal->label);

    QProcess::startDetached(QStringLiteral("cmd.exe"), QStringList() << QStringLiteral("/c") << QStringLiteral("start") << QStringLiteral("Gemini CLI") << QStringLiteral("cmd.exe") << QStringLiteral("/k") << cmdText);
#else
    QProcess::startDetached(QStringLiteral("x-terminal-emulator"), QStringList());
#endif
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

void TrayMonitorWindow::updateProviderFilterStyles(int allCount, int geminiCount, int codexCount)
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
                "QPushButton:hover { background-color: %4; border-color: %5; color: #FFFFFF; }"
            ).arg(
                palette.buttonBg,
                palette.buttonBorder,
                mono ? QStringLiteral("#A1A1AA") : QStringLiteral("#94A3B8"),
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

    if (m_providerFilter != QStringLiteral("codex")) {
        auto *geminiAct = menu.addAction(QStringLiteral("Gemini · Sign in"));
        connect(geminiAct, &QAction::triggered, this, &TrayMonitorWindow::startSignInNewAccount);
    }
    if (m_providerFilter != QStringLiteral("gemini")) {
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
    if (m_providerFilter == QStringLiteral("all")) {
        auto *claudeAct = menu.addAction(QStringLiteral("Claude Code · Add account"));
        connect(claudeAct, &QAction::triggered, this, [this]() {
            setProviderFilter(QStringLiteral("claude"));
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

void TrayMonitorWindow::startSignInCodexAccount(const QString &hintLabel)
{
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
        if (!importCodexLogin(path) && QFileInfo::exists(path)) {
            directory->setAutoRemove(false);
            showActivityBanner(QStringLiteral("Import the sign-in file to finish adding the account: %1").arg(path),
                               QStringLiteral("warning"), 25000);
        }
    });
    QTimer::singleShot(300000, process, [process]() { process->kill(); });
    process->start();
}

bool TrayMonitorWindow::importCodexLogin(const QString &path)
{
    QString error;
    if (!CodexUsageClient::importAuthFile(*m_store, path, error)) {
        showActivityBanner(error, QStringLiteral("warning"), 8000);
        return false;
    }
    setProviderFilter(QStringLiteral("codex"));
    if (m_poller) {
        m_poller->poll_now();
    }
    showActivityBanner(QStringLiteral("Codex sign-in saved."), QStringLiteral("success"), 7000);
    return true;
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
        QStringLiteral("Sign in with another Google account in %1 \u2014 it will be added automatically.").arg(surfName),
        QStringLiteral("info"),
        90000
    );

    QTimer::singleShot(3000, this, [this]() {
        if (m_poller) {
            m_poller->poll_now();
        }
    });
}

void TrayMonitorWindow::rebuildSwitchProfileMenu(const std::vector<ProfileSnapshot> &snapshots,
                                                 const QHash<QString, LiveAccountSession> &liveSessions)
{
    if (!m_switchProfileMenu) {
        return;
    }

    if (m_switchProfileMenu->isVisible()) {
        return;
    }
    m_switchProfileMenu->clear();

    if (snapshots.empty()) {
        auto *emptyAct = m_switchProfileMenu->addAction(QStringLiteral("No accounts configured"));
        emptyAct->setEnabled(false);
    } else {
        if (snapshots.size() >= 2) {
            auto *bestAct = m_switchProfileMenu->addAction(QStringLiteral("Switch to Best Account"));
            connect(bestAct, &QAction::triggered, this, &TrayMonitorWindow::switchToBestProfile);
            m_switchProfileMenu->addSeparator();
        }

        for (const auto &snap : snapshots) {
            QString itemText = snap.label.trimmed().isEmpty() ? snap.visibleEmail() : snap.label.trimmed();
            if (snap.isCodex()) {
                itemText += QStringLiteral(" [Codex]");
            }
            const auto liveIt = liveSessions.constFind(snap.accountEmail.toLower());
            const bool isLive = (liveIt != liveSessions.constEnd()) || (snap.syncState == QStringLiteral("active"));
            if (isLive && liveIt != liveSessions.constEnd()) {
                QStringList shortSurfNames;
                for (const QString &surfStr : liveIt->surfaces) {
                    if (snap.isCodex() || surfStr.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
                        shortSurfNames.append(IdeLauncher::codexSurfaceShortName(
                            IdeLauncher::codexSurfaceFromSetting(surfStr, CodexSurface::DesktopApp)
                        ));
                    } else {
                        const AntigravitySurface liveSurf = IdeLauncher::surfaceFromSetting(surfStr, m_preferredSurface);
                        shortSurfNames.append(IdeLauncher::surfaceShortName(liveSurf));
                    }
                }
                if (shortSurfNames.isEmpty() && !liveIt->surface.isEmpty()) {
                    if (snap.isCodex() || liveIt->surface.startsWith(QStringLiteral("codex_"), Qt::CaseInsensitive)) {
                        shortSurfNames.append(IdeLauncher::codexSurfaceShortName(
                            IdeLauncher::codexSurfaceFromSetting(liveIt->surface, CodexSurface::DesktopApp)
                        ));
                    } else {
                        const AntigravitySurface liveSurf = IdeLauncher::surfaceFromSetting(liveIt->surface, m_preferredSurface);
                        shortSurfNames.append(IdeLauncher::surfaceShortName(liveSurf));
                    }
                }
                if (!shortSurfNames.isEmpty()) {
                    itemText += QStringLiteral(" [%1]").arg(shortSurfNames.join(QStringLiteral(", ")));
                }
            }

            if (snap.geminiFiveHour.hasData || snap.geminiWeekly.hasData) {
                const QString fiveTxt = snap.geminiFiveHour.hasData
                    ? QStringLiteral("%1%").arg(std::clamp(static_cast<int>(std::lround(snap.geminiFiveHour.remainingFraction * 100.0)), 0, 100))
                    : QStringLiteral("--");
                const QString weekTxt = snap.geminiWeekly.hasData
                    ? QStringLiteral("%1%").arg(std::clamp(static_cast<int>(std::lround(snap.geminiWeekly.remainingFraction * 100.0)), 0, 100))
                    : QStringLiteral("--");
                itemText += QStringLiteral(" (5h %1 \u00B7 Wk %2)").arg(fiveTxt, weekTxt);
            } else if (snap.agHasData) {
                const int pct = std::clamp(static_cast<int>(std::lround(snap.lowestRemainingFraction * 100.0)), 0, 100);
                itemText += QStringLiteral(" (%1%)").arg(pct);
            } else {
                itemText += QStringLiteral(" (No data)");
            }

            auto *act = m_switchProfileMenu->addAction(itemText);
            act->setCheckable(true);
            act->setChecked(isLive);

            const QString email = snap.accountEmail;
            connect(act, &QAction::triggered, this, [this, email]() {
                switchToProfile(email, QString());
            });
        }
    }

    m_switchProfileMenu->addSeparator();

    auto *prefAppAct = m_switchProfileMenu->addAction(QStringLiteral("Default Target: Antigravity App"));
    prefAppAct->setCheckable(true);
    prefAppAct->setChecked(m_preferredSurface == AntigravitySurface::App);
    connect(prefAppAct, &QAction::triggered, this, [this]() {
        setPreferredSurface(AntigravitySurface::App);
    });

    auto *prefIdeAct = m_switchProfileMenu->addAction(QStringLiteral("Default Target: Antigravity IDE"));
    prefIdeAct->setCheckable(true);
    prefIdeAct->setChecked(m_preferredSurface == AntigravitySurface::Ide);
    connect(prefIdeAct, &QAction::triggered, this, [this]() {
        setPreferredSurface(AntigravitySurface::Ide);
    });

    auto *prefVsCodeAct = m_switchProfileMenu->addAction(QStringLiteral("Default Target: VS Code"));
    prefVsCodeAct->setCheckable(true);
    prefVsCodeAct->setChecked(m_preferredSurface == AntigravitySurface::VsCode);
    connect(prefVsCodeAct, &QAction::triggered, this, [this]() {
        setPreferredSurface(AntigravitySurface::VsCode);
    });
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

    if (targetSnap && targetSnap->isCodex()) {
        if (surfaceStr.trimmed().compare(QStringLiteral("codex_signin"), Qt::CaseInsensitive) == 0 ||
            targetSnap->agUserDir.trimmed().isEmpty()) {
            startSignInCodexAccount(displayLabel);
            return;
        }

        m_lastCodexSwitchAttempt = QDateTime::currentSecsSinceEpoch();
        QString switchErr;
        if (!CodexUsageClient::switchActiveCodexProfile(targetSnap->agUserDir, targetSnap->providerAccountId, switchErr)) {
            showActivityBanner(
                switchErr.isEmpty() ? QStringLiteral("Could not switch Codex profile.") : switchErr,
                QStringLiteral("warning"),
                6000
            );
            return;
        }

        if (m_poller) {
            m_poller->poll_now();
        }
        reloadQuotas();

        if (surfaceStr.isEmpty() || surfaceStr == QStringLiteral("codex_default")) {
            showActivityBanner(QStringLiteral("%1 is the default Codex account. Restart any open Codex sessions to apply it.")
                                   .arg(displayLabel), QStringLiteral("success"), 8000);
            return;
        }

        const CodexSurface codexSurf = IdeLauncher::codexSurfaceFromSetting(surfaceStr, CodexSurface::DesktopApp);
        const SwitchResult res = IdeLauncher::openOrFocusCodexSurface(codexSurf, 0, DefaultPaths::defaultCodexHome());
        const QString surfName = IdeLauncher::codexSurfaceDisplayName(codexSurf);
        if (res.action == SwitchAction::Failed) {
            showActivityBanner(
                QStringLiteral("%1 is the default Codex account. %2").arg(displayLabel, res.errorMessage),
                QStringLiteral("warning"),
                6000
            );
        } else if (res.action == SwitchAction::FocusedExisting || codexSurf != CodexSurface::Cli) {
            showActivityBanner(
                QStringLiteral("%1 is the default Codex account. Restart %2 if it was already open.").arg(displayLabel, surfName),
                QStringLiteral("info"),
                8000
            );
        } else {
            showActivityBanner(
                QStringLiteral("Switched active Codex profile to %1 and opened %2.").arg(displayLabel, surfName),
                QStringLiteral("success"),
                5000
            );
        }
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
    if (!m_store) {
        return;
    }

    const auto snapshots = m_store->load_snapshots();
    const auto liveSessions = m_poller ? m_poller->liveSessions() : QHash<QString, LiveAccountSession>{};
    const QString targetProvider = (m_providerFilter == QStringLiteral("codex"))
        ? QStringLiteral("codex")
        : QStringLiteral("gemini");

    QString currentLiveEmail;
    for (const auto &snap : snapshots) {
        const QString snapProvider = snap.isCodex() ? QStringLiteral("codex") : QStringLiteral("gemini");
        if (snapProvider == targetProvider &&
            (liveSessions.contains(snap.accountEmail.toLower()) || snap.syncState == QStringLiteral("active"))) {
            currentLiveEmail = snap.accountEmail;
            break;
        }
    }

    const auto best = IdeLauncher::selectBestIdeProfile(snapshots, currentLiveEmail, targetProvider);
    if (!best.has_value()) {
        showActivityBanner(QStringLiteral("All profiles are currently on cooldown."), QStringLiteral("warning"), 4000);
        return;
    }

    switchToProfile(best->accountEmail, QString());
}

void TrayMonitorWindow::maybeSwitchCodex()
{
    if (!m_quotaPreferences.autoSwitchCodex || m_codexLogin) {
        return;
    }
    const auto nowEpoch = QDateTime::currentSecsSinceEpoch();
    if (nowEpoch - m_lastCodexSwitchAttempt < m_quotaPreferences.refreshSeconds) {
        return;
    }
    const auto active = CodexUsageClient::readActiveAuth();
    if (!active.valid) {
        return;
    }
    if (const auto best = CodexUsageClient::selectAutoSwitchProfile(
            m_store->load_snapshots(), active.accountId, m_quotaPreferences)) {
        switchToProfile(best->accountEmail, QStringLiteral("codex_default"));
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
    QString aid;

    const auto existing = m_store->get_profile(accountEmail);
    if (existing.has_value()) {
        if (!existing->label.trimmed().isEmpty()) {
            removedLabel = existing->label.trimmed();
        }
        isCodex = isCodex || (existing->provider.trimmed().compare(QStringLiteral("codex"), Qt::CaseInsensitive) == 0);
        aid = existing->providerAccountId;
    }

    if (isCodex) {
        m_store->dismiss_codex_account(accountEmail, aid);
        CodexUsageClient::removeCachedProfileDir(aid);
    }

    if (!m_store->delete_profile(accountEmail)) {
        showActivityBanner(QStringLiteral("Could not remove this account."), QStringLiteral("error"), 5000);
        return;
    }
    if (m_settingsDialog && m_settingsDialog->isVisible()) {
        m_settingsDialog->reloadFromStore();
    }
    reloadQuotas();
    showActivityBanner(QStringLiteral("Removed %1.").arg(removedLabel), QStringLiteral("info"), 3500);
}

void TrayMonitorWindow::setPreferredSurface(AntigravitySurface surface)
{
    m_preferredSurface = surface;
    if (m_store) {
        m_store->set_setting(QStringLiteral("preferred_surface"), IdeLauncher::surfaceToSetting(surface));
    }
    reloadQuotas();
}

void TrayMonitorWindow::openSettings()
{
    if (!m_settingsDialog) {
        m_settingsDialog = new ProfileSettingsDialog(m_store, this);
        connect(m_settingsDialog, &ProfileSettingsDialog::profilesUpdated, this, [this]() {
            m_lastWarnedSshHost.clear();
            if (m_store) {
                m_quotaPreferences = QuotaPreferences::load(*m_store);
                QString preferredSurface;
                m_store->get_setting(QStringLiteral("preferred_surface"), preferredSurface);
                m_preferredSurface = IdeLauncher::surfaceFromSetting(preferredSurface, IdeLauncher::defaultPreferredSurface());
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
            }
            if (m_poller) {
                m_poller->poll_now();
            }
            reloadQuotas();
        });
        connect(m_settingsDialog, &ProfileSettingsDialog::signInNewAccountRequested, this, &TrayMonitorWindow::startSignInNewAccount);
    } else {
        m_settingsDialog->reloadFromStore();
    }

    QString summaryText;
    bool isWarning = false;
    bool isSuccess = false;
    if (m_poller) {
        const auto sshStatuses = m_poller->remoteSshStatuses();
        for (const auto &st : sshStatuses) {
            if (st.authRequired) {
                summaryText = QStringLiteral("SSH key sign-in needed for %1 \u2014 add your SSH public key to the remote server.")
                    .arg(st.host);
                isWarning = true;
                break;
            }
        }
        if (!isWarning && !sshStatuses.empty()) {
            QStringList connectedHosts;
            QStringList errorMsgs;
            for (const auto &st : sshStatuses) {
                if (st.connected) {
                    connectedHosts.append(st.host);
                } else if (!st.message.isEmpty()) {
                    errorMsgs.append(st.message);
                }
            }
            if (!connectedHosts.isEmpty()) {
                summaryText = QStringLiteral("Connected to %1").arg(connectedHosts.join(QStringLiteral(", ")));
                isSuccess = true;
            } else if (!errorMsgs.isEmpty()) {
                summaryText = errorMsgs.first();
                isWarning = true;
            }
        }
    }
    m_settingsDialog->setRemoteSshStatusSummary(summaryText, isWarning, isSuccess);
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
        if (m_settingsDialog && m_settingsDialog->isVisible()) {
            m_settingsDialog->setRemoteSshStatusSummary(
                QStringLiteral("SSH key sign-in needed for %1 \u2014 add your SSH public key to the remote server.")
                    .arg(warnHost),
                true,
                false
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

    if (m_settingsDialog && m_settingsDialog->isVisible() && !statuses.empty()) {
        QStringList connectedHosts;
        for (const auto &st : statuses) {
            if (st.connected) {
                connectedHosts.append(st.host);
            }
        }
        if (!connectedHosts.isEmpty()) {
            m_settingsDialog->setRemoteSshStatusSummary(
                QStringLiteral("Connected to %1").arg(connectedHosts.join(QStringLiteral(", "))),
                false,
                true
            );
        }
    }
}

void TrayMonitorWindow::closeEvent(QCloseEvent *event)
{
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
        if (!m_isPinned && !m_isFocused && !QApplication::activePopupWidget() && !QApplication::activeModalWidget()) {
            hide();
        }
        updateEffectiveOpacity();
    }
    QWidget::changeEvent(event);
}

void TrayMonitorWindow::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    m_isFocused = isActiveWindow();
    const ThemePalette &palette = WidgetThemes::paletteForId(m_themeId);
    if (palette.animatedBorder && !m_chromaTimer.isActive()) {
        m_chromaTimer.start();
    }
    updateEffectiveOpacity();
}

void TrayMonitorWindow::hideEvent(QHideEvent *event)
{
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
