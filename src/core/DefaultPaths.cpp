#include "core/DefaultPaths.hpp"

#include <QDir>
#include <QtGlobal>

QString DefaultPaths::defaultAgDir(int accountIndex)
{
    const QString home = QDir::homePath();
    if (accountIndex <= 0) {
#ifdef Q_OS_WIN
        const QString ideDir = home + QStringLiteral("/AppData/Roaming/Antigravity IDE");
        if (QDir(ideDir + QStringLiteral("/User/globalStorage")).exists()) {
            return QDir::toNativeSeparators(ideDir);
        }
        return QDir::toNativeSeparators(home + QStringLiteral("/AppData/Roaming/Antigravity"));
#else
        const QString ideDir = home + QStringLiteral("/.config/Antigravity IDE");
        if (QDir(ideDir + QStringLiteral("/User/globalStorage")).exists()) {
            return QDir::toNativeSeparators(ideDir);
        }
        return QDir::toNativeSeparators(home + QStringLiteral("/.config/Antigravity"));
#endif
    }
    return QDir::toNativeSeparators(home + QStringLiteral("/.ag-profiles/account-%1").arg(accountIndex + 1));
}

QString DefaultPaths::defaultVsCodeDir()
{
    const QString home = QDir::homePath();
#ifdef Q_OS_WIN
    const QDir config(qEnvironmentVariable("APPDATA", home + QStringLiteral("/AppData/Roaming")));
#elif defined(Q_OS_MACOS)
    const QDir config(home + QStringLiteral("/Library/Application Support"));
#else
    const QDir config(qEnvironmentVariable("XDG_CONFIG_HOME", home + QStringLiteral("/.config")));
#endif
    const QString codeDir = config.filePath(QStringLiteral("Code"));
    const QString insidersDir = config.filePath(QStringLiteral("Code - Insiders"));
    if (QDir(codeDir).exists()) {
        return QDir::toNativeSeparators(codeDir);
    }
    if (QDir(insidersDir).exists()) {
        return QDir::toNativeSeparators(insidersDir);
    }
    return QDir::toNativeSeparators(codeDir);
}

QString DefaultPaths::defaultCliHome(int accountIndex)
{
    const QString home = QDir::homePath();
    if (accountIndex <= 0) {
        return QDir::toNativeSeparators(home + QStringLiteral("/.gemini"));
    }
    return QDir::toNativeSeparators(home + QStringLiteral("/.gemini-profiles/account-%1").arg(accountIndex + 1));
}

QString DefaultPaths::defaultCodexHome()
{
    const QString envHome = qEnvironmentVariable("CODEX_HOME").trimmed();
    if (!envHome.isEmpty()) {
        return QDir::toNativeSeparators(envHome);
    }
    return QDir::toNativeSeparators(QDir::homePath() + QStringLiteral("/.codex"));
}

QString DefaultPaths::codexProfilesRootDir()
{
    return QDir::toNativeSeparators(QDir::homePath() + QStringLiteral("/.codex-profiles"));
}

QString DefaultPaths::codexProfileDirForAccount(const QString &accountId, const QString &root)
{
    QString safeId;
    for (const QChar ch : accountId.trimmed()) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_')) {
            safeId.append(ch);
        }
    }
    if (safeId.isEmpty()) {
        safeId = QStringLiteral("default");
    }
    return QDir::toNativeSeparators(QDir(root).filePath(safeId));
}

QString DefaultPaths::defaultCodexDir(int accountIndex, const QString &accountId)
{
    return codexProfileDirForAccount(accountId.trimmed().isEmpty()
        ? QStringLiteral("account-%1").arg(accountIndex + 1) : accountId);
}

QString DefaultPaths::defaultClaudeHome()
{
    const auto configured = qEnvironmentVariable("CLAUDE_CONFIG_DIR").trimmed();
    return QDir::toNativeSeparators(configured.isEmpty() ? QDir::home().filePath(QStringLiteral(".claude"))
                                                       : QDir(configured).absolutePath());
}

QString DefaultPaths::claudeProfilesRootDir()
{
    return QDir::toNativeSeparators(QDir::home().filePath(QStringLiteral(".claude-profiles")));
}

QString DefaultPaths::claudeProfileDirForAccount(const QString &accountId)
{
    return QDir::toNativeSeparators(QDir(claudeProfilesRootDir()).filePath(accountId));
}

QString DefaultPaths::placeholderAgDir(int accountIndex)
{
    if (accountIndex <= 0) {
#ifdef Q_OS_WIN
        return QStringLiteral(R"(...\AppData\Roaming\Antigravity)");
#else
        return QStringLiteral(".../.config/Antigravity");
#endif
    }
#ifdef Q_OS_WIN
    return QStringLiteral(R"(...\.ag-profiles\account-%1)").arg(accountIndex + 1);
#else
    return QStringLiteral(".../.ag-profiles/account-%1").arg(accountIndex + 1);
#endif
}

QString DefaultPaths::placeholderCliHome(int accountIndex)
{
    if (accountIndex <= 0) {
#ifdef Q_OS_WIN
        return QStringLiteral(R"(...\.gemini)");
#else
        return QStringLiteral(".../.gemini");
#endif
    }
#ifdef Q_OS_WIN
    return QStringLiteral(R"(...\.gemini-profiles\account-%1)").arg(accountIndex + 1);
#else
    return QStringLiteral(".../.gemini-profiles/account-%1").arg(accountIndex + 1);
#endif
}

QString DefaultPaths::helperBannerText()
{
#ifdef Q_OS_WIN
    return QStringLiteral("Default locations: Primary account uses %APPDATA%\\Antigravity IDE (or %APPDATA%\\Antigravity) and %USERPROFILE%\\.gemini. Secondary profiles use %USERPROFILE%\\.ag-profiles\\account-N and %USERPROFILE%\\.gemini-profiles\\account-N.");
#else
    return QStringLiteral("Default locations: Primary account uses ~/.config/Antigravity IDE (or ~/.config/Antigravity) and ~/.gemini. Secondary profiles use ~/.ag-profiles/account-N and ~/.gemini-profiles/account-N.");
#endif
}
