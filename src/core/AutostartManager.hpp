#pragma once

#include <QString>

class AutostartManager {
public:
    static bool is_enabled(const QString &keyName = QStringLiteral("GeminiQuotaTray"));
    static bool set_enabled(bool enabled, const QString &keyName = QStringLiteral("GeminiQuotaTray"), const QString &customPath = QString());
    static bool sync_executable_path(const QString &keyName = QStringLiteral("GeminiQuotaTray"));
    static QString autostart_command(const QString &customPath = QString());
};
