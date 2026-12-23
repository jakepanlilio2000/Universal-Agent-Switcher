#include "core/timezone_reset.h"

QDateTime TimezoneReset::calculateNextDailyReset(const QDateTime &currentDateTime,
                                                 const QTimeZone &timeZone,
                                                 int resetHourUtc)
{
    const QDateTime utcNow = currentDateTime.toUTC();
    QDate targetDate = utcNow.date();

    const QTime resetTime(resetHourUtc, 0, 0);
    QDateTime targetResetUtc(targetDate, resetTime, QTimeZone::UTC);

    if (utcNow >= targetResetUtc) {
        targetDate = targetDate.addDays(1);
        targetResetUtc = QDateTime(targetDate, resetTime, QTimeZone::UTC);
    }

    return targetResetUtc.toTimeZone(timeZone);
}

int64_t TimezoneReset::secondsUntilReset(const QDateTime &currentDateTime,
                                         const QDateTime &resetDateTime)
{
    const qint64 diff = currentDateTime.secsTo(resetDateTime);
    return diff > 0 ? diff : 0;
}

QString TimezoneReset::formatRemainingTime(int64_t totalSeconds)
{
    if (totalSeconds <= 0) {
        return QStringLiteral("Ready");
    }

    const int64_t days = totalSeconds / 86400;
    const int64_t hours = (totalSeconds % 86400) / 3600;
    const int64_t minutes = (totalSeconds % 3600) / 60;
    const int64_t seconds = totalSeconds % 60;

    if (days > 0) {
        return QStringLiteral("%1d %2h").arg(days).arg(hours);
    }
    if (hours > 0) {
        return QStringLiteral("%1h %2m").arg(hours).arg(minutes);
    }
    if (minutes > 0) {
        return QStringLiteral("%1m %2s").arg(minutes).arg(seconds);
    }
    return QStringLiteral("%1s").arg(seconds);
}

QString TimezoneReset::formatCompactRemaining(int64_t totalSeconds)
{
    if (totalSeconds <= 0) {
        return QStringLiteral("Ready");
    }

    const int64_t days = totalSeconds / 86400;
    const int64_t hours = (totalSeconds % 86400) / 3600;
    const int64_t minutes = (totalSeconds % 3600) / 60;

    if (days > 0) {
        return QStringLiteral("%1d %2h").arg(days).arg(hours);
    }
    if (hours > 0) {
        return QStringLiteral("%1h %2m").arg(hours).arg(minutes);
    }
    if (minutes > 0) {
        return QStringLiteral("%1m").arg(minutes);
    }
    return QStringLiteral("%1s").arg(totalSeconds);
}

QString TimezoneReset::formatRelativeAge(int64_t ageSeconds)
{
    const int64_t clamped = ageSeconds > 0 ? ageSeconds : 0;
    if (clamped < 60) {
        return QStringLiteral("%1s ago").arg(clamped);
    }
    if (clamped < 3600) {
        return QStringLiteral("%1m ago").arg(clamped / 60);
    }
    if (clamped < 86400) {
        return QStringLiteral("%1h ago").arg(clamped / 3600);
    }
    return QStringLiteral("%1d ago").arg(clamped / 86400);
}
