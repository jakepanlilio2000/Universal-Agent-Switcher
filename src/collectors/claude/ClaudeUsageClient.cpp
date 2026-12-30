#include "collectors/claude/ClaudeUsageClient.hpp"
#include "collectors/gemini/OAuthCredentialReader.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <algorithm>

namespace {

constexpr const char *kClaudeOAuthClientId = "9d1c250a-e61b-44d9-88ed-5944d1962f5e";
constexpr const char *kClaudeTokenEndpoint = "https://platform.claude.com/v1/oauth/token";
constexpr const char *kClaudeUsageEndpoint = "https://api.anthropic.com/api/oauth/usage";
constexpr const char *kClaudeAccountsSetting = "claude_accounts";

QString normalizedDirPath(const QString &path)
{
    if (path.trimmed().isEmpty()) {
        return QString();
    }
    const QString canon = QFileInfo(path.trimmed()).canonicalFilePath();
    const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(canon.isEmpty() ? path.trimmed() : canon));
#ifdef Q_OS_WIN
    return cleaned.toLower();
#else
    return cleaned;
#endif
}

bool sameDirPath(const QString &a, const QString &b)
{
    const QString na = normalizedDirPath(a);
    const QString nb = normalizedDirPath(b);
    return !na.isEmpty() && na == nb;
}

QString claudeLockPath(const QString &lockRoot)
{
    QDir().mkpath(lockRoot);
    return QDir(lockRoot).filePath(QStringLiteral(".claude-refresh.lock"));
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

int64_t parseExpiresAtMs(const QJsonValue &val)
{
    if (val.isDouble()) {
        const int64_t n = val.toInteger();
        if (n <= 0) {
            return 0;
        }
        return n < 1000000000000LL ? (n * 1000LL) : n;
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        bool ok = false;
        const int64_t num = s.toLongLong(&ok);
        if (ok && num > 0) {
            return num < 1000000000000LL ? (num * 1000LL) : num;
        }
        const int64_t epoch = OAuthCredentialReader::parseIsoExpiryEpoch(s);
        return epoch > 0 ? (epoch * 1000LL) : 0;
    }
    return 0;
}

bool parseUtilizationPercent(const QJsonValue &val, double &outUsedPercent)
{
    if (val.isDouble()) {
        outUsedPercent = val.toDouble();
        return true;
    }
    if (val.isString()) {
        QString s = val.toString().trimmed();
        if (s.endsWith(QLatin1Char('%'))) {
            s.chop(1);
        }
        bool ok = false;
        const double parsed = s.trimmed().toDouble(&ok);
        if (ok) {
            outUsedPercent = parsed;
            return true;
        }
    }
    return false;
}

ClaudeRateLimitWindow parseClaudeWindow(const QJsonValue &val)
{
    ClaudeRateLimitWindow win;
    if (!val.isObject()) {
        return win;
    }
    const QJsonObject obj = val.toObject();
    double usedPct = 0.0;
    if (!parseUtilizationPercent(obj.value(QStringLiteral("utilization")), usedPct)) {
        return win;
    }
    usedPct = std::clamp(usedPct, 0.0, 100.0);
    win.remainingFraction = std::clamp((100.0 - usedPct) / 100.0, 0.0, 1.0);
    win.hasData = true;

    const QJsonValue resetVal = obj.value(QStringLiteral("resets_at"));
    if (resetVal.isString()) {
        const int64_t epoch = OAuthCredentialReader::parseIsoExpiryEpoch(resetVal.toString());
        if (epoch > 0) {
            win.resetTimeIso = QDateTime::fromSecsSinceEpoch(epoch, Qt::UTC).toString(Qt::ISODate);
        }
    } else if (resetVal.isDouble()) {
        int64_t epoch = resetVal.toInteger();
        if (epoch > 1000000000000LL) {
            epoch /= 1000;
        }
        if (epoch > 0) {
            win.resetTimeIso = QDateTime::fromSecsSinceEpoch(epoch, Qt::UTC).toString(Qt::ISODate);
        }
    }
    return win;
}

QByteArray stripUtf8Bom(const QByteArray &raw)
{
    return raw.startsWith("\xEF\xBB\xBF") ? raw.mid(3) : raw;
}

#ifdef Q_OS_MACOS
QString findMacKeychainAccount(const QString &service)
{
    if (service.isEmpty()) {
        return qEnvironmentVariable("USER", QStringLiteral("claude"));
    }
    QProcess proc;
    proc.start(QStringLiteral("/usr/bin/security"),
               {QStringLiteral("find-generic-password"), QStringLiteral("-s"), service});
    if (proc.waitForFinished(3000) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) {
        const QString combined = QString::fromUtf8(proc.readAllStandardOutput()) + QLatin1Char('\n')
                               + QString::fromUtf8(proc.readAllStandardError());
        static const QRegularExpression acctRe(QStringLiteral("\"acct\"<blob>=\"([^\"]*)\""));
        const auto m = acctRe.match(combined);
        if (m.hasMatch() && !m.captured(1).isEmpty()) {
            return m.captured(1);
        }
    }
    return qEnvironmentVariable("USER", QStringLiteral("claude"));
}

QByteArray readMacKeychainSecret(const QString &service)
{
    if (service.isEmpty()) {
        return {};
    }
    QProcess proc;
    proc.start(QStringLiteral("/usr/bin/security"),
               {QStringLiteral("find-generic-password"), QStringLiteral("-s"), service, QStringLiteral("-w")});
    if (!proc.waitForFinished(3000) || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        return {};
    }
    QByteArray out = proc.readAllStandardOutput();
    if (out.endsWith('\n')) {
        out.chop(1);
    }
    // macOS security(1) emits hex when a stored secret contains newlines or non-ASCII bytes.
    const QByteArray trimmed = out.trimmed();
    if (!trimmed.startsWith('{') && trimmed.size() >= 4 && (trimmed.size() % 2) == 0) {
        const QByteArray decoded = QByteArray::fromHex(trimmed);
        if (decoded.trimmed().startsWith('{')) {
            return decoded;
        }
    }
    return out;
}

bool writeMacKeychainSecret(const QString &service, const QByteArray &payload)
{
    if (service.isEmpty() || payload.isEmpty()) {
        return false;
    }
    auto hasControlChars = [](const QByteArray &bytes) {
        for (const char ch : bytes) {
            if (ch == '\n' || ch == '\r' || ch == '\0') {
                return true;
            }
        }
        return false;
    };
    const QString account = findMacKeychainAccount(service);
    // Reject control characters before passing to `security -i` via stdin so tokens
    // never appear in process argv (`ps`) and cannot break interactive command framing.
    if (hasControlChars(service.toUtf8()) || hasControlChars(account.toUtf8()) || hasControlChars(payload)) {
        return false;
    }
    auto escapeForSecurity = [](const QString &raw) {
        QString s = raw;
        s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        s.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        return s;
    };
    const QString commandLine = QStringLiteral("add-generic-password -U -s \"%1\" -a \"%2\" -w \"%3\"\n")
        .arg(escapeForSecurity(service), escapeForSecurity(account), escapeForSecurity(QString::fromUtf8(payload)));

    QProcess proc;
    proc.start(QStringLiteral("/usr/bin/security"), {QStringLiteral("-i")});
    if (!proc.waitForStarted(3000)) {
        return false;
    }
    const QByteArray cmdBytes = commandLine.toUtf8();
    if (proc.write(cmdBytes) != cmdBytes.size()) {
        proc.kill();
        return false;
    }
    proc.closeWriteChannel();
    return proc.waitForFinished(3000) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}
#endif

QString extractIdFromKeyOrId(const QString &keyOrId)
{
    const QString trimmed = keyOrId.trimmed();
    if (trimmed.startsWith(QStringLiteral("claude:"), Qt::CaseInsensitive)) {
        return trimmed.mid(7).trimmed();
    }
    return trimmed;
}

}

QString ClaudeParser::buildProfileKey(const QString &accountId)
{
    return QStringLiteral("claude:%1").arg(accountId.trimmed().toLower());
}

QString ClaudeParser::macKeychainServiceName(const QString &configDir, const QString &defaultConfigDir)
{
    const QString base = QStringLiteral("Claude Code-credentials");
    if (configDir.trimmed().isEmpty() || sameDirPath(configDir, defaultConfigDir)) {
        return base;
    }
    const QString canon = QFileInfo(configDir.trimmed()).canonicalFilePath();
    const QString pathForHash = QDir::cleanPath(QDir::fromNativeSeparators(canon.isEmpty() ? configDir.trimmed() : canon));
    const QByteArray hash = QCryptographicHash::hash(pathForHash.toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
    return base + QLatin1Char('-') + QString::fromLatin1(hash);
}

QString ClaudeParser::normalizeTier(const QString &subscriptionType, const QString &rateLimitTier)
{
    const QString sub = QuotaStore::normalize_tier(subscriptionType);
    if (!sub.isEmpty()) {
        return sub;
    }
    const QString tier = rateLimitTier.trimmed().toLower();
    if (tier.contains(QStringLiteral("enterprise"))) {
        return QStringLiteral("enterprise");
    }
    if (tier.contains(QStringLiteral("team"))) {
        return QStringLiteral("team");
    }
    if (tier.contains(QStringLiteral("max"))) {
        return QStringLiteral("max");
    }
    if (tier.contains(QStringLiteral("pro"))) {
        return QStringLiteral("pro");
    }
    if (tier.contains(QStringLiteral("free"))) {
        return QStringLiteral("free");
    }
    return QuotaStore::normalize_tier(rateLimitTier);
}

ClaudeAuthSnapshot ClaudeParser::parseCredentialsJson(const QByteArray &jsonBytes,
                                                      const QString &configDir,
                                                      const QString &credentialsPath)
{
    ClaudeAuthSnapshot auth;
    auth.configDir = configDir;
    auth.credentialsFilePath = credentialsPath;

    const QJsonDocument doc = QJsonDocument::fromJson(stripUtf8Bom(jsonBytes));
    if (!doc.isObject()) {
        return auth;
    }
    const QJsonObject root = doc.object();
    const QJsonObject oauth = root.value(QStringLiteral("claudeAiOauth")).isObject()
        ? root.value(QStringLiteral("claudeAiOauth")).toObject()
        : root;

    auto readStr = [&](const QString &k1, const QString &k2 = {}) {
        QString v = oauth.value(k1).toString().trimmed();
        if (v.isEmpty() && !k2.isEmpty()) {
            v = oauth.value(k2).toString().trimmed();
        }
        if (v.isEmpty()) {
            v = root.value(k1).toString().trimmed();
        }
        if (v.isEmpty() && !k2.isEmpty()) {
            v = root.value(k2).toString().trimmed();
        }
        return v;
    };

    auth.accessToken = readStr(QStringLiteral("accessToken"), QStringLiteral("access_token"));
    auth.refreshToken = readStr(QStringLiteral("refreshToken"), QStringLiteral("refresh_token"));
    auth.subscriptionType = readStr(QStringLiteral("subscriptionType"), QStringLiteral("subscription_type"));
    auth.rateLimitTier = readStr(QStringLiteral("rateLimitTier"), QStringLiteral("rate_limit_tier"));

    if (oauth.contains(QStringLiteral("expiresAt"))) {
        auth.expiresAtMs = parseExpiresAtMs(oauth.value(QStringLiteral("expiresAt")));
    } else if (oauth.contains(QStringLiteral("expires_at"))) {
        auth.expiresAtMs = parseExpiresAtMs(oauth.value(QStringLiteral("expires_at")));
    } else if (root.contains(QStringLiteral("expiresAt"))) {
        auth.expiresAtMs = parseExpiresAtMs(root.value(QStringLiteral("expiresAt")));
    } else if (root.contains(QStringLiteral("expires_at"))) {
        auth.expiresAtMs = parseExpiresAtMs(root.value(QStringLiteral("expires_at")));
    }

    auth.valid = !auth.accessToken.isEmpty() || !auth.refreshToken.isEmpty();
    return auth;
}

void ClaudeParser::mergeAccountMetadataJson(const QByteArray &claudeJsonBytes, ClaudeAuthSnapshot &auth)
{
    const QJsonDocument doc = QJsonDocument::fromJson(stripUtf8Bom(claudeJsonBytes));
    if (!doc.isObject()) {
        return;
    }
    const QJsonObject root = doc.object();
    const QJsonObject oauthAcc = root.value(QStringLiteral("oauthAccount")).toObject();
    if (oauthAcc.isEmpty()) {
        return;
    }

    QString email = oauthAcc.value(QStringLiteral("emailAddress")).toString().trimmed();
    if (email.isEmpty()) {
        email = oauthAcc.value(QStringLiteral("email")).toString().trimmed();
    }
    if (!email.isEmpty()) {
        auth.email = email;
    }

    const QString display = oauthAcc.value(QStringLiteral("displayName")).toString().trimmed();
    if (!display.isEmpty()) {
        auth.displayName = display;
    }

    const QString org = oauthAcc.value(QStringLiteral("organizationName")).toString().trimmed();
    if (!org.isEmpty()) {
        auth.organizationName = org;
    }

    if (auth.subscriptionType.isEmpty()) {
        const QString sub = oauthAcc.value(QStringLiteral("subscriptionType")).toString(
            oauthAcc.value(QStringLiteral("billingType")).toString()).trimmed();
        if (!sub.isEmpty()) {
            auth.subscriptionType = sub;
        }
    }
}

ClaudeUsageReport ClaudeParser::parseUsageJson(const QByteArray &jsonBytes, int64_t nowEpoch)
{
    ClaudeUsageReport report;
    report.observedEpoch = nowEpoch > 0 ? nowEpoch : QDateTime::currentSecsSinceEpoch();

    const QJsonDocument doc = QJsonDocument::fromJson(stripUtf8Bom(jsonBytes));
    if (!doc.isObject()) {
        return report;
    }
    const QJsonObject root = doc.object();
    report.fiveHour = parseClaudeWindow(root.value(QStringLiteral("five_hour")));
    report.sevenDay = parseClaudeWindow(root.value(QStringLiteral("seven_day")));

    if (!report.sevenDay.hasData) {
        static const QStringList fallbackWeeklyKeys = {
            QStringLiteral("seven_day_sonnet"),
            QStringLiteral("seven_day_opus"),
            QStringLiteral("seven_day_oauth_apps"),
            QStringLiteral("seven_day_cowork")
        };
        for (const QString &key : fallbackWeeklyKeys) {
            const ClaudeRateLimitWindow cand = parseClaudeWindow(root.value(key));
            if (cand.hasData &&
                (!report.sevenDay.hasData || cand.remainingFraction < report.sevenDay.remainingFraction)) {
                report.sevenDay = cand;
            }
        }
    }

    report.valid = report.fiveHour.hasData || report.sevenDay.hasData;
    return report;
}

QByteArray ClaudeParser::updateCredentialsJson(const QByteArray &originalBytes,
                                               const QString &newAccessToken,
                                               const QString &newRefreshToken,
                                               int64_t newExpiresAtMs)
{
    if (newAccessToken.trimmed().isEmpty()) {
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(stripUtf8Bom(originalBytes));
    QJsonObject root = doc.isObject() ? doc.object() : QJsonObject{};

    auto applyFields = [&](QJsonObject &obj) {
        obj.insert(QStringLiteral("accessToken"), newAccessToken.trimmed());
        if (!newRefreshToken.trimmed().isEmpty()) {
            obj.insert(QStringLiteral("refreshToken"), newRefreshToken.trimmed());
        }
        if (newExpiresAtMs > 0) {
            obj.insert(QStringLiteral("expiresAt"), static_cast<qint64>(newExpiresAtMs));
        }
    };

    if (root.value(QStringLiteral("claudeAiOauth")).isObject() || !root.contains(QStringLiteral("accessToken"))) {
        QJsonObject oauth = root.value(QStringLiteral("claudeAiOauth")).toObject();
        applyFields(oauth);
        root.insert(QStringLiteral("claudeAiOauth"), oauth);
    } else {
        applyFields(root);
    }
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QString ClaudeUsageClient::resolveCredentialsFilePath(const QString &configDir, const QString &defaultConfigDir)
{
    if (configDir.trimmed().isEmpty()) {
        return QString();
    }
    const QString primary = QDir(configDir).filePath(QStringLiteral(".credentials.json"));
    if (QFileInfo::exists(primary)) {
        return primary;
    }
    if (sameDirPath(configDir, defaultConfigDir)) {
        const QString xdgFallback = QDir::home().filePath(QStringLiteral(".config/claude/.credentials.json"));
        if (QFileInfo::exists(xdgFallback)) {
            return xdgFallback;
        }
    }
    return primary;
}

ClaudeAuthSnapshot ClaudeUsageClient::readAuthForDir(const QString &configDir, const QString &defaultConfigDir)
{
    ClaudeAuthSnapshot auth;
    if (configDir.trimmed().isEmpty()) {
        return auth;
    }

    const QString credsPath = resolveCredentialsFilePath(configDir, defaultConfigDir);
    QFile credsFile(credsPath);
    if (credsFile.open(QIODevice::ReadOnly)) {
        auth = ClaudeParser::parseCredentialsJson(credsFile.readAll(), configDir, credsPath);
        credsFile.close();
    }

#ifdef Q_OS_MACOS
    if (!auth.valid) {
        const QString service = ClaudeParser::macKeychainServiceName(configDir, defaultConfigDir);
        const QByteArray kcBytes = readMacKeychainSecret(service);
        if (!kcBytes.isEmpty()) {
            auth = ClaudeParser::parseCredentialsJson(kcBytes, configDir, credsPath);
            if (auth.valid) {
                auth.fromKeychain = true;
                auth.keychainService = service;
            }
        }
    }
#endif

    // Read metadata (.claude.json) for email & display name.
    QStringList metaPaths;
    metaPaths << QDir(configDir).filePath(QStringLiteral(".claude.json"));
    if (sameDirPath(configDir, defaultConfigDir)) {
        metaPaths << QDir(QFileInfo(defaultConfigDir).absolutePath()).filePath(QStringLiteral(".claude.json"));
    }
    for (const QString &metaPath : metaPaths) {
        QFile metaFile(metaPath);
        if (metaFile.open(QIODevice::ReadOnly)) {
            ClaudeParser::mergeAccountMetadataJson(metaFile.readAll(), auth);
            metaFile.close();
            if (!auth.email.isEmpty()) {
                break;
            }
        }
    }

    return auth;
}

std::vector<ClaudeAccountEntry> ClaudeUsageClient::loadConfiguredAccounts(const QuotaStore &store,
                                                                          QString *outSelectedId)
{
    std::vector<ClaudeAccountEntry> out;
    QString saved;
    store.get_setting(QString::fromLatin1(kClaudeAccountsSetting), saved);
    const QJsonObject root = QJsonDocument::fromJson(saved.toUtf8()).object();
    if (outSelectedId) {
        *outSelectedId = root.value(QStringLiteral("selected")).toString().trimmed();
    }
    const QJsonArray arr = root.value(QStringLiteral("profiles")).toArray();
    out.reserve(static_cast<size_t>(arr.size()));
    for (const auto &val : arr) {
        const QJsonObject obj = val.toObject();
        const QString id = obj.value(QStringLiteral("id")).toString().trimmed();
        const QString dir = obj.value(QStringLiteral("dir")).toString().trimmed();
        if (id.isEmpty() || dir.isEmpty()) {
            continue;
        }
        const QString label = obj.value(QStringLiteral("label")).toString().trimmed();
        out.push_back({id, label.isEmpty() ? QStringLiteral("Claude Code") : label, dir});
    }
    return out;
}

QString ClaudeUsageClient::selectedProfileKey(const QuotaStore &store)
{
    QString selectedId;
    const auto entries = loadConfiguredAccounts(store, &selectedId);
    if (selectedId.isEmpty()) {
        return QString();
    }
    for (const auto &entry : entries) {
        if (entry.id.compare(selectedId, Qt::CaseInsensitive) == 0) {
            return ClaudeParser::buildProfileKey(entry.id);
        }
    }
    return QString();
}

bool ClaudeUsageClient::setSelectedAccount(QuotaStore &store, const QString &accountIdOrProfileKey)
{
    const QString targetId = extractIdFromKeyOrId(accountIdOrProfileKey);
    if (targetId.isEmpty()) {
        return false;
    }
    QString saved;
    store.get_setting(QString::fromLatin1(kClaudeAccountsSetting), saved);
    QJsonObject root = QJsonDocument::fromJson(saved.toUtf8()).object();
    QString matchedId;
    for (const auto &val : root.value(QStringLiteral("profiles")).toArray()) {
        const QString id = val.toObject().value(QStringLiteral("id")).toString().trimmed();
        if (id.compare(targetId, Qt::CaseInsensitive) == 0) {
            matchedId = id;
            break;
        }
    }
    if (matchedId.isEmpty()) {
        return false;
    }
    root.insert(QStringLiteral("selected"), matchedId);
    return store.set_setting(QString::fromLatin1(kClaudeAccountsSetting),
                             QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
}

bool ClaudeUsageClient::removeAccount(QuotaStore &store,
                                      const QString &accountIdOrProfileKey,
                                      const QString &defaultConfigDir)
{
    const QString targetId = extractIdFromKeyOrId(accountIdOrProfileKey);
    if (targetId.isEmpty()) {
        return false;
    }
    QString saved;
    store.get_setting(QString::fromLatin1(kClaudeAccountsSetting), saved);
    QJsonObject root = QJsonDocument::fromJson(saved.toUtf8()).object();
    QJsonArray kept;
    QString removedDir;
    QString matchedId;
    for (const auto &val : root.value(QStringLiteral("profiles")).toArray()) {
        const QJsonObject obj = val.toObject();
        const QString id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.compare(targetId, Qt::CaseInsensitive) == 0) {
            matchedId = id;
            removedDir = obj.value(QStringLiteral("dir")).toString().trimmed();
        } else {
            kept.append(val);
        }
    }
    root.insert(QStringLiteral("profiles"), kept);
    if (root.value(QStringLiteral("selected")).toString().compare(targetId, Qt::CaseInsensitive) == 0) {
        root.remove(QStringLiteral("selected"));
    }
    if (!store.set_setting(QString::fromLatin1(kClaudeAccountsSetting),
                           QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)))) {
        return false;
    }
    if (!removedDir.isEmpty() && sameDirPath(removedDir, defaultConfigDir)) {
        store.dismiss_claude_account(removedDir);
    }
    const QString key = ClaudeParser::buildProfileKey(matchedId.isEmpty() ? targetId : matchedId);
    store.delete_profile(key);
    return true;
}

bool ClaudeUsageClient::refreshToken(QNetworkAccessManager &mgr,
                                     ClaudeAuthSnapshot &auth,
                                     QString &outError,
                                     bool &outRequiresSignIn,
                                     const QString &lockRootDir)
{
    outRequiresSignIn = false;
    outError.clear();
    if (auth.refreshToken.trimmed().isEmpty()) {
        outRequiresSignIn = true;
        outError = QStringLiteral("Claude Code refresh token missing; sign in again.");
        return false;
    }

    QLockFile credentialLock(claudeLockPath(lockRootDir));
    if (!credentialLock.tryLock()) {
        outError = QStringLiteral("Claude Code credentials are busy. Try again.");
        return false;
    }

    auto readRaw = [&]() -> QByteArray {
#ifdef Q_OS_MACOS
        if (auth.fromKeychain && !auth.keychainService.isEmpty()) {
            return readMacKeychainSecret(auth.keychainService);
        }
#endif
        QFile f(auth.credentialsFilePath);
        if (!f.open(QIODevice::ReadOnly)) {
            return {};
        }
        return f.readAll();
    };

    const QByteArray originalBytes = readRaw();
    if (originalBytes.isEmpty()) {
        outError = QStringLiteral("Could not read Claude Code credentials.");
        return false;
    }
    const ClaudeAuthSnapshot original = ClaudeParser::parseCredentialsJson(
        originalBytes, auth.configDir, auth.credentialsFilePath);
    if (!original.valid || original.refreshToken != auth.refreshToken || original.accessToken != auth.accessToken) {
        if (original.valid && original.expiresAtMs > auth.expiresAtMs && !original.accessToken.isEmpty()) {
            auth.accessToken = original.accessToken;
            auth.refreshToken = original.refreshToken;
            auth.expiresAtMs = original.expiresAtMs;
            return true;
        }
        outError = QStringLiteral("Claude Code credentials changed. Refresh again.");
        return false;
    }

    const QJsonObject bodyObj{
        {QStringLiteral("grant_type"), QStringLiteral("refresh_token")},
        {QStringLiteral("refresh_token"), auth.refreshToken},
        {QStringLiteral("client_id"), QString::fromLatin1(kClaudeOAuthClientId)}
    };
    const QByteArray postBytes = QJsonDocument(bodyObj).toJson(QJsonDocument::Compact);

    QNetworkRequest req(QUrl(QString::fromLatin1(kClaudeTokenEndpoint)));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Accept", "application/json");
    req.setRawHeader("User-Agent", "claude-code/2.1.0");

    QNetworkReply *reply = mgr.post(req, postBytes);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, reply, &QNetworkReply::abort);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(10000);
    loop.exec();

    const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray respBytes = reply->isOpen() ? reply->readAll() : QByteArray();
    const QString netErr = reply->errorString();
    const auto replyErr = reply->error();
    reply->deleteLater();

    // Claude Code itself may have rotated credentials while our request was in flight.
    const QByteArray currentBytes = readRaw();
    if (!currentBytes.isEmpty() && currentBytes != originalBytes) {
        const ClaudeAuthSnapshot current = ClaudeParser::parseCredentialsJson(
            currentBytes, auth.configDir, auth.credentialsFilePath);
        if (current.valid && current.expiresAtMs >= original.expiresAtMs && !current.accessToken.isEmpty()) {
            auth.accessToken = current.accessToken;
            auth.refreshToken = current.refreshToken;
            auth.expiresAtMs = current.expiresAtMs;
            return true;
        }
        outError = QStringLiteral("Claude Code credentials changed. Refresh again.");
        return false;
    }

    if (replyErr != QNetworkReply::NoError || statusCode < 200 || statusCode >= 300) {
        const QJsonObject errRoot = QJsonDocument::fromJson(respBytes).object();
        const QString errCode = errRoot.value(QStringLiteral("error")).toString().trimmed().toLower();
        if (statusCode == 401 ||
            ((statusCode == 400 || statusCode == 403) &&
             (errCode == QStringLiteral("invalid_grant") ||
              errCode == QStringLiteral("invalid_token") ||
              errCode == QStringLiteral("unauthorized")))) {
            outRequiresSignIn = true;
            outError = QStringLiteral("Claude Code session expired; sign in again.");
        } else {
            outError = netErr.isEmpty() ? QStringLiteral("HTTP %1").arg(statusCode) : netErr;
        }
        return false;
    }

    const QJsonObject respObj = QJsonDocument::fromJson(respBytes).object();
    const QString newAccess = respObj.value(QStringLiteral("access_token")).toString().trimmed();
    const QString newRefresh = respObj.value(QStringLiteral("refresh_token")).toString().trimmed();
    const int64_t expiresIn = respObj.value(QStringLiteral("expires_in")).toInteger(3600);
    if (newAccess.isEmpty() || expiresIn <= 0) {
        outError = QStringLiteral("Invalid Claude OAuth token response.");
        return false;
    }

    const int64_t newExpiresAtMs = (QDateTime::currentSecsSinceEpoch() + (std::min<int64_t>)(expiresIn, 86400)) * 1000LL;
    const QByteArray updatedBytes = ClaudeParser::updateCredentialsJson(
        originalBytes, newAccess, newRefresh, newExpiresAtMs);
    if (updatedBytes.isEmpty()) {
        outError = QStringLiteral("Could not serialize refreshed Claude credentials.");
        return false;
    }

    bool persisted = false;
#ifdef Q_OS_MACOS
    if (auth.fromKeychain && !auth.keychainService.isEmpty()) {
        persisted = writeMacKeychainSecret(auth.keychainService, updatedBytes);
    } else
#endif
    {
        persisted = writeBytesAtomically(auth.credentialsFilePath, updatedBytes);
    }
    if (!persisted) {
        outError = QStringLiteral("Could not save refreshed Claude credentials.");
        return false;
    }

    auth.accessToken = newAccess;
    if (!newRefresh.isEmpty()) {
        auth.refreshToken = newRefresh;
    }
    auth.expiresAtMs = newExpiresAtMs;
    return true;
}

bool ClaudeUsageClient::fetchUsage(QNetworkAccessManager &mgr,
                                   const QString &accessToken,
                                   ClaudeUsageReport &outReport,
                                   int &outStatusCode,
                                   int &outRetryAfterSeconds,
                                   QString &outError)
{
    outReport = {};
    outStatusCode = 0;
    outRetryAfterSeconds = 0;
    outError.clear();

    if (accessToken.trimmed().isEmpty()) {
        outError = QStringLiteral("Missing access token");
        return false;
    }

    QNetworkRequest req(QUrl(QString::fromLatin1(kClaudeUsageEndpoint)));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setRawHeader("Authorization", QStringLiteral("Bearer %1").arg(accessToken.trimmed()).toUtf8());
    req.setRawHeader("anthropic-beta", "oauth-2025-04-20");
    req.setRawHeader("User-Agent", "claude-code/2.1.0");
    req.setRawHeader("Accept", "application/json");

    QNetworkReply *reply = mgr.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, reply, &QNetworkReply::abort);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(10000);
    loop.exec();

    outStatusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    outRetryAfterSeconds = reply->rawHeader("Retry-After").toInt();
    const QByteArray body = reply->isOpen() ? reply->readAll() : QByteArray();
    const bool ok = (reply->error() == QNetworkReply::NoError) && (outStatusCode >= 200 && outStatusCode < 300);
    if (!ok) {
        outError = timer.isActive()
            ? reply->errorString()
            : QStringLiteral("Request timed out");
    }
    reply->deleteLater();

    if (!ok) {
        return false;
    }

    outReport = ClaudeParser::parseUsageJson(body);
    if (!outReport.valid) {
        outError = QStringLiteral("No Claude usage windows returned");
        return false;
    }
    return true;
}

void ClaudeUsageClient::syncProfilesAndUsage(QuotaStore &store,
                                             QNetworkAccessManager &mgr,
                                             bool forceNetworkPoll,
                                             int refreshIntervalSeconds,
                                             int64_t &inOutLastNetworkPollEpoch,
                                             QHash<QString, int64_t> &inOutRetryAfterByKey,
                                             bool &outUpdated,
                                             QStringList &outNewlyAddedKeys,
                                             const QString &defaultConfigDir,
                                             const QString &lockRootDir)
{
    outUpdated = false;
    outNewlyAddedKeys.clear();

    QString selectedId;
    auto entries = loadConfiguredAccounts(store, &selectedId);

    // Auto-import the default ~/.claude login when signed in and not explicitly dismissed.
    const bool defaultAlreadyListed = std::any_of(entries.begin(), entries.end(), [&](const ClaudeAccountEntry &e) {
        return sameDirPath(e.dir, defaultConfigDir);
    });
    if (!defaultAlreadyListed && !defaultConfigDir.trimmed().isEmpty() &&
        !store.is_claude_account_dismissed(defaultConfigDir)) {
        const ClaudeAuthSnapshot defaultAuth = readAuthForDir(defaultConfigDir, defaultConfigDir);
        if (defaultAuth.valid) {
            QString saved;
            store.get_setting(QString::fromLatin1(kClaudeAccountsSetting), saved);
            QJsonObject root = QJsonDocument::fromJson(saved.toUtf8()).object();
            QJsonArray profiles = root.value(QStringLiteral("profiles")).toArray();

            const QString id = QStringLiteral("default");
            const QString label = !defaultAuth.email.isEmpty()
                ? defaultAuth.email
                : (!defaultAuth.displayName.isEmpty() ? defaultAuth.displayName : QStringLiteral("Claude Code"));

            profiles.append(QJsonObject{
                {QStringLiteral("id"), id},
                {QStringLiteral("label"), label},
                {QStringLiteral("dir"), QDir::toNativeSeparators(defaultConfigDir)}
            });
            root.insert(QStringLiteral("profiles"), profiles);
            if (selectedId.isEmpty()) {
                root.insert(QStringLiteral("selected"), id);
                selectedId = id;
            }
            if (store.set_setting(QString::fromLatin1(kClaudeAccountsSetting),
                                  QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)))) {
                entries.push_back({id, label, QDir::toNativeSeparators(defaultConfigDir)});
                outUpdated = true;
            }
        }
    }

    // Reconcile configured Claude entries with the profiles table.
    QSet<QString> configuredKeys;
    for (const auto &entry : entries) {
        const QString profileKey = ClaudeParser::buildProfileKey(entry.id);
        configuredKeys.insert(profileKey.toLower());

        const ClaudeAuthSnapshot auth = readAuthForDir(entry.dir, defaultConfigDir);
        const QString detectedTier = ClaudeParser::normalizeTier(auth.subscriptionType, auth.rateLimitTier);
        bool newlyInserted = false;
        if (store.upsert_claude_profile(profileKey,
                                        entry.label,
                                        auth.email,
                                        entry.id,
                                        QDir::toNativeSeparators(entry.dir),
                                        detectedTier,
                                        &newlyInserted)) {
            if (newlyInserted) {
                outNewlyAddedKeys.append(profileKey);
                outUpdated = true;
            }
        }
    }

    // Remove stale Claude profiles that are no longer in claude_accounts.
    const auto allSnapshots = store.load_snapshots();
    QHash<QString, ProfileSnapshot> snapshotByKeyLower;
    for (const auto &snap : allSnapshots) {
        if (!snap.isClaude()) {
            continue;
        }
        const QString keyLower = snap.accountEmail.toLower();
        if (!configuredKeys.contains(keyLower)) {
            if (store.delete_profile(snap.accountEmail)) {
                outUpdated = true;
            }
        } else {
            snapshotByKeyLower.insert(keyLower, snap);
        }
    }

    const int64_t nowEpoch = QDateTime::currentSecsSinceEpoch();
    inOutRetryAfterByKey.removeIf([&](auto it) {
        return !configuredKeys.contains(it.key().toLower()) || it.value() <= nowEpoch;
    });

    if (entries.empty()) {
        return;
    }

    bool hasUnpolledClaude = false;
    for (const auto &entry : entries) {
        const QString keyLower = ClaudeParser::buildProfileKey(entry.id).toLower();
        if (inOutRetryAfterByKey.value(keyLower, 0) > nowEpoch) {
            continue;
        }
        const auto snapIt = snapshotByKeyLower.constFind(keyLower);
        if (snapIt == snapshotByKeyLower.constEnd() ||
            (snapIt->lastSyncedEpoch == 0 && !snapIt->agHasData &&
             snapIt->syncState != QStringLiteral("sign_in_required"))) {
            hasUnpolledClaude = true;
            break;
        }
    }

    const int effectiveInterval = (std::max)(refreshIntervalSeconds, 60);
    const bool dueByInterval = (inOutLastNetworkPollEpoch == 0) ||
                               ((nowEpoch - inOutLastNetworkPollEpoch) >= effectiveInterval);
    if (!forceNetworkPoll && !dueByInterval && !hasUnpolledClaude) {
        for (const auto &entry : entries) {
            const QString profileKey = ClaudeParser::buildProfileKey(entry.id);
            const auto snapIt = snapshotByKeyLower.constFind(profileKey.toLower());
            if (snapIt == snapshotByKeyLower.constEnd() || !snapIt->agHasData ||
                snapIt->syncState == QStringLiteral("sign_in_required") ||
                snapIt->syncState == QStringLiteral("sync_error")) {
                continue;
            }
            const bool isSelected = !selectedId.isEmpty() && entry.id.compare(selectedId, Qt::CaseInsensitive) == 0;
            const QString desiredState = isSelected ? QStringLiteral("active") : QStringLiteral("background");
            if (snapIt->syncState != desiredState) {
                store.set_profile_sync_status(profileKey, desiredState, snapIt->lastSyncedEpoch, QString());
                outUpdated = true;
            }
        }
        return;
    }
    inOutLastNetworkPollEpoch = nowEpoch;

    for (const auto &entry : entries) {
        const QString profileKey = ClaudeParser::buildProfileKey(entry.id);
        const QString keyLower = profileKey.toLower();
        const bool isSelected = !selectedId.isEmpty() && entry.id.compare(selectedId, Qt::CaseInsensitive) == 0;
        const auto existingSnap = snapshotByKeyLower.value(keyLower);

        if (inOutRetryAfterByKey.value(keyLower, 0) > nowEpoch) {
            continue;
        }

        ClaudeAuthSnapshot auth = readAuthForDir(entry.dir, defaultConfigDir);
        if (!auth.valid) {
            const QString state = QStringLiteral("sign_in_required");
            const QString err = QStringLiteral("Sign in to Claude Code");
            if (existingSnap.syncState != state || existingSnap.syncError != err) {
                store.set_profile_sync_status(profileKey, state, 0, err);
                outUpdated = true;
            }
            continue;
        }

        // Proactively refresh an expired or soon-to-expire access token.
        if (auth.accessToken.isEmpty() ||
            (auth.expiresAtMs > 0 && auth.expiresAtMs <= (nowEpoch + 120) * 1000LL)) {
            QString refreshErr;
            bool requiresSignIn = false;
            if (!refreshToken(mgr, auth, refreshErr, requiresSignIn, lockRootDir)) {
                const QString nextState = requiresSignIn
                    ? QStringLiteral("sign_in_required")
                    : QStringLiteral("sync_error");
                if (existingSnap.syncState != nextState || existingSnap.syncError != refreshErr) {
                    store.set_profile_sync_status(profileKey, nextState, 0, refreshErr);
                    outUpdated = true;
                }
                continue;
            }
        }

        ClaudeUsageReport report;
        int statusCode = 0;
        int retryAfterSec = 0;
        QString usageErr;
        bool ok = fetchUsage(mgr, auth.accessToken, report, statusCode, retryAfterSec, usageErr);

        if (!ok && statusCode == 401 && !auth.refreshToken.isEmpty()) {
            QString refreshErr;
            bool requiresSignIn = false;
            if (refreshToken(mgr, auth, refreshErr, requiresSignIn, lockRootDir)) {
                ok = fetchUsage(mgr, auth.accessToken, report, statusCode, retryAfterSec, usageErr);
            } else {
                const QString nextState = requiresSignIn
                    ? QStringLiteral("sign_in_required")
                    : QStringLiteral("sync_error");
                if (existingSnap.syncState != nextState || existingSnap.syncError != refreshErr) {
                    store.set_profile_sync_status(profileKey, nextState, 0, refreshErr);
                    outUpdated = true;
                }
                continue;
            }
        }

        if (ok && report.valid) {
            std::vector<AntigravityQuotaRecord> records;
            if (report.fiveHour.hasData) {
                records.push_back({
                    profileKey,
                    QStringLiteral("Claude Code"),
                    QStringLiteral("5h"),
                    QStringLiteral("claude_code"),
                    report.fiveHour.remainingFraction,
                    report.fiveHour.resetTimeIso,
                    nowEpoch
                });
            }
            if (report.sevenDay.hasData) {
                records.push_back({
                    profileKey,
                    QStringLiteral("Claude Code"),
                    QStringLiteral("weekly"),
                    QStringLiteral("claude_code"),
                    report.sevenDay.remainingFraction,
                    report.sevenDay.resetTimeIso,
                    nowEpoch
                });
            }
            if (!records.empty()) {
                store.replace_antigravity_quotas(profileKey, records);
            }
            const QString tier = ClaudeParser::normalizeTier(auth.subscriptionType, auth.rateLimitTier);
            if (!tier.isEmpty()) {
                store.set_profile_detected_tier(profileKey, tier);
            }
            store.set_profile_sync_status(
                profileKey,
                isSelected ? QStringLiteral("active") : QStringLiteral("background"),
                nowEpoch,
                QString());
            outUpdated = true;
        } else if (statusCode == 429) {
            const int waitSecs = std::clamp(retryAfterSec > 0 ? retryAfterSec : 180, 120, 3600);
            inOutRetryAfterByKey.insert(keyLower, nowEpoch + waitSecs);
            // Preserve the last good quota reading when rate-limited by Anthropic.
            if (!existingSnap.agHasData) {
                store.set_profile_sync_status(profileKey, QStringLiteral("sync_error"), 0,
                                              QStringLiteral("Rate limited; retrying shortly"));
                outUpdated = true;
            }
        } else if (statusCode == 401 || statusCode == 403) {
            const QString err = QStringLiteral("Claude Code sign-in expired; sign in again");
            if (existingSnap.syncState != QStringLiteral("sign_in_required") || existingSnap.syncError != err) {
                store.set_profile_sync_status(profileKey, QStringLiteral("sign_in_required"), 0, err);
                outUpdated = true;
            }
        } else {
            const QString err = usageErr.isEmpty()
                ? (statusCode > 0 ? QStringLiteral("Usage request failed (HTTP %1)").arg(statusCode)
                                  : QStringLiteral("Usage request failed"))
                : usageErr;
            if (existingSnap.syncState != QStringLiteral("sync_error") || existingSnap.syncError != err) {
                store.set_profile_sync_status(profileKey, QStringLiteral("sync_error"), 0, err);
                outUpdated = true;
            }
        }
    }
}
