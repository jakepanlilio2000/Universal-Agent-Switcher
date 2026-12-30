#include "collectors/codex/CodexUsageClient.hpp"
#include "core/DefaultPaths.hpp"
#include "core/QuotaPreferences.hpp"

#include <QDateTime>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>

namespace {

constexpr const char *kCodexOAuthClientId = "app_EMoamEEZ73f0CkXaXp7hrann";
constexpr const char *kOpenAiTokenEndpoint = "https://auth.openai.com/oauth/token";
constexpr const char *kAccountsCheckEndpoint = "https://chatgpt.com/backend-api/wham/accounts/check";
constexpr const char *kUsageEndpoint = "https://chatgpt.com/backend-api/wham/usage";

QString codexLockPath(const QString &root = DefaultPaths::codexProfilesRootDir())
{
    QDir().mkpath(root);
    return QDir(root).filePath(QStringLiteral(".account-switch.lock"));
}

bool sameCodexLogin(const CodexAuthSnapshot &first, const CodexAuthSnapshot &second)
{
    if (first.accountId.compare(second.accountId, Qt::CaseInsensitive) != 0) {
        return false;
    }
    if (!first.userId.isEmpty() && !second.userId.isEmpty()) {
        return first.userId == second.userId;
    }
    if (!first.email.isEmpty() && !second.email.isEmpty()) {
        return first.email.compare(second.email, Qt::CaseInsensitive) == 0;
    }
    return first.accessToken == second.accessToken ||
        (!first.refreshToken.isEmpty() && first.refreshToken == second.refreshToken);
}

bool isNewerCodexLogin(const CodexAuthSnapshot &candidate, const CodexAuthSnapshot &current)
{
    return candidate.lastRefreshMs > current.lastRefreshMs ||
           (candidate.lastRefreshMs == current.lastRefreshMs &&
            candidate.expiresAtEpoch > current.expiresAtEpoch);
}

bool isCodexTeamPlan(const QString &plan)
{
    const auto tier = QuotaStore::normalize_tier(plan);
    return tier == QStringLiteral("team") || tier == QStringLiteral("business");
}

int64_t parseIsoEpoch(const QString &isoStr)
{
    if (isoStr.trimmed().isEmpty()) {
        return 0;
    }
    const QDateTime dt = QDateTime::fromString(isoStr.trimmed(), Qt::ISODateWithMs);
    if (dt.isValid()) {
        return dt.toUTC().toSecsSinceEpoch();
    }
    const QDateTime dtNoMs = QDateTime::fromString(isoStr.trimmed(), Qt::ISODate);
    if (dtNoMs.isValid()) {
        return dtNoMs.toUTC().toSecsSinceEpoch();
    }
    return 0;
}

QString epochToIsoUtc(int64_t epochSecs)
{
    if (epochSecs <= 0) {
        return QString();
    }
    return QDateTime::fromSecsSinceEpoch(epochSecs, Qt::UTC).toString(Qt::ISODate);
}

CodexRateLimitWindow parseApiWindow(const QJsonObject &winObj, int64_t nowEpoch)
{
    CodexRateLimitWindow win;
    if (!winObj.value(QStringLiteral("used_percent")).isDouble()) {
        return win;
    }
    const double usedPct = std::clamp(winObj.value(QStringLiteral("used_percent")).toDouble(0.0), 0.0, 100.0);
    win.remainingFraction = std::clamp((100.0 - usedPct) / 100.0, 0.0, 1.0);
    win.limitWindowSeconds = winObj.value(QStringLiteral("limit_window_seconds")).toInt(0);
    win.resetAfterSeconds = winObj.value(QStringLiteral("reset_after_seconds")).toInt(0);
    win.resetAtEpoch = static_cast<int64_t>(winObj.value(QStringLiteral("reset_at")).toDouble(0.0));
    if (win.resetAtEpoch <= 0 && win.resetAfterSeconds > 0 && nowEpoch > 0) {
        win.resetAtEpoch = nowEpoch + win.resetAfterSeconds;
    }
    win.resetTimeIso = epochToIsoUtc(win.resetAtEpoch);
    win.hasData = true;
    return win;
}

CodexRateLimitWindow parseRolloutWindow(const QJsonObject &winObj, int64_t observedEpoch)
{
    CodexRateLimitWindow win;
    if (!winObj.value(QStringLiteral("used_percent")).isDouble()) {
        return win;
    }
    const double usedPct = std::clamp(winObj.value(QStringLiteral("used_percent")).toDouble(0.0), 0.0, 100.0);
    win.remainingFraction = std::clamp((100.0 - usedPct) / 100.0, 0.0, 1.0);
    const int windowMins = winObj.value(QStringLiteral("window_minutes")).toInt(0);
    win.limitWindowSeconds = windowMins > 0 ? (windowMins * 60) : 0;
    win.resetAtEpoch = static_cast<int64_t>(winObj.value(QStringLiteral("resets_at")).toDouble(0.0));
    if (win.resetAtEpoch > 0 && observedEpoch > 0 && win.resetAtEpoch > observedEpoch) {
        win.resetAfterSeconds = static_cast<int>(win.resetAtEpoch - observedEpoch);
    }
    win.resetTimeIso = epochToIsoUtc(win.resetAtEpoch);
    win.hasData = true;
    return win;
}

void assignWindows(const CodexRateLimitWindow &primary, const CodexRateLimitWindow &secondary,
                   CodexRateLimitWindow &hours, CodexRateLimitWindow &days)
{
    // Either source can put a 7-day limit first, especially for a single-window plan.
    hours = {};
    days = {};
    for (const auto *window : {&primary, &secondary}) {
        if (!window->hasData) {
            continue;
        }
        const bool longWindow = window->limitWindowSeconds > 86400 ||
                                (window == &secondary && window->limitWindowSeconds <= 0);
        auto &slot = longWindow ? days : hours;
        if (!slot.hasData || window->remainingFraction < slot.remainingFraction) {
            slot = *window;
        }
    }
}

bool writeBytesAtomically(const QString &filePath, const QByteArray &bytes)
{
    const QFileInfo fi(filePath);
    QDir().mkpath(fi.absolutePath());
    QSaveFile saveFile(filePath);
    if (!saveFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
#ifndef Q_OS_WIN
    if (!saveFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        saveFile.cancelWriting();
        return false;
    }
#endif
    if (saveFile.write(bytes) != bytes.size()) {
        saveFile.cancelWriting();
        return false;
    }
    return saveFile.commit();
}

bool performHttpGet(QNetworkAccessManager &mgr,
                    const QUrl &url,
                    const QString &accessToken,
                    const QString &accountIdHeader,
                    int timeoutMs,
                    int &outStatusCode,
                    QByteArray &outBody,
                    QString &outError)
{
    QNetworkRequest req(url);
    req.setRawHeader("Authorization", QStringLiteral("Bearer %1").arg(accessToken).toUtf8());
    req.setRawHeader("User-Agent", "codex-cli/0.171.0");
    req.setRawHeader("Accept", "application/json");
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    if (!accountIdHeader.trimmed().isEmpty()) {
        req.setRawHeader("ChatGPT-Account-Id", accountIdHeader.trimmed().toUtf8());
    }

    QNetworkReply *reply = mgr.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, reply, &QNetworkReply::abort);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();

    outStatusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    outBody = reply->readAll();
    const bool ok = (reply->error() == QNetworkReply::NoError) && (outStatusCode >= 200 && outStatusCode < 300);
    if (!ok) {
        outError = timer.isActive()
            ? reply->errorString()
            : QStringLiteral("Request timed out");
    }
    reply->deleteLater();
    return ok;
}

bool refreshCodexToken(QNetworkAccessManager &mgr,
                       CodexAuthSnapshot &auth,
                       QString &outError,
                       bool &outRequiresSignIn)
{
    outRequiresSignIn = false;
    outError.clear();
    if (auth.refreshToken.trimmed().isEmpty()) {
        outRequiresSignIn = true;
        outError = QStringLiteral("Codex refresh token missing; sign in again.");
        return false;
    }

    QLockFile credentialLock(codexLockPath());
    if (!credentialLock.tryLock()) {
        outError = QStringLiteral("Codex accounts are being updated. Try again.");
        return false;
    }
    QFile savedAuth(auth.authFilePath);
    if (!savedAuth.open(QIODevice::ReadOnly)) {
        outError = QStringLiteral("Could not read the saved Codex login.");
        return false;
    }
    const QByteArray originalBytes = savedAuth.readAll();
    savedAuth.close();
    const auto original = CodexParser::parseAuthJsonBytes(originalBytes);
    if (!original.valid || CodexParser::profileKey(original) != CodexParser::profileKey(auth)
        || original.refreshToken != auth.refreshToken || original.accessToken != auth.accessToken) {
        outError = QStringLiteral("The Codex login changed. Refresh again.");
        return false;
    }

    QUrlQuery postData;
    postData.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
    postData.addQueryItem(QStringLiteral("refresh_token"), auth.refreshToken);
    postData.addQueryItem(QStringLiteral("client_id"), QString::fromLatin1(kCodexOAuthClientId));

    QNetworkRequest req(QUrl(QString::fromLatin1(kOpenAiTokenEndpoint)));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    req.setRawHeader("Accept", "application/json");

    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    // A literal plus in form data would otherwise be decoded as a space.
    QNetworkReply *reply = mgr.post(req, postData.toString(QUrl::FullyEncoded).toUtf8().replace("+", "%2B"));
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, reply, &QNetworkReply::abort);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(10000);
    loop.exec();

    const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray respBytes = reply->readAll();
    const QString netErr = reply->errorString();
    const auto replyErr = reply->error();
    reply->deleteLater();

    // Codex itself can rotate credentials while our request is in flight.
    if (!savedAuth.open(QIODevice::ReadOnly)) {
        outError = QStringLiteral("Could not recheck the saved Codex login.");
        return false;
    }
    const QByteArray currentBytes = savedAuth.readAll();
    savedAuth.close();
    if (currentBytes != originalBytes) {
        const auto current = CodexParser::parseAuthJsonBytes(currentBytes, auth.authFilePath, auth.profileDir, auth.isActiveHome);
        if (current.valid && CodexParser::profileKey(current) == CodexParser::profileKey(original)
            && isNewerCodexLogin(current, original)) {
            auth = current;
            return true;
        }
        outError = QStringLiteral("The Codex login changed. Refresh again.");
        return false;
    }

    if (replyErr != QNetworkReply::NoError || statusCode < 200 || statusCode >= 300) {
        const auto error = QJsonDocument::fromJson(respBytes).object().value(QStringLiteral("error"));
        const auto code = error.isString() ? error.toString() : error.toObject().value(QStringLiteral("code")).toString();
        if (statusCode == 401 || ((statusCode == 400 || statusCode == 403) &&
            (code == QStringLiteral("invalid_grant") || code == QStringLiteral("refresh_token_expired")
             || code == QStringLiteral("refresh_token_reused") || code == QStringLiteral("refresh_token_invalidated")))) {
            outRequiresSignIn = true;
            outError = QStringLiteral("Codex session expired; sign in again.");
        } else {
            outError = netErr.isEmpty() ? QStringLiteral("HTTP %1").arg(statusCode) : netErr;
        }
        return false;
    }

    const QJsonDocument doc = QJsonDocument::fromJson(respBytes);
    if (!doc.isObject()) {
        outError = QStringLiteral("Invalid OAuth token response.");
        return false;
    }

    const QJsonObject respObj = doc.object();
    const QString newAccess = respObj.value(QStringLiteral("access_token")).toString().trimmed();
    if (newAccess.isEmpty()) {
        outError = QStringLiteral("OAuth response missing access token.");
        return false;
    }
    const QString newRefresh = respObj.value(QStringLiteral("refresh_token")).toString().trimmed();
    const QString newIdToken = respObj.value(QStringLiteral("id_token")).toString().trimmed();
    QJsonObject root = QJsonDocument::fromJson(originalBytes).object();
    QJsonObject tokensObj = root.value(QStringLiteral("tokens")).toObject();
    tokensObj.insert(QStringLiteral("access_token"), newAccess);
    if (!newRefresh.isEmpty()) {
        tokensObj.insert(QStringLiteral("refresh_token"), newRefresh);
    }
    if (!newIdToken.isEmpty()) {
        tokensObj.insert(QStringLiteral("id_token"), newIdToken);
    }
    root.insert(QStringLiteral("tokens"), tokensObj);
    root.insert(QStringLiteral("last_refresh"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    const QByteArray serialized = QJsonDocument(root).toJson(QJsonDocument::Indented);
    const auto refreshed = CodexParser::parseAuthJsonBytes(serialized, auth.authFilePath, auth.profileDir, auth.isActiveHome);
    if (!refreshed.valid || CodexParser::profileKey(refreshed) != CodexParser::profileKey(original)) {
        outError = QStringLiteral("The refreshed Codex credentials belong to a different profile. Sign in again.");
        outRequiresSignIn = true;
        return false;
    }
    if (!writeBytesAtomically(auth.authFilePath, serialized)) {
        outError = QStringLiteral("Could not save the refreshed Codex login.");
        return false;
    }

    auth = refreshed;
    if (auth.isActiveHome) {
        const auto profilePath = QDir(CodexParser::profileDirectory(CodexParser::profileKey(auth))).filePath(QStringLiteral("auth.json"));
        QFile backup(profilePath);
        if (!backup.exists() || (backup.open(QIODevice::ReadOnly) && backup.readAll() == originalBytes)) {
            backup.close();
            writeBytesAtomically(profilePath, serialized);
        }
    }
    return true;
}

QString resolveCodexProfileFilePath(const QString &profileDir)
{
    if (profileDir.trimmed().isEmpty()) {
        return QString();
    }
    return QDir::toNativeSeparators(QDir::cleanPath(profileDir.trimmed()) + QStringLiteral("/auth.json"));
}

QByteArray readSavedLogin(const QString &targetProfileDir, const QString &targetProfileKey, const QString &profilesRoot)
{
    QByteArray bytesForLogin;
    CodexAuthSnapshot newest;
    QStringList dirs{CodexParser::profileDirectory(targetProfileKey, profilesRoot), targetProfileDir,
        CodexParser::profileDirectory(targetProfileKey.section(QLatin1Char(':'), 0, 1), profilesRoot)};
    dirs.removeDuplicates();
    for (const auto &dir : dirs) {
        if (dir.trimmed().isEmpty()) {
            continue;
        }
        QFile file(resolveCodexProfileFilePath(dir));
        if (!file.open(QIODevice::ReadOnly)) {
            continue;
        }
        const QByteArray bytes = file.readAll();
        const auto auth = CodexParser::parseAuthJsonBytes(bytes);
        if (auth.valid && CodexParser::profileKey(auth) == targetProfileKey.toLower()
            && (!newest.valid || isNewerCodexLogin(auth, newest))) {
            newest = auth;
            bytesForLogin = bytes;
        }
    }
    return bytesForLogin;
}

}

QByteArray CodexParser::decodeJwtPayload(const QString &jwt)
{
    const QStringList parts = jwt.trimmed().split(QLatin1Char('.'));
    if (parts.size() < 2) {
        return {};
    }
    const QByteArray b64 = parts[1].toLatin1();
    const auto res = QByteArray::fromBase64Encoding(b64, QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    if (res.decodingStatus == QByteArray::Base64DecodingStatus::Ok) {
        return res.decoded;
    }
    return {};
}

CodexAuthSnapshot CodexParser::parseAuthJsonBytes(const QByteArray &bytes,
                                                  const QString &sourcePath,
                                                  const QString &profileDir,
                                                  bool isActiveHome)
{
    CodexAuthSnapshot out;
    out.authFilePath = sourcePath;
    out.profileDir = profileDir;
    out.isActiveHome = isActiveHome;

    const QJsonDocument doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject()) {
        return out;
    }

    const QJsonObject root = doc.object();
    out.authMode = root.value(QStringLiteral("auth_mode")).toString().trimmed();
    const QString lastRefreshStr = root.value(QStringLiteral("last_refresh")).toString().trimmed();
    QDateTime refreshedAt = QDateTime::fromString(lastRefreshStr, Qt::ISODateWithMs);
    if (!refreshedAt.isValid()) {
        refreshedAt = QDateTime::fromString(lastRefreshStr, Qt::ISODate);
    }
    out.lastRefreshMs = refreshedAt.isValid() ? refreshedAt.toMSecsSinceEpoch() : 0;

    const QJsonObject tokens = root.value(QStringLiteral("tokens")).toObject();
    out.accessToken = tokens.value(QStringLiteral("access_token")).toString().trimmed();
    out.refreshToken = tokens.value(QStringLiteral("refresh_token")).toString().trimmed();
    out.accountId = tokens.value(QStringLiteral("account_id")).toString().trimmed();
    const QString idToken = tokens.value(QStringLiteral("id_token")).toString().trimmed();

    if (!idToken.isEmpty()) {
        const QByteArray idPayload = decodeJwtPayload(idToken);
        const QJsonDocument idDoc = QJsonDocument::fromJson(idPayload);
        if (idDoc.isObject()) {
            const QJsonObject idObj = idDoc.object();
            const QString idEmail = idObj.value(QStringLiteral("email")).toString().trimmed();
            if (!idEmail.isEmpty()) {
                out.email = idEmail;
            }
            const QJsonObject authClaim = idObj.value(QStringLiteral("https://api.openai.com/auth")).toObject();
            if (out.accountId.isEmpty()) {
                out.accountId = authClaim.value(QStringLiteral("chatgpt_account_id")).toString().trimmed();
            }
            out.userId = authClaim.value(QStringLiteral("chatgpt_user_id")).toString().trimmed();
            if (out.userId.isEmpty()) {
                out.userId = authClaim.value(QStringLiteral("user_id")).toString().trimmed();
            }
            if (out.email.isEmpty()) {
                out.email = idObj.value(QStringLiteral("https://api.openai.com/profile")).toObject()
                    .value(QStringLiteral("email")).toString().trimmed();
            }
            out.planType = authClaim.value(QStringLiteral("chatgpt_plan_type")).toString().trimmed().toLower();
            const QJsonArray orgs = authClaim.value(QStringLiteral("organizations")).toArray();
            for (const QJsonValue &orgVal : orgs) {
                const QJsonObject orgObj = orgVal.toObject();
                const QString title = orgObj.value(QStringLiteral("title")).toString().trimmed();
                if (orgObj.value(QStringLiteral("is_default")).toBool(false) && !title.isEmpty()) {
                    out.defaultOrgTitle = title;
                    break;
                }
                if (out.defaultOrgTitle.isEmpty() && !title.isEmpty()) {
                    out.defaultOrgTitle = title;
                }
            }
        }
    }

    if (!out.accessToken.isEmpty()) {
        const QByteArray accPayload = decodeJwtPayload(out.accessToken);
        const QJsonDocument accDoc = QJsonDocument::fromJson(accPayload);
        if (accDoc.isObject()) {
            const QJsonObject accObj = accDoc.object();
            out.expiresAtEpoch = static_cast<int64_t>(accObj.value(QStringLiteral("exp")).toDouble(0.0));
            const QJsonObject authClaim = accObj.value(QStringLiteral("https://api.openai.com/auth")).toObject();
            if (out.accountId.isEmpty()) {
                out.accountId = authClaim.value(QStringLiteral("chatgpt_account_id")).toString().trimmed();
            }
            if (out.userId.isEmpty()) {
                out.userId = authClaim.value(QStringLiteral("chatgpt_user_id")).toString().trimmed();
                if (out.userId.isEmpty()) {
                    out.userId = authClaim.value(QStringLiteral("user_id")).toString().trimmed();
                }
            }
            if (out.planType.isEmpty()) {
                out.planType = authClaim.value(QStringLiteral("chatgpt_plan_type")).toString().trimmed().toLower();
            }
            if (out.email.isEmpty()) {
                const QJsonObject profileClaim = accObj.value(QStringLiteral("https://api.openai.com/profile")).toObject();
                out.email = profileClaim.value(QStringLiteral("email")).toString().trimmed();
            }
        }
    }

    out.valid = !out.accessToken.isEmpty() && !out.accountId.isEmpty();
    return out;
}

std::vector<CodexDiscoveredAccount> CodexParser::parseAccountsCheckJson(const QByteArray &bytes)
{
    std::vector<CodexDiscoveredAccount> result;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject()) {
        return result;
    }

    const QJsonObject root = doc.object();
    const QString defaultAccountId = root.value(QStringLiteral("default_account_id")).toString().trimmed();
    QSet<QString> seenIds;

    auto appendObj = [&](const QJsonObject &obj, const QString &fallbackKey) {
        if (obj.value(QStringLiteral("is_deactivated")).toBool(false)) {
            return;
        }
        const QString aid = !obj.value(QStringLiteral("id")).toString().trimmed().isEmpty()
            ? obj.value(QStringLiteral("id")).toString().trimmed()
            : (!obj.value(QStringLiteral("account_id")).toString().trimmed().isEmpty()
                   ? obj.value(QStringLiteral("account_id")).toString().trimmed()
                   : fallbackKey.trimmed());
        if (aid.isEmpty() || aid.compare(QStringLiteral("default"), Qt::CaseInsensitive) == 0) {
            return;
        }
        const QString aidLower = aid.toLower();
        if (seenIds.contains(aidLower)) {
            return;
        }
        seenIds.insert(aidLower);

        CodexDiscoveredAccount acc;
        acc.accountId = aid;
        acc.userId = obj.value(QStringLiteral("account_user_id")).toString().trimmed();
        acc.email = obj.value(QStringLiteral("email")).toString().trimmed();
        acc.structure = obj.value(QStringLiteral("structure")).toString().trimmed().toLower();
        acc.planType = obj.value(QStringLiteral("plan_type")).toString().trimmed().toLower();
        acc.name = obj.value(QStringLiteral("name")).toString().trimmed();
        acc.role = obj.value(QStringLiteral("account_user_role")).toString().trimmed();
        acc.isDeactivated = false;
        acc.isDefault = (!defaultAccountId.isEmpty() && aid.compare(defaultAccountId, Qt::CaseInsensitive) == 0);
        if (acc.structure.isEmpty()) {
            acc.structure = (acc.planType == QStringLiteral("team") ||
                             acc.planType == QStringLiteral("enterprise") ||
                             acc.planType == QStringLiteral("business") ||
                             !acc.name.isEmpty())
                ? QStringLiteral("workspace")
                : QStringLiteral("personal");
        }
        result.push_back(std::move(acc));
    };

    const QJsonValue accountsVal = root.value(QStringLiteral("accounts"));
    if (accountsVal.isArray()) {
        const QJsonArray arr = accountsVal.toArray();
        for (const QJsonValue &v : arr) {
            const QJsonObject item = v.toObject();
            const QJsonObject accObj = item.contains(QStringLiteral("account")) ? item.value(QStringLiteral("account")).toObject() : item;
            appendObj(accObj, QString());
        }
    } else if (accountsVal.isObject()) {
        const QJsonObject mapObj = accountsVal.toObject();
        for (auto it = mapObj.constBegin(); it != mapObj.constEnd(); ++it) {
            if (!it.value().isObject()) {
                continue;
            }
            const QJsonObject entryObj = it.value().toObject();
            const QJsonObject accObj = entryObj.contains(QStringLiteral("account")) ? entryObj.value(QStringLiteral("account")).toObject() : entryObj;
            appendObj(accObj, it.key());
        }
    }

    return result;
}

CodexUsageReport CodexParser::parseUsageJson(const QByteArray &bytes, int64_t nowEpoch)
{
    CodexUsageReport report;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject()) {
        return report;
    }

    const int64_t effectiveNow = nowEpoch > 0 ? nowEpoch : QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    const QJsonObject root = doc.object();
    report.accountId = root.value(QStringLiteral("account_id")).toString().trimmed();
    report.userId = root.value(QStringLiteral("user_id")).toString().trimmed();
    report.email = root.value(QStringLiteral("email")).toString().trimmed();
    report.planType = root.value(QStringLiteral("plan_type")).toString().trimmed().toLower();
    report.rateLimitReachedType = root.value(QStringLiteral("rate_limit_reached_type")).toString().trimmed();
    report.observedEpoch = effectiveNow;

    const QJsonObject rateLimit = root.value(QStringLiteral("rate_limit")).toObject();
    if (!rateLimit.isEmpty()) {
        report.allowed = rateLimit.value(QStringLiteral("allowed")).toBool(true);
        report.limitReached = rateLimit.value(QStringLiteral("limit_reached")).toBool(false);

        const CodexRateLimitWindow p = parseApiWindow(rateLimit.value(QStringLiteral("primary_window")).toObject(), effectiveNow);
        const CodexRateLimitWindow s = parseApiWindow(rateLimit.value(QStringLiteral("secondary_window")).toObject(), effectiveNow);

        assignWindows(p, s, report.primary, report.secondary);
        report.valid = report.primary.hasData || report.secondary.hasData;
    }

    return report;
}

CodexSessionRateLimitSnapshot CodexParser::parseRolloutContent(const QByteArray &jsonlBytes, int64_t fileMtimeEpoch)
{
    CodexSessionRateLimitSnapshot snap;
    snap.observedEpoch = fileMtimeEpoch;

    const QList<QByteArray> lines = jsonlBytes.split('\n');
    for (const QByteArray &rawLine : lines) {
        const QByteArray line = rawLine.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        if (!line.contains("session_meta") && !line.contains("rate_limits")) {
            continue;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(line);
        if (!doc.isObject()) {
            continue;
        }

        const QJsonObject root = doc.object();
        const QString type = root.value(QStringLiteral("type")).toString();
        const QJsonObject payload = root.value(QStringLiteral("payload")).toObject();
        const int64_t tsEpoch = parseIsoEpoch(root.value(QStringLiteral("timestamp")).toString());

        if (type == QStringLiteral("session_meta")) {
            const QString aid = payload.value(QStringLiteral("creator_account_id")).toString().trimmed();
            if (!aid.isEmpty()) {
                snap.creatorAccountId = aid;
            }
            snap.creatorUserId = payload.value(QStringLiteral("creator_user_id")).toString().trimmed();
        } else if (type == QStringLiteral("event_msg") && payload.value(QStringLiteral("type")).toString() == QStringLiteral("token_count")) {
            const QJsonObject rl = payload.value(QStringLiteral("rate_limits")).toObject();
            if (rl.isEmpty()) {
                continue;
            }
            const QString limitId = rl.value(QStringLiteral("limit_id")).toString().trimmed().toLower();
            const QString reachedType = rl.value(QStringLiteral("rate_limit_reached_type")).toString().trimmed();
            if (!reachedType.isEmpty()) {
                snap.rateLimitReachedType = reachedType;
            }
            if (limitId != QStringLiteral("codex") && !limitId.isEmpty()) {
                continue;
            }

            const int64_t eventEpoch = tsEpoch > 0 ? tsEpoch : fileMtimeEpoch;
            const CodexRateLimitWindow p = parseRolloutWindow(rl.value(QStringLiteral("primary")).toObject(), eventEpoch);
            const CodexRateLimitWindow s = parseRolloutWindow(rl.value(QStringLiteral("secondary")).toObject(), eventEpoch);
            if ((p.hasData || s.hasData) && (!snap.valid || eventEpoch >= snap.observedEpoch)) {
                assignWindows(p, s, snap.primary, snap.secondary);
                snap.observedEpoch = eventEpoch;
                snap.valid = true;
            }
        }
    }

    return snap;
}

std::vector<CodexSessionRateLimitSnapshot> CodexParser::scanRolloutRateLimits(const QStringList &codexHomes, int maxFiles)
{
    std::vector<QFileInfo> rolloutFiles;
    QSet<QString> seenPaths;

    for (const QString &homeRaw : codexHomes) {
        if (homeRaw.trimmed().isEmpty()) {
            continue;
        }
        const QString sessionsDir = QDir::cleanPath(homeRaw.trimmed()) + QStringLiteral("/sessions");
        if (!QDir(sessionsDir).exists()) {
            continue;
        }
        QDirIterator it(sessionsDir, QStringList{QStringLiteral("rollout-*.jsonl")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const QFileInfo fi = it.fileInfo();
            const QString canon = fi.absoluteFilePath().toLower();
            if (!seenPaths.contains(canon)) {
                seenPaths.insert(canon);
                rolloutFiles.push_back(fi);
            }
        }
    }

    std::sort(rolloutFiles.begin(), rolloutFiles.end(), [](const QFileInfo &a, const QFileInfo &b) {
        return a.lastModified().toMSecsSinceEpoch() > b.lastModified().toMSecsSinceEpoch();
    });

    if (maxFiles > 0 && static_cast<int>(rolloutFiles.size()) > maxFiles) {
        rolloutFiles.resize(static_cast<size_t>(maxFiles));
    }

    QHash<QString, CodexSessionRateLimitSnapshot> newestByAccount;
    for (const QFileInfo &fi : rolloutFiles) {
        QFile file(fi.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) {
            continue;
        }
        QByteArray chunk;
        const qint64 sz = file.size();
        if (sz <= 512 * 1024) {
            chunk = file.readAll();
        } else {
            chunk = file.read(16 * 1024);
            file.seek(sz - 256 * 1024);
            chunk.append('\n');
            chunk.append(file.readAll());
        }
        file.close();

        const int64_t mtimeEpoch = fi.lastModified().toSecsSinceEpoch();
        const CodexSessionRateLimitSnapshot snap = parseRolloutContent(chunk, mtimeEpoch);
        if (!snap.valid || snap.creatorAccountId.isEmpty()) {
            continue;
        }

        const QString aidLower = buildProfileKey(snap.creatorAccountId, snap.creatorUserId);
        const auto existingIt = newestByAccount.constFind(aidLower);
        if (existingIt == newestByAccount.constEnd() || snap.observedEpoch > existingIt->observedEpoch) {
            newestByAccount.insert(aidLower, snap);
        }
    }

    std::vector<CodexSessionRateLimitSnapshot> results;
    results.reserve(static_cast<size_t>(newestByAccount.size()));
    for (auto it = newestByAccount.constBegin(); it != newestByAccount.constEnd(); ++it) {
        results.push_back(it.value());
    }
    return results;
}

QString CodexParser::buildProfileKey(const QString &accountId, const QString &userId, const QString &email)
{
    const auto base = QStringLiteral("codex:%1").arg(accountId.trimmed().toLower());
    const auto user = userId.trimmed();
    const auto address = email.trimmed().toLower();
    if (user.isEmpty() && address.isEmpty()) {
        return base;
    }
    const auto identity = user.isEmpty() ? QStringLiteral("email:") + address : QStringLiteral("user:") + user;
    return base + QLatin1Char(':') + QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QString CodexParser::profileKey(const CodexAuthSnapshot &auth)
{
    return buildProfileKey(auth.accountId, auth.userId, auth.email);
}

QString CodexParser::profileDirectory(const QString &key, const QString &profilesRoot)
{
    auto folder = key.mid(6);
    folder.replace(QLatin1Char(':'), QLatin1Char('_'));
    return DefaultPaths::codexProfileDirForAccount(folder, profilesRoot);
}

QString CodexParser::buildDisplayLabel(const QString &structure,
                                       const QString &workspaceName,
                                       const QString &email)
{
    const QString s = structure.trimmed().toLower();
    const QString ws = workspaceName.trimmed();
    const QString localPart = email.trimmed().section(QLatin1Char('@'), 0, 0).trimmed();

    if (s == QStringLiteral("workspace")) {
        if (!ws.isEmpty()) {
            return ws;
        }
        if (!localPart.isEmpty()) {
            return QStringLiteral("%1 Workspace").arg(localPart.left(10));
        }
        return QStringLiteral("Codex Workspace");
    }

    if (!localPart.isEmpty()) {
        return QStringLiteral("Personal \u00B7 %1").arg(localPart.left(8));
    }
    return QStringLiteral("Personal");
}

CodexAuthSnapshot CodexUsageClient::readActiveAuth()
{
    const QString codexHome = DefaultPaths::defaultCodexHome();
    const QString authPath = resolveCodexProfileFilePath(codexHome);
    QFile file(authPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return CodexParser::parseAuthJsonBytes(file.readAll(), authPath, codexHome, true);
}

std::optional<ProfileSnapshot> CodexUsageClient::selectAutoSwitchProfile(const std::vector<ProfileSnapshot> &snapshots,
                                                                         const QString &activeProfileKey,
                                                                         const QuotaPreferences &preferences,
                                                                         const QString &profilesRoot)
{
    if (!preferences.autoSwitchCodex || activeProfileKey.isEmpty()) {
        return std::nullopt;
    }
    const auto current = std::find_if(snapshots.begin(), snapshots.end(), [&](const ProfileSnapshot &profile) {
        return profile.isCodex() && profile.accountEmail.compare(activeProfileKey, Qt::CaseInsensitive) == 0;
    });
    const auto syncFailed = [](const ProfileSnapshot &profile) {
        return profile.syncState == QStringLiteral("sign_in_required") || profile.syncState == QStringLiteral("sync_error");
    };
    if (current == snapshots.end() || syncFailed(*current)) {
        return std::nullopt;
    }

    const auto now = QDateTime::currentDateTimeUtc();
    const auto epoch = now.toSecsSinceEpoch();
    const auto fresh = [&](const QuotaWindowSnapshot &window) {
        if (!window.hasData || window.polledAtEpoch <= 0 || window.polledAtEpoch > epoch ||
            epoch - window.polledAtEpoch > 2 * preferences.refreshSeconds ||
            !std::isfinite(window.remainingFraction) || window.remainingFraction < 0 || window.remainingFraction > 1) {
            return false;
        }
        return window.resetTimeIso.isEmpty() || QDateTime::fromString(window.resetTimeIso, Qt::ISODate) > now;
    };

    const auto threshold = preferences.switchPercent / 100.0;
    const auto &hours = current->primaryFiveHour();
    const auto &days = current->primaryWeekly();
    const bool lowHours = fresh(hours) && hours.remainingFraction <= threshold;
    const bool spentDays = fresh(days) && days.remainingFraction == 0;
    if (!lowHours && !spentDays) {
        return std::nullopt;
    }

    // A small positive 7-day balance can still accompany a full 5-hour window.
    const auto dayScore = [](const QuotaWindowSnapshot &window) {
        return window.hasData ? window.remainingFraction : 0.0;
    };
    const ProfileSnapshot *best = nullptr;
    for (const auto &profile : snapshots) {
        const auto &shortWindow = profile.primaryFiveHour();
        const auto &longWindow = profile.primaryWeekly();
        if (!profile.isCodex() || profile.accountEmail.compare(activeProfileKey, Qt::CaseInsensitive) == 0 ||
            profile.needsCodexSignIn() || syncFailed(profile) || profile.providerAccountId.isEmpty() ||
            !fresh(shortWindow) || shortWindow.remainingFraction <= threshold ||
            (longWindow.hasData && (!fresh(longWindow) || longWindow.remainingFraction <= 0)) ||
            readSavedLogin(profile.agUserDir, profile.accountEmail, profilesRoot).isEmpty()) {
            continue;
        }
        if (!best || shortWindow.remainingFraction > best->primaryFiveHour().remainingFraction ||
            (shortWindow.remainingFraction == best->primaryFiveHour().remainingFraction &&
             dayScore(longWindow) > dayScore(best->primaryWeekly()))) {
            best = &profile;
        }
    }
    return best ? std::make_optional(*best) : std::nullopt;
}

static bool mirrorActiveAuthToProfiles(const QuotaStore *store, const QString &profilesRoot)
{
    const QString codexHome = DefaultPaths::defaultCodexHome();
    const QString activePath = resolveCodexProfileFilePath(codexHome);
    QFile activeFile(activePath);
    if (!activeFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray bytes = activeFile.readAll();
    activeFile.close();

    const CodexAuthSnapshot active = CodexParser::parseAuthJsonBytes(bytes, activePath, codexHome, true);
    if (!active.valid || active.accountId.isEmpty()) {
        return false;
    }
    const auto key = CodexParser::profileKey(active);
    if (store && store->is_codex_account_dismissed(key, active.accountId)) {
        return false;
    }

    const QString backupDir = CodexParser::profileDirectory(key, profilesRoot);
    const QString backupPath = resolveCodexProfileFilePath(backupDir);
    if (QDir::cleanPath(QDir::fromNativeSeparators(backupPath)).compare(
            QDir::cleanPath(QDir::fromNativeSeparators(activePath)), Qt::CaseInsensitive) == 0) {
        return true;
    }

    if (QFile::exists(backupPath)) {
        QFile bf(backupPath);
        if (!bf.open(QIODevice::ReadOnly)) {
            return false;
        }
        const auto savedBytes = bf.readAll();
        bf.close();
        if (savedBytes == bytes) {
            return true;
        }
        const auto existing = CodexParser::parseAuthJsonBytes(savedBytes);
        if (existing.valid) {
            if (!sameCodexLogin(existing, active) || CodexParser::profileKey(existing) != key) {
                return false;
            }
            if (isNewerCodexLogin(existing, active)) {
                // During a switch only back up the outgoing login. During sync recover
                // a newer sign-in for this exact member without undoing a sign-out.
                if (!store) {
                    return true;
                }
                if (!activeFile.open(QIODevice::ReadOnly) || activeFile.readAll() != bytes) {
                    return false;
                }
                activeFile.close();
                return writeBytesAtomically(activePath, savedBytes);
            }
        }
    }

    return writeBytesAtomically(backupPath, bytes);
}

static void migrateLegacyCodexProfile(QuotaStore &store, const CodexAuthSnapshot &auth, const QString &profilesRoot)
{
    const auto key = CodexParser::profileKey(auth);
    const auto legacyKey = CodexParser::buildProfileKey(auth.accountId);
    if (key == legacyKey || store.get_profile(key)) {
        return;
    }
    auto legacy = store.get_profile(legacyKey);
    if (!legacy || legacy->provider != QStringLiteral("codex") ||
        (!legacy->displayEmail.isEmpty() && !auth.email.isEmpty() &&
         legacy->displayEmail.compare(auth.email, Qt::CaseInsensitive) != 0)) {
        return;
    }
    // Workspace IDs alone cannot identify the owner of the old row or its history.
    const auto legacyDir = CodexParser::profileDirectory(legacyKey, profilesRoot);
    const auto path = resolveCodexProfileFilePath(legacy->agUserDir.isEmpty() ? legacyDir : legacy->agUserDir);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    const auto saved = CodexParser::parseAuthJsonBytes(file.readAll());
    if (!saved.valid || CodexParser::profileKey(saved) != key) {
        return;
    }
    legacy->accountEmail = key;
    if (legacy->agUserDir.isEmpty() || QDir(legacy->agUserDir) == QDir(legacyDir)) {
        const auto canonical = CodexParser::profileDirectory(key, profilesRoot);
        legacy->agUserDir = QFile::exists(resolveCodexProfileFilePath(canonical)) ? canonical : legacyDir;
    }
    store.update_profile(legacyKey, *legacy);
}

bool CodexUsageClient::importAuthFile(QuotaStore &store, const QString &path, QString &outError,
                                      const QString &profilesRoot, bool *busy)
{
    if (busy) {
        *busy = false;
    }
    outError.clear();
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024) {
        outError = QStringLiteral("Could not read the Codex sign-in file.");
        return false;
    }
    const QByteArray bytes = file.readAll();
    file.close();
    const auto auth = CodexParser::parseAuthJsonBytes(bytes);
    if (!auth.valid || auth.accountId.isEmpty()) {
        outError = QStringLiteral("Choose an auth.json file from a signed-in Codex account.");
        return false;
    }
    QLockFile credentialLock(codexLockPath(profilesRoot));
    if (!credentialLock.tryLock()) {
        const bool locked = credentialLock.error() == QLockFile::LockFailedError;
        if (busy) {
            *busy = locked;
        }
        outError = locked ? QStringLiteral("Codex accounts are being updated. Try again.")
                          : QStringLiteral("Could not lock the Codex profiles folder.");
        return false;
    }
    const QString key = CodexParser::profileKey(auth);
    const QString dir = CodexParser::profileDirectory(key, profilesRoot);
    const QString savedPath = resolveCodexProfileFilePath(dir);
    bool useSaved = false;
    QFile existingFile(savedPath);
    if (existingFile.open(QIODevice::ReadOnly)) {
        const auto existing = CodexParser::parseAuthJsonBytes(existingFile.readAll());
        existingFile.close();
        if (existing.valid && !sameCodexLogin(existing, auth)) {
            outError = QStringLiteral("Could not distinguish this sign-in from an existing Codex profile.");
            return false;
        }
        useSaved = existing.valid && isNewerCodexLogin(existing, auth);
    }
    if (!useSaved && !writeBytesAtomically(savedPath, bytes)) {
        outError = QStringLiteral("Could not save the Codex sign-in.");
        return false;
    }
    migrateLegacyCodexProfile(store, auth, profilesRoot);
    const auto structure = auth.planType == QStringLiteral("team") || auth.planType == QStringLiteral("business")
        || auth.planType == QStringLiteral("enterprise") || auth.planType == QStringLiteral("edu")
        || auth.planType == QStringLiteral("k12") ? QStringLiteral("workspace") : QString();
    if (!store.undismiss_codex_account(key, auth.accountId) ||
        !store.upsert_codex_profile(key, CodexParser::buildDisplayLabel(
            structure, auth.defaultOrgTitle, auth.email), auth.email, auth.accountId,
            structure, auth.defaultOrgTitle, dir, auth.planType)) {
        outError = QStringLiteral("The sign-in was saved, but the account list could not be updated.");
        return false;
    }
    return true;
}

bool CodexUsageClient::removeCachedProfileDir(const QString &profileKey, const QString &profilesRoot)
{
    if (!profileKey.startsWith(QStringLiteral("codex:"))) {
        return false;
    }
    QLockFile credentialLock(codexLockPath(profilesRoot));
    if (!credentialLock.tryLock()) {
        return false;
    }
    const QString root = QFileInfo(profilesRoot).canonicalFilePath();
    if (root.isEmpty()) {
        return false;
    }
    const auto activeDir = QFileInfo(DefaultPaths::defaultCodexHome()).canonicalFilePath();
    QStringList keys{profileKey, profileKey.section(QLatin1Char(':'), 0, 1)};
    keys.removeDuplicates();
    bool removed = false;
    for (const auto &key : keys) {
        const QFileInfo dir(CodexParser::profileDirectory(key, profilesRoot));
        if (dir.isSymLink() || dir.canonicalPath() != root || dir.canonicalFilePath() == activeDir) {
            continue;
        }
        const auto path = resolveCodexProfileFilePath(dir.filePath());
        QFile file(path);
        if (QFileInfo(path).isSymLink() || !file.open(QIODevice::ReadOnly)) {
            continue;
        }
        const auto auth = CodexParser::parseAuthJsonBytes(file.readAll());
        file.close();
        if (auth.valid && CodexParser::profileKey(auth) == profileKey.toLower()) {
            removed = file.remove() || removed;
        }
    }
    return removed;
}

std::vector<CodexAuthSnapshot> CodexUsageClient::collectAllAuthSnapshots(const std::vector<ProfileSnapshot> &existingProfiles,
                                                                         QuotaStore *store)
{
    {
        QLockFile credentialLock(codexLockPath());
        if (credentialLock.tryLock()) {
            mirrorActiveAuthToProfiles(store, DefaultPaths::codexProfilesRootDir());
        }
    }

    struct CandidatePath {
        QString dir;
        bool isActive;
    };
    std::vector<CandidatePath> candidates;
    QSet<QString> seenDirs;

    auto addDir = [&](const QString &dir, bool isActive) {
        const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(dir.trimmed()));
        if (clean.isEmpty()) {
            return;
        }
        const QString key = clean.toLower();
        if (seenDirs.contains(key)) {
            return;
        }
        seenDirs.insert(key);
        candidates.push_back({QDir::toNativeSeparators(clean), isActive});
    };

    addDir(DefaultPaths::defaultCodexHome(), true);

    const QDir profilesRoot(DefaultPaths::codexProfilesRootDir());
    if (profilesRoot.exists()) {
        const QString stagingAuthPath = profilesRoot.filePath(QStringLiteral(".staging/auth.json"));
        if (store && QFile::exists(stagingAuthPath)) {
            QString importError;
            if (importAuthFile(*store, stagingAuthPath, importError)) {
                QFile::remove(stagingAuthPath);
            }
        }
        const QStringList subdirs = profilesRoot.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &sub : subdirs) {
            if (sub.startsWith(QLatin1Char('.'))) {
                continue;
            }
            addDir(profilesRoot.filePath(sub), false);
        }
    }

    for (const auto &snap : existingProfiles) {
        if (snap.isCodex() && !snap.agUserDir.trimmed().isEmpty()) {
            addDir(snap.agUserDir, false);
        }
    }

    QHash<QString, CodexAuthSnapshot> byAccount;
    for (const auto &cand : candidates) {
        const QString authPath = resolveCodexProfileFilePath(cand.dir);
        QFile file(authPath);
        if (!file.open(QIODevice::ReadOnly)) {
            continue;
        }
        CodexAuthSnapshot snap = CodexParser::parseAuthJsonBytes(file.readAll(), authPath, cand.dir, cand.isActive);
        file.close();
        if (!snap.valid || snap.accountId.isEmpty()) {
            continue;
        }
        const QString aidLower = CodexParser::profileKey(snap);
        const auto existingIt = byAccount.constFind(aidLower);
        if (existingIt == byAccount.constEnd() || (sameCodexLogin(snap, *existingIt) && isNewerCodexLogin(snap, *existingIt))) {
            byAccount.insert(aidLower, snap);
        }
    }

    std::vector<CodexAuthSnapshot> results;
    results.reserve(static_cast<size_t>(byAccount.size()));
    for (auto it = byAccount.constBegin(); it != byAccount.constEnd(); ++it) {
        results.push_back(it.value());
    }
    std::sort(results.begin(), results.end(), [](const CodexAuthSnapshot &a, const CodexAuthSnapshot &b) {
        if (a.isActiveHome != b.isActiveHome) {
            return a.isActiveHome > b.isActiveHome;
        }
        return CodexParser::profileKey(a) < CodexParser::profileKey(b);
    });
    return results;
}

bool CodexUsageClient::switchActiveCodexProfile(const QString &targetProfileDir,
                                                const QString &targetProfileKey,
                                                QString &outError,
                                                const QString &profilesRoot,
                                                const std::function<bool(QString &)> &beforeSwitch)
{
    outError.clear();
    if (!targetProfileKey.startsWith(QStringLiteral("codex:"))) {
        outError = QStringLiteral("Sign in to this Codex account first.");
        return false;
    }
    QLockFile credentialLock(codexLockPath(profilesRoot));
    if (!credentialLock.tryLock()) {
        outError = QStringLiteral("Codex accounts are being updated. Try again.");
        return false;
    }
    const QString destPath = resolveCodexProfileFilePath(DefaultPaths::defaultCodexHome());
    const auto active = readActiveAuth();
    const QByteArray bytes = readSavedLogin(targetProfileDir, targetProfileKey, profilesRoot);
    if (bytes.isEmpty()) {
        outError = QStringLiteral("No saved sign-in matches this Codex account. Sign in again.");
        return false;
    }
    const auto target = CodexParser::parseAuthJsonBytes(bytes);
    if (active.valid && sameCodexLogin(active, target) && !isNewerCodexLogin(target, active)) {
        return true;
    }
    if (beforeSwitch && !beforeSwitch(outError)) {
        return false;
    }
    QFile activeFile(destPath);
    if (activeFile.exists()) {
        if (!activeFile.open(QIODevice::ReadOnly)) {
            outError = QStringLiteral("Could not read the current Codex sign-in. Your account was kept.");
            return false;
        }
        const QByteArray beforeBackup = activeFile.readAll();
        activeFile.close();
        if (!mirrorActiveAuthToProfiles(nullptr, profilesRoot) || !activeFile.open(QIODevice::ReadOnly) ||
            activeFile.readAll() != beforeBackup) {
            outError = QStringLiteral("Could not back up the current Codex sign-in. Your account was kept.");
            return false;
        }
        activeFile.close();
    }
    if (!writeBytesAtomically(destPath, bytes)) {
        outError = QStringLiteral("Could not write active Codex credentials file.");
        return false;
    }

    return true;
}

bool CodexUsageClient::syncProfilesAndUsage(QuotaStore &store,
                                            QNetworkAccessManager &networkManager,
                                            bool forceNetworkPoll,
                                            int refreshSeconds,
                                            int64_t &lastNetworkPollEpoch,
                                            QString &outActiveAccountKey,
                                            bool &outUpdated,
                                            QStringList &outNewlyAddedKeys)
{
    outActiveAccountKey.clear();
    outUpdated = false;
    outNewlyAddedKeys.clear();

    const int64_t nowEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    const auto existingSnapshots = store.load_snapshots();
    const CodexAuthSnapshot activeAuth = readActiveAuth();
    if (activeAuth.valid && !activeAuth.accountId.isEmpty()) {
        outActiveAccountKey = CodexParser::profileKey(activeAuth);
    }

    const auto authSnapshots = collectAllAuthSnapshots(existingSnapshots, &store);
    if (authSnapshots.empty()) {
        return false;
    }

    for (const auto &auth : authSnapshots) {
        const QString key = CodexParser::profileKey(auth);
        if (store.is_codex_account_dismissed(key, auth.accountId)) {
            continue;
        }
        const QString structure = (auth.planType == QStringLiteral("team") ||
                                   auth.planType == QStringLiteral("enterprise") ||
                                   auth.planType == QStringLiteral("business") ||
                                   auth.planType == QStringLiteral("k12") ||
                                   auth.planType == QStringLiteral("edu") ||
                                   (!auth.defaultOrgTitle.isEmpty() && auth.defaultOrgTitle.compare(QStringLiteral("Personal"), Qt::CaseInsensitive) != 0))
            ? QStringLiteral("workspace")
            : QStringLiteral("personal");
        const QString wsName = (structure == QStringLiteral("workspace") &&
                                !auth.defaultOrgTitle.isEmpty() &&
                                auth.defaultOrgTitle.compare(QStringLiteral("Personal"), Qt::CaseInsensitive) != 0)
            ? auth.defaultOrgTitle
            : QString();
        const QString label = CodexParser::buildDisplayLabel(structure, wsName, auth.email);
        migrateLegacyCodexProfile(store, auth, DefaultPaths::codexProfilesRootDir());
        const QString savedDir = auth.isActiveHome ? CodexParser::profileDirectory(key) : auth.profileDir;

        bool newlyInserted = false;
        if (store.upsert_codex_profile(key, label, auth.email, auth.accountId, structure, wsName, savedDir, auth.planType, &newlyInserted)) {
            if (newlyInserted) {
                outNewlyAddedKeys.append(key);
                outUpdated = true;
            }
        }
    }

    const auto snapshotsAfterSeed = store.load_snapshots();
    bool hasUnpolledCodex = false;
    for (const auto &snap : snapshotsAfterSeed) {
        if (snap.isCodex() && snap.lastSyncedEpoch == 0 && !snap.agHasData) {
            hasUnpolledCodex = true;
            break;
        }
    }

    const bool shouldPollNetwork = forceNetworkPoll || hasUnpolledCodex || (lastNetworkPollEpoch == 0) ||
                                   (nowEpoch - lastNetworkPollEpoch >= refreshSeconds);

    QStringList codexHomes{DefaultPaths::defaultCodexHome()};
    for (const auto &auth : authSnapshots) {
        if (!auth.profileDir.isEmpty() && !codexHomes.contains(auth.profileDir)) {
            codexHomes.append(auth.profileDir);
        }
    }
    const auto rolloutSnapshots = CodexParser::scanRolloutRateLimits(codexHomes, 24);
    QHash<QString, CodexSessionRateLimitSnapshot> rolloutByAccount;
    for (const auto &rl : rolloutSnapshots) {
        rolloutByAccount.insert(CodexParser::buildProfileKey(rl.creatorAccountId, rl.creatorUserId), rl);
    }

    if (!shouldPollNetwork) {
        for (const auto &snap : snapshotsAfterSeed) {
            if (!snap.isCodex()) {
                continue;
            }
            const bool isCurrentActive = (!outActiveAccountKey.isEmpty() &&
                                          snap.accountEmail.compare(outActiveAccountKey, Qt::CaseInsensitive) == 0);
            const QString desiredState = isCurrentActive ? QStringLiteral("active") : QStringLiteral("background");
            if (snap.agHasData && snap.syncState != QStringLiteral("sign_in_required")
                && snap.syncState != QStringLiteral("sync_error") && snap.syncState != desiredState) {
                store.set_profile_sync_status(snap.accountEmail, desiredState, snap.lastSyncedEpoch, QString());
                outUpdated = true;
            }
        }
        return outUpdated;
    }

    lastNetworkPollEpoch = nowEpoch;
    QHash<QString, CodexAuthSnapshot> authByProfile;
    QSet<QString> attemptedRefresh;
    for (CodexAuthSnapshot auth : authSnapshots) {
        const auto key = CodexParser::profileKey(auth);
        if (store.is_codex_account_dismissed(key, auth.accountId)) {
            continue;
        }
        // Let Codex keep using a valid access token. Refresh once per poll,
        // on expiry or a usage 401, never just for a workspace permission error.
        if (auth.expiresAtEpoch > 0 && auth.expiresAtEpoch <= nowEpoch) {
            attemptedRefresh.insert(key);
            QString refreshErr;
            bool requiresSignIn = false;
            if (!refreshCodexToken(networkManager, auth, refreshErr, requiresSignIn)) {
                store.set_profile_sync_status(key, requiresSignIn ? QStringLiteral("sign_in_required")
                                                                 : QStringLiteral("sync_error"), 0, refreshErr);
                outUpdated = true;
                continue;
            }
        }

        authByProfile.insert(key, auth);

        int accountsStatus = 0;
        QByteArray accountsBody;
        QString accountsErr;
        if (performHttpGet(networkManager,
                           QUrl(QString::fromLatin1(kAccountsCheckEndpoint)),
                           auth.accessToken,
                           QString(),
                           8000,
                           accountsStatus,
                           accountsBody,
                           accountsErr)) {
            const auto discovered = CodexParser::parseAccountsCheckJson(accountsBody);
            for (const auto &acc : discovered) {
                const QString dKey = CodexParser::buildProfileKey(acc.accountId, auth.userId, auth.email);
                if (store.is_codex_account_dismissed(dKey, acc.accountId)) {
                    continue;
                }
                const bool hasOwnAuth = std::any_of(authSnapshots.begin(), authSnapshots.end(), [&dKey](const auto &saved) {
                    return CodexParser::profileKey(saved) == dKey;
                });
                if (!hasOwnAuth && store.get_profile(CodexParser::buildProfileKey(acc.accountId))) {
                    continue;
                }
                const bool isUnauthedFreePersonal = !hasOwnAuth &&
                                                    acc.structure == QStringLiteral("personal") &&
                                                    (acc.planType.isEmpty() || acc.planType == QStringLiteral("free"));
                if (isUnauthedFreePersonal) {
                    continue;
                }
                const QString dEmail = auth.email.isEmpty() ? acc.email : auth.email;
                const QString dLabel = CodexParser::buildDisplayLabel(acc.structure, acc.name, dEmail);
                const QString dDir = hasOwnAuth ? CodexParser::profileDirectory(dKey) : QString();
                bool dAdded = false;
                if (store.upsert_codex_profile(dKey, dLabel, dEmail, acc.accountId, acc.structure, acc.name, dDir, acc.planType, &dAdded)) {
                    if (dAdded) {
                        outNewlyAddedKeys.append(dKey);
                    }
                    outUpdated = true;
                }
            }
        }
    }

    const auto updatedProfiles = store.load_snapshots();
    for (const auto &snap : updatedProfiles) {
        if (!snap.isCodex() || snap.providerAccountId.isEmpty()) {
            continue;
        }

        const QString profileKey = snap.accountEmail.toLower();
        const bool isCurrentActive = (!outActiveAccountKey.isEmpty() &&
                                      snap.accountEmail.compare(outActiveAccountKey, Qt::CaseInsensitive) == 0);
        const QString liveState = isCurrentActive ? QStringLiteral("active") : QStringLiteral("background");

        bool teamQuota = isCodexTeamPlan(snap.detectedTier);
        auto authIt = authByProfile.find(profileKey);
        if (authIt != authByProfile.end()) {
            teamQuota |= isCodexTeamPlan(authIt->planType);
            int usageStatus = 0;
            QByteArray usageBody;
            QString usageErr;
            const auto fetchUsage = [&] {
                usageErr.clear();
                return performHttpGet(networkManager, QUrl(QString::fromLatin1(kUsageEndpoint)), authIt->accessToken,
                                      snap.providerAccountId, 8000, usageStatus, usageBody, usageErr);
            };
            bool fetched = fetchUsage();
            if (!fetched && usageStatus == 401 && !attemptedRefresh.contains(profileKey)) {
                QString refreshErr;
                bool requiresSignIn = false;
                if (refreshCodexToken(networkManager, *authIt, refreshErr, requiresSignIn)) {
                    fetched = fetchUsage();
                } else {
                    store.set_profile_sync_status(snap.accountEmail, requiresSignIn ? QStringLiteral("sign_in_required")
                                                                                   : QStringLiteral("sync_error"), 0, refreshErr);
                    outUpdated = true;
                    continue;
                }
            }

            if (fetched) {
                const auto report = CodexParser::parseUsageJson(usageBody);
                teamQuota |= isCodexTeamPlan(report.planType);
                const bool workspaceMatches = report.accountId.isEmpty()
                    ? !teamQuota : report.accountId.compare(snap.providerAccountId, Qt::CaseInsensitive) == 0;
                const bool hasUserIds = !report.userId.isEmpty() && !authIt->userId.isEmpty();
                const bool hasEmails = !report.email.isEmpty() && !authIt->email.isEmpty();
                const bool memberMatches = hasUserIds ? report.userId == authIt->userId
                    : hasEmails ? report.email.compare(authIt->email, Qt::CaseInsensitive) == 0 : !teamQuota;
                if (report.valid && workspaceMatches && memberMatches) {
                    std::vector<AntigravityQuotaRecord> quotas;
                    const auto addWindow = [&](const CodexRateLimitWindow &window, const QString &duration) {
                        if (window.hasData) {
                            quotas.push_back({snap.accountEmail, QStringLiteral("codex"), duration, QStringLiteral("codex"),
                                              window.remainingFraction, window.resetTimeIso, report.observedEpoch});
                        }
                    };
                    addWindow(report.primary, QStringLiteral("5h"));
                    addWindow(report.secondary, QStringLiteral("weekly"));
                    if (!store.replace_antigravity_quotas(snap.accountEmail, quotas)) {
                        store.set_profile_sync_status(snap.accountEmail, QStringLiteral("sync_error"), 0,
                                                      QStringLiteral("Could not save Codex quotas."));
                        outUpdated = true;
                        continue;
                    }
                    if (!report.planType.isEmpty()) {
                        store.set_profile_detected_tier(snap.accountEmail, report.planType);
                    }
                    store.set_profile_sync_status(snap.accountEmail, liveState, report.observedEpoch, QString());
                    outUpdated = true;
                    continue;
                }
                if (teamQuota && snap.agHasData) {
                    store.clear_codex_quotas(snap.accountEmail);
                }
                usageErr = workspaceMatches && memberMatches
                    ? QStringLiteral("Codex did not report quota windows for this member.")
                    : QStringLiteral("Could not verify that the quota belongs to this Codex member.");
            }
            if (!usageErr.isEmpty()) {
                store.set_profile_sync_status(snap.accountEmail, QStringLiteral("sync_error"), 0, usageErr);
                outUpdated = true;
            }
        }

        if (authIt == authByProfile.end() && (attemptedRefresh.contains(profileKey) ||
            snap.syncState == QStringLiteral("sign_in_required"))) {
            continue;
        }
        const auto rolloutIt = rolloutByAccount.constFind(profileKey);
        // A resumed session may contain usage from a different member than its creator.
        if (!teamQuota && rolloutIt != rolloutByAccount.constEnd() && rolloutIt->valid) {
            const auto &rl = rolloutIt.value();
            if (rl.primary.hasData) {
                store.upsert_antigravity_quota(
                    snap.accountEmail,
                    QStringLiteral("codex"),
                    QStringLiteral("5h"),
                    QStringLiteral("codex"),
                    rl.primary.remainingFraction,
                    rl.primary.resetTimeIso,
                    rl.observedEpoch > 0 ? rl.observedEpoch : nowEpoch
                );
            }
            if (rl.secondary.hasData) {
                store.upsert_antigravity_quota(
                    snap.accountEmail,
                    QStringLiteral("codex"),
                    QStringLiteral("weekly"),
                    QStringLiteral("codex"),
                    rl.secondary.remainingFraction,
                    rl.secondary.resetTimeIso,
                    rl.observedEpoch > 0 ? rl.observedEpoch : nowEpoch
                );
            }
            store.set_profile_sync_status(
                snap.accountEmail,
                liveState,
                rl.observedEpoch > 0 ? rl.observedEpoch : nowEpoch,
                QString()
            );
            outUpdated = true;
        } else if (authIt == authByProfile.end() && !snap.agHasData && snap.syncState != QStringLiteral("sign_in_required")) {
            store.set_profile_sync_status(
                snap.accountEmail,
                QStringLiteral("sign_in_required"),
                0,
                QStringLiteral("Sign in with this workspace or personal account to sync usage")
            );
            outUpdated = true;
        }
    }

    return outUpdated;
}
