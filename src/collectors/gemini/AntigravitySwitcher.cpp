#include "collectors/gemini/AntigravitySwitcher.hpp"
#include "collectors/gemini/AntigravityPoller.hpp"
#include "core/QuotaPreferences.hpp"

#include <QDateTime>

#include <QtConcurrent/QtConcurrentRun>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>

namespace {
struct Session {
    bool hasAccess{false};
    QString accessToken;
    QByteArray refresh;
    QString email;
    int64_t expiresAt{0};
    QString clientId;
    QString clientSecret;

    bool valid() const
    {
        return hasAccess && !refresh.isEmpty();
    }

    bool matches(const ProfileSnapshot &profile) const
    {
        return valid() && key(profile.accountEmail) == profile.providerAccountId &&
               (email.isEmpty() || email.compare(profile.accountEmail, Qt::CaseInsensitive) == 0);
    }

    // A renewed access token must still identify the same saved sign-in.
    QString key(const QString &address) const
    {
        const auto id = QCryptographicHash::hash(address.trimmed().toLower().toUtf8() + '\0' + refresh,
                                                QCryptographicHash::Sha256);
        return QStringLiteral("antigravity:") + QString::fromLatin1(id.toHex());
    }
};

int64_t parseTokenExpiryEpoch(const QJsonObject &primary, const QJsonObject &fallback)
{
    auto tryObj = [](const QJsonObject &obj) -> int64_t {
        if (obj.contains(QStringLiteral("expiry"))) {
            const auto val = obj.value(QStringLiteral("expiry"));
            if (val.isString()) {
                const int64_t epoch = OAuthCredentialReader::parseIsoExpiryEpoch(val.toString());
                if (epoch > 0) {
                    return epoch;
                }
            } else if (val.isDouble()) {
                const int64_t num = val.toInteger();
                if (num > 0) {
                    return num > 1000000000000LL ? (num / 1000) : num;
                }
            }
        }
        for (const QString &key : {QStringLiteral("expires_at"), QStringLiteral("expiresAt"),
                                   QStringLiteral("expiry_date"), QStringLiteral("expiryDate")}) {
            if (!obj.contains(key)) {
                continue;
            }
            const auto val = obj.value(key);
            if (val.isString()) {
                const int64_t epoch = OAuthCredentialReader::parseIsoExpiryEpoch(val.toString());
                if (epoch > 0) {
                    return epoch;
                }
            } else if (val.isDouble()) {
                const int64_t num = val.toInteger();
                if (num > 0) {
                    return num > 1000000000000LL ? (num / 1000) : num;
                }
            }
        }
        return 0;
    };

    const int64_t fromPrimary = tryObj(primary);
    return fromPrimary > 0 ? fromPrimary : tryObj(fallback);
}

Session parseSession(const QByteArray &bytes)
{
    const auto doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject()) {
        return {};
    }
    const auto root = doc.object();
    const auto method = root.value(QStringLiteral("auth_method")).toString().trimmed().toLower();
    if (method == QStringLiteral("api_key") ||
        method == QStringLiteral("gemini_api_key") ||
        method == QStringLiteral("vertex_ai")) {
        return {};
    }
    const auto token = root.value(QStringLiteral("token")).isObject()
        ? root.value(QStringLiteral("token")).toObject()
        : root;

    auto readStr = [&](const QString &k1, const QString &k2 = {}) {
        QString v = token.value(k1).toString().trimmed();
        if (v.isEmpty() && !k2.isEmpty()) {
            v = token.value(k2).toString().trimmed();
        }
        if (v.isEmpty()) {
            v = root.value(k1).toString().trimmed();
        }
        if (v.isEmpty() && !k2.isEmpty()) {
            v = root.value(k2).toString().trimmed();
        }
        return v;
    };

    Session out;
    out.accessToken = readStr(QStringLiteral("access_token"), QStringLiteral("accessToken"));
    out.hasAccess = !out.accessToken.isEmpty();
    out.refresh = readStr(QStringLiteral("refresh_token"), QStringLiteral("refreshToken")).toUtf8();
    out.expiresAt = parseTokenExpiryEpoch(token, root);

    const QString idToken = readStr(QStringLiteral("id_token"), QStringLiteral("idToken"));
    if (!idToken.isEmpty()) {
        out.email = OAuthCredentialReader::extractEmailFromIdToken(idToken);
    }
    if (out.email.isEmpty()) {
        out.email = readStr(QStringLiteral("id_token_email"), QStringLiteral("email"));
    }

    out.clientId = readStr(QStringLiteral("client_id"), QStringLiteral("clientId"));
    if (out.clientId.isEmpty() && !idToken.isEmpty()) {
        out.clientId = OAuthCredentialReader::extractClientFromIdToken(idToken);
    }
    out.clientSecret = readStr(QStringLiteral("client_secret"), QStringLiteral("clientSecret"));
    return out;
}

bool isEmptyOrSignedOutPayload(const QByteArray &bytes)
{
    const QByteArray trimmed = bytes.trimmed();
    if (trimmed.isEmpty() || trimmed == "{}" || trimmed == "null") {
        return true;
    }
    const auto doc = QJsonDocument::fromJson(trimmed);
    if (!doc.isObject()) {
        return false;
    }
    const auto root = doc.object();
    const auto token = root.value(QStringLiteral("token")).isObject()
        ? root.value(QStringLiteral("token")).toObject()
        : root;
    const QString access = token.value(QStringLiteral("access_token")).toString(
        root.value(QStringLiteral("access_token")).toString()).trimmed();
    const QString refresh = token.value(QStringLiteral("refresh_token")).toString(
        root.value(QStringLiteral("refresh_token")).toString()).trimmed();
    return access.isEmpty() && refresh.isEmpty();
}

bool writeChecked(const AntigravityBackend &backend, const QString &key, const QByteArray &payload)
{
    QByteArray check;
    return backend.write(key, payload) && backend.read(key, check) && check == payload;
}

bool persistSavedSession(QuotaStore &store,
                         const AntigravityBackend &backend,
                         const QString &email,
                         const QString &existingKey,
                         const QByteArray &payload,
                         QString *outFinalKey = nullptr)
{
    const Session parsed = parseSession(payload);
    if (!parsed.valid()) {
        return false;
    }
    const QString newKey = parsed.key(email);
    if (newKey == existingKey) {
        if (!writeChecked(backend, existingKey, payload)) {
            return false;
        }
        if (outFinalKey) {
            *outFinalKey = existingKey;
        }
        return true;
    }

    QByteArray previousNew;
    if (!backend.read(newKey, previousNew) || !writeChecked(backend, newKey, payload)) {
        return false;
    }
    QString oldKey;
    if (!store.save_antigravity_signin(email, newKey, oldKey)) {
        backend.write(newKey, previousNew);
        return false;
    }
    if (oldKey.startsWith(QStringLiteral("antigravity:")) && oldKey != newKey) {
        backend.write(oldKey, {});
    }
    if (outFinalKey) {
        *outFinalKey = newKey;
    }
    return true;
}

QString replaceSession(const AntigravityBackend &backend,
                       QuotaStore &store,
                       const QByteArray &previous,
                       const QByteArray &selected,
                       const QString &outgoingEmail,
                       const QString &outgoingSavedKey)
{
    // Stage the initialized agy session before touching the active desktop sign-in.
    const QFileInfo directory(backend.cliDirectory());
    if (directory.isSymLink() || directory.isJunction() ||
        QFileInfo(directory.absolutePath()).isSymLink() || QFileInfo(directory.absolutePath()).isJunction()) {
        return QStringLiteral("The agy directory is a link. The account was kept.");
    }
    const bool syncCli = directory.exists();
    const auto path = QDir(directory.absoluteFilePath()).filePath(backend.login().cliFile);
    QSaveFile staged(path);
    if (syncCli) {
        const QFileInfo file(path);
        if (!directory.isDir() || file.isSymLink() || file.isJunction() || (file.exists() && !file.isFile()) ||
            !staged.open(QIODevice::WriteOnly) ||
#ifndef Q_OS_WIN
            !staged.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
#endif
            staged.write(selected) != selected.size() || !staged.flush()) {
            return QStringLiteral("Could not prepare the agy session. The account was kept.");
        }
    }
    QByteArray check;
    if (!backend.read({}, check)) {
        return QStringLiteral("Could not verify the active Antigravity sign-in. Try again.");
    }
    QByteArray rollbackPayload = previous;
    if (check != previous) {
        const Session prevSession = parseSession(previous);
        const Session checkSession = parseSession(check);
        const bool sameOutgoing = prevSession.valid() && checkSession.valid() && (
            checkSession.refresh == prevSession.refresh ||
            (!outgoingEmail.isEmpty() && !checkSession.email.isEmpty() &&
             checkSession.email.compare(outgoingEmail, Qt::CaseInsensitive) == 0));
        if (!sameOutgoing) {
            return QStringLiteral("The active Antigravity sign-in changed. Try again.");
        }
        // Antigravity flushed a renewed token for the same outgoing account during shutdown.
        rollbackPayload = check;
        if (!outgoingEmail.isEmpty() && !outgoingSavedKey.isEmpty()) {
            persistSavedSession(store, backend, outgoingEmail, outgoingSavedKey, check);
        }
    }
    backend.recoverCorruptState();
    if (!backend.write({}, selected)) {
        return QStringLiteral("Could not update the system credential store. The account was kept.");
    }
    if (backend.read({}, check) && check == selected && (!syncCli || staged.commit())) {
        return {};
    }
    if (backend.read({}, check) && check == selected && writeChecked(backend, {}, rollbackPayload)) {
        return QStringLiteral("Could not finish switching. Restored the previous Antigravity sign-in.");
    }
    return QStringLiteral("Could not verify or restore the Antigravity sign-in. Check the client before retrying.");
}
}

std::optional<ExtractedOAuthCredentials> AntigravityBackend::savedCredentials(const ProfileSnapshot &profile) const
{
    // An empty key denotes the active desktop credential. Background polling
    // must only ever read a saved copy belonging to the requested profile.
    QByteArray bytes;
    if (!profile.hasAntigravitySignIn() || !read(profile.providerAccountId, bytes)) {
        return std::nullopt;
    }
    const Session session = parseSession(bytes);
    if (!session.matches(profile)) {
        return std::nullopt;
    }
    ExtractedOAuthCredentials credentials;
    credentials.email = profile.accountEmail;
    credentials.accessToken = session.accessToken;
    credentials.refreshToken = QString::fromUtf8(session.refresh);
    credentials.expiresAt = session.expiresAt;
    credentials.clientId = session.clientId;
    credentials.clientSecret = session.clientSecret;
    return credentials;
}

QByteArray AntigravitySwitcher::updateSessionTokenJson(const QByteArray &originalBytes,
                                                       const QString &newAccessToken,
                                                       int64_t newExpiresAtEpoch,
                                                       const QString &newRefreshToken)
{
    if (newAccessToken.trimmed().isEmpty()) {
        return QByteArray();
    }
    const auto doc = QJsonDocument::fromJson(originalBytes);
    if (!doc.isObject()) {
        return QByteArray();
    }
    QJsonObject root = doc.object();
    const QString expiryIso = newExpiresAtEpoch > 0
        ? QDateTime::fromSecsSinceEpoch(newExpiresAtEpoch, Qt::UTC).toString(Qt::ISODate)
        : QString();

    auto updateObj = [&](QJsonObject &obj) {
        obj.insert(QStringLiteral("access_token"), newAccessToken.trimmed());
        if (!newRefreshToken.trimmed().isEmpty()) {
            obj.insert(QStringLiteral("refresh_token"), newRefreshToken.trimmed());
        }
        if (!expiryIso.isEmpty()) {
            obj.insert(QStringLiteral("expiry"), expiryIso);
            if (obj.contains(QStringLiteral("expires_at"))) {
                obj.insert(QStringLiteral("expires_at"), static_cast<qint64>(newExpiresAtEpoch));
            }
        }
    };

    if (root.value(QStringLiteral("token")).isObject()) {
        QJsonObject token = root.value(QStringLiteral("token")).toObject();
        updateObj(token);
        root.insert(QStringLiteral("token"), token);
    } else {
        updateObj(root);
    }
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool AntigravitySwitcher::syncActiveCredentialToSaved(QuotaStore &store,
                                                      const AntigravityBackend &backend,
                                                      const QString &liveEmailHint)
{
    QLockFile lock(store.databasePath() + QStringLiteral(".antigravity.lock"));
    if (!lock.tryLock()) {
        return false;
    }

    QByteArray current;
    if (!backend.read({}, current) || current.isEmpty()) {
        return false;
    }
    const Session active = parseSession(current);
    if (!active.valid()) {
        return false;
    }

    const auto profiles = store.load_snapshots();
    auto match = std::find_if(profiles.begin(), profiles.end(), [&](const ProfileSnapshot &p) {
        return p.hasAntigravitySignIn() && active.key(p.accountEmail) == p.providerAccountId;
    });
    if (match == profiles.end() && !active.email.isEmpty()) {
        match = std::find_if(profiles.begin(), profiles.end(), [&](const ProfileSnapshot &p) {
            return p.hasAntigravitySignIn() && p.accountEmail.compare(active.email, Qt::CaseInsensitive) == 0;
        });
    }
    if (match == profiles.end() && active.email.isEmpty() && !liveEmailHint.trimmed().isEmpty()) {
        const QString hint = liveEmailHint.trimmed();
        match = std::find_if(profiles.begin(), profiles.end(), [&](const ProfileSnapshot &p) {
            return p.hasAntigravitySignIn() && p.accountEmail.compare(hint, Qt::CaseInsensitive) == 0;
        });
    }
    if (match == profiles.end()) {
        return false;
    }
    if (!active.email.isEmpty() && active.email.compare(match->accountEmail, Qt::CaseInsensitive) != 0) {
        return false;
    }

    QByteArray savedBytes;
    if (!backend.read(match->providerAccountId, savedBytes)) {
        return false;
    }
    if (savedBytes == current) {
        return false;
    }
    const Session saved = parseSession(savedBytes);
    const bool rotated = saved.valid() && saved.refresh != active.refresh;
    const bool fresher = !saved.valid() || rotated ||
                         active.expiresAt > saved.expiresAt ||
                         (active.accessToken != saved.accessToken && active.expiresAt >= saved.expiresAt);
    if (!fresher) {
        return false;
    }

    if (!persistSavedSession(store, backend, match->accountEmail, match->providerAccountId, current)) {
        return false;
    }
    if (match->syncState == QStringLiteral("sign_in_required")) {
        store.set_profile_sync_status(match->accountEmail, QStringLiteral("idle"), 0, QString());
    }
    return true;
}

AntigravitySwitcher::AntigravitySwitcher(QuotaStore &store, std::unique_ptr<AntigravityBackend> backend)
    : m_store(store), m_backend(std::move(backend))
{
    connect(&m_watcher, &QFutureWatcher<Result>::finished, this, [this] {
        const auto result = m_watcher.result();
        m_busy = false;
        if (!result.error.isEmpty()) {
            emit failed(result.error);
        } else if (result.surface) {
            emit switched(result.email, *result.surface);
        } else {
            m_lastAutomaticSource.clear();
            emit saved(result.email);
        }
    });
}

AntigravitySwitcher::~AntigravitySwitcher()
{
    m_watcher.waitForFinished();
}

bool AntigravitySwitcher::busy() const
{
    return m_busy;
}

void AntigravitySwitcher::start(std::function<Result()> operation)
{
    if (m_busy) {
        emit failed(QStringLiteral("An Antigravity account operation is already running."));
        return;
    }
    m_busy = true;
    m_watcher.setFuture(QtConcurrent::run([this, operation] {
        QLockFile lock(m_store.databasePath() + QStringLiteral(".antigravity.lock"));
        if (!lock.tryLock()) {
            return Result{{}, QStringLiteral("Antigravity accounts are busy. Try again.")};
        }
        m_backend->beginSession();
        return operation();
    }));
}

void AntigravitySwitcher::saveCurrent(const QString &email)
{
    start([this, email] { return saveSignIn(email.trimmed().toLower()); });
}

AntigravitySwitcher::Result AntigravitySwitcher::saveSignIn(const QString &enteredEmail)
{
    QByteArray current;
    if (!m_backend->read({}, current)) {
        return {{}, QStringLiteral("Could not read Antigravity's sign-in. Unlock the system credential store and retry.")};
    }
    const auto session = parseSession(current);
    if (!session.valid()) {
        return {{}, QStringLiteral("Sign in to Antigravity App or IDE 2.6 or later, then save the current sign-in.")};
    }
    // A local ID token is a consistency check. When it is absent, use the
    // address the user confirmed in the Save dialog.
    const auto email = enteredEmail.isEmpty() ? session.email.trimmed().toLower() : enteredEmail;
    static const QRegularExpression address(QStringLiteral(R"(^[^\s@<>]+@[^\s@<>]+$)"));
    if (!address.match(email).hasMatch() ||
        (!session.email.isEmpty() && email.compare(session.email, Qt::CaseInsensitive) != 0)) {
        return {{}, QStringLiteral("Check the email shown in Antigravity and save again. The address is missing or does not match the sign-in.")};
    }

    for (const auto &profile : m_store.load_snapshots()) {
        if (profile.hasAntigravitySignIn() && session.key(profile.accountEmail) == profile.providerAccountId &&
            email.compare(profile.accountEmail, Qt::CaseInsensitive) != 0) {
            return {{}, QStringLiteral("This sign-in is already saved under another email.")};
        }
    }
    const auto key = session.key(email);
    QByteArray check;
    if (!m_backend->read({}, check) || check != current) {
        return {{}, QStringLiteral("Antigravity changed accounts while saving. Try again.")};
    }
    QByteArray old;
    if (!m_backend->read(key, old) || !m_backend->write(key, current)) {
        return {{}, QStringLiteral("Could not save this sign-in in the system credential store.")};
    }
    QString oldKey;
    if (!m_backend->read(key, check) || check != current || !m_store.save_antigravity_signin(email, key, oldKey)) {
        m_backend->write(key, old);
        return {{}, QStringLiteral("Could not save this Antigravity profile.")};
    }
    if (oldKey.startsWith(QStringLiteral("antigravity:")) && oldKey != key && !m_backend->write(oldKey, {})) {
        return {{}, QStringLiteral("Saved the new sign-in. Could not remove the older copy from the credential store.")};
    }
    return {email, {}};
}

bool AntigravitySwitcher::removeProfile(QuotaStore &store, const QString &email, const AntigravityBackend &backend)
{
    QLockFile lock(store.databasePath() + QStringLiteral(".antigravity.lock"));
    if (!lock.tryLock()) {
        return false;
    }
    const auto profile = store.get_profile(email);
    if (!profile || profile->provider != QStringLiteral("gemini")) {
        return false;
    }
    const auto &key = profile->providerAccountId;
    if (!key.startsWith(QStringLiteral("antigravity:"))) {
        return store.delete_profile(email);
    }
    // Only remove the switcher's own copy. Never sign out the running client.
    QByteArray saved;
    if (!backend.read(key, saved) || !backend.write(key, {})) {
        return false;
    }
    if (!store.delete_profile(email)) {
        backend.write(key, saved);
        return false;
    }
    return true;
}

bool AntigravitySwitcher::maybeAutoSwitch(const QHash<QString, LiveAccountSession> &sessions,
                                          const QuotaPreferences &preferences)
{
    if (!preferences.autoSwitchAntigravity) {
        m_lastAutomaticSource.clear();
        return false;
    }
    if (m_busy || (m_lastSwitch.isValid() && m_lastSwitch.elapsed() < 60000)) {
        return false;
    }

    // Use only observations from local clients sharing the desktop sign-in.
    // Prefer the App if both clients report the same account.
    const LiveAccountSession *current = nullptr;
    QString surface;
    for (const auto &session : sessions) {
        for (auto it = session.desktopQuotas.cbegin(); it != session.desktopQuotas.cend(); ++it) {
            const auto &key = it.key();
            if (!session.surfaceHostPids.value(key) ||
                (key != QStringLiteral("app") && (key != QStringLiteral("ide") ||
                 !IdeLauncher::antigravityIdeSharesSignIn(IdeLauncher::findAntigravityIdeExecutable())))) {
                continue;
            }
            if (current && current != &session) {
                return false;
            }
            current = &session;
            if (surface.isEmpty() || key == QStringLiteral("app")) {
                surface = key;
            }
        }
    }
    if (!current || current->accountEmail.isEmpty()) {
        return false;
    }

    const auto now = QDateTime::currentDateTimeUtc();
    const auto usable = [&](const QuotaWindowSnapshot &window, int maxAge) {
        const auto age = now.toSecsSinceEpoch() - window.polledAtEpoch;
        return window.hasData && age >= 0 && age <= maxAge &&
               window.remainingFraction >= 0 && window.remainingFraction <= 1 &&
               (window.resetTimeIso.isEmpty() || QDateTime::fromString(window.resetTimeIso, Qt::ISODate) > now);
    };
    const auto live = current->desktopQuotas.value(surface);
    const auto threshold = preferences.antigravitySwitchPercent / 100.0;
    const bool low = usable(live.fiveHour, 30) && live.fiveHour.remainingFraction <= threshold + 1e-9;
    const bool exhausted = usable(live.sevenDay, 30) && live.sevenDay.remainingFraction == 0;
    const auto email = current->accountEmail;
    if (!low && !exhausted) {
        if (usable(live.fiveHour, 30) && live.fiveHour.remainingFraction > threshold) {
            m_lastAutomaticSource.clear();
        }
        return false;
    }
    // Don't repeatedly ask a client to close if the user declined the first time.
    if (m_lastAutomaticSource.compare(email, Qt::CaseInsensitive) == 0) {
        return false;
    }

    const auto profiles = m_store.load_snapshots();
    bool currentSaved = false;
    std::vector<const ProfileSnapshot *> candidates;
    for (const auto &profile : profiles) {
        if (!profile.hasAntigravitySignIn()) {
            continue;
        }
        if (profile.accountEmail.compare(email, Qt::CaseInsensitive) == 0) {
            currentSaved = true;
            continue;
        }
        const auto &hours = profile.geminiFiveHour;
        const auto &days = profile.geminiWeekly;
        // Saved-only accounts cannot refresh in the background. Keep a reading
        // with a known reset for at most its own window, never past that reset.
        const int fallback = 2 * preferences.refreshSeconds;
        if (profile.syncState == QStringLiteral("sync_error") || profile.syncState == QStringLiteral("sign_in_required") ||
            !usable(hours, hours.resetTimeIso.isEmpty() ? fallback : 5 * 3600) ||
            hours.remainingFraction <= threshold + 1e-9 ||
            (days.hasData && (!usable(days, days.resetTimeIso.isEmpty() ? fallback : 7 * 86400) ||
                              days.remainingFraction <= 0))) {
            continue;
        }
        candidates.push_back(&profile);
    }
    if (!currentSaved || candidates.empty()) {
        return false;
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const auto *a, const auto *b) {
        return a->geminiFiveHour.remainingFraction > b->geminiFiveHour.remainingFraction;
    });
    QStringList ranked;
    for (const auto *candidate : candidates) {
        ranked.append(candidate->accountEmail);
    }
    const auto target = IdeLauncher::surfaceFromSetting(surface);
    const auto pid = current->surfaceHostPids.value(surface);
    m_lastAutomaticSource = email;
    m_lastSwitch.start();
    start([this, ranked, target, email, pid] {
        return activate(ranked, target, email, pid);
    });
    return true;
}

void AntigravitySwitcher::switchAccount(const QString &email, AntigravitySurface surface,
                                        const QString &liveEmailHint)
{
    if (!m_busy) {
        m_lastAutomaticSource.clear();
        m_lastSwitch.start();
    }
    start([this, email, surface, liveEmailHint] { return activate({email}, surface, {}, 0, liveEmailHint); });
}

AntigravitySwitcher::Result AntigravitySwitcher::activate(const QStringList &emails, AntigravitySurface surface,
                                                          const QString &expectedEmail, uint32_t expectedHostPid,
                                                          const QString &liveEmailHint)
{
    if (surface == AntigravitySurface::VsCode) {
        return {{}, QStringLiteral("Use the VS Code account menu to switch this sign-in.")};
    }
    const auto profiles = m_store.load_snapshots();
    QString email;
    QString selectedKey;
    QByteArray selected;
    Session target;
    for (const auto &address : emails) {
        const auto profile = std::find_if(profiles.begin(), profiles.end(), [&](const ProfileSnapshot &p) {
            return p.hasAntigravitySignIn() && p.accountEmail.compare(address, Qt::CaseInsensitive) == 0;
        });
        if (profile == profiles.end() || !m_backend->read(profile->providerAccountId, selected)) {
            continue;
        }
        target = parseSession(selected);
        if (target.matches(*profile)) {
            email = profile->accountEmail;
            selectedKey = profile->providerAccountId;
            break;
        }
    }
    if (email.isEmpty()) {
        return {{}, QStringLiteral("Could not verify the saved Antigravity sign-in. Sign in and save it again.")};
    }
    QByteArray previous;
    if (!m_backend->read({}, previous)) {
        return {{}, QStringLiteral("Could not read the current Antigravity account. No changes were made.")};
    }
    const auto active = parseSession(previous);
    if (expectedHostPid && (!active.valid() || active.refresh == target.refresh)) {
        return {{}, QStringLiteral("Antigravity changed accounts. Automatic switching was cancelled.")};
    }
    if (active.valid() && active.refresh == target.refresh) {
        selected = previous;
        target = active;
    }

    // Preserve the outgoing session, including renewed access tokens or rotated refresh tokens.
    QString outgoingEmail;
    QString outgoingSavedKey;
    if (!previous.isEmpty() && !isEmptyOrSignedOutPayload(previous)) {
        auto outgoing = std::find_if(profiles.begin(), profiles.end(), [&](const ProfileSnapshot &p) {
            return p.hasAntigravitySignIn() && active.key(p.accountEmail) == p.providerAccountId;
        });
        if (outgoing == profiles.end() && active.valid() && !active.email.isEmpty()) {
            outgoing = std::find_if(profiles.begin(), profiles.end(), [&](const ProfileSnapshot &p) {
                return p.hasAntigravitySignIn() && p.accountEmail.compare(active.email, Qt::CaseInsensitive) == 0;
            });
        }
        const QString effectiveLiveHint = !expectedEmail.trimmed().isEmpty()
            ? expectedEmail.trimmed()
            : liveEmailHint.trimmed();
        if (outgoing == profiles.end() && active.valid() && active.email.isEmpty() && !effectiveLiveHint.isEmpty()) {
            outgoing = std::find_if(profiles.begin(), profiles.end(), [&](const ProfileSnapshot &p) {
                return p.hasAntigravitySignIn() && p.accountEmail.compare(effectiveLiveHint, Qt::CaseInsensitive) == 0;
            });
        }
        if (!active.valid() || outgoing == profiles.end() ||
            (!active.email.isEmpty() && active.email.compare(outgoing->accountEmail, Qt::CaseInsensitive) != 0)) {
            return {{}, QStringLiteral("Save the current Antigravity sign-in before switching so you can return to it.")};
        }
        if (expectedHostPid && outgoing->accountEmail.compare(expectedEmail, Qt::CaseInsensitive) != 0) {
            return {{}, QStringLiteral("The active sign-in changed. Automatic switching was cancelled.")};
        }
        outgoingEmail = outgoing->accountEmail;
        if (!persistSavedSession(m_store, *m_backend, outgoing->accountEmail, outgoing->providerAccountId,
                                 previous, &outgoingSavedKey)) {
            return {{}, QStringLiteral("Could not preserve the current Antigravity sign-in. The account was kept.")};
        }
    }

    // Proactively renew an expired or soon-to-expire target access token BEFORE closing Antigravity,
    // so launching Antigravity never lands on an expired token and signs the user out.
    const int64_t nowSec = QDateTime::currentSecsSinceEpoch();
    const bool needsPreSwitchRefresh = target.expiresAt > 0 && target.expiresAt <= nowSec + 900;
    if (needsPreSwitchRefresh) {
        const OAuthRefreshResult refreshed = m_backend->refreshToken(
            QString::fromUtf8(target.refresh), target.clientId, target.clientSecret);
        if (refreshed.success && !refreshed.accessToken.isEmpty()) {
            const QByteArray updated = updateSessionTokenJson(
                selected, refreshed.accessToken, refreshed.expiresAt, refreshed.refreshToken);
            if (!updated.isEmpty()) {
                selected = updated;
                target = parseSession(selected);
                persistSavedSession(m_store, *m_backend, email, selectedKey, selected, &selectedKey);
            }
        } else if (refreshed.invalidGrant) {
            m_store.set_profile_sync_status(
                email,
                QStringLiteral("sign_in_required"),
                0,
                QStringLiteral("Refresh access in Antigravity and save this sign-in again"));
            return {{}, QStringLiteral("The saved Antigravity sign-in for %1 has expired. Sign in to Antigravity and save it again.").arg(email)};
        }
    }

    QList<AntigravitySurface> closed;
    QString error;
    if (m_backend->prepare(surface, expectedHostPid, closed, error)) {
        error = replaceSession(*m_backend, m_store, previous, selected, outgoingEmail, outgoingSavedKey);
    } else if (error.isEmpty()) {
        error = QStringLiteral("Could not prepare Antigravity for switching.");
    }
    // The dashboard opens the requested client on success.
    for (const auto client : closed) {
        if (client != surface || !error.isEmpty()) {
            m_backend->reopen(client);
        }
    }
    return {email, error, surface};
}
