#pragma once

#include <QByteArray>
#include <QHash>
#include <QNetworkAccessManager>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <vector>

#include "core/DefaultPaths.hpp"
#include "core/QuotaStore.hpp"

struct ClaudeAuthSnapshot {
    bool valid{false};
    QString accessToken;
    QString refreshToken;
    int64_t expiresAtMs{0};
    QString subscriptionType;
    QString rateLimitTier;
    QString email;
    QString displayName;
    QString organizationName;
    QString configDir;
    QString credentialsFilePath;
    bool fromKeychain{false};
    QString keychainService;
};

struct ClaudeRateLimitWindow {
    bool hasData{false};
    double remainingFraction{1.0};
    QString resetTimeIso;
};

struct ClaudeUsageReport {
    bool valid{false};
    ClaudeRateLimitWindow fiveHour;
    ClaudeRateLimitWindow sevenDay;
    int64_t observedEpoch{0};
};

struct ClaudeAccountEntry {
    QString id;
    QString label;
    QString dir;
};

class ClaudeParser {
public:
    static QString buildProfileKey(const QString &accountId);
    static QString macKeychainServiceName(const QString &configDir,
                                          const QString &defaultConfigDir = DefaultPaths::defaultClaudeHome());
    static QString normalizeTier(const QString &subscriptionType, const QString &rateLimitTier);
    static ClaudeAuthSnapshot parseCredentialsJson(const QByteArray &jsonBytes,
                                                   const QString &configDir = QString(),
                                                   const QString &credentialsPath = QString());
    static void mergeAccountMetadataJson(const QByteArray &claudeJsonBytes, ClaudeAuthSnapshot &auth);
    static ClaudeUsageReport parseUsageJson(const QByteArray &jsonBytes, int64_t nowEpoch = 0);
    static QByteArray updateCredentialsJson(const QByteArray &originalBytes,
                                            const QString &newAccessToken,
                                            const QString &newRefreshToken,
                                            int64_t newExpiresAtMs);
};

class ClaudeUsageClient {
public:
    static QString resolveCredentialsFilePath(const QString &configDir,
                                              const QString &defaultConfigDir = DefaultPaths::defaultClaudeHome());
    static ClaudeAuthSnapshot readAuthForDir(const QString &configDir,
                                             const QString &defaultConfigDir = DefaultPaths::defaultClaudeHome());

    static std::vector<ClaudeAccountEntry> loadConfiguredAccounts(const QuotaStore &store,
                                                                  QString *outSelectedId = nullptr);
    static QString selectedProfileKey(const QuotaStore &store);
    static bool setSelectedAccount(QuotaStore &store, const QString &accountIdOrProfileKey);
    static bool removeAccount(QuotaStore &store,
                              const QString &accountIdOrProfileKey,
                              const QString &defaultConfigDir = DefaultPaths::defaultClaudeHome());

    static bool refreshToken(QNetworkAccessManager &mgr,
                             ClaudeAuthSnapshot &auth,
                             QString &outError,
                             bool &outRequiresSignIn,
                             const QString &lockRootDir = DefaultPaths::claudeProfilesRootDir());

    static bool fetchUsage(QNetworkAccessManager &mgr,
                           const QString &accessToken,
                           ClaudeUsageReport &outReport,
                           int &outStatusCode,
                           int &outRetryAfterSeconds,
                           QString &outError);

    static void syncProfilesAndUsage(QuotaStore &store,
                                     QNetworkAccessManager &mgr,
                                     bool forceNetworkPoll,
                                     int refreshIntervalSeconds,
                                     int64_t &inOutLastNetworkPollEpoch,
                                     QHash<QString, int64_t> &inOutRetryAfterByKey,
                                     bool &outUpdated,
                                     QStringList &outNewlyAddedKeys,
                                     const QString &defaultConfigDir = DefaultPaths::defaultClaudeHome(),
                                     const QString &lockRootDir = DefaultPaths::claudeProfilesRootDir());
};
