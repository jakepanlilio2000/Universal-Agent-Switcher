#include "collectors/gemini/AntigravitySwitcher.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QRegularExpression>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincred.h>
#endif

AntigravityLogin AntigravityLogin::detect(const QString &cliDirectory, const QString &overrideValue)
{
    const auto flag = overrideValue.trimmed().toLower();
    const auto marker = QFileInfo(cliDirectory).dir().filePath(QStringLiteral("antigravity-unified-session"));
    const bool disabled = flag == QStringLiteral("false") || flag == QStringLiteral("0") || flag == QStringLiteral("off");
    if (!disabled && QFileInfo(marker).isFile()) {
        return {QStringLiteral("antigravity-unified"), QStringLiteral("antigravity-oauth-token-unified")};
    }
    return {QStringLiteral("antigravity"), QStringLiteral("antigravity-oauth-token")};
}

void AntigravityBackend::beginSession()
{
    // Pin both locations for this operation, including any rollback. The other
    // session can belong to a different account and must never be a fallback.
    m_login = AntigravityLogin::detect(cliDirectory(), qEnvironmentVariable("AGY_UNIFIED_LOGIN"));
}

AntigravityLogin AntigravityBackend::login() const
{
    return m_login ? *m_login : AntigravityLogin::detect(cliDirectory(), qEnvironmentVariable("AGY_UNIFIED_LOGIN"));
}

#ifdef Q_OS_WIN
namespace {
QString credentialTarget(const AntigravityBackend &backend, const QString &key)
{
    if (key.isEmpty()) {
        return QStringLiteral("gemini:") + backend.login().user;
    }
    static const QRegularExpression savedKey(QStringLiteral(R"(\Aantigravity:[0-9a-f]{64}\z)"));
    return savedKey.match(key).hasMatch() ? QStringLiteral("UniversalAgentSwitcher:") + key : QString();
}
}
#endif

QByteArray AntigravityBackend::decodeCredentialPayload(const QByteArray &raw)
{
    if (raw.isEmpty()) {
        return raw;
    }

    QByteArray decoded = raw;
    // Strip UTF-8 BOM if present.
    if (decoded.startsWith("\xEF\xBB\xBF")) {
        decoded = decoded.mid(3);
    } else if (decoded.size() >= 2 &&
               static_cast<unsigned char>(decoded[0]) == 0xFF &&
               static_cast<unsigned char>(decoded[1]) == 0xFE) {
        const auto *utf16 = reinterpret_cast<const char16_t *>(decoded.constData() + 2);
        decoded = QString::fromUtf16(utf16, (decoded.size() - 2) / 2).toUtf8();
    } else if (decoded.size() >= 2 && (decoded.size() % 2) == 0 && decoded[1] == '\0' && decoded[0] != '\0') {
        // UTF-16LE without BOM (common with Windows Credential Manager / go-keyring tools).
        const auto *utf16 = reinterpret_cast<const char16_t *>(decoded.constData());
        decoded = QString::fromUtf16(utf16, decoded.size() / 2).toUtf8();
    }

    while (!decoded.isEmpty() && decoded.endsWith('\0')) {
        decoded.chop(1);
    }

    static const QByteArray goKeyringPrefix("go-keyring-base64:");
    if (decoded.startsWith(goKeyringPrefix)) {
        const QByteArray b64Body = decoded.mid(goKeyringPrefix.size()).trimmed();
        const QByteArray unwrapped = QByteArray::fromBase64(b64Body);
        if (!unwrapped.isEmpty()) {
            decoded = unwrapped;
        }
    }
    return decoded;
}

bool AntigravityBackend::read(const QString &key, QByteArray &data) const
{
    data.clear();
#ifdef Q_OS_WIN
    const auto target = credentialTarget(*this, key).toStdWString();
    if (target.empty()) {
        return false;
    }
    PCREDENTIALW credential = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &credential)) {
        return GetLastError() == ERROR_NOT_FOUND;
    }
    const QByteArray raw(reinterpret_cast<const char *>(credential->CredentialBlob),
                         static_cast<qsizetype>(credential->CredentialBlobSize));
    CredFree(credential);
    data = decodeCredentialPayload(raw);
    return true;
#else
    Q_UNUSED(key);
    return false;
#endif
}

bool AntigravityBackend::write(const QString &key, const QByteArray &data) const
{
#ifdef Q_OS_WIN
    auto target = credentialTarget(*this, key).toStdWString();
    if (target.empty() || data.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) {
        return false;
    }
    if (data.isEmpty()) {
        // Remove a saved copy, or roll back a switch that began signed out.
        return CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
    }

    DWORD persist = CRED_PERSIST_LOCAL_MACHINE;
    PCREDENTIALW existing = nullptr;
    if (CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &existing)) {
        if (existing->Persist == CRED_PERSIST_SESSION ||
            existing->Persist == CRED_PERSIST_LOCAL_MACHINE ||
            existing->Persist == CRED_PERSIST_ENTERPRISE) {
            persist = existing->Persist;
        }
        CredFree(existing);
    }

    auto user = (key.isEmpty() ? login().user : key).toStdWString();
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = target.data();
    credential.UserName = user.data();
    credential.Persist = persist;
    credential.CredentialBlobSize = static_cast<DWORD>(data.size());
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char *>(data.constData()));
    return CredWriteW(&credential, 0);
#else
    Q_UNUSED(key);
    Q_UNUSED(data);
    return false;
#endif
}

QString AntigravityBackend::cliDirectory() const
{
    return QDir::home().filePath(QStringLiteral(".gemini/antigravity-cli"));
}

bool AntigravityBackend::prepare(AntigravitySurface target, uint32_t expectedHostPid,
                                 QList<AntigravitySurface> &closed, QString &error) const
{
    return IdeLauncher::prepareAntigravitySwitch(target, expectedHostPid, closed, error);
}

void AntigravityBackend::reopen(AntigravitySurface surface) const
{
    IdeLauncher::launchSurface(surface);
}

OAuthRefreshResult AntigravityBackend::refreshToken(const QString &refreshToken,
                                                    const QString &clientId,
                                                    const QString &clientSecret) const
{
    QNetworkAccessManager manager;
    return OAuthCredentialReader::refreshOAuthTokenWithFallback(
        manager,
        refreshToken,
        clientId,
        clientSecret,
        /*retryOnInvalidGrant=*/true,
        10000);
}

bool AntigravityBackend::recoverCorruptState() const
{
    const QString statePath = QFileInfo(cliDirectory()).dir().filePath(
        QStringLiteral("antigravity/antigravity_state.pbtxt"));
    const QFileInfo fi(statePath);
    if (!fi.exists() || !fi.isFile() || fi.isSymLink() || fi.isJunction()) {
        return false;
    }
    const qint64 size = fi.size();
    constexpr qint64 maxRecoverBytes = 16LL * 1024LL * 1024LL;
    if (size <= 0 || size > maxRecoverBytes) {
        return false;
    }
    QFile file(statePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QByteArray chunk(65536, Qt::Uninitialized);
    qint64 totalRead = 0;
    while (!file.atEnd()) {
        const qint64 n = file.read(chunk.data(), chunk.size());
        if (n < 0) {
            return false;
        }
        totalRead += n;
        for (qint64 i = 0; i < n; ++i) {
            if (chunk.at(i) != '\0') {
                return false;
            }
        }
    }
    file.close();
    if (totalRead != size) {
        return false;
    }
    return QFile::remove(statePath);
}
