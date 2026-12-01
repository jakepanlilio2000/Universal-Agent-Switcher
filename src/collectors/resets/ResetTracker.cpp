#include "collectors/resets/ResetTracker.hpp"
#include "core/QuotaStore.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <algorithm>

namespace {
constexpr int minimumRefreshSeconds = 60;
constexpr int maxResponseBytes = 512 * 1024;

QDateTime timestamp(const QJsonValue &value)
{
    const auto date = QDateTime::fromString(value.toString(), Qt::ISODate);
    return date.timeSpec() == Qt::LocalTime ? QDateTime{} : date;
}

ResetTrackers::Announcement readAnnouncement(ResetTrackers::Provider provider, bool custom, const QByteArray &body)
{
    using ResetTrackers::Provider;
    const auto root = QJsonDocument::fromJson(body).object();
    if (custom) {
        auto redeemBy = timestamp(root.value(QStringLiteral("usableUntil")));
        if (!redeemBy.isValid()) {
            redeemBy = timestamp(root.value(QStringLiteral("lastResetUsableUntil")));
        }
        const auto resetType = root.value(QStringLiteral("resetType")).toString(
            root.value(QStringLiteral("lastResetType")).toString());
        const ResetTrackers::Announcement result{timestamp(root.value(QStringLiteral("lastResetAt"))),
                                                 timestamp(root.value(QStringLiteral("nextResetAt"))),
                                                 redeemBy, resetType == QStringLiteral("banked")};
        if (result.lastReset.isValid() || result.scheduledReset.isValid()) {
            return result;
        }
    }
    switch (provider) {
    case Provider::Claude:
        return {timestamp(root.value(QStringLiteral("lastResetAt"))), {},
                timestamp(root.value(QStringLiteral("lastResetUsableUntil"))),
                root.value(QStringLiteral("lastResetType")).toString() == QStringLiteral("banked")};
    case Provider::Antigravity:
        return {timestamp(root.value(QStringLiteral("stats")).toObject().value(QStringLiteral("last_reset_at"))), {}, {}, false};
    case Provider::Codex: {
        const auto data = root.value(QStringLiteral("data")).toObject();
        const auto latest = data.value(QStringLiteral("latest_reset")).toObject();
        const auto scheduled = data.value(QStringLiteral("scheduled_reset")).toObject();
        return {timestamp(latest.value(QStringLiteral("announced_at"))),
                timestamp(scheduled.value(QStringLiteral("scheduled_for"))), {},
                latest.value(QStringLiteral("reset_type")).toString() == QStringLiteral("banked")};
    }
    }
    return {};
}
}

namespace ResetTrackers {
Preferences load(const QuotaStore &store)
{
    QString raw;
    store.get_setting(settingsKey, raw);
    const auto stored = QJsonDocument::fromJson(raw.toUtf8()).object();
    Preferences preferences;
    for (size_t i = 0; i < sources.size(); ++i) {
        const auto source = stored.value(sources[i].id).toObject();
        preferences[i] = {source.value(QStringLiteral("enabled")).toBool(),
                          source.value(QStringLiteral("url")).toString()};
    }
    return preferences;
}

QString serialize(const Preferences &preferences)
{
    QJsonObject stored;
    for (size_t i = 0; i < sources.size(); ++i) {
        stored.insert(sources[i].id, QJsonObject{{QStringLiteral("enabled"), preferences[i].enabled},
                                                {QStringLiteral("url"), preferences[i].customUrl}});
    }
    return QString::fromUtf8(QJsonDocument(stored).toJson(QJsonDocument::Compact));
}

QUrl parseEndpoint(const QString &text)
{
    const QUrl url(text.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || url.hasFragment() || !url.userInfo().isEmpty()
        || (url.scheme() != QStringLiteral("https") && url.scheme() != QStringLiteral("http"))) {
        return {};
    }
    return url;
}
}

ResetTracker::ResetTracker(QObject *parent)
    : QObject(parent)
{
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &ResetTracker::refresh);
}

ResetTracker::~ResetTracker()
{
    for (const auto &feed : m_feeds) {
        if (feed.request) {
            feed.request->disconnect(this);
        }
    }
}

void ResetTracker::configure(const ResetTrackers::Preferences &preferences, int refreshSeconds)
{
    const bool changed = m_preferences != preferences;
    for (size_t i = 0; i < m_feeds.size(); ++i) {
        if (m_preferences[i] == preferences[i]) {
            continue;
        }
        auto &feed = m_feeds[i];
        const auto previousRequest = feed.request;
        feed = {};
        if (previousRequest) {
            previousRequest->abort();
        }
        const auto &preference = preferences[i];
        if (preference.enabled) {
            feed.url = preference.customUrl.isEmpty() ? ResetTrackers::sources[i].endpoint
                                                        : ResetTrackers::parseEndpoint(preference.customUrl);
            if (feed.url.isEmpty()) {
                feed.status.error = QStringLiteral("Invalid API URL");
            }
        }
    }
    m_preferences = preferences;
    const auto interval = std::max(minimumRefreshSeconds, refreshSeconds) * 1000;
    if (std::any_of(m_feeds.begin(), m_feeds.end(), [](const Feed &feed) { return !feed.url.isEmpty(); })) {
        if (!m_timer.isActive() || m_timer.interval() != interval) {
            m_timer.start(interval);
        }
        refresh();
    } else {
        m_timer.stop();
    }
    if (changed) {
        emit updated();
    }
}

void ResetTracker::refresh()
{
    bool started = false;
    for (size_t i = 0; i < m_feeds.size(); ++i) {
        auto &feed = m_feeds[i];
        if (feed.url.isEmpty() || feed.request
            || (feed.lastRequest.isValid() && feed.lastRequest.elapsed() < minimumRefreshSeconds * 1000)) {
            continue;
        }
        const bool custom = !m_preferences[i].customUrl.isEmpty();
        QNetworkRequest request(feed.url);
        request.setRawHeader("Accept", "application/json");
        request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Universal-Agent-Switcher"));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
        auto *reply = m_network.get(request);
        feed.request = reply;
        feed.lastRequest.start();
        feed.status.loading = true;
        started = true;
        reply->setReadBufferSize(maxResponseBytes + 1);
        connect(reply, &QNetworkReply::readyRead, reply, [reply]() {
            if (reply->bytesAvailable() > maxResponseBytes) {
                reply->abort();
            }
        });
        QTimer::singleShot(15000, reply, [reply]() {
            if (reply->isRunning()) {
                reply->abort();
            }
        });
        connect(reply, &QNetworkReply::finished, this, [this, i, custom, reply]() {
            reply->deleteLater();
            auto &current = m_feeds[i];
            if (current.request != reply) {
                return;
            }
            current.request.clear();
            auto &status = current.status;
            status.loading = false;
            if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() <= maxResponseBytes) {
                const auto result = readAnnouncement(ResetTrackers::sources[i].provider, custom, reply->readAll());
                if (result.lastReset.isValid() || result.scheduledReset.isValid()) {
                    status.announcement = result;
                    status.error.clear();
                    emit updated();
                    return;
                }
                status.error = QStringLiteral("No valid reset dates in the API response");
            } else {
                status.error = QStringLiteral("Tracker unavailable");
            }
            emit updated();
        });
    }
    if (started) {
        emit updated();
    }
}

const ResetTrackers::Status &ResetTracker::status(size_t index) const
{
    return m_feeds[index].status;
}

const ResetTrackers::Preference &ResetTracker::preference(size_t index) const
{
    return m_preferences[index];
}
