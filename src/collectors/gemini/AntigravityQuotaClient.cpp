#include "collectors/gemini/AntigravityQuotaClient.hpp"
#include "collectors/gemini/AntigravityPoller.hpp"
#include "core/QuotaPreferences.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QTimer>
#include <algorithm>
#include <utility>

AntigravityQuotaClient::AntigravityQuotaClient(QuotaStore &store, QNetworkAccessManager &network,
                                               std::function<bool(const QString &)> isLive,
                                               std::unique_ptr<AntigravityBackend> backend)
    : m_store(store), m_network(network), m_isLive(std::move(isLive)),
      m_backend(std::move(backend)), m_folders(&network)
{
}

AntigravityQuotaClient::~AntigravityQuotaClient()
{
    stop();
}

void AntigravityQuotaClient::stop()
{
    const auto pending = std::exchange(m_pending, {});
    for (const auto &reply : pending) {
        if (reply) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }
    m_folders.clearCache();
    m_access.clear();
    m_retryAfter.clear();
    m_rejectedAccess.clear();
}

void AntigravityQuotaClient::refresh(const std::vector<ProfileSnapshot> &profiles)
{
    const bool savedEnabled = QuotaPreferences::load(m_store).refreshSavedAntigravity;
    const auto now = QDateTime::currentSecsSinceEpoch();
    QSet<QString> keys;
    for (const auto &profile : profiles) {
        if (!profile.isGemini()) {
            continue;
        }
        const auto &email = profile.accountEmail;
        const bool saved = savedEnabled && profile.hasAntigravitySignIn();
        if (saved) {
            keys.insert(profile.providerAccountId);
        }
        if (m_isLive(email) || m_pending.contains(email)) {
            continue;
        }

        if (saved) {
            if (m_retryAfter.value(profile.providerAccountId) <= now) {
                checkSaved(profile);
            }
            continue;
        }

        const Account account{email, {}};
        if (profile.agUserDir.isEmpty() && profile.geminiCliHome.isEmpty()) {
            if (profile.hasAntigravitySignIn()) {
                if (profile.syncState != QStringLiteral("idle") && profile.syncState != QStringLiteral("no_data")) {
                    m_store.set_profile_sync_status(email, QStringLiteral("idle"), 0, {});
                    emit quotasUpdated();
                }
            } else {
                fail(account, savedEnabled ? QStringLiteral("Save this account's Antigravity sign-in")
                                           : QStringLiteral("Configure folder or sign in"), true);
            }
            continue;
        }
        const auto token = m_folders.getAccessToken(profile.agUserDir, profile.geminiCliHome, email);
        if (!token.isSuccess || token.accessToken.isEmpty()) {
            fail(account, token.errorMessage.isEmpty() ? QStringLiteral("Could not refresh access") : token.errorMessage,
                 token.requiresSignIn);
        } else if (stillCurrent(account)) {
            requestQuota(account, token.accessToken);
        }
    }
    m_access.removeIf([&](auto it) { return !keys.contains(it.key()) || it.value().expiresAt <= now; });
    m_rejectedAccess.removeIf([&](auto it) { return !keys.contains(it.key()); });
    m_retryAfter.removeIf([&](auto it) { return !keys.contains(it.key()) || it.value() <= now; });
}

bool AntigravityQuotaClient::stillCurrent(const Account &account) const
{
    if (m_isLive(account.email)) {
        return false;
    }
    const auto profile = m_store.get_profile(account.email);
    if (!profile || profile->provider != QStringLiteral("gemini")) {
        return false;
    }
    const bool useSaved = profile->providerAccountId.startsWith(QStringLiteral("antigravity:")) &&
                          QuotaPreferences::load(m_store).refreshSavedAntigravity;
    return useSaved ? account.savedKey == profile->providerAccountId : account.savedKey.isEmpty();
}

void AntigravityQuotaClient::watch(const Account &account, QNetworkReply *reply, Callback finished)
{
    m_pending.insert(account.email, reply);
    QTimer::singleShot(10000, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this, [this, account, reply, finished = std::move(finished)] {
        m_pending.remove(account.email);
        reply->deleteLater();
        if (!stillCurrent(account)) {
            return;
        }
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError && status < 400) {
            status = 0;
        }
        if (status == 429 && !account.savedKey.isEmpty()) {
            const int wait = reply->rawHeader("Retry-After").toInt();
            m_retryAfter.insert(account.savedKey, QDateTime::currentSecsSinceEpoch() + std::clamp(wait, 60, 3600));
        }
        finished(status, reply->isOpen() ? reply->readAll() : QByteArray());
    });
}

void AntigravityQuotaClient::markSavedNeedsClientRefresh(const Account &account)
{
    // The saved refresh token is intact for Antigravity to renew on launch,
    // but this switcher has no OAuth client secret for headless background renewal.
    // Keep the last quota reading and mark idle rather than alarming with sign_in_required.
    m_access.remove(account.savedKey);
    m_rejectedAccess.insert(account.savedKey, account.sourceTag);
    const auto profile = m_store.get_profile(account.email);
    if (!profile || !stillCurrent(account)) {
        return;
    }
    const QString state = QStringLiteral("idle");
    const QString msg = QStringLiteral("Antigravity renews access when you switch to this account");
    if (profile->syncState != state || profile->syncError != msg) {
        m_store.set_profile_sync_status(account.email, state, 0, msg);
        emit quotasUpdated();
    }
}

void AntigravityQuotaClient::rejectAccess(const Account &account)
{
    m_access.remove(account.savedKey);
    m_rejectedAccess.insert(account.savedKey, account.sourceTag);
    fail(account, QStringLiteral("Refresh access in Antigravity and save this sign-in again"), true);
}

void AntigravityQuotaClient::checkSaved(const ProfileSnapshot &profile, const QByteArray &rejectedTag)
{
    const auto &key = profile.providerAccountId;
    Account account{profile.accountEmail, key};
    if (!stillCurrent(account)) {
        return;
    }
    const auto credentials = m_backend->savedCredentials(profile);
    if (!credentials) {
        m_access.remove(key);
        fail(account, QStringLiteral("Save this Antigravity sign-in again"), true);
        return;
    }
    const auto now = QDateTime::currentSecsSinceEpoch();
    // A fresh Save or live sync can keep the same refresh token and profile key.
    // Suppress retries only for the specific access token copy already handled.
    account.sourceTag = QCryptographicHash::hash(credentials->accessToken.toUtf8(), QCryptographicHash::Sha256);
    const auto candidates = OAuthCredentialReader::oauthClientCandidates(
        credentials->clientId, credentials->clientSecret);
    if (m_rejectedAccess.value(key) == account.sourceTag) {
        if (candidates.isEmpty()) {
            markSavedNeedsClientRefresh(account);
        } else {
            rejectAccess(account);
        }
        return;
    }
    m_rejectedAccess.remove(key);
    const bool forceRenewal = !rejectedTag.isEmpty() && rejectedTag == account.sourceTag;
    if (!forceRenewal) {
        const auto cached = m_access.constFind(key);
        if (cached != m_access.cend() && cached->expiresAt > now + 60) {
            requestQuota(account, cached->token);
            return;
        }
        // Renew proactively within 5 minutes of expiry when an OAuth client is available;
        // otherwise keep using the saved access token until it expires.
        const int margin = candidates.isEmpty() ? 0 : 300;
        if (!credentials->expiresAt || credentials->expiresAt > now + margin) {
            requestQuota(account, credentials->accessToken);
            return;
        }
    }

    if (credentials->refreshToken.trimmed().isEmpty()) {
        rejectAccess(account);
        return;
    }
    if (candidates.isEmpty()) {
        markSavedNeedsClientRefresh(account);
        return;
    }
    m_access.remove(key);
    account.renewed = true;
    renewSavedToken(std::move(account), *credentials, candidates, 0);
}

QString AntigravityQuotaClient::persistRenewedSavedToken(const Account &account,
                                                         const QString &accessToken,
                                                         int64_t expiresAt,
                                                         const QString &rotatedRefreshToken)
{
    if (account.savedKey.isEmpty()) {
        return account.savedKey;
    }
    QLockFile lock(m_store.databasePath() + QStringLiteral(".antigravity.lock"));
    if (!lock.tryLock()) {
        return account.savedKey;
    }
    // Only update our own saved vault entry (never touch Antigravity's active credential).
    // Verify the saved copy still matches the access token we started refreshing from so a
    // concurrent fresh Save or live sync is never overwritten by an older in-flight refresh.
    ProfileSnapshot probeProfile;
    probeProfile.accountEmail = account.email;
    probeProfile.provider = QStringLiteral("gemini");
    probeProfile.providerAccountId = account.savedKey;
    const auto currentCreds = m_backend->savedCredentials(probeProfile);
    if (!currentCreds ||
        (!account.sourceTag.isEmpty() &&
         QCryptographicHash::hash(currentCreds->accessToken.toUtf8(), QCryptographicHash::Sha256) != account.sourceTag)) {
        return account.savedKey;
    }
    QByteArray currentSaved;
    if (!m_backend->read(account.savedKey, currentSaved) || currentSaved.isEmpty()) {
        return account.savedKey;
    }
    const QByteArray updatedBytes = AntigravitySwitcher::updateSessionTokenJson(
        currentSaved, accessToken, expiresAt, rotatedRefreshToken);
    if (updatedBytes.isEmpty()) {
        return account.savedKey;
    }

    QString finalKey = account.savedKey;
    if (!rotatedRefreshToken.trimmed().isEmpty()) {
        const auto id = QCryptographicHash::hash(
            account.email.trimmed().toLower().toUtf8() + '\0' + rotatedRefreshToken.trimmed().toUtf8(),
            QCryptographicHash::Sha256);
        finalKey = QStringLiteral("antigravity:") + QString::fromLatin1(id.toHex());
    }

    QByteArray verify;
    if (finalKey == account.savedKey) {
        m_backend->write(account.savedKey, updatedBytes);
        return account.savedKey;
    }

    QByteArray previousNew;
    if (!m_backend->read(finalKey, previousNew) || !m_backend->write(finalKey, updatedBytes) ||
        !m_backend->read(finalKey, verify) || verify != updatedBytes) {
        return account.savedKey;
    }
    QString oldKey;
    if (!m_store.save_antigravity_signin(account.email, finalKey, oldKey)) {
        m_backend->write(finalKey, previousNew);
        return account.savedKey;
    }
    if (oldKey.startsWith(QStringLiteral("antigravity:")) && oldKey != finalKey) {
        m_backend->write(oldKey, {});
    }
    return finalKey;
}

void AntigravityQuotaClient::renewSavedToken(Account account,
                                             const ExtractedOAuthCredentials &credentials,
                                             const QVector<OAuthClientPair> &candidates,
                                             int candidateIndex)
{
    if (candidateIndex < 0 || candidateIndex >= candidates.size()) {
        rejectAccess(account);
        return;
    }
    const auto &pair = candidates[candidateIndex];
    auto *reply = OAuthCredentialReader::requestTokenRefresh(
        m_network, credentials.refreshToken, pair.clientId, pair.clientSecret);
    watch(account, reply, [this, account, credentials, candidates, candidateIndex](int status, const QByteArray &body) mutable {
        const auto result = QJsonDocument::fromJson(body).object();
        const auto token = result.value(QStringLiteral("access_token")).toString().trimmed();
        const auto seconds = result.value(QStringLiteral("expires_in")).toInteger(3600);
        if (status == 200 && !token.isEmpty() && seconds > 0) {
            const int64_t newExpiresAt = QDateTime::currentSecsSinceEpoch() + std::min<qint64>(seconds, 86400);
            const QString rotatedRefresh = result.value(QStringLiteral("refresh_token")).toString().trimmed();
            const QString finalKey = persistRenewedSavedToken(account, token, newExpiresAt, rotatedRefresh);
            account.savedKey = finalKey;
            account.sourceTag = QCryptographicHash::hash(token.toUtf8(), QCryptographicHash::Sha256);
            m_access.insert(finalKey, {token, newExpiresAt});
            requestQuota(account, token);
            return;
        }

        const QString errorCode = result.value(QStringLiteral("error")).toString().trimmed().toLower();
        if (errorCode == QStringLiteral("invalid_client") || errorCode == QStringLiteral("unauthorized_client")) {
            if (candidateIndex + 1 < candidates.size()) {
                renewSavedToken(std::move(account), credentials, candidates, candidateIndex + 1);
            } else {
                // Client secret mismatch means headless renewal isn't available here,
                // not that the user's Antigravity sign-in is revoked.
                markSavedNeedsClientRefresh(account);
            }
            return;
        }
        if (errorCode == QStringLiteral("invalid_grant") || status == 401 || status == 403 ||
            (status == 400 && errorCode != QStringLiteral("invalid_request"))) {
            rejectAccess(account);
        } else {
            fail(account, QStringLiteral("Could not renew Google access"));
        }
    });
}

void AntigravityQuotaClient::requestQuota(const Account &account, const QString &accessToken, Endpoint endpoint)
{
    if (accessToken.isEmpty() || accessToken.contains('\r') || accessToken.contains('\n')) {
        fail(account, QStringLiteral("Invalid sign-in"), true);
        return;
    }
    QString urlStr;
    QString userAgent = QStringLiteral("GeminiQuotaTray/1.0");
    switch (endpoint) {
    case Endpoint::Summary:
        urlStr = QStringLiteral("https://cloudcode-pa.googleapis.com/v1internal:retrieveUserQuotaSummary");
        break;
    case Endpoint::Quota:
        urlStr = QStringLiteral("https://cloudcode-pa.googleapis.com/v1internal:retrieveUserQuota");
        break;
    case Endpoint::DailyModels:
        urlStr = QStringLiteral("https://daily-cloudcode-pa.googleapis.com/v1internal:fetchAvailableModels");
        userAgent = QStringLiteral("antigravity");
        break;
    case Endpoint::Models:
        urlStr = QStringLiteral("https://cloudcode-pa.googleapis.com/v1internal:fetchAvailableModels");
        userAgent = QStringLiteral("antigravity");
        break;
    }
    QNetworkRequest request{QUrl(urlStr)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent);
    request.setRawHeader("Authorization", "Bearer " + accessToken.toUtf8());
    const QByteArray payload = endpoint == Endpoint::Summary && !account.savedKey.isEmpty()
        ? QByteArrayLiteral(R"({"project":"aicode-consumers"})") : QByteArrayLiteral("{}");

    auto nextEndpoint = [](Endpoint ep) -> std::optional<Endpoint> {
        switch (ep) {
        case Endpoint::Summary: return Endpoint::Quota;
        case Endpoint::Quota: return Endpoint::DailyModels;
        case Endpoint::DailyModels: return Endpoint::Models;
        case Endpoint::Models: return std::nullopt;
        }
        return std::nullopt;
    };

    watch(account, m_network.post(request, payload), [this, account, accessToken, endpoint, nextEndpoint](int status, const QByteArray &body) {
        if (status == 401 && !account.savedKey.isEmpty() && !account.renewed) {
            ProfileSnapshot profile;
            profile.accountEmail = account.email;
            profile.providerAccountId = account.savedKey;
            checkSaved(profile, account.sourceTag);
            return;
        }
        if (status == 401) {
            if (!account.savedKey.isEmpty()) {
                m_access.remove(account.savedKey);
                m_retryAfter.insert(account.savedKey, QDateTime::currentSecsSinceEpoch() + 300);
            }
            fail(account, QStringLiteral("Google declined quota access"), true);
            return;
        }
        if (status == 403) {
            if (const auto next = nextEndpoint(endpoint)) {
                requestQuota(account, accessToken, *next);
                return;
            }
            if (!account.savedKey.isEmpty()) {
                m_access.remove(account.savedKey);
                m_retryAfter.insert(account.savedKey, QDateTime::currentSecsSinceEpoch() + 300);
            }
            fail(account, QStringLiteral("Google declined quota access"), true);
            return;
        }
        const auto quotas = status == 200 ? AntigravityParser::parseQuotaSummary(body) : std::vector<QuotaModelItem>{};
        if (quotas.empty()) {
            const bool canAdvance = (status == 200 || status == 400 || status == 404 ||
                                     (endpoint == Endpoint::DailyModels && (status == 0 || status >= 500)));
            if (canAdvance) {
                if (const auto next = nextEndpoint(endpoint)) {
                    requestQuota(account, accessToken, *next);
                    return;
                }
            }
            fail(account, status == 200 ? QStringLiteral("No quota data returned") :
                          status == 0 ? QStringLiteral("Quota request failed") :
                                        QStringLiteral("Quota request failed (HTTP %1)").arg(status));
            return;
        }
        const auto now = QDateTime::currentSecsSinceEpoch();
        std::vector<AntigravityQuotaRecord> records;
        records.reserve(quotas.size());
        for (const auto &q : quotas) {
            records.push_back({account.email, q.modelGroup, q.windowType, q.poolGroup, q.remainingFraction, q.resetTimeIso, now});
        }
        if (!m_store.replace_antigravity_quotas(account.email, records)) {
            fail(account, QStringLiteral("Could not save quota data"));
            return;
        }
        const auto tier = AntigravityParser::parsePlanTier(body);
        if (!tier.isEmpty()) {
            m_store.set_profile_detected_tier(account.email, tier);
        }
        m_store.set_profile_sync_status(account.email, QStringLiteral("background"), now, {});
        emit quotasUpdated();
    });
}

void AntigravityQuotaClient::fail(const Account &account, const QString &error, bool signIn)
{
    const auto profile = m_store.get_profile(account.email);
    if (!profile || !stillCurrent(account)) {
        return;
    }
    const bool needsSetup = signIn && account.savedKey.isEmpty() && profile->agUserDir.isEmpty() &&
                            profile->geminiCliHome.isEmpty() &&
                            QuotaPreferences::load(m_store).refreshSavedAntigravity;
    const bool idle = signIn && account.savedKey.isEmpty() && profile->lastSyncedEpoch > 0 && !needsSetup;
    const auto state = idle ? QStringLiteral("idle") : signIn ? QStringLiteral("sign_in_required") : QStringLiteral("sync_error");
    const auto message = idle ? QString() : error;
    if (profile->syncState != state || profile->syncError != message) {
        m_store.set_profile_sync_status(account.email, state, 0, message);
        emit quotasUpdated();
    }
}
