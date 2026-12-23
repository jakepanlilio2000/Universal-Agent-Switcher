#include "collectors/gemini/AntigravityQuotaClient.hpp"
#include "collectors/gemini/AntigravityPoller.hpp"
#include "core/QuotaPreferences.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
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
        if (profile.isCodex()) {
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
    // A fresh Save can keep the same refresh token and profile key. Suppress
    // retries only for the specific copy that Google already rejected.
    account.sourceTag = QCryptographicHash::hash(credentials->accessToken.toUtf8(), QCryptographicHash::Sha256);
    if (m_rejectedAccess.value(key) == account.sourceTag) {
        rejectAccess(account);
        return;
    }
    m_rejectedAccess.remove(key);
    const bool forceRenewal = rejectedTag == account.sourceTag;
    if (!forceRenewal) {
        const auto cached = m_access.constFind(key);
        if (cached != m_access.cend() && cached->expiresAt > now + 60) {
            requestQuota(account, cached->token);
            return;
        }
        // Sessions without OAuth client details can still use the access
        // token until it expires, including its final minute.
        const int margin = credentials->clientId.isEmpty() ? 0 : 60;
        if (!credentials->expiresAt || credentials->expiresAt > now + margin) {
            requestQuota(account, credentials->accessToken);
            return;
        }
    }

    // Never send a saved Antigravity refresh token under the folder
    // reader's default OAuth client. Only its own client may renew it.
    if (credentials->clientId.isEmpty()) {
        rejectAccess(account);
        return;
    }
    m_access.remove(key);
    account.renewed = true;
    auto *reply = OAuthCredentialReader::requestTokenRefresh(m_network, credentials->refreshToken,
                                                             credentials->clientId, credentials->clientSecret);
    watch(account, reply, [this, account](int status, const QByteArray &body) {
        const auto result = QJsonDocument::fromJson(body).object();
        const auto token = result.value(QStringLiteral("access_token")).toString();
        const auto seconds = result.value(QStringLiteral("expires_in")).toInteger(3600);
        if (status != 200 || token.isEmpty() || seconds <= 0) {
            if (status == 400 || status == 401 || status == 403) {
                rejectAccess(account);
            } else {
                fail(account, QStringLiteral("Could not renew Google access"));
            }
            return;
        }
        // Never replace desktop, CLI or vault sign-ins during a quota check.
        m_access.insert(account.savedKey, {token, QDateTime::currentSecsSinceEpoch() + std::min<qint64>(seconds, 86400)});
        requestQuota(account, token);
    });
}

void AntigravityQuotaClient::requestQuota(const Account &account, const QString &accessToken, Endpoint endpoint)
{
    if (accessToken.isEmpty() || accessToken.contains('\r') || accessToken.contains('\n')) {
        fail(account, QStringLiteral("Invalid sign-in"), true);
        return;
    }
    QString method;
    switch (endpoint) {
    case Endpoint::Summary: method = QStringLiteral("retrieveUserQuotaSummary"); break;
    case Endpoint::Quota: method = QStringLiteral("retrieveUserQuota"); break;
    case Endpoint::Models: method = QStringLiteral("fetchAvailableModels"); break;
    }
    QNetworkRequest request(QUrl(QStringLiteral("https://cloudcode-pa.googleapis.com/v1internal:") + method));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GeminiQuotaTray/1.0"));
    request.setRawHeader("Authorization", "Bearer " + accessToken.toUtf8());
    const QByteArray payload = endpoint == Endpoint::Summary && !account.savedKey.isEmpty()
        ? QByteArrayLiteral(R"({"project":"aicode-consumers"})") : QByteArrayLiteral("{}");
    watch(account, m_network.post(request, payload), [this, account, accessToken, endpoint](int status, const QByteArray &body) {
        if (status == 401 && !account.savedKey.isEmpty() && !account.renewed) {
            ProfileSnapshot profile;
            profile.accountEmail = account.email;
            profile.providerAccountId = account.savedKey;
            checkSaved(profile, account.sourceTag);
            return;
        }
        if (status == 401 || status == 403) {
            if (!account.savedKey.isEmpty()) {
                m_access.remove(account.savedKey);
                m_retryAfter.insert(account.savedKey, QDateTime::currentSecsSinceEpoch() + 300);
            }
            fail(account, QStringLiteral("Google declined quota access"), true);
            return;
        }
        const auto quotas = status == 200 ? AntigravityParser::parseQuotaSummary(body) : std::vector<QuotaModelItem>{};
        if (quotas.empty()) {
            if (endpoint != Endpoint::Models && (status == 200 || status == 400 || status == 404)) {
                requestQuota(account, accessToken, endpoint == Endpoint::Summary ? Endpoint::Quota : Endpoint::Models);
                return;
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
