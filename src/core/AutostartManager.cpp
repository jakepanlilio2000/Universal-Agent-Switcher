#include "core/AutostartManager.hpp"
#include <QSettings>
#include <QCoreApplication>
#include <QDir>

QString AutostartManager::autostart_command(const QString &customPath)
{
    QString exePath = customPath;
    if (exePath.isEmpty()) {
        exePath = QCoreApplication::applicationFilePath();
    }
    exePath = QDir::toNativeSeparators(exePath);
    return QStringLiteral("\"%1\" --minimized").arg(exePath);
}

bool AutostartManager::is_enabled(const QString &keyName)
{
#ifdef Q_OS_WIN
    QSettings bootSettings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"), QSettings::NativeFormat);
    if (!bootSettings.contains(keyName)) {
        return false;
    }
    const QString val = bootSettings.value(keyName).toString().trimmed();
    return !val.isEmpty();
#else
    return false;
#endif
}

bool AutostartManager::set_enabled(bool enabled, const QString &keyName, const QString &customPath)
{
#ifdef Q_OS_WIN
    QSettings bootSettings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"), QSettings::NativeFormat);
    if (enabled) {
        bootSettings.setValue(keyName, autostart_command(customPath));
    } else {
        bootSettings.remove(keyName);
    }
    bootSettings.sync();
    return bootSettings.status() == QSettings::NoError;
#else
    return true;
#endif
}

bool AutostartManager::sync_executable_path(const QString &keyName)
{
#ifdef Q_OS_WIN
    if (is_enabled(keyName)) {
        return set_enabled(true, keyName);
    }
    return true;
#else
    return true;
#endif
}
