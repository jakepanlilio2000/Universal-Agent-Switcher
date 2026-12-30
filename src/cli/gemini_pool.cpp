#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTextStream>
#include "core/QuotaStore.hpp"
#include "core/IdeLauncher.hpp"
#include "collectors/gemini/CliTelemetryServer.hpp"

namespace {

QString geminiRuntimeHome(const QString &configuredPath)
{
    const QDir configured(configuredPath);
    const QDir nested(configured.filePath(QStringLiteral(".gemini")));
    if (configured.dirName() == QStringLiteral(".gemini") &&
        (configured.exists(QStringLiteral("oauth_creds.json")) ||
         (!nested.exists(QStringLiteral("oauth_creds.json")) && !nested.exists(QStringLiteral("settings.json"))))) {
        return QFileInfo(configured.absolutePath()).absolutePath();
    }
    return configured.absolutePath();
}

QString geminiExecutable(QStringList &arguments)
{
#ifdef Q_OS_WIN
    const auto native = QStandardPaths::findExecutable(QStringLiteral("gemini.exe"));
    if (!native.isEmpty()) {
        return native;
    }
    const auto shim = QStandardPaths::findExecutable(QStringLiteral("gemini.cmd"));
    if (shim.isEmpty()) {
        return {};
    }
    const QDir npmBin(QFileInfo(shim).absolutePath());
    const QDir package(npmBin.filePath(QStringLiteral("node_modules/@google/gemini-cli")));
    QFile manifest(package.filePath(QStringLiteral("package.json")));
    if (!manifest.open(QIODevice::ReadOnly) || manifest.size() > 65536) {
        return {};
    }
    const auto bin = QJsonDocument::fromJson(manifest.readAll()).object().value(QStringLiteral("bin"));
    const QString entry = bin.isString() ? bin.toString() : bin.toObject().value(QStringLiteral("gemini")).toString();
    const QFileInfo scriptInfo(package.filePath(entry));
    const auto script = scriptInfo.canonicalFilePath();
    if (entry.isEmpty() || !scriptInfo.isFile() ||
        !script.startsWith(package.canonicalPath() + QLatin1Char('/'), Qt::CaseInsensitive)) {
        return {};
    }
    arguments.prepend(script);
    const QFileInfo bundledNode(npmBin.filePath(QStringLiteral("node.exe")));
    if (bundledNode.isFile() && bundledNode.isExecutable()) {
        return bundledNode.absoluteFilePath();
    }
    return QStandardPaths::findExecutable(QStringLiteral("node.exe"));
#else
    Q_UNUSED(arguments);
    return QStandardPaths::findExecutable(QStringLiteral("gemini"));
#endif
}

}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("GeminiQuotaTray"));
    QCoreApplication::setApplicationVersion(QStringLiteral(UNIVERSAL_AGENT_VERSION));

    const auto arguments = app.arguments();
    const auto command = arguments.value(1);
    if (command == QStringLiteral("--version") || command == QStringLiteral("-v")) {
        QTextStream(stdout) << "gemini-pool " << UNIVERSAL_AGENT_VERSION << "\n";
        return 0;
    }
    if (command == QStringLiteral("--help") || command == QStringLiteral("-h")) {
        QTextStream(stdout)
            << "Usage: gemini-pool [--status|-s] [--switch [email|label|best] [--app|--ide|--vscode]] [--version|-v] [-- <gemini-args...>]\n";
        return 0;
    }
    const bool isStatusRequest = command == QStringLiteral("--status") || command == QStringLiteral("-s");

    auto store = std::make_shared<QuotaStore>();
    if (!store->initialize()) {
        QTextStream(stderr) << "Could not open the quota database.\n";
        return 1;
    }
    const auto snapshots = store->load_snapshots();

    if (isStatusRequest) {
        const int64_t nextReset = QuotaStore::next_midnight_pacific();
        QTextStream out(stdout);
        out << ProfileSelector::formatStatusTable(snapshots, nextReset) << "\n";
        return 0;
    }

    if (snapshots.empty()) {
        QTextStream err(stderr);
        err << QStringLiteral("No profiles configured. Add accounts using the preferences dialog.\n");
        return 1;
    }

    if (command == QStringLiteral("--switch")) {
        const bool useApp = arguments.contains(QStringLiteral("--app"));
        const bool useIde = arguments.contains(QStringLiteral("--ide"));
        const bool useVsCode = arguments.contains(QStringLiteral("--vscode"));

        QString targetArg;
        for (int i = 2; i < arguments.size(); ++i) {
            const QString candidate = arguments[i].trimmed();
            if (!candidate.startsWith(QStringLiteral("--"))) {
                targetArg = candidate;
                break;
            }
        }

        AntigravitySurface surface = IdeLauncher::defaultPreferredSurface();
        if (useApp) {
            surface = AntigravitySurface::App;
        } else if (useIde) {
            surface = AntigravitySurface::Ide;
        } else if (useVsCode) {
            surface = AntigravitySurface::VsCode;
        } else {
            QString savedSurface;
            if (store->get_setting(QStringLiteral("preferred_surface"), savedSurface)) {
                const AntigravitySurface parsed = IdeLauncher::surfaceFromSetting(savedSurface, surface);
                if (!IdeLauncher::findExecutableForSurface(parsed).isEmpty()) {
                    surface = parsed;
                }
            }
        }

        std::optional<ProfileSnapshot> target;
        if (targetArg.isEmpty() || targetArg.compare(QStringLiteral("best"), Qt::CaseInsensitive) == 0) {
            QString currentLiveEmail;
            for (const auto &snap : snapshots) {
                if (snap.isGemini() && snap.syncState == QStringLiteral("active")) {
                    currentLiveEmail = snap.accountEmail;
                    break;
                }
            }
            target = IdeLauncher::selectBestIdeProfile(snapshots, currentLiveEmail, QStringLiteral("gemini"));
            if (!target.has_value()) {
                QTextStream err(stderr);
                err << QStringLiteral("No Gemini profile is available to switch to.\n");
                return 1;
            }
        } else {
            for (const auto &snap : snapshots) {
                if (snap.isGemini() && (snap.accountEmail.compare(targetArg, Qt::CaseInsensitive) == 0 ||
                    snap.label.compare(targetArg, Qt::CaseInsensitive) == 0)) {
                    target = snap;
                    break;
                }
            }
            if (!target.has_value()) {
                QTextStream err(stderr);
                err << QStringLiteral("Profile not found: %1\n").arg(targetArg);
                return 1;
            }
        }

        const SwitchResult res = IdeLauncher::openOrFocusSurface(surface);
        const QString surfName = IdeLauncher::surfaceDisplayName(surface);
        if (res.action == SwitchAction::Failed) {
            QTextStream err(stderr);
            err << (res.errorMessage.isEmpty()
                    ? QStringLiteral("Failed to open %1.").arg(surfName)
                    : res.errorMessage)
                << "\n";
            return 1;
        }

        const QString displayLabel = target->label.trimmed().isEmpty()
            ? target->accountEmail
            : target->label.trimmed();
        if ((useApp || useIde || useVsCode) &&
            !store->set_setting(QStringLiteral("preferred_surface"), IdeLauncher::surfaceToSetting(surface))) {
            QTextStream(stderr) << "Could not save the preferred Gemini app.\n";
        }
        QTextStream out(stdout);
        if (res.action == SwitchAction::FocusedExisting) {
            out << QStringLiteral("Focused %1. Sign in as %2 (%3) in its account menu.\n")
                       .arg(surfName, displayLabel, target->accountEmail);
        } else {
            out << QStringLiteral("Opened %1. Sign in as %2 (%3) in its account menu.\n")
                       .arg(surfName, displayLabel, target->accountEmail);
        }
        return 0;
    }

    const auto selected = ProfileSelector::selectOptimalProfile(snapshots);
    if (!selected.has_value()) {
        QTextStream err(stderr);
        err << QStringLiteral("No Gemini CLI profile with a configured home folder and available quota was found.\n");
        return 1;
    }

    qputenv("GEMINI_CLI_HOME", geminiRuntimeHome(selected->geminiCliHome).toUtf8());
    qputenv("GEMINI_TELEMETRY_ENABLED", "true");
    qputenv("GEMINI_TELEMETRY_TARGET", "local");
    qputenv("GEMINI_TELEMETRY_OTLP_ENDPOINT", "http://127.0.0.1:4318");
    qputenv("GEMINI_TELEMETRY_OTLP_PROTOCOL", "http");
    qputenv("GEMINI_TELEMETRY_LOG_PROMPTS", "false");
    qputenv("GEMINI_TELEMETRY_OTLP_HEADERS", QByteArray("x-uas-profile=") +
            selected->accountEmail.toUtf8().toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));

    auto forwardedArgs = arguments.mid(command == QStringLiteral("--") ? 2 : 1);
    const auto executable = geminiExecutable(forwardedArgs);
    if (executable.isEmpty()) {
        QTextStream(stderr) << "Could not locate Gemini CLI and its runtime on PATH.\n";
        return 1;
    }

    QProcess process;
    process.setProcessChannelMode(QProcess::ForwardedChannels);
    process.setInputChannelMode(QProcess::ForwardedInputChannel);
    process.start(executable, forwardedArgs);

    if (!process.waitForStarted(3000)) {
        QTextStream err(stderr);
        err << QStringLiteral("Gemini command-line tool is not found in system path.\n");
        return 1;
    }

    if (process.state() != QProcess::NotRunning && !process.waitForFinished(-1)) {
        return 1;
    }
    return process.exitStatus() == QProcess::NormalExit ? process.exitCode() : 1;
}
