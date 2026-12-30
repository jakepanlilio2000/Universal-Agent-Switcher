#pragma once

#include "core/IdeLauncher.hpp"
#include "collectors/gemini/OAuthCredentialReader.hpp"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <memory>
#include <optional>

struct LiveAccountSession;
struct QuotaPreferences;

struct AntigravityLogin {
    QString user;
    QString cliFile;

    static AntigravityLogin detect(const QString &cliDirectory, const QString &overrideValue);
};

// Only the empty key identifies Antigravity's active session. All other keys
// belong to this app. A missing entry is a successful read with empty data.
class AntigravityBackend {
public:
    virtual ~AntigravityBackend() = default;
    void beginSession();
    AntigravityLogin login() const;
    virtual bool read(const QString &key, QByteArray &data) const;
    virtual bool write(const QString &key, const QByteArray &data) const;
    std::optional<ExtractedOAuthCredentials> savedCredentials(const ProfileSnapshot &profile) const;
    virtual QString cliDirectory() const;
    virtual bool prepare(AntigravitySurface target, uint32_t expectedHostPid,
                         QList<AntigravitySurface> &closed, QString &error) const;
    virtual void reopen(AntigravitySurface surface) const;
    virtual OAuthRefreshResult refreshToken(const QString &refreshToken,
                                            const QString &clientId = {},
                                            const QString &clientSecret = {}) const;
    virtual bool recoverCorruptState() const;
    static QByteArray decodeCredentialPayload(const QByteArray &raw);

private:
    std::optional<AntigravityLogin> m_login;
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
    void switchAccount(const QString &email, AntigravitySurface surface, const QString &liveEmailHint = {});
    static bool removeProfile(QuotaStore &store, const QString &email,
                              const AntigravityBackend &backend = AntigravityBackend());
    static QByteArray updateSessionTokenJson(const QByteArray &originalBytes,
                                             const QString &newAccessToken,
                                             int64_t newExpiresAtEpoch,
                                             const QString &newRefreshToken = {});
    static bool syncActiveCredentialToSaved(QuotaStore &store,
                                            const AntigravityBackend &backend = AntigravityBackend(),
                                            const QString &liveEmailHint = {});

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
                    const QString &expectedEmail = {}, uint32_t expectedHostPid = 0,
                    const QString &liveEmailHint = {});
    void start(std::function<Result()> operation);

    QuotaStore &m_store;
    std::unique_ptr<AntigravityBackend> m_backend;
    QFutureWatcher<Result> m_watcher;
    QElapsedTimer m_lastSwitch;
    QString m_lastAutomaticSource;
    bool m_busy{false};
};
