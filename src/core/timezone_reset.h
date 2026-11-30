#pragma once

#include <QDateTime>
#include <QTimeZone>
#include <cstdint>

class TimezoneReset {
public:
    static QDateTime calculateNextDailyReset(const QDateTime &currentDateTime,
                                             const QTimeZone &timeZone,
                                             int resetHourUtc = 8);
    static int64_t secondsUntilReset(const QDateTime &currentDateTime,
                                     const QDateTime &resetDateTime);
    static QString formatRemainingTime(int64_t totalSeconds);
    static QString formatCompactRemaining(int64_t totalSeconds);
    static QString formatRelativeAge(int64_t ageSeconds);
};
