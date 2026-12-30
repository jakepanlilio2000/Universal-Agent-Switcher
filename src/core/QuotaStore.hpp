#pragma once

#include <QString>
#include <QMap>
#include <QSqlDatabase>
#include <QThread>
#include <vector>
#include <optional>
#include <cstdint>
#include <chrono>
#include <mutex>

struct QuotaWindowSnapshot {
    bool hasData{false};
    double remainingFraction{1.0};
    QString resetTimeIso;
    int64_t polledAtEpoch{0};
};

struct ProfileConfig {
    QString accountEmail;
    QString label;
    QString agUserDir;
    QString geminiCliHome;
    int cliDailyCap{1500};
    int sortOrder{0};
    QString syncState{QStringLiteral("no_data")};
    QString accountTier{QStringLiteral("auto")};
    QString detectedTier;
    int64_t lastSyncedEpoch{0};
    QString syncError;
    QString provider{QStringLiteral("gemini")};
    QString displayEmail;
    QString providerAccountId;
    QString accountStructure;
    QString workspaceName;
};

using ProfileRecord = ProfileConfig;

struct AntigravityQuotaRecord {
    QString accountEmail;
    QString modelGroup;
    QString windowType{QStringLiteral("5h")};
    QString poolGroup{QStringLiteral("gemini")};
    double remainingFraction{1.0};
    QString resetTimeIso;
    int64_t polledAtEpoch{0};
};

struct GeminiCliUsageRecord {
    int64_t id{0};
    QString accountEmail;
    QString model;
    int promptTokens{0};
    int outputTokens{0};
    bool hitQuotaWall{false};
    int64_t recordedAtEpoch{0};
};

struct ProfileSnapshot {
    QString accountEmail;
    QString label;
    QString agUserDir;
    QString geminiCliHome;
    int cliDailyCap{1500};
    double lowestRemainingFraction{1.0};
    int todayCliRequests{0};
    bool hitQuotaWallToday{false};
    int sortOrder{0};
    QString syncState{QStringLiteral("no_data")};
    bool agHasData{false};
    QString accountTier{QStringLiteral("auto")};
    QString detectedTier;
    int64_t lastSyncedEpoch{0};
    QString syncError;
    QString provider{QStringLiteral("gemini")};
    QString displayEmail;
    QString providerAccountId;
    QString accountStructure;
    QString workspaceName;
    QuotaWindowSnapshot geminiFiveHour;
    QuotaWindowSnapshot geminiWeekly;
    QuotaWindowSnapshot claudeFiveHour;
    QuotaWindowSnapshot claudeWeekly;

    bool isCodex() const
    {
        return provider.trimmed().compare(QStringLiteral("codex"), Qt::CaseInsensitive) == 0;
    }

    bool isClaude() const
    {
        return provider.trimmed().compare(QStringLiteral("claude"), Qt::CaseInsensitive) == 0;
    }

    bool isGemini() const
    {
        return !isCodex() && !isClaude();
    }

    bool needsCodexSignIn() const
    {
        return isCodex() && (syncState == QStringLiteral("sign_in_required") || agUserDir.trimmed().isEmpty());
    }

    bool hasAntigravitySignIn() const
    {
        return isGemini() && providerAccountId.startsWith(QStringLiteral("antigravity:"));
    }

    QString visibleEmail() const
    {
        const QString trimmed = displayEmail.trimmed();
        return !trimmed.isEmpty() ? trimmed : accountEmail;
    }

    const QuotaWindowSnapshot &primaryFiveHour() const
    {
        return geminiFiveHour;
    }

    const QuotaWindowSnapshot &primaryWeekly() const
    {
        return geminiWeekly;
    }

    QString effectiveTier() const
    {
        const QString manual = accountTier.trimmed().toLower();
        if (!manual.isEmpty() && manual != QStringLiteral("auto")) {
            return manual;
        }
        return detectedTier.trimmed().toLower();
    }
};

class QuotaStore {
public:
    explicit QuotaStore(const QString &customDbPath = QString());
    ~QuotaStore();

    QuotaStore(const QuotaStore &) = delete;
    QuotaStore &operator=(const QuotaStore &) = delete;
    QuotaStore(QuotaStore &&) = delete;
    QuotaStore &operator=(QuotaStore &&) = delete;

    bool initialize();
    void close();

    bool isWalModeActive() const;
    QString databasePath() const;

    static int64_t next_midnight_pacific(std::chrono::system_clock::time_point nowPoint = std::chrono::system_clock::now());
    static int64_t last_midnight_pacific(std::chrono::system_clock::time_point nowPoint = std::chrono::system_clock::now());

    static int default_cli_cap_for_tier(const QString &tier);
    static QString normalize_tier(const QString &rawTier);
    static QString classify_pool(const QString &modelGroup);
    static QString normalize_window(const QString &rawWindow, const QString &resetTimeIso, int64_t nowEpoch);

    std::vector<ProfileSnapshot> load_snapshots();

    bool replace_antigravity_quotas(const QString &accountEmail,
                                    const std::vector<AntigravityQuotaRecord> &quotas);
    bool clear_codex_quotas(const QString &accountKey);
    bool clear_claude_quotas(const QString &accountKey);

    bool upsert_antigravity_quota(const QString &accountEmail,
                                  const QString &modelGroup,
                                  const QString &windowType,
                                  const QString &poolGroup,
                                  double remainingFraction,
                                  const QString &resetTimeIso,
                                  int64_t polledAtEpoch);

    bool upsert_antigravity_quota(const QString &accountEmail,
                                  const QString &modelGroup,
                                  double remainingFraction,
                                  const QString &resetTimeIso,
                                  int64_t polledAtEpoch);

    bool record_cli_usage(const QString &accountEmail,
                          const QString &model,
                          int promptTokens,
                          int outputTokens,
                          bool hitQuotaWall,
                          int64_t recordedAtEpoch);

    bool add_profile(const ProfileConfig &profile);
    bool save_antigravity_signin(const QString &email, const QString &credentialKey, QString &previousKey);

    bool update_profile(const QString &originalEmail, const ProfileConfig &updated);

    bool update_profile(const QString &accountEmail,
                        const QString &label,
                        const QString &agUserDir,
                        const QString &geminiCliHome,
                        int cliDailyCap);

    bool delete_profile(const QString &accountEmail);

    bool set_profile_sync_state(const QString &accountEmail, const QString &syncState);
    bool set_profile_sync_status(const QString &accountEmail,
                                 const QString &syncState,
                                 int64_t lastSyncedEpoch,
                                 const QString &syncError = QString());
    bool set_profile_detected_tier(const QString &accountEmail, const QString &detectedTier);
    bool upsert_codex_profile(const QString &accountKey,
                              const QString &label,
                              const QString &displayEmail,
                              const QString &providerAccountId,
                              const QString &accountStructure,
                              const QString &workspaceName,
                              const QString &codexProfileDir,
                              const QString &detectedTier,
                              bool *outNewlyInserted = nullptr);
    bool is_codex_account_dismissed(const QString &accountKey,
                                    const QString &providerAccountId = QString()) const;
    bool dismiss_codex_account(const QString &accountKey,
                               const QString &providerAccountId = QString());
    bool undismiss_codex_account(const QString &accountKey,
                                 const QString &providerAccountId = QString());
    bool clear_dismissed_codex_accounts();

    bool upsert_claude_profile(const QString &accountKey,
                               const QString &label,
                               const QString &displayEmail,
                               const QString &providerAccountId,
                               const QString &claudeConfigDir,
                               const QString &detectedTier,
                               bool *outNewlyInserted = nullptr);
    bool is_claude_account_dismissed(const QString &configDir) const;
    bool dismiss_claude_account(const QString &configDir);
    bool undismiss_claude_account(const QString &configDir);

    int auto_discover_profiles(const QString &newlySeenEmail = QString(), const QString &agUserDir = QString());

    std::optional<ProfileRecord> get_profile(const QString &accountEmail) const;

    bool get_setting(const QString &key, QString &value) const;
    bool set_setting(const QString &key, const QString &value);
    bool set_settings(const QMap<QString, QString> &values);

private:
    bool createTablesIfMissing();

    QString m_dbPath;
    QString m_connectionName;
    Qt::HANDLE m_creatorThreadId{nullptr};
    mutable std::mutex m_mutex;
    bool m_initialized{false};
};
