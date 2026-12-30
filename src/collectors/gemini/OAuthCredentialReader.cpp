#include "collectors/gemini/OAuthCredentialReader.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlQuery>
#include <QSqlDatabase>
#include <QSqlError>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QDateTime>
#include <QEventLoop>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <algorithm>
#include <atomic>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "bcrypt.lib")
#endif

namespace {
std::atomic<uint64_t> s_readerConnCounter{0};

int64_t normalizeEpochTimestamp(int64_t val)
{
    if (val <= 0) {
        return 0;
    }
    return val > 1000000000000LL ? (val / 1000) : val;
}

QVector<OAuthClientPair> loadEnvOAuthClients()
{
    QVector<OAuthClientPair> out;
    auto appendUnique = [&](const QString &id, const QString &secret) {
        const QString cleanId = id.trimmed();
        const QString cleanSecret = secret.trimmed();
        if (cleanId.isEmpty()) {
            return;
        }
        for (const auto &existing : out) {
            if (existing.clientId == cleanId && existing.clientSecret == cleanSecret) {
                return;
            }
        }
        out.push_back({cleanId, cleanSecret});
    };

    const QString singleId = qEnvironmentVariable("ANTIGRAVITY_OAUTH_CLIENT_ID").trimmed();
    const QString singleSecret = qEnvironmentVariable("ANTIGRAVITY_OAUTH_CLIENT_SECRET").trimmed();
    if (!singleId.isEmpty()) {
        appendUnique(singleId, singleSecret);
    }

    const QString rawList = qEnvironmentVariable("ANTIGRAVITY_OAUTH_CLIENTS");
    for (const QString &entry : rawList.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QStringList parts = entry.split(QLatin1Char('|'));
        if (parts.size() >= 3) {
            appendUnique(parts[1], parts[2]);
        }
    }
    return out;
}

void searchJsonObjectForTokens(const QJsonObject &obj, ExtractedOAuthCredentials &creds)
{
    if (obj.contains(QStringLiteral("refresh_token"))) {
        const QString val = obj.value(QStringLiteral("refresh_token")).toString();
        if (!val.isEmpty()) {
            creds.refreshToken = val;
        }
    } else if (obj.contains(QStringLiteral("refreshToken"))) {
        const QString val = obj.value(QStringLiteral("refreshToken")).toString();
        if (!val.isEmpty()) {
            creds.refreshToken = val;
        }
    }

    if (obj.contains(QStringLiteral("access_token"))) {
        const QString val = obj.value(QStringLiteral("access_token")).toString();
        if (!val.isEmpty()) {
            creds.accessToken = val;
        }
    } else if (obj.contains(QStringLiteral("accessToken"))) {
        const QString val = obj.value(QStringLiteral("accessToken")).toString();
        if (!val.isEmpty()) {
            creds.accessToken = val;
        }
    } else if (obj.contains(QStringLiteral("token")) && creds.accessToken.isEmpty()) {
        const QJsonValue tokenVal = obj.value(QStringLiteral("token"));
        if (tokenVal.isString()) {
            const QString val = tokenVal.toString();
            if (!val.isEmpty()) {
                creds.accessToken = val;
            }
        }
    }

    if (obj.contains(QStringLiteral("email"))) {
        const QString val = obj.value(QStringLiteral("email")).toString();
        if (!val.isEmpty()) {
            creds.email = val;
        }
    } else if (obj.contains(QStringLiteral("account"))) {
        const QJsonObject acc = obj.value(QStringLiteral("account")).toObject();
        if (acc.contains(QStringLiteral("label"))) {
            const QString val = acc.value(QStringLiteral("label")).toString();
            if (!val.isEmpty()) {
                creds.email = val;
            }
        } else if (acc.contains(QStringLiteral("email"))) {
            const QString val = acc.value(QStringLiteral("email")).toString();
            if (!val.isEmpty()) {
                creds.email = val;
            }
        }
    } else if (obj.contains(QStringLiteral("user"))) {
        const QJsonObject usr = obj.value(QStringLiteral("user")).toObject();
        if (usr.contains(QStringLiteral("email"))) {
            const QString val = usr.value(QStringLiteral("email")).toString();
            if (!val.isEmpty()) {
                creds.email = val;
            }
        }
    }

    if (creds.email.isEmpty()) {
        QString idToken;
        if (obj.contains(QStringLiteral("id_token"))) {
            idToken = obj.value(QStringLiteral("id_token")).toString();
        } else if (obj.contains(QStringLiteral("idToken"))) {
            idToken = obj.value(QStringLiteral("idToken")).toString();
        }
        if (!idToken.isEmpty()) {
            const QString extractedEmail = OAuthCredentialReader::extractEmailFromIdToken(idToken);
            if (!extractedEmail.isEmpty()) {
                creds.email = extractedEmail;
            }
        }
        if (creds.email.isEmpty() && obj.contains(QStringLiteral("id_token_email"))) {
            const QString val = obj.value(QStringLiteral("id_token_email")).toString().trimmed();
            if (!val.isEmpty()) {
                creds.email = val;
            }
        }
    }

    if (obj.contains(QStringLiteral("expiry"))) {
        const QJsonValue expiryVal = obj.value(QStringLiteral("expiry"));
        if (expiryVal.isString()) {
            const int64_t parsed = OAuthCredentialReader::parseIsoExpiryEpoch(expiryVal.toString());
            if (parsed > 0) {
                creds.expiresAt = parsed;
            }
        } else if (expiryVal.isDouble()) {
            const int64_t val = normalizeEpochTimestamp(expiryVal.toInteger());
            if (val > 0) {
                creds.expiresAt = val;
            }
        }
    } else if (obj.contains(QStringLiteral("expires_at"))) {
        const QJsonValue valObj = obj.value(QStringLiteral("expires_at"));
        const int64_t val = valObj.isString()
            ? OAuthCredentialReader::parseIsoExpiryEpoch(valObj.toString())
            : normalizeEpochTimestamp(valObj.toInteger());
        if (val > 0) {
            creds.expiresAt = val;
        }
    } else if (obj.contains(QStringLiteral("expiresAt"))) {
        const QJsonValue valObj = obj.value(QStringLiteral("expiresAt"));
        const int64_t val = valObj.isString()
            ? OAuthCredentialReader::parseIsoExpiryEpoch(valObj.toString())
            : normalizeEpochTimestamp(valObj.toInteger());
        if (val > 0) {
            creds.expiresAt = val;
        }
    } else if (obj.contains(QStringLiteral("expiry_date"))) {
        const int64_t val = normalizeEpochTimestamp(obj.value(QStringLiteral("expiry_date")).toInteger());
        if (val > 0) {
            creds.expiresAt = val;
        }
    } else if (obj.contains(QStringLiteral("expiryDate"))) {
        const int64_t val = normalizeEpochTimestamp(obj.value(QStringLiteral("expiryDate")).toInteger());
        if (val > 0) {
            creds.expiresAt = val;
        }
    }

    if (obj.contains(QStringLiteral("client_id"))) {
        const QString val = obj.value(QStringLiteral("client_id")).toString();
        if (!val.isEmpty()) {
            creds.clientId = val;
        }
    } else if (obj.contains(QStringLiteral("clientId"))) {
        const QString val = obj.value(QStringLiteral("clientId")).toString();
        if (!val.isEmpty()) {
            creds.clientId = val;
        }
    }

    if (obj.contains(QStringLiteral("client_secret"))) {
        const QString val = obj.value(QStringLiteral("client_secret")).toString();
        if (!val.isEmpty()) {
            creds.clientSecret = val;
        }
    } else if (obj.contains(QStringLiteral("clientSecret"))) {
        const QString val = obj.value(QStringLiteral("clientSecret")).toString();
        if (!val.isEmpty()) {
            creds.clientSecret = val;
        }
    }

    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (it.value().isObject()) {
            searchJsonObjectForTokens(it.value().toObject(), creds);
        } else if (it.value().isArray()) {
            const QJsonArray arr = it.value().toArray();
            for (const auto &item : arr) {
                if (item.isObject()) {
                    searchJsonObjectForTokens(item.toObject(), creds);
                }
            }
        } else if (it.value().isString()) {
            const QString nested = it.value().toString().trimmed();
            if (nested.startsWith(QLatin1Char('{')) || nested.startsWith(QLatin1Char('['))) {
                const QJsonDocument nestedDoc = QJsonDocument::fromJson(nested.toUtf8());
                if (nestedDoc.isObject()) {
                    searchJsonObjectForTokens(nestedDoc.object(), creds);
                } else if (nestedDoc.isArray()) {
                    for (const auto &item : nestedDoc.array()) {
                        if (item.isObject()) {
                            searchJsonObjectForTokens(item.toObject(), creds);
                        }
                    }
                }
            }
        }
    }
}

ExtractedOAuthCredentials parseJsonCredentials(const QByteArray &jsonBytes)
{
    ExtractedOAuthCredentials creds;
    QByteArray effectiveBytes = jsonBytes.trimmed();
    if (effectiveBytes.isEmpty()) {
        return creds;
    }

    if (effectiveBytes.startsWith('"')) {
        const QByteArray wrapped = QByteArray("{\"v\":") + effectiveBytes + QByteArray("}");
        const QJsonDocument wrapDoc = QJsonDocument::fromJson(wrapped);
        if (wrapDoc.isObject()) {
            const QString inner = wrapDoc.object().value(QStringLiteral("v")).toString();
            if (!inner.isEmpty()) {
                effectiveBytes = inner.toUtf8();
            }
        }
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(effectiveBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        return creds;
    }

    if (doc.isObject()) {
        searchJsonObjectForTokens(doc.object(), creds);
    } else if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        for (const auto &item : arr) {
            if (item.isObject()) {
                searchJsonObjectForTokens(item.toObject(), creds);
            }
        }
    }

    return creds;
}

void mergeCredentials(ExtractedOAuthCredentials &target, const ExtractedOAuthCredentials &incoming)
{
    if (target.email.isEmpty() && !incoming.email.isEmpty()) {
        target.email = incoming.email;
    }
    if (target.accessToken.isEmpty() && !incoming.accessToken.isEmpty()) {
        target.accessToken = incoming.accessToken;
    }
    if (target.refreshToken.isEmpty() && !incoming.refreshToken.isEmpty()) {
        target.refreshToken = incoming.refreshToken;
    }
    if (target.expiresAt == 0 && incoming.expiresAt > 0) {
        target.expiresAt = incoming.expiresAt;
    }
    if (target.clientId.isEmpty() && !incoming.clientId.isEmpty()) {
        target.clientId = incoming.clientId;
    }
    if (target.clientSecret.isEmpty() && !incoming.clientSecret.isEmpty()) {
        target.clientSecret = incoming.clientSecret;
    }
}

bool emailsMatchOrUnknown(const QString &expectedEmail, const QString &foundEmail)
{
    if (expectedEmail.isEmpty() ||
        foundEmail.isEmpty() ||
        expectedEmail.endsWith(QStringLiteral("@local"), Qt::CaseInsensitive)) {
        return true;
    }
    return expectedEmail.compare(foundEmail, Qt::CaseInsensitive) == 0;
}

}

OAuthCredentialReader::OAuthCredentialReader(QNetworkAccessManager *networkManager)
    : m_networkManager(networkManager)
{
}

QByteArray OAuthCredentialReader::unwrapBufferJsonIfNeeded(const QByteArray &payload)
{
    const QByteArray trimmed = payload.trimmed();
    if (!trimmed.startsWith('{')) {
        return payload;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return payload;
    }

    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("type")).toString() != QStringLiteral("Buffer") ||
        !obj.value(QStringLiteral("data")).isArray()) {
        return payload;
    }

    const QJsonArray arr = obj.value(QStringLiteral("data")).toArray();
    QByteArray out;
    out.reserve(arr.size());
    for (const auto &item : arr) {
        if (!item.isDouble()) {
            return payload;
        }
        const int byteVal = item.toInt(-1);
        if (byteVal < 0 || byteVal > 255) {
            return payload;
        }
        out.append(static_cast<char>(byteVal));
    }

    return out.isEmpty() ? payload : out;
}

QByteArray OAuthCredentialReader::loadElectronMasterKey(const QString &agUserDir)
{
    if (agUserDir.isEmpty()) {
        return QByteArray();
    }

    const QStringList candidates = {
        QDir(agUserDir).filePath(QStringLiteral("Local State")),
        QDir(agUserDir).filePath(QStringLiteral("../Local State"))
    };

    for (const QString &path : candidates) {
        QFile file(path);
        if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
            continue;
        }
        const QByteArray raw = file.readAll();
        file.close();

        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            continue;
        }

        const QJsonObject osCrypt = doc.object().value(QStringLiteral("os_crypt")).toObject();
        const QString encKeyB64 = osCrypt.value(QStringLiteral("encrypted_key")).toString();
        if (encKeyB64.isEmpty()) {
            continue;
        }

        const QByteArray decoded = QByteArray::fromBase64(encKeyB64.toUtf8());
        if (!decoded.startsWith("DPAPI") || decoded.size() <= 5) {
            continue;
        }

#ifdef Q_OS_WIN
        const QByteArray dpapiBlob = decoded.mid(5);
        DATA_BLOB inBlob;
        DATA_BLOB outBlob;
        inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(dpapiBlob.data()));
        inBlob.cbData = static_cast<DWORD>(dpapiBlob.size());
        if (CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, 0, &outBlob)) {
            QByteArray masterKey(reinterpret_cast<const char*>(outBlob.pbData), static_cast<qsizetype>(outBlob.cbData));
            LocalFree(outBlob.pbData);
            return masterKey;
        }
#endif
    }

    return QByteArray();
}

QByteArray OAuthCredentialReader::decryptAes256Gcm(const QByteArray &key,
                                                  const QByteArray &nonce,
                                                  const QByteArray &ciphertext,
                                                  const QByteArray &tag)
{
#ifdef Q_OS_WIN
    if (key.size() != 32 || nonce.size() != 12 || tag.size() != 16 || ciphertext.isEmpty()) {
        return QByteArray();
    }

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) {
        return QByteArray();
    }

    if (BCryptSetProperty(hAlg,
                          BCRYPT_CHAINING_MODE,
                          reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                          static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)),
                          0) < 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return QByteArray();
    }

    BCRYPT_KEY_HANDLE hKey = nullptr;
    if (BCryptGenerateSymmetricKey(hAlg,
                                   &hKey,
                                   nullptr,
                                   0,
                                   reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),
                                   static_cast<ULONG>(key.size()),
                                   0) < 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return QByteArray();
    }

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = reinterpret_cast<PUCHAR>(const_cast<char*>(nonce.data()));
    authInfo.cbNonce = static_cast<ULONG>(nonce.size());
    authInfo.pbTag = reinterpret_cast<PUCHAR>(const_cast<char*>(tag.data()));
    authInfo.cbTag = static_cast<ULONG>(tag.size());

    QByteArray plaintext(ciphertext.size(), Qt::Uninitialized);
    ULONG bytesWritten = 0;
    const NTSTATUS status = BCryptDecrypt(
        hKey,
        reinterpret_cast<PUCHAR>(const_cast<char*>(ciphertext.data())),
        static_cast<ULONG>(ciphertext.size()),
        &authInfo,
        nullptr,
        0,
        reinterpret_cast<PUCHAR>(plaintext.data()),
        static_cast<ULONG>(plaintext.size()),
        &bytesWritten,
        0
    );

    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);

    if (status >= 0) {
        plaintext.resize(static_cast<qsizetype>(bytesWritten));
        return plaintext;
    }
#else
    Q_UNUSED(key);
    Q_UNUSED(nonce);
    Q_UNUSED(ciphertext);
    Q_UNUSED(tag);
#endif

    return QByteArray();
}

QByteArray OAuthCredentialReader::decryptSecretIfProtected(const QByteArray &payload, const QByteArray &masterKey)
{
    if (payload.isEmpty()) {
        return payload;
    }

    const QByteArray bytes = unwrapBufferJsonIfNeeded(payload);

    if (bytes.startsWith("v10") || bytes.startsWith("v11")) {
        if (masterKey.size() == 32 && bytes.size() > 31) {
            const QByteArray nonce = bytes.mid(3, 12);
            const QByteArray ciphertext = bytes.mid(15, bytes.size() - 31);
            const QByteArray tag = bytes.right(16);
            const QByteArray aesPlain = decryptAes256Gcm(masterKey, nonce, ciphertext, tag);
            if (!aesPlain.isEmpty()) {
                return aesPlain;
            }
        }

#ifdef Q_OS_WIN
        DATA_BLOB inBlob;
        DATA_BLOB outBlob;
        const QByteArray cipherData = bytes.mid(3);
        inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(cipherData.data()));
        inBlob.cbData = static_cast<DWORD>(cipherData.size());
        if (CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, 0, &outBlob)) {
            QByteArray decrypted(reinterpret_cast<const char*>(outBlob.pbData), static_cast<qsizetype>(outBlob.cbData));
            LocalFree(outBlob.pbData);
            return decrypted;
        }
#endif
    }

#ifdef Q_OS_WIN
    DATA_BLOB inBlob;
    DATA_BLOB outBlob;
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data()));
    inBlob.cbData = static_cast<DWORD>(bytes.size());
    if (CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, 0, &outBlob)) {
        QByteArray decrypted(reinterpret_cast<const char*>(outBlob.pbData), static_cast<qsizetype>(outBlob.cbData));
        LocalFree(outBlob.pbData);
        return decrypted;
    }
#endif

    return bytes;
}

static QJsonObject idTokenClaims(const QString &jwt)
{
    const auto parts = jwt.split(QLatin1Char('.'));
    if (parts.size() < 2) {
        return {};
    }
    return QJsonDocument::fromJson(QByteArray::fromBase64(parts[1].toUtf8(), QByteArray::Base64UrlEncoding)).object();
}

QString OAuthCredentialReader::extractEmailFromIdToken(const QString &jwt)
{
    return idTokenClaims(jwt).value(QStringLiteral("email")).toString().trimmed();
}

QString OAuthCredentialReader::extractClientFromIdToken(const QString &jwt)
{
    const auto claims = idTokenClaims(jwt);
    const auto client = claims.value(QStringLiteral("azp")).toString();
    return client.isEmpty() ? claims.value(QStringLiteral("aud")).toString() : client;
}

int64_t OAuthCredentialReader::parseIsoExpiryEpoch(const QString &isoStr)
{
    QString cleaned = isoStr.trimmed();
    if (cleaned.isEmpty()) {
        return 0;
    }
    // Truncate RFC3339 fractional seconds beyond 3 digits (e.g. Go nanosecond timestamps).
    static const QRegularExpression subMsRe(QStringLiteral(R"((\.\d{3})\d+(?=[Zz+\-]|$))"));
    cleaned.replace(subMsRe, QStringLiteral("\\1"));

    QDateTime dt = QDateTime::fromString(cleaned, Qt::ISODateWithMs);
    if (!dt.isValid()) {
        dt = QDateTime::fromString(cleaned, Qt::ISODate);
    }
    return dt.isValid() ? dt.toUTC().toSecsSinceEpoch() : 0;
}

QVector<OAuthClientPair> OAuthCredentialReader::oauthClientCandidates(const QString &preferredClientId,
                                                                      const QString &preferredClientSecret)
{
    const auto envClients = loadEnvOAuthClients();
    QVector<OAuthClientPair> out;
    auto appendUnique = [&](const QString &id, const QString &secret) {
        const QString cleanId = id.trimmed();
        if (cleanId.isEmpty()) {
            return;
        }
        QString resolvedSecret = secret.trimmed();
        if (resolvedSecret.isEmpty()) {
            for (const auto &envPair : envClients) {
                if (envPair.clientId == cleanId && !envPair.clientSecret.isEmpty()) {
                    resolvedSecret = envPair.clientSecret;
                    break;
                }
            }
        }
        for (const auto &existing : out) {
            if (existing.clientId == cleanId && existing.clientSecret == resolvedSecret) {
                return;
            }
        }
        out.push_back({cleanId, resolvedSecret});
    };

    if (!preferredClientId.trimmed().isEmpty()) {
        appendUnique(preferredClientId, preferredClientSecret);
    }
    for (const auto &envPair : envClients) {
        appendUnique(envPair.clientId, envPair.clientSecret);
    }
    return out;
}

ExtractedOAuthCredentials OAuthCredentialReader::readCredentialsFromUserDir(const QString &agUserDir)
{
    ExtractedOAuthCredentials creds;
    if (agUserDir.isEmpty()) {
        return creds;
    }

    const QByteArray masterKey = loadElectronMasterKey(agUserDir);

    QString vscdbPath = QDir(agUserDir).filePath(QStringLiteral("User/globalStorage/state.vscdb"));
    if (!QFile::exists(vscdbPath)) {
        vscdbPath = QDir(agUserDir).filePath(QStringLiteral("globalStorage/state.vscdb"));
    }
    if (!QFile::exists(vscdbPath)) {
        vscdbPath = QDir(agUserDir).filePath(QStringLiteral("state.vscdb"));
    }

    if (QFile::exists(vscdbPath)) {
        const uint64_t uid = s_readerConnCounter.fetch_add(1, std::memory_order_relaxed);
        const QString connName = QStringLiteral("OAuthDb_%1").arg(uid);

        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
            db.setDatabaseName(QStringLiteral("file:%1?mode=ro").arg(vscdbPath));
            db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_URI;QSQLITE_ENABLE_SHARED_CACHE"));

            if (db.open()) {
                QSqlQuery query(db);
                query.exec(QStringLiteral("PRAGMA query_only = ON;"));
                query.exec(QStringLiteral("PRAGMA busy_timeout = 2000;"));

                if (query.exec(QStringLiteral("SELECT key, value FROM ItemTable;"))) {
                    while (query.next()) {
                        const QString key = query.value(0).toString().toLower();
                        if (key.contains(QStringLiteral("secret://")) ||
                            key.contains(QStringLiteral("auth")) ||
                            key.contains(QStringLiteral("google")) ||
                            key.contains(QStringLiteral("antigravity")) ||
                            key.contains(QStringLiteral("token")) ||
                            key.contains(QStringLiteral("session")) ||
                            key.contains(QStringLiteral("oauth"))) {

                            const QByteArray rawVal = query.value(1).toByteArray();
                            const QByteArray decrypted = decryptSecretIfProtected(rawVal, masterKey);
                            ExtractedOAuthCredentials parsed = parseJsonCredentials(decrypted);

                            if (!parsed.refreshToken.isEmpty() || !parsed.accessToken.isEmpty()) {
                                mergeCredentials(creds, parsed);
                                if (!creds.refreshToken.isEmpty() && !creds.accessToken.isEmpty()) {
                                    break;
                                }
                            }
                        }
                    }
                }
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(connName);

        if (!creds.refreshToken.isEmpty() || !creds.accessToken.isEmpty()) {
            return creds;
        }
    }

    const QStringList searchDirs = {
        QDir(agUserDir).filePath(QStringLiteral("User/globalStorage")),
        QDir(agUserDir).filePath(QStringLiteral("globalStorage")),
        agUserDir
    };

    for (const auto &dirPath : searchDirs) {
        const QDir dir(dirPath);
        if (!dir.exists()) {
            continue;
        }

        const auto jsonFiles = dir.entryList(QStringList() << QStringLiteral("*.json"), QDir::Files);
        for (const auto &file : jsonFiles) {
            QFile f(dir.filePath(file));
            if (f.open(QIODevice::ReadOnly)) {
                const QByteArray content = f.readAll();
                f.close();
                const QByteArray decrypted = decryptSecretIfProtected(content, masterKey);
                ExtractedOAuthCredentials parsed = parseJsonCredentials(decrypted);
                if (!parsed.refreshToken.isEmpty() || !parsed.accessToken.isEmpty()) {
                    mergeCredentials(creds, parsed);
                    if (!creds.refreshToken.isEmpty()) {
                        return creds;
                    }
                }
            }
        }
    }

    return creds;
}

ExtractedOAuthCredentials OAuthCredentialReader::readCredentialsFromCliHome(const QString &geminiCliHome)
{
    ExtractedOAuthCredentials creds;
    if (geminiCliHome.isEmpty()) {
        return creds;
    }

    const QStringList candidateDirs = {
        geminiCliHome,
        QDir(geminiCliHome).filePath(QStringLiteral(".gemini"))
    };

    for (const QString &dirPath : candidateDirs) {
        const QDir dir(dirPath);
        const QString credsFilePath = dir.filePath(QStringLiteral("oauth_creds.json"));
        QFile credsFile(credsFilePath);
        if (!credsFile.exists() || !credsFile.open(QIODevice::ReadOnly)) {
            continue;
        }

        const QByteArray content = credsFile.readAll();
        credsFile.close();

        const QByteArray decrypted = decryptSecretIfProtected(content);
        creds = parseJsonCredentials(decrypted);

        if (creds.email.isEmpty()) {
            const QString accountsPath = dir.filePath(QStringLiteral("google_accounts.json"));
            QFile accountsFile(accountsPath);
            if (accountsFile.exists() && accountsFile.open(QIODevice::ReadOnly)) {
                const QJsonDocument accDoc = QJsonDocument::fromJson(accountsFile.readAll());
                accountsFile.close();
                if (accDoc.isObject()) {
                    creds.email = accDoc.object().value(QStringLiteral("active")).toString().trimmed();
                }
            }
        }

        if (!creds.refreshToken.isEmpty() || !creds.accessToken.isEmpty()) {
            return creds;
        }
    }

    return creds;
}

QNetworkReply *OAuthCredentialReader::requestTokenRefresh(QNetworkAccessManager &manager,
                                                            const QString &refreshToken,
                                                            const QString &clientId,
                                                            const QString &clientSecret)
{
    QNetworkRequest request(QUrl(QStringLiteral("https://oauth2.googleapis.com/token")));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    const QString activeClientId = clientId.isEmpty()
        ? QStringLiteral("764086051850-6qr4p6gpi6hn506pt8ejuq83di341hur.apps.googleusercontent.com")
        : clientId;
    QByteArray form = "grant_type=refresh_token&refresh_token=" + QUrl::toPercentEncoding(refreshToken)
                    + "&client_id=" + QUrl::toPercentEncoding(activeClientId);
    if (!clientSecret.isEmpty()) {
        form += "&client_secret=" + QUrl::toPercentEncoding(clientSecret);
    }
    return manager.post(request, form);
}

OAuthRefreshResult OAuthCredentialReader::refreshOAuthTokenWithFallback(QNetworkAccessManager &manager,
                                                                        const QString &refreshToken,
                                                                        const QString &clientId,
                                                                        const QString &clientSecret,
                                                                        bool retryOnInvalidGrant,
                                                                        int timeoutMs,
                                                                        bool allowDefaultClient)
{
    OAuthRefreshResult finalResult;
    if (refreshToken.trimmed().isEmpty()) {
        finalResult.invalidGrant = true;
        finalResult.errorMessage = QStringLiteral("Missing refresh token");
        return finalResult;
    }

    auto candidates = oauthClientCandidates(clientId, clientSecret);
    if (candidates.isEmpty()) {
        if (allowDefaultClient) {
            candidates.push_back({QString(), clientSecret.trimmed()});
        } else {
            finalResult.invalidClient = true;
            finalResult.errorCode = QStringLiteral("missing_client");
            finalResult.errorMessage = QStringLiteral("OAuth client details not configured");
            return finalResult;
        }
    }

    auto executeOnce = [&](const OAuthClientPair &pair) -> OAuthRefreshResult {
        OAuthRefreshResult res;
        QNetworkReply *reply = requestTokenRefresh(manager, refreshToken, pair.clientId, pair.clientSecret);
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        timer.start(timeoutMs);
        loop.exec();

        const bool finished = reply->isFinished();
        res.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = finished && reply->isOpen() ? reply->readAll() : QByteArray();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        if (!finished) {
            reply->abort();
        }
        reply->deleteLater();

        if (!finished) {
            res.errorMessage = QStringLiteral("Token refresh timed out");
            return res;
        }
        const QJsonObject root = QJsonDocument::fromJson(body).object();
        if (netErr == QNetworkReply::NoError && res.httpStatus >= 200 && res.httpStatus < 300) {
            const QString token = root.value(QStringLiteral("access_token")).toString().trimmed();
            const int64_t expiresIn = root.value(QStringLiteral("expires_in")).toInteger(3600);
            if (!token.isEmpty() && expiresIn > 0) {
                res.accessToken = token;
                res.refreshToken = root.value(QStringLiteral("refresh_token")).toString().trimmed();
                res.expiresAt = QDateTime::currentSecsSinceEpoch() + (std::min<int64_t>)(expiresIn, 86400);
                res.success = true;
                return res;
            }
            res.errorMessage = QStringLiteral("Invalid token response");
            return res;
        }

        res.errorCode = root.value(QStringLiteral("error")).toString().trimmed().toLower();
        res.errorMessage = errStr.isEmpty()
            ? QStringLiteral("HTTP %1").arg(res.httpStatus)
            : errStr;
        if (res.errorCode == QStringLiteral("invalid_client") ||
            res.errorCode == QStringLiteral("unauthorized_client")) {
            res.invalidClient = true;
        } else if (res.errorCode == QStringLiteral("invalid_grant") ||
                   res.httpStatus == 401 ||
                   res.httpStatus == 403 ||
                   (res.httpStatus == 400 && res.errorCode != QStringLiteral("invalid_request"))) {
            res.invalidGrant = true;
        }
        return res;
    };

    for (int i = 0; i < candidates.size(); ++i) {
        OAuthRefreshResult attempt = executeOnce(candidates[i]);
        if (attempt.success) {
            return attempt;
        }
        if (attempt.invalidGrant && retryOnInvalidGrant &&
            attempt.errorCode == QStringLiteral("invalid_grant")) {
            QThread::msleep(500);
            attempt = executeOnce(candidates[i]);
            if (attempt.success) {
                return attempt;
            }
        }
        finalResult = attempt;
        if (!attempt.invalidClient) {
            break;
        }
    }
    return finalResult;
}

QString OAuthCredentialReader::exchangeRefreshToken(QNetworkAccessManager *manager,
                                                    const QString &refreshToken,
                                                    const QString &clientId,
                                                    const QString &clientSecret,
                                                    int64_t &outExpiresAt,
                                                    bool &outRequiresSignIn,
                                                    QString *outError)
{
    outRequiresSignIn = false;
    outExpiresAt = 0;
    if (outError) {
        outError->clear();
    }

    if (!manager || refreshToken.isEmpty()) {
        outRequiresSignIn = true;
        if (outError) {
            *outError = QStringLiteral("Missing refresh token");
        }
        return QString();
    }

    const OAuthRefreshResult refreshed = refreshOAuthTokenWithFallback(
        *manager, refreshToken, clientId, clientSecret,
        /*retryOnInvalidGrant=*/false, 5000, /*allowDefaultClient=*/true);
    if (refreshed.success) {
        outExpiresAt = refreshed.expiresAt;
        return refreshed.accessToken;
    }
    outRequiresSignIn = refreshed.invalidGrant;
    if (outError) {
        *outError = refreshed.errorMessage;
    }
    return QString();
}

TokenFetchResult OAuthCredentialReader::getAccessToken(const QString &agUserDir, const QString &accountEmail)
{
    return getAccessToken(agUserDir, QString(), accountEmail);
}

TokenFetchResult OAuthCredentialReader::getAccessToken(const QString &agUserDir,
                                                       const QString &geminiCliHome,
                                                       const QString &accountEmail)
{
    TokenFetchResult result;
    const QString cacheKey = !accountEmail.isEmpty()
        ? accountEmail.toLower()
        : (!agUserDir.isEmpty() ? agUserDir : geminiCliHome);
    const int64_t nowSec = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();

    QNetworkAccessManager *activeManager = m_networkManager;
    if (!activeManager) {
        if (!m_ownedManager) {
            m_ownedManager = std::make_unique<QNetworkAccessManager>();
        }
        activeManager = m_ownedManager.get();
    }

    if (m_cache.contains(cacheKey)) {
        auto &cached = m_cache[cacheKey];
        if (!cached.accessToken.isEmpty() && cached.expiresAt > (nowSec + 60)) {
            result.accessToken = cached.accessToken;
            result.isSuccess = true;
            result.requiresSignIn = false;
            return result;
        }

        if (!cached.refreshToken.isEmpty()) {
            int64_t newExpiresAt = 0;
            bool requiresSignIn = false;
            QString refreshErr;
            const QString newAccess = exchangeRefreshToken(
                activeManager,
                cached.refreshToken,
                cached.clientId,
                cached.clientSecret,
                newExpiresAt,
                requiresSignIn,
                &refreshErr
            );

            if (!newAccess.isEmpty()) {
                cached.accessToken = newAccess;
                cached.expiresAt = newExpiresAt;
                result.accessToken = newAccess;
                result.isSuccess = true;
                result.requiresSignIn = false;
                return result;
            }

            if (requiresSignIn) {
                m_cache.remove(cacheKey);
            } else {
                result.isSuccess = false;
                result.requiresSignIn = false;
                result.errorMessage = refreshErr;
                return result;
            }
        }
    }

    auto tryCredentials = [&](const ExtractedOAuthCredentials &extracted) -> TokenFetchResult {
        TokenFetchResult attempt;
        if (extracted.refreshToken.isEmpty() && extracted.accessToken.isEmpty()) {
            attempt.requiresSignIn = true;
            attempt.errorMessage = QStringLiteral("No saved credentials");
            return attempt;
        }

        if (!extracted.accessToken.isEmpty() &&
            (extracted.expiresAt > (nowSec + 60) || (extracted.expiresAt == 0 && extracted.refreshToken.isEmpty()))) {
            CachedToken entry;
            entry.email = extracted.email;
            entry.accessToken = extracted.accessToken;
            entry.refreshToken = extracted.refreshToken;
            entry.clientId = extracted.clientId;
            entry.clientSecret = extracted.clientSecret;
            entry.expiresAt = extracted.expiresAt > 0 ? extracted.expiresAt : (nowSec + 300);
            m_cache[cacheKey] = entry;

            attempt.accessToken = extracted.accessToken;
            attempt.isSuccess = true;
            attempt.requiresSignIn = false;
            return attempt;
        }

        if (!extracted.refreshToken.isEmpty()) {
            int64_t newExpiresAt = 0;
            bool requiresSignIn = false;
            QString refreshErr;
            const QString newAccess = exchangeRefreshToken(
                activeManager,
                extracted.refreshToken,
                extracted.clientId,
                extracted.clientSecret,
                newExpiresAt,
                requiresSignIn,
                &refreshErr
            );

            if (!newAccess.isEmpty()) {
                CachedToken entry;
                entry.email = extracted.email;
                entry.accessToken = newAccess;
                entry.refreshToken = extracted.refreshToken;
                entry.clientId = extracted.clientId;
                entry.clientSecret = extracted.clientSecret;
                entry.expiresAt = newExpiresAt;
                m_cache[cacheKey] = entry;

                attempt.accessToken = newAccess;
                attempt.isSuccess = true;
                attempt.requiresSignIn = false;
                return attempt;
            }

            attempt.isSuccess = false;
            attempt.requiresSignIn = requiresSignIn;
            attempt.errorMessage = refreshErr.isEmpty() ? QStringLiteral("Session expired") : refreshErr;
            return attempt;
        }

        attempt.isSuccess = false;
        attempt.requiresSignIn = true;
        attempt.errorMessage = QStringLiteral("Credentials expired");
        return attempt;
    };

    TokenFetchResult agAttempt;
    bool triedAg = false;
    if (!agUserDir.isEmpty()) {
        const auto agCreds = readCredentialsFromUserDir(agUserDir);
        if ((!agCreds.refreshToken.isEmpty() || !agCreds.accessToken.isEmpty()) &&
            emailsMatchOrUnknown(accountEmail, agCreds.email)) {
            triedAg = true;
            agAttempt = tryCredentials(agCreds);
            if (agAttempt.isSuccess || !agAttempt.requiresSignIn) {
                return agAttempt;
            }
        }
    }

    if (!geminiCliHome.isEmpty()) {
        const auto cliCreds = readCredentialsFromCliHome(geminiCliHome);
        if ((!cliCreds.refreshToken.isEmpty() || !cliCreds.accessToken.isEmpty()) &&
            emailsMatchOrUnknown(accountEmail, cliCreds.email)) {
            const TokenFetchResult cliAttempt = tryCredentials(cliCreds);
            if (cliAttempt.isSuccess || !cliAttempt.requiresSignIn) {
                return cliAttempt;
            }
            return cliAttempt;
        }
    }

    if (triedAg) {
        return agAttempt;
    }

    result.isSuccess = false;
    result.requiresSignIn = true;
    result.errorMessage = QStringLiteral("No saved credentials");
    return result;
}

void OAuthCredentialReader::clearCache()
{
    m_cache.clear();
}
