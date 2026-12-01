#include <QApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QIcon>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <memory>
#include "core/IdeLauncher.hpp"
#include "core/QuotaStore.hpp"
#include "ui/dashboard/TrayMonitorWindow.hpp"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    app.setApplicationName(QStringLiteral("GeminiQuotaTray"));
    app.setApplicationDisplayName(QStringLiteral("Universal Agent Switcher"));
    app.setApplicationVersion(QStringLiteral(UNIVERSAL_AGENT_VERSION));
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/app_icon.png")));

    const QString legacyServerName = QStringLiteral("GeminiQuotaTray_SingleInstance_Server");
#ifdef Q_OS_UNIX
    const auto userId = QCryptographicHash::hash(QDir::homePath().toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    const QString serverName = QStringLiteral("uas-") + QString::fromLatin1(userId);
    const QString previousServerName = legacyServerName + QLatin1Char('_') + QString::fromLatin1(userId);
    const QStringList instanceNames{serverName, previousServerName, legacyServerName};
#else
    const QString serverName = legacyServerName;
    const QStringList instanceNames{serverName};
#endif

    const auto notifyExistingInstance = [&instanceNames]() {
        for (const auto &name : instanceNames) {
            QLocalSocket socket;
            socket.connectToServer(name);
            if (socket.waitForConnected(100)) {
                socket.write("SHOW\n");
                socket.flush();
                socket.waitForBytesWritten(100);
                return true;
            }
        }
        return false;
    };
    const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dataDir.isEmpty() || !QDir().mkpath(dataDir)) {
        qCritical("Could not create the Universal Agent Switcher data directory.");
        return 1;
    }
    QLockFile instanceLock(QDir(dataDir).filePath(QStringLiteral("instance.lock")));
    instanceLock.setStaleLockTime(0);
    if (!instanceLock.tryLock()) {
        for (int attempt = 0; attempt < 10; ++attempt) {
            if (notifyExistingInstance()) {
                return 0;
            }
            QThread::msleep(50);
        }
        qCritical("Could not contact the running Universal Agent Switcher instance.");
        return 1;
    }
    if (notifyExistingInstance()) {
        return 0;
    }

    QLocalServer::removeServer(serverName);
    auto localServer = std::make_unique<QLocalServer>(&app);
    localServer->setSocketOptions(QLocalServer::UserAccessOption);
    if (!localServer->listen(serverName)) {
        qCritical().noquote() << "Could not start the Universal Agent Switcher instance listener:" << localServer->errorString();
        return 1;
    }

    auto store = std::make_shared<QuotaStore>();
    if (!store->initialize()) {
        qCritical("Could not open the Universal Agent Switcher quota database.");
        return 1;
    }
    TrayMonitorWindow trayMonitor(store);
    QTimer::singleShot(0, &trayMonitor, [store]() { IdeLauncher::launchStartupAgents(*store); });

    QString startHidden;
    store->get_setting(QStringLiteral("widget_start_hidden"), startHidden);
    const bool startMinimized = app.arguments().contains(QStringLiteral("--minimized")) || startHidden == QStringLiteral("1");
    if (!startMinimized || !QSystemTrayIcon::isSystemTrayAvailable()) {
        trayMonitor.showWidget();
    }

    QObject::connect(localServer.get(), &QLocalServer::newConnection, &trayMonitor, [&localServer, &trayMonitor]() {
        while (auto *client = localServer->nextPendingConnection()) {
            trayMonitor.showWidget();
            client->disconnectFromServer();
            client->deleteLater();
        }
    });

    return app.exec();
}
