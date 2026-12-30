#include "collectors/claude/ClaudeUsageClient.hpp"
#include "collectors/codex/CodexUsageClient.hpp"
#include "collectors/gemini/AntigravitySwitcher.hpp"
#include "collectors/gemini/AntigravityPoller.hpp"
#include "collectors/gemini/AntigravityQuotaClient.hpp"
#include "collectors/gemini/CliTelemetryServer.hpp"
#include <cstring>
#include "collectors/resets/ResetTracker.hpp"
#include "core/QuotaPreferences.hpp"
#include "core/timezone_reset.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <utility>

namespace {
bool saveAuth(const QString &dir, const QString &id)
{
    QFile file(QDir(dir).filePath(QStringLiteral("auth.json")));
    const auto data = QStringLiteral(R"({"tokens":{"account_id":"%1","access_token":"test-%1"}})").arg(id).toUtf8();
    return QDir().mkpath(dir) && file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// These fixtures never read Windows Credential Manager or launch another app.
class FakeBackend final : public AntigravityBackend {
public:
    explicit FakeBackend(QString dir) : directory(std::move(dir)) {}
    QString directory;
    mutable QHash<QString, QByteArray> entries;
    bool canClose{true};
    bool canWrite{true};
    mutable std::function<void()> onActivation;
    mutable bool failReadback{false};
    mutable bool failNextRead{false};
    mutable std::function<void()> onPrepare;
    mutable int preparations{0};
    mutable int reads{0};
    mutable int activeReads{0};
    mutable uint32_t expectedPid{0};
    mutable QList<AntigravitySurface> reopened;
    mutable int refreshCalls{0};
    mutable std::function<OAuthRefreshResult(const QString &, const QString &, const QString &)> onRefreshToken;

    OAuthRefreshResult refreshToken(const QString &refresh,
                                    const QString &clientId,
                                    const QString &clientSecret) const override
    {
        ++refreshCalls;
        if (onRefreshToken) {
            return onRefreshToken(refresh, clientId, clientSecret);
        }
        OAuthRefreshResult res;
        res.errorMessage = QStringLiteral("offline fixture");
        return res;
    }

    bool read(const QString &key, QByteArray &data) const override
    {
        ++reads;
        activeReads += key.isEmpty();
        if (key.isEmpty() && std::exchange(failNextRead, false)) {
            return false;
        }
        data = entries.value(key);
        return true;
    }
    bool write(const QString &key, const QByteArray &data) const override
    {
        if (key.isEmpty()) {
            if (!canWrite) {
                return false;
            }
            if (onActivation) {
                std::exchange(onActivation, {})();
            }
            failNextRead = std::exchange(failReadback, false);
        }
        if (data.isEmpty()) {
            entries.remove(key);
        } else {
            entries.insert(key, data);
        }
        return true;
    }
    QString cliDirectory() const override { return directory; }
    bool prepare(AntigravitySurface target, uint32_t expectedHostPid,
                 QList<AntigravitySurface> &closed, QString &error) const override
    {
        expectedPid = expectedHostPid;
        ++preparations;
        if (onPrepare) {
            std::exchange(onPrepare, {})();
        }
        closed.append(target);
        if (!canClose) {
            error = "Client still running";
        }
        return canClose;
    }
    void reopen(AntigravitySurface surface) const override { reopened.append(surface); }
};

class FakeReply final : public QNetworkReply {
public:
    FakeReply(const QNetworkRequest &request, QByteArray posted, QObject *parent)
        : QNetworkReply(parent), form(std::move(posted))
    {
        setRequest(request);
        setUrl(request.url());
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    }

    void respond(int status, QByteArray body, const QByteArray &retryAfter = {})
    {
        data = std::move(body);
        if (!retryAfter.isEmpty()) {
            setRawHeader("Retry-After", retryAfter);
        }
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
        if (status >= 400) {
            setError(QNetworkReply::ContentAccessDenied, "fixture");
        }
        setFinished(true);
        emit finished();
    }
    void abort() override
    {
        if (!isFinished()) {
            setError(QNetworkReply::OperationCanceledError, "cancelled");
            respond(0, {});
        }
    }
    qint64 bytesAvailable() const override { return data.size() + QNetworkReply::bytesAvailable(); }
    qint64 readData(char *out, qint64 max) override
    {
        if (data.isEmpty()) {
            return -1;
        }
        const auto n = std::min<qint64>(data.size(), max);
        std::memcpy(out, data.constData(), n);
        data.remove(0, n);
        return n;
    }

    QByteArray form;
    QByteArray data;
};

class FakeGoogle final : public QNetworkAccessManager {
public:
    QList<FakeReply *> requests;

    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *body) override
    {
        auto *reply = new FakeReply(request, body ? body->readAll() : QByteArray(), this);
        requests.append(reply);
        return reply;
    }
};

class ScriptedNetwork final : public QNetworkAccessManager {
public:
    struct RecordedRequest {
        QUrl url;
        QByteArray authHeader;
        QByteArray betaHeader;
        QByteArray body;
    };
    struct ScriptedResponse {
        int status{200};
        QByteArray body;
        QByteArray retryAfter;
    };

    QList<RecordedRequest> recorded;
    QList<ScriptedResponse> queue;

    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *body) override
    {
        const QByteArray payload = body ? body->readAll() : QByteArray();
        recorded.append({request.url(),
                         request.rawHeader("Authorization"),
                         request.rawHeader("anthropic-beta"),
                         payload});
        auto *reply = new FakeReply(request, payload, this);
        const ScriptedResponse next = queue.isEmpty() ? ScriptedResponse{500, "{}"} : queue.takeFirst();
        QTimer::singleShot(0, reply, [reply, next]() {
            reply->respond(next.status, next.body, next.retryAfter);
        });
        return reply;
    }
};

QByteArray signIn(const QString &name, bool withId = true)
{
    QJsonObject token{{"access_token", "dummy-access-" + name}, {"refresh_token", "dummy-refresh-" + name},
                      {"token_type", "Bearer"}, {"expiry", "2030-01-01T00:00:00Z"}};
    QJsonObject payload{{"auth_method", "consumer"}, {"token", token}};
    if (withId) {
        const QJsonDocument claims(QJsonObject{{"email", name + "@example.com"}});
        payload["id_token"] = "header." + QString::fromLatin1(claims.toJson().toBase64(QByteArray::Base64UrlEncoding)) + ".dummy";
    }
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}
}

class SwitcherTests : public QObject {
    Q_OBJECT

private slots:
    void timeUnits()
    {
        const auto now = QDateTime::currentDateTimeUtc();
        const auto age = [now](qint64 seconds) { return ResetTrackers::formatAge(now.addSecs(-seconds), now); };
        QVERIFY(age(-1).isEmpty());
        QCOMPARE(age(0), "0 seconds ago");
        QCOMPARE(age(1), "1 second ago");
        QCOMPARE(age(59), "59 seconds ago");
        QCOMPARE(age(60), "1 minute ago");
        QCOMPARE(age(3599), "59 minutes ago");
        QCOMPARE(age(3600), "1 hour ago");
        QCOMPARE(age(86399), "23 hours ago");
        QCOMPARE(age(86400), "1 day ago");
        QCOMPARE(age(7 * 86400), "7 days ago");
        QCOMPARE(age(400 * 86400), "400 days ago");
        QCOMPARE(TimezoneReset::formatRelativeAge(1), "1s ago");
        QCOMPARE(TimezoneReset::formatRelativeAge(31 * 86400), "31d ago");
        QCOMPARE(TimezoneReset::formatCompactRemaining(59), "59s");
        QCOMPARE(TimezoneReset::formatCompactRemaining(0), "Ready");
        QCOMPARE(TimezoneReset::formatRemainingTime(366 * 86400 + 7200), "366d 2h");
    }

    void quotaSources()
    {
        const auto api = CodexParser::parseUsageJson(R"({"rate_limit":{
            "primary_window":{"used_percent":99,"limit_window_seconds":604800},
            "secondary_window":{"used_percent":90,"limit_window_seconds":18000}}})");
        QVERIFY(api.valid);
        QCOMPARE(api.primary.remainingFraction, 0.1);
        QCOMPARE(api.secondary.remainingFraction, 0.01);
        QVERIFY(!CodexParser::parseUsageJson(R"({"plan_type":"plus","rate_limit":{"allowed":true}})").valid);
        const auto rollout = CodexParser::parseRolloutContent(
            R"({"type":"event_msg","payload":{"type":"token_count","rate_limits":{"primary":{"window_minutes":10080,"used_percent":98},"secondary":{"window_minutes":300,"used_percent":50}}}})");
        QVERIFY(rollout.valid);
        QCOMPARE(rollout.primary.remainingFraction, 0.5);
        QCOMPARE(rollout.secondary.remainingFraction, 0.02);
        QVERIFY(!CodexParser::parseRolloutContent(
            R"({"type":"event_msg","payload":{"type":"token_count","rate_limits":{"primary":{"used_percent":null}}}})").valid);
    }

    void storedWindows()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("quotas.db"));
        QuotaPreferences preferences;
        preferences.autoSwitchCodex = preferences.restartOnAutoSwitch = true;
        preferences.switchPercent = 12;
        QVERIFY(store.set_setting("quota_preferences", preferences.serialized()));
        const auto loaded = QuotaPreferences::load(store);
        QVERIFY(loaded.autoSwitchCodex && loaded.restartOnAutoSwitch && !loaded.forceRestartCodexDesktop);
        QCOMPARE(loaded.switchPercent, 12);

        for (const auto &provider : {QStringLiteral("codex"), QStringLiteral("gemini")}) {
            ProfileConfig p;
            p.accountEmail = p.label = p.provider = provider;
            QVERIFY(store.add_profile(p));
            const auto now = QDateTime::currentSecsSinceEpoch();
            const AntigravityQuotaRecord hours{provider, provider, "5h", provider, 0.05, {}, now};
            const AntigravityQuotaRecord days{provider, provider, "weekly", provider, 0.70, {}, now};
            QVERIFY(store.replace_antigravity_quotas(provider, {hours, days}));
            QVERIFY(store.replace_antigravity_quotas(provider, {days}));
        }
        const auto profiles = store.load_snapshots();
        QCOMPARE(profiles.size(), 2u);
        for (const auto &p : profiles) {
            QCOMPARE(p.primaryFiveHour().hasData, !p.isCodex());
            QVERIFY(p.primaryWeekly().hasData);
        }
    }

    void codexSwitch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto root = temp.filePath("saved");
        const auto home = temp.filePath("active");
        QVERIFY(qputenv("CODEX_HOME", home.toUtf8()));
        const auto now = QDateTime::currentSecsSinceEpoch();
        auto profile = [&](const QString &id, double hours, double days) {
            ProfileSnapshot p;
            p.provider = "codex";
            p.providerAccountId = id;
            p.accountEmail = CodexParser::buildProfileKey(id);
            p.agUserDir = CodexParser::profileDirectory(p.accountEmail, root);
            p.geminiFiveHour = {true, hours, {}, now};
            p.geminiWeekly = {true, days, {}, now};
            return p;
        };
        auto current = profile("current", 0.1, 0.9);
        auto next = profile("next", 0.85, 0.02);
        auto other = profile("other", 0.4, 1);
        QVERIFY(saveAuth(home, "current"));
        QVERIFY(saveAuth(next.agUserDir, "next"));
        QVERIFY(saveAuth(other.agUserDir, "other"));
        QuotaPreferences prefs;
        auto select = [&] {
            return CodexUsageClient::selectAutoSwitchProfile({current, next, other}, current.accountEmail, prefs, root);
        };
        QVERIFY(!select());
        prefs.autoSwitchCodex = true;
        QVERIFY(select());
        QCOMPARE(select()->accountEmail, next.accountEmail);
        current.geminiFiveHour.remainingFraction = 0.101;
        current.geminiWeekly.remainingFraction = 0.01;
        QVERIFY(!select());
        current.geminiWeekly.remainingFraction = 0;
        QVERIFY(select());
        current.geminiWeekly.remainingFraction = 1;
        current.geminiFiveHour.remainingFraction = 0.1;
        current.geminiFiveHour.polledAtEpoch = now - 1000;
        QVERIFY(!select());
        current.geminiFiveHour.polledAtEpoch = now;
        current.geminiFiveHour.resetTimeIso = QDateTime::fromSecsSinceEpoch(now - 1).toString(Qt::ISODate);
        QVERIFY(!select());
        current.geminiFiveHour.resetTimeIso.clear();
        other.geminiFiveHour.remainingFraction = 0.1;
        next.geminiWeekly.remainingFraction = 0;
        QVERIFY(!select());
        next.geminiWeekly.remainingFraction = 0.8;
        next.geminiWeekly.polledAtEpoch = now - 1000;
        QVERIFY(!select());
        next.geminiWeekly = {};
        next.syncState = "sign_in_required";
        QVERIFY(!select());
        next.syncState = "background";
        QVERIFY(saveAuth(next.agUserDir, "mismatch"));
        QVERIFY(!select());
        QVERIFY(saveAuth(next.agUserDir, "next"));
        prefs.switchPercent = 0;
        QVERIFY(!select());
        current.geminiFiveHour.remainingFraction = 0;
        const auto chosen = select();
        QVERIFY(chosen);
        QString error;
        QVERIFY2(CodexUsageClient::switchActiveCodexProfile(chosen->agUserDir, chosen->accountEmail, error, root),
                 qPrintable(error));
        QCOMPARE(CodexUsageClient::readActiveAuth().accountId, "next");
        QVERIFY(QFile::exists(QDir(current.agUserDir).filePath("auth.json")));
    }

    void profileWithoutSavedSignIn()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("test.db"));
        ProfileConfig profile;
        profile.accountEmail = "a@example.com";
        profile.label = "Previously live";
        QVERIFY(store.add_profile(profile));
        QVERIFY(store.set_profile_sync_status(profile.accountEmail, "active", 123, {}));
        auto backend = std::make_unique<FakeBackend>(temp.filePath("cli"));
        const auto *vault = backend.get();
        FakeGoogle network;
        AntigravityQuotaClient client(store, network, [](const QString &) { return false; }, std::move(backend));
        client.refresh(store.load_snapshots());
        QCOMPARE(store.get_profile(profile.accountEmail)->syncState, "idle");

        QuotaPreferences preferences;
        preferences.refreshSavedAntigravity = true;
        QVERIFY(store.set_setting("quota_preferences", preferences.serialized()));
        client.refresh(store.load_snapshots());
        const auto result = store.load_snapshots().front();
        QCOMPARE(result.syncState, "sign_in_required");
        QVERIFY(result.syncError.contains("Save this account"));
        QCOMPARE(result.lastSyncedEpoch, 123);
        QCOMPARE(vault->reads, 0);
        QVERIFY(network.requests.isEmpty());
    }

    void refreshSavedAccounts()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("test.db"));
        auto source = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *saved = source.get();
        AntigravitySwitcher switcher(store, std::move(source));
        QSignalSpy savedSignals(&switcher, &AntigravitySwitcher::saved);
        for (const auto &name : {"a", "b", "c"}) {
            saved->entries[{}] = signIn(name);
            switcher.saveCurrent({});
            QTRY_COMPARE(savedSignals.size(), 1);
            savedSignals.clear();
        }
        auto backend = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *vault = backend.get();
        vault->entries = saved->entries;
        const auto original = vault->entries;
        FakeGoogle network;
        QSet<QString> live{"c@example.com"};
        AntigravityQuotaClient client(store, network, [&](const QString &email) { return live.contains(email); },
                                      std::move(backend));
        auto refresh = [&] { client.refresh(store.load_snapshots()); };
        auto preferences = QuotaPreferences::load(store);
        QVERIFY(!preferences.refreshSavedAntigravity);
        refresh();
        QCOMPARE(network.requests.size(), 0);
        QCOMPARE(vault->reads, 0);
        preferences.refreshSavedAntigravity = true;
        QVERIFY(store.set_setting("quota_preferences", preferences.serialized()));
        refresh();
        refresh();
        QCOMPARE(network.requests.size(), 2);
        QCOMPARE(vault->reads, 2);
        QCOMPARE(vault->activeReads, 0);
        for (auto *reply : network.requests) {
            QCOMPARE(reply->url().toString(), "https://cloudcode-pa.googleapis.com/v1internal:retrieveUserQuotaSummary");
            QCOMPARE(reply->request().attribute(QNetworkRequest::RedirectPolicyAttribute).toInt(),
                     int(QNetworkRequest::ManualRedirectPolicy));
            QVERIFY(!reply->form.contains("dummy-"));
        }
        auto *a = network.requests[0];
        auto *b = network.requests[1];
        if (a->request().rawHeader("Authorization") == "Bearer dummy-access-b") {
            std::swap(a, b);
        }
        QCOMPARE(a->request().rawHeader("Authorization"), "Bearer dummy-access-a");
        QCOMPARE(b->request().rawHeader("Authorization"), "Bearer dummy-access-b");
        const QByteArray low = R"({"quotas":[{"modelGroup":"Gemini","remainingPercent":12}]})";
        const QByteArray high = R"({"groups":[{"displayName":"Gemini","buckets":[
            {"bucketId":"gemini-5h","window":"5h","remainingFraction":0.82},
            {"bucketId":"gemini-weekly","window":"7d","remainingFraction":0.44}]}]})";
        b->respond(200, high);
        a->respond(200, low);
        const auto profiles = store.load_snapshots();
        for (const auto &profile : profiles) {
            if (profile.accountEmail == "c@example.com") {
                QVERIFY(!profile.geminiFiveHour.hasData);
                continue;
            }
            QCOMPARE(profile.syncState, "background");
            QVERIFY(profile.geminiFiveHour.hasData);
            QCOMPARE(profile.geminiFiveHour.remainingFraction, profile.accountEmail == "a@example.com" ? 0.12 : 0.82);
            if (profile.accountEmail == "b@example.com") {
                QVERIFY(profile.geminiWeekly.hasData);
                QCOMPARE(profile.geminiWeekly.remainingFraction, 0.44);
            }
            QVERIFY(profile.lastSyncedEpoch > 0);
        }
        // An older response cannot overwrite a newly live session or a removed profile.
        network.requests.clear();
        refresh();
        QCOMPARE(network.requests.size(), 2);
        live.insert("a@example.com");
        QVERIFY(store.delete_profile("b@example.com"));
        for (auto *reply : network.requests) {
            reply->respond(200, high);
        }
        for (const auto &profile : store.load_snapshots()) {
            QVERIFY(profile.accountEmail != "b@example.com");
            if (profile.accountEmail == "a@example.com") {
                QCOMPARE(profile.geminiFiveHour.remainingFraction, 0.12);
            }
        }
        // Rate limits only delay the affected account. Stopping cancels other requests.
        live.clear();
        network.requests.clear();
        refresh();
        QCOMPARE(network.requests.size(), 2);
        auto *limited = network.requests.takeFirst();
        const auto auth = limited->request().rawHeader("Authorization");
        limited->respond(429, {});
        network.requests.takeFirst()->respond(200, low);
        refresh();
        QCOMPARE(network.requests.size(), 1);
        auto *pending = network.requests.takeFirst();
        QVERIFY(pending->request().rawHeader("Authorization") != auth);
        client.stop();
        QVERIFY(pending->isFinished());
        QCOMPARE(vault->entries, original);
        QCOMPARE(vault->preparations, 0);
        QCOMPARE(vault->activeReads, 0);
        QVERIFY(!QFileInfo::exists(vault->directory));
    }

    void refreshWithoutOAuthClient()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("test.db"));
        QuotaPreferences preferences;
        preferences.refreshSavedAntigravity = true;
        QVERIFY(store.set_setting("quota_preferences", preferences.serialized()));
        auto source = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *saved = source.get();
        AntigravitySwitcher switcher(store, std::move(source));
        QSignalSpy signalsSaved(&switcher, &AntigravitySwitcher::saved);
        auto session = signIn("a", false);
        saved->entries[{}] = session;
        switcher.saveCurrent("a@example.com");
        QTRY_COMPARE(signalsSaved.size(), 1);
        const auto key = store.get_profile("a@example.com")->providerAccountId;
        auto backend = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *vault = backend.get();
        vault->entries[key] = session;
        FakeGoogle network;
        AntigravityQuotaClient client(store, network, [](const QString &) { return false; }, std::move(backend));
        auto refresh = [&] { client.refresh(store.load_snapshots()); };
        const QByteArray response = R"({"quotas":[{"modelGroup":"Gemini","remainingPercent":58}]})";
        refresh();
        QCOMPARE(network.requests.size(), 1);
        network.requests.takeFirst()->respond(200, response);
        refresh();
        QCOMPARE(network.requests.size(), 1);
        network.requests.takeFirst()->respond(401, {});
        // Without a configured OAuth client, unified sign-ins keep last quota and mark idle
        // (never falsely alarming sign_in_required or hammering Google).
        refresh();
        QVERIFY(network.requests.isEmpty());
        const auto paused = store.load_snapshots().front();
        QCOMPARE(paused.syncState, "idle");
        QCOMPARE(paused.geminiFiveHour.remainingFraction, 0.58);

        // A new access token can have the same refresh token and saved key.
        session.replace("dummy-access-a", "new-access-a");
        vault->entries[key] = session;
        refresh();
        QCOMPARE(network.requests.size(), 1);
        auto *fresh = network.requests.takeFirst();
        QCOMPARE(fresh->request().rawHeader("Authorization"), "Bearer new-access-a");
        fresh->respond(200, response);
        QCOMPARE(store.get_profile("a@example.com")->syncState, "background");

        // With an env-configured OAuth client, an expired unified sign-in renews automatically
        // and updates the saved vault copy without touching active credentials.
        const auto oldId = qgetenv("ANTIGRAVITY_OAUTH_CLIENT_ID");
        const auto oldSecret = qgetenv("ANTIGRAVITY_OAUTH_CLIENT_SECRET");
        const auto restoreOAuthEnv = qScopeGuard([oldId, oldSecret] {
            if (oldId.isNull()) qunsetenv("ANTIGRAVITY_OAUTH_CLIENT_ID");
            else qputenv("ANTIGRAVITY_OAUTH_CLIENT_ID", oldId);
            if (oldSecret.isNull()) qunsetenv("ANTIGRAVITY_OAUTH_CLIENT_SECRET");
            else qputenv("ANTIGRAVITY_OAUTH_CLIENT_SECRET", oldSecret);
        });
        qputenv("ANTIGRAVITY_OAUTH_CLIENT_ID", "fixture-client-id");
        qputenv("ANTIGRAVITY_OAUTH_CLIENT_SECRET", "fixture-client-secret");
        session.replace("2030-", "2000-");
        vault->entries[key] = session;
        refresh();
        QCOMPARE(network.requests.size(), 1);
        auto *autoRenew = network.requests.takeFirst();
        QCOMPARE(autoRenew->url().toString(), "https://oauth2.googleapis.com/token");
        QVERIFY(autoRenew->form.contains("client_id=fixture-client-id"));
        QVERIFY(autoRenew->form.contains("client_secret=fixture-client-secret"));
        autoRenew->respond(200, R"({"access_token":"renewed-unified-a","expires_in":3600})");
        QCOMPARE(network.requests.size(), 1);
        auto *afterRenew = network.requests.takeFirst();
        QCOMPARE(afterRenew->request().rawHeader("Authorization"), "Bearer renewed-unified-a");
        afterRenew->respond(200, response);
        QCOMPARE(store.get_profile("a@example.com")->syncState, "background");
        QVERIFY(vault->entries.value(key).contains("renewed-unified-a"));
        QCOMPARE(vault->activeReads, 0);
        QCOMPARE(vault->preparations, 0);
    }

    void refreshSavedAccess()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("test.db"));
        QuotaPreferences preferences;
        preferences.refreshSavedAntigravity = true;
        QVERIFY(store.set_setting("quota_preferences", preferences.serialized()));
        auto source = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *saved = source.get();
        AntigravitySwitcher switcher(store, std::move(source));
        QSignalSpy savedSignals(&switcher, &AntigravitySwitcher::saved);
        auto expired = signIn("a");
        expired.replace("2030-", "2000-");
        expired.replace("dummy-refresh-a", "dummy+refresh&a");
        expired.replace("\"auth_method\"", "\"client_id\":\"dummy-client\",\"auth_method\"");
        saved->entries[{}] = expired;
        switcher.saveCurrent("a@example.com");
        QTRY_COMPARE(savedSignals.size(), 1);
        auto backend = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *vault = backend.get();
        vault->entries = saved->entries;
        FakeGoogle network;
        AntigravityQuotaClient client(store, network, [](const QString &) { return false; }, std::move(backend));
        auto refresh = [&] { client.refresh(store.load_snapshots()); };
        refresh();
        QCOMPARE(network.requests.size(), 1);
        auto *exchange = network.requests.takeFirst();
        QCOMPARE(exchange->url().toString(), "https://oauth2.googleapis.com/token");
        QVERIFY(exchange->form.contains("refresh_token=dummy%2Brefresh%26a"));
        QVERIFY(exchange->form.contains("client_id=dummy-client"));
        QVERIFY(!exchange->request().hasRawHeader("Authorization"));
        exchange->respond(200, R"({"access_token":"renewed","expires_in":3600})");
        QCOMPARE(network.requests.size(), 1);
        auto *quota = network.requests.takeFirst();
        QCOMPARE(quota->request().rawHeader("Authorization"), "Bearer renewed");
        quota->respond(200, R"({"groups":[{"displayName":"Gemini","buckets":[]}]})");
        QCOMPARE(network.requests.size(), 1);
        auto *fallback = network.requests.takeFirst();
        QVERIFY(fallback->url().path().endsWith(":retrieveUserQuota"));
        fallback->respond(200, R"({"quotas":[{"modelGroup":"Gemini","remainingPercent":72}]})");
        QCOMPARE(store.load_snapshots().front().geminiFiveHour.remainingFraction, 0.72);

        refresh();
        QCOMPARE(network.requests.size(), 1);
        auto *cached = network.requests.takeFirst();
        QCOMPARE(cached->request().rawHeader("Authorization"), "Bearer renewed");
        cached->respond(401, {});
        QCOMPARE(network.requests.size(), 1);
        auto *retry = network.requests.takeFirst();
        QCOMPARE(retry->url().host(), "oauth2.googleapis.com");
        retry->respond(400, R"({"error":"invalid_grant","error_description":"private details"})");
        QCOMPARE(network.requests.size(), 0);
        const auto failed = store.load_snapshots().front();
        QCOMPARE(failed.syncState, "sign_in_required");
        QVERIFY(!failed.syncError.contains("private details"));
        QCOMPARE(failed.geminiFiveHour.remainingFraction, 0.72);
        QCOMPARE(vault->entries.value({}), saved->entries.value({}));
        QVERIFY(vault->entries.value(failed.providerAccountId).contains("renewed"));
        QCOMPARE(vault->activeReads, 0);
        refresh();
        QCOMPARE(network.requests.size(), 0);
        client.stop();
        const auto key = failed.providerAccountId;
        vault->entries[key] = signIn("wrong");
        refresh();
        QCOMPARE(network.requests.size(), 0);
        vault->entries[key] = expired;
        refresh();
        QCOMPARE(network.requests.size(), 1);
        preferences.refreshSavedAntigravity = false;
        QVERIFY(store.set_setting("quota_preferences", preferences.serialized()));
        network.requests.takeFirst()->respond(200, R"({"access_token":"late","expires_in":3600})");
        QCOMPARE(network.requests.size(), 0);
        QCOMPARE(vault->activeReads, 0);
    }

    void antigravityPercentages()
    {
        const auto parsed = AntigravityParser::parseQuotaSummary(R"({"quotas":[
            {"modelGroup":"Gemini 1","remainingPercent":1},
            {"modelGroup":"Gemini 2","remainingFraction":1},
            {"modelGroup":"Gemini 3","usedPercent":"1%"}
        ]})");
        QCOMPARE(parsed.size(), 3u);
        QCOMPARE(parsed[0].remainingFraction, 0.01);
        QCOMPARE(parsed[1].remainingFraction, 1.0);
        QCOMPARE(parsed[2].remainingFraction, 0.99);
    }

    void antigravityAutoSwitch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("test.db"));
        QVERIFY(store.set_setting("quota_preferences", R"({"autoSwitchCodex":true,"switchPercent":8})"));
        auto preferences = QuotaPreferences::load(store);
        QVERIFY(!preferences.autoSwitchAntigravity);
        QCOMPARE(preferences.antigravitySwitchPercent, 10);
        preferences.autoSwitchAntigravity = true;
        preferences.antigravitySwitchPercent = 15;
        QVERIFY(store.set_setting("quota_preferences", preferences.serialized()));
        preferences = QuotaPreferences::load(store);
        QVERIFY(preferences.autoSwitchAntigravity && preferences.autoSwitchCodex);
        QCOMPARE(preferences.antigravitySwitchPercent, 15);
        QCOMPARE(preferences.switchPercent, 8);

        const auto now = QDateTime::currentSecsSinceEpoch();
        const auto future = QDateTime::fromSecsSinceEpoch(now + 1800).toString(Qt::ISODate);
        const auto past = QDateTime::fromSecsSinceEpoch(now - 60).toString(Qt::ISODate);
        auto backend = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *fake = backend.get();
        AntigravitySwitcher client(store, std::move(backend));
        QSignalSpy saved(&client, &AntigravitySwitcher::saved);
        QSignalSpy switched(&client, &AntigravitySwitcher::switched);
        QSignalSpy failed(&client, &AntigravitySwitcher::failed);
        for (const auto &name : {"a", "b", "c", "d"}) {
            fake->entries[{}] = signIn(name);
            client.saveCurrent({});
            QTRY_COMPARE(saved.size(), 1);
            saved.clear();
        }
        const QString active = "a@example.com";
        fake->entries[{}] = signIn("a");
        auto setUsage = [&](const QString &email, double hours, double days, const QString &reset, qint64 age) {
            return store.replace_antigravity_quotas(email, {
                {email, "Gemini", "5h", "gemini", hours, reset, now - age},
                {email, "Gemini", "weekly", "gemini", days, future, now - age}});
        };
        QVERIFY(setUsage("b@example.com", 0.70, 0.8, future, 300));
        QHash<QString, LiveAccountSession> sessions;
        auto &session = sessions[active];
        session.accountEmail = active;
        session.surfaceHostPids["app"] = 123;
        auto &live = session.desktopQuotas["app"];
        live.fiveHour = {true, 0.15, {}, now};
        auto check = [&] { return client.maybeAutoSwitch(sessions, preferences); };
        preferences.autoSwitchAntigravity = false;
        QVERIFY(!check());
        preferences.autoSwitchAntigravity = true;
        session.surfaceHostPids["app"] = 0;
        QVERIFY(!check());
        session.surfaceHostPids["app"] = 123;
        live.fiveHour.remainingFraction = 0.151;
        live.sevenDay = {true, 0.01, {}, now};
        QVERIFY(!check());
        live.fiveHour = {true, 0.15, {}, now - 120};
        QVERIFY(!check());
        live.fiveHour = {true, 0.15, past, now};
        QVERIFY(!check());
        live.fiveHour = {true, 0.15, {}, now};
        QVERIFY(setUsage("b@example.com", 0.15, 1, future, 0));
        QVERIFY(!check());
        QVERIFY(setUsage("b@example.com", 0.95, 0, future, 0));
        QVERIFY(!check());
        QVERIFY(setUsage("b@example.com", 0.95, 1, past, 0));
        QVERIFY(!check());
        QVERIFY(setUsage("b@example.com", 0.95, 1, {}, 300));
        QVERIFY(!check());
        QVERIFY(setUsage("b@example.com", 0.70, 0.8, future, 300));
        QVERIFY(setUsage("c@example.com", 0.85, 0.1, future, 10));
        QVERIFY(setUsage("d@example.com", 0.95, 1, future, 5));
        fake->entries.remove(store.get_profile("d@example.com")->providerAccountId);
        auto ambiguous = sessions;
        auto other = session;
        other.accountEmail = "c@example.com";
        ambiguous.insert(other.accountEmail, other);
        QVERIFY(!client.maybeAutoSwitch(ambiguous, preferences));

        QVERIFY(check());
        QVERIFY(!check());
        QTRY_COMPARE(switched.size(), 1);
        QCOMPARE(failed.size(), 0);
        QCOMPARE(switched.first().first().toString(), "c@example.com");
        QCOMPARE(fake->entries.value({}), signIn("c"));
        QCOMPARE(fake->expectedPid, 123u);
        QVERIFY(!check());
        QCOMPARE(fake->preparations, 1);

        // A newly polled account must agree with the active OS credential.
        auto changed = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *changedFake = changed.get();
        changedFake->entries = fake->entries;
        AntigravitySwitcher retry(store, std::move(changed));
        QSignalSpy mismatch(&retry, &AntigravitySwitcher::failed);
        preferences.antigravitySwitchPercent = 0;
        QVERIFY(!retry.maybeAutoSwitch(sessions, preferences));
        live.sevenDay = {true, 0, future, now};
        QVERIFY(retry.maybeAutoSwitch(sessions, preferences));
        QTRY_COMPARE(mismatch.size(), 1);
        QCOMPARE(changedFake->preparations, 0);
        QCOMPARE(changedFake->entries.value({}), signIn("c"));
    }

    void antigravityUnifiedSession()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto dir = temp.filePath("antigravity-cli");
        const auto marker = temp.filePath("antigravity-unified-session");
        QCOMPARE(AntigravityLogin::detect(dir, "true").user, "antigravity");
        QFile flag(marker);
        QVERIFY(flag.open(QIODevice::WriteOnly));
        flag.close();
        QCOMPARE(AntigravityLogin::detect(dir, {}).user, "antigravity-unified");
        QCOMPARE(AntigravityLogin::detect(dir, "FALSE").user, "antigravity");
        QCOMPARE(AntigravityLogin::detect(dir, "0").cliFile, "antigravity-oauth-token");

        const auto oldFlag = qgetenv("AGY_UNIFIED_LOGIN");
        const auto restoreFlag = qScopeGuard([oldFlag] {
            if (oldFlag.isNull()) qunsetenv("AGY_UNIFIED_LOGIN");
            else qputenv("AGY_UNIFIED_LOGIN", oldFlag);
        });
        qunsetenv("AGY_UNIFIED_LOGIN");
        QVERIFY(QDir().mkpath(dir));
        QFile legacy(QDir(dir).filePath("antigravity-oauth-token"));
        QVERIFY(legacy.open(QIODevice::WriteOnly));
        legacy.write("different account");
        legacy.close();
        QuotaStore store(temp.filePath("test.db"));
        auto backend = std::make_unique<FakeBackend>(dir);
        auto *fake = backend.get();
        AntigravitySwitcher client(store, std::move(backend));
        QSignalSpy saved(&client, &AntigravitySwitcher::saved);
        QSignalSpy success(&client, &AntigravitySwitcher::switched);
        fake->entries[{}] = signIn("a");
        client.saveCurrent({});
        QTRY_COMPARE(saved.size(), 1);
        fake->entries.remove({});
        // A change during preparation must never redirect the write to another session.
        fake->onPrepare = [marker] { QFile::remove(marker); };
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(success.size(), 1);
        QVERIFY(!QFileInfo::exists(marker));
        QCOMPARE(fake->login().user, "antigravity-unified");
        QFile unified(QDir(dir).filePath("antigravity-oauth-token-unified"));
        QVERIFY(unified.open(QIODevice::ReadOnly));
        QCOMPARE(unified.readAll(), signIn("a"));
        QVERIFY(legacy.open(QIODevice::ReadOnly));
        QCOMPARE(legacy.readAll(), "different account");
        client.saveCurrent({});
        QTRY_COMPARE(saved.size(), 2);
        QCOMPARE(fake->login().user, "antigravity");
    }

    void antigravitySwitch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("test.db"));
        ProfileConfig existing;
        existing.accountEmail = "A@example.com";
        existing.label = "Custom label";
        existing.agUserDir = temp.filePath("original");
        QVERIFY(store.add_profile(existing));

        auto backend = std::make_unique<FakeBackend>(temp.filePath("antigravity-cli"));
        auto *fake = backend.get();
        AntigravitySwitcher client(store, std::move(backend));
        QSignalSpy saved(&client, &AntigravitySwitcher::saved);
        QSignalSpy success(&client, &AntigravitySwitcher::switched);
        QSignalSpy failure(&client, &AntigravitySwitcher::failed);
        const auto a = signIn("a");
        const auto b = signIn("b", false);
        fake->entries[{}] = a;
        client.saveCurrent("wrong@example.com");
        QTRY_COMPARE(failure.size(), 1);
        QCOMPARE(fake->entries.size(), 1);
        client.saveCurrent({});
        QTRY_COMPARE(saved.size(), 1);
        const auto first = store.get_profile(existing.accountEmail);
        QVERIFY(first);
        QCOMPARE(first->label, existing.label);
        QCOMPARE(first->agUserDir, existing.agUserDir);
        QVERIFY(first->providerAccountId.startsWith("antigravity:"));
        QCOMPARE(fake->entries.value(first->providerAccountId), a);

        fake->entries[{}] = b;
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(failure.size(), 2);
        QCOMPARE(fake->preparations, 0);
        QCOMPARE(fake->entries.value({}), b);
        client.saveCurrent("  B@example.com ");
        QTRY_COMPARE(saved.size(), 2);
        client.saveCurrent("c@example.com");
        QTRY_COMPARE(failure.size(), 3);
        QCOMPARE(store.load_snapshots().size(), 2u);
        const auto second = store.get_profile("b@example.com");
        QVERIFY(second);
        QVERIFY(!second->providerAccountId.contains("dummy"));
        QFile database(store.databasePath());
        QVERIFY(database.open(QIODevice::ReadOnly));
        QVERIFY(!database.readAll().contains("dummy-"));

        auto renewed = b;
        renewed.replace("dummy-access-b", "renewed-access-b");
        fake->entries[{}] = renewed;
        client.switchAccount("a@example.com", AntigravitySurface::App);
        client.switchAccount("b@example.com", AntigravitySurface::Ide);
        QTRY_COMPARE(success.size(), 1);
        QCOMPARE(failure.size(), 4);
        QCOMPARE(fake->entries.value({}), a);
        QCOMPARE(fake->entries.value(second->providerAccountId), renewed);
        QVERIFY(!QFileInfo::exists(fake->directory));

        QVERIFY(QDir().mkpath(fake->directory));
        client.switchAccount("b@example.com", AntigravitySurface::Ide);
        QTRY_COMPARE(success.size(), 2);
        QCOMPARE(fake->entries.value({}), renewed);
        QFile cli(QDir(fake->directory).filePath("antigravity-oauth-token"));
        QVERIFY(cli.open(QIODevice::ReadOnly));
        QCOMPARE(cli.readAll(), renewed);
        cli.close();

        fake->entries[first->providerAccountId] = b;
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(failure.size(), 5);
        QCOMPARE(fake->preparations, 2);
        QCOMPARE(fake->entries.value({}), renewed);
        fake->entries[first->providerAccountId] = a;
        client.switchAccount("a@example.com", AntigravitySurface::VsCode);
        QTRY_COMPARE(failure.size(), 6);
        QCOMPARE(fake->preparations, 2);

        fake->canClose = false;
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(failure.size(), 7);
        QCOMPARE(fake->entries.value({}), renewed);
        fake->canClose = true;
        fake->canWrite = false;
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(failure.size(), 8);
        QCOMPARE(fake->entries.value({}), renewed);
        fake->canWrite = true;
        fake->failReadback = true;
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(failure.size(), 9);
        QCOMPARE(fake->entries.value({}), renewed);
        QCOMPARE(fake->reopened.size(), 3);
        QVERIFY(cli.open(QIODevice::ReadOnly));
        QCOMPARE(cli.readAll(), renewed);
        cli.close();

        auto rotated = a;
        rotated.replace("dummy-refresh-a", "changed-refresh-a");
        fake->entries[{}] = rotated;
        client.saveCurrent(existing.accountEmail);
        QTRY_COMPARE(saved.size(), 3);
        QVERIFY(!fake->entries.contains(first->providerAccountId));
        QCOMPARE(fake->entries.value(store.get_profile(existing.accountEmail)->providerAccountId), rotated);
        QCOMPARE(store.load_snapshots().size(), 2u);
    }

    void antigravityRollbackAndRemoval()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("test.db"));
        auto backend = std::make_unique<FakeBackend>(temp.filePath("antigravity-cli"));
        auto *fake = backend.get();
        AntigravitySwitcher client(store, std::move(backend));
        QSignalSpy saved(&client, &AntigravitySwitcher::saved);
        QSignalSpy success(&client, &AntigravitySwitcher::switched);
        QSignalSpy failure(&client, &AntigravitySwitcher::failed);
        fake->entries[{}] = signIn("a");
        client.saveCurrent("a@example.com");
        QTRY_COMPARE(saved.size(), 1);
        const auto key = store.get_profile("a@example.com")->providerAccountId;
        fake->entries.remove({});
        QVERIFY(QDir().mkpath(fake->directory));
        const auto path = QDir(fake->directory).filePath("antigravity-oauth-token");

        // Force atomic rename to fail *after* the active credential is written.
        fake->onActivation = [path] { QDir().mkdir(path); };
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(failure.size(), 1);
        QVERIFY(failure.first().first().toString().contains("Restored"));
        QVERIFY(!fake->entries.contains({}));
        QCOMPARE(fake->entries.value(key), signIn("a"));
        QVERIFY(QDir().rmdir(path));

        // A user changing accounts while the client is closing must win the race.
        fake->onPrepare = [fake] { fake->entries[{}] = signIn("b"); };
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(failure.size(), 2);
        QCOMPARE(fake->entries.value({}), signIn("b"));
        QVERIFY(!QFileInfo::exists(path));

        fake->entries.remove({});
        client.switchAccount("a@example.com", AntigravitySurface::App);
        QTRY_COMPARE(success.size(), 1);
        QCOMPARE(fake->entries.value({}), signIn("a"));
        QVERIFY(AntigravitySwitcher::removeProfile(store, "a@example.com", *fake));
        QVERIFY(!store.get_profile("a@example.com"));
        QVERIFY(!fake->entries.contains(key));
        QCOMPARE(fake->entries.value({}), signIn("a"));
        QFile cli(path);
        QVERIFY(cli.open(QIODevice::ReadOnly));
        QCOMPARE(cli.readAll(), signIn("a"));
    }

    void ideVersion()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto exe = temp.filePath("Antigravity IDE.exe");
        QVERIFY(!IdeLauncher::antigravityIdeSharesSignIn(exe));
        QVERIFY(QDir().mkpath(temp.filePath("resources/app")));
        QFile product(temp.filePath("resources/app/product.json"));
        for (const auto &version : {QByteArray("2.5.9"), QByteArray("2.6.0"), QByteArray("3.0.0")}) {
            QVERIFY(product.open(QIODevice::WriteOnly));
            product.write(QJsonDocument(QJsonObject{{"version", "1.107.0"},
                                                       {"ideVersion", QString::fromLatin1(version)}}).toJson());
            product.close();
            QCOMPARE(IdeLauncher::antigravityIdeSharesSignIn(exe), version != "2.5.9");
        }
    }

    void claudeQuotaAndRefresh()
    {
        // 1. Parser: standard 5-hour & 7-day usage + fallback to model-specific 7-day windows.
        const auto parsed = ClaudeParser::parseUsageJson(
            R"({"five_hour":{"utilization":37.0,"resets_at":"2030-04-03T18:00:00.123456+00:00"},
                "seven_day":{"utilization":26.0,"resets_at":"2030-04-10T00:00:00Z"}})");
        QVERIFY(parsed.valid);
        QVERIFY(parsed.fiveHour.hasData);
        QVERIFY(parsed.sevenDay.hasData);
        QVERIFY(qAbs(parsed.fiveHour.remainingFraction - 0.63) < 1e-6);
        QVERIFY(qAbs(parsed.sevenDay.remainingFraction - 0.74) < 1e-6);
        QCOMPARE(parsed.fiveHour.resetTimeIso, QStringLiteral("2030-04-03T18:00:00Z"));

        const auto fallbackWeekly = ClaudeParser::parseUsageJson(
            R"({"five_hour":{"utilization":0,"resets_at":null},
                "seven_day":null,
                "seven_day_sonnet":{"utilization":80,"resets_at":"2030-04-10T00:00:00Z"},
                "seven_day_opus":{"utilization":40,"resets_at":"2030-04-10T00:00:00Z"}})");
        QVERIFY(fallbackWeekly.valid);
        QCOMPARE(fallbackWeekly.fiveHour.remainingFraction, 1.0);
        QVERIFY(fallbackWeekly.fiveHour.resetTimeIso.isEmpty());
        QVERIFY(qAbs(fallbackWeekly.sevenDay.remainingFraction - 0.20) < 1e-6);
        QVERIFY(!ClaudeParser::parseUsageJson(R"({"five_hour":null,"seven_day":null})").valid);

        // 2. Credentials, metadata, tier normalization, and macOS keychain service hashing.
        QCOMPARE(ClaudeParser::normalizeTier({}, "default_claude_max_20x"), QStringLiteral("max"));
        QCOMPARE(ClaudeParser::normalizeTier("pro", {}), QStringLiteral("pro"));
        QCOMPARE(ClaudeParser::macKeychainServiceName("/home/u/.claude", "/home/u/.claude"),
                 QStringLiteral("Claude Code-credentials"));
        const QString customService = ClaudeParser::macKeychainServiceName("/home/u/.claude-work", "/home/u/.claude");
        QVERIFY(customService.startsWith(QStringLiteral("Claude Code-credentials-")));
        QCOMPARE(customService.size(), QStringLiteral("Claude Code-credentials-").size() + 8);

        // 3. End-to-end auto-import, 5h/7d sync, token rotation, 429 backoff, 401 expiry, and dismissal.
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString claudeHome = temp.filePath("claude-home");
        const QString lockRoot = temp.filePath("locks");
        QVERIFY(QDir().mkpath(claudeHome));

        auto writeFile = [](const QString &path, const QByteArray &data) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(data) == data.size();
        };
        const int64_t futureMs = (QDateTime::currentSecsSinceEpoch() + 3600) * 1000LL;
        QVERIFY(writeFile(
            QDir(claudeHome).filePath(".credentials.json"),
            QStringLiteral(R"({"claudeAiOauth":{"accessToken":"sk-ant-oat-initial","refreshToken":"sk-ant-ort-initial","expiresAt":%1,"subscriptionType":"max","rateLimitTier":"default_claude_max_5x"}})")
                .arg(futureMs).toUtf8()));
        QVERIFY(writeFile(
            QDir(claudeHome).filePath(".claude.json"),
            R"({"oauthAccount":{"emailAddress":"claude.user@example.com","displayName":"Claude User"}})"));

        QuotaStore store(temp.filePath("claude.db"));
        ScriptedNetwork network;
        network.queue.append({200, R"({"five_hour":{"utilization":35,"resets_at":"2030-05-01T12:00:00Z"},"seven_day":{"utilization":20,"resets_at":"2030-05-07T00:00:00Z"}})"});

        int64_t lastPoll = 0;
        QHash<QString, int64_t> retryAfter;
        bool updated = false;
        QStringList added;
        ClaudeUsageClient::syncProfilesAndUsage(
            store, network, true, 60, lastPoll, retryAfter, updated, added, claudeHome, lockRoot);
        QVERIFY(updated);
        QCOMPARE(added.size(), 1);
        QCOMPARE(network.recorded.size(), 1);
        QCOMPARE(network.recorded[0].url.toString(), QStringLiteral("https://api.anthropic.com/api/oauth/usage"));
        QCOMPARE(network.recorded[0].authHeader, QByteArray("Bearer sk-ant-oat-initial"));
        QCOMPARE(network.recorded[0].betaHeader, QByteArray("oauth-2025-04-20"));

        const auto snaps = store.load_snapshots();
        QCOMPARE(snaps.size(), 1u);
        QVERIFY(snaps[0].isClaude());
        QCOMPARE(snaps[0].displayEmail, QStringLiteral("claude.user@example.com"));
        QCOMPARE(snaps[0].effectiveTier(), QStringLiteral("max"));
        QVERIFY(snaps[0].geminiFiveHour.hasData);
        QVERIFY(snaps[0].geminiWeekly.hasData);
        QVERIFY(qAbs(snaps[0].geminiFiveHour.remainingFraction - 0.65) < 1e-6);
        QVERIFY(qAbs(snaps[0].geminiWeekly.remainingFraction - 0.80) < 1e-6);

        // Expired access token triggers refresh + persists rotated refresh_token to disk.
        QVERIFY(writeFile(
            QDir(claudeHome).filePath(".credentials.json"),
            R"({"claudeAiOauth":{"accessToken":"sk-ant-oat-expired","refreshToken":"sk-ant-ort-old","expiresAt":1000,"subscriptionType":"max"}})"));
        network.recorded.clear();
        network.queue.append({200, R"({"access_token":"sk-ant-oat-rotated","refresh_token":"sk-ant-ort-rotated","expires_in":3600})"});
        network.queue.append({200, R"({"five_hour":{"utilization":50,"resets_at":"2030-05-01T12:00:00Z"},"seven_day":{"utilization":10,"resets_at":"2030-05-07T00:00:00Z"}})"});
        ClaudeUsageClient::syncProfilesAndUsage(
            store, network, true, 60, lastPoll, retryAfter, updated, added, claudeHome, lockRoot);
        QCOMPARE(network.recorded.size(), 2);
        QCOMPARE(network.recorded[0].url.toString(), QStringLiteral("https://platform.claude.com/v1/oauth/token"));
        QVERIFY(network.recorded[0].body.contains("sk-ant-ort-old"));
        QCOMPARE(network.recorded[1].authHeader, QByteArray("Bearer sk-ant-oat-rotated"));
        const auto reloadedAuth = ClaudeUsageClient::readAuthForDir(claudeHome, claudeHome);
        QCOMPARE(reloadedAuth.accessToken, QStringLiteral("sk-ant-oat-rotated"));
        QCOMPARE(reloadedAuth.refreshToken, QStringLiteral("sk-ant-ort-rotated"));
        QVERIFY(qAbs(store.load_snapshots()[0].geminiFiveHour.remainingFraction - 0.50) < 1e-6);

        // HTTP 429 backs off and preserves last good quota.
        network.recorded.clear();
        network.queue.append({429, R"({"error":"rate_limit_error"})", "240"});
        ClaudeUsageClient::syncProfilesAndUsage(
            store, network, true, 60, lastPoll, retryAfter, updated, added, claudeHome, lockRoot);
        QCOMPARE(network.recorded.size(), 1);
        QVERIFY(retryAfter.value(snaps[0].accountEmail.toLower()) > QDateTime::currentSecsSinceEpoch() + 100);
        QVERIFY(qAbs(store.load_snapshots()[0].geminiFiveHour.remainingFraction - 0.50) < 1e-6);
        network.recorded.clear();
        ClaudeUsageClient::syncProfilesAndUsage(
            store, network, true, 60, lastPoll, retryAfter, updated, added, claudeHome, lockRoot);
        QVERIFY(network.recorded.isEmpty());

        // 401 + invalid_grant marks sign_in_required.
        retryAfter.clear();
        network.queue.append({401, R"({"error":"unauthorized"})"});
        network.queue.append({400, R"({"error":"invalid_grant"})"});
        ClaudeUsageClient::syncProfilesAndUsage(
            store, network, true, 60, lastPoll, retryAfter, updated, added, claudeHome, lockRoot);
        QCOMPARE(store.load_snapshots()[0].syncState, QStringLiteral("sign_in_required"));

        // Removing default account dismisses it so it is not immediately re-imported.
        QVERIFY(ClaudeUsageClient::removeAccount(store, snaps[0].accountEmail, claudeHome));
        QVERIFY(store.load_snapshots().empty());
        QVERIFY(store.is_claude_account_dismissed(claudeHome));
        network.recorded.clear();
        ClaudeUsageClient::syncProfilesAndUsage(
            store, network, true, 60, lastPoll, retryAfter, updated, added, claudeHome, lockRoot);
        QVERIFY(store.load_snapshots().empty());
    }

    void antigravityResilienceAndSwitching()
    {
        // 1. Nanosecond RFC3339 timestamp parsing.
        const int64_t nanoEpoch = OAuthCredentialReader::parseIsoExpiryEpoch(
            QStringLiteral("2030-05-10T12:34:56.123456789Z"));
        QCOMPARE(nanoEpoch, QDateTime::fromString(QStringLiteral("2030-05-10T12:34:56Z"), Qt::ISODate).toSecsSinceEpoch());
        QVERIFY(OAuthCredentialReader::parseIsoExpiryEpoch(QStringLiteral("2030-05-10T20:34:56.987654321+08:00")) == nanoEpoch);
        QCOMPARE(OAuthCredentialReader::parseIsoExpiryEpoch(QStringLiteral("not-a-date")), 0);

        // 2. Windows credential payload decoding (UTF-8 BOM, UTF-16LE, go-keyring-base64:).
        const QByteArray plain = R"({"auth_method":"oauth","token":{"access_token":"a","refresh_token":"r"}})";
        QCOMPARE(AntigravityBackend::decodeCredentialPayload(QByteArray("\xEF\xBB\xBF") + plain), plain);
        const QString plainStr = QString::fromUtf8(plain);
        QByteArray utf16NoBom(reinterpret_cast<const char *>(plainStr.utf16()), plainStr.size() * 2);
        QCOMPARE(AntigravityBackend::decodeCredentialPayload(utf16NoBom), plain);
        QCOMPARE(AntigravityBackend::decodeCredentialPayload(QByteArray("\xFF\xFE") + utf16NoBom), plain);
        QCOMPARE(AntigravityBackend::decodeCredentialPayload(QByteArray("go-keyring-base64:") + plain.toBase64()), plain);

        // 3. Corrupt all-zero antigravity_state.pbtxt recovery.
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString cliDir = temp.filePath("antigravity-cli");
        const QString agDir = temp.filePath("antigravity");
        QVERIFY(QDir().mkpath(agDir));
        const QString statePath = QDir(agDir).filePath("antigravity_state.pbtxt");
        {
            QFile healthy(statePath);
            QVERIFY(healthy.open(QIODevice::WriteOnly));
            healthy.write("version: 1\n");
        }
        FakeBackend stateBackend(cliDir);
        QVERIFY(!stateBackend.recoverCorruptState());
        QVERIFY(QFile::exists(statePath));
        {
            QFile zeroed(statePath);
            QVERIFY(zeroed.open(QIODevice::WriteOnly | QIODevice::Truncate));
            zeroed.write(QByteArray(4096, '\0'));
        }
        QVERIFY(stateBackend.recoverCorruptState());
        QVERIFY(!QFile::exists(statePath));

        // 4. auth_method: "oauth", pre-switch token renewal, invalid_grant pre-close abort,
        //    refresh token rotation, shutdown token flush, and active->saved vault sync.
        QuotaStore store(temp.filePath("switch.db"));
        auto backend = std::make_unique<FakeBackend>(cliDir);
        auto *fake = backend.get();
        AntigravitySwitcher switcher(store, std::move(backend));
        QSignalSpy saved(&switcher, &AntigravitySwitcher::saved);
        QSignalSpy switched(&switcher, &AntigravitySwitcher::switched);
        QSignalSpy failed(&switcher, &AntigravitySwitcher::failed);

        const QByteArray oauthA = R"({"auth_method":"oauth","id_token_email":"alpha@example.com","token":{"access_token":"acc-a","refresh_token":"ref-a","expiry":"2030-01-01T00:00:00.123456789Z"}})";
        const QByteArray expiredB = R"({"auth_method":"consumer","id_token_email":"beta@example.com","token":{"access_token":"acc-b-old","refresh_token":"ref-b","expiry":"2000-01-01T00:00:00Z"}})";

        fake->entries[{}] = oauthA;
        switcher.saveCurrent({});
        QTRY_COMPARE(saved.size(), 1);
        QCOMPARE(saved.first().first().toString(), QStringLiteral("alpha@example.com"));

        fake->entries[{}] = expiredB;
        switcher.saveCurrent({});
        QTRY_COMPARE(saved.size(), 2);
        QCOMPARE(saved.last().first().toString(), QStringLiteral("beta@example.com"));

        // Pre-switch invalid_grant aborts BEFORE closing Antigravity!
        fake->entries[{}] = oauthA;
        fake->onRefreshToken = [](const QString &, const QString &, const QString &) {
            OAuthRefreshResult res;
            res.invalidGrant = true;
            res.errorCode = QStringLiteral("invalid_grant");
            return res;
        };
        switcher.switchAccount("beta@example.com", AntigravitySurface::App);
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(fake->preparations, 0);
        QCOMPARE(store.get_profile("beta@example.com")->syncState, QStringLiteral("sign_in_required"));

        // Pre-switch successful renewal updates vault and writes fresh access token!
        const int64_t freshExp = QDateTime::currentSecsSinceEpoch() + 3600;
        fake->onRefreshToken = [freshExp](const QString &ref, const QString &, const QString &) {
            OAuthRefreshResult res;
            res.success = true;
            res.accessToken = QStringLiteral("acc-b-fresh");
            res.refreshToken = ref;
            res.expiresAt = freshExp;
            return res;
        };
        // Simulate Antigravity rotating alpha's refresh token before switch AND flushing a newer token during close!
        const QByteArray rotatedA = R"({"auth_method":"oauth","id_token_email":"alpha@example.com","token":{"access_token":"acc-a-v2","refresh_token":"ref-a-rotated","expiry":"2030-02-01T00:00:00Z"}})";
        const QByteArray shutdownFlushedA = R"({"auth_method":"oauth","id_token_email":"alpha@example.com","token":{"access_token":"acc-a-shutdown","refresh_token":"ref-a-rotated","expiry":"2030-03-01T00:00:00Z"}})";
        fake->entries[{}] = rotatedA;
        fake->onPrepare = [fake, shutdownFlushedA] { fake->entries[{}] = shutdownFlushedA; };
        switcher.switchAccount("beta@example.com", AntigravitySurface::App);
        QTRY_COMPARE(switched.size(), 1);
        QCOMPARE(fake->preparations, 1);
        QVERIFY(fake->entries.value({}).contains("acc-b-fresh"));
        const auto alphaProf = store.get_profile("alpha@example.com");
        QVERIFY(alphaProf.has_value());
        QCOMPARE(fake->entries.value(alphaProf->providerAccountId), shutdownFlushedA);

        // Empty "{}" active credential does not block switching.
        fake->entries[{}] = "{}";
        switcher.switchAccount("alpha@example.com", AntigravitySurface::App);
        QTRY_COMPARE(switched.size(), 2);
        QCOMPARE(fake->entries.value({}), shutdownFlushedA);

        // syncActiveCredentialToSaved mirrors live token updates into saved vault without writing {}.
        const QByteArray liveNewerA = R"({"auth_method":"oauth","id_token_email":"alpha@example.com","token":{"access_token":"acc-a-live-synced","refresh_token":"ref-a-rotated-2","expiry":"2031-01-01T00:00:00Z"}})";
        fake->entries[{}] = liveNewerA;
        QVERIFY(AntigravitySwitcher::syncActiveCredentialToSaved(store, *fake, QStringLiteral("alpha@example.com")));
        const auto updatedAlpha = store.get_profile("alpha@example.com");
        QVERIFY(updatedAlpha.has_value());
        QCOMPARE(fake->entries.value(updatedAlpha->providerAccountId), liveNewerA);
        QCOMPARE(fake->entries.value({}), liveNewerA);
    }

    void antigravityEndpointAndClientFallback()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("fallback.db"));
        QuotaPreferences prefs;
        prefs.refreshSavedAntigravity = true;
        QVERIFY(store.set_setting("quota_preferences", prefs.serialized()));

        // Also add a Claude profile to verify AntigravityQuotaClient skips non-Gemini profiles.
        QVERIFY(store.upsert_claude_profile("claude:c1", "Claude", "c@example.com", "c1", temp.filePath("cdir"), "pro"));

        auto source = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *saved = source.get();
        AntigravitySwitcher switcher(store, std::move(source));
        QSignalSpy savedSpy(&switcher, &AntigravitySwitcher::saved);
        saved->entries[{}] = signIn("a");
        switcher.saveCurrent({});
        QTRY_COMPARE(savedSpy.size(), 1);
        const auto key = store.get_profile("a@example.com")->providerAccountId;

        auto backend = std::make_unique<FakeBackend>(temp.filePath("cli"));
        auto *vault = backend.get();
        vault->entries = saved->entries;
        FakeGoogle network;
        AntigravityQuotaClient client(store, network, [](const QString &) { return false; }, std::move(backend));

        // 403 on retrieveUserQuotaSummary -> 403 on retrieveUserQuota -> 200 on daily-cloudcode-pa fetchAvailableModels.
        client.refresh(store.load_snapshots());
        QCOMPARE(network.requests.size(), 1);
        QVERIFY(network.requests[0]->url().path().endsWith(":retrieveUserQuotaSummary"));
        network.requests.takeFirst()->respond(403, R"({"error":{"code":403}})");
        QCOMPARE(network.requests.size(), 1);
        QVERIFY(network.requests[0]->url().path().endsWith(":retrieveUserQuota"));
        network.requests.takeFirst()->respond(403, R"({"error":{"code":403}})");
        QCOMPARE(network.requests.size(), 1);
        auto *daily = network.requests.takeFirst();
        QCOMPARE(daily->url().toString(), QStringLiteral("https://daily-cloudcode-pa.googleapis.com/v1internal:fetchAvailableModels"));
        QCOMPARE(daily->request().header(QNetworkRequest::UserAgentHeader).toString(), QStringLiteral("antigravity"));
        const QString twoHoursIso = QDateTime::currentDateTimeUtc().addSecs(7200).toString(Qt::ISODate);
        daily->respond(200, QStringLiteral(R"({"models":{"gemini-2.5-pro":{"quotaInfo":{"remainingFraction":0.66,"resetTime":"%1"}}}})").arg(twoHoursIso).toUtf8());
        QCOMPARE(store.get_profile("a@example.com")->syncState, QStringLiteral("background"));
        for (const auto &snap : store.load_snapshots()) {
            if (snap.accountEmail == "a@example.com") {
                QVERIFY(qAbs(snap.geminiFiveHour.remainingFraction - 0.66) < 1e-6);
            }
        }

        // Multi-client OAuth fallback on invalid_client via ANTIGRAVITY_OAUTH_CLIENTS.
        const auto oldClients = qgetenv("ANTIGRAVITY_OAUTH_CLIENTS");
        const auto restoreClients = qScopeGuard([oldClients] {
            if (oldClients.isNull()) qunsetenv("ANTIGRAVITY_OAUTH_CLIENTS");
            else qputenv("ANTIGRAVITY_OAUTH_CLIENTS", oldClients);
        });
        qputenv("ANTIGRAVITY_OAUTH_CLIENTS", "first|cid-1|sec-1;second|cid-2|sec-2");
        auto expired = signIn("a", false);
        expired.replace("2030-", "2000-");
        vault->entries[key] = expired;
        client.stop();
        client.refresh(store.load_snapshots());
        QCOMPARE(network.requests.size(), 1);
        auto *firstClientReq = network.requests.takeFirst();
        QVERIFY(firstClientReq->form.contains("client_id=cid-1"));
        firstClientReq->respond(400, R"({"error":"invalid_client"})");
        QCOMPARE(network.requests.size(), 1);
        auto *secondClientReq = network.requests.takeFirst();
        QVERIFY(secondClientReq->form.contains("client_id=cid-2"));
        secondClientReq->respond(200, R"({"access_token":"tok-from-second","expires_in":3600})");
        QCOMPARE(network.requests.size(), 1);
        auto *quotaAfterFallback = network.requests.takeFirst();
        QCOMPARE(quotaAfterFallback->request().rawHeader("Authorization"), QByteArray("Bearer tok-from-second"));
        quotaAfterFallback->respond(200, R"({"quotas":[{"modelGroup":"Gemini","remainingPercent":88}]})");
        QCOMPARE(store.get_profile("a@example.com")->syncState, QStringLiteral("background"));
    }

    void storeCaseSensitivityAndProviderSelection()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QuotaStore store(temp.filePath("case.db"));

        ProfileConfig gem;
        gem.accountEmail = "MixedCase@Example.COM";
        gem.label = "Gemini Mixed";
        gem.provider = "gemini";
        gem.geminiCliHome = temp.filePath("cli-home");
        gem.sortOrder = 5;
        gem.accountTier = "pro";
        QVERIFY(store.add_profile(gem));

        // Case-insensitive reads, quota writes, sync updates, and 5-arg update preserving metadata.
        QVERIFY(store.get_profile("mixedcase@example.com").has_value());
        const int64_t now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(store.replace_antigravity_quotas("MIXEDCASE@EXAMPLE.COM", {
            {"MIXEDCASE@EXAMPLE.COM", "Gemini", "5h", "gemini", 0.42, {}, now}
        }));
        QVERIFY(store.set_profile_sync_status("mixedcase@example.com", "background", now, {}));
        QVERIFY(store.update_profile("mixedcase@example.com", "Updated Label", gem.agUserDir, gem.geminiCliHome, 1800));
        const auto updated = store.get_profile("mixedcase@example.com");
        QVERIFY(updated.has_value());
        QCOMPARE(updated->label, QStringLiteral("Updated Label"));
        QCOMPARE(updated->sortOrder, 5);
        QCOMPARE(updated->accountTier, QStringLiteral("pro"));

        // Add Claude accounts (one Max ready, one sign_in_required with higher cached quota).
        QVERIFY(store.upsert_claude_profile("claude:c-pro", "Claude Pro", "p@example.com", "c-pro", temp.filePath("cp"), "pro"));
        QVERIFY(store.upsert_claude_profile("claude:c-max", "Claude Max", "m@example.com", "c-max", temp.filePath("cm"), "max"));
        QVERIFY(store.upsert_claude_profile("claude:c-dead", "Claude Dead", "d@example.com", "c-dead", temp.filePath("cd"), "max"));
        QVERIFY(store.replace_antigravity_quotas("claude:c-pro", {{"claude:c-pro", "Claude Code", "5h", "claude_code", 0.70, {}, now}}));
        QVERIFY(store.replace_antigravity_quotas("claude:c-max", {{"claude:c-max", "Claude Code", "5h", "claude_code", 0.70, {}, now}}));
        QVERIFY(store.replace_antigravity_quotas("claude:c-dead", {{"claude:c-dead", "Claude Code", "5h", "claude_code", 0.99, {}, now}}));
        QVERIFY(store.set_profile_sync_status("claude:c-dead", "sign_in_required", now, "Expired"));

        const auto snapshots = store.load_snapshots();
        const auto bestClaude = IdeLauncher::selectBestIdeProfile(snapshots, {}, QStringLiteral("claude"));
        QVERIFY(bestClaude.has_value());
        QCOMPARE(bestClaude->accountEmail, QStringLiteral("claude:c-max"));

        const auto bestGeminiCli = ProfileSelector::selectOptimalProfile(snapshots);
        QVERIFY(bestGeminiCli.has_value());
        QCOMPARE(bestGeminiCli->accountEmail, QStringLiteral("MixedCase@Example.COM"));

        // Verify formatStatusTable rounds percentages (0.63 -> 63%, not truncated 62%) and handles empty labels.
        ProfileSnapshot roundSnap;
        roundSnap.provider = QStringLiteral("claude");
        roundSnap.accountEmail = QStringLiteral("claude:round");
        roundSnap.displayEmail = QStringLiteral("round@example.com");
        roundSnap.geminiFiveHour = {true, 0.63, {}, now};
        roundSnap.geminiWeekly = {true, 0.74, {}, now};
        const QString table = ProfileSelector::formatStatusTable({roundSnap}, now + 3600);
        QVERIFY(table.contains(QStringLiteral("63% / 74%")));
        QVERIFY(table.contains(QStringLiteral("round@example.com")));
    }

    void securityAndAuditRegressions()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString cliDir = temp.filePath("antigravity-cli");

        // 1. An unsaved unified credential (no id_token) must NEVER overwrite a saved account's vault entry
        //    even if an external liveEmailHint matches the saved account.
        QuotaStore store(temp.filePath("sec.db"));
        auto backend = std::make_unique<FakeBackend>(cliDir);
        auto *fake = backend.get();
        AntigravitySwitcher switcher(store, std::move(backend));
        QSignalSpy saved(&switcher, &AntigravitySwitcher::saved);
        QSignalSpy failed(&switcher, &AntigravitySwitcher::failed);
        const QByteArray savedUnifiedA = signIn("a", false);
        const QByteArray savedUnifiedB = signIn("b", false);
        const QByteArray unsavedUnifiedC = signIn("c", false);

        fake->entries[{}] = savedUnifiedA;
        switcher.saveCurrent("a@example.com");
        QTRY_COMPARE(saved.size(), 1);
        fake->entries[{}] = savedUnifiedB;
        switcher.saveCurrent("b@example.com");
        QTRY_COMPARE(saved.size(), 2);

        const QString keyA = store.get_profile("a@example.com")->providerAccountId;
        fake->entries[{}] = unsavedUnifiedC;
        QVERIFY(!AntigravitySwitcher::syncActiveCredentialToSaved(store, *fake, QStringLiteral("a@example.com")));
        QCOMPARE(fake->entries.value(keyA), savedUnifiedA);
        switcher.switchAccount("b@example.com", AntigravitySurface::App, QStringLiteral("a@example.com"));
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(fake->preparations, 0);
        QCOMPARE(fake->entries.value(keyA), savedUnifiedA);
        QCOMPARE(fake->entries.value({}), unsavedUnifiedC);

        // 2. Concurrent fresh Save during an in-flight OAuth refresh must not be overwritten by the older refresh.
        QuotaPreferences prefs;
        prefs.refreshSavedAntigravity = true;
        QVERIFY(store.set_setting("quota_preferences", prefs.serialized()));
        auto expiredA = signIn("a", false);
        expiredA.replace("2030-", "2000-");
        expiredA.replace("\"auth_method\"", "\"client_id\":\"cid-test\",\"auth_method\"");
        auto qBackend = std::make_unique<FakeBackend>(cliDir);
        auto *qVault = qBackend.get();
        qVault->entries[keyA] = expiredA;
        FakeGoogle network;
        AntigravityQuotaClient qClient(store, network, [](const QString &) { return false; }, std::move(qBackend));
        qClient.refresh(store.load_snapshots());
        QCOMPARE(network.requests.size(), 1);
        auto *inflightRefresh = network.requests.takeFirst();
        // While refresh is in flight, a newer token is saved to vault under the same key.
        auto concurrentFreshA = expiredA;
        concurrentFreshA.replace("dummy-access-a", "concurrent-newer-access");
        concurrentFreshA.replace("2000-", "2030-");
        qVault->entries[keyA] = concurrentFreshA;
        inflightRefresh->respond(200, R"({"access_token":"stale-refresh-result","expires_in":3600})");
        QCOMPARE(qVault->entries.value(keyA), concurrentFreshA);

        // 3. Claude credentials with UTF-8 BOM + immediate poll for newly added unpolled account + active state sync.
        const QString claudeDir = temp.filePath("claude-bom");
        QVERIFY(QDir().mkpath(claudeDir));
        {
            QFile f(QDir(claudeDir).filePath(".credentials.json"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            const int64_t futureMs = (QDateTime::currentSecsSinceEpoch() + 3600) * 1000LL;
            f.write(QByteArray("\xEF\xBB\xBF") +
                    QStringLiteral(R"({"claudeAiOauth":{"accessToken":"tok-bom","refreshToken":"ref-bom","expiresAt":%1,"subscriptionType":"pro"}})")
                        .arg(futureMs).toUtf8());
        }
        const auto bomAuth = ClaudeUsageClient::readAuthForDir(claudeDir, claudeDir);
        QVERIFY(bomAuth.valid);
        QCOMPARE(bomAuth.accessToken, QStringLiteral("tok-bom"));

        // Newly added unpolled Claude account polls immediately even when lastPoll was recent!
        QuotaStore claudeStore(temp.filePath("claude-unpolled.db"));
        ScriptedNetwork claudeNet;
        claudeNet.queue.append({200, R"({"five_hour":{"utilization":15,"resets_at":"2030-05-01T12:00:00Z"},"seven_day":{"utilization":10,"resets_at":"2030-05-07T00:00:00Z"}})"});
        int64_t recentPoll = QDateTime::currentSecsSinceEpoch();
        QHash<QString, int64_t> retryAfter;
        bool claudeUpdated = false;
        QStringList claudeAdded;
        ClaudeUsageClient::syncProfilesAndUsage(
            claudeStore, claudeNet, /*forceNetworkPoll=*/false, 60, recentPoll, retryAfter,
            claudeUpdated, claudeAdded, claudeDir, temp.filePath("claude-locks"));
        QVERIFY(claudeUpdated);
        QCOMPARE(claudeNet.recorded.size(), 1);
        QVERIFY(qAbs(claudeStore.load_snapshots().front().geminiFiveHour.remainingFraction - 0.85) < 1e-6);
    }
};

QTEST_GUILESS_MAIN(SwitcherTests)

#include "SwitcherTests.moc"
