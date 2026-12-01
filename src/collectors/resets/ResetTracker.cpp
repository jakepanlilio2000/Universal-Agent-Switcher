#include "collectors/resets/ResetTracker.hpp"
#include "core/QuotaStore.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSslSocket>
#include <QStandardPaths>
#include <algorithm>

namespace {
constexpr int minimumRefreshSeconds = 60;
constexpr int maxResponseBytes = 512 * 1024;
constexpr int secondsPerHour = 60 * 60;
constexpr int secondsPerDay = 24 * secondsPerHour;

void cancelRequest(QObject *request)
{
    if (auto *reply = qobject_cast<QNetworkReply *>(request)) {
        reply->abort();
    } else if (auto *process = qobject_cast<QProcess *>(request)) {
        process->kill();
    }
}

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

QString formatAge(const QDateTime &reset, const QDateTime &now)
{
    if (!reset.isValid() || !now.isValid() || reset > now) {
        return {};
    }
    const auto seconds = reset.secsTo(now);
    if (seconds < 60) {
        return QStringLiteral("Just now");
    }
    if (seconds < secondsPerHour) {
        const auto minutes = seconds / 60;
        return (minutes == 1 ? QStringLiteral("%1 minute ago") : QStringLiteral("%1 minutes ago")).arg(minutes);
    }
    if (seconds < secondsPerDay) {
        const auto hours = seconds / secondsPerHour;
        return (hours == 1 ? QStringLiteral("%1 hour ago") : QStringLiteral("%1 hours ago")).arg(hours);
    }
    const auto date = reset.toUTC().date();
    const auto today = now.toUTC().date();
    int months = (today.year() - date.year()) * 12 + today.month() - date.month();
    if (reset.toUTC().addMonths(months) > now) {
        --months;
    }
    if (months > 0) {
        return (months == 1 ? QStringLiteral("%1 month ago") : QStringLiteral("%1 months ago")).arg(months);
    }
    const auto days = seconds / secondsPerDay;
    const auto weeks = days / 7;
    if (weeks > 0) {
        return (weeks == 1 ? QStringLiteral("%1 week ago") : QStringLiteral("%1 weeks ago")).arg(weeks);
    }
    return (days == 1 ? QStringLiteral("%1 day ago") : QStringLiteral("%1 days ago")).arg(days);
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
            cancelRequest(feed.request);
            if (auto *process = qobject_cast<QProcess *>(feed.request.data())) {
                process->waitForFinished(1000);
            }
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
        cancelRequest(previousRequest);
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
        feed.lastRequest.start();
        feed.status.loading = true;
        started = true;
        startRequest(i, !m_preferences[i].customUrl.isEmpty());
    }
    if (started) {
        emit updated();
    }
}

void ResetTracker::startRequest(size_t index, bool custom)
{
    auto &feed = m_feeds[index];
#ifdef Q_OS_LINUX
    if (feed.url.scheme() == QStringLiteral("https") && !QSslSocket::supportsSsl()) {
        // Portable Qt builds can fail to initialize the host's OpenSSL backend.
        const auto curl = QStandardPaths::findExecutable(QStringLiteral("curl"));
        if (curl.isEmpty()) {
            feed.status.loading = false;
            feed.status.error = QStringLiteral("HTTPS requires curl when Qt TLS is unavailable");
            return;
        }
        auto *process = new QProcess(this);
        feed.request = process;
        connect(process, &QProcess::readyReadStandardOutput, process, [process]() {
            if (process->bytesAvailable() > maxResponseBytes) {
                process->kill();
            }
        });
        connect(process, &QProcess::errorOccurred, this, [this, index, custom, process](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                finishRequest(index, process, custom, std::nullopt);
            }
        });
        connect(process, &QProcess::finished, this, [this, index, custom, process](int exitCode, QProcess::ExitStatus status) {
            std::optional<QByteArray> response;
            if (exitCode == 0 && status == QProcess::NormalExit && process->bytesAvailable() <= maxResponseBytes) {
                response = process->readAllStandardOutput();
            }
            finishRequest(index, process, custom, response);
        });
        process->start(curl, {
            QStringLiteral("--disable"), QStringLiteral("--silent"), QStringLiteral("--fail"), QStringLiteral("--globoff"),
            QStringLiteral("--location"), QStringLiteral("--max-redirs"), QStringLiteral("5"),
            QStringLiteral("--proto"), QStringLiteral("=https"), QStringLiteral("--proto-redir"), QStringLiteral("=https"),
            QStringLiteral("--max-time"), QStringLiteral("15"), QStringLiteral("--max-filesize"), QString::number(maxResponseBytes),
            QStringLiteral("--user-agent"), QStringLiteral("Universal-Agent-Switcher"),
            QStringLiteral("--header"), QStringLiteral("Accept: application/json"),
            QStringLiteral("--url"), feed.url.toString(QUrl::FullyEncoded)});
        return;
    }
#endif
    QNetworkRequest request(feed.url);
    request.setRawHeader("Accept", "application/json");
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Universal-Agent-Switcher"));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    auto *reply = m_network.get(request);
    feed.request = reply;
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
    connect(reply, &QNetworkReply::finished, this, [this, index, custom, reply]() {
        std::optional<QByteArray> response;
        if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() <= maxResponseBytes) {
            response = reply->readAll();
        }
        finishRequest(index, reply, custom, response);
    });
}

void ResetTracker::finishRequest(size_t index, QObject *request, bool custom, const std::optional<QByteArray> &response)
{
    request->deleteLater();
    auto &current = m_feeds[index];
    if (current.request != request) {
        return;
    }
    current.request.clear();
    auto &status = current.status;
    status.loading = false;
    if (response) {
        const auto provider = ResetTrackers::sources[index].provider;
        const auto result = readAnnouncement(provider, custom, *response);
        if (result.lastReset.isValid() || result.scheduledReset.isValid()) {
            status.announcement = result;
            status.error.clear();
            if (provider == ResetTrackers::Provider::Antigravity && !result.banked && result.lastReset.isValid()) {
                const auto now = QDateTime::currentDateTimeUtc();
                if (result.lastReset <= now && result.lastReset.secsTo(now) < secondsPerDay
                    && (!m_lastAntigravityRefresh.isValid() || result.lastReset > m_lastAntigravityRefresh)) {
                    m_lastAntigravityRefresh = result.lastReset;
                    emit antigravityResetAnnounced(result.lastReset);
                }
            }
        } else {
            status.error = QStringLiteral("No valid reset dates in the API response");
        }
    } else {
        status.error = QStringLiteral("Tracker unavailable");
    }
    emit updated();
}

const ResetTrackers::Status &ResetTracker::status(size_t index) const
{
    return m_feeds[index].status;
}

const ResetTrackers::Preference &ResetTracker::preference(size_t index) const
{
    return m_preferences[index];
}
