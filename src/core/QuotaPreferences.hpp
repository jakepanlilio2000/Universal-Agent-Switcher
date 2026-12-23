#pragma once

#include "core/QuotaStore.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

struct QuotaPreferences {
    static constexpr int minRefreshSeconds = 30;
    static constexpr int maxRefreshSeconds = 3600;
    static constexpr int maxSwitchPercent = 99;

    bool autoSwitchCodex{false};
    int switchPercent{10};
    int refreshSeconds{minRefreshSeconds};
    bool autoResetCodex{false};
    bool restartCodexDesktop{false};
    bool forceRestartCodexDesktop{false};
    bool restartOnAutoSwitch{false};
    bool autoSwitchAntigravity{false};
    int antigravitySwitchPercent{10};
    bool refreshSavedAntigravity{false};

    static QuotaPreferences load(const QuotaStore &store)
    {
        QString raw;
        store.get_setting(QStringLiteral("quota_preferences"), raw);
        const auto settings = QJsonDocument::fromJson(raw.toUtf8()).object();
        return {
            settings.value(QStringLiteral("autoSwitchCodex")).toBool(),
            std::clamp(settings.value(QStringLiteral("switchPercent")).toInt(10), 0, maxSwitchPercent),
            std::clamp(settings.value(QStringLiteral("refreshSeconds")).toInt(minRefreshSeconds),
                       minRefreshSeconds, maxRefreshSeconds),
            settings.value(QStringLiteral("autoResetCodex")).toBool(),
            settings.value(QStringLiteral("restartCodexDesktop")).toBool(),
            settings.value(QStringLiteral("forceRestartCodexDesktop")).toBool(),
            settings.value(QStringLiteral("restartOnAutoSwitch")).toBool(),
            settings.value(QStringLiteral("autoSwitchAntigravity")).toBool(),
            std::clamp(settings.value(QStringLiteral("antigravitySwitchPercent")).toInt(10), 0, maxSwitchPercent),
            settings.value(QStringLiteral("refreshSavedAntigravity")).toBool()
        };
    }

    QString serialized() const
    {
        const QJsonObject settings{
            {QStringLiteral("autoSwitchCodex"), autoSwitchCodex},
            {QStringLiteral("switchPercent"), switchPercent},
            {QStringLiteral("refreshSeconds"), refreshSeconds},
            {QStringLiteral("autoResetCodex"), autoResetCodex},
            {QStringLiteral("restartCodexDesktop"), restartCodexDesktop},
            {QStringLiteral("forceRestartCodexDesktop"), forceRestartCodexDesktop},
            {QStringLiteral("restartOnAutoSwitch"), restartOnAutoSwitch},
            {QStringLiteral("autoSwitchAntigravity"), autoSwitchAntigravity},
            {QStringLiteral("antigravitySwitchPercent"), antigravitySwitchPercent},
            {QStringLiteral("refreshSavedAntigravity"), refreshSavedAntigravity}
        };
        return QString::fromUtf8(QJsonDocument(settings).toJson(QJsonDocument::Compact));
    }
};
