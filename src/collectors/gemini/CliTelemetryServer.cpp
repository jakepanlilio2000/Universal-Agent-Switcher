#include "collectors/gemini/CliTelemetryServer.hpp"
#include "core/timezone_reset.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QDateTime>
#include <QTextStream>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr qsizetype maxHeaderSize = 16 * 1024;
constexpr qsizetype maxBodySize = 2 * 1024 * 1024;
constexpr qsizetype maxRequestSize = maxHeaderSize + maxBodySize + 4;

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
                const auto value = valObj.contains(QStringLiteral("intValue"))
                    ? valObj.value(QStringLiteral("intValue")) : valObj.value(QStringLiteral("asInt"));
                const auto n = value.isString() ? value.toString().toLongLong() :
                    (value.isUndefined() ? valObj.value(QStringLiteral("stringValue")).toString().toLongLong() : value.toInteger());
                return static_cast<int>(std::clamp<qint64>(n, 0, std::numeric_limits<int>::max()));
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

    // API logs carry individual requests. Periodic metrics would count them again.
    if (root.contains(QStringLiteral("account_email")) || root.contains(QStringLiteral("gemini_cli_home"))) {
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

                    const auto event = extractAttributeString(logAttrs, QStringLiteral("event.name"));
                    const auto status = extractAttributeInt(logAttrs, QStringLiteral("status_code"));
                    const bool hitWall = status == 429 || extractAttributeBool(logAttrs, QStringLiteral("hit_quota_wall"));
                    if (event != QStringLiteral("gemini_cli.api_response") && event != QStringLiteral("api_response") &&
                        event != QStringLiteral("gemini_cli.api_error") && event != QStringLiteral("api_error") && !hitWall) {
                        continue;
                    }
                    const auto timestamp = recObj.value(QStringLiteral("timeUnixNano"));
                    const auto nanos = timestamp.isString() ? timestamp.toString().toLongLong() : timestamp.toInteger();
                    const auto epoch = nanos / 1000000000;
                    events.push_back({email, home, model,
                        extractAttributeInt(logAttrs, QStringLiteral("input_token_count")),
                        extractAttributeInt(logAttrs, QStringLiteral("output_token_count")), hitWall,
                        epoch > 0 && epoch <= nowEpoch ? epoch : nowEpoch});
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
    if (path == QStringLiteral("/v1/logs")) {
        return parseLogsPayload(jsonBytes);
    }
    return path == QStringLiteral("/v1/metrics") ? parseMetricsPayload(jsonBytes) : std::vector<OtlpTelemetryEvent>{};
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
        ? QStringLiteral("%1%").arg(std::clamp(static_cast<int>(std::lround(fiveHour.remainingFraction * 100.0)), 0, 100))
        : QStringLiteral("--");
    const QString weekStr = weekly.hasData
        ? QStringLiteral("%1%").arg(std::clamp(static_cast<int>(std::lround(weekly.remainingFraction * 100.0)), 0, 100))
        : QStringLiteral("--");
    return QStringLiteral("%1 / %2").arg(fiveStr, weekStr);
}

QString displayTierName(const ProfileSnapshot &snap)
{
    const QString tier = snap.effectiveTier();
    if (tier == QStringLiteral("ultra")) {
        return QStringLiteral("Ultra");
    }
    if (tier == QStringLiteral("max")) {
        return QStringLiteral("Max");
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
        if (snap.isGemini() && !snap.geminiCliHome.trimmed().isEmpty() &&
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
    stream << QStringLiteral("Account              Plan     Email                        Quota (5h/7d)     Details             CLI Left      Status\n");
    stream << QStringLiteral("-------------------------------------------------------------------------------------------------------------------\n");

    for (const auto &snap : snapshots) {
        const QString planStr = displayTierName(snap);
        const QString rawLbl = snap.label.trimmed().isEmpty() ? snap.visibleEmail() : snap.label.trimmed();
        const QString shortLbl = (rawLbl.length() > 19) ? (rawLbl.left(17) + QStringLiteral("..")) : rawLbl;
        const QString shortMail = (snap.visibleEmail().length() > 27) ? (snap.visibleEmail().left(25) + QStringLiteral("..")) : snap.visibleEmail();
        if (snap.isCodex() || snap.isClaude()) {
            const QString quotaStr = formatWindowCell(snap.primaryFiveHour(), snap.primaryWeekly());
            QString statusStr = QStringLiteral("Available");
            if (snap.lowestRemainingFraction <= 0.0 && snap.agHasData) {
                statusStr = QStringLiteral("Cooldown");
            } else if (snap.syncState == QStringLiteral("sign_in_required")) {
                statusStr = QStringLiteral("Sign In");
            }
            const QString detailTag = snap.isClaude()
                ? QStringLiteral("Claude Code")
                : ((snap.accountStructure == QStringLiteral("workspace"))
                       ? QStringLiteral("Codex WS")
                       : QStringLiteral("Codex Personal"));
            stream << QStringLiteral("%1 ").arg(shortLbl, -20)
                   << QStringLiteral("%1 ").arg(planStr, -8)
                   << QStringLiteral("%1 ").arg(shortMail, -28)
                   << QStringLiteral("%1 ").arg(quotaStr, -17)
                   << QStringLiteral("%1 ").arg(detailTag, -19)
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
    const auto sockets = m_buffers.keys();
    for (auto *socket : sockets) {
        socket->abort();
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
        if (m_buffers.size() >= 16) {
            socket->abort();
            socket->deleteLater();
            continue;
        }

        m_buffers[socket] = QByteArray();
        socket->setReadBufferSize(maxRequestSize + 1);
        QTimer::singleShot(10000, socket, &QTcpSocket::abort);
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

    auto &data = m_buffers[socket];
    data.append(socket->read(maxRequestSize + 1 - data.size()));
    if (data.size() > maxRequestSize) {
        socket->abort();
        return;
    }

    const auto headerEndIndex = data.indexOf("\r\n\r\n");
    if (headerEndIndex == -1) {
        if (data.size() > maxHeaderSize + 3) {
            socket->abort();
        }
        return;
    }
    if (headerEndIndex > maxHeaderSize) {
        socket->abort();
        return;
    }

    const QByteArray headerBytes = data.left(headerEndIndex);
    qsizetype contentLength = -1;

    const auto headerLines = headerBytes.split('\n');
    for (const auto &line : headerLines) {
        const auto header = line.left(line.indexOf(':')).trimmed().toLower();
        if (header == "transfer-encoding" || header == "origin") {
            socket->abort();
            return;
        }
        if (header == "content-length") {
            bool valid = false;
            const auto length = line.mid(line.indexOf(':') + 1).trimmed().toLongLong(&valid);
            if (contentLength != -1 || !valid || length < 0 || length > maxBodySize) {
                socket->abort();
                return;
            }
            contentLength = static_cast<qsizetype>(length);
        }
    }
    if (contentLength == -1) {
        socket->abort();
        return;
    }

    const auto totalExpectedLength = headerEndIndex + 4 + contentLength;
    if (data.length() >= totalExpectedLength) {
        const auto request = data.left(totalExpectedLength);
        m_buffers.remove(socket);
        processHttpRequest(socket, request);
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
    const auto headerEndIndex = requestData.indexOf("\r\n\r\n");
    const auto headers = requestData.left(headerEndIndex).split('\n');
    const auto requestParts = headers.constFirst().trimmed().split(' ');
    if (requestParts.size() != 3 || requestParts[0] != "POST" ||
        (requestParts[1] != "/v1/logs" && requestParts[1] != "/v1/metrics" && requestParts[1] != "/v1/traces")) {
        socket->abort();
        return;
    }

    QString profile;
    for (const auto &line : headers) {
        const auto separator = line.indexOf(':');
        if (line.left(separator).trimmed().toLower() == "x-uas-profile") {
            const auto encoded = line.mid(separator + 1).trimmed();
            profile = QString::fromUtf8(QByteArray::fromBase64(encoded, QByteArray::Base64UrlEncoding |
                                                                       QByteArray::AbortOnBase64DecodingErrors));
            if (profile.isEmpty()) {
                socket->abort();
                return;
            }
            break;
        }
    }

    const auto events = OtlpTelemetryParser::parseJsonPayload(QString::fromLatin1(requestParts[1]), requestData.mid(headerEndIndex + 4));
    const auto snapshots = m_store && !events.empty() ? m_store->load_snapshots() : std::vector<ProfileSnapshot>{};
    bool changed = false;
    for (const auto &ev : events) {
        const auto email = resolveEmailForEvent(ev, profile, snapshots);
        if (!email.isEmpty() && m_store->record_cli_usage(email, ev.model, ev.promptTokens, ev.outputTokens,
                                                          ev.hitQuotaWall, ev.recordedAtEpoch)) {
            changed = true;
        }
    }
    if (changed) {
        emit usageUpdated();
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

QString CliTelemetryServer::resolveEmailForEvent(const OtlpTelemetryEvent &event, const QString &profile,
                                                const std::vector<ProfileSnapshot> &snapshots)
{
    const auto &email = profile.isEmpty() ? event.accountEmail : profile;
    QString match;
    for (const auto &snap : snapshots) {
        if (!snap.isGemini()) {
            continue;
        }
        const bool matches = !email.isEmpty()
            ? snap.accountEmail.compare(email, Qt::CaseInsensitive) == 0
            : (!event.geminiCliHome.isEmpty() && snap.geminiCliHome == event.geminiCliHome);
        if (matches) {
            if (!match.isEmpty()) {
                return {};
            }
            match = snap.accountEmail;
        }
    }
    return match;
}
