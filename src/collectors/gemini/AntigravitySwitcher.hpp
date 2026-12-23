#pragma once

#include "core/IdeLauncher.hpp"
#include "collectors/gemini/OAuthCredentialReader.hpp"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <memory>

struct LiveAccountSession;
struct QuotaPreferences;

// Only the empty key identifies Antigravity's active session. All other keys
// belong to this app. A missing entry is a successful read with empty data.
class AntigravityBackend {
public:
    virtual ~AntigravityBackend() = default;
    virtual bool read(const QString &key, QByteArray &data) const;
    virtual bool write(const QString &key, const QByteArray &data) const;
    std::optional<ExtractedOAuthCredentials> savedCredentials(const ProfileSnapshot &profile) const;
    virtual QString cliDirectory() const;
    virtual bool prepare(AntigravitySurface target, uint32_t expectedHostPid,
                         QList<AntigravitySurface> &closed, QString &error) const;
    virtual void reopen(AntigravitySurface surface) const;
};

class AntigravitySwitcher : public QObject {
    Q_OBJECT

public:
    explicit AntigravitySwitcher(QuotaStore &store,
        std::unique_ptr<AntigravityBackend> backend = std::make_unique<AntigravityBackend>());
    ~AntigravitySwitcher() override;
    bool busy() const;
    void saveCurrent(const QString &email);
    bool maybeAutoSwitch(const QHash<QString, LiveAccountSession> &sessions, const QuotaPreferences &preferences);
    void switchAccount(const QString &email, AntigravitySurface surface);
    static bool removeProfile(QuotaStore &store, const QString &email,
                              const AntigravityBackend &backend = AntigravityBackend());

signals:
    void saved(const QString &email);
    void switched(const QString &email, AntigravitySurface surface);
    void failed(const QString &message);

private:
    struct Result {
        QString email;
        QString error;
        std::optional<AntigravitySurface> surface;
    };
    Result saveSignIn(const QString &email);
    Result activate(const QStringList &emails, AntigravitySurface surface,
                    const QString &expectedEmail = {}, uint32_t expectedHostPid = 0);
    void start(std::function<Result()> operation);

    QuotaStore &m_store;
    std::unique_ptr<AntigravityBackend> m_backend;
    QFutureWatcher<Result> m_watcher;
    QElapsedTimer m_lastSwitch;
    QString m_lastAutomaticSource;
    bool m_busy{false};
};
