#pragma once

#include <QFrame>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QPaintEvent>
#include <cstdint>
#include "core/QuotaStore.hpp"
#include "ui/dashboard/ThemePalette.hpp"

class ProfileCardWidget : public QFrame {
    Q_OBJECT

public:
    explicit ProfileCardWidget(QWidget *parent = nullptr);
    ~ProfileCardWidget() override = default;

    void updateSnapshot(const ProfileSnapshot &snapshot,
                        int64_t nextResetEpoch,
                        bool isLive = false,
                        const QString &liveSurface = QString(),
                        const QString &preferredSurface = QStringLiteral("ide"),
                        const QStringList &liveSurfaces = {});

    void setTheme(const QString &themeId, double phaseDegrees = 0.0);
    QString themeId() const;
    void setChromaMode(bool enabled, double phaseDegrees = 0.0);
    void setChromaPhase(double phaseDegrees);
    bool isChromaMode() const;

    QString activeBadgeText() const;
    bool isActiveBadgeVisible() const;
    QString providerBadgeText() const;
    bool isProviderBadgeVisible() const;
    QString tierBadgeText() const;
    QString statusBadgeText() const;
    QString actionButtonText() const;
    bool isSurfaceMenuButtonVisible() const;
    QString syncStateText() const;

signals:
    void focusLiveProfileRequested(const QString &accountEmail, const QString &surface);
    void switchProfileRequested(const QString &accountEmail, const QString &surface);
    void copyEmailRequested(const QString &accountEmail);
    void removeProfileRequested(const QString &accountEmail);
    void saveAntigravityRequested();

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private slots:
    void updateCountdown();
    void showSwitchSurfaceMenu();

private:
    struct WindowMeterUi {
        QLabel *valueLabel{nullptr};
        QProgressBar *progressBar{nullptr};
    };

    QWidget *createCompactMeter(const QString &windowTitle, WindowMeterUi &ui);
    void updateWindowMeter(const WindowMeterUi &ui, const QuotaWindowSnapshot &win, int64_t nowSec);
    void applyCardBaseStylesheet();
    void applyDynamicWidgetStyles();

    QFrame *m_geminiPanel{nullptr};
    QLabel *m_labelTitle{nullptr};
    QLabel *m_providerBadge{nullptr};
    QLabel *m_activeBadge{nullptr};
    QLabel *m_tierBadge{nullptr};
    QLabel *m_badgeStatus{nullptr};

    WindowMeterUi m_geminiFiveHourUi;
    WindowMeterUi m_geminiWeeklyUi;

    QLabel *m_syncStateLabel{nullptr};
    QPushButton *m_actionBtn{nullptr};
    QPushButton *m_surfaceMenuBtn{nullptr};

    QString m_accountEmail;
    QString m_displayEmail;
    QString m_provider{QStringLiteral("gemini")};
    QString m_providerAccountId;
    QString m_accountStructure;
    QString m_workspaceName;
    bool m_needsCodexSignIn{false};
    bool m_needsClaudeSignIn{false};
    bool m_signInSaved{false};
    bool m_isLive{false};
    QString m_themeId{QStringLiteral("black_chroma")};
    double m_chromaPhase{0.0};
    QString m_liveSurface;
    QStringList m_liveSurfaces;
    QString m_preferredSurface{QStringLiteral("ide")};
    QString m_effectiveTier;
    double m_worstGeminiFraction{1.0};
    QString m_syncState{QStringLiteral("no_data")};
    QString m_syncError;
    int64_t m_lastSyncedEpoch{0};
    bool m_agHasData{false};
    double m_lowestRemainingFraction{1.0};

    QuotaWindowSnapshot m_geminiFiveHour;
    QuotaWindowSnapshot m_geminiWeekly;

    QTimer m_countdownTimer;
};
