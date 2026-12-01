#pragma once

#include <QString>

class DefaultPaths {
public:
    static QString defaultAgDir(int accountIndex);
    static QString defaultVsCodeDir();
    static QString defaultCliHome(int accountIndex);
    static QString defaultCodexHome();
    static QString codexProfilesRootDir();
    static QString codexProfileDirForAccount(const QString &accountId, const QString &root = codexProfilesRootDir());
    static QString defaultCodexDir(int accountIndex, const QString &accountId = {});
    static QString defaultClaudeHome();
    static QString claudeProfilesRootDir();
    static QString claudeProfileDirForAccount(const QString &accountId);
    static QString placeholderAgDir(int accountIndex);
    static QString placeholderCliHome(int accountIndex);
    static QString helperBannerText();
};
