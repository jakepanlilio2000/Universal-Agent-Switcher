#pragma once

#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QByteArray>
#include <QMap>
#include <QString>
#include <vector>
#include <optional>
#include <cstdint>
#include <memory>
#include "core/QuotaStore.hpp"

struct OtlpTelemetryEvent {
    QString accountEmail;
    QString geminiCliHome;
    QString model;
    int promptTokens{0};
    int outputTokens{0};
    bool hitQuotaWall{false};
    int64_t recordedAtEpoch{0};
};

class OtlpTelemetryParser {
public:
    static std::vector<OtlpTelemetryEvent> parseMetricsPayload(const QByteArray &jsonBytes);
    static std::vector<OtlpTelemetryEvent> parseLogsPayload(const QByteArray &jsonBytes);
    static std::vector<OtlpTelemetryEvent> parseJsonPayload(const QString &path, const QByteArray &jsonBytes);
};

class ProfileSelector {
public:
    static std::optional<ProfileSnapshot> selectOptimalProfile(const std::vector<ProfileSnapshot> &snapshots);
    static QString formatStatusTable(const std::vector<ProfileSnapshot> &snapshots, int64_t nextResetEpoch);
};

class CliTelemetryServer : public QObject {
    Q_OBJECT

public:
    explicit CliTelemetryServer(std::shared_ptr<QuotaStore> store, uint16_t port = 4318, QObject *parent = nullptr);
    ~CliTelemetryServer() override;

    bool start();
    void stop();
    bool isListening() const;
    uint16_t serverPort() const;

signals:
    void usageUpdated();

private slots:
    void handleNewConnection();
    void handleSocketReadyRead();
    void handleSocketDisconnected();

private:
    void processHttpRequest(QTcpSocket *socket, const QByteArray &requestData);
    static QString resolveEmailForEvent(const OtlpTelemetryEvent &event, const QString &profile,
                                        const std::vector<ProfileSnapshot> &snapshots);

    std::shared_ptr<QuotaStore> m_store;
    uint16_t m_port{4318};
    QTcpServer m_server;
    bool m_isListening{false};
    QMap<QTcpSocket*, QByteArray> m_buffers;
};
