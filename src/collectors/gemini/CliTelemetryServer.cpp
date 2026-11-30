#include "collectors/gemini/CliTelemetryServer.hpp"
#include "core/timezone_reset.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QDateTime>
#include <QTextStream>
#include <algorithm>

namespace {

QString extractAttributeString(const QJsonArray &attrs, const QString &key)
{
    for (const auto &val : attrs) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        if (obj.value(QStringLiteral("key")).toString() == key) {
            const QJsonValue valField = obj.value(QStringLiteral("value"));
            if (valField.isObject()) {
                return valField.toObject().value(QStringLiteral("stringValue")).toString();
            }
            if (valField.isString()) {
                return valField.toString();
            }
        }
    }
    return QString();
}

int extractAttributeInt(const QJsonArray &attrs, const QString &key)
{
    for (const auto &val : attrs) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        if (obj.value(QStringLiteral("key")).toString() == key) {
            const QJsonValue valField = obj.value(QStringLiteral("value"));
            if (valField.isObject()) {
                const QJsonObject valObj = valField.toObject();
                if (valObj.contains(QStringLiteral("intValue"))) {
                    return valObj.value(QStringLiteral("intValue")).toInteger();
                }
                if (valObj.contains(QStringLiteral("asInt"))) {
                    return valObj.value(QStringLiteral("asInt")).toInteger();
                }
            }
            if (valField.isDouble()) {
                return valField.toInt();
            }
        }
    }
    return 0;
}

bool extractAttributeBool(const QJsonArray &attrs, const QString &key)
{
    for (const auto &val : attrs) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        if (obj.value(QStringLiteral("key")).toString() == key) {
            const QJsonValue valField = obj.value(QStringLiteral("value"));
            if (valField.isObject()) {
                return valField.toObject().value(QStringLiteral("boolValue")).toBool(false);
            }
            if (valField.isBool()) {
                return valField.toBool();
            }
        }
    }
    return false;
}

}

std::vector<OtlpTelemetryEvent> OtlpTelemetryParser::parseMetricsPayload(const QByteArray &jsonBytes)
{
    std::vector<OtlpTelemetryEvent> events;
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return events;
    }

    const QJsonObject root = doc.object();
    const int64_t nowEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();

    if (root.contains(QStringLiteral("resourceMetrics"))) {
        const QJsonArray rmArray = root.value(QStringLiteral("resourceMetrics")).toArray();
        for (const auto &rmVal : rmArray) {
            if (!rmVal.isObject()) {
                continue;
            }
            const QJsonObject rmObj = rmVal.toObject();
            const QJsonObject resObj = rmObj.value(QStringLiteral("resource")).toObject();
            const QJsonArray resAttrs = resObj.value(QStringLiteral("attributes")).toArray();

            QString home = extractAttributeString(resAttrs, QStringLiteral("gemini.cli.home"));
            if (home.isEmpty()) {
                home = extractAttributeString(resAttrs, QStringLiteral("gemini_cli_home"));
            }
            QString email = extractAttributeString(resAttrs, QStringLiteral("account.email"));
            if (email.isEmpty()) {
                email = extractAttributeString(resAttrs, QStringLiteral("account_email"));
            }

            const QJsonArray smArray = rmObj.value(QStringLiteral("scopeMetrics")).toArray();
            for (const auto &smVal : smArray) {
                if (!smVal.isObject()) {
                    continue;
                }
                const QJsonObject smObj = smVal.toObject();
                const QJsonArray metricsArray = smObj.value(QStringLiteral("metrics")).toArray();

                for (const auto &metricVal : metricsArray) {
                    if (!metricVal.isObject()) {
                        continue;
                    }
                    const QJsonObject metricObj = metricVal.toObject();
                    const QString metricName = metricObj.value(QStringLiteral("name")).toString();

                    QJsonArray dataPoints;
                    if (metricObj.contains(QStringLiteral("sum"))) {
                        dataPoints = metricObj.value(QStringLiteral("sum")).toObject().value(QStringLiteral("dataPoints")).toArray();
                    } else if (metricObj.contains(QStringLiteral("gauge"))) {
                        dataPoints = metricObj.value(QStringLiteral("gauge")).toObject().value(QStringLiteral("dataPoints")).toArray();
                    } else if (metricObj.contains(QStringLiteral("dataPoints"))) {
                        dataPoints = metricObj.value(QStringLiteral("dataPoints")).toArray();
                    }

                    for (const auto &dpVal : dataPoints) {
                        if (!dpVal.isObject()) {
                            continue;
                        }
                        const QJsonObject dpObj = dpVal.toObject();
                        const QJsonArray dpAttrs = dpObj.value(QStringLiteral("attributes")).toArray();

                        QString model = extractAttributeString(dpAttrs, QStringLiteral("model"));
                        if (model.isEmpty()) {
                            model = extractAttributeString(dpAttrs, QStringLiteral("model_name"));
                        }
                        if (model.isEmpty()) {
                            model = QStringLiteral("gemini-2.5-pro");
                        }

                        int promptTokens = extractAttributeInt(dpAttrs, QStringLiteral("prompt_tokens"));
                        int outputTokens = extractAttributeInt(dpAttrs, QStringLiteral("output_tokens"));
                        int statusCode = extractAttributeInt(dpAttrs, QStringLiteral("response_status_code"));

                        if (promptTokens == 0 && outputTokens == 0) {
                            if (metricName.contains(QStringLiteral("token.usage"))) {
                                promptTokens = dpObj.value(QStringLiteral("asInt")).toInt(100);
                            }
                        }

                        bool hitWall = (statusCode == 429) || extractAttributeBool(dpAttrs, QStringLiteral("hit_quota_wall"));

                        events.push_back({email, home, model, promptTokens, outputTokens, hitWall, nowEpoch});
                    }
                }
            }
        }
    }

    if (events.empty() && (root.contains(QStringLiteral("account_email")) || root.contains(QStringLiteral("gemini_cli_home")))) {
        OtlpTelemetryEvent ev;
        ev.accountEmail = root.value(QStringLiteral("account_email")).toString();
        ev.geminiCliHome = root.value(QStringLiteral("gemini_cli_home")).toString();
        ev.model = root.value(QStringLiteral("model")).toString(QStringLiteral("gemini-2.5-pro"));
        ev.promptTokens = root.value(QStringLiteral("prompt_tokens")).toInt(0);
        ev.outputTokens = root.value(QStringLiteral("output_tokens")).toInt(0);
        ev.hitQuotaWall = root.value(QStringLiteral("hit_quota_wall")).toBool(false);
        ev.recordedAtEpoch = nowEpoch;
        events.push_back(std::move(ev));
    }

    return events;
}

std::vector<OtlpTelemetryEvent> OtlpTelemetryParser::parseLogsPayload(const QByteArray &jsonBytes)
{
    std::vector<OtlpTelemetryEvent> events;
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return events;
    }

    const QJsonObject root = doc.object();
    const int64_t nowEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();

    if (root.contains(QStringLiteral("resourceLogs"))) {
        const QJsonArray rlArray = root.value(QStringLiteral("resourceLogs")).toArray();
        for (const auto &rlVal : rlArray) {
            if (!rlVal.isObject()) {
                continue;
            }
            const QJsonObject rlObj = rlVal.toObject();
            const QJsonObject resObj = rlObj.value(QStringLiteral("resource")).toObject();
            const QJsonArray resAttrs = resObj.value(QStringLiteral("attributes")).toArray();

            QString home = extractAttributeString(resAttrs, QStringLiteral("gemini.cli.home"));
            if (home.isEmpty()) {
                home = extractAttributeString(resAttrs, QStringLiteral("gemini_cli_home"));
            }
            QString email = extractAttributeString(resAttrs, QStringLiteral("account.email"));
            if (email.isEmpty()) {
                email = extractAttributeString(resAttrs, QStringLiteral("account_email"));
            }

            const QJsonArray slArray = rlObj.value(QStringLiteral("scopeLogs")).toArray();
            for (const auto &slVal : slArray) {
                if (!slVal.isObject()) {
                    continue;
                }
                const QJsonObject slObj = slVal.toObject();
                const QJsonArray records = slObj.value(QStringLiteral("logRecords")).toArray();

                for (const auto &recVal : records) {
                    if (!recVal.isObject()) {
                        continue;
                    }
                    const QJsonObject recObj = recVal.toObject();
                    const QJsonArray logAttrs = recObj.value(QStringLiteral("attributes")).toArray();

                    QString model = extractAttributeString(logAttrs, QStringLiteral("model"));
                    if (model.isEmpty()) {
                        model = QStringLiteral("gemini-2.5-pro");
                    }

                    QString body;
                    const QJsonValue bodyVal = recObj.value(QStringLiteral("body"));
                    if (bodyVal.isObject()) {
                        body = bodyVal.toObject().value(QStringLiteral("stringValue")).toString();
                    } else if (bodyVal.isString()) {
                        body = bodyVal.toString();
                    }

                    const int statusCode = extractAttributeInt(logAttrs, QStringLiteral("status_code"));
                    bool hitWall = (statusCode == 429) ||
                                   extractAttributeBool(logAttrs, QStringLiteral("hit_quota_wall")) ||
                                   body.contains(QStringLiteral("429")) ||
                                   body.contains(QStringLiteral("quota"), Qt::CaseInsensitive) ||
                                   body.contains(QStringLiteral("rate limit"), Qt::CaseInsensitive);

                    events.push_back({email, home, model, 0, 0, hitWall, nowEpoch});
                }
            }
        }
    }

    if (events.empty() && (root.contains(QStringLiteral("account_email")) || root.contains(QStringLiteral("gemini_cli_home")))) {
        OtlpTelemetryEvent ev;
        ev.accountEmail = root.value(QStringLiteral("account_email")).toString();
        ev.geminiCliHome = root.value(QStringLiteral("gemini_cli_home")).toString();
        ev.model = root.value(QStringLiteral("model")).toString(QStringLiteral("gemini-2.5-pro"));
        ev.promptTokens = 0;
        ev.outputTokens = 0;
        ev.hitQuotaWall = root.value(QStringLiteral("hit_quota_wall")).toBool(false);
        ev.recordedAtEpoch = nowEpoch;
        events.push_back(std::move(ev));
    }

    return events;
}

std::vector<OtlpTelemetryEvent> OtlpTelemetryParser::parseJsonPayload(const QString &path, const QByteArray &jsonBytes)
{
    if (path.contains(QStringLiteral("logs"))) {
        return parseLogsPayload(jsonBytes);
    }
    return parseMetricsPayload(jsonBytes);
}

namespace {

double geminiRemainingFraction(const ProfileSnapshot &snap)
{
    if (snap.geminiFiveHour.hasData && snap.geminiWeekly.hasData) {
        return std::min(snap.geminiFiveHour.remainingFraction, snap.geminiWeekly.remainingFraction);
    }
    if (snap.geminiFiveHour.hasData) {
        return snap.geminiFiveHour.remainingFraction;
    }
    if (snap.geminiWeekly.hasData) {
        return snap.geminiWeekly.remainingFraction;
    }
    if (snap.claudeFiveHour.hasData || snap.claudeWeekly.hasData) {
        return 1.0;
    }
    return snap.lowestRemainingFraction;
}

bool isGeminiPoolExhausted(const ProfileSnapshot &snap)
{
    if (snap.geminiFiveHour.hasData && snap.geminiFiveHour.remainingFraction <= 0.0) {
        return true;
    }
    if (snap.geminiWeekly.hasData && snap.geminiWeekly.remainingFraction <= 0.0) {
        return true;
    }
    return false;
}

QString formatWindowCell(const QuotaWindowSnapshot &fiveHour, const QuotaWindowSnapshot &weekly)
{
    const QString fiveStr = fiveHour.hasData
        ? QStringLiteral("%1%").arg(std::clamp(static_cast<int>(fiveHour.remainingFraction * 100.0), 0, 100))
        : QStringLiteral("--");
    const QString weekStr = weekly.hasData
        ? QStringLiteral("%1%").arg(std::clamp(static_cast<int>(weekly.remainingFraction * 100.0), 0, 100))
        : QStringLiteral("--");
    return QStringLiteral("%1 / %2").arg(fiveStr, weekStr);
}

QString displayTierName(const ProfileSnapshot &snap)
{
    const QString tier = snap.effectiveTier();
    if (tier == QStringLiteral("ultra")) {
        return QStringLiteral("Ultra");
    }
    if (tier == QStringLiteral("team")) {
        return QStringLiteral("Team");
    }
    if (tier == QStringLiteral("enterprise")) {
        return QStringLiteral("Ent");
    }
    if (tier == QStringLiteral("business")) {
        return QStringLiteral("Biz");
    }
    if (tier == QStringLiteral("k12")) {
        return QStringLiteral("K12");
    }
    if (tier == QStringLiteral("edu")) {
        return QStringLiteral("Edu");
    }
    if (tier == QStringLiteral("plus")) {
        return QStringLiteral("Plus");
    }
    if (tier == QStringLiteral("pro")) {
        return QStringLiteral("Pro");
    }
    if (tier == QStringLiteral("free")) {
        return QStringLiteral("Free");
    }
    return QStringLiteral("Auto");
}

}

std::optional<ProfileSnapshot> ProfileSelector::selectOptimalProfile(const std::vector<ProfileSnapshot> &snapshots)
{
    std::vector<ProfileSnapshot> eligible;
    for (const auto &snap : snapshots) {
        if (!snap.isCodex() &&
            !snap.hitQuotaWallToday &&
            snap.todayCliRequests < snap.cliDailyCap &&
            !isGeminiPoolExhausted(snap)) {
            eligible.push_back(snap);
        }
    }

    if (eligible.empty()) {
        return std::nullopt;
    }

    auto bestIt = std::max_element(eligible.begin(), eligible.end(), [](const ProfileSnapshot &a, const ProfileSnapshot &b) {
        const int headroomA = a.cliDailyCap - a.todayCliRequests;
        const int headroomB = b.cliDailyCap - b.todayCliRequests;
        if (headroomA != headroomB) {
            return headroomA < headroomB;
        }
        return geminiRemainingFraction(a) < geminiRemainingFraction(b);
    });

    return *bestIt;
}

QString ProfileSelector::formatStatusTable(const std::vector<ProfileSnapshot> &snapshots, int64_t nextResetEpoch)
{
    QString output;
    QTextStream stream(&output);

    const int64_t nowSec = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    const int64_t secondsLeft = (nextResetEpoch > nowSec) ? (nextResetEpoch - nowSec) : 0;
    const QString resetFormatted = TimezoneReset::formatRemainingTime(secondsLeft);

    stream << QStringLiteral("Gemini Account Pool Status\n");
    stream << QStringLiteral("-------------------------------------------------------------------------------------------------------------------\n");
    stream << QStringLiteral("Account              Plan     Email                        Quota (5h/Wk)     Details             CLI Left      Status\n");
    stream << QStringLiteral("-------------------------------------------------------------------------------------------------------------------\n");

    for (const auto &snap : snapshots) {
        const QString planStr = displayTierName(snap);
        const QString shortLbl = (snap.label.length() > 19) ? (snap.label.left(17) + QStringLiteral("..")) : snap.label;
        const QString shortMail = (snap.visibleEmail().length() > 27) ? (snap.visibleEmail().left(25) + QStringLiteral("..")) : snap.visibleEmail();
        if (snap.isCodex()) {
            const QString codexStr = formatWindowCell(snap.primaryFiveHour(), snap.primaryWeekly());
            QString statusStr = QStringLiteral("Available");
            if (snap.lowestRemainingFraction <= 0.0 && snap.agHasData) {
                statusStr = QStringLiteral("Cooldown");
            } else if (!snap.agHasData && snap.syncState == QStringLiteral("sign_in_required")) {
                statusStr = QStringLiteral("Sign In");
            }
            const QString wsTag = (snap.accountStructure == QStringLiteral("workspace"))
                ? QStringLiteral("Codex WS")
                : QStringLiteral("Codex Personal");
            stream << QStringLiteral("%1 ").arg(shortLbl, -20)
                   << QStringLiteral("%1 ").arg(planStr, -8)
                   << QStringLiteral("%1 ").arg(shortMail, -28)
                   << QStringLiteral("%1 ").arg(codexStr, -17)
                   << QStringLiteral("%1 ").arg(wsTag, -19)
                   << QStringLiteral("%1 ").arg(QStringLiteral("--"), -13)
                   << statusStr
                   << QStringLiteral("\n");
            continue;
        }

        const int remainingRequests = std::max(0, snap.cliDailyCap - snap.todayCliRequests);
        const QString geminiStr = formatWindowCell(snap.geminiFiveHour, snap.geminiWeekly);
        const QString claudeStr = formatWindowCell(snap.claudeFiveHour, snap.claudeWeekly);
        const QString cliStr = QStringLiteral("%1 / %2").arg(remainingRequests).arg(snap.cliDailyCap);

        QString statusStr = QStringLiteral("Available");
        if (snap.hitQuotaWallToday || isGeminiPoolExhausted(snap)) {
            statusStr = QStringLiteral("Limit Reached");
        } else if (remainingRequests == 0) {
            statusStr = QStringLiteral("Cap Reached");
        }

        stream << QStringLiteral("%1 ").arg(shortLbl, -20)
               << QStringLiteral("%1 ").arg(planStr, -8)
               << QStringLiteral("%1 ").arg(shortMail, -28)
               << QStringLiteral("%1 ").arg(geminiStr, -17)
               << QStringLiteral("%1 ").arg(claudeStr, -19)
               << QStringLiteral("%1 ").arg(cliStr, -13)
               << statusStr
               << QStringLiteral("\n");
    }

    stream << QStringLiteral("-------------------------------------------------------------------------------------------------------------------\n");
    stream << QStringLiteral("CLI daily reset in: %1\n").arg(resetFormatted);

    return output;
}

CliTelemetryServer::CliTelemetryServer(std::shared_ptr<QuotaStore> store, uint16_t port, QObject *parent)
    : QObject(parent)
    , m_store(std::move(store))
    , m_port(port)
{
    connect(&m_server, &QTcpServer::newConnection, this, &CliTelemetryServer::handleNewConnection);
}

CliTelemetryServer::~CliTelemetryServer()
{
    stop();
}

bool CliTelemetryServer::start()
{
    if (m_isListening) {
        return true;
    }

    m_isListening = m_server.listen(QHostAddress(QStringLiteral("127.0.0.1")), m_port);
    return m_isListening;
}

void CliTelemetryServer::stop()
{
    if (m_isListening) {
        m_server.close();
        m_isListening = false;
    }
}

bool CliTelemetryServer::isListening() const
{
    return m_isListening;
}

uint16_t CliTelemetryServer::serverPort() const
{
    return m_server.serverPort();
}

void CliTelemetryServer::handleNewConnection()
{
    while (m_server.hasPendingConnections()) {
        QTcpSocket *socket = m_server.nextPendingConnection();
        if (!socket) {
            continue;
        }

        m_buffers[socket] = QByteArray();
        connect(socket, &QTcpSocket::readyRead, this, &CliTelemetryServer::handleSocketReadyRead);
        connect(socket, &QTcpSocket::disconnected, this, &CliTelemetryServer::handleSocketDisconnected);
    }
}

void CliTelemetryServer::handleSocketReadyRead()
{
    auto *socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket || !m_buffers.contains(socket)) {
        return;
    }

    m_buffers[socket].append(socket->readAll());
    const QByteArray &data = m_buffers[socket];

    const int headerEndIndex = data.indexOf("\r\n\r\n");
    if (headerEndIndex == -1) {
        return;
    }

    const QByteArray headerBytes = data.left(headerEndIndex);
    int contentLength = 0;

    const auto headerLines = headerBytes.split('\n');
    for (const auto &line : headerLines) {
        const QString lineStr = QString::fromLatin1(line).trimmed();
        if (lineStr.startsWith(QStringLiteral("Content-Length:"), Qt::CaseInsensitive)) {
            contentLength = lineStr.mid(15).trimmed().toInt();
            break;
        }
    }

    const int totalExpectedLength = headerEndIndex + 4 + contentLength;
    if (data.length() >= totalExpectedLength) {
        processHttpRequest(socket, data.left(totalExpectedLength));
        m_buffers.remove(socket);
    }
}

void CliTelemetryServer::handleSocketDisconnected()
{
    auto *socket = qobject_cast<QTcpSocket*>(sender());
    if (socket) {
        m_buffers.remove(socket);
        socket->deleteLater();
    }
}

void CliTelemetryServer::processHttpRequest(QTcpSocket *socket, const QByteArray &requestData)
{
    const int headerEndIndex = requestData.indexOf("\r\n\r\n");
    if (headerEndIndex == -1) {
        return;
    }

    const QString headerText = QString::fromLatin1(requestData.left(headerEndIndex));
    const QString firstLine = headerText.section(QLatin1Char('\n'), 0, 0).trimmed();
    const auto requestParts = firstLine.split(QLatin1Char(' '));

    QString path = QStringLiteral("/v1/metrics");
    if (requestParts.size() >= 2) {
        path = requestParts[1];
    }

    const QByteArray bodyData = requestData.mid(headerEndIndex + 4);
    const auto events = OtlpTelemetryParser::parseJsonPayload(path, bodyData);

    for (const auto &ev : events) {
        const QString resolvedEmail = resolveEmailForEvent(ev);
        if (m_store && !resolvedEmail.isEmpty()) {
            m_store->record_cli_usage(
                resolvedEmail,
                ev.model,
                ev.promptTokens,
                ev.outputTokens,
                ev.hitQuotaWall,
                ev.recordedAtEpoch
            );
            emit eventIngested(resolvedEmail, ev.model, ev.hitQuotaWall);
        }
    }

    const QByteArray response = "HTTP/1.1 200 OK\r\n"
                                "Content-Type: application/json\r\n"
                                "Content-Length: 2\r\n"
                                "Connection: close\r\n\r\n"
                                "{}";

    socket->write(response);
    socket->flush();
    socket->disconnectFromHost();
}

QString CliTelemetryServer::resolveEmailForEvent(const OtlpTelemetryEvent &event)
{
    if (!m_store) {
        return event.accountEmail;
    }

    const auto snapshots = m_store->load_snapshots();
    if (!event.accountEmail.isEmpty()) {
        for (const auto &snap : snapshots) {
            if (snap.accountEmail.compare(event.accountEmail, Qt::CaseInsensitive) == 0) {
                return snap.accountEmail;
            }
        }
    }

    if (!event.geminiCliHome.isEmpty()) {
        for (const auto &snap : snapshots) {
            if (snap.geminiCliHome.compare(event.geminiCliHome, Qt::CaseInsensitive) == 0) {
                return snap.accountEmail;
            }
        }
    }

    if (!event.accountEmail.isEmpty()) {
        return event.accountEmail;
    }

    if (!snapshots.empty()) {
        return snapshots[0].accountEmail;
    }

    return QString();
}
