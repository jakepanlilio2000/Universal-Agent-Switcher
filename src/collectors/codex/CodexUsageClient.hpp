#pragma once

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QSet>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <vector>
#include "core/QuotaStore.hpp"
#include "core/DefaultPaths.hpp"

struct QuotaPreferences;

struct CodexRateLimitWindow {
    double remainingFraction{1.0};
    int limitWindowSeconds{0};
    int resetAfterSeconds{0};
    int64_t resetAtEpoch{0};
    QString resetTimeIso;
    bool hasData{false};
};

struct CodexUsageReport {
    QString accountId;
    QString userId;
    QString email;
    QString planType;
    CodexRateLimitWindow primary;
    CodexRateLimitWindow secondary;
    bool limitReached{false};
    bool allowed{true};
    QString rateLimitReachedType;
    int64_t observedEpoch{0};
    bool valid{false};
};

struct CodexDiscoveredAccount {
    QString accountId;
    QString userId;
    QString email;
    QString structure;
    QString planType;
    QString name;
    QString role;
    bool isDefault{false};
    bool isDeactivated{false};
};

struct CodexAuthSnapshot {
    QString profileDir;
    QString authFilePath;
    QString authMode;
    QString accessToken;
    QString refreshToken;
    QString accountId;
    QString userId;
    QString email;
    QString planType;
    QString defaultOrgTitle;
    int64_t expiresAtEpoch{0};
    int64_t lastRefreshMs{0};
    bool isActiveHome{false};
    bool valid{false};
};

struct CodexSessionRateLimitSnapshot {
    QString creatorAccountId;
    QString creatorUserId;
    CodexRateLimitWindow primary;
    CodexRateLimitWindow secondary;
    QString rateLimitReachedType;
    int64_t observedEpoch{0};
    bool valid{false};
};

class CodexParser {
public:
    static QByteArray decodeJwtPayload(const QString &jwt);
    static CodexAuthSnapshot parseAuthJsonBytes(const QByteArray &bytes,
                                                const QString &sourcePath = QString(),
                                                const QString &profileDir = QString(),
                                                bool isActiveHome = false);
    static std::vector<CodexDiscoveredAccount> parseAccountsCheckJson(const QByteArray &bytes);
    static CodexUsageReport parseUsageJson(const QByteArray &bytes, int64_t nowEpoch = 0);
    static CodexSessionRateLimitSnapshot parseRolloutContent(const QByteArray &jsonlBytes,
                                                             int64_t fileMtimeEpoch = 0);
    static std::vector<CodexSessionRateLimitSnapshot> scanRolloutRateLimits(const QStringList &codexHomes,
                                                                            int maxFiles = 20);
    static QString buildProfileKey(const QString &accountId, const QString &userId = {}, const QString &email = {});
    static QString profileKey(const CodexAuthSnapshot &auth);
    static QString profileDirectory(const QString &key, const QString &profilesRoot = DefaultPaths::codexProfilesRootDir());
    static QString buildDisplayLabel(const QString &structure,
                                     const QString &workspaceName,
                                     const QString &email);
};

class CodexUsageClient {
public:
    static CodexAuthSnapshot readActiveAuth();
    static std::optional<ProfileSnapshot> selectAutoSwitchProfile(const std::vector<ProfileSnapshot> &snapshots,
                                                                  const QString &activeProfileKey,
                                                                  const QuotaPreferences &preferences,
                                                                  const QString &profilesRoot = DefaultPaths::codexProfilesRootDir());
    static bool importAuthFile(QuotaStore &store, const QString &path, QString &outError,
                               const QString &profilesRoot = DefaultPaths::codexProfilesRootDir(), bool *busy = nullptr);
    static bool removeCachedProfileDir(const QString &profileKey,
                                       const QString &profilesRoot = DefaultPaths::codexProfilesRootDir());
    static std::vector<CodexAuthSnapshot> collectAllAuthSnapshots(const std::vector<ProfileSnapshot> &existingProfiles,
                                                                  QuotaStore *store = nullptr);
    static bool switchActiveCodexProfile(const QString &targetProfileDir,
                                         const QString &targetProfileKey,
                                         QString &outError,
                                         const QString &profilesRoot = DefaultPaths::codexProfilesRootDir(),
                                         const std::function<bool(QString &)> &beforeSwitch = {});
    static bool syncProfilesAndUsage(QuotaStore &store,
                                     QNetworkAccessManager &networkManager,
                                     bool forceNetworkPoll,
                                     int refreshSeconds,
                                     int64_t &lastNetworkPollEpoch,
                                     QString &outActiveAccountKey,
                                     bool &outUpdated,
                                     QStringList &outNewlyAddedKeys);
};
