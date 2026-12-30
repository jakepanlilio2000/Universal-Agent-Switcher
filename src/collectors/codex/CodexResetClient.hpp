#pragma once

#include <QElapsedTimer>
#include <QProcess>
#include <QTimer>
#include <memory>

class QuotaStore;

class CodexResetClient : public QObject {
    Q_OBJECT

public:
    explicit CodexResetClient(std::shared_ptr<QuotaStore> store);
    ~CodexResetClient() override;

    bool check();
    void cancel();

signals:
    void completed(bool redeemed);

private:
    void send(const QString &method, int id, const QJsonObject &params);
    void readReplies();

    std::shared_ptr<QuotaStore> m_store;
    QProcess m_process;
    QTimer m_timeoutTimer;
    QElapsedTimer m_lastCheck;
    QString m_accountId;
    QString m_profileKey;
    QString m_userId;
    QString m_email;
    int m_expectedReply{0};
    bool m_redeemed{false};
};
