#include "collectors/gemini/AntigravityPoller.hpp"
#include "core/QuotaPreferences.hpp"
#include "collectors/codex/CodexUsageClient.hpp"
#include "core/DefaultPaths.hpp"
#include "core/IdeLauncher.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QEventLoop>
#include <QDateTime>
#include <QElapsedTimer>
#include <QTimeZone>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <QSet>
#include <QProcess>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <functional>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>
#include <winternl.h>
#include <iphlpapi.h>
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

typedef NTSTATUS(NTAPI *pfnNtQueryInformationProcess)(
    HANDLE ProcessHandle,
    ULONG ProcessInformationClass,
    PVOID ProcessInformation,
    ULONG ProcessInformationLength,
    PULONG ReturnLength
);
#endif

namespace {

QString extractCommandLineFlag(const QString &commandLine, const QStringList &flags)
{
    int index = -1;
    int flagLen = 0;

    for (const QString &flag : flags) {
        const int pos = commandLine.indexOf(flag, 0, Qt::CaseInsensitive);
        if (pos != -1) {
            index = pos;
            flagLen = flag.length();
            break;
        }
    }

    if (index == -1) {
        return QString();
    }

    int start = index + flagLen;
    while (start < commandLine.length() &&
           (commandLine[start] == QLatin1Char(' ') || commandLine[start] == QLatin1Char('='))) {
        ++start;
    }

    if (start >= commandLine.length()) {
        return QString();
    }

    QChar quoteChar;
    if (commandLine[start] == QLatin1Char('"') || commandLine[start] == QLatin1Char('\'')) {
        quoteChar = commandLine[start];
        ++start;
    }

    int end = start;
    while (end < commandLine.length()) {
        if (!quoteChar.isNull()) {
            if (commandLine[end] == quoteChar) {
                break;
            }
        } else if (commandLine[end].isSpace()) {
            break;
        }
        ++end;
    }

    return commandLine.mid(start, end - start).trimmed();
}

QString extractTimestampValue(const QJsonValue &val)
{
    if (val.isString()) {
        return val.toString().trimmed();
    }
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        const QJsonValue secVal = obj.value(QStringLiteral("seconds"));
        qint64 secs = 0;
        if (secVal.isDouble()) {
            secs = static_cast<qint64>(secVal.toDouble());
        } else if (secVal.isString()) {
            secs = secVal.toString().trimmed().toLongLong();
        }
        if (secs > 0) {
            return QDateTime::fromSecsSinceEpoch(secs, QTimeZone::utc()).toString(Qt::ISODate);
        }
    } else if (val.isDouble()) {
        const qint64 secs = static_cast<qint64>(val.toDouble());
        if (secs > 1000000000LL) {
            return QDateTime::fromSecsSinceEpoch(secs, QTimeZone::utc()).toString(Qt::ISODate);
        }
    }
    return QString();
}

bool parseNumericValue(const QJsonValue &val, double &outVal)
{
    if (val.isDouble()) {
        outVal = val.toDouble();
        return true;
    }
    if (val.isString()) {
        QString s = val.toString().trimmed();
        if (s.endsWith(QLatin1Char('%'))) {
            s.chop(1);
        }
        bool ok = false;
        const double parsed = s.trimmed().toDouble(&ok);
        if (ok) {
            outVal = parsed;
            return true;
        }
    }
    return false;
}

bool hasWindowHint(const QString &raw)
{
    const QString w = raw.trimmed().toLower();
    if (w.isEmpty()) {
        return false;
    }
    if (w.contains(QStringLiteral("week")) ||
        w.contains(QStringLiteral("7d")) ||
        w.contains(QStringLiteral("long")) ||
        w.contains(QStringLiteral("168h")) ||
        w.contains(QStringLiteral("168 hour")) ||
        w.contains(QStringLiteral("7 day")) ||
        w.contains(QStringLiteral("7-day")) ||
        w.contains(QStringLiteral("7_day")) ||
        w.contains(QStringLiteral("604800")) ||
        w.contains(QStringLiteral("5h")) ||
        w.contains(QStringLiteral("five")) ||
        w.contains(QStringLiteral("short")) ||
        w.contains(QStringLiteral("session")) ||
        w.contains(QStringLiteral("hour")) ||
        w.contains(QStringLiteral("daily"))) {
        return true;
    }
    if (w.endsWith(QLatin1Char('s'))) {
        bool ok = false;
        const qint64 secs = w.left(w.length() - 1).toLongLong(&ok);
        if (ok && secs > 0) {
            return true;
        }
    }
    return false;
}

QString extractNumericWindowString(const QJsonObject &obj)
{
    static const QStringList secondsKeys = {
        QStringLiteral("limitWindowSeconds"),
        QStringLiteral("limit_window_seconds"),
        QStringLiteral("windowSeconds"),
        QStringLiteral("window_seconds"),
        QStringLiteral("durationSeconds"),
        QStringLiteral("duration_seconds"),
        QStringLiteral("periodSeconds"),
        QStringLiteral("period_seconds")
    };
    for (const QString &key : secondsKeys) {
        if (!obj.contains(key)) {
            continue;
        }
        const QJsonValue val = obj.value(key);
        qint64 secs = 0;
        if (val.isDouble()) {
            secs = static_cast<qint64>(val.toDouble());
        } else if (val.isString()) {
            QString s = val.toString().trimmed();
            if (s.endsWith(QLatin1Char('s'))) {
                s.chop(1);
            }
            bool ok = false;
            const qint64 parsed = s.toLongLong(&ok);
            if (ok) {
                secs = parsed;
            }
        }
        if (secs > 86400) {
            return QStringLiteral("weekly");
        }
        if (secs > 0) {
            return QStringLiteral("5h");
        }
    }

    static const QStringList daysKeys = {
        QStringLiteral("windowDays"),
        QStringLiteral("limitWindowDays"),
        QStringLiteral("window_days"),
        QStringLiteral("limit_window_days")
    };
    for (const QString &key : daysKeys) {
        double days = 0.0;
        if (obj.contains(key) && parseNumericValue(obj.value(key), days)) {
            if (days >= 2.0) {
                return QStringLiteral("weekly");
            }
            if (days > 0.0) {
                return QStringLiteral("5h");
            }
        }
    }

    static const QStringList hoursKeys = {
        QStringLiteral("windowHours"),
        QStringLiteral("limitWindowHours"),
        QStringLiteral("window_hours"),
        QStringLiteral("limit_window_hours")
    };
    for (const QString &key : hoursKeys) {
        double hours = 0.0;
        if (obj.contains(key) && parseNumericValue(obj.value(key), hours)) {
            if (hours > 24.0) {
                return QStringLiteral("weekly");
            }
            if (hours > 0.0) {
                return QStringLiteral("5h");
            }
        }
    }

    return QString();
}

QString extractExplicitWindowFromSingleObject(const QJsonObject &obj)
{
    static const QStringList explicitKeys = {
        QStringLiteral("windowType"),
        QStringLiteral("window_type"),
        QStringLiteral("window"),
        QStringLiteral("period"),
        QStringLiteral("quotaWindow"),
        QStringLiteral("quota_window"),
        QStringLiteral("duration"),
        QStringLiteral("limitWindow"),
        QStringLiteral("limit_window")
    };

    for (const QString &key : explicitKeys) {
        if (!obj.contains(key)) {
            continue;
        }
        const QJsonValue val = obj.value(key);
        if (val.isString()) {
            const QString str = val.toString().trimmed();
            if (!str.isEmpty()) {
                return str;
            }
        } else if (val.isObject()) {
            const QJsonValue secVal = val.toObject().value(QStringLiteral("seconds"));
            double secs = 0.0;
            if (parseNumericValue(secVal, secs) && secs > 0.0) {
                return (secs > 86400.0) ? QStringLiteral("weekly") : QStringLiteral("5h");
            }
        }
    }

    const QString numericWin = extractNumericWindowString(obj);
    if (!numericWin.isEmpty()) {
        return numericWin;
    }

    static const QStringList descriptorKeys = {
        QStringLiteral("displayName"),
        QStringLiteral("display_name"),
        QStringLiteral("label"),
        QStringLiteral("title"),
        QStringLiteral("bucketId"),
        QStringLiteral("bucket_id"),
        QStringLiteral("id"),
        QStringLiteral("name")
    };

    for (const QString &key : descriptorKeys) {
        if (!obj.contains(key)) {
            continue;
        }
        const QString val = obj.value(key).toString().trimmed();
        if (!val.isEmpty() && hasWindowHint(val)) {
            return val;
        }
    }

    return QString();
}

QString extractExplicitWindowString(const QJsonObject &obj)
{
    const QString direct = extractExplicitWindowFromSingleObject(obj);
    if (!direct.isEmpty()) {
        return direct;
    }
    if (obj.contains(QStringLiteral("quotaInfo")) && obj.value(QStringLiteral("quotaInfo")).isObject()) {
        return extractExplicitWindowFromSingleObject(obj.value(QStringLiteral("quotaInfo")).toObject());
    }
    return QString();
}

bool hasDirectScalarQuotaFields(const QJsonObject &obj)
{
    static const QStringList scalarKeys = {
        QStringLiteral("remainingFraction"),
        QStringLiteral("remaining_fraction"),
        QStringLiteral("remainingPercent"),
        QStringLiteral("remaining_percent"),
        QStringLiteral("remainingPercentage"),
        QStringLiteral("remaining_percentage"),
        QStringLiteral("percentRemaining"),
        QStringLiteral("percent_remaining"),
        QStringLiteral("usedFraction"),
        QStringLiteral("used_fraction"),
        QStringLiteral("usedPercent"),
        QStringLiteral("used_percent"),
        QStringLiteral("usedPercentage"),
        QStringLiteral("used_percentage"),
        QStringLiteral("resetTime"),
        QStringLiteral("reset_time"),
        QStringLiteral("resetsAt"),
        QStringLiteral("resets_at"),
        QStringLiteral("resetTimestamp"),
        QStringLiteral("reset_timestamp"),
        QStringLiteral("nextResetTime"),
        QStringLiteral("next_reset_time"),
        QStringLiteral("refillTime"),
        QStringLiteral("refill_time")
    };

    for (const QString &key : scalarKeys) {
        if (obj.contains(key)) {
            return true;
        }
    }
    return false;
}

bool parseQuotaFraction(const QJsonObject &object, const QString &key, double &fraction)
{
    const auto value = object.value(key);
    if (!parseNumericValue(value, fraction) || !std::isfinite(fraction) || fraction < 0 || fraction > 100) {
        return false;
    }
    // In a percent field, 1 means 1% remaining. In a fraction field it means 100%.
    if (fraction > 1 || key.contains(QStringLiteral("percent"), Qt::CaseInsensitive) ||
        value.toString().trimmed().endsWith(QLatin1Char('%'))) {
        fraction /= 100.0;
    }
    return true;
}

void extractFractionAndResetDirect(const QJsonObject &quotaObj, double &outFraction, QString &outResetIso, bool &outHasQuotaFields)
{
    outHasQuotaFields = hasDirectScalarQuotaFields(quotaObj);
    outResetIso.clear();

    static const QStringList resetKeys = {
        QStringLiteral("resetTime"),
        QStringLiteral("reset_time"),
        QStringLiteral("resetsAt"),
        QStringLiteral("resets_at"),
        QStringLiteral("resetTimestamp"),
        QStringLiteral("reset_timestamp"),
        QStringLiteral("nextResetTime"),
        QStringLiteral("next_reset_time"),
        QStringLiteral("refillTime"),
        QStringLiteral("refill_time")
    };
    for (const QString &key : resetKeys) {
        if (!quotaObj.contains(key)) {
            continue;
        }
        const QString parsedIso = extractTimestampValue(quotaObj.value(key));
        if (!parsedIso.isEmpty()) {
            outResetIso = parsedIso;
            break;
        }
    }

    static const QStringList remainingKeys = {
        QStringLiteral("remainingFraction"),
        QStringLiteral("remaining_fraction"),
        QStringLiteral("remainingPercent"),
        QStringLiteral("remaining_percent"),
        QStringLiteral("remainingPercentage"),
        QStringLiteral("remaining_percentage"),
        QStringLiteral("percentRemaining"),
        QStringLiteral("percent_remaining")
    };
    bool foundFraction = false;
    for (const QString &key : remainingKeys) {
        if (!quotaObj.contains(key)) {
            continue;
        }
        double val = 1.0;
        if (parseQuotaFraction(quotaObj, key, val)) {
            outFraction = val;
            foundFraction = true;
            break;
        }
    }

    if (!foundFraction) {
        static const QStringList usedKeys = {
            QStringLiteral("usedFraction"),
            QStringLiteral("used_fraction"),
            QStringLiteral("usedPercent"),
            QStringLiteral("used_percent"),
            QStringLiteral("usedPercentage"),
            QStringLiteral("used_percentage")
        };
        for (const QString &key : usedKeys) {
            if (!quotaObj.contains(key)) {
                continue;
            }
            double usedVal = 0.0;
            if (parseQuotaFraction(quotaObj, key, usedVal)) {
                outFraction = 1.0 - usedVal;
                foundFraction = true;
                break;
            }
        }
    }

    if (!foundFraction) {
        if (!outResetIso.isEmpty()) {
            outFraction = 0.0;
        } else {
            outFraction = 1.0;
        }
    }

    outFraction = std::clamp(outFraction, 0.0, 1.0);
}

QString extractModelNameFromObject(const QJsonObject &obj)
{
    static const QStringList directKeys = {
        QStringLiteral("modelGroup"),
        QStringLiteral("modelName"),
        QStringLiteral("label"),
        QStringLiteral("bucketName"),
        QStringLiteral("modelFamily"),
        QStringLiteral("name"),
        QStringLiteral("displayName"),
        QStringLiteral("display_name"),
        QStringLiteral("groupName"),
        QStringLiteral("group_name"),
        QStringLiteral("groupId"),
        QStringLiteral("group_id"),
        QStringLiteral("bucketId"),
        QStringLiteral("bucket_id"),
        QStringLiteral("title"),
        QStringLiteral("id")
    };

    for (const QString &key : directKeys) {
        const QString val = obj.value(key).toString().trimmed();
        if (!val.isEmpty()) {
            return val;
        }
    }

    if (obj.contains(QStringLiteral("modelOrAlias"))) {
        const QJsonValue val = obj.value(QStringLiteral("modelOrAlias"));
        if (val.isObject()) {
            const QString model = val.toObject().value(QStringLiteral("model")).toString().trimmed();
            if (!model.isEmpty()) {
                return model;
            }
        } else if (val.isString()) {
            const QString model = val.toString().trimmed();
            if (!model.isEmpty()) {
                return model;
            }
        }
    }

    if (obj.contains(QStringLiteral("model"))) {
        const QJsonValue val = obj.value(QStringLiteral("model"));
        if (val.isString()) {
            return val.toString().trimmed();
        }
        if (val.isObject()) {
            return val.toObject().value(QStringLiteral("name")).toString().trimmed();
        }
    }

    return QString();
}

void extractFractionAndReset(const QJsonObject &obj, double &outFraction, QString &outResetIso, bool &outHasQuotaFields)
{
    if (obj.contains(QStringLiteral("quotaInfo")) && obj.value(QStringLiteral("quotaInfo")).isObject()) {
        extractFractionAndResetDirect(obj.value(QStringLiteral("quotaInfo")).toObject(), outFraction, outResetIso, outHasQuotaFields);
        if (!outHasQuotaFields && hasDirectScalarQuotaFields(obj)) {
            extractFractionAndResetDirect(obj, outFraction, outResetIso, outHasQuotaFields);
        }
        outHasQuotaFields = true;
        return;
    }
    extractFractionAndResetDirect(obj, outFraction, outResetIso, outHasQuotaFields);
}

QString inferExplicitPool(const QString &raw)
{
    const QString m = raw.trimmed().toLower();
    if (m.isEmpty()) {
        return QString();
    }
    if (m.contains(QStringLiteral("claude")) ||
        m.contains(QStringLiteral("gpt")) ||
        m.contains(QStringLiteral("anthropic")) ||
        m.contains(QStringLiteral("openai")) ||
        m.contains(QStringLiteral("sonnet")) ||
        m.contains(QStringLiteral("opus")) ||
        m.contains(QStringLiteral("haiku")) ||
        m.contains(QStringLiteral("o1")) ||
        m.contains(QStringLiteral("o3")) ||
        m.contains(QStringLiteral("o4"))) {
        return QStringLiteral("claude_gpt");
    }
    if (!m.contains(QStringLiteral("gemini"))) {
        if (m == QStringLiteral("3p") ||
            m.startsWith(QStringLiteral("3p-")) ||
            m.startsWith(QStringLiteral("3p_")) ||
            m.contains(QStringLiteral("-3p")) ||
            m.contains(QStringLiteral("_3p")) ||
            m.contains(QStringLiteral(" 3p")) ||
            m.contains(QStringLiteral("third_party")) ||
            m.contains(QStringLiteral("third-party")) ||
            m.contains(QStringLiteral("third party")) ||
            m.contains(QStringLiteral("partner"))) {
            return QStringLiteral("claude_gpt");
        }
    }
    if (m.contains(QStringLiteral("gemini"))) {
        return QStringLiteral("gemini");
    }
    return QString();
}

QString inferExplicitPoolFromObject(const QJsonObject &obj, const QString &modelName, const QString &inheritedPool)
{
    static const QStringList poolKeys = {
        QStringLiteral("poolGroup"),
        QStringLiteral("pool_group"),
        QStringLiteral("pool"),
        QStringLiteral("groupId"),
        QStringLiteral("group_id"),
        QStringLiteral("displayName"),
        QStringLiteral("display_name"),
        QStringLiteral("label"),
        QStringLiteral("title"),
        QStringLiteral("modelGroup"),
        QStringLiteral("modelName"),
        QStringLiteral("modelFamily"),
        QStringLiteral("bucketId"),
        QStringLiteral("bucket_id"),
        QStringLiteral("id"),
        QStringLiteral("name")
    };

    for (const QString &key : poolKeys) {
        if (!obj.contains(key)) {
            continue;
        }
        const QString found = inferExplicitPool(obj.value(key).toString());
        if (!found.isEmpty()) {
            return found;
        }
    }

    const QString fromName = inferExplicitPool(modelName);
    if (!fromName.isEmpty()) {
        return fromName;
    }

    return inheritedPool;
}

QString resolvePoolGroup(const QJsonObject &obj, const QString &modelName, const QString &inheritedPool = QString())
{
    const QString inferred = inferExplicitPoolFromObject(obj, modelName, inheritedPool);
    if (!inferred.isEmpty()) {
        return inferred;
    }
    return QuotaStore::classify_pool(modelName);
}

bool appendNestedEntriesFromContainer(const QJsonObject &container,
                                      const QString &modelName,
                                      const QString &poolGroup,
                                      int64_t nowEpoch,
                                      std::vector<QuotaModelItem> &out)
{
    bool appended = false;

    const std::pair<QString, QString> shortKeys[] = {
        {QStringLiteral("fiveHourQuota"), QStringLiteral("5h")},
        {QStringLiteral("five_hour_quota"), QStringLiteral("5h")},
        {QStringLiteral("sessionQuota"), QStringLiteral("5h")},
        {QStringLiteral("shortWindowQuota"), QStringLiteral("5h")},
        {QStringLiteral("hourlyQuota"), QStringLiteral("5h")},
        {QStringLiteral("weeklyQuota"), QStringLiteral("weekly")},
        {QStringLiteral("weekly_quota"), QStringLiteral("weekly")},
        {QStringLiteral("longWindowQuota"), QStringLiteral("weekly")},
        {QStringLiteral("rollingQuota"), QStringLiteral("weekly")},
        {QStringLiteral("rolling_quota"), QStringLiteral("weekly")}
    };

    for (const auto &entry : shortKeys) {
        if (container.contains(entry.first) && container.value(entry.first).isObject()) {
            double fraction = 1.0;
            QString resetIso;
            bool hasFields = false;
            const QJsonObject nestedObj = container.value(entry.first).toObject();
            extractFractionAndReset(nestedObj, fraction, resetIso, hasFields);
            const QString itemPool = resolvePoolGroup(nestedObj, modelName, poolGroup);
            out.push_back({modelName, fraction, resetIso, entry.second, itemPool});
            appended = true;
        }
    }

    static const QStringList arrayWindowKeys = {
        QStringLiteral("windows"),
        QStringLiteral("quotaWindows"),
        QStringLiteral("quota_windows"),
        QStringLiteral("buckets"),
        QStringLiteral("quotaBuckets"),
        QStringLiteral("quota_buckets"),
        QStringLiteral("limits"),
        QStringLiteral("additionalQuotas"),
        QStringLiteral("additional_quotas")
    };

    for (const QString &arrayKey : arrayWindowKeys) {
        if (container.contains(arrayKey) && container.value(arrayKey).isArray()) {
            const QJsonArray windows = container.value(arrayKey).toArray();
            for (const auto &wVal : windows) {
                if (!wVal.isObject()) {
                    continue;
                }
                const QJsonObject wObj = wVal.toObject();
                double fraction = 1.0;
                QString resetIso;
                bool hasFields = false;
                extractFractionAndReset(wObj, fraction, resetIso, hasFields);
                const QString rawWin = extractExplicitWindowString(wObj);
                const QString win = QuotaStore::normalize_window(rawWin, resetIso, nowEpoch);
                const QString itemPool = resolvePoolGroup(wObj, modelName, poolGroup);
                out.push_back({modelName, fraction, resetIso, win, itemPool});
                appended = true;
            }
        }
    }

    static const QStringList weeklyResetKeys = {
        QStringLiteral("weeklyResetTime"),
        QStringLiteral("weekly_reset_time"),
        QStringLiteral("weeklyResetsAt"),
        QStringLiteral("weekly_resets_at")
    };
    static const QStringList weeklyFracKeys = {
        QStringLiteral("weeklyRemainingFraction"),
        QStringLiteral("weekly_remaining_fraction"),
        QStringLiteral("weeklyRemainingPercent"),
        QStringLiteral("weekly_remaining_percent"),
        QStringLiteral("weeklyRemainingPercentage"),
        QStringLiteral("weekly_remaining_percentage")
    };

    bool hasWeeklyScalar = false;
    QString weeklyResetIso;
    for (const QString &key : weeklyResetKeys) {
        if (container.contains(key)) {
            hasWeeklyScalar = true;
            const QString parsed = extractTimestampValue(container.value(key));
            if (!parsed.isEmpty()) {
                weeklyResetIso = parsed;
                break;
            }
        }
    }

    double weeklyFraction = 1.0;
    bool foundWeeklyFraction = false;
    for (const QString &key : weeklyFracKeys) {
        if (container.contains(key)) {
            hasWeeklyScalar = true;
            double val = 1.0;
            if (parseQuotaFraction(container, key, val)) {
                weeklyFraction = val;
                foundWeeklyFraction = true;
                break;
            }
        }
    }

    if (hasWeeklyScalar) {
        if (!foundWeeklyFraction) {
            weeklyFraction = weeklyResetIso.isEmpty() ? 1.0 : 0.0;
        }
        out.push_back({modelName, weeklyFraction, weeklyResetIso, QStringLiteral("weekly"), poolGroup});
        appended = true;
    }

    return appended;
}

void appendQuotaEntriesForObject(const QJsonObject &obj,
                                 const QString &fallbackName,
                                 const QString &inheritedPool,
                                 int64_t nowEpoch,
                                 bool requireQuotaFields,
                                 std::vector<QuotaModelItem> &out)
{
    QString modelName = extractModelNameFromObject(obj);
    if (modelName.isEmpty()) {
        modelName = fallbackName;
    }
    if (modelName.isEmpty()) {
        return;
    }

    const QString poolGroup = resolvePoolGroup(obj, modelName, inheritedPool);

    std::vector<QuotaModelItem> nestedItems;
    appendNestedEntriesFromContainer(obj, modelName, poolGroup, nowEpoch, nestedItems);

    const bool hasQuotaInfoObj = obj.contains(QStringLiteral("quotaInfo")) && obj.value(QStringLiteral("quotaInfo")).isObject();
    QJsonObject quotaInfoObj;
    if (hasQuotaInfoObj) {
        quotaInfoObj = obj.value(QStringLiteral("quotaInfo")).toObject();
        appendNestedEntriesFromContainer(quotaInfoObj, modelName, poolGroup, nowEpoch, nestedItems);
    }

    for (const auto &item : nestedItems) {
        out.push_back(item);
    }

    double fraction = 1.0;
    QString resetIso;
    bool hasDirectFields = false;
    if (hasQuotaInfoObj && hasDirectScalarQuotaFields(quotaInfoObj)) {
        extractFractionAndResetDirect(quotaInfoObj, fraction, resetIso, hasDirectFields);
    } else if (hasDirectScalarQuotaFields(obj)) {
        extractFractionAndResetDirect(obj, fraction, resetIso, hasDirectFields);
    }

    if (!hasDirectFields) {
        if (nestedItems.empty() && !requireQuotaFields) {
            const QString rawWin = extractExplicitWindowString(obj);
            const QString win = QuotaStore::normalize_window(rawWin, resetIso, nowEpoch);
            out.push_back({modelName, 1.0, QString(), win, poolGroup});
        }
        return;
    }

    const QString rawWin = extractExplicitWindowString(obj);
    const QString win = QuotaStore::normalize_window(rawWin, resetIso, nowEpoch);
    const bool windowAlreadyEmitted = std::any_of(nestedItems.begin(), nestedItems.end(), [&](const QuotaModelItem &item) {
        return item.windowType == win;
    });
    if (!windowAlreadyEmitted) {
        out.push_back({modelName, fraction, resetIso, win, poolGroup});
    }
}

void parseQuotaArray(const QJsonArray &array, int64_t nowEpoch, std::vector<QuotaModelItem> &out)
{
    for (const auto &val : array) {
        if (!val.isObject()) {
            continue;
        }
        appendQuotaEntriesForObject(val.toObject(), QString(), QString(), nowEpoch, false, out);
    }
}

void parseModelsMap(const QJsonObject &modelsObj, int64_t nowEpoch, std::vector<QuotaModelItem> &out)
{
    for (auto it = modelsObj.begin(); it != modelsObj.end(); ++it) {
        if (!it.value().isObject()) {
            continue;
        }
        appendQuotaEntriesForObject(it.value().toObject(), it.key(), QString(), nowEpoch, true, out);
    }
}

void parseGroupsArray(const QJsonArray &groupsArr, int64_t nowEpoch, std::vector<QuotaModelItem> &out)
{
    static const QStringList bucketArrayKeys = {
        QStringLiteral("buckets"),
        QStringLiteral("quotaBuckets"),
        QStringLiteral("quota_buckets"),
        QStringLiteral("windows"),
        QStringLiteral("quotaWindows"),
        QStringLiteral("quota_windows"),
        QStringLiteral("limits"),
        QStringLiteral("quotas"),
        QStringLiteral("snapshots"),
        QStringLiteral("quotaSnapshots")
    };
    static const QStringList bucketIdKeys = {
        QStringLiteral("bucketId"),
        QStringLiteral("bucket_id"),
        QStringLiteral("modelGroup"),
        QStringLiteral("modelName"),
        QStringLiteral("id")
    };

    for (const auto &val : groupsArr) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject groupObj = val.toObject();
        const QString groupName = extractModelNameFromObject(groupObj);
        const QString groupPool = resolvePoolGroup(groupObj, groupName);

        bool parsedBuckets = false;
        for (const QString &key : bucketArrayKeys) {
            if (!groupObj.contains(key) || !groupObj.value(key).isArray()) {
                continue;
            }
            const QJsonArray buckets = groupObj.value(key).toArray();
            for (const auto &bVal : buckets) {
                if (!bVal.isObject()) {
                    continue;
                }
                const QJsonObject bObj = bVal.toObject();
                double fraction = 1.0;
                QString resetIso;
                bool hasFields = false;
                extractFractionAndReset(bObj, fraction, resetIso, hasFields);

                const QString rawWin = extractExplicitWindowString(bObj);
                const QString win = QuotaStore::normalize_window(rawWin, resetIso, nowEpoch);

                QString rawBucketId;
                for (const QString &idKey : bucketIdKeys) {
                    const QString candidate = bObj.value(idKey).toString().trimmed();
                    if (!candidate.isEmpty()) {
                        rawBucketId = candidate;
                        break;
                    }
                }

                QString modelGroup;
                if (!rawBucketId.isEmpty()) {
                    if (!groupName.isEmpty() &&
                        inferExplicitPool(rawBucketId).isEmpty() &&
                        groupName.compare(rawBucketId, Qt::CaseInsensitive) != 0) {
                        modelGroup = QStringLiteral("%1 (%2)").arg(groupName, rawBucketId);
                    } else {
                        modelGroup = rawBucketId;
                    }
                } else if (!groupName.isEmpty()) {
                    modelGroup = groupName;
                } else {
                    modelGroup = QStringLiteral("%1_%2").arg(groupPool, win);
                }

                const QString itemPool = resolvePoolGroup(bObj, modelGroup, groupPool);
                out.push_back({modelGroup, fraction, resetIso, win, itemPool});
                parsedBuckets = true;
            }
        }

        if (!parsedBuckets) {
            appendQuotaEntriesForObject(groupObj, QString(), groupPool, nowEpoch, false, out);
        }
    }
}

bool isWrapperKey(const QString &key)
{
    static const QSet<QString> wrappers = {
        QStringLiteral("userstatus"),
        QStringLiteral("cascademodelconfigdata"),
        QStringLiteral("clientmodelconfigs"),
        QStringLiteral("modelconfigs"),
        QStringLiteral("quotainfo"),
        QStringLiteral("userquotasummary"),
        QStringLiteral("quotasummary"),
        QStringLiteral("planstatus"),
        QStringLiteral("planinfo"),
        QStringLiteral("quotasnapshots"),
        QStringLiteral("modelquotas"),
        QStringLiteral("quotas"),
        QStringLiteral("buckets"),
        QStringLiteral("quotabuckets"),
        QStringLiteral("quota_buckets"),
        QStringLiteral("poolquotas"),
        QStringLiteral("groups"),
        QStringLiteral("quotagroups"),
        QStringLiteral("quota_groups"),
        QStringLiteral("modelgroups"),
        QStringLiteral("model_groups"),
        QStringLiteral("pools"),
        QStringLiteral("quotapools"),
        QStringLiteral("quota_pools"),
        QStringLiteral("windows"),
        QStringLiteral("quotawindows"),
        QStringLiteral("quota_windows"),
        QStringLiteral("limits"),
        QStringLiteral("models"),
        QStringLiteral("additionalquotas"),
        QStringLiteral("additional_quotas"),
        QStringLiteral("fivehourquota"),
        QStringLiteral("five_hour_quota"),
        QStringLiteral("sessionquota"),
        QStringLiteral("shortwindowquota"),
        QStringLiteral("hourlyquota"),
        QStringLiteral("weeklyquota"),
        QStringLiteral("weekly_quota"),
        QStringLiteral("longwindowquota"),
        QStringLiteral("rollingquota"),
        QStringLiteral("rolling_quota"),
        QStringLiteral("user"),
        QStringLiteral("metadata")
    };
    return wrappers.contains(key.trimmed().toLower());
}

bool hasAnyWeekly(const std::vector<QuotaModelItem> &items)
{
    return std::any_of(items.begin(), items.end(), [](const QuotaModelItem &item) {
        return item.windowType == QStringLiteral("weekly");
    });
}

void collectRecursiveQuotaItems(const QJsonValue &val,
                                const QStringList &ancestorKeys,
                                const QString &inheritedName,
                                const QString &inheritedExplicitPool,
                                int64_t nowEpoch,
                                int depth,
                                std::vector<QuotaModelItem> &out)
{
    if (depth > 8) {
        return;
    }

    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (const auto &elem : arr) {
            collectRecursiveQuotaItems(elem, ancestorKeys, inheritedName, inheritedExplicitPool, nowEpoch, depth + 1, out);
        }
        return;
    }

    if (!val.isObject()) {
        return;
    }

    const QJsonObject obj = val.toObject();
    const QString directName = extractModelNameFromObject(obj);
    QString effectiveName = directName;
    if (!inheritedName.isEmpty() &&
        !directName.isEmpty() &&
        hasWindowHint(directName) &&
        inferExplicitPool(directName).isEmpty()) {
        effectiveName = inheritedName;
    } else if (effectiveName.isEmpty()) {
        effectiveName = inheritedName;
    }
    const QString nextExplicitPool = inferExplicitPoolFromObject(obj, effectiveName, inheritedExplicitPool);

    if (hasDirectScalarQuotaFields(obj)) {
        QString emitName = effectiveName;
        if (emitName.isEmpty()) {
            for (int i = ancestorKeys.size() - 1; i >= 0; --i) {
                if (!isWrapperKey(ancestorKeys[i])) {
                    emitName = ancestorKeys[i];
                    break;
                }
            }
        }
        if (emitName.isEmpty() && !ancestorKeys.isEmpty()) {
            emitName = ancestorKeys.last();
        }

        if (!emitName.isEmpty()) {
            double fraction = 1.0;
            QString resetIso;
            bool hasFields = false;
            extractFractionAndResetDirect(obj, fraction, resetIso, hasFields);

            QString rawWin = extractExplicitWindowFromSingleObject(obj);
            if (rawWin.isEmpty()) {
                for (int i = ancestorKeys.size() - 1; i >= 0; --i) {
                    if (hasWindowHint(ancestorKeys[i])) {
                        rawWin = ancestorKeys[i];
                        break;
                    }
                }
            }

            QString poolHint = nextExplicitPool;
            if (poolHint.isEmpty()) {
                for (int i = ancestorKeys.size() - 1; i >= 0; --i) {
                    const QString ancestorPool = inferExplicitPool(ancestorKeys[i]);
                    if (!ancestorPool.isEmpty()) {
                        poolHint = ancestorPool;
                        break;
                    }
                }
            }

            const QString win = QuotaStore::normalize_window(rawWin, resetIso, nowEpoch);
            const QString finalPool = !poolHint.isEmpty() ? poolHint : QuotaStore::classify_pool(emitName);
            out.push_back({emitName, fraction, resetIso, win, finalPool});
        }
    }

    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (!it.value().isObject() && !it.value().isArray()) {
            continue;
        }
        QStringList childAncestors = ancestorKeys;
        childAncestors.append(it.key());

        QString childName = effectiveName;
        if (childName.isEmpty() && !isWrapperKey(it.key())) {
            childName = it.key();
        }

        QString childPool = nextExplicitPool;
        if (childPool.isEmpty()) {
            childPool = inferExplicitPool(it.key());
        }

        collectRecursiveQuotaItems(it.value(), childAncestors, childName, childPool, nowEpoch, depth + 1, out);
    }
}

QJsonValue sanitizeJsonShape(const QJsonValue &val, int depth)
{
    if (depth > 8) {
        return QJsonValue(QStringLiteral("<max_depth>"));
    }
    if (val.isObject()) {
        QJsonObject out;
        const QJsonObject obj = val.toObject();
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            out.insert(it.key(), sanitizeJsonShape(it.value(), depth + 1));
        }
        return out;
    }
    if (val.isArray()) {
        QJsonArray out;
        const QJsonArray arr = val.toArray();
        const int limit = (std::min)(static_cast<int>(arr.size()), 3);
        for (int i = 0; i < limit; ++i) {
            out.append(sanitizeJsonShape(arr[i], depth + 1));
        }
        return out;
    }
    if (val.isString()) {
        return QJsonValue(QStringLiteral("<str>"));
    }
    if (val.isDouble()) {
        return QJsonValue(QStringLiteral("<num>"));
    }
    if (val.isBool()) {
        return QJsonValue(QStringLiteral("<bool>"));
    }
    return QJsonValue(QStringLiteral("<null>"));
}

void maybeWriteSchemaDebugLog(const QString &rpcPath,
                              const QByteArray &jsonBytes,
                              const std::vector<QuotaModelItem> &parsed,
                              int httpStatus = 200)
{
    if (qEnvironmentVariableIntValue("GEMINI_QUOTA_DEBUG") != 1) {
        return;
    }
    QString baseDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (baseDir.isEmpty()) {
        return;
    }
    QDir().mkpath(baseDir);
    const QString logPath = baseDir + QStringLiteral("/quota_debug.log");
    QFile file(logPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        return;
    }

    int weeklyCount = 0;
    for (const auto &item : parsed) {
        if (item.windowType == QStringLiteral("weekly")) {
            ++weeklyCount;
        }
    }

    QString shapeText = QStringLiteral("<invalid_json>");
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error == QJsonParseError::NoError && !doc.isNull()) {
        QJsonValue rootVal;
        if (doc.isObject()) {
            rootVal = doc.object();
        } else if (doc.isArray()) {
            rootVal = doc.array();
        }
        const QJsonValue sanitized = sanitizeJsonShape(rootVal, 0);
        if (sanitized.isObject()) {
            shapeText = QString::fromUtf8(QJsonDocument(sanitized.toObject()).toJson(QJsonDocument::Compact));
        } else if (sanitized.isArray()) {
            shapeText = QString::fromUtf8(QJsonDocument(sanitized.toArray()).toJson(QJsonDocument::Compact));
        }
    }

    const QString line = QStringLiteral("[%1] path=%2 status=%3 total=%4 weekly=%5 shape=%6\n")
        .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate), rpcPath)
        .arg(httpStatus)
        .arg(static_cast<int>(parsed.size()))
        .arg(weeklyCount)
        .arg(shapeText);
    file.write(line.toUtf8());
}

void maybeWritePollDebugLine(const QString &message)
{
    if (qEnvironmentVariableIntValue("GEMINI_QUOTA_DEBUG") != 1) {
        return;
    }
    QString baseDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (baseDir.isEmpty()) {
        return;
    }
    QDir().mkpath(baseDir);
    QFile file(baseDir + QStringLiteral("/quota_debug.log"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        return;
    }
    const QString line = QStringLiteral("[%1] %2\n")
        .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate), message);
    file.write(line.toUtf8());
}

QString firstNormalizedTierFromObject(const QJsonObject &obj, const QStringList &keys)
{
    for (const QString &key : keys) {
        if (!obj.contains(key)) {
            continue;
        }
        const QJsonValue val = obj.value(key);
        if (val.isString()) {
            const QString norm = QuotaStore::normalize_tier(val.toString());
            if (!norm.isEmpty()) {
                return norm;
            }
        }
    }
    return QString();
}

}

QString AntigravityParser::extractCsrfToken(const QString &commandLine)
{
    return extractCommandLineFlag(
        commandLine,
        {QStringLiteral("--csrf_token"), QStringLiteral("--csrf-token")}
    );
}

QString AntigravityParser::extractUserDataDir(const QString &commandLine)
{
    return extractCommandLineFlag(
        commandLine,
        {QStringLiteral("--user-data-dir"), QStringLiteral("--user_data_dir")}
    );
}

std::optional<DaemonDiscoveryInfo> AntigravityParser::parseDaemonDiscoveryJson(const QByteArray &jsonBytes)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::nullopt;
    }

    const QJsonObject root = doc.object();

    auto readPort = [&](const QStringList &keys) -> uint16_t {
        for (const QString &key : keys) {
            if (!root.contains(key)) {
                continue;
            }
            const QJsonValue val = root.value(key);
            qint64 portVal = 0;
            if (val.isDouble()) {
                portVal = static_cast<qint64>(val.toDouble());
            } else if (val.isString()) {
                bool ok = false;
                const qint64 parsed = val.toString().trimmed().toLongLong(&ok);
                if (ok) {
                    portVal = parsed;
                }
            }
            if (portVal > 0 && portVal <= 65535) {
                return static_cast<uint16_t>(portVal);
            }
        }
        return 0;
    };

    QString csrfToken;
    static const QStringList tokenKeys = {
        QStringLiteral("csrfToken"),
        QStringLiteral("csrf_token"),
        QStringLiteral("token")
    };
    for (const QString &key : tokenKeys) {
        const QString val = root.value(key).toString().trimmed();
        if (!val.isEmpty()) {
            csrfToken = val;
            break;
        }
    }

    const uint16_t httpPort = readPort({QStringLiteral("httpPort"), QStringLiteral("http_port"), QStringLiteral("port")});
    const uint16_t httpsPort = readPort({QStringLiteral("httpsPort"), QStringLiteral("https_port")});

    if (csrfToken.isEmpty() || (httpPort == 0 && httpsPort == 0)) {
        return std::nullopt;
    }

    uint32_t pid = 0;
    const QJsonValue pidVal = root.value(QStringLiteral("pid"));
    if (pidVal.isDouble()) {
        const qint64 raw = static_cast<qint64>(pidVal.toDouble());
        if (raw > 0) {
            pid = static_cast<uint32_t>(raw);
        }
    } else if (pidVal.isString()) {
        bool ok = false;
        const uint32_t raw = pidVal.toString().trimmed().toUInt(&ok);
        if (ok && raw > 0) {
            pid = raw;
        }
    }

    DaemonDiscoveryInfo info;
    info.pid = pid;
    info.httpPort = httpPort;
    info.httpsPort = httpsPort;
    info.csrfToken = csrfToken;
    return info;
}

QString SshRemoteTarget::cacheKey() const
{
    QString targetName = host.trimmed().toLower();
    if (!user.trimmed().isEmpty() && !targetName.contains(QLatin1Char('@'))) {
        targetName = user.trimmed().toLower() + QLatin1Char('@') + targetName;
    }
    return QStringLiteral("%1:%2").arg(targetName).arg(port);
}

QString SshRemoteTarget::displayHost() const
{
    QString out = host.trimmed();
    if (!user.trimmed().isEmpty() && !out.contains(QLatin1Char('@'))) {
        out = user.trimmed() + QLatin1Char('@') + out;
    }
    if (port > 0) {
        out += QStringLiteral(":%1").arg(port);
    }
    return out;
}

bool AntigravityParser::isValidSshHostToken(const QString &token)
{
    const QString trimmed = token.trimmed();
    if (trimmed.isEmpty() || trimmed.length() > 255 || trimmed.startsWith(QLatin1Char('-'))) {
        return false;
    }
    static const QRegularExpression validHostRegex(QStringLiteral("^[A-Za-z0-9._@:\\[\\]-]+$"));
    return validHostRegex.match(trimmed).hasMatch();
}

std::optional<SshRemoteTarget> AntigravityParser::extractSshTargetFromCommandLine(const QString &commandLine)
{
    QStringList tokens;
    QString current;
    QChar quoteChar;
    bool inToken = false;

    for (int i = 0; i < commandLine.length(); ++i) {
        const QChar ch = commandLine.at(i);
        if (!quoteChar.isNull()) {
            if (ch == quoteChar) {
                quoteChar = QChar();
            } else {
                current.append(ch);
            }
            inToken = true;
        } else if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
            quoteChar = ch;
            inToken = true;
        } else if (ch.isSpace()) {
            if (inToken) {
                tokens.append(current);
                current.clear();
                inToken = false;
            }
        } else {
            current.append(ch);
            inToken = true;
        }
    }
    if (inToken) {
        tokens.append(current);
    }

    if (tokens.size() < 2) {
        return std::nullopt;
    }

    const QString exeBase = QFileInfo(QDir::fromNativeSeparators(tokens[0])).fileName().toLower();
    if (exeBase != QStringLiteral("ssh") && exeBase != QStringLiteral("ssh.exe")) {
        return std::nullopt;
    }

    static const QString valueOptions = QStringLiteral("BbcDEeFIiJLlmOopQRSwW");
    SshRemoteTarget target;

    for (int i = 1; i < tokens.size(); ++i) {
        const QString &tok = tokens[i];
        if (tok == QStringLiteral("--")) {
            if (i + 1 < tokens.size()) {
                const QString candidate = tokens[i + 1].trimmed();
                if (!isValidSshHostToken(candidate)) {
                    return std::nullopt;
                }
                target.host = candidate;
                return target;
            }
            return std::nullopt;
        }

        if (tok.startsWith(QLatin1Char('-')) && tok.length() >= 2) {
            const QChar optChar = tok.at(1);
            if (valueOptions.contains(optChar)) {
                QString optVal;
                if (tok.length() > 2) {
                    optVal = tok.mid(2);
                } else if (i + 1 < tokens.size()) {
                    optVal = tokens[++i];
                }
                if (optChar == QLatin1Char('l')) {
                    const QString cleanUser = optVal.trimmed();
                    if (isValidSshHostToken(cleanUser)) {
                        target.user = cleanUser;
                    }
                } else if (optChar == QLatin1Char('p')) {
                    bool ok = false;
                    const uint32_t parsedPort = optVal.trimmed().toUInt(&ok);
                    if (ok && parsedPort > 0 && parsedPort <= 65535) {
                        target.port = static_cast<uint16_t>(parsedPort);
                    }
                } else if (optChar == QLatin1Char('F')) {
                    target.configFile = optVal.trimmed();
                }
            }
            continue;
        }

        if (!isValidSshHostToken(tok)) {
            return std::nullopt;
        }
        target.host = tok.trimmed();
        return target;
    }

    return std::nullopt;
}

QStringList AntigravityParser::parseConfiguredSshHosts(const QString &settingValue)
{
    QStringList out;
    QSet<QString> seen;
    static const QRegularExpression splitRegex(QStringLiteral("[,;\\r\\n]+"));
    const QStringList parts = settingValue.split(splitRegex, Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        const QString clean = part.trimmed();
        if (!isValidSshHostToken(clean)) {
            continue;
        }
        const QString lower = clean.toLower();
        if (!seen.contains(lower)) {
            seen.insert(lower);
            out.append(clean);
        }
    }
    return out;
}

std::vector<RemoteSshPayload> AntigravityParser::parseRemoteSshPollOutput(const QByteArray &stdoutBytes)
{
    std::vector<RemoteSshPayload> results;
    QByteArray trimmed = stdoutBytes.trimmed();
    if (trimmed.isEmpty()) {
        return results;
    }

    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        const int firstBrace = trimmed.indexOf('{');
        const int lastBrace = trimmed.lastIndexOf('}');
        if (firstBrace != -1 && lastBrace > firstBrace) {
            doc = QJsonDocument::fromJson(trimmed.mid(firstBrace, lastBrace - firstBrace + 1), &err);
        }
    }
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return results;
    }

    const QJsonValue daemonsVal = doc.object().value(QStringLiteral("daemons"));
    if (!daemonsVal.isArray()) {
        return results;
    }

    const QJsonArray daemonsArr = daemonsVal.toArray();
    results.reserve(daemonsArr.size());
    for (const auto &item : daemonsArr) {
        if (!item.isObject()) {
            continue;
        }
        const QJsonObject obj = item.toObject();
        const QJsonValue statusVal = obj.value(QStringLiteral("userStatus"));
        if (!statusVal.isObject()) {
            continue;
        }

        RemoteSshPayload payload;
        const QJsonValue pidVal = obj.value(QStringLiteral("pid"));
        if (pidVal.isDouble()) {
            const qint64 rawPid = static_cast<qint64>(pidVal.toDouble());
            if (rawPid > 0) {
                payload.pid = static_cast<uint32_t>(rawPid);
            }
        }
        payload.userStatusJson = QJsonDocument(statusVal.toObject()).toJson(QJsonDocument::Compact);
        const QJsonValue summaryVal = obj.value(QStringLiteral("quotaSummary"));
        if (summaryVal.isObject()) {
            payload.quotaSummaryJson = QJsonDocument(summaryVal.toObject()).toJson(QJsonDocument::Compact);
        }
        results.push_back(std::move(payload));
    }
    return results;
}

QString AntigravityParser::parseUserEmail(const QByteArray &jsonBytes)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return QString();
    }

    const QJsonObject root = doc.object();

    if (root.contains(QStringLiteral("userStatus"))) {
        const QJsonObject userStatus = root.value(QStringLiteral("userStatus")).toObject();
        if (userStatus.contains(QStringLiteral("email"))) {
            return userStatus.value(QStringLiteral("email")).toString().trimmed();
        }
        if (userStatus.contains(QStringLiteral("user"))) {
            const QJsonObject user = userStatus.value(QStringLiteral("user")).toObject();
            if (user.contains(QStringLiteral("email"))) {
                return user.value(QStringLiteral("email")).toString().trimmed();
            }
        }
    }

    if (root.contains(QStringLiteral("user"))) {
        const QJsonObject user = root.value(QStringLiteral("user")).toObject();
        if (user.contains(QStringLiteral("email"))) {
            return user.value(QStringLiteral("email")).toString().trimmed();
        }
    }

    if (root.contains(QStringLiteral("email"))) {
        return root.value(QStringLiteral("email")).toString().trimmed();
    }

    return QString();
}

QString AntigravityParser::parsePlanTier(const QByteArray &jsonBytes)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return QString();
    }

    const QStringList directKeys = {
        QStringLiteral("planName"),
        QStringLiteral("teamsTier"),
        QStringLiteral("tier"),
        QStringLiteral("subscriptionTier"),
        QStringLiteral("name"),
        QStringLiteral("id")
    };

    const QJsonObject root = doc.object();
    std::vector<QJsonObject> candidates;
    if (root.contains(QStringLiteral("userStatus"))) {
        const QJsonObject us = root.value(QStringLiteral("userStatus")).toObject();
        if (us.contains(QStringLiteral("planStatus"))) {
            const QJsonObject ps = us.value(QStringLiteral("planStatus")).toObject();
            if (ps.contains(QStringLiteral("planInfo"))) {
                candidates.push_back(ps.value(QStringLiteral("planInfo")).toObject());
            }
            candidates.push_back(ps);
        }
        if (us.contains(QStringLiteral("userTier"))) {
            candidates.push_back(us.value(QStringLiteral("userTier")).toObject());
        }
        candidates.push_back(us);
    }
    if (root.contains(QStringLiteral("planStatus"))) {
        const QJsonObject ps = root.value(QStringLiteral("planStatus")).toObject();
        if (ps.contains(QStringLiteral("planInfo"))) {
            candidates.push_back(ps.value(QStringLiteral("planInfo")).toObject());
        }
        candidates.push_back(ps);
    }
    if (root.contains(QStringLiteral("planInfo"))) {
        candidates.push_back(root.value(QStringLiteral("planInfo")).toObject());
    }
    if (root.contains(QStringLiteral("userTier"))) {
        candidates.push_back(root.value(QStringLiteral("userTier")).toObject());
    }
    if (root.contains(QStringLiteral("userQuotaSummary"))) {
        candidates.push_back(root.value(QStringLiteral("userQuotaSummary")).toObject());
    }
    if (root.contains(QStringLiteral("response")) && root.value(QStringLiteral("response")).isObject()) {
        candidates.push_back(root.value(QStringLiteral("response")).toObject());
    }
    candidates.push_back(root);

    for (const QJsonObject &obj : candidates) {
        const QString found = firstNormalizedTierFromObject(obj, directKeys);
        if (!found.isEmpty()) {
            return found;
        }
    }

    return QString();
}

std::vector<QuotaModelItem> AntigravityParser::mergeQuotas(const std::vector<QuotaModelItem> &primary,
                                                           const std::vector<QuotaModelItem> &secondary)
{
    std::vector<QuotaModelItem> merged;
    merged.reserve(primary.size() + secondary.size());
    QSet<QString> seenKeys;

    auto appendUnique = [&](const std::vector<QuotaModelItem> &source) {
        for (const auto &item : source) {
            const QString cleanGroup = item.modelGroup.trimmed();
            if (cleanGroup.isEmpty()) {
                continue;
            }
            const QString normWindow = (item.windowType == QStringLiteral("weekly"))
                ? QStringLiteral("weekly")
                : QStringLiteral("5h");
            const QString key = cleanGroup.toLower() + QStringLiteral("|") + normWindow;
            if (seenKeys.contains(key)) {
                continue;
            }
            seenKeys.insert(key);
            QuotaModelItem copy = item;
            copy.modelGroup = cleanGroup;
            copy.windowType = normWindow;
            if (copy.poolGroup.isEmpty()) {
                copy.poolGroup = QuotaStore::classify_pool(cleanGroup);
            }
            merged.push_back(std::move(copy));
        }
    };

    appendUnique(primary);
    appendUnique(secondary);
    return merged;
}

std::vector<QuotaModelItem> AntigravityParser::parseQuotaSummary(const QByteArray &jsonBytes)
{
    std::vector<QuotaModelItem> results;
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return results;
    }

    const int64_t nowEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    const QJsonObject root = doc.object();

    auto inspectContainer = [&](const QJsonObject &container) {
        static const QStringList groupKeys = {
            QStringLiteral("groups"),
            QStringLiteral("quotaGroups"),
            QStringLiteral("quota_groups"),
            QStringLiteral("modelGroups"),
            QStringLiteral("model_groups"),
            QStringLiteral("pools"),
            QStringLiteral("quotaPools"),
            QStringLiteral("quota_pools")
        };

        for (const QString &key : groupKeys) {
            if (container.contains(key) && container.value(key).isArray()) {
                std::vector<QuotaModelItem> batch;
                parseGroupsArray(container.value(key).toArray(), nowEpoch, batch);
                results = mergeQuotas(results, batch);
            }
        }

        static const QStringList arrayKeys = {
            QStringLiteral("quotaSnapshots"),
            QStringLiteral("modelQuotas"),
            QStringLiteral("quotas"),
            QStringLiteral("buckets"),
            QStringLiteral("poolQuotas"),
            QStringLiteral("quotaBuckets"),
            QStringLiteral("quota_buckets"),
            QStringLiteral("limits"),
            QStringLiteral("windows"),
            QStringLiteral("quotaWindows"),
            QStringLiteral("quota_windows")
        };

        for (const QString &key : arrayKeys) {
            if (container.contains(key) && container.value(key).isArray()) {
                std::vector<QuotaModelItem> batch;
                parseQuotaArray(container.value(key).toArray(), nowEpoch, batch);
                results = mergeQuotas(results, batch);
            }
        }

        if (container.contains(QStringLiteral("models")) && container.value(QStringLiteral("models")).isObject()) {
            std::vector<QuotaModelItem> batch;
            parseModelsMap(container.value(QStringLiteral("models")).toObject(), nowEpoch, batch);
            results = mergeQuotas(results, batch);
        }
    };

    if (root.contains(QStringLiteral("response")) && root.value(QStringLiteral("response")).isObject()) {
        const QJsonObject resp = root.value(QStringLiteral("response")).toObject();
        if (resp.contains(QStringLiteral("userQuotaSummary")) && resp.value(QStringLiteral("userQuotaSummary")).isObject()) {
            inspectContainer(resp.value(QStringLiteral("userQuotaSummary")).toObject());
        }
        if (resp.contains(QStringLiteral("quotaSummary")) && resp.value(QStringLiteral("quotaSummary")).isObject()) {
            inspectContainer(resp.value(QStringLiteral("quotaSummary")).toObject());
        }
        inspectContainer(resp);
    }
    if (root.contains(QStringLiteral("userQuotaSummary")) && root.value(QStringLiteral("userQuotaSummary")).isObject()) {
        inspectContainer(root.value(QStringLiteral("userQuotaSummary")).toObject());
    }
    if (root.contains(QStringLiteral("quotaSummary")) && root.value(QStringLiteral("quotaSummary")).isObject()) {
        inspectContainer(root.value(QStringLiteral("quotaSummary")).toObject());
    }
    if (root.contains(QStringLiteral("userStatus")) && root.value(QStringLiteral("userStatus")).isObject()) {
        const QJsonObject us = root.value(QStringLiteral("userStatus")).toObject();
        if (us.contains(QStringLiteral("userQuotaSummary")) && us.value(QStringLiteral("userQuotaSummary")).isObject()) {
            inspectContainer(us.value(QStringLiteral("userQuotaSummary")).toObject());
        }
        if (us.contains(QStringLiteral("quotaSummary")) && us.value(QStringLiteral("quotaSummary")).isObject()) {
            inspectContainer(us.value(QStringLiteral("quotaSummary")).toObject());
        }
        inspectContainer(us);
    }
    inspectContainer(root);

    if (!hasAnyWeekly(results)) {
        std::vector<QuotaModelItem> recursiveItems;
        collectRecursiveQuotaItems(root, {}, QString(), QString(), nowEpoch, 0, recursiveItems);
        results = mergeQuotas(results, recursiveItems);
    }

    return results;
}

UserStatusParseResult AntigravityParser::parseUserStatus(const QByteArray &jsonBytes)
{
    UserStatusParseResult result;
    result.email = parseUserEmail(jsonBytes);
    result.planTier = parsePlanTier(jsonBytes);

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return result;
    }

    const int64_t nowEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    const QJsonObject root = doc.object();
    QJsonObject userStatusObj = root;
    QJsonObject cascadeData;

    if (root.contains(QStringLiteral("userStatus")) && root.value(QStringLiteral("userStatus")).isObject()) {
        userStatusObj = root.value(QStringLiteral("userStatus")).toObject();
        if (userStatusObj.contains(QStringLiteral("cascadeModelConfigData"))) {
            cascadeData = userStatusObj.value(QStringLiteral("cascadeModelConfigData")).toObject();
        }
    } else if (root.contains(QStringLiteral("cascadeModelConfigData"))) {
        cascadeData = root.value(QStringLiteral("cascadeModelConfigData")).toObject();
    }

    QJsonArray configs;
    if (cascadeData.contains(QStringLiteral("clientModelConfigs"))) {
        configs = cascadeData.value(QStringLiteral("clientModelConfigs")).toArray();
    } else if (cascadeData.contains(QStringLiteral("modelConfigs"))) {
        configs = cascadeData.value(QStringLiteral("modelConfigs")).toArray();
    }

    for (const auto &val : configs) {
        if (!val.isObject()) {
            continue;
        }
        appendQuotaEntriesForObject(val.toObject(), QString(), QString(), nowEpoch, false, result.modelQuotas);
    }

    if (cascadeData.contains(QStringLiteral("groups")) && cascadeData.value(QStringLiteral("groups")).isArray()) {
        std::vector<QuotaModelItem> batch;
        parseGroupsArray(cascadeData.value(QStringLiteral("groups")).toArray(), nowEpoch, batch);
        result.modelQuotas = mergeQuotas(result.modelQuotas, batch);
    }

    if (cascadeData.contains(QStringLiteral("models")) && cascadeData.value(QStringLiteral("models")).isObject()) {
        std::vector<QuotaModelItem> batch;
        parseModelsMap(cascadeData.value(QStringLiteral("models")).toObject(), nowEpoch, batch);
        result.modelQuotas = mergeQuotas(result.modelQuotas, batch);
    }

    if (userStatusObj.contains(QStringLiteral("models")) && userStatusObj.value(QStringLiteral("models")).isObject()) {
        std::vector<QuotaModelItem> batch;
        parseModelsMap(userStatusObj.value(QStringLiteral("models")).toObject(), nowEpoch, batch);
        result.modelQuotas = mergeQuotas(result.modelQuotas, batch);
    }

    const std::vector<QuotaModelItem> summaryQuotas = parseQuotaSummary(jsonBytes);
    result.modelQuotas = mergeQuotas(result.modelQuotas, summaryQuotas);

    if (!hasAnyWeekly(result.modelQuotas)) {
        std::vector<QuotaModelItem> recursiveItems;
        collectRecursiveQuotaItems(root, {}, QString(), QString(), nowEpoch, 0, recursiveItems);
        result.modelQuotas = mergeQuotas(result.modelQuotas, recursiveItems);
    }

    return result;
}

AntigravityPollerWorker::AntigravityPollerWorker(std::shared_ptr<QuotaStore> store,
                                                 std::shared_ptr<LiveSessionRegistry> liveRegistry,
                                                 QObject *parent)
    : QObject(parent)
    , m_store(std::move(store))
    , m_liveRegistry(std::move(liveRegistry))
{
}

AntigravityPollerWorker::~AntigravityPollerWorker()
{
    m_running = false;
    if (m_localPollTimer) {
        m_localPollTimer->stop();
    }
    if (m_backgroundPollTimer) {
        m_backgroundPollTimer->stop();
    }
    if (m_remoteSshPollTimer) {
        m_remoteSshPollTimer->stop();
    }
    const auto childProcs = findChildren<QProcess*>();
    for (QProcess *proc : childProcs) {
        if (!proc) {
            continue;
        }
        disconnect(proc, nullptr, this, nullptr);
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(500);
        }
    }
}

void AntigravityPollerWorker::start()
{
    if (thread() != QThread::currentThread()) {
        QMetaObject::invokeMethod(this, "start", Qt::QueuedConnection);
        return;
    }
    if (!m_networkManager) {
        m_networkManager = std::make_unique<QNetworkAccessManager>(this);
    }
    if (!m_localPollTimer) {
        m_localPollTimer = new QTimer(this);
        m_localPollTimer->setSingleShot(true);
        connect(m_localPollTimer, &QTimer::timeout, this, &AntigravityPollerWorker::performLocalPoll);
    } else {
        m_localPollTimer->setSingleShot(true);
    }
    if (!m_backgroundPollTimer) {
        m_backgroundPollTimer = new QTimer(this);
        m_backgroundPollTimer->setTimerType(Qt::PreciseTimer);
        connect(m_backgroundPollTimer, &QTimer::timeout, this, [this] {
            // A delayed previous poll must not cause the next scheduled refresh to be skipped.
            m_forceCodexPollNow = true;
            performBackgroundPoll();
        });
    }
    if (!m_remoteSshPollTimer) {
        m_remoteSshPollTimer = new QTimer(this);
        connect(m_remoteSshPollTimer, &QTimer::timeout, this, &AntigravityPollerWorker::performRemoteSshPoll);
    }
    m_running = true;
    m_pendingLocalPoll = false;
    m_pendingBackgroundPoll = false;
    m_backgroundPollTimer->start(QuotaPreferences::load(*m_store).refreshSeconds * 1000);
    m_remoteSshPollTimer->start(10000);
    performLocalPoll();
    performRemoteSshPoll();
    performBackgroundPoll();
}

void AntigravityPollerWorker::stop()
{
    if (thread() != QThread::currentThread()) {
        QMetaObject::invokeMethod(this, "stop", Qt::QueuedConnection);
        return;
    }
    m_running = false;
    m_pendingLocalPoll = false;
    m_pendingBackgroundPoll = false;
    if (m_localPollTimer) {
        m_localPollTimer->stop();
    }
    if (m_backgroundPollTimer) {
        m_backgroundPollTimer->stop();
    }
    if (m_remoteSshPollTimer) {
        m_remoteSshPollTimer->stop();
    }
    const auto childProcs = findChildren<QProcess*>();
    for (QProcess *proc : childProcs) {
        if (!proc) {
            continue;
        }
        disconnect(proc, nullptr, this, nullptr);
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(500);
        }
        proc->deleteLater();
    }
    m_inflightSshTargets.clear();
}

void AntigravityPollerWorker::poll_now()
{
    if (thread() != QThread::currentThread()) {
        QMetaObject::invokeMethod(this, "poll_now", Qt::QueuedConnection);
        return;
    }
    if (m_backgroundPollTimer && m_backgroundPollTimer->isActive()) {
        const int refreshMs = QuotaPreferences::load(*m_store).refreshSeconds * 1000;
        if (refreshMs != m_backgroundPollTimer->interval()) {
            m_backgroundPollTimer->setInterval(refreshMs);
        }
    }
    m_sshBackoffUntilEpoch.clear();
    m_forceRemoteSshNow = true;
    m_forceCodexPollNow = true;
    if (m_localPollInProgress) {
        m_pendingLocalPoll = true;
        m_pendingBackgroundPoll = true;
        return;
    }
    performLocalPoll();
    performRemoteSshPoll();
    performBackgroundPoll();
}

void AntigravityPollerWorker::poll_antigravity_now()
{
    if (m_localPollInProgress) {
        m_pendingLocalPoll = true;
        m_pendingBackgroundPoll = true;
        return;
    }
    performLocalPoll();
    performBackgroundPoll();
}

void AntigravityPollerWorker::poll_remote_ssh_now()
{
    m_forceRemoteSshNow = true;
    performRemoteSshPoll();
}

void AntigravityPollerWorker::registerPendingProfileDir(const QString &userDataDir)
{
    if (thread() != QThread::currentThread()) {
        QMetaObject::invokeMethod(
            this,
            "registerPendingProfileDir",
            Qt::QueuedConnection,
            Q_ARG(QString, userDataDir)
        );
        return;
    }

    if (userDataDir.isEmpty()) {
        return;
    }

    const QString nativeDir = QDir::toNativeSeparators(userDataDir);
    const QString cleanNew = QDir::cleanPath(QDir::fromNativeSeparators(nativeDir));
    for (const QString &existing : std::as_const(m_pendingProfileDirs)) {
        if (QDir::cleanPath(QDir::fromNativeSeparators(existing)).compare(cleanNew, Qt::CaseInsensitive) == 0) {
            return;
        }
    }
    m_pendingProfileDirs.append(nativeDir);
}

void AntigravityPollerWorker::publishMergedLiveSessions()
{
    if (!m_liveRegistry) {
        return;
    }

    QHash<QString, LiveAccountSession> merged = m_localLiveSessions;
    for (auto it = m_remoteLiveSessions.constBegin(); it != m_remoteLiveSessions.constEnd(); ++it) {
        auto existing = merged.find(it.key());
        if (existing == merged.end()) {
            merged.insert(it.key(), it.value());
        } else {
            if (existing->surface.isEmpty() && !it.value().surface.isEmpty()) {
                existing->surface = it.value().surface;
            }
            if (existing->hostPid == 0 && it.value().hostPid > 0) {
                existing->hostPid = it.value().hostPid;
            }
            for (const QString &surf : it.value().surfaces) {
                if (!surf.isEmpty() && !existing->surfaces.contains(surf)) {
                    existing->surfaces.append(surf);
                }
            }
            for (auto pidIt = it.value().surfaceHostPids.constBegin(); pidIt != it.value().surfaceHostPids.constEnd(); ++pidIt) {
                if (pidIt.value() > 0 && existing->surfaceHostPids.value(pidIt.key(), 0) == 0) {
                    existing->surfaceHostPids.insert(pidIt.key(), pidIt.value());
                }
            }
        }
    }

    QMutexLocker locker(&m_liveRegistry->mutex);
    m_liveRegistry->sessions = std::move(merged);
    m_liveRegistry->remoteSshStatuses = m_remoteSshStatuses;
}

void AntigravityPollerWorker::rebuildRemoteStateAndPublish()
{
    m_activeRemoteEmails.clear();
    m_remoteLiveSessions.clear();

    for (auto hostIt = m_remoteHostActiveEmails.constBegin(); hostIt != m_remoteHostActiveEmails.constEnd(); ++hostIt) {
        for (const QString &emailLower : hostIt.value()) {
            m_activeRemoteEmails.insert(emailLower);
        }
    }

    for (auto hostIt = m_remoteHostLiveSessions.constBegin(); hostIt != m_remoteHostLiveSessions.constEnd(); ++hostIt) {
        for (auto sessIt = hostIt.value().constBegin(); sessIt != hostIt.value().constEnd(); ++sessIt) {
            auto existing = m_remoteLiveSessions.find(sessIt.key());
            if (existing == m_remoteLiveSessions.end()) {
                m_remoteLiveSessions.insert(sessIt.key(), sessIt.value());
            } else {
                for (const QString &surf : sessIt.value().surfaces) {
                    if (!surf.isEmpty() && !existing->surfaces.contains(surf)) {
                        existing->surfaces.append(surf);
                    }
                }
                for (auto pidIt = sessIt.value().surfaceHostPids.constBegin(); pidIt != sessIt.value().surfaceHostPids.constEnd(); ++pidIt) {
                    if (pidIt.value() > 0 && existing->surfaceHostPids.value(pidIt.key(), 0) == 0) {
                        existing->surfaceHostPids.insert(pidIt.key(), pidIt.value());
                    }
                }
            }
        }
    }

    publishMergedLiveSessions();
}

std::vector<SshRemoteTarget> AntigravityPollerWorker::collectRemoteSshTargets() const
{
    std::vector<SshRemoteTarget> combined;
    QSet<QString> seenKeys;
    QSet<QString> seenHosts;

    bool autoDetectEnabled = true;
    QString configuredHostsRaw;
    if (m_store) {
        QString autoVal;
        if (m_store->get_setting(QStringLiteral("remote_ssh_auto_detect"), autoVal) &&
            autoVal == QStringLiteral("0")) {
            autoDetectEnabled = false;
        }
        m_store->get_setting(QStringLiteral("remote_ssh_hosts"), configuredHostsRaw);
    }

    if (autoDetectEnabled) {
        for (const auto &target : m_autoDetectedSshTargets) {
            const QString key = target.cacheKey();
            if (!seenKeys.contains(key)) {
                seenKeys.insert(key);
                seenHosts.insert(target.host.trimmed().toLower());
                combined.push_back(target);
            }
        }
    }

    const QStringList manualHosts = AntigravityParser::parseConfiguredSshHosts(configuredHostsRaw);
    for (const QString &hostStr : manualHosts) {
        SshRemoteTarget target;
        target.host = hostStr;
        target.autoDetected = false;
        const QString key = target.cacheKey();
        const QString hostLower = target.host.trimmed().toLower();
        if (!seenKeys.contains(key) && !seenHosts.contains(hostLower)) {
            seenKeys.insert(key);
            seenHosts.insert(hostLower);
            combined.push_back(std::move(target));
        }
    }

    return combined;
}

void AntigravityPollerWorker::performRemoteSshPoll()
{
    if (!m_running) {
        return;
    }

    const bool forceNow = m_forceRemoteSshNow;
    m_forceRemoteSshNow = false;

    const auto targets = collectRemoteSshTargets();
    QSet<QString> activeKeys;
    for (const auto &t : targets) {
        activeKeys.insert(t.cacheKey());
    }

    bool pruned = false;
    const auto prevStatusKeys = m_remoteSshStatuses.keys();
    for (const QString &k : prevStatusKeys) {
        if (!activeKeys.contains(k)) {
            m_remoteSshStatuses.remove(k);
            pruned = true;
        }
    }
    const auto prevEmailKeys = m_remoteHostActiveEmails.keys();
    for (const QString &k : prevEmailKeys) {
        if (!activeKeys.contains(k)) {
            m_remoteHostActiveEmails.remove(k);
            m_remoteHostLiveSessions.remove(k);
            pruned = true;
        }
    }
    if (pruned) {
        rebuildRemoteStateAndPublish();
        emit remote_ssh_status_changed();
        emit quotas_updated();
    }

    const int64_t nowSec = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    for (const auto &target : targets) {
        const QString key = target.cacheKey();
        if (m_inflightSshTargets.contains(key)) {
            continue;
        }
        if (!forceNow && m_sshBackoffUntilEpoch.value(key, 0) > nowSec) {
            continue;
        }
        startRemoteSshProcess(target);
    }
}

void AntigravityPollerWorker::startRemoteSshProcess(const SshRemoteTarget &target)
{
    QString sshExe = QStandardPaths::findExecutable(QStringLiteral("ssh"));
#ifdef Q_OS_WIN
    if (sshExe.isEmpty()) {
        const QString winOpenSsh = QStringLiteral("C:/Windows/System32/OpenSSH/ssh.exe");
        if (QFile::exists(winOpenSsh)) {
            sshExe = winOpenSsh;
        }
    }
#endif
    const QString key = target.cacheKey();
    if (sshExe.isEmpty()) {
        RemoteSshHostStatus st;
        st.host = target.displayHost();
        st.connected = false;
        st.authRequired = false;
        st.message = QStringLiteral("OpenSSH client not found");
        st.updatedEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
        m_remoteSshStatuses[key] = st;
        m_sshBackoffUntilEpoch[key] = st.updatedEpoch + 60;
        publishMergedLiveSessions();
        emit remote_ssh_status_changed();
        return;
    }

    static const QByteArray remotePyScript = QByteArray(
        "import os,glob,json,ssl,urllib.request,urllib.error\n"
        "pids=set(int(e) for e in os.listdir('/proc') if e.isdigit())\n"
        "fs=[]\n"
        "for d in ('~/.gemini/antigravity/daemon','~/.gemini/antigravity-ide/daemon','~/.gemini/vscode/daemon'):\n"
        " p=os.path.expanduser(d)\n"
        " if os.path.isdir(p):fs.extend(glob.glob(os.path.join(p,'*.json')))\n"
        "fs.sort(key=os.path.getmtime,reverse=True)\n"
        "ctx=ssl._create_unverified_context()\n"
        "mb=b'{\"metadata\":{\"ideName\":\"antigravity\",\"extensionName\":\"antigravity\",\"locale\":\"en\"}}'\n"
        "eb=b'{}'\n"
        "qps=['/exa.language_server_pb.LanguageServerService/RetrieveUserQuotaSummary','/RetrieveUserQuotaSummary','/exa.language_server_pb.LanguageServerService/GetUserQuotaSummary','/exa.language_server_pb.LanguageServerService/GetQuotaSummary']\n"
        "def post(sc,pt,pa,tok,bd):\n"
        " u=f'{sc}://127.0.0.1:{pt}{pa}'\n"
        " r=urllib.request.Request(u,data=bd,headers={'Content-Type':'application/json','X-Codeium-Csrf-Token':tok,'Connect-Protocol-Version':'1'},method='POST')\n"
        " try:\n"
        "  with urllib.request.urlopen(r,timeout=2,context=ctx if sc=='https' else None) as rs:\n"
        "   return 200,json.loads(rs.read())\n"
        " except urllib.error.HTTPError as e:return e.code,None\n"
        " except Exception:return 0,None\n"
        "seen=set();out=[]\n"
        "for f in fs[:30]:\n"
        " try:d=json.load(open(f))\n"
        " except Exception:continue\n"
        " pid=d.get('pid');tok=d.get('csrfToken') or d.get('csrf_token') or ''\n"
        " if not isinstance(pid,int) or pid not in pids or pid in seen or not tok:continue\n"
        " hp=d.get('httpPort') or d.get('http_port') or d.get('port') or 0\n"
        " hsp=d.get('httpsPort') or d.get('https_port') or 0\n"
        " for sc,pt in (('https',hsp),('http',hp)):\n"
        "  if not pt:continue\n"
        "  cd,st=post(sc,pt,'/exa.language_server_pb.LanguageServerService/GetUserStatus',tok,mb)\n"
        "  if cd in (400,500):cd,st=post(sc,pt,'/exa.language_server_pb.LanguageServerService/GetUserStatus',tok,eb)\n"
        "  us=st.get('userStatus') if isinstance(st,dict) and isinstance(st.get('userStatus'),dict) else {}\n"
        "  em=us.get('email') or (us.get('user') or {}).get('email') or (st.get('user') or {}).get('email') or (st.get('email') if isinstance(st,dict) else '')\n"
        "  if isinstance(st,dict) and em:\n"
        "   qs=None\n"
        "   for qp in qps:\n"
        "    qc,qo=post(sc,pt,qp,tok,mb)\n"
        "    if qc in (400,500) or (qc==200 and not qo):qc,qo=post(sc,pt,qp,tok,eb)\n"
        "    if isinstance(qo,dict) and qo:qs=qo;break\n"
        "   seen.add(pid);out.append({'pid':pid,'userStatus':st,'quotaSummary':qs});break\n"
        "print(json.dumps({'daemons':out}))\n"
    );

    const QString b64Script = QString::fromLatin1(remotePyScript.toBase64());
    const QString remoteCmd = QStringLiteral("python3 -c 'import base64;exec(base64.b64decode(\"%1\"))'").arg(b64Script);

    QStringList args;
    args << QStringLiteral("-o") << QStringLiteral("BatchMode=yes")
         << QStringLiteral("-o") << QStringLiteral("ConnectTimeout=4")
         << QStringLiteral("-o") << QStringLiteral("StrictHostKeyChecking=accept-new")
         << QStringLiteral("-o") << QStringLiteral("NumberOfPasswordPrompts=0")
         << QStringLiteral("-T");

    if (!target.configFile.isEmpty() && QFile::exists(target.configFile)) {
        args << QStringLiteral("-F") << target.configFile;
    }
    if (target.port > 0) {
        args << QStringLiteral("-p") << QString::number(target.port);
    }
    if (!target.user.isEmpty() && !target.host.contains(QLatin1Char('@'))) {
        args << QStringLiteral("-l") << target.user;
    }
    args << target.host << remoteCmd;

    QProcess *proc = new QProcess(this);
#ifdef Q_OS_WIN
    proc->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *createArgs) {
        createArgs->flags |= CREATE_NO_WINDOW;
    });
#endif

    m_inflightSshTargets.insert(key);
    auto timedOutFlag = std::make_shared<bool>(false);
    auto handledFlag = std::make_shared<bool>(false);

    QTimer *killTimer = new QTimer(proc);
    killTimer->setSingleShot(true);
    connect(killTimer, &QTimer::timeout, proc, [proc, timedOutFlag]() {
        if (proc->state() != QProcess::NotRunning) {
            *timedOutFlag = true;
            proc->kill();
        }
    });

    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, proc, killTimer, target, timedOutFlag, handledFlag](int exitCode, QProcess::ExitStatus exitStatus) {
                if (*handledFlag) {
                    return;
                }
                *handledFlag = true;
                killTimer->stop();
                const QByteArray stdOut = proc->readAllStandardOutput();
                const QByteArray stdErr = proc->readAllStandardError();
                proc->deleteLater();
                handleRemoteSshFinished(target, exitCode, exitStatus, stdOut, stdErr, *timedOutFlag);
            });

    connect(proc, &QProcess::errorOccurred, this,
            [this, proc, killTimer, target, timedOutFlag, handledFlag](QProcess::ProcessError procErr) {
                if (procErr != QProcess::FailedToStart || *handledFlag) {
                    return;
                }
                *handledFlag = true;
                killTimer->stop();
                const QByteArray stdErr = proc->readAllStandardError();
                proc->deleteLater();
                handleRemoteSshFinished(target, -1, QProcess::CrashExit, QByteArray(), stdErr, *timedOutFlag);
            });

    killTimer->start(6000);
    proc->start(sshExe, args, QIODevice::ReadOnly);
}

void AntigravityPollerWorker::handleRemoteSshFinished(const SshRemoteTarget &target,
                                                      int exitCode,
                                                      QProcess::ExitStatus exitStatus,
                                                      const QByteArray &stdOut,
                                                      const QByteArray &stdErr,
                                                      bool timedOut)
{
    const QString key = target.cacheKey();
    m_inflightSshTargets.remove(key);

    if (!m_running) {
        return;
    }

    const int64_t nowSec = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    RemoteSshHostStatus status;
    status.host = target.displayHost();
    status.updatedEpoch = nowSec;

    if (!timedOut && exitStatus == QProcess::NormalExit && exitCode == 0) {
        m_sshBackoffUntilEpoch.remove(key);
        const auto payloads = AntigravityParser::parseRemoteSshPollOutput(stdOut);
        QSet<QString> seenForHost;
        QHash<QString, LiveAccountSession> hostSessions;

        for (const auto &payload : payloads) {
            const UserStatusParseResult userStatus = AntigravityParser::parseUserStatus(payload.userStatusJson);
            if (userStatus.email.isEmpty()) {
                continue;
            }
            std::vector<QuotaModelItem> summaryQuotas;
            QString summaryTier;
            if (!payload.quotaSummaryJson.isEmpty()) {
                summaryQuotas = AntigravityParser::parseQuotaSummary(payload.quotaSummaryJson);
                summaryTier = AntigravityParser::parsePlanTier(payload.quotaSummaryJson);
            }
            const std::vector<QuotaModelItem> mergedQuotas = AntigravityParser::mergeQuotas(summaryQuotas, userStatus.modelQuotas);
            persistSidecarQuotas(
                userStatus,
                mergedQuotas,
                summaryTier,
                payload.pid,
                target.vsCodeHostPid,
                QStringLiteral("vscode"),
                QString(),
                seenForHost,
                hostSessions
            );
        }

        m_remoteHostActiveEmails[key] = seenForHost;
        m_remoteHostLiveSessions[key] = std::move(hostSessions);
        status.connected = true;
        status.authRequired = false;
        status.message = seenForHost.isEmpty()
            ? QStringLiteral("Connected to %1").arg(target.displayHost())
            : QStringLiteral("Live on %1").arg(target.displayHost());
    } else {
        m_remoteHostActiveEmails.remove(key);
        m_remoteHostLiveSessions.remove(key);
        m_sshBackoffUntilEpoch[key] = nowSec + 60;
        status.connected = false;

        const QString errLower = QString::fromUtf8(stdErr).toLower();
        if (errLower.contains(QStringLiteral("permission denied")) ||
            errLower.contains(QStringLiteral("publickey")) ||
            errLower.contains(QStringLiteral("authentication"))) {
            status.authRequired = true;
            status.message = QStringLiteral("SSH key sign-in needed for %1").arg(target.displayHost());
        } else if (timedOut) {
            status.message = QStringLiteral("Connection timed out for %1").arg(target.displayHost());
        } else if (errLower.contains(QStringLiteral("could not resolve")) ||
                   errLower.contains(QStringLiteral("connection refused")) ||
                   errLower.contains(QStringLiteral("no route"))) {
            status.message = QStringLiteral("Could not reach %1").arg(target.displayHost());
        } else {
            status.message = QStringLiteral("Could not connect to %1").arg(target.displayHost());
        }
    }

    m_remoteSshStatuses[key] = status;
    rebuildRemoteStateAndPublish();
    emit remote_ssh_status_changed();
    emit quotas_updated();
}

void AntigravityPollerWorker::performLocalPoll()
{
    if (m_localPollInProgress) {
        m_pendingLocalPoll = true;
        return;
    }
    m_localPollInProgress = true;
    if (m_localPollTimer && m_localPollTimer->isActive()) {
        m_localPollTimer->stop();
    }

    QSet<QString> newActiveEmails;
    QHash<QString, LiveAccountSession> newLiveSessions;
    const auto sidecars = discoverSidecars();
    maybeWritePollDebugLine(QStringLiteral("performLocalPoll sidecars=%1").arg(static_cast<int>(sidecars.size())));

    QSet<uint32_t> alivePids;
    for (const auto &sidecar : sidecars) {
        alivePids.insert(sidecar.pid);
        querySidecar(sidecar, newActiveEmails, newLiveSessions);
    }

    const CodexAuthSnapshot activeCodexAuth = CodexUsageClient::readActiveAuth();
    if (activeCodexAuth.valid && !activeCodexAuth.accountId.isEmpty()) {
        const QString codexKey = CodexParser::profileKey(activeCodexAuth);
        const QString codexKeyLower = codexKey.toLower();
        newActiveEmails.insert(codexKeyLower);

        LiveAccountSession codexSession;
        codexSession.accountEmail = codexKey;
        newLiveSessions.insert(codexKeyLower, codexSession);
    }

    m_localLiveSessions = std::move(newLiveSessions);
    publishMergedLiveSessions();

    const auto cachedKeys = m_sidecarCache.keys();
    for (uint32_t pid : cachedKeys) {
        if (!alivePids.contains(pid)) {
            m_sidecarCache.remove(pid);
        }
    }

    bool cleanedStaleActive = false;
    if (m_store) {
        const auto snapshots = m_store->load_snapshots();
        for (const auto &snap : snapshots) {
            const QString emailLower = snap.accountEmail.toLower();
            if (snap.syncState == QStringLiteral("active") &&
                !newActiveEmails.contains(emailLower) &&
                !m_activeRemoteEmails.contains(emailLower)) {
                const QString nextState = (snap.agHasData && snap.lastSyncedEpoch > 0)
                    ? QStringLiteral("idle")
                    : QStringLiteral("no_data");
                m_store->set_profile_sync_status(snap.accountEmail, nextState, 0, QString());
                cleanedStaleActive = true;
            }
        }
    }
    if (cleanedStaleActive) {
        emit quotas_updated();
    }

    bool anyClosedTransition = cleanedStaleActive;
    for (const QString &prevEmail : std::as_const(m_activeLocalEmails)) {
        if (!newActiveEmails.contains(prevEmail)) {
            anyClosedTransition = true;
            break;
        }
    }

    m_activeLocalEmails = newActiveEmails;
    m_localPollInProgress = false;
    emit poll_completed();

    const bool runFollowUpLocal = m_pendingLocalPoll;
    const bool runFollowUpBg = anyClosedTransition || m_pendingBackgroundPoll;
    m_pendingLocalPoll = false;
    m_pendingBackgroundPoll = false;

    if (m_running) {
        if (runFollowUpLocal) {
            m_pendingBackgroundPoll = runFollowUpBg;
            QTimer::singleShot(0, this, &AntigravityPollerWorker::performLocalPoll);
        } else if (m_localPollTimer) {
            m_localPollTimer->start(2000);
        }
        if (runFollowUpBg && !runFollowUpLocal) {
            performBackgroundPoll();
        }
    }
}

void AntigravityPollerWorker::performBackgroundPoll()
{
    if (!m_running || !m_store) {
        return;
    }
    if (m_localPollInProgress || m_backgroundPollInProgress) {
        m_pendingBackgroundPoll = true;
        return;
    }
    m_backgroundPollInProgress = true;
    m_pendingBackgroundPoll = false;
    if (!m_networkManager) {
        m_networkManager = std::make_unique<QNetworkAccessManager>(this);
    }

    const auto snapshots = m_store->load_snapshots();
    for (const auto &snap : snapshots) {
        if (snap.isCodex()) {
            continue;
        }
        const QString emailLower = snap.accountEmail.toLower();
        if (m_activeLocalEmails.contains(emailLower) ||
            m_activeRemoteEmails.contains(emailLower) ||
            m_inflightBackgroundEmails.contains(emailLower)) {
            continue;
        }

        if (snap.agUserDir.isEmpty() && snap.geminiCliHome.isEmpty()) {
            if (snap.hasAntigravitySignIn()) {
                // The desktop manages this sign-in. Quotas arrive from its live session.
                if (snap.syncState == QStringLiteral("sign_in_required")) {
                    m_store->set_profile_sync_status(snap.accountEmail, QStringLiteral("idle"), 0, QString());
                    emit quotas_updated();
                }
                continue;
            }
            const QString msg = QStringLiteral("Configure folder or sign in");
            if (snap.syncState != QStringLiteral("sign_in_required") || snap.syncError != msg) {
                m_store->set_profile_sync_status(snap.accountEmail, QStringLiteral("sign_in_required"), 0, msg);
                emit quotas_updated();
            }
            continue;
        }

        const auto tokenResult = m_oauthReader.getAccessToken(snap.agUserDir, snap.geminiCliHome, snap.accountEmail);
        if (tokenResult.requiresSignIn) {
            if (snap.agHasData && snap.lastSyncedEpoch > 0) {
                if (snap.syncState != QStringLiteral("idle") || !snap.syncError.isEmpty()) {
                    m_store->set_profile_sync_status(snap.accountEmail, QStringLiteral("idle"), 0, QString());
                    emit quotas_updated();
                }
            } else {
                const QString msg = tokenResult.errorMessage.isEmpty()
                    ? QStringLiteral("Sign in required")
                    : tokenResult.errorMessage;
                if (snap.syncState != QStringLiteral("sign_in_required") || snap.syncError != msg) {
                    m_store->set_profile_sync_status(snap.accountEmail, QStringLiteral("sign_in_required"), 0, msg);
                    emit quotas_updated();
                }
            }
            continue;
        }

        if (!tokenResult.isSuccess || tokenResult.accessToken.isEmpty()) {
            const QString msg = tokenResult.errorMessage.isEmpty()
                ? QStringLiteral("Could not refresh access")
                : tokenResult.errorMessage;
            if (snap.syncState != QStringLiteral("sync_error") || snap.syncError != msg) {
                m_store->set_profile_sync_status(snap.accountEmail, QStringLiteral("sync_error"), 0, msg);
                emit quotas_updated();
            }
            continue;
        }

        m_inflightBackgroundEmails.insert(emailLower);
        launchCloudCodeRequest(
            snap.accountEmail,
            tokenResult.accessToken,
            QStringLiteral("https://cloudcode-pa.googleapis.com/v1internal:retrieveUserQuotaSummary"),
            true
        );
    }

    const bool forceCodex = m_forceCodexPollNow;
    m_forceCodexPollNow = false;
    QString activeCodexKey;
    bool codexUpdated = false;
    QStringList newCodexKeys;
    CodexUsageClient::syncProfilesAndUsage(
        *m_store,
        *m_networkManager,
        forceCodex,
        m_backgroundPollTimer->interval() / 1000,
        m_lastCodexNetworkPollEpoch,
        activeCodexKey,
        codexUpdated,
        newCodexKeys
    );
    for (const QString &addedKey : std::as_const(newCodexKeys)) {
        emit profile_auto_added(addedKey);
    }
    if (codexUpdated) {
        emit quotas_updated();
        emit codex_quotas_updated();
    }
    m_backgroundPollInProgress = false;
    if (m_running && m_pendingBackgroundPoll) {
        QTimer::singleShot(0, this, &AntigravityPollerWorker::performBackgroundPoll);
    }
}

void AntigravityPollerWorker::launchCloudCodeRequest(const QString &accountEmail,
                                                     const QString &accessToken,
                                                     const QString &urlString,
                                                     bool allowSummaryFallback)
{
    if (!m_networkManager) {
        m_networkManager = std::make_unique<QNetworkAccessManager>(this);
    }

    const QUrl url(urlString);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GeminiQuotaTray/1.0"));
    request.setRawHeader("Authorization", QStringLiteral("Bearer %1").arg(accessToken).toUtf8());

    QNetworkReply *reply = m_networkManager->post(request, QByteArray("{}"));
    QTimer *timeoutTimer = new QTimer(reply);
    timeoutTimer->setSingleShot(true);
    connect(timeoutTimer, &QTimer::timeout, reply, &QNetworkReply::abort);
    timeoutTimer->start(5000);

    connect(reply, &QNetworkReply::finished, this, [this, reply, timeoutTimer, accountEmail, accessToken, urlString, allowSummaryFallback]() {
        timeoutTimer->stop();
        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray responseBody = reply->readAll();
        reply->deleteLater();

        const QString emailLower = accountEmail.toLower();

        if (netErr == QNetworkReply::NoError) {
            const auto quotas = AntigravityParser::parseQuotaSummary(responseBody);
            maybeWriteSchemaDebugLog(urlString, responseBody, quotas, statusCode);
            if (allowSummaryFallback && quotas.empty()) {
                launchCloudCodeRequest(
                    accountEmail,
                    accessToken,
                    QStringLiteral("https://cloudcode-pa.googleapis.com/v1internal:retrieveUserQuota"),
                    false
                );
                return;
            }
            const QString tier = AntigravityParser::parsePlanTier(responseBody);
            if (m_store) {
                if (!tier.isEmpty()) {
                    m_store->set_profile_detected_tier(accountEmail, tier);
                }
                if (!quotas.empty()) {
                    const int64_t nowEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
                    std::vector<AntigravityQuotaRecord> records;
                    records.reserve(quotas.size());
                    for (const auto &q : quotas) {
                        records.push_back({
                            accountEmail,
                            q.modelGroup,
                            q.windowType,
                            q.poolGroup,
                            q.remainingFraction,
                            q.resetTimeIso,
                            nowEpoch
                        });
                    }
                    m_store->replace_antigravity_quotas(accountEmail, records);
                    m_store->set_profile_sync_status(accountEmail, QStringLiteral("background"), nowEpoch, QString());
                } else {
                    m_store->set_profile_sync_status(accountEmail, QStringLiteral("sync_error"), 0, QStringLiteral("No quota data returned"));
                }
            }
            m_inflightBackgroundEmails.remove(emailLower);
            emit quotas_updated();
            return;
        }

        if (allowSummaryFallback && (statusCode == 404 || statusCode == 400)) {
            launchCloudCodeRequest(
                accountEmail,
                accessToken,
                QStringLiteral("https://cloudcode-pa.googleapis.com/v1internal:retrieveUserQuota"),
                false
            );
            return;
        }

        if (m_store) {
            if (statusCode == 401 || statusCode == 403) {
                bool hasCachedData = false;
                const auto snaps = m_store->load_snapshots();
                for (const auto &snap : snaps) {
                    if (snap.accountEmail.compare(accountEmail, Qt::CaseInsensitive) == 0) {
                        hasCachedData = snap.agHasData && snap.lastSyncedEpoch > 0;
                        break;
                    }
                }
                if (hasCachedData) {
                    m_store->set_profile_sync_status(accountEmail, QStringLiteral("idle"), 0, QString());
                } else {
                    m_store->set_profile_sync_status(accountEmail, QStringLiteral("sign_in_required"), 0, QStringLiteral("Session expired"));
                }
            } else {
                const QString msg = errStr.isEmpty()
                    ? QStringLiteral("Request failed (HTTP %1)").arg(statusCode)
                    : errStr;
                m_store->set_profile_sync_status(accountEmail, QStringLiteral("sync_error"), 0, msg);
            }
        }
        m_inflightBackgroundEmails.remove(emailLower);
        emit quotas_updated();
    });
}

std::vector<DiscoveredSidecar> AntigravityPollerWorker::discoverSidecars()
{
    std::vector<DiscoveredSidecar> discovered;
    m_autoDetectedSshTargets.clear();
    QSet<uint32_t> alivePids;
    QHash<uint32_t, std::vector<std::pair<QString, uint16_t>>> pidToEndpoints;
    QSet<uint16_t> liveLoopbackPorts;
    QHash<uint16_t, uint32_t> candidatePortToPid;
    QHash<uint32_t, DiscoveredSidecar> byPid;
    std::function<QString(uint32_t)> resolveUserDataDir;
    std::function<void(uint32_t, uint32_t &, QString &)> resolveHostProcess;

#ifdef Q_OS_WIN
    HMODULE hNtdll = GetModuleHandleW(L"ntdll.dll");
    if (!hNtdll) {
        return discovered;
    }
    auto queryProc = reinterpret_cast<pfnNtQueryInformationProcess>(GetProcAddress(hNtdll, "NtQueryInformationProcess"));
    if (!queryProc) {
        return discovered;
    }

    std::vector<BYTE> tcp4Buffer;
    DWORD tcp4Size = 0;
    if (GetExtendedTcpTable(nullptr, &tcp4Size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0) == ERROR_INSUFFICIENT_BUFFER) {
        tcp4Buffer.resize(tcp4Size);
        if (GetExtendedTcpTable(tcp4Buffer.data(), &tcp4Size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0) != NO_ERROR) {
            tcp4Buffer.clear();
        }
    }

    std::vector<BYTE> tcp6Buffer;
    DWORD tcp6Size = 0;
    if (GetExtendedTcpTable(nullptr, &tcp6Size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_LISTENER, 0) == ERROR_INSUFFICIENT_BUFFER) {
        tcp6Buffer.resize(tcp6Size);
        if (GetExtendedTcpTable(tcp6Buffer.data(), &tcp6Size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_LISTENER, 0) != NO_ERROR) {
            tcp6Buffer.clear();
        }
    }

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) {
        return discovered;
    }

    QHash<uint32_t, uint32_t> parentPidMap;
    QHash<uint32_t, QString> exeNameMap;
    QSet<uint32_t> candidatePidSet;
    std::vector<uint32_t> candidatePids;
    std::vector<uint32_t> sshPids;

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);

    if (Process32FirstW(hSnap, &pe)) {
        do {
            const uint32_t pid = static_cast<uint32_t>(pe.th32ProcessID);
            alivePids.insert(pid);
            parentPidMap.insert(pid, static_cast<uint32_t>(pe.th32ParentProcessID));
            const QString exeName = QString::fromWCharArray(pe.szExeFile);
            exeNameMap.insert(pid, exeName);
            if (exeName.contains(QStringLiteral("language_server"), Qt::CaseInsensitive) ||
                exeName.contains(QStringLiteral("agy"), Qt::CaseInsensitive) ||
                exeName.contains(QStringLiteral("antigravity"), Qt::CaseInsensitive)) {
                candidatePidSet.insert(pid);
                candidatePids.push_back(pid);
            } else if (exeName.compare(QStringLiteral("ssh.exe"), Qt::CaseInsensitive) == 0) {
                sshPids.push_back(pid);
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);

    if (!tcp4Buffer.empty()) {
        auto *table4 = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(tcp4Buffer.data());
        for (DWORD i = 0; i < table4->dwNumEntries; ++i) {
            const DWORD localAddr = table4->table[i].dwLocalAddr;
            if (localAddr == htonl(INADDR_LOOPBACK) || localAddr == INADDR_ANY) {
                const uint16_t port = ntohs(static_cast<u_short>(table4->table[i].dwLocalPort));
                if (port > 0) {
                    const uint32_t ownerPid = static_cast<uint32_t>(table4->table[i].dwOwningPid);
                    pidToEndpoints[ownerPid].emplace_back(QStringLiteral("127.0.0.1"), port);
                    liveLoopbackPorts.insert(port);
                    if (candidatePidSet.contains(ownerPid) && !candidatePortToPid.contains(port)) {
                        candidatePortToPid.insert(port, ownerPid);
                    }
                }
            }
        }
    }

    if (!tcp6Buffer.empty()) {
        auto *table6 = reinterpret_cast<MIB_TCP6TABLE_OWNER_PID*>(tcp6Buffer.data());
        for (DWORD i = 0; i < table6->dwNumEntries; ++i) {
            const auto *addr6 = reinterpret_cast<const IN6_ADDR*>(table6->table[i].ucLocalAddr);
            if (IN6_IS_ADDR_LOOPBACK(addr6) || IN6_IS_ADDR_UNSPECIFIED(addr6)) {
                const uint16_t port = ntohs(static_cast<u_short>(table6->table[i].dwLocalPort));
                if (port > 0) {
                    const uint32_t ownerPid = static_cast<uint32_t>(table6->table[i].dwOwningPid);
                    pidToEndpoints[ownerPid].emplace_back(QStringLiteral("::1"), port);
                    liveLoopbackPorts.insert(port);
                    if (candidatePidSet.contains(ownerPid) && !candidatePortToPid.contains(port)) {
                        candidatePortToPid.insert(port, ownerPid);
                    }
                }
            }
        }
    }

    auto readProcessCommandLine = [&](uint32_t pid) -> QString {
        QString cmdLine;
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!hProc) {
            return cmdLine;
        }
        ULONG returnLength = 0;
        queryProc(hProc, 60, nullptr, 0, &returnLength);
        if (returnLength > 0) {
            std::vector<BYTE> buffer(returnLength);
            if (queryProc(hProc, 60, buffer.data(), returnLength, &returnLength) >= 0) {
                auto *unicodeString = reinterpret_cast<UNICODE_STRING*>(buffer.data());
                if (unicodeString->Buffer && unicodeString->Length > 0) {
                    cmdLine = QString::fromWCharArray(unicodeString->Buffer, unicodeString->Length / sizeof(wchar_t));
                }
            }
        }
        CloseHandle(hProc);
        return cmdLine;
    };

    resolveUserDataDir = [&](uint32_t pid) -> QString {
        QString dir = AntigravityParser::extractUserDataDir(readProcessCommandLine(pid));
        uint32_t ancestorPid = parentPidMap.value(pid, 0);
        for (int depth = 0; depth < 3 && ancestorPid > 0 && dir.isEmpty(); ++depth) {
            dir = AntigravityParser::extractUserDataDir(readProcessCommandLine(ancestorPid));
            ancestorPid = parentPidMap.value(ancestorPid, 0);
        }
        return dir;
    };

    resolveHostProcess = [&](uint32_t startPid, uint32_t &outHostPid, QString &outSurface) {
        outHostPid = 0;
        outSurface.clear();
        QSet<uint32_t> visited;
        uint32_t curPid = startPid;
        for (int hop = 0; hop < 8 && curPid > 0 && !visited.contains(curPid); ++hop) {
            visited.insert(curPid);
            const auto surf = IdeLauncher::classifyProcessExeName(exeNameMap.value(curPid));
            if (surf.has_value()) {
                outHostPid = curPid;
                outSurface = IdeLauncher::surfaceToSetting(*surf);
            }
            curPid = parentPidMap.value(curPid, 0);
        }
    };

    for (uint32_t pid : candidatePids) {
        const QString cmdLine = readProcessCommandLine(pid);
        const QString token = AntigravityParser::extractCsrfToken(cmdLine);
        if (token.isEmpty()) {
            continue;
        }
        const auto &eps = pidToEndpoints.value(pid);
        if (eps.empty()) {
            continue;
        }

        DiscoveredSidecar sidecar;
        sidecar.pid = pid;
        resolveHostProcess(pid, sidecar.hostPid, sidecar.surface);
        sidecar.csrfToken = token;
        sidecar.userDataDir = resolveUserDataDir(pid);
        sidecar.endpoints = eps;
        byPid.insert(pid, std::move(sidecar));
    }

    QSet<QString> seenSshKeys;
    for (uint32_t sshPid : sshPids) {
        uint32_t hostPid = 0;
        QString surface;
        resolveHostProcess(sshPid, hostPid, surface);
        if (surface != QStringLiteral("vscode") || hostPid == 0) {
            continue;
        }
        const QString sshCmdLine = readProcessCommandLine(sshPid);
        auto targetOpt = AntigravityParser::extractSshTargetFromCommandLine(sshCmdLine);
        if (!targetOpt.has_value()) {
            continue;
        }
        targetOpt->vsCodeHostPid = hostPid;
        targetOpt->autoDetected = true;
        const QString key = targetOpt->cacheKey();
        if (!seenSshKeys.contains(key)) {
            seenSshKeys.insert(key);
            m_autoDetectedSshTargets.push_back(std::move(*targetOpt));
        }
    }
#elif defined(Q_OS_LINUX)
    QHash<uint32_t, uint32_t> parentPidMap;
    QHash<uint32_t, QString> exeNameMap;
    QHash<uint32_t, QString> pidCmdLines;
    std::vector<uint32_t> sshPids;
    QDir procDir(QStringLiteral("/proc"));
    const auto entries = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);

    auto readLinuxCmdLine = [](uint32_t pid) -> QString {
        QFile cmdlineFile(QStringLiteral("/proc/%1/cmdline").arg(pid));
        if (!cmdlineFile.open(QIODevice::ReadOnly)) {
            return QString();
        }
        QByteArray data = cmdlineFile.readAll();
        cmdlineFile.close();
        data.replace('\0', ' ');
        return QString::fromUtf8(data);
    };

    auto parseProcSockets = [&](uint32_t pid, std::vector<std::pair<QString, uint16_t>> &outEps) {
        QDir procFdDir(QStringLiteral("/proc/%1/fd").arg(pid));
        QSet<QString> socketInodes;
        const auto fdEntries = procFdDir.entryList(QDir::Files | QDir::System);
        for (const auto &fdEntry : fdEntries) {
            const QString link = QFile::symLinkTarget(procFdDir.filePath(fdEntry));
            if (link.startsWith(QStringLiteral("socket:["))) {
                const QString inode = link.mid(8, link.length() - 9);
                socketInodes.insert(inode);
            }
        }
        if (socketInodes.isEmpty()) {
            return;
        }

        auto parseProcNet = [&](const QString &path, const QString &hostStr, const QStringList &loopbackHexes) {
            QFile netTcp(path);
            if (netTcp.open(QIODevice::ReadOnly | QIODevice::Text)) {
                while (!netTcp.atEnd()) {
                    const QString line = QString::fromUtf8(netTcp.readLine()).trimmed();
                    const auto parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                    if (parts.size() >= 10) {
                        const QString localAddr = parts[1];
                        const QString state = parts[3];
                        const QString inode = parts[9];
                        if (state == QStringLiteral("0A") && socketInodes.contains(inode)) {
                            const auto addrParts = localAddr.split(QLatin1Char(':'));
                            if (addrParts.size() == 2) {
                                bool portOk = false;
                                const uint16_t port = addrParts[1].toUShort(&portOk, 16);
                                if (portOk && loopbackHexes.contains(addrParts[0])) {
                                    outEps.emplace_back(hostStr, port);
                                }
                            }
                        }
                    }
                }
            }
        };

        parseProcNet(
            QStringLiteral("/proc/net/tcp"),
            QStringLiteral("127.0.0.1"),
            {QStringLiteral("0100007F"), QStringLiteral("00000000")}
        );
        parseProcNet(
            QStringLiteral("/proc/net/tcp6"),
            QStringLiteral("::1"),
            {QStringLiteral("00000000000000000000000001000000"), QStringLiteral("00000000000000000000000000000000")}
        );
    };

    for (const auto &entry : entries) {
        bool ok = false;
        const uint32_t pid = entry.toUInt(&ok);
        if (!ok) {
            continue;
        }
        alivePids.insert(pid);

        QFile commFile(QStringLiteral("/proc/%1/comm").arg(pid));
        if (commFile.open(QIODevice::ReadOnly)) {
            const QString commName = QString::fromUtf8(commFile.readAll()).trimmed();
            exeNameMap.insert(pid, commName);
            if (commName.compare(QStringLiteral("ssh"), Qt::CaseInsensitive) == 0) {
                sshPids.push_back(pid);
            }
            commFile.close();
        }

        QFile statFile(QStringLiteral("/proc/%1/stat").arg(pid));
        if (statFile.open(QIODevice::ReadOnly)) {
            const QByteArray statBytes = statFile.readAll();
            statFile.close();
            const int rparen = statBytes.lastIndexOf(')');
            if (rparen != -1) {
                const auto after = QString::fromLatin1(statBytes.mid(rparen + 2)).split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if (after.size() >= 2) {
                    bool ppidOk = false;
                    const uint32_t ppid = after[1].toUInt(&ppidOk);
                    if (ppidOk) {
                        parentPidMap.insert(pid, ppid);
                    }
                }
            }
        }

        const QString cmdLine = readLinuxCmdLine(pid);
        if (cmdLine.isEmpty()) {
            continue;
        }
        pidCmdLines.insert(pid, cmdLine);

        if (cmdLine.contains(QStringLiteral("language_server"), Qt::CaseInsensitive) ||
            cmdLine.contains(QStringLiteral("agy"), Qt::CaseInsensitive) ||
            cmdLine.contains(QStringLiteral("antigravity"), Qt::CaseInsensitive)) {
            std::vector<std::pair<QString, uint16_t>> eps;
            parseProcSockets(pid, eps);
            if (!eps.empty()) {
                for (const auto &ep : eps) {
                    liveLoopbackPorts.insert(ep.second);
                    if (!candidatePortToPid.contains(ep.second)) {
                        candidatePortToPid.insert(ep.second, pid);
                    }
                }
                pidToEndpoints.insert(pid, eps);

                const QString token = AntigravityParser::extractCsrfToken(cmdLine);
                if (!token.isEmpty()) {
                    DiscoveredSidecar sidecar;
                    sidecar.pid = pid;
                    sidecar.csrfToken = token;
                    sidecar.userDataDir = AntigravityParser::extractUserDataDir(cmdLine);
                    sidecar.endpoints = std::move(eps);
                    byPid.insert(pid, std::move(sidecar));
                }
            }
        }
    }

    resolveUserDataDir = [&](uint32_t pid) -> QString {
        QString dir = AntigravityParser::extractUserDataDir(pidCmdLines.value(pid));
        uint32_t ancestorPid = parentPidMap.value(pid, 0);
        for (int depth = 0; depth < 3 && ancestorPid > 0 && dir.isEmpty(); ++depth) {
            const QString parentCmd = pidCmdLines.contains(ancestorPid)
                ? pidCmdLines.value(ancestorPid)
                : readLinuxCmdLine(ancestorPid);
            dir = AntigravityParser::extractUserDataDir(parentCmd);
            ancestorPid = parentPidMap.value(ancestorPid, 0);
        }
        return dir;
    };

    resolveHostProcess = [&](uint32_t startPid, uint32_t &outHostPid, QString &outSurface) {
        outHostPid = 0;
        outSurface.clear();
        QSet<uint32_t> visited;
        uint32_t curPid = startPid;
        for (int hop = 0; hop < 8 && curPid > 0 && !visited.contains(curPid); ++hop) {
            visited.insert(curPid);
            const auto surf = IdeLauncher::classifyProcessExeName(exeNameMap.value(curPid));
            if (surf.has_value()) {
                outHostPid = curPid;
                outSurface = IdeLauncher::surfaceToSetting(*surf);
            }
            curPid = parentPidMap.value(curPid, 0);
        }
    };

    for (auto it = byPid.begin(); it != byPid.end(); ++it) {
        if (it->hostPid == 0 && it->surface.isEmpty()) {
            resolveHostProcess(it.key(), it->hostPid, it->surface);
        }
        if (it->userDataDir.isEmpty()) {
            it->userDataDir = resolveUserDataDir(it.key());
        }
    }

    QSet<QString> seenLinuxSshKeys;
    for (uint32_t sshPid : sshPids) {
        uint32_t hostPid = 0;
        QString surface;
        resolveHostProcess(sshPid, hostPid, surface);
        if (surface != QStringLiteral("vscode") || hostPid == 0) {
            continue;
        }
        const QString sshCmdLine = pidCmdLines.value(sshPid);
        auto targetOpt = AntigravityParser::extractSshTargetFromCommandLine(sshCmdLine);
        if (!targetOpt.has_value()) {
            continue;
        }
        targetOpt->vsCodeHostPid = hostPid;
        targetOpt->autoDetected = true;
        const QString key = targetOpt->cacheKey();
        if (!seenLinuxSshKeys.contains(key)) {
            seenLinuxSshKeys.insert(key);
            m_autoDetectedSshTargets.push_back(std::move(*targetOpt));
        }
    }
#endif

    QStringList rawDaemonDirs = {
        QDir::homePath() + QStringLiteral("/.gemini/antigravity/daemon"),
        QDir::homePath() + QStringLiteral("/.gemini/antigravity-ide/daemon"),
        QDir::homePath() + QStringLiteral("/.gemini/vscode/daemon")
    };
    if (m_store) {
        const auto snapshots = m_store->load_snapshots();
        for (const auto &snap : snapshots) {
            if (!snap.geminiCliHome.isEmpty()) {
                rawDaemonDirs << QDir(snap.geminiCliHome).filePath(QStringLiteral("antigravity/daemon"));
                rawDaemonDirs << QDir(snap.geminiCliHome).filePath(QStringLiteral("daemon"));
            }
            if (!snap.agUserDir.isEmpty()) {
                rawDaemonDirs << QDir(snap.agUserDir).filePath(QStringLiteral("daemon"));
            }
        }
    }

    QStringList uniqueDaemonDirs;
    QSet<QString> seenDaemonDirs;
    for (const QString &dirPath : std::as_const(rawDaemonDirs)) {
        const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(dirPath));
        const QString lowerKey = cleaned.toLower();
        if (!cleaned.isEmpty() && !seenDaemonDirs.contains(lowerKey)) {
            seenDaemonDirs.insert(lowerKey);
            uniqueDaemonDirs.append(cleaned);
        }
    }

    auto pidOwnsAnyDiscoveryPort = [&](uint32_t pid, uint16_t httpPort, uint16_t httpsPort) -> bool {
        if (!pidToEndpoints.contains(pid)) {
            return false;
        }
        const auto &eps = pidToEndpoints[pid];
        for (const auto &ep : eps) {
            if ((httpPort > 0 && ep.second == httpPort) || (httpsPort > 0 && ep.second == httpsPort)) {
                return true;
            }
        }
        return false;
    };

    for (const QString &dirPath : std::as_const(uniqueDaemonDirs)) {
        const QDir daemonDir(dirPath);
        if (!daemonDir.exists()) {
            continue;
        }

        const QStringList jsonFiles = daemonDir.entryList({QStringLiteral("*.json")}, QDir::Files);
        for (const QString &fileName : jsonFiles) {
            if (fileName.startsWith(QStringLiteral("hub_"), Qt::CaseInsensitive) &&
                fileName.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
                const QString portPart = fileName.mid(4, fileName.length() - 9);
                bool portOk = false;
                const uint16_t filePort = portPart.toUShort(&portOk);
                if (portOk && filePort > 0 && !liveLoopbackPorts.contains(filePort)) {
                    continue;
                }
            }

            QFile file(daemonDir.filePath(fileName));
            if (!file.open(QIODevice::ReadOnly)) {
                continue;
            }
            const QByteArray bytes = file.readAll();
            file.close();

            const auto info = AntigravityParser::parseDaemonDiscoveryJson(bytes);
            if (!info.has_value()) {
                continue;
            }

            uint32_t matchedPid = 0;
            if (info->pid > 0 && alivePids.contains(info->pid) &&
                pidOwnsAnyDiscoveryPort(info->pid, info->httpPort, info->httpsPort)) {
                matchedPid = info->pid;
            } else if (info->httpsPort > 0 && candidatePortToPid.contains(info->httpsPort)) {
                matchedPid = candidatePortToPid.value(info->httpsPort);
            } else if (info->httpPort > 0 && candidatePortToPid.contains(info->httpPort)) {
                matchedPid = candidatePortToPid.value(info->httpPort);
            }

            if (matchedPid == 0) {
                continue;
            }
            if (byPid.contains(matchedPid) && !byPid.value(matchedPid).csrfToken.isEmpty()) {
                continue;
            }

            DiscoveredSidecar sidecar;
            sidecar.pid = matchedPid;
            if (resolveHostProcess) {
                resolveHostProcess(matchedPid, sidecar.hostPid, sidecar.surface);
            }
            sidecar.csrfToken = info->csrfToken;
            if (resolveUserDataDir) {
                sidecar.userDataDir = resolveUserDataDir(matchedPid);
            }

            auto appendUniqueEndpoint = [&](const QString &host, uint16_t port) {
                if (port == 0) {
                    return;
                }
                for (const auto &existing : sidecar.endpoints) {
                    if (existing.first == host && existing.second == port) {
                        return;
                    }
                }
                sidecar.endpoints.emplace_back(host, port);
            };

            appendUniqueEndpoint(QStringLiteral("127.0.0.1"), info->httpsPort);
            appendUniqueEndpoint(QStringLiteral("127.0.0.1"), info->httpPort);
            for (const auto &ep : pidToEndpoints.value(matchedPid)) {
                appendUniqueEndpoint(ep.first, ep.second);
            }

            if (!sidecar.endpoints.empty()) {
                byPid.insert(matchedPid, std::move(sidecar));
            }
        }
    }

    discovered.reserve(byPid.size());
    for (auto it = byPid.begin(); it != byPid.end(); ++it) {
        discovered.push_back(std::move(it.value()));
    }
    std::sort(discovered.begin(), discovered.end(), [](const DiscoveredSidecar &a, const DiscoveredSidecar &b) {
        return a.pid < b.pid;
    });
    return discovered;
}

bool AntigravityPollerWorker::probeUserStatusParallel(const std::vector<std::pair<QString, uint16_t>> &endpoints,
                                                      const QStringList &schemes,
                                                      const QString &path,
                                                      const QString &csrfToken,
                                                      const QByteArray &requestBody,
                                                      int timeoutMs,
                                                      QString &outScheme,
                                                      QString &outHost,
                                                      uint16_t &outPort,
                                                      QByteArray &outResponse)
{
    if (endpoints.empty() || schemes.isEmpty()) {
        return false;
    }
    if (!m_networkManager) {
        m_networkManager = std::make_unique<QNetworkAccessManager>(this);
    }

    QEventLoop loop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    connect(&timeoutTimer, &QTimer::timeout, &loop, &QEventLoop::quit);

    bool matched = false;
    int finishedCount = 0;
    const int totalRequests = static_cast<int>(endpoints.size()) * static_cast<int>(schemes.size());
    QList<QNetworkReply *> replies;
    replies.reserve(totalRequests);

    for (const QString &scheme : schemes) {
        for (const auto &endpoint : endpoints) {
            QUrl url;
            url.setScheme(scheme);
            url.setHost(endpoint.first);
            url.setPort(endpoint.second);
            url.setPath(path);

            QNetworkRequest request(url);
            request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
            request.setRawHeader("X-Codeium-Csrf-Token", csrfToken.toUtf8());
            request.setRawHeader("Connect-Protocol-Version", "1");
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);

            if (scheme == QStringLiteral("https")) {
                QSslConfiguration sslConf = QSslConfiguration::defaultConfiguration();
                sslConf.setPeerVerifyMode(QSslSocket::VerifyNone);
                request.setSslConfiguration(sslConf);
            }

            QNetworkReply *reply = m_networkManager->post(request, requestBody);
            if (scheme == QStringLiteral("https")) {
                reply->ignoreSslErrors();
            }
            replies.append(reply);

            const QString hostStr = endpoint.first;
            const uint16_t portNum = endpoint.second;
            connect(reply, &QNetworkReply::finished, &loop, [&, reply, scheme, hostStr, portNum]() {
                if (!matched && reply->error() == QNetworkReply::NoError) {
                    const QByteArray body = reply->readAll();
                    if (!AntigravityParser::parseUserEmail(body).isEmpty()) {
                        matched = true;
                        outScheme = scheme;
                        outHost = hostStr;
                        outPort = portNum;
                        outResponse = body;
                        loop.quit();
                        return;
                    }
                }
                ++finishedCount;
                if (!matched && finishedCount >= totalRequests) {
                    loop.quit();
                }
            });
        }
    }

    if (!matched && finishedCount < totalRequests) {
        timeoutTimer.start(timeoutMs);
        loop.exec();
    }

    timeoutTimer.stop();
    disconnect(&timeoutTimer, nullptr, nullptr, nullptr);
    for (QNetworkReply *r : replies) {
        if (r) {
            disconnect(r, nullptr, nullptr, nullptr);
            if (!r->isFinished()) {
                r->abort();
            }
            r->deleteLater();
        }
    }

    return matched;
}

bool AntigravityPollerWorker::executeConnectRpc(const QString &scheme,
                                                const QString &host,
                                                uint16_t port,
                                                const QString &path,
                                                const QString &csrfToken,
                                                const QByteArray &requestBody,
                                                QByteArray &responseBody,
                                                int timeoutMs,
                                                int *outHttpStatus)
{
    if (outHttpStatus) {
        *outHttpStatus = 0;
    }
    if (!m_networkManager) {
        m_networkManager = std::make_unique<QNetworkAccessManager>(this);
    }

    QUrl url;
    url.setScheme(scheme);
    url.setHost(host);
    url.setPort(port);
    url.setPath(path);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setRawHeader("X-Codeium-Csrf-Token", csrfToken.toUtf8());
    request.setRawHeader("Connect-Protocol-Version", "1");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);

    if (scheme == QStringLiteral("https")) {
        QSslConfiguration sslConf = QSslConfiguration::defaultConfiguration();
        sslConf.setPeerVerifyMode(QSslSocket::VerifyNone);
        request.setSslConfiguration(sslConf);
    }

    QNetworkReply *reply = m_networkManager->post(request, requestBody);
    if (scheme == QStringLiteral("https")) {
        reply->ignoreSslErrors();
    }

    QEventLoop loop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);

    connect(&timeoutTimer, &QTimer::timeout, reply, &QNetworkReply::abort);
    connect(&timeoutTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    timeoutTimer.start(timeoutMs);
    loop.exec();

    timeoutTimer.stop();
    disconnect(&timeoutTimer, nullptr, nullptr, nullptr);
    disconnect(reply, nullptr, nullptr, nullptr);

    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (outHttpStatus) {
        *outHttpStatus = httpStatus;
    }

    bool success = false;
    if (reply->isFinished() && reply->error() == QNetworkReply::NoError && httpStatus >= 200 && httpStatus < 300) {
        responseBody = reply->readAll();
        success = true;
    }

    reply->deleteLater();
    return success;
}

bool AntigravityPollerWorker::persistSidecarQuotas(const UserStatusParseResult &userStatus,
                                                  const std::vector<QuotaModelItem> &quotas,
                                                  const QString &extraTier,
                                                  uint32_t pid,
                                                  uint32_t hostPid,
                                                  const QString &surface,
                                                  const QString &userDataDir,
                                                  QSet<QString> &activeEmails,
                                                  QHash<QString, LiveAccountSession> &liveSessions)
{
    if (!m_store || userStatus.email.isEmpty() || quotas.empty()) {
        return false;
    }

    const auto snapshots = m_store->load_snapshots();
    QString targetEmail = userStatus.email;
    bool foundMatch = false;

    for (const auto &snap : snapshots) {
        if (snap.accountEmail.compare(userStatus.email, Qt::CaseInsensitive) == 0) {
            targetEmail = snap.accountEmail;
            foundMatch = true;
            break;
        }
    }

    auto removePendingMatch = [&](const QString &dirPath) {
        if (dirPath.isEmpty()) {
            return;
        }
        const QString cleanTarget = QDir::cleanPath(QDir::fromNativeSeparators(dirPath));
        for (int i = m_pendingProfileDirs.size() - 1; i >= 0; --i) {
            if (QDir::cleanPath(QDir::fromNativeSeparators(m_pendingProfileDirs[i])).compare(cleanTarget, Qt::CaseInsensitive) == 0) {
                m_pendingProfileDirs.removeAt(i);
            }
        }
    };

    if (!foundMatch) {
        QString effectiveUserDir = userDataDir;
        if (effectiveUserDir.isEmpty() && !m_pendingProfileDirs.isEmpty()) {
            effectiveUserDir = m_pendingProfileDirs.takeFirst();
        } else {
            removePendingMatch(effectiveUserDir);
        }
        if (effectiveUserDir.isEmpty() && surface == QStringLiteral("vscode")) {
            effectiveUserDir = DefaultPaths::defaultVsCodeDir();
        }
        m_store->auto_discover_profiles(userStatus.email, effectiveUserDir);
        targetEmail = userStatus.email;
        emit profile_auto_added(targetEmail);
    } else if (!userDataDir.isEmpty()) {
        removePendingMatch(userDataDir);
        m_store->auto_discover_profiles(targetEmail, userDataDir);
    }

    const QString detectedTier = !userStatus.planTier.isEmpty() ? userStatus.planTier : extraTier;
    if (!detectedTier.isEmpty()) {
        m_store->set_profile_detected_tier(targetEmail, detectedTier);
    }

    const int64_t nowEpoch = QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
    std::vector<AntigravityQuotaRecord> records;
    records.reserve(quotas.size());
    for (const auto &q : quotas) {
        records.push_back({
            targetEmail,
            q.modelGroup,
            q.windowType,
            q.poolGroup,
            q.remainingFraction,
            q.resetTimeIso,
            nowEpoch
        });
    }
    m_store->replace_antigravity_quotas(targetEmail, records);

    m_store->set_profile_sync_status(targetEmail, QStringLiteral("active"), nowEpoch, QString());
    const QString emailLower = targetEmail.toLower();
    activeEmails.insert(emailLower);
    auto itLive = liveSessions.find(emailLower);
    if (itLive == liveSessions.end()) {
        LiveAccountSession session;
        session.accountEmail = targetEmail;
        session.sidecarPid = pid;
        session.hostPid = hostPid;
        session.surface = surface;
        if (!surface.isEmpty()) {
            session.surfaces.append(surface);
            if (hostPid > 0) {
                session.surfaceHostPids.insert(surface, hostPid);
            }
        }
        liveSessions.insert(emailLower, std::move(session));
    } else {
        if (itLive->surface.isEmpty() && !surface.isEmpty()) {
            itLive->surface = surface;
        }
        if (itLive->hostPid == 0 && hostPid > 0) {
            itLive->hostPid = hostPid;
        }
        if (!surface.isEmpty()) {
            if (!itLive->surfaces.contains(surface)) {
                itLive->surfaces.append(surface);
            }
            if (hostPid > 0) {
                itLive->surfaceHostPids.insert(surface, hostPid);
            }
        }
    }
    if (hostPid && (surface == QStringLiteral("app") || surface == QStringLiteral("ide"))) {
        auto &reading = liveSessions[emailLower].desktopQuotas[surface];
        for (const auto &quota : quotas) {
            if (quota.poolGroup != QStringLiteral("gemini")) {
                continue;
            }
            auto &window = quota.windowType == QStringLiteral("weekly") ? reading.sevenDay : reading.fiveHour;
            if (!window.hasData || quota.remainingFraction < window.remainingFraction) {
                window = {true, quota.remainingFraction, quota.resetTimeIso, nowEpoch};
            }
        }
    }
    emit quotas_updated();
    return true;
}

void AntigravityPollerWorker::querySidecar(const DiscoveredSidecar &sidecar,
                                          QSet<QString> &activeEmails,
                                          QHash<QString, LiveAccountSession> &liveSessions)
{
    if (!m_store) {
        return;
    }

    const QByteArray metadataBody = QByteArray("{\"metadata\":{\"ideName\":\"antigravity\",\"extensionName\":\"antigravity\",\"locale\":\"en\"}}");
    const QByteArray emptyBody = QByteArray("{}");

    auto persistQuotas = [&](const UserStatusParseResult &userStatus,
                             const std::vector<QuotaModelItem> &quotas,
                             const QString &extraTier) -> bool {
        return persistSidecarQuotas(
            userStatus,
            quotas,
            extraTier,
            sidecar.pid,
            sidecar.hostPid,
            sidecar.surface,
            sidecar.userDataDir,
            activeEmails,
            liveSessions
        );
    };

    const QStringList quotaCandidatePaths = {
        QStringLiteral("/exa.language_server_pb.LanguageServerService/RetrieveUserQuotaSummary"),
        QStringLiteral("/RetrieveUserQuotaSummary"),
        QStringLiteral("/exa.language_server_pb.LanguageServerService/GetUserQuotaSummary"),
        QStringLiteral("/exa.language_server_pb.LanguageServerService/GetQuotaSummary")
    };

    auto queryQuotaSummaryPath = [&](const QString &scheme,
                                     const QString &host,
                                     uint16_t port,
                                     const QString &path,
                                     std::vector<QuotaModelItem> &outQuotas,
                                     QString &outTier) -> bool {
        QByteArray quotaBytes;
        int httpStatus = 0;
        const bool okMeta = executeConnectRpc(scheme, host, port, path, sidecar.csrfToken, metadataBody, quotaBytes, 1200, &httpStatus);
        if (okMeta) {
            outQuotas = AntigravityParser::parseQuotaSummary(quotaBytes);
            maybeWriteSchemaDebugLog(path, quotaBytes, outQuotas, httpStatus);
            if (!outQuotas.empty()) {
                outTier = AntigravityParser::parsePlanTier(quotaBytes);
                return true;
            }
        }
        if (okMeta || httpStatus == 400 || httpStatus == 500) {
            quotaBytes.clear();
            int fallbackStatus = 0;
            if (executeConnectRpc(scheme, host, port, path, sidecar.csrfToken, emptyBody, quotaBytes, 1200, &fallbackStatus)) {
                outQuotas = AntigravityParser::parseQuotaSummary(quotaBytes);
                maybeWriteSchemaDebugLog(path, quotaBytes, outQuotas, fallbackStatus);
                if (!outQuotas.empty()) {
                    outTier = AntigravityParser::parsePlanTier(quotaBytes);
                    return true;
                }
            } else if (fallbackStatus > 0) {
                maybeWriteSchemaDebugLog(path, quotaBytes, outQuotas, fallbackStatus);
            }
        } else if (httpStatus > 0) {
            maybeWriteSchemaDebugLog(path, quotaBytes, outQuotas, httpStatus);
        }
        return false;
    };

    auto probeQuotaSummaryPaths = [&](const QString &scheme,
                                      const QString &host,
                                      uint16_t port,
                                      std::vector<QuotaModelItem> &outQuotas,
                                      QString &outActivePath,
                                      QString &outTier) -> bool {
        QElapsedTimer probeClock;
        probeClock.start();
        for (const QString &path : quotaCandidatePaths) {
            if (probeClock.elapsed() > 2500) {
                break;
            }
            std::vector<QuotaModelItem> batch;
            QString tier;
            if (queryQuotaSummaryPath(scheme, host, port, path, batch, tier)) {
                outQuotas = std::move(batch);
                outActivePath = path;
                outTier = tier;
                return true;
            }
        }
        return false;
    };

    if (m_sidecarCache.contains(sidecar.pid)) {
        CachedSidecarEndpoint cached = m_sidecarCache.value(sidecar.pid);
        if (cached.csrfToken == sidecar.csrfToken) {
            QByteArray userStatusBytes;
            int statusHttp = 0;
            bool statusOk = executeConnectRpc(cached.scheme, cached.host, cached.port, cached.userStatusPath, sidecar.csrfToken, metadataBody, userStatusBytes, 1200, &statusHttp);
            if (!statusOk && (statusHttp == 400 || statusHttp == 500)) {
                statusOk = executeConnectRpc(cached.scheme, cached.host, cached.port, cached.userStatusPath, sidecar.csrfToken, emptyBody, userStatusBytes, 1200, &statusHttp);
            }
            if (statusOk) {
                const UserStatusParseResult userStatus = AntigravityParser::parseUserStatus(userStatusBytes);
                if (!userStatus.email.isEmpty()) {
                    maybeWriteSchemaDebugLog(cached.userStatusPath, userStatusBytes, userStatus.modelQuotas, statusHttp);
                    std::vector<QuotaModelItem> summaryQuotas;
                    QString summaryTier;
                    if (!cached.quotaPath.isEmpty()) {
                        if (!queryQuotaSummaryPath(cached.scheme, cached.host, cached.port, cached.quotaPath, summaryQuotas, summaryTier)) {
                            ++cached.quotaProbeFailures;
                            if (cached.quotaProbeFailures >= 3) {
                                cached.quotaPath.clear();
                            }
                            m_sidecarCache[sidecar.pid] = cached;
                        } else {
                            cached.quotaProbeFailures = 0;
                            m_sidecarCache[sidecar.pid] = cached;
                        }
                    } else if (cached.quotaProbeFailures < 3) {
                        QString foundPath;
                        if (probeQuotaSummaryPaths(cached.scheme, cached.host, cached.port, summaryQuotas, foundPath, summaryTier)) {
                            cached.quotaPath = foundPath;
                            cached.quotaProbeFailures = 0;
                        } else {
                            ++cached.quotaProbeFailures;
                        }
                        m_sidecarCache[sidecar.pid] = cached;
                    }
                    const std::vector<QuotaModelItem> mergedQuotas = AntigravityParser::mergeQuotas(summaryQuotas, userStatus.modelQuotas);
                    if (persistQuotas(userStatus, mergedQuotas, summaryTier)) {
                        return;
                    }
                }
            }
            m_sidecarCache.remove(sidecar.pid);
        }
    }

    std::vector<std::pair<QString, uint16_t>> endpoints = sidecar.endpoints;
    std::sort(endpoints.begin(), endpoints.end(), [](const auto &a, const auto &b) {
        if (a.first != b.first) {
            return a.first < b.first;
        }
        return a.second < b.second;
    });
    endpoints.erase(std::unique(endpoints.begin(), endpoints.end()), endpoints.end());

    maybeWritePollDebugLine(
        QStringLiteral("discovering sidecar pid=%1 endpoints=%2")
            .arg(sidecar.pid)
            .arg(static_cast<int>(endpoints.size()))
    );

    const QString pathUserStatusFull = QStringLiteral("/exa.language_server_pb.LanguageServerService/GetUserStatus");
    const QString pathUserStatusShort = QStringLiteral("/GetUserStatus");

    auto tryFinishFromEndpoint = [&](const QString &scheme,
                                     const QString &host,
                                     uint16_t port,
                                     const QString &statusPath,
                                     const QByteArray &userStatusBytes) -> bool {
        const UserStatusParseResult userStatus = AntigravityParser::parseUserStatus(userStatusBytes);
        if (userStatus.email.isEmpty()) {
            return false;
        }

        maybeWriteSchemaDebugLog(statusPath, userStatusBytes, userStatus.modelQuotas, 200);
        if (!userStatus.modelQuotas.empty()) {
            persistQuotas(userStatus, userStatus.modelQuotas, QString());
        }

        std::vector<QuotaModelItem> summaryQuotas;
        QString activeQuotaPath;
        QString summaryTier;
        probeQuotaSummaryPaths(scheme, host, port, summaryQuotas, activeQuotaPath, summaryTier);

        const std::vector<QuotaModelItem> mergedQuotas = AntigravityParser::mergeQuotas(summaryQuotas, userStatus.modelQuotas);
        if (mergedQuotas.empty()) {
            return false;
        }

        m_sidecarCache[sidecar.pid] = {
            scheme,
            host,
            port,
            statusPath,
            activeQuotaPath,
            sidecar.csrfToken,
            activeQuotaPath.isEmpty() ? 1 : 0
        };

        if (!summaryQuotas.empty()) {
            return persistQuotas(userStatus, mergedQuotas, summaryTier);
        }
        return true;
    };

    const QStringList bothSchemes = {QStringLiteral("https"), QStringLiteral("http")};
    QString matchedScheme;
    QString matchedHost;
    uint16_t matchedPort = 0;
    QByteArray matchedResponse;

    if (probeUserStatusParallel(endpoints, bothSchemes, pathUserStatusFull, sidecar.csrfToken, metadataBody, 1500, matchedScheme, matchedHost, matchedPort, matchedResponse)) {
        maybeWritePollDebugLine(QStringLiteral("matched sidecar pid=%1 scheme=%2 port=%3").arg(sidecar.pid).arg(matchedScheme).arg(matchedPort));
        if (tryFinishFromEndpoint(matchedScheme, matchedHost, matchedPort, pathUserStatusFull, matchedResponse)) {
            return;
        }
    }

    if (probeUserStatusParallel(endpoints, bothSchemes, pathUserStatusShort, sidecar.csrfToken, metadataBody, 1000, matchedScheme, matchedHost, matchedPort, matchedResponse)) {
        maybeWritePollDebugLine(QStringLiteral("matched sidecar pid=%1 scheme=%2 port=%3").arg(sidecar.pid).arg(matchedScheme).arg(matchedPort));
        if (tryFinishFromEndpoint(matchedScheme, matchedHost, matchedPort, pathUserStatusShort, matchedResponse)) {
            return;
        }
    }

    if (probeUserStatusParallel(endpoints, bothSchemes, pathUserStatusFull, sidecar.csrfToken, emptyBody, 1000, matchedScheme, matchedHost, matchedPort, matchedResponse)) {
        maybeWritePollDebugLine(QStringLiteral("matched sidecar pid=%1 scheme=%2 port=%3").arg(sidecar.pid).arg(matchedScheme).arg(matchedPort));
        if (tryFinishFromEndpoint(matchedScheme, matchedHost, matchedPort, pathUserStatusFull, matchedResponse)) {
            return;
        }
    }
}

AntigravityPoller::AntigravityPoller(std::shared_ptr<QuotaStore> store, QObject *parent)
    : QObject(parent)
    , m_store(std::move(store))
    , m_liveRegistry(std::make_shared<LiveSessionRegistry>())
{
    m_worker = new AntigravityPollerWorker(m_store, m_liveRegistry);
    m_worker->moveToThread(&m_workerThread);

    connect(&m_workerThread, &QThread::started, m_worker, &AntigravityPollerWorker::start);
    connect(&m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(this, &AntigravityPoller::poll_now_requested, m_worker, &AntigravityPollerWorker::poll_now);
    connect(this, &AntigravityPoller::poll_antigravity_now_requested, m_worker, &AntigravityPollerWorker::poll_antigravity_now);
    connect(this, &AntigravityPoller::poll_remote_ssh_now_requested, m_worker, &AntigravityPollerWorker::poll_remote_ssh_now);
    connect(this, &AntigravityPoller::register_pending_dir_requested, m_worker, &AntigravityPollerWorker::registerPendingProfileDir);
    connect(m_worker, &AntigravityPollerWorker::quotas_updated, this, &AntigravityPoller::quotas_updated);
    connect(m_worker, &AntigravityPollerWorker::codex_quotas_updated, this, &AntigravityPoller::codex_quotas_updated);
    connect(m_worker, &AntigravityPollerWorker::profile_auto_added, this, &AntigravityPoller::profile_auto_added);
    connect(m_worker, &AntigravityPollerWorker::poll_completed, this, &AntigravityPoller::poll_completed);
    connect(m_worker, &AntigravityPollerWorker::remote_ssh_status_changed, this, &AntigravityPoller::remote_ssh_status_changed);
}

AntigravityPoller::~AntigravityPoller()
{
    stop();
}

void AntigravityPoller::start()
{
    if (!m_workerThread.isRunning()) {
        m_workerThread.start();
    }
}

void AntigravityPoller::stop()
{
    if (m_workerThread.isRunning()) {
        if (m_worker && QThread::currentThread() != &m_workerThread) {
            QMetaObject::invokeMethod(m_worker, "stop", Qt::BlockingQueuedConnection);
        }
        m_workerThread.quit();
        m_workerThread.wait(5000);
    }
}

QHash<QString, LiveAccountSession> AntigravityPoller::liveSessions() const
{
    if (!m_liveRegistry) {
        return {};
    }
    QMutexLocker locker(&m_liveRegistry->mutex);
    return m_liveRegistry->sessions;
}

std::optional<LiveAccountSession> AntigravityPoller::liveSessionForEmail(const QString &accountEmail) const
{
    if (!m_liveRegistry || accountEmail.trimmed().isEmpty()) {
        return std::nullopt;
    }
    QMutexLocker locker(&m_liveRegistry->mutex);
    const auto it = m_liveRegistry->sessions.constFind(accountEmail.trimmed().toLower());
    if (it == m_liveRegistry->sessions.constEnd()) {
        return std::nullopt;
    }
    return it.value();
}

std::vector<RemoteSshHostStatus> AntigravityPoller::remoteSshStatuses() const
{
    std::vector<RemoteSshHostStatus> out;
    if (!m_liveRegistry) {
        return out;
    }
    QMutexLocker locker(&m_liveRegistry->mutex);
    out.reserve(m_liveRegistry->remoteSshStatuses.size());
    for (auto it = m_liveRegistry->remoteSshStatuses.constBegin(); it != m_liveRegistry->remoteSshStatuses.constEnd(); ++it) {
        out.push_back(it.value());
    }
    std::sort(out.begin(), out.end(), [](const RemoteSshHostStatus &a, const RemoteSshHostStatus &b) {
        return a.host.compare(b.host, Qt::CaseInsensitive) < 0;
    });
    return out;
}

void AntigravityPoller::poll_now()
{
    emit poll_now_requested();
}

void AntigravityPoller::poll_antigravity_now()
{
    emit poll_antigravity_now_requested();
}

void AntigravityPoller::poll_remote_ssh_now()
{
    emit poll_remote_ssh_now_requested();
}

void AntigravityPoller::registerPendingProfileDir(const QString &userDataDir)
{
    emit register_pending_dir_requested(userDataDir);
}
