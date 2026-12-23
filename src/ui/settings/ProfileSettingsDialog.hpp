#pragma once

#include <QDialog>
#include <QLineEdit>
#include <QSpinBox>
#include <QComboBox>
#include <QCheckBox>
#include <QSlider>
#include <QVBoxLayout>
#include <QScrollArea>
#include <QPushButton>
#include <QLabel>
#include <memory>
#include <vector>
#include <cstdint>
#include "core/QuotaStore.hpp"
#include "core/DefaultPaths.hpp"
#include "collectors/resets/ResetTracker.hpp"

class QListWidgetItem;
class QTreeWidget;
class ClaudeAccountsWidget;
struct RemoteSshHostStatus;

struct ProfileRowItem {
    QWidget *containerWidget{nullptr};
    QLabel *signInStatus{nullptr};
    QLineEdit *labelEdit{nullptr};
    QLineEdit *emailEdit{nullptr};
    QComboBox *tierCombo{nullptr};
    QLineEdit *agDirEdit{nullptr};
    QLineEdit *cliHomeEdit{nullptr};
    QSpinBox *capSpinBox{nullptr};
    QString originalEmail;
    QString provider{QStringLiteral("gemini")};
    QString providerAccountId;
    bool edited{false};
};

class ProfileSettingsDialog : public QDialog {
    Q_OBJECT

public:
    explicit ProfileSettingsDialog(std::shared_ptr<QuotaStore> store, QWidget *parent = nullptr);
    ~ProfileSettingsDialog() override = default;

    void reloadFromStore();
    void syncAccountRows();
    ClaudeAccountsWidget *claudeAccounts() const { return m_claudeAccounts; }
    void setRemoteSshStatuses(const std::vector<RemoteSshHostStatus> &statuses);
    bool remoteSshAutoDetectChecked() const;
    QString remoteSshHostsText() const;
    void setRemoteSshSettings(bool autoDetect, const QString &hosts);
    bool chromaThemeChecked() const;
    QString selectedThemeId() const;
    void setSelectedThemeId(const QString &themeId);
    bool edgeSnapChecked() const;
    int unfocusedOpacityValue() const;
    void setAppearanceSettings(bool chromaEnabled, bool edgeSnapEnabled, int unfocusedOpacityPercent);
    void setAppearanceSettings(const QString &themeId, bool edgeSnapEnabled, int unfocusedOpacityPercent);

signals:
    void profilesUpdated();
    void accountsDiscovered();
    void signInNewAccountRequested();
    void saveAntigravityRequested();
    void codexSignInRequested();
    void codexImportRequested(const QString &path);
    void dashboardPositionRequested(Qt::Corner corner);
    void resetDashboardPositionRequested();
    void checkRemoteSshRequested();

public slots:
    void addAccountRow(const ProfileSnapshot *snapshot = nullptr);
    void scanFolders();
    void removeRow(ProfileRowItem *item);
    void saveAndClose();
    void browseAgDir(QLineEdit *targetEdit);
    void browseCliHome(QLineEdit *targetEdit);

private:
    void setupUi();
    void loadProfiles();
    void loadPreferences();
    void updateAccountPlaceholders();
    void useDefaultPaths(ProfileRowItem *row);

    std::shared_ptr<QuotaStore> m_store;
    std::array<QVBoxLayout *, 2> m_rowsLayouts{};
    std::array<QLabel *, 2> m_emptyAccountLabels{};
    ClaudeAccountsWidget *m_claudeAccounts{nullptr};
    QLabel *m_scanStatusLabel{nullptr};
    QComboBox *m_themeCombo{nullptr};
    QCheckBox *m_edgeSnapCheckBox{nullptr};
    QSlider *m_unfocusedOpacitySlider{nullptr};
    QLabel *m_unfocusedOpacityValueLabel{nullptr};
    QCheckBox *m_remoteSshAutoCheckBox{nullptr};
    QLineEdit *m_remoteSshHostsEdit{nullptr};
    QLabel *m_remoteSshStatusLabel{nullptr};
    QTreeWidget *m_remoteSshStatusTree{nullptr};
    QCheckBox *m_autostartCheckBox{nullptr};
    QCheckBox *m_autoSwitchCodex{nullptr};
    QCheckBox *m_restartOnAutoSwitch{nullptr};
    QCheckBox *m_autoResetCodex{nullptr};
    QCheckBox *m_restartCodexDesktop{nullptr};
    QCheckBox *m_forceRestartCodexDesktop{nullptr};
    QSpinBox *m_switchPercent{nullptr};
    QCheckBox *m_autoSwitchAntigravity{nullptr};
    QLabel *m_savedSignInSummary{nullptr};
    QCheckBox *m_refreshSavedAntigravity{nullptr};
    QSpinBox *m_antigravitySwitchPercent{nullptr};
    QSpinBox *m_refreshSeconds{nullptr};
    QComboBox *m_preferredSurfaceCombo{nullptr};
    QComboBox *m_dashboardViewCombo{nullptr};
    QComboBox *m_positionCombo{nullptr};
    QCheckBox *m_pinnedCheckBox{nullptr};
    QCheckBox *m_compactCheckBox{nullptr};
    QCheckBox *m_startHiddenCheckBox{nullptr};
    QCheckBox *m_startCodexCheckBox{nullptr};
    QCheckBox *m_startClaudeCheckBox{nullptr};
    QListWidgetItem *m_resetTrackersEntry{nullptr};
    std::array<QCheckBox *, ResetTrackers::sources.size()> m_resetTrackerEnabled{};
    std::array<QLineEdit *, ResetTrackers::sources.size()> m_resetTrackerUrl{};
    std::vector<std::unique_ptr<ProfileRowItem>> m_rows;
    struct DeletedProfileEntry {
        QString key;
        QString provider;
        QString providerAccountId;
    };
    std::vector<DeletedProfileEntry> m_deletedProfiles;
};
