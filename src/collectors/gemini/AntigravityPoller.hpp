#pragma once

#include <QObject>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QNetworkAccessManager>
#include <QString>
#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QSet>
#include <QStringList>
#include <QProcess>
#include <vector>
#include <utility>
#include <cstdint>
#include <memory>
#include <optional>
#include "core/QuotaStore.hpp"
#include "collectors/gemini/OAuthCredentialReader.hpp"

struct QuotaModelItem {
    QString modelGroup;
    double remainingFraction{1.0};
    QString resetTimeIso;
    QString windowType;
    QString poolGroup;
};

struct UserStatusParseResult {
    QString email;
    std::vector<QuotaModelItem> modelQuotas;
    QString planTier;
};

struct CachedSidecarEndpoint {
    QString scheme;
    QString host;
    uint16_t port{0};
    QString userStatusPath;
    QString quotaPath;
    QString csrfToken;
    int quotaProbeFailures{0};
};

struct LiveAntigravityQuota {
    QuotaWindowSnapshot fiveHour;
    QuotaWindowSnapshot sevenDay;
};

struct LiveAccountSession {
    QString accountEmail;
    uint32_t sidecarPid{0};
    uint32_t hostPid{0};
    QString surface;
    QStringList surfaces;
    QHash<QString, uint32_t> surfaceHostPids;
    // Only quota readings from the current local desktop poll can trigger a switch.
    QHash<QString, LiveAntigravityQuota> desktopQuotas;
};

struct SshRemoteTarget {
    QString host;
    QString user;
    uint16_t port{0};
    QString configFile;
    uint32_t vsCodeHostPid{0};
    bool autoDetected{false};

    QString cacheKey() const;
    QString displayHost() const;
};

struct RemoteSshPayload {
    uint32_t pid{0};
    QByteArray userStatusJson;
    QByteArray quotaSummaryJson;
};

struct RemoteSshHostStatus {
    QString host;
    bool connected{false};
    bool authRequired{false};
    QString message;
    int64_t updatedEpoch{0};
};

struct LiveSessionRegistry {
    mutable QMutex mutex;
    QHash<QString, LiveAccountSession> sessions;
    QHash<QString, RemoteSshHostStatus> remoteSshStatuses;
};

struct DiscoveredSidecar {
    uint32_t pid{0};
    uint32_t hostPid{0};
    QString surface;
    QString csrfToken;
    QString userDataDir;
    std::vector<std::pair<QString, uint16_t>> endpoints;
};

struct DaemonDiscoveryInfo {
    uint32_t pid{0};
    uint16_t httpPort{0};
    uint16_t httpsPort{0};
    QString csrfToken;
};

class AntigravityParser {
public:
    static QString parseUserEmail(const QByteArray &jsonBytes);
    static QString parsePlanTier(const QByteArray &jsonBytes);
    static std::vector<QuotaModelItem> parseQuotaSummary(const QByteArray &jsonBytes);
    static UserStatusParseResult parseUserStatus(const QByteArray &jsonBytes);
    static std::vector<QuotaModelItem> mergeQuotas(const std::vector<QuotaModelItem> &primary,
                                                   const std::vector<QuotaModelItem> &secondary);
    static std::optional<DaemonDiscoveryInfo> parseDaemonDiscoveryJson(const QByteArray &jsonBytes);
    static QString extractCsrfToken(const QString &commandLine);
    static QString extractUserDataDir(const QString &commandLine);
    static bool isValidSshHostToken(const QString &token);
    static std::optional<SshRemoteTarget> extractSshTargetFromCommandLine(const QString &commandLine);
    static QStringList parseConfiguredSshHosts(const QString &settingValue);
    static std::vector<RemoteSshPayload> parseRemoteSshPollOutput(const QByteArray &stdoutBytes);
};

class AntigravityPollerWorker : public QObject {
    Q_OBJECT

public:
    explicit AntigravityPollerWorker(std::shared_ptr<QuotaStore> store,
                                    std::shared_ptr<LiveSessionRegistry> liveRegistry = nullptr,
                                    QObject *parent = nullptr);
    ~AntigravityPollerWorker() override;

public slots:
    void start();
    void stop();
    void poll_now();
    void poll_antigravity_now();
    void poll_remote_ssh_now();
    void registerPendingProfileDir(const QString &userDataDir);

signals:
    void quotas_updated();
    void codex_quotas_updated();
    void profile_auto_added(const QString &accountEmail);
    void poll_completed();
    void remote_ssh_status_changed();

private slots:
    void performLocalPoll();
    void performBackgroundPoll();
    void performRemoteSshPoll();

private:
    std::vector<DiscoveredSidecar> discoverSidecars();
    std::vector<SshRemoteTarget> collectRemoteSshTargets() const;
    void startRemoteSshProcess(const SshRemoteTarget &target);
    void handleRemoteSshFinished(const SshRemoteTarget &target,
                                 int exitCode,
                                 QProcess::ExitStatus exitStatus,
                                 const QByteArray &stdOut,
                                 const QByteArray &stdErr,
                                 bool timedOut);
    void rebuildRemoteStateAndPublish();
    void publishMergedLiveSessions();
    bool persistSidecarQuotas(const UserStatusParseResult &userStatus,
                              const std::vector<QuotaModelItem> &quotas,
                              const QString &extraTier,
                              uint32_t pid,
                              uint32_t hostPid,
                              const QString &surface,
                              const QString &userDataDir,
                              QSet<QString> &activeEmails,
                              QHash<QString, LiveAccountSession> &liveSessions);
    void querySidecar(const DiscoveredSidecar &sidecar,
                      QSet<QString> &activeEmails,
                      QHash<QString, LiveAccountSession> &liveSessions);
    bool probeUserStatusParallel(const std::vector<std::pair<QString, uint16_t>> &endpoints,
                                 const QStringList &schemes,
                                 const QString &path,
                                 const QString &csrfToken,
                                 const QByteArray &requestBody,
                                 int timeoutMs,
                                 QString &outScheme,
                                 QString &outHost,
                                 uint16_t &outPort,
                                 QByteArray &outResponse);
    bool executeConnectRpc(const QString &scheme,
                           const QString &host,
                           uint16_t port,
                           const QString &path,
                           const QString &csrfToken,
                           const QByteArray &requestBody,
                           QByteArray &responseBody,
                           int timeoutMs = 1500,
                           int *outHttpStatus = nullptr);
    void launchCloudCodeRequest(const QString &accountEmail,
                                const QString &accessToken,
                                const QString &urlString,
                                bool allowSummaryFallback);

    std::shared_ptr<QuotaStore> m_store;
    std::shared_ptr<LiveSessionRegistry> m_liveRegistry;
    OAuthCredentialReader m_oauthReader;
    QTimer *m_localPollTimer{nullptr};
    QTimer *m_backgroundPollTimer{nullptr};
    QTimer *m_remoteSshPollTimer{nullptr};
    std::unique_ptr<QNetworkAccessManager> m_networkManager;
    QHash<uint32_t, CachedSidecarEndpoint> m_sidecarCache;
    QSet<QString> m_activeLocalEmails;
    QSet<QString> m_activeRemoteEmails;
    QHash<QString, LiveAccountSession> m_localLiveSessions;
    QHash<QString, LiveAccountSession> m_remoteLiveSessions;
    QHash<QString, QHash<QString, LiveAccountSession>> m_remoteHostLiveSessions;
    QHash<QString, QSet<QString>> m_remoteHostActiveEmails;
    QHash<QString, RemoteSshHostStatus> m_remoteSshStatuses;
    std::vector<SshRemoteTarget> m_autoDetectedSshTargets;
    QSet<QString> m_inflightSshTargets;
    QHash<QString, int64_t> m_sshBackoffUntilEpoch;
    QSet<QString> m_inflightBackgroundEmails;
    QStringList m_pendingProfileDirs;
    bool m_localPollInProgress{false};
    bool m_backgroundPollInProgress{false};
    bool m_pendingLocalPoll{false};
    bool m_pendingBackgroundPoll{false};
    bool m_forceRemoteSshNow{false};
    bool m_forceCodexPollNow{false};
    int64_t m_lastCodexNetworkPollEpoch{0};
    bool m_running{false};
};

class AntigravityPoller : public QObject {
    Q_OBJECT

public:
    explicit AntigravityPoller(std::shared_ptr<QuotaStore> store, QObject *parent = nullptr);
    ~AntigravityPoller() override;

    void start();
    void stop();
    QHash<QString, LiveAccountSession> liveSessions() const;
    std::optional<LiveAccountSession> liveSessionForEmail(const QString &accountEmail) const;
    std::vector<RemoteSshHostStatus> remoteSshStatuses() const;

public slots:
    void poll_now();
    void poll_antigravity_now();
    void poll_remote_ssh_now();
    void registerPendingProfileDir(const QString &userDataDir);

signals:
    void poll_now_requested();
    void poll_antigravity_now_requested();
    void poll_remote_ssh_now_requested();
    void register_pending_dir_requested(const QString &userDataDir);
    void quotas_updated();
    void codex_quotas_updated();
    void profile_auto_added(const QString &accountEmail);
    void poll_completed();
    void remote_ssh_status_changed();

private:
    std::shared_ptr<QuotaStore> m_store;
    std::shared_ptr<LiveSessionRegistry> m_liveRegistry;
    QThread m_workerThread;
    AntigravityPollerWorker *m_worker{nullptr};
};
