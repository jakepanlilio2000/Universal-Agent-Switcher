#include "collectors/gemini/AntigravitySwitcher.hpp"

#include <QDir>
#include <QRegularExpression>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincred.h>

namespace {
QString credentialTarget(const QString &key)
{
    if (key.isEmpty()) {
        return QStringLiteral("gemini:antigravity");
    }
    static const QRegularExpression savedKey(QStringLiteral(R"(\Aantigravity:[0-9a-f]{64}\z)"));
    return savedKey.match(key).hasMatch() ? QStringLiteral("UniversalAgentSwitcher:") + key : QString();
}
}
#endif

bool AntigravityBackend::read(const QString &key, QByteArray &data) const
{
    data.clear();
#ifdef Q_OS_WIN
    const auto target = credentialTarget(key).toStdWString();
    if (target.empty()) {
        return false;
    }
    PCREDENTIALW credential = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &credential)) {
        return GetLastError() == ERROR_NOT_FOUND;
    }
    data = QByteArray(reinterpret_cast<const char *>(credential->CredentialBlob), credential->CredentialBlobSize);
    CredFree(credential);
    return true;
#else
    Q_UNUSED(key);
    return false;
#endif
}

bool AntigravityBackend::write(const QString &key, const QByteArray &data) const
{
#ifdef Q_OS_WIN
    auto target = credentialTarget(key).toStdWString();
    if (target.empty() || data.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) {
        return false;
    }
    if (data.isEmpty()) {
        // Remove a saved copy, or roll back a switch that began signed out.
        return CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
    }

    auto user = (key.isEmpty() ? QStringLiteral("antigravity") : key).toStdWString();
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = target.data();
    credential.UserName = user.data();
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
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
