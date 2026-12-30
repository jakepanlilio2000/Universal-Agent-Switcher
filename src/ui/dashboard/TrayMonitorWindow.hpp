#pragma once

#include <QWidget>
#include <QSystemTrayIcon>
#include <QMenu>
#include <QTimer>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QAction>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QEnterEvent>
#include <QElapsedTimer>
#include <QHideEvent>
#include <QList>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShowEvent>
#include <cstdint>
#include <memory>
#include <vector>
#include "core/QuotaStore.hpp"
#include "core/QuotaPreferences.hpp"
#include "core/IdeLauncher.hpp"
#include "collectors/gemini/AntigravityPoller.hpp"
#include "collectors/gemini/AntigravitySwitcher.hpp"
#include "collectors/gemini/CliTelemetryServer.hpp"
#include "collectors/resets/ResetTracker.hpp"
#include "ui/dashboard/ProfileCardWidget.hpp"
#include "ui/settings/ProfileSettingsDialog.hpp"
#include "ui/dashboard/ThemePalette.hpp"

class ClaudeAccountsWidget;
class CodexResetClient;
class QProcess;
class QThread;

class TrayMonitorWindow : public QWidget {
    Q_OBJECT

public:
    explicit TrayMonitorWindow(std::shared_ptr<QuotaStore> store,
                               QWidget *parent = nullptr,
                               bool enableBackgroundCollectors = true);
    ~TrayMonitorWindow() override;

    bool isCollapsed() const;
    QString themeId() const;
    bool isChromaThemeEnabled() const;
    bool isEdgeSnapEnabled() const;
    int unfocusedOpacityPercent() const;
    double effectiveTargetOpacity() const;

public slots:
    void reloadQuotas();
    void togglePopup();
    void showWidget();
    void position_near_tray();
    void launchBestCli();
    void startSignInNewAccount();
    void startSignInCodexAccount(const QString &hintLabel = QString());
    void setProviderFilter(const QString &providerFilter);
    QString providerFilter() const;
    void focusLiveProfile(const QString &accountEmail, const QString &surface = QString());
    void switchToProfile(const QString &accountEmail, const QString &surface = QString());
    void switchToBestProfile();
    void copyProfileEmail(const QString &accountEmail);
    void removeProfile(const QString &accountEmail);
    void openSettings();
    void setPinned(bool pinned);
    void togglePinned();
    void setCollapsed(bool collapsed);
    void toggleCollapsed();
    void setFloatingPosition(const QPoint &pos);
    void resetFloatingPosition();
    void setThemeId(const QString &themeId);
    void setChromaTheme(bool enabled);
    void setEdgeSnapEnabled(bool enabled);
    void setUnfocusedOpacityPercent(int percent);
    void snapToCorner(Qt::Corner corner);

public:
    static QPoint calculateBottomRightPosition(const QRect &availableGeometry, int windowWidth, int windowHeight, int margin = 12);
    static QPoint snapToScreenEdges(const QPoint &desiredPos,
                                    const QSize &windowSize,
                                    const QRect &availableGeometry,
                                    int snapThreshold = 28,
                                    int edgeMargin = 6);
    static int detectSnappedEdges(const QPoint &pos,
                                  const QSize &windowSize,
                                  const QRect &availableGeometry,
                                  int tolerance = 10);

protected:
    void changeEvent(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private slots:
    void onTrayIconActivated(QSystemTrayIcon::ActivationReason reason);
    void onRemoteSshStatusChanged();

private:
    void setupTray();
    void setupPopupWindow();
    void applyWindowTheme();
    void updateProviderFilterStyles(int allCount = -1, int geminiCount = -1, int codexCount = -1, int claudeCount = -1);
    void showSignInMenu();
    void saveAntigravitySignIn();
    bool importCodexLogin(const QString &path, QWidget *dialogParent = nullptr);
    void completeCodexSignIn(const QString &path, int retries);
    void codexLoginSaved();
    void maybeSwitchCodex();
    void switchProfile(const QString &accountEmail, const QString &surface, bool manual);
    void finishCodexSwitch(const QString &label, const QString &surface, bool restartDesktop);
    void updateEffectiveOpacity();
    void updatePinButtonStyle();
    void updateStatusPillStyle(int readyCount, int totalCount, double avgFraction);
    QPoint applyStickyEdgesToPosition(const QPoint &basePos, const QSize &windowSize, const QRect &avail) const;
    QPoint snapPositionForScreen(const QPoint &desiredPos, const QSize &windowSize) const;
    void showActivityBanner(const QString &text, const QString &kind, int timeoutMs);
    void updateTrayIcon(int readyCount, int totalCount, double avgFraction);
    void updateHeaderSummary();
    void updateResetTrackers();
    void rebuildAccountMenu(QMenu *menu, const QString &provider, const std::vector<ProfileSnapshot> &snapshots,
                            const QHash<QString, LiveAccountSession> &liveSessions);
    void switchToBestProfileForProvider(const QString &provider);
    void positionAtBottomRight();
    QPoint clampToAvailableScreen(const QPoint &desiredPos, const QSize &windowSize) const;

    std::shared_ptr<QuotaStore> m_store;
    AntigravitySwitcher m_antigravity;
    QuotaPreferences m_quotaPreferences;
    QElapsedTimer m_lastCodexSwitch;
    std::unique_ptr<AntigravityPoller> m_poller;
    std::unique_ptr<CliTelemetryServer> m_telemetryServer;
    std::unique_ptr<CodexResetClient> m_codexReset;
    std::unique_ptr<ResetTracker> m_resetTracker;

    QSystemTrayIcon *m_trayIcon{nullptr};
    QMenu *m_trayMenu{nullptr};
    QWidget *m_headerBar{nullptr};
    QLabel *m_titleLabel{nullptr};
    QPushButton *m_collapseBtn{nullptr};
    QPushButton *m_pinBtn{nullptr};
    QPushButton *m_closeBtn{nullptr};
    QWidget *m_toolbarWidget{nullptr};
    QWidget *m_filterBarWidget{nullptr};
    QPushButton *m_filterAllBtn{nullptr};
    QPushButton *m_filterGeminiBtn{nullptr};
    QPushButton *m_filterCodexBtn{nullptr};
    QPushButton *m_filterClaudeBtn{nullptr};
    ClaudeAccountsWidget *m_claudeAccounts{nullptr};
    QProcess *m_codexLogin{nullptr};
    QThread *m_codexSwitchThread{nullptr};
    QPushButton *m_switchBestBtn{nullptr};
    QPushButton *m_signInBtn{nullptr};
    QPushButton *m_refreshBtn{nullptr};
    QString m_providerFilter{QStringLiteral("all")};
    QLabel *m_statusPillLabel{nullptr};
    QLabel *m_activityBanner{nullptr};
    QWidget *m_resetPanel{nullptr};
    std::array<QLabel *, ResetTrackers::sources.size()> m_resetLabels{};
    QScrollArea *m_scrollArea{nullptr};
    QTimer *m_bannerHideTimer{nullptr};

    AntigravitySurface m_preferredSurface{AntigravitySurface::Ide};
    QString m_pendingSwitchEmail;
    QString m_pendingSwitchLabel;
    QString m_pendingSwitchSurface;
    int64_t m_pendingSwitchDeadlineEpoch{0};

    QWidget *m_cardsContainer{nullptr};
    QVBoxLayout *m_cardsLayout{nullptr};
    QWidget *m_emptyStateWidget{nullptr};
    QLabel *m_emptyStateText{nullptr};
    std::vector<ProfileCardWidget*> m_cardWidgets;
    ProfileSettingsDialog *m_settingsDialog{nullptr};
    QTimer m_refreshTimer;
    QTimer m_resetAgeTimer;
    QTimer m_chromaTimer;
    QString m_themeId{QStringLiteral("black_chroma")};
    double m_chromaPhase{0.0};
    bool m_edgeSnapEnabled{true};
    int m_snappedEdges{0};
    int m_unfocusedOpacityPercent{55};
    bool m_isHovered{false};
    bool m_isFocused{false};
    bool m_isPinned{false};
    bool m_isCollapsed{false};
    bool m_isDragging{false};
    bool m_positioning{false};
    QPoint m_dragOffset;
    bool m_hasCustomPosition{false};
    QPoint m_customPosition;
    int m_lastReadyCount{1};
    int m_lastTotalCount{1};
    double m_lastAvgFraction{1.0};
    QString m_collapsedSummaryText;
    QString m_lastWarnedSshHost;
};
