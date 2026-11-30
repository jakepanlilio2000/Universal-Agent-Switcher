#include <QApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QIcon>
#include <memory>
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

    const QString serverName = QStringLiteral("GeminiQuotaTray_SingleInstance_Server");

    QLocalSocket socket;
    socket.connectToServer(serverName);
    if (socket.waitForConnected(500)) {
        socket.write("SHOW\n");
        socket.flush();
        socket.waitForBytesWritten(500);
        return 0;
    }

    QLocalServer::removeServer(serverName);
    auto localServer = std::make_unique<QLocalServer>(&app);
    localServer->setSocketOptions(QLocalServer::UserAccessOption);
    if (!localServer->listen(serverName)) {
        return 1;
    }

    auto store = std::make_shared<QuotaStore>();
    TrayMonitorWindow trayMonitor(store);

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
