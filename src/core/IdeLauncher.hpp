#pragma once

#include <QString>
#include <QVector>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>
#include "core/QuotaStore.hpp"

class QProcess;

enum class AntigravitySurface {
    App,
    Ide,
    VsCode
};

enum class CodexSurface {
    DesktopApp,
    Cli,
    VsCode
};

enum class SwitchAction {
    Failed,
    FocusedExisting,
    LaunchedNew
};

struct SwitchResult {
    SwitchAction action{SwitchAction::Failed};
    QString errorMessage;
};

class IdeLauncher {
public:
    static inline const QString codexStartupKey = QStringLiteral("launch_codex_on_startup");
    static inline const QString claudeStartupKey = QStringLiteral("launch_claude_on_startup");

    static QString surfaceToSetting(AntigravitySurface surface);
    static AntigravitySurface surfaceFromSetting(const QString &value,
                                                 AntigravitySurface fallback = AntigravitySurface::Ide);
    static AntigravitySurface defaultPreferredSurface();
    static QString surfaceDisplayName(AntigravitySurface surface);
    static QString surfaceShortName(AntigravitySurface surface);
    static QString codexSurfaceToSetting(CodexSurface surface);
    static CodexSurface codexSurfaceFromSetting(const QString &value,
                                                CodexSurface fallback = CodexSurface::DesktopApp);
    static QString codexSurfaceDisplayName(CodexSurface surface);
    static QString codexSurfaceShortName(CodexSurface surface);
    static QString findCodexDesktopExecutable();
    static QString findCodexCliExecutable();
    static std::optional<CodexSurface> installedCodexStartupSurface();
    static void launchStartupAgents(const QuotaStore &store);
    static QVector<uint32_t> findRunningCodexDesktopPids();
    static std::optional<bool> closeCodexDesktop(QString &outError, bool force);
    static SwitchResult openOrFocusCodexSurface(CodexSurface surface,
                                                uint32_t preferredPid = 0,
                                                const QString &codexHomeDir = QString());
    static bool configureCodexLogin(QProcess &process, const QString &stagingCodexHome);
    static QString findClaudeCliExecutable();
    static bool launchAgentTerminal(const QString &executable, const QStringList &arguments,
                                    const QString &homeVariable = {}, const QString &homeDir = {});
    static std::optional<AntigravitySurface> classifyProcessExeName(const QString &exeName);
    static QString findAntigravityAppExecutable();
    static QString findAntigravityIdeExecutable();
    static bool antigravityIdeSharesSignIn(const QString &executable);
    static bool prepareAntigravitySwitch(AntigravitySurface target, uint32_t expectedHostPid,
                                         QList<AntigravitySurface> &closed, QString &error);
    static QString findVsCodeExecutable();
    static QString findExecutableForSurface(AntigravitySurface surface);
    static QString nextIsolatedProfileDir(const std::vector<ProfileSnapshot> &existingProfiles,
                                            const QString &baseDirOverride = QString());
    static bool launchSurface(AntigravitySurface surface,
                              const QString &userDataDir = QString(),
                              QString *outError = nullptr);
    static bool launchForProfileDir(const QString &userDataDir, QString *outError = nullptr);
    static QString normalizeProfileDir(const QString &userDataDir);
    static QString extractUserDataDirFromCommandLine(const QString &commandLine);
    static bool focusRunningWindowByPid(uint32_t hostPid);
    static bool focusRunningSurfaceWindow(AntigravitySurface surface);
    static bool focusRunningWindowForProfileDir(const QString &userDataDir);
    static SwitchResult openOrFocusSurface(AntigravitySurface surface, uint32_t preferredHostPid = 0);
    static SwitchResult switchToProfileDir(const QString &userDataDir);
    static std::optional<ProfileSnapshot> selectBestIdeProfile(const std::vector<ProfileSnapshot> &snapshots,
                                                               const QString &currentActiveEmail = QString(),
                                                               const QString &providerFilter = QStringLiteral("gemini"));
private:
    static bool waitForCodexDesktopExit(const std::function<bool()> &isRunning, int timeoutMs);
};
