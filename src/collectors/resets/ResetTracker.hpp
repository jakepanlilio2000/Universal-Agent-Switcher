#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <array>
#include <optional>

class QNetworkReply;
class QuotaStore;

namespace ResetTrackers {
inline const QString settingsKey = QStringLiteral("reset_trackers");

enum class Provider { Claude, Antigravity, Codex };

struct Source {
    Provider provider;
    QString id;
    QString label;
    QUrl website;
    QUrl endpoint;
};

inline const std::array sources{
    Source{Provider::Claude, QStringLiteral("claude"), QStringLiteral("Claude Code"),
           QUrl(QStringLiteral("https://claude-resets.com/")),
           QUrl(QStringLiteral("https://claude-resets.com/data/summary.json"))},
    Source{Provider::Antigravity, QStringLiteral("gemini"), QStringLiteral("Antigravity"),
           QUrl(QStringLiteral("https://antigravityreset.app/")),
           QUrl(QStringLiteral("https://antigravityreset.app/api/resets?locale=en"))},
    Source{Provider::Codex, QStringLiteral("codex"), QStringLiteral("Codex"),
           QUrl(QStringLiteral("https://codex-resets.com/")),
           QUrl(QStringLiteral("https://codex-resets.com/api/v1/status"))}
};

struct Preference {
    bool enabled{false};
    QString customUrl;

    bool operator==(const Preference &) const = default;
};

using Preferences = std::array<Preference, sources.size()>;

Preferences load(const QuotaStore &store);
QString serialize(const Preferences &preferences);
QUrl parseEndpoint(const QString &text);

struct Announcement {
    QDateTime lastReset;
    QDateTime scheduledReset;
    QDateTime redeemBy;
    bool banked{false};
};

struct Status {
    Announcement announcement;
    QString error;
    bool loading{false};
};

QString formatAge(const QDateTime &reset, const QDateTime &now);
}

class ResetTracker : public QObject {
    Q_OBJECT

public:
    explicit ResetTracker(QObject *parent = nullptr);
    ~ResetTracker() override;

    void configure(const ResetTrackers::Preferences &preferences, int refreshSeconds);
    void refresh();
    const ResetTrackers::Preference &preference(size_t index) const;
    const ResetTrackers::Status &status(size_t index) const;

signals:
    void updated();
    void antigravityResetAnnounced(const QDateTime &resetAt);

private:
    struct Feed {
        QUrl url;
        QPointer<QObject> request;
        QElapsedTimer lastRequest;
        ResetTrackers::Status status;
    };

    void finishRequest(size_t index, QObject *request, bool custom, const std::optional<QByteArray> &response);
    void startRequest(size_t index, bool custom);

    ResetTrackers::Preferences m_preferences;
    std::array<Feed, ResetTrackers::sources.size()> m_feeds;
    QDateTime m_lastAntigravityRefresh;
    QNetworkAccessManager m_network;
    QTimer m_timer;
};
