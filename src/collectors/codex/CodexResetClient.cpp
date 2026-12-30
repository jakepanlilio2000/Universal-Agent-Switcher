#include "collectors/codex/CodexResetClient.hpp"
#include "collectors/codex/CodexUsageClient.hpp"
#include "core/IdeLauncher.hpp"
#include "core/QuotaPreferences.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QUuid>
#include <algorithm>

namespace {
constexpr int checkIntervalMs = 5 * 60 * 1000;
constexpr qsizetype maxReplyBytes = 1024 * 1024;

bool spentWindow(const QJsonObject &window, int duration, qint64 now)
{
    return window.value(QStringLiteral("windowDurationMins")).toInt() == duration
        && window.value(QStringLiteral("usedPercent")).toDouble() >= 100
        && window.value(QStringLiteral("resetsAt")).toInteger() > now;
}

QString eligibleCredit(const QJsonObject &result, const QString &accountId, const QDateTime &now, const QString &previous)
{
    if (result.value(QStringLiteral("accountId")).toString() != accountId) {
        return {};
    }
    auto bucket = result.value(QStringLiteral("rateLimitsByLimitId")).toObject().value(QStringLiteral("codex")).toObject();
    if (bucket.isEmpty()) {
        bucket = result.value(QStringLiteral("rateLimits")).toObject();
    }
    const auto plan = bucket.value(QStringLiteral("planType")).toString();
    // OpenAI lists Plus and Business Standard as covering both windows.
    if (bucket.value(QStringLiteral("limitId")).toString() != QStringLiteral("codex")
        || (plan != QStringLiteral("plus") && plan != QStringLiteral("team") && plan != QStringLiteral("business"))) {
        return {};
    }
    const auto primary = bucket.value(QStringLiteral("primary")).toObject();
    const auto secondary = bucket.value(QStringLiteral("secondary")).toObject();
    const auto epoch = now.toSecsSinceEpoch();
    if (!(spentWindow(primary, 300, epoch) && spentWindow(secondary, 10080, epoch))
        && !(spentWindow(secondary, 300, epoch) && spentWindow(primary, 10080, epoch))) {
        return {};
    }
    const auto summary = result.value(QStringLiteral("rateLimitResetCredits")).toObject();
    if (summary.value(QStringLiteral("availableCount")).toInteger() <= 0) {
        return {};
    }
    const auto credits = summary.value(QStringLiteral("credits")).toArray();
    for (const auto &value : credits) {
        const auto credit = value.toObject();
        const auto id = credit.value(QStringLiteral("id")).toString();
        const auto granted = credit.value(QStringLiteral("grantedAt")).toInteger();
        const auto expires = credit.value(QStringLiteral("expiresAt"));
        if (!id.trimmed().isEmpty() && (previous.isEmpty() || id == previous)
            && credit.value(QStringLiteral("status")).toString() == QStringLiteral("available")
            && credit.value(QStringLiteral("resetType")).toString() == QStringLiteral("codexRateLimits")
            && granted > 0 && granted <= epoch
            && QDateTime::fromSecsSinceEpoch(granted).date() == now.date()
            && (expires.isNull() || expires.toInteger() > epoch)) {
            return id;
        }
    }
    return {};
}
}

CodexResetClient::CodexResetClient(std::shared_ptr<QuotaStore> store)
    : m_store(std::move(store))
{
    m_process.setStandardErrorFile(QProcess::nullDevice());
    m_timeoutTimer.setSingleShot(true);
    connect(&m_timeoutTimer, &QTimer::timeout, this, &CodexResetClient::cancel);
    connect(&m_process, &QProcess::started, this, [this] {
        send(QStringLiteral("initialize"), 1, {{QStringLiteral("clientInfo"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("universal_agent_switcher")},
            {QStringLiteral("version"), QStringLiteral("1")}
        }}});
    });
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &CodexResetClient::readReplies);
    connect(&m_process, &QProcess::finished, this, [this] {
        m_timeoutTimer.stop();
        emit completed(m_redeemed);
    });
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_timeoutTimer.stop();
            emit completed(false);
        }
    });
}

CodexResetClient::~CodexResetClient()
{
    m_process.blockSignals(true);
    cancel();
    if (m_process.state() != QProcess::NotRunning) {
        m_process.waitForFinished(1000);
    }
}

bool CodexResetClient::check()
{
    if (m_process.state() != QProcess::NotRunning) {
        return true;
    }
    if (m_lastCheck.isValid() && m_lastCheck.elapsed() < checkIntervalMs) {
        return false;
    }
    const auto auth = CodexUsageClient::readActiveAuth();
    if (!auth.valid || auth.accountId.isEmpty()) {
        return false;
    }
    const auto profileKey = CodexParser::profileKey(auth);
    const auto profiles = m_store->load_snapshots();
    const bool spent = std::any_of(profiles.begin(), profiles.end(), [&profileKey](const ProfileSnapshot &profile) {
        const auto &shortWindow = profile.primaryFiveHour();
        const auto &weekly = profile.primaryWeekly();
        return profile.isCodex() && profile.accountEmail.compare(profileKey, Qt::CaseInsensitive) == 0
            && shortWindow.hasData && shortWindow.remainingFraction <= 0
            && weekly.hasData && weekly.remainingFraction <= 0;
    });
    if (!spent) {
        return false;
    }
    m_lastCheck.start();
    const auto executable = IdeLauncher::findCodexCliExecutable();
    if (executable.isEmpty()) {
        return false;
    }
    m_accountId = auth.accountId;
    m_profileKey = profileKey;
    m_userId = auth.userId;
    m_email = auth.email;
    m_expectedReply = 1;
    m_redeemed = false;
    m_process.setWorkingDirectory(auth.profileDir);
    m_process.start(executable, {QStringLiteral("app-server")});
    m_timeoutTimer.start(25000);
    return true;
}

void CodexResetClient::cancel()
{
    m_timeoutTimer.stop();
    m_expectedReply = 0;
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
    }
}

void CodexResetClient::send(const QString &method, int id, const QJsonObject &params)
{
    QJsonObject request{{QStringLiteral("method"), method}, {QStringLiteral("params"), params}};
    if (id) {
        request.insert(QStringLiteral("id"), id);
    }
    m_process.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
}

void CodexResetClient::readReplies()
{
    while (m_expectedReply && m_process.canReadLine()) {
        const auto line = m_process.readLine(maxReplyBytes);
        if (!line.endsWith('\n')) {
            cancel();
            return;
        }
        const auto reply = QJsonDocument::fromJson(line).object();
        if (reply.value(QStringLiteral("id")).toInt() != m_expectedReply || reply.contains(QStringLiteral("method"))) {
            continue;
        }
        const auto result = reply.value(QStringLiteral("result")).toObject();
        if (reply.contains(QStringLiteral("error")) || !reply.value(QStringLiteral("result")).isObject()) {
            cancel();
            return;
        }
        switch (m_expectedReply) {
        case 1:
            send(QStringLiteral("initialized"), 0, {});
            if (!m_userId.isEmpty() || !m_email.isEmpty()) {
                m_expectedReply = 5;
                send(QStringLiteral("account/read"), 5, {{QStringLiteral("refreshToken"), false}});
                break;
            }
            m_expectedReply = 2;
            send(QStringLiteral("account/rateLimits/read"), 2, {});
            break;
        case 5: {
            const auto account = result.value(QStringLiteral("account")).toObject();
            const auto userId = account.value(QStringLiteral("userId")).toString();
            const auto email = account.value(QStringLiteral("email")).toString();
            const bool sameMember = !userId.isEmpty() && !m_userId.isEmpty()
                ? userId == m_userId
                : !m_email.isEmpty() && m_email.compare(email, Qt::CaseInsensitive) == 0;
            if (!sameMember) {
                cancel();
                return;
            }
            m_expectedReply = 2;
            send(QStringLiteral("account/rateLimits/read"), 2, {});
            break;
        }
        case 2: {
            const auto now = QDateTime::currentDateTime();
            const auto date = now.date().toString(Qt::ISODate) + QLatin1Char(':');
            const auto key = QStringLiteral("codex_auto_reset/") + m_profileKey.mid(6);
            QString attempt;
            m_store->get_setting(key, attempt);
            const auto previous = attempt.startsWith(date) ? attempt.mid(date.size()) : QString();
            const auto credit = eligibleCredit(result, m_accountId, now, previous);
            const auto active = CodexUsageClient::readActiveAuth();
            if (credit.isEmpty() || !active.valid || CodexParser::profileKey(active) != m_profileKey
                || !QuotaPreferences::load(*m_store).autoResetCodex || !m_store->set_setting(key, date + credit)) {
                cancel();
                return;
            }
            const auto idempotency = QUuid::createUuidV5(QUuid(QStringLiteral("577b9275-3a8d-4132-a459-f2e93eeb3750")),
                                                       (m_accountId + QLatin1Char('\n') + credit).toUtf8());
            m_expectedReply = 3;
            send(QStringLiteral("account/rateLimitResetCredit/consume"), 3, {
                {QStringLiteral("creditId"), credit},
                {QStringLiteral("idempotencyKey"), idempotency.toString(QUuid::WithoutBraces)}
            });
            break;
        }
        case 3: {
            const auto outcome = result.value(QStringLiteral("outcome")).toString();
            m_redeemed = outcome == QStringLiteral("reset") || outcome == QStringLiteral("alreadyRedeemed");
            if (!m_redeemed) {
                cancel();
                return;
            }
            m_expectedReply = 4;
            send(QStringLiteral("account/rateLimits/read"), 4, {});
            break;
        }
        case 4:
            cancel();
            return;
        }
    }
    if (m_process.bytesAvailable() >= maxReplyBytes) {
        cancel();
    }
}
