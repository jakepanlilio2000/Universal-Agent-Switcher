#pragma once

#include "collectors/gemini/AntigravitySwitcher.hpp"

#include <QPointer>
#include <QNetworkReply>

// Lives on the polling thread. Saved sign-ins and configured profile folders
// use the same quota endpoints, with at most one pending request per account.
class AntigravityQuotaClient : public QObject {
    Q_OBJECT

public:
    AntigravityQuotaClient(QuotaStore &store, QNetworkAccessManager &network,
                           std::function<bool(const QString &)> isLive,
                           std::unique_ptr<AntigravityBackend> backend = std::make_unique<AntigravityBackend>());
    ~AntigravityQuotaClient() override;

    void refresh(const std::vector<ProfileSnapshot> &profiles);
    void stop();

signals:
    void quotasUpdated();

private:
    struct Account {
        QString email;
        QString savedKey;
        bool renewed{false};
        QByteArray sourceTag;
    };
    struct Access {
        QString token;
        qint64 expiresAt;
    };
    enum class Endpoint { Summary, Quota, DailyModels, Models };
    using Callback = std::function<void(int, const QByteArray &)>;

    bool stillCurrent(const Account &account) const;
    void watch(const Account &account, QNetworkReply *reply, Callback finished);
    void checkSaved(const ProfileSnapshot &profile, const QByteArray &rejectedTag = {});
    void renewSavedToken(Account account,
                         const ExtractedOAuthCredentials &credentials,
                         const QVector<OAuthClientPair> &candidates,
                         int candidateIndex);
    QString persistRenewedSavedToken(const Account &account,
                                     const QString &accessToken,
                                     int64_t expiresAt,
                                     const QString &rotatedRefreshToken);
    void markSavedNeedsClientRefresh(const Account &account);
    void rejectAccess(const Account &account);
    void requestQuota(const Account &account, const QString &accessToken, Endpoint endpoint = Endpoint::Summary);
    void fail(const Account &account, const QString &error, bool signIn = false);

    QuotaStore &m_store;
    QNetworkAccessManager &m_network;
    std::function<bool(const QString &)> m_isLive;
    std::unique_ptr<AntigravityBackend> m_backend;
    OAuthCredentialReader m_folders;
    QHash<QString, QPointer<QNetworkReply>> m_pending;
    QHash<QString, Access> m_access;
    QHash<QString, qint64> m_retryAfter;
    QHash<QString, QByteArray> m_rejectedAccess;
};
