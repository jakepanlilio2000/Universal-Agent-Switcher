#include "core/IdeLauncher.hpp"
#include "core/DefaultPaths.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVersionNumber>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <cstdint>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <appmodel.h>
#include <tlhelp32.h>
#include <winternl.h>

typedef NTSTATUS(NTAPI *pfnNtQueryInformationProcess)(
    HANDLE ProcessHandle,
    ULONG ProcessInformationClass,
    PVOID ProcessInformation,
    ULONG ProcessInformationLength,
    PULONG ReturnLength
);

namespace {

struct WindowSearchContext {
    const QSet<uint32_t> *targetPids{nullptr};
    HWND foundHwnd{nullptr};
    DWORD foundPid{0};
};

BOOL CALLBACK enumWindowsForProfileProc(HWND hwnd, LPARAM lParam)
{
    auto *ctx = reinterpret_cast<WindowSearchContext *>(lParam);
    if (!ctx || !ctx->targetPids) {
        return TRUE;
    }
    if (!IsWindowVisible(hwnd)) {
        return TRUE;
    }
    if (GetWindow(hwnd, GW_OWNER) != nullptr) {
        return TRUE;
    }
    if (GetWindowTextLengthW(hwnd) <= 0) {
        return TRUE;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (ctx->targetPids->contains(static_cast<uint32_t>(pid))) {
        ctx->foundHwnd = hwnd;
        ctx->foundPid = pid;
        return FALSE;
    }
    return TRUE;
}

bool focusWindowForPidSet(const QSet<uint32_t> &targetPids)
{
    if (targetPids.isEmpty()) {
        return false;
    }

    WindowSearchContext ctx;
    ctx.targetPids = &targetPids;
    EnumWindows(enumWindowsForProfileProc, reinterpret_cast<LPARAM>(&ctx));

    if (!ctx.foundHwnd) {
        return false;
    }

    if (IsIconic(ctx.foundHwnd)) {
        ShowWindow(ctx.foundHwnd, SW_RESTORE);
    }
    AllowSetForegroundWindow(ctx.foundPid);
    BringWindowToTop(ctx.foundHwnd);
    SetForegroundWindow(ctx.foundHwnd);
    return true;
}

void requestWindowClose(const QSet<uint32_t> &targets, bool visibleOnly)
{
    struct Request {
        const QSet<uint32_t> &pids;
        bool visibleOnly;
    } request{targets, visibleOnly};
    EnumWindows([](HWND window, LPARAM context) -> BOOL {
        const auto &req = *reinterpret_cast<const Request *>(context);
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (req.pids.contains(pid) && !GetWindow(window, GW_OWNER) &&
            (req.visibleOnly ? IsWindowVisible(window) : GetWindowTextLengthW(window) > 0)) {
            PostMessageW(window, WM_CLOSE, 0, 0);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&request));
}

bool hasVisibleTopLevelWindow(const QSet<uint32_t> &targets)
{
    if (targets.isEmpty()) {
        return false;
    }
    struct Check {
        const QSet<uint32_t> &pids;
        bool found{false};
    } check{targets, false};
    EnumWindows([](HWND window, LPARAM context) -> BOOL {
        auto &chk = *reinterpret_cast<Check *>(context);
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (chk.pids.contains(pid) && !GetWindow(window, GW_OWNER) && IsWindowVisible(window)) {
            chk.found = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&check));
    return check.found;
}

QString canonicalPathOrClean(const QString &rawPath)
{
    if (rawPath.trimmed().isEmpty()) {
        return QString();
    }
    const QString canon = QFileInfo(rawPath).canonicalFilePath();
    return QDir::toNativeSeparators(canon.isEmpty() ? QDir::cleanPath(rawPath) : canon);
}

QString queryProcessImagePath(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return QString();
    }
    wchar_t path[32768];
    DWORD length = 32768;
    QString result;
    if (QueryFullProcessImageNameW(process, 0, path, &length)) {
        result = canonicalPathOrClean(QString::fromWCharArray(path, static_cast<int>(length)));
    }
    CloseHandle(process);
    return result;
}

QString findRunningSurfaceExecutable(AntigravitySurface surface)
{
    DWORD currentSession = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &currentSession)) {
        return QString();
    }
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return QString();
    }
    QString foundPath;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
        const auto detected = IdeLauncher::classifyProcessExeName(QString::fromWCharArray(entry.szExeFile));
        DWORD procSession = 0;
        if (!detected || *detected != surface ||
            !ProcessIdToSessionId(entry.th32ProcessID, &procSession) || procSession != currentSession) {
            continue;
        }
        const QString img = queryProcessImagePath(entry.th32ProcessID);
        if (!img.isEmpty() && img.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive)) {
            foundPath = img;
            break;
        }
    }
    CloseHandle(snapshot);
    return foundPath;
}

bool terminateVerifiedProcess(uint32_t pid, const QString &expectedCanonicalPath)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
    if (!process) {
        return false;
    }
    wchar_t path[32768];
    DWORD length = 32768;
    bool terminated = false;
    if (QueryFullProcessImageNameW(process, 0, path, &length)) {
        const QString actual = canonicalPathOrClean(QString::fromWCharArray(path, static_cast<int>(length)));
        if (actual.compare(expectedCanonicalPath, Qt::CaseInsensitive) == 0) {
            terminated = TerminateProcess(process, 0) != FALSE;
        }
    }
    CloseHandle(process);
    return terminated;
}

QMap<uint32_t, QString> findAntigravityLanguageServers(const QStringList &installDirs)
{
    QMap<uint32_t, QString> matches;
    if (installDirs.isEmpty()) {
        return matches;
    }
    DWORD currentSession = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &currentSession)) {
        return matches;
    }
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return matches;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
        const QString exeName = QString::fromWCharArray(entry.szExeFile);
        if (!exeName.contains(QStringLiteral("language_server"), Qt::CaseInsensitive)) {
            continue;
        }
        DWORD procSession = 0;
        if (!ProcessIdToSessionId(entry.th32ProcessID, &procSession) || procSession != currentSession) {
            continue;
        }
        const QString img = queryProcessImagePath(entry.th32ProcessID);
        if (img.isEmpty()) {
            continue;
        }
        for (const QString &prefix : installDirs) {
            if (!prefix.isEmpty() && img.startsWith(prefix, Qt::CaseInsensitive)) {
                matches.insert(entry.th32ProcessID, img);
                break;
            }
        }
    }
    CloseHandle(snapshot);
    return matches;
}

bool isCodexDesktopProcess(HANDLE process, const QString &desktopPath)
{
    wchar_t family[128];
    UINT32 length = 128;
    const auto status = GetPackageFamilyName(process, &length, family);
    if (status == ERROR_SUCCESS) {
        return QString::fromWCharArray(family).compare(QStringLiteral("OpenAI.Codex_2p2nqsd0c76g0"), Qt::CaseInsensitive) == 0;
    }
    if (status != APPMODEL_ERROR_NO_PACKAGE || desktopPath.isEmpty()) {
        return false;
    }
    wchar_t path[32768];
    DWORD pathLength = 32768;
    return QueryFullProcessImageNameW(process, 0, path, &pathLength)
        && desktopPath.compare(QString::fromWCharArray(path, pathLength), Qt::CaseInsensitive) == 0;
}

}
#endif

QString IdeLauncher::surfaceToSetting(AntigravitySurface surface)
{
    switch (surface) {
    case AntigravitySurface::App:
        return QStringLiteral("app");
    case AntigravitySurface::VsCode:
        return QStringLiteral("vscode");
    case AntigravitySurface::Ide:
    default:
        return QStringLiteral("ide");
    }
}

AntigravitySurface IdeLauncher::surfaceFromSetting(const QString &value, AntigravitySurface fallback)
{
    const QString norm = value.trimmed().toLower();
    if (norm == QStringLiteral("app")) {
        return AntigravitySurface::App;
    }
    if (norm == QStringLiteral("ide")) {
        return AntigravitySurface::Ide;
    }
    if (norm == QStringLiteral("vscode") ||
        norm == QStringLiteral("vs_code") ||
        norm == QStringLiteral("vs-code") ||
        norm == QStringLiteral("code")) {
        return AntigravitySurface::VsCode;
    }
    return fallback;
}

AntigravitySurface IdeLauncher::defaultPreferredSurface()
{
    if (!findAntigravityAppExecutable().isEmpty()) {
        return AntigravitySurface::App;
    }
    if (!findAntigravityIdeExecutable().isEmpty()) {
        return AntigravitySurface::Ide;
    }
    if (!findVsCodeExecutable().isEmpty()) {
        return AntigravitySurface::VsCode;
    }
    return AntigravitySurface::Ide;
}

QString IdeLauncher::surfaceDisplayName(AntigravitySurface surface)
{
    switch (surface) {
    case AntigravitySurface::App:
        return QStringLiteral("Antigravity App");
    case AntigravitySurface::VsCode:
        return QStringLiteral("VS Code");
    case AntigravitySurface::Ide:
    default:
        return QStringLiteral("Antigravity IDE");
    }
}

QString IdeLauncher::surfaceShortName(AntigravitySurface surface)
{
    switch (surface) {
    case AntigravitySurface::App:
        return QStringLiteral("App");
    case AntigravitySurface::VsCode:
        return QStringLiteral("VS Code");
    case AntigravitySurface::Ide:
    default:
        return QStringLiteral("IDE");
    }
}

std::optional<AntigravitySurface> IdeLauncher::classifyProcessExeName(const QString &exeName)
{
    QString normalized = exeName.trimmed();
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString base = QFileInfo(normalized).fileName().trimmed().toLower();
    if (base.isEmpty()) {
        return std::nullopt;
    }
    if (base.contains(QStringLiteral("antigravity ide")) ||
        base.contains(QStringLiteral("antigravity-ide"))) {
        return AntigravitySurface::Ide;
    }
    if (base == QStringLiteral("antigravity.exe") ||
        base == QStringLiteral("antigravity")) {
        return AntigravitySurface::App;
    }
    if (base == QStringLiteral("code.exe") ||
        base == QStringLiteral("code") ||
        base == QStringLiteral("code - insiders.exe") ||
        base == QStringLiteral("code-insiders.exe") ||
        base == QStringLiteral("code-insiders")) {
        return AntigravitySurface::VsCode;
    }
    return std::nullopt;
}

QString IdeLauncher::findAntigravityAppExecutable()
{
#ifdef Q_OS_WIN
    const QString home = QDir::homePath();
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    const QString programFiles = qEnvironmentVariable("ProgramFiles");
    const QString programFilesX86 = qEnvironmentVariable("ProgramFiles(x86)");
    QStringList directCandidates;
    if (!localAppData.isEmpty()) {
        directCandidates << localAppData + QStringLiteral("/Programs/antigravity/Antigravity.exe")
                         << localAppData + QStringLiteral("/Programs/Antigravity/Antigravity.exe");
    }
    directCandidates << home + QStringLiteral("/AppData/Local/Programs/antigravity/Antigravity.exe");
    if (!programFiles.isEmpty()) {
        directCandidates << programFiles + QStringLiteral("/antigravity/Antigravity.exe")
                         << programFiles + QStringLiteral("/Antigravity/Antigravity.exe");
    }
    if (!programFilesX86.isEmpty()) {
        directCandidates << programFilesX86 + QStringLiteral("/antigravity/Antigravity.exe")
                         << programFilesX86 + QStringLiteral("/Antigravity/Antigravity.exe");
    }
    directCandidates << QStringLiteral("C:/Program Files/antigravity/Antigravity.exe")
                     << QStringLiteral("C:/Program Files/Antigravity/Antigravity.exe");

    for (const QString &path : directCandidates) {
        if (QFile::exists(path)) {
            return QDir::toNativeSeparators(path);
        }
    }

    static const QStringList pathCandidates = {
        QStringLiteral("antigravity.exe"),
        QStringLiteral("antigravity.cmd"),
        QStringLiteral("antigravity")
    };
    for (const QString &name : pathCandidates) {
        const QString found = QStandardPaths::findExecutable(name);
        if (!found.isEmpty()) {
            return QDir::toNativeSeparators(found);
        }
    }
    const QString runningExe = findRunningSurfaceExecutable(AntigravitySurface::App);
    if (!runningExe.isEmpty()) {
        return runningExe;
    }
#else
#ifdef Q_OS_MACOS
    const QStringList macCandidates = {
        QStringLiteral("/Applications/Antigravity.app/Contents/MacOS/Antigravity"),
        QDir::homePath() + QStringLiteral("/Applications/Antigravity.app/Contents/MacOS/Antigravity")
    };
    for (const QString &path : macCandidates) {
        if (QFileInfo(path).isExecutable()) {
            return path;
        }
    }
#endif
    const QString found = QStandardPaths::findExecutable(QStringLiteral("antigravity"));
    if (!found.isEmpty()) {
        return found;
    }
#endif

    return QString();
}

QString IdeLauncher::findAntigravityIdeExecutable()
{
#ifdef Q_OS_WIN
    const QString home = QDir::homePath();
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    const QString programFiles = qEnvironmentVariable("ProgramFiles");
    const QString programFilesX86 = qEnvironmentVariable("ProgramFiles(x86)");
    QStringList directCandidates;
    if (!localAppData.isEmpty()) {
        directCandidates << localAppData + QStringLiteral("/Programs/Antigravity IDE/Antigravity IDE.exe");
    }
    directCandidates << home + QStringLiteral("/AppData/Local/Programs/Antigravity IDE/Antigravity IDE.exe");
    if (!programFiles.isEmpty()) {
        directCandidates << programFiles + QStringLiteral("/Antigravity IDE/Antigravity IDE.exe");
    }
    if (!programFilesX86.isEmpty()) {
        directCandidates << programFilesX86 + QStringLiteral("/Antigravity IDE/Antigravity IDE.exe");
    }
    directCandidates << QStringLiteral("C:/Program Files/Antigravity IDE/Antigravity IDE.exe");

    for (const QString &path : directCandidates) {
        if (QFile::exists(path)) {
            return QDir::toNativeSeparators(path);
        }
    }

    static const QStringList pathCandidates = {
        QStringLiteral("antigravity-ide.exe"),
        QStringLiteral("antigravity-ide.cmd"),
        QStringLiteral("antigravity-ide")
    };
    for (const QString &name : pathCandidates) {
        const QString found = QStandardPaths::findExecutable(name);
        if (!found.isEmpty()) {
            return QDir::toNativeSeparators(found);
        }
    }
    const QString runningExe = findRunningSurfaceExecutable(AntigravitySurface::Ide);
    if (!runningExe.isEmpty()) {
        return runningExe;
    }
#else
#ifdef Q_OS_MACOS
    const QStringList macCandidates = {
        QStringLiteral("/Applications/Antigravity IDE.app/Contents/MacOS/Antigravity IDE"),
        QDir::homePath() + QStringLiteral("/Applications/Antigravity IDE.app/Contents/MacOS/Antigravity IDE")
    };
    for (const QString &path : macCandidates) {
        if (QFileInfo(path).isExecutable()) {
            return path;
        }
    }
#endif
    const QString found = QStandardPaths::findExecutable(QStringLiteral("antigravity-ide"));
    if (!found.isEmpty()) {
        return found;
    }
#endif

    return QString();
}

bool IdeLauncher::antigravityIdeSharesSignIn(const QString &executable)
{
    if (executable.isEmpty()) {
        return false;
    }
    QFile product(QFileInfo(executable).dir().filePath(QStringLiteral("resources/app/product.json")));
    if (!product.open(QIODevice::ReadOnly)) {
        return false;
    }
    const auto metadata = QJsonDocument::fromJson(product.readAll()).object();
    const auto version = QVersionNumber::fromString(metadata.value(QStringLiteral("ideVersion")).toString());
    return version.normalized() >= QVersionNumber(2, 6);
}

bool IdeLauncher::prepareAntigravitySwitch(AntigravitySurface target, uint32_t expectedHostPid,
                                            QList<AntigravitySurface> &closed, QString &error)
{
#ifdef Q_OS_WIN
    QMap<AntigravitySurface, QString> clients;
    const auto app = findAntigravityAppExecutable();
    const auto ide = findAntigravityIdeExecutable();
    if (app.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive)) {
        const QString canonApp = canonicalPathOrClean(app);
        if (!canonApp.isEmpty()) {
            clients.insert(AntigravitySurface::App, canonApp);
        }
    }
    if (antigravityIdeSharesSignIn(ide) && ide.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive)) {
        const QString canonIde = canonicalPathOrClean(ide);
        if (!canonIde.isEmpty()) {
            clients.insert(AntigravitySurface::Ide, canonIde);
        }
    }
    if (clients.value(target).isEmpty()) {
        error = QStringLiteral("Install Antigravity App or IDE 2.6 or later to switch saved sign-ins.");
        return false;
    }

    QStringList installDirPrefixes;
    for (auto it = clients.cbegin(); it != clients.cend(); ++it) {
        QString dir = canonicalPathOrClean(QFileInfo(it.value()).absolutePath());
        if (!dir.isEmpty()) {
            if (!dir.endsWith(QLatin1Char('\\'))) {
                dir.append(QLatin1Char('\\'));
            }
            installDirPrefixes.append(dir);
        }
    }

    DWORD session = 0;
    const auto running = [&]() -> std::optional<QMap<uint32_t, AntigravitySurface>> {
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
            return std::nullopt;
        }
        const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            return std::nullopt;
        }
        QMap<uint32_t, AntigravitySurface> matches;
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
            const auto client = classifyProcessExeName(QString::fromWCharArray(entry.szExeFile));
            DWORD processSession = 0;
            if (!client || !clients.contains(*client) ||
                !ProcessIdToSessionId(entry.th32ProcessID, &processSession) || session != processSession) {
                continue;
            }
            const QString img = queryProcessImagePath(entry.th32ProcessID);
            if (!img.isEmpty() && clients.value(*client).compare(img, Qt::CaseInsensitive) == 0) {
                matches.insert(entry.th32ProcessID, *client);
            }
        }
        const auto status = GetLastError();
        CloseHandle(snapshot);
        return status == ERROR_NO_MORE_FILES ? std::make_optional(matches) : std::nullopt;
    };

    const auto stopLingeringLanguageServers = [&]() {
        auto servers = findAntigravityLanguageServers(installDirPrefixes);
        if (servers.isEmpty()) {
            return;
        }
        QElapsedTimer lsWait;
        lsWait.start();
        while (!servers.isEmpty() && lsWait.elapsed() < 2000) {
            QThread::msleep(150);
            servers = findAntigravityLanguageServers(installDirPrefixes);
        }
        if (servers.isEmpty()) {
            return;
        }
        for (auto it = servers.cbegin(); it != servers.cend(); ++it) {
            terminateVerifiedProcess(it.key(), it.value());
        }
        lsWait.restart();
        while (!findAntigravityLanguageServers(installDirPrefixes).isEmpty() && lsWait.elapsed() < 2000) {
            QThread::msleep(100);
        }
    };

    const auto initial = running();
    if (!initial) {
        error = QStringLiteral("Could not check running Antigravity clients. Try again.");
        return false;
    }
    const bool automaticSwitch = (expectedHostPid != 0);
    if (automaticSwitch && (!initial->contains(expectedHostPid) || initial->value(expectedHostPid) != target)) {
        error = QStringLiteral("The active Antigravity client changed. Automatic switching was cancelled.");
        return false;
    }
    if (initial->isEmpty()) {
        stopLingeringLanguageServers();
        return true;
    }

    auto waitUntilExited = [&](int timeoutMs) -> std::optional<QMap<uint32_t, AntigravitySurface>> {
        QElapsedTimer timer;
        timer.start();
        auto rem = running();
        while (rem && !rem->isEmpty() && timer.elapsed() < timeoutMs) {
            QThread::msleep(150);
            rem = running();
        }
        return rem;
    };

    // Phase 1: ask visible windows to close cleanly.
    const QSet<uint32_t> initialTargets(initial->keyBegin(), initial->keyEnd());
    requestWindowClose(initialTargets, true);
    auto remaining = waitUntilExited(automaticSwitch ? 7000 : 5000);

    // Phase 2: also ask hidden/tray Electron windows to close cleanly.
    if (remaining && !remaining->isEmpty()) {
        const QSet<uint32_t> remPids(remaining->keyBegin(), remaining->keyEnd());
        requestWindowClose(remPids, false);
        remaining = waitUntilExited(1500);
    }

    // Phase 3: terminate remaining verified Antigravity processes when safe.
    // On automatic switch, never force-close if a visible window (e.g. save prompt) remains.
    if (remaining && !remaining->isEmpty()) {
        const QSet<uint32_t> remPids(remaining->keyBegin(), remaining->keyEnd());
        const bool canTerminate = !automaticSwitch || !hasVisibleTopLevelWindow(remPids);
        if (canTerminate) {
            for (auto it = remaining->cbegin(); it != remaining->cend(); ++it) {
                terminateVerifiedProcess(it.key(), clients.value(it.value()));
            }
            remaining = waitUntilExited(3000);
        }
    }

    if (remaining) {
        for (const auto client : *initial) {
            if (!closed.contains(client) && !remaining->values().contains(client)) {
                closed.append(client);
            }
        }
        if (remaining->isEmpty()) {
            stopLingeringLanguageServers();
            return true;
        }
    }
    error = QStringLiteral("Finish saving and quit Antigravity, then try again. The sign-in was kept.");
#else
    Q_UNUSED(target);
    Q_UNUSED(expectedHostPid);
    Q_UNUSED(closed);
    error = QStringLiteral("Saved Antigravity sign-ins are available on Windows.");
#endif
    return false;
}

QString IdeLauncher::findVsCodeExecutable()
{
#ifdef Q_OS_WIN
    const QString home = QDir::homePath();
    const QStringList directCandidates = {
        home + QStringLiteral("/AppData/Local/Programs/Microsoft VS Code/Code.exe"),
        QStringLiteral("C:/Program Files/Microsoft VS Code/Code.exe"),
        home + QStringLiteral("/AppData/Local/Programs/Microsoft VS Code Insiders/Code - Insiders.exe"),
        QStringLiteral("C:/Program Files/Microsoft VS Code Insiders/Code - Insiders.exe")
    };

    for (const QString &path : directCandidates) {
        if (QFile::exists(path)) {
            return QDir::toNativeSeparators(path);
        }
    }

    static const QStringList pathCandidates = {
        QStringLiteral("code.cmd"),
        QStringLiteral("code"),
        QStringLiteral("code-insiders.cmd"),
        QStringLiteral("code-insiders")
    };
    for (const QString &name : pathCandidates) {
        const QString found = QStandardPaths::findExecutable(name);
        if (!found.isEmpty()) {
            return QDir::toNativeSeparators(found);
        }
    }
#else
    static const QStringList pathCandidates = {
        QStringLiteral("code"),
        QStringLiteral("code-insiders")
    };
    for (const QString &name : pathCandidates) {
        const QString found = QStandardPaths::findExecutable(name);
        if (!found.isEmpty()) {
            return found;
        }
    }
#endif

    return QString();
}

QString IdeLauncher::findExecutableForSurface(AntigravitySurface surface)
{
    switch (surface) {
    case AntigravitySurface::App:
        return findAntigravityAppExecutable();
    case AntigravitySurface::VsCode:
        return findVsCodeExecutable();
    case AntigravitySurface::Ide:
    default:
        return findAntigravityIdeExecutable();
    }
}

QString IdeLauncher::nextIsolatedProfileDir(const std::vector<ProfileSnapshot> &existingProfiles,
                                            const QString &baseDirOverride)
{
    const QString baseDir = baseDirOverride.isEmpty()
        ? (QDir::homePath() + QStringLiteral("/.ag-profiles"))
        : baseDirOverride;

    QSet<QString> usedPaths;
    for (const auto &snap : existingProfiles) {
        if (!snap.agUserDir.isEmpty()) {
            usedPaths.insert(QDir::cleanPath(QDir::fromNativeSeparators(snap.agUserDir)).toLower());
        }
    }

    for (int index = 2; index < 1000; ++index) {
        const QString candidate = QDir(baseDir).filePath(QStringLiteral("account-%1").arg(index));
        const QString normCandidate = QDir::cleanPath(QDir::fromNativeSeparators(candidate)).toLower();
        if (!QDir(candidate).exists() && !usedPaths.contains(normCandidate)) {
            return QDir::toNativeSeparators(candidate);
        }
    }

    return QDir::toNativeSeparators(QDir(baseDir).filePath(QStringLiteral("account-new")));
}

bool IdeLauncher::launchSurface(AntigravitySurface surface, const QString &userDataDir, QString *outError)
{
    const QString exePath = findExecutableForSurface(surface);
    if (exePath.isEmpty()) {
        if (outError) {
            *outError = QStringLiteral("%1 was not found.").arg(surfaceDisplayName(surface));
        }
        return false;
    }

    QStringList args;
    if ((surface == AntigravitySurface::Ide || surface == AntigravitySurface::VsCode) &&
        !userDataDir.isEmpty()) {
        const QString nativeDir = QDir::toNativeSeparators(userDataDir);
        QDir().mkpath(nativeDir);
        args << QStringLiteral("--user-data-dir=%1").arg(nativeDir);
    }

    bool started = false;
    if (exePath.endsWith(QStringLiteral(".cmd"), Qt::CaseInsensitive) ||
        exePath.endsWith(QStringLiteral(".bat"), Qt::CaseInsensitive)) {
        QStringList cmdArgs;
        cmdArgs << QStringLiteral("/c") << exePath << args;
        started = QProcess::startDetached(QStringLiteral("cmd.exe"), cmdArgs);
    } else {
        started = QProcess::startDetached(exePath, args);
    }

    if (!started && outError) {
        *outError = QStringLiteral("Failed to start %1.").arg(surfaceDisplayName(surface));
    }
    return started;
}

bool IdeLauncher::launchForProfileDir(const QString &userDataDir, QString *outError)
{
    if (!findAntigravityIdeExecutable().isEmpty()) {
        return launchSurface(AntigravitySurface::Ide, userDataDir, outError);
    }
    return launchSurface(AntigravitySurface::App, QString(), outError);
}

QString IdeLauncher::normalizeProfileDir(const QString &userDataDir)
{
    const QString effective = userDataDir.trimmed().isEmpty()
        ? DefaultPaths::defaultAgDir(0)
        : userDataDir.trimmed();
    return QDir::cleanPath(QDir::fromNativeSeparators(effective)).toLower();
}

QString IdeLauncher::extractUserDataDirFromCommandLine(const QString &commandLine)
{
    static const QStringList flags = {
        QStringLiteral("--user-data-dir"),
        QStringLiteral("--user_data_dir")
    };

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
    if (start < commandLine.length() &&
        commandLine[start] != QLatin1Char('=') &&
        !commandLine[start].isSpace()) {
        return QString();
    }

    while (start < commandLine.length() &&
           (commandLine[start] == QLatin1Char('=') || commandLine[start].isSpace())) {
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

bool IdeLauncher::focusRunningWindowByPid(uint32_t hostPid)
{
#ifdef Q_OS_WIN
    if (hostPid == 0) {
        return false;
    }
    QSet<uint32_t> targetPids;
    targetPids.insert(hostPid);
    return focusWindowForPidSet(targetPids);
#else
    Q_UNUSED(hostPid);
    return false;
#endif
}

bool IdeLauncher::focusRunningSurfaceWindow(AntigravitySurface surface)
{
#ifdef Q_OS_WIN
    HMODULE hNtdll = GetModuleHandleW(L"ntdll.dll");
    if (!hNtdll) {
        return false;
    }
    auto queryProc = reinterpret_cast<pfnNtQueryInformationProcess>(
        GetProcAddress(hNtdll, "NtQueryInformationProcess")
    );
    if (!queryProc) {
        return false;
    }

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) {
        return false;
    }

    QSet<uint32_t> matchingPids;
    auto readCmdLine = [&](uint32_t pid) -> QString {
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
                auto *unicodeStr = reinterpret_cast<UNICODE_STRING *>(buffer.data());
                if (unicodeStr->Buffer && unicodeStr->Length > 0) {
                    cmdLine = QString::fromWCharArray(
                        unicodeStr->Buffer,
                        unicodeStr->Length / sizeof(wchar_t)
                    );
                }
            }
        }
        CloseHandle(hProc);
        return cmdLine;
    };

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            const QString exeName = QString::fromWCharArray(pe.szExeFile);
            const auto detected = classifyProcessExeName(exeName);
            if (!detected.has_value() || *detected != surface) {
                continue;
            }
            const QString cmdLine = readCmdLine(pe.th32ProcessID);
            if (cmdLine.contains(QStringLiteral("--type="), Qt::CaseInsensitive)) {
                continue;
            }
            matchingPids.insert(static_cast<uint32_t>(pe.th32ProcessID));
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);

    return focusWindowForPidSet(matchingPids);
#else
    Q_UNUSED(surface);
    return false;
#endif
}

bool IdeLauncher::focusRunningWindowForProfileDir(const QString &userDataDir)
{
#ifdef Q_OS_WIN
    HMODULE hNtdll = GetModuleHandleW(L"ntdll.dll");
    if (!hNtdll) {
        return false;
    }
    auto queryProc = reinterpret_cast<pfnNtQueryInformationProcess>(
        GetProcAddress(hNtdll, "NtQueryInformationProcess")
    );
    if (!queryProc) {
        return false;
    }

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) {
        return false;
    }

    const QString targetNorm = normalizeProfileDir(userDataDir);
    QSet<uint32_t> matchingPids;

    auto readCmdLine = [&](uint32_t pid) -> QString {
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
                auto *unicodeStr = reinterpret_cast<UNICODE_STRING *>(buffer.data());
                if (unicodeStr->Buffer && unicodeStr->Length > 0) {
                    cmdLine = QString::fromWCharArray(
                        unicodeStr->Buffer,
                        unicodeStr->Length / sizeof(wchar_t)
                    );
                }
            }
        }
        CloseHandle(hProc);
        return cmdLine;
    };

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            const QString exeName = QString::fromWCharArray(pe.szExeFile);
            if (!exeName.contains(QStringLiteral("antigravity"), Qt::CaseInsensitive)) {
                continue;
            }
            const QString cmdLine = readCmdLine(pe.th32ProcessID);
            if (cmdLine.contains(QStringLiteral("--type="), Qt::CaseInsensitive)) {
                continue;
            }
            const QString procDir = extractUserDataDirFromCommandLine(cmdLine);
            const QString procNorm = normalizeProfileDir(procDir);
            if (procNorm == targetNorm) {
                matchingPids.insert(static_cast<uint32_t>(pe.th32ProcessID));
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);

    return focusWindowForPidSet(matchingPids);
#else
    Q_UNUSED(userDataDir);
    return false;
#endif
}

SwitchResult IdeLauncher::openOrFocusSurface(AntigravitySurface surface, uint32_t preferredHostPid)
{
    if (preferredHostPid > 0 && focusRunningWindowByPid(preferredHostPid)) {
        return {SwitchAction::FocusedExisting, QString()};
    }

    if (focusRunningSurfaceWindow(surface)) {
        return {SwitchAction::FocusedExisting, QString()};
    }

    QString errMsg;
    if (launchSurface(surface, QString(), &errMsg)) {
        return {SwitchAction::LaunchedNew, QString()};
    }

    return {
        SwitchAction::Failed,
        errMsg.isEmpty()
            ? QStringLiteral("Failed to start %1.").arg(surfaceDisplayName(surface))
            : errMsg
    };
}

SwitchResult IdeLauncher::switchToProfileDir(const QString &userDataDir)
{
    const QString targetDir = userDataDir.trimmed().isEmpty()
        ? DefaultPaths::defaultAgDir(0)
        : userDataDir.trimmed();

    if (focusRunningWindowForProfileDir(targetDir)) {
        return {SwitchAction::FocusedExisting, QString()};
    }

    QString errMsg;
    if (launchForProfileDir(targetDir, &errMsg)) {
        return {SwitchAction::LaunchedNew, QString()};
    }

    return {
        SwitchAction::Failed,
        errMsg.isEmpty() ? QStringLiteral("Failed to start Antigravity IDE.") : errMsg
    };
}

std::optional<ProfileSnapshot> IdeLauncher::selectBestIdeProfile(const std::vector<ProfileSnapshot> &snapshots,
                                                                   const QString &currentActiveEmail,
                                                                   const QString &providerFilter)
{
    struct RankedCandidate {
        ProfileSnapshot snap;
        long long effectiveBps{0};
        long long weeklyBps{0};
        long long fiveHourBps{0};
        int tierRank{0};
        bool isCurrent{false};
    };

    const QString normProviderFilter = providerFilter.trimmed().toLower();
    std::vector<RankedCandidate> candidates;
    candidates.reserve(snapshots.size());

    for (const auto &snap : snapshots) {
        if (!normProviderFilter.isEmpty()) {
            const QString snapProvider = snap.isCodex()
                ? QStringLiteral("codex")
                : (snap.isClaude() ? QStringLiteral("claude") : QStringLiteral("gemini"));
            if (snapProvider != normProviderFilter) {
                continue;
            }
        }
        if ((snap.geminiFiveHour.hasData && snap.geminiFiveHour.remainingFraction <= 0.0) ||
            (snap.geminiWeekly.hasData && snap.geminiWeekly.remainingFraction <= 0.0)) {
            continue;
        }
        if (snap.needsCodexSignIn() || snap.syncState == QStringLiteral("sign_in_required")) {
            continue;
        }

        double effectiveGemini = 0.5;
        if (snap.geminiFiveHour.hasData && snap.geminiWeekly.hasData) {
            effectiveGemini = (std::min)(snap.geminiFiveHour.remainingFraction, snap.geminiWeekly.remainingFraction);
        } else if (snap.geminiFiveHour.hasData) {
            effectiveGemini = snap.geminiFiveHour.remainingFraction;
        } else if (snap.geminiWeekly.hasData) {
            effectiveGemini = snap.geminiWeekly.remainingFraction;
        } else if (snap.agHasData) {
            effectiveGemini = snap.lowestRemainingFraction;
        }

        const double weeklyScore = snap.geminiWeekly.hasData ? snap.geminiWeekly.remainingFraction : effectiveGemini;
        const double fiveHourScore = snap.geminiFiveHour.hasData ? snap.geminiFiveHour.remainingFraction : effectiveGemini;

        int tierRank = 0;
        const QString tier = snap.effectiveTier();
        if (tier == QStringLiteral("enterprise") || tier == QStringLiteral("ultra")) {
            tierRank = 5;
        } else if (tier == QStringLiteral("max")) {
            tierRank = 4;
        } else if (tier == QStringLiteral("team") || tier == QStringLiteral("business") || tier == QStringLiteral("pro")) {
            tierRank = 3;
        } else if (tier == QStringLiteral("plus") || tier == QStringLiteral("edu")) {
            tierRank = 2;
        } else if (tier == QStringLiteral("free")) {
            tierRank = 1;
        }

        const bool isCurrent = !currentActiveEmail.isEmpty() &&
                               snap.accountEmail.compare(currentActiveEmail, Qt::CaseInsensitive) == 0;

        RankedCandidate rc;
        rc.snap = snap;
        rc.effectiveBps = static_cast<long long>(std::lround(effectiveGemini * 10000.0));
        rc.weeklyBps = static_cast<long long>(std::lround(weeklyScore * 10000.0));
        rc.fiveHourBps = static_cast<long long>(std::lround(fiveHourScore * 10000.0));
        rc.tierRank = tierRank;
        rc.isCurrent = isCurrent;
        candidates.push_back(std::move(rc));
    }

    if (candidates.empty()) {
        return std::nullopt;
    }

    std::sort(candidates.begin(), candidates.end(), [](const RankedCandidate &a, const RankedCandidate &b) {
        if (a.effectiveBps != b.effectiveBps) {
            return a.effectiveBps > b.effectiveBps;
        }
        if (a.weeklyBps != b.weeklyBps) {
            return a.weeklyBps > b.weeklyBps;
        }
        if (a.fiveHourBps != b.fiveHourBps) {
            return a.fiveHourBps > b.fiveHourBps;
        }
        if (a.tierRank != b.tierRank) {
            return a.tierRank > b.tierRank;
        }
        if (a.isCurrent != b.isCurrent) {
            return !a.isCurrent;
        }
        if (a.snap.sortOrder != b.snap.sortOrder) {
            return a.snap.sortOrder < b.snap.sortOrder;
        }
        return a.snap.label.compare(b.snap.label, Qt::CaseInsensitive) < 0;
    });

    return candidates.front().snap;
}

QString IdeLauncher::codexSurfaceToSetting(CodexSurface surface)
{
    switch (surface) {
    case CodexSurface::Cli:
        return QStringLiteral("codex_cli");
    case CodexSurface::VsCode:
        return QStringLiteral("vscode");
    case CodexSurface::DesktopApp:
    default:
        return QStringLiteral("codex_app");
    }
}

CodexSurface IdeLauncher::codexSurfaceFromSetting(const QString &value, CodexSurface fallback)
{
    const QString norm = value.trimmed().toLower();
    if (norm == QStringLiteral("codex_app") || norm == QStringLiteral("app") || norm == QStringLiteral("chatgpt")) {
        return CodexSurface::DesktopApp;
    }
    if (norm == QStringLiteral("codex_cli") || norm == QStringLiteral("cli")) {
        return CodexSurface::Cli;
    }
    if (norm == QStringLiteral("vscode") || norm == QStringLiteral("vs_code") || norm == QStringLiteral("code")) {
        return CodexSurface::VsCode;
    }
    return fallback;
}

QString IdeLauncher::codexSurfaceDisplayName(CodexSurface surface)
{
    switch (surface) {
    case CodexSurface::Cli:
        return QStringLiteral("Codex CLI");
    case CodexSurface::VsCode:
        return QStringLiteral("VS Code");
    case CodexSurface::DesktopApp:
    default:
        return QStringLiteral("ChatGPT Codex");
    }
}

QString IdeLauncher::codexSurfaceShortName(CodexSurface surface)
{
    switch (surface) {
    case CodexSurface::Cli:
        return QStringLiteral("CLI");
    case CodexSurface::VsCode:
        return QStringLiteral("VS Code");
    case CodexSurface::DesktopApp:
    default:
        return QStringLiteral("Codex");
    }
}

#ifndef Q_OS_MACOS
QString IdeLauncher::findCodexDesktopExecutable()
{
#ifdef Q_OS_WIN
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    if (!localAppData.isEmpty()) {
        const QString aliasPath = QDir::toNativeSeparators(localAppData + QStringLiteral("/Microsoft/WindowsApps/chatgpt-desktop.exe"));
        if (QFile::exists(aliasPath)) {
            return aliasPath;
        }
    }
    const QString programFiles = qEnvironmentVariable("ProgramFiles");
    if (!programFiles.isEmpty()) {
        const QDir winApps(programFiles + QStringLiteral("/WindowsApps"));
        if (winApps.exists()) {
            const QStringList dirs = winApps.entryList(QStringList{QStringLiteral("OpenAI.Codex_*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
            for (const QString &dirName : dirs) {
                const QString exePath = QDir::toNativeSeparators(winApps.filePath(dirName + QStringLiteral("/app/ChatGPT.exe")));
                if (QFile::exists(exePath)) {
                    return exePath;
                }
            }
        }
    }
#endif
    return QStandardPaths::findExecutable(QStringLiteral("chatgpt-desktop"));
}
#endif

QString IdeLauncher::findCodexCliExecutable()
{
#ifdef Q_OS_WIN
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("codex.exe"));
#else
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("codex"));
#endif
    if (!onPath.isEmpty()) {
        return QDir::toNativeSeparators(onPath);
    }
#ifdef Q_OS_WIN
    const QString shim = QStandardPaths::findExecutable(QStringLiteral("codex.cmd"));
    if (!shim.isEmpty()) {
        const QDir npmBin(QFileInfo(shim).absolutePath());
        const bool isArm = QSysInfo::buildCpuArchitecture() == QStringLiteral("arm64");
        const QString target = isArm ? QStringLiteral("aarch64-pc-windows-msvc")
                                    : QStringLiteral("x86_64-pc-windows-msvc");
        const QString platformPackage = isArm ? QStringLiteral("codex-win32-arm64")
                                             : QStringLiteral("codex-win32-x64");
        const QString codexPackage = QStringLiteral("node_modules/@openai/codex/");
        for (const auto &package : {codexPackage + QStringLiteral("node_modules/@openai/") + platformPackage + QLatin1Char('/'),
                                    QStringLiteral("node_modules/@openai/") + platformPackage + QLatin1Char('/'),
                                    codexPackage}) {
            const QString exe = npmBin.filePath(package + QStringLiteral("vendor/") + target + QStringLiteral("/bin/codex.exe"));
            if (QFileInfo(exe).isExecutable()) {
                return QDir::toNativeSeparators(exe);
            }
        }
    }
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    if (!localAppData.isEmpty()) {
        const QDir binRoot(localAppData + QStringLiteral("/OpenAI/Codex/bin"));
        if (binRoot.exists()) {
            const QStringList dirs = binRoot.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QString &sub : dirs) {
                const QString exePath = QDir::toNativeSeparators(binRoot.filePath(sub + QStringLiteral("/codex.exe")));
                if (QFile::exists(exePath)) {
                    return exePath;
                }
            }
        }
    }
    return QString();
#else
    QStringList locations{QDir::home().filePath(QStringLiteral(".local/bin"))};
#ifdef Q_OS_MACOS
    locations << QStringLiteral("/opt/homebrew/bin") << QStringLiteral("/usr/local/bin");
#endif
    return QStandardPaths::findExecutable(QStringLiteral("codex"), locations);
#endif
}

std::optional<CodexSurface> IdeLauncher::installedCodexStartupSurface()
{
    if (!findCodexDesktopExecutable().isEmpty()) {
        return CodexSurface::DesktopApp;
    }
    if (!findCodexCliExecutable().isEmpty()) {
        return CodexSurface::Cli;
    }
    return std::nullopt;
}

void IdeLauncher::launchStartupAgents(const QuotaStore &store)
{
    QString enabled;
    if (store.get_setting(codexStartupKey, enabled) && enabled == QStringLiteral("1")) {
        if (const auto surface = installedCodexStartupSurface()) {
            openOrFocusCodexSurface(*surface);
        }
    }
    if (store.get_setting(claudeStartupKey, enabled) && enabled == QStringLiteral("1")) {
        launchAgentTerminal(findClaudeCliExecutable(), {});
    }
}

QString IdeLauncher::findClaudeCliExecutable()
{
#ifdef Q_OS_WIN
    const QString localBin = QDir::home().filePath(QStringLiteral(".local/bin"));
    for (const QString &name : {QStringLiteral("claude.exe"), QStringLiteral("claude.cmd")}) {
        const QString onPath = QStandardPaths::findExecutable(name);
        if (!onPath.isEmpty()) {
            return QDir::toNativeSeparators(onPath);
        }
    }
    const QString localExe = QStandardPaths::findExecutable(QStringLiteral("claude.exe"), {localBin});
    if (!localExe.isEmpty()) {
        return QDir::toNativeSeparators(localExe);
    }
    const QString appData = qEnvironmentVariable("APPDATA");
    if (!appData.isEmpty()) {
        const QString npmCmd = QStandardPaths::findExecutable(
            QStringLiteral("claude.cmd"), {appData + QStringLiteral("/npm")});
        if (!npmCmd.isEmpty()) {
            return QDir::toNativeSeparators(npmCmd);
        }
    }
    return QString();
#else
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("claude"));
    if (!onPath.isEmpty()) {
        return onPath;
    }
    QStringList locations{QDir::home().filePath(QStringLiteral(".local/bin"))};
#ifdef Q_OS_MACOS
    locations << QStringLiteral("/opt/homebrew/bin") << QStringLiteral("/usr/local/bin");
#endif
    return QStandardPaths::findExecutable(QStringLiteral("claude"), locations);
#endif
}

bool IdeLauncher::launchAgentTerminal(const QString &executable, const QStringList &arguments,
                                      const QString &homeVariable, const QString &homeDir)
{
    if (executable.isEmpty()) {
        return false;
    }
    QProcess process;
    if (!homeVariable.isEmpty()) {
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert(homeVariable, QDir::toNativeSeparators(homeDir));
        process.setProcessEnvironment(env);
    }
    process.setWorkingDirectory(QDir::homePath());
#ifdef Q_OS_WIN
    if (executable.endsWith(QStringLiteral(".cmd"), Qt::CaseInsensitive) ||
        executable.endsWith(QStringLiteral(".bat"), Qt::CaseInsensitive)) {
        QStringList cmdArgs;
        cmdArgs << QStringLiteral("/c") << executable << arguments;
        process.setProgram(QStringLiteral("cmd.exe"));
        process.setArguments(cmdArgs);
    } else {
        process.setProgram(executable);
        process.setArguments(arguments);
    }
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
        args->flags &= ~DETACHED_PROCESS;
        args->flags |= CREATE_NEW_CONSOLE;
        args->startupInfo->dwFlags &= ~STARTF_USESTDHANDLES;
    });
    return process.startDetached();
#elif defined(Q_OS_MACOS)
    process.setProgram(QStringLiteral("/usr/bin/osascript"));
    QStringList terminalArguments{
        QStringLiteral("-e"),
        QStringLiteral("on run argv\nset commandLine to \"cd \" & quoted form of (item 1 of argv) & \" && /usr/bin/env\"\nrepeat with arg in items 2 thru -1 of argv\nset commandLine to commandLine & \" \" & quoted form of (contents of arg)\nend repeat\ntell application \"Terminal\"\ndo script commandLine\nactivate\nend tell\nend run"),
        QStringLiteral("--"), QDir::homePath()
    };
    if (!homeVariable.isEmpty()) {
        terminalArguments.append(homeVariable + QLatin1Char('=') + homeDir);
    }
    terminalArguments.append(executable);
    process.setArguments(terminalArguments + arguments);
    return process.startDetached();
#else
    // Terminals backed by an existing process need the profile environment in the command.
    QStringList command{executable};
    if (!homeVariable.isEmpty()) {
        const QString envExecutable = QStandardPaths::findExecutable(QStringLiteral("env"));
        if (envExecutable.isEmpty()) {
            return false;
        }
        command.prepend(homeVariable + QLatin1Char('=') + homeDir);
        command.prepend(envExecutable);
    }
    command += arguments;
    struct Terminal {
        const char *name;
        const char *execFlag;
    };
    constexpr Terminal terminals[] = {
        {"xdg-terminal-exec", "--"}, {"x-terminal-emulator", "-e"}, {"gnome-terminal", "--"},
        {"ptyxis", "--"}, {"konsole", "-e"}, {"xfce4-terminal", "-x"}, {"mate-terminal", "-x"}, {"xterm", "-e"},
    };
    for (const auto &terminal : terminals) {
        const QString terminalExecutable = QStandardPaths::findExecutable(QString::fromLatin1(terminal.name));
        if (!terminalExecutable.isEmpty()) {
            process.setProgram(terminalExecutable);
            process.setArguments(QStringList{QString::fromLatin1(terminal.execFlag)} + command);
            if (process.startDetached()) {
                return true;
            }
        }
    }
    return false;
#endif
}

QVector<uint32_t> IdeLauncher::findRunningCodexDesktopPids()
{
    QVector<uint32_t> pids;
#ifdef Q_OS_WIN
    DWORD currentSession = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &currentSession)) {
        return pids;
    }
    const auto desktopPath = QDir::toNativeSeparators(QFileInfo(findCodexDesktopExecutable()).canonicalFilePath());
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) {
        return pids;
    }
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            const QString exeName = QString::fromWCharArray(pe.szExeFile).toLower();
            if (exeName != QStringLiteral("chatgpt.exe") && exeName != QStringLiteral("chatgpt-desktop.exe")) {
                continue;
            }
            DWORD session = 0;
            if (!ProcessIdToSessionId(pe.th32ProcessID, &session) || session != currentSession) {
                continue;
            }
            const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!process) {
                continue;
            }
            const bool matches = isCodexDesktopProcess(process, desktopPath);
            CloseHandle(process);
            if (matches) {
                pids.append(pe.th32ProcessID);
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
#endif
    return pids;
}

bool IdeLauncher::waitForCodexDesktopExit(const std::function<bool()> &isRunning, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    do {
        if (QThread::currentThread()->isInterruptionRequested()) {
            return false;
        }
        if (!isRunning()) {
            return true;
        }
        QThread::msleep(100);
    } while (timer.elapsed() < timeoutMs);
    return false;
}

#ifndef Q_OS_MACOS
std::optional<bool> IdeLauncher::closeCodexDesktop(QString &outError, bool force)
{
#ifdef Q_OS_WIN
    const auto running = findRunningCodexDesktopPids();
    if (running.isEmpty()) {
        return false;
    }
    const QSet<uint32_t> targets(running.cbegin(), running.cend());
    requestWindowClose(targets, false);
    const auto isRunning = [] { return !findRunningCodexDesktopPids().isEmpty(); };
    if (waitForCodexDesktopExit(isRunning, 7000)) {
        return true;
    }
    if (force && !QThread::currentThread()->isInterruptionRequested()) {
        const auto desktopPath = QDir::toNativeSeparators(QFileInfo(findCodexDesktopExecutable()).canonicalFilePath());
        for (const auto pid : findRunningCodexDesktopPids()) {
            const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
            if (process) {
                if (isCodexDesktopProcess(process, desktopPath)) {
                    TerminateProcess(process, 1);
                }
                CloseHandle(process);
            }
        }
        if (waitForCodexDesktopExit(isRunning, 3000)) {
            return true;
        }
        outError = QStringLiteral("Could not force quit Codex desktop. Your current sign-in was kept.");
        return std::nullopt;
    }
    outError = QStringLiteral("Codex desktop is still open. Quit it to switch accounts.");
    return std::nullopt;
#else
    Q_UNUSED(outError);
    Q_UNUSED(force);
    return false;
#endif
}
#endif

SwitchResult IdeLauncher::openOrFocusCodexSurface(CodexSurface surface,
                                                  uint32_t preferredPid,
                                                  const QString &codexHomeDir)
{
    if (surface == CodexSurface::VsCode) {
        return openOrFocusSurface(AntigravitySurface::VsCode, preferredPid);
    }

    if (surface == CodexSurface::Cli) {
        const QString cliExe = findCodexCliExecutable();
        if (cliExe.isEmpty()) {
            return {SwitchAction::Failed, QStringLiteral("Codex CLI executable was not found on this PC.")};
        }
        const QString home = codexHomeDir.isEmpty() ? DefaultPaths::defaultCodexHome() : codexHomeDir;
        if (launchAgentTerminal(cliExe, {QStringLiteral("-c"), QStringLiteral("cli_auth_credentials_store=\"file\"")},
                                QStringLiteral("CODEX_HOME"), home)) {
            return {SwitchAction::LaunchedNew, QString()};
        }
        return {SwitchAction::Failed, QStringLiteral("Failed to launch Codex CLI.")};
    }

    if (preferredPid > 0 && focusRunningWindowByPid(preferredPid)) {
        return {SwitchAction::FocusedExisting, QString()};
    }

#ifdef Q_OS_WIN
    const QVector<uint32_t> runningPids = findRunningCodexDesktopPids();
    if (!runningPids.isEmpty()) {
        QSet<uint32_t> pidSet;
        for (uint32_t pid : runningPids) {
            pidSet.insert(pid);
        }
        if (focusWindowForPidSet(pidSet)) {
            return {SwitchAction::FocusedExisting, QString()};
        }
    }
#endif

    const QString desktopExe = findCodexDesktopExecutable();
    if (!desktopExe.isEmpty()) {
#ifdef Q_OS_MACOS
        const auto bundleEnd = desktopExe.lastIndexOf(QStringLiteral("/Contents/MacOS/"));
        if (bundleEnd >= 0) {
            const auto bundle = desktopExe.left(bundleEnd);
            return QProcess::startDetached(QStringLiteral("/usr/bin/open"), {QStringLiteral("-a"), bundle})
                ? SwitchResult{SwitchAction::LaunchedNew, {}}
                : SwitchResult{SwitchAction::Failed, QStringLiteral("Could not open Codex.app.")};
        }
#endif
        if (QProcess::startDetached(desktopExe, {})) {
            return {SwitchAction::LaunchedNew, QString()};
        }
    }

#ifdef Q_OS_WIN
    if (QProcess::startDetached(QStringLiteral("explorer.exe"), QStringList{QStringLiteral("shell:AppsFolder\\OpenAI.Codex_2p2nqsd0c76g0!App")})) {
        return {SwitchAction::LaunchedNew, QString()};
    }
#endif

    return {SwitchAction::Failed, QStringLiteral("ChatGPT Codex desktop app was not found on this PC.")};
}

bool IdeLauncher::configureCodexLogin(QProcess &process, const QString &stagingCodexHome)
{
    const QString cliExe = findCodexCliExecutable();
    if (cliExe.isEmpty()) {
        return false;
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("CODEX_HOME"), QDir::toNativeSeparators(stagingCodexHome));
    process.setProcessEnvironment(env);
    process.setWorkingDirectory(QDir::homePath());
    process.setProgram(cliExe);
    process.setArguments({QStringLiteral("-c"), QStringLiteral("cli_auth_credentials_store=\"file\""),
                          QStringLiteral("login")});
    return true;
}
