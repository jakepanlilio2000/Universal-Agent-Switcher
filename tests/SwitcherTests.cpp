#include "collectors/codex/CodexUsageClient.hpp"
#include "collectors/gemini/AntigravitySwitcher.hpp"
#include "collectors/gemini/AntigravityPoller.hpp"
#include "collectors/resets/ResetTracker.hpp"
#include "core/QuotaPreferences.hpp"
#include "core/timezone_reset.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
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
    mutable uint32_t expectedPid{0};
    mutable QList<AntigravitySurface> reopened;

    bool read(const QString &key, QByteArray &data) const override
    {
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
};

QTEST_GUILESS_MAIN(SwitcherTests)

#include "SwitcherTests.moc"
