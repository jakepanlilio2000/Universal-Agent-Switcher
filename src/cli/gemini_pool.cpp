#include <QCoreApplication>
#include <QProcess>
#include <QTextStream>
#include "core/QuotaStore.hpp"
#include "core/IdeLauncher.hpp"
#include "collectors/gemini/CliTelemetryServer.hpp"

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("GeminiQuotaTray"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    const auto arguments = app.arguments();
    const bool isStatusRequest = arguments.contains(QStringLiteral("--status")) ||
                                arguments.contains(QStringLiteral("-s"));
    const int switchIndex = arguments.indexOf(QStringLiteral("--switch"));

    auto store = std::make_shared<QuotaStore>();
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

    if (switchIndex != -1) {
        const bool useApp = arguments.contains(QStringLiteral("--app"));
        const bool useIde = arguments.contains(QStringLiteral("--ide"));
        const bool useVsCode = arguments.contains(QStringLiteral("--vscode"));

        QString targetArg;
        for (int i = switchIndex + 1; i < arguments.size(); ++i) {
            const QString candidate = arguments[i].trimmed();
            if (!candidate.startsWith(QStringLiteral("--"))) {
                targetArg = candidate;
                break;
            }
        }

        AntigravitySurface surface = IdeLauncher::defaultPreferredSurface();
        if (useApp) {
            surface = AntigravitySurface::App;
            store->set_setting(QStringLiteral("preferred_surface"), IdeLauncher::surfaceToSetting(surface));
        } else if (useIde) {
            surface = AntigravitySurface::Ide;
            store->set_setting(QStringLiteral("preferred_surface"), IdeLauncher::surfaceToSetting(surface));
        } else if (useVsCode) {
            surface = AntigravitySurface::VsCode;
            store->set_setting(QStringLiteral("preferred_surface"), IdeLauncher::surfaceToSetting(surface));
        } else {
            QString savedSurface;
            if (store->get_setting(QStringLiteral("preferred_surface"), savedSurface)) {
                surface = IdeLauncher::surfaceFromSetting(savedSurface, surface);
            }
        }

        std::optional<ProfileSnapshot> target;
        if (targetArg.isEmpty() || targetArg.compare(QStringLiteral("best"), Qt::CaseInsensitive) == 0) {
            QString currentLiveEmail;
            for (const auto &snap : snapshots) {
                if (snap.syncState == QStringLiteral("active")) {
                    currentLiveEmail = snap.accountEmail;
                    break;
                }
            }
            target = IdeLauncher::selectBestIdeProfile(snapshots, currentLiveEmail);
            if (!target.has_value()) {
                QTextStream err(stderr);
                err << QStringLiteral("All profiles are currently on cooldown.\n");
                return 1;
            }
        } else {
            for (const auto &snap : snapshots) {
                if (snap.accountEmail.compare(targetArg, Qt::CaseInsensitive) == 0 ||
                    snap.label.compare(targetArg, Qt::CaseInsensitive) == 0) {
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
        err << QStringLiteral("All configured profiles have reached their daily limit or encountered a quota pause for today.\n");
        return 1;
    }

    qputenv("GEMINI_CLI_HOME", selected->geminiCliHome.toUtf8());
    qputenv("GEMINI_TELEMETRY_ENABLED", "true");
    qputenv("GEMINI_TELEMETRY_TARGET", "local");
    qputenv("GEMINI_TELEMETRY_OTLP_ENDPOINT", "http://127.0.0.1:4318");
    qputenv("GEMINI_TELEMETRY_OTLP_PROTOCOL", "http");
    qputenv("GEMINI_TELEMETRY_TRACES_ENABLED", "true");

    QStringList forwardedArgs;
    for (int i = 1; i < arguments.size(); ++i) {
        if (arguments[i] != QStringLiteral("--status") && arguments[i] != QStringLiteral("-s")) {
            forwardedArgs.append(arguments[i]);
        }
    }

    QProcess process;
    process.setProcessChannelMode(QProcess::ForwardedChannels);
    process.start(QStringLiteral("gemini"), forwardedArgs);

    if (!process.waitForStarted(3000)) {
        QTextStream err(stderr);
        err << QStringLiteral("Gemini command-line tool is not found in system path.\n");
        return 1;
    }

    process.waitForFinished(-1);
    return process.exitCode();
}
