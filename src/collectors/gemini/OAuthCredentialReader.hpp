#pragma once

#include <QString>
#include <QByteArray>
#include <QHash>
#include <QVector>
#include <QNetworkAccessManager>
#include <memory>
#include <cstdint>

struct OAuthClientPair {
    QString clientId;
    QString clientSecret;
};

struct OAuthRefreshResult {
    QString accessToken;
    QString refreshToken;
    int64_t expiresAt{0};
    bool success{false};
    bool invalidGrant{false};
    bool invalidClient{false};
    int httpStatus{0};
    QString errorCode;
    QString errorMessage;
};

struct ExtractedOAuthCredentials {
    QString email;
    QString accessToken;
    QString refreshToken;
    int64_t expiresAt{0};
    QString clientId;
    QString clientSecret;
};

struct TokenFetchResult {
    QString accessToken;
    bool isSuccess{false};
    bool requiresSignIn{false};
    QString errorMessage;
};

class OAuthCredentialReader {
public:
    explicit OAuthCredentialReader(QNetworkAccessManager *networkManager = nullptr);
    ~OAuthCredentialReader() = default;

    static QByteArray loadElectronMasterKey(const QString &agUserDir);
    static QByteArray decryptAes256Gcm(const QByteArray &key,
                                       const QByteArray &nonce,
                                       const QByteArray &ciphertext,
                                       const QByteArray &tag);
    static QByteArray unwrapBufferJsonIfNeeded(const QByteArray &payload);
    static QByteArray decryptSecretIfProtected(const QByteArray &payload,
                                               const QByteArray &masterKey = QByteArray());
    static QString extractEmailFromIdToken(const QString &jwt);
    static QString extractClientFromIdToken(const QString &jwt);
    static int64_t parseIsoExpiryEpoch(const QString &isoStr);
    static QVector<OAuthClientPair> oauthClientCandidates(const QString &preferredClientId = {},
                                                          const QString &preferredClientSecret = {});
    static QNetworkReply *requestTokenRefresh(QNetworkAccessManager &manager,
                                              const QString &refreshToken,
                                              const QString &clientId,
                                              const QString &clientSecret);
    static OAuthRefreshResult refreshOAuthTokenWithFallback(QNetworkAccessManager &manager,
                                                            const QString &refreshToken,
                                                            const QString &clientId = {},
                                                            const QString &clientSecret = {},
                                                            bool retryOnInvalidGrant = false,
                                                            int timeoutMs = 10000,
                                                            bool allowDefaultClient = false);

    static ExtractedOAuthCredentials readCredentialsFromUserDir(const QString &agUserDir);
    static ExtractedOAuthCredentials readCredentialsFromCliHome(const QString &geminiCliHome);

    TokenFetchResult getAccessToken(const QString &agUserDir,
                                    const QString &geminiCliHome,
                                    const QString &accountEmail);
    TokenFetchResult getAccessToken(const QString &agUserDir, const QString &accountEmail);
    void clearCache();

    static QString exchangeRefreshToken(QNetworkAccessManager *manager,
                                        const QString &refreshToken,
                                        const QString &clientId,
                                        const QString &clientSecret,
                                        int64_t &outExpiresAt,
                                        bool &outRequiresSignIn,
                                        QString *outError = nullptr);

private:
    struct CachedToken {
        QString email;
        QString accessToken;
        QString refreshToken;
        QString clientId;
        QString clientSecret;
        int64_t expiresAt{0};
    };

    QHash<QString, CachedToken> m_cache;
    QNetworkAccessManager *m_networkManager{nullptr};
    std::unique_ptr<QNetworkAccessManager> m_ownedManager;
};
