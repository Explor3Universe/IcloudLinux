#include <QCoreApplication>
#include <QDBusConnection>
#include <QCommandLineParser>
#include <QDebug>
#include <QDir>

#include <csignal>

#include "config/config.h"
#include "service/linuxicloudservice.h"
#include "dbus/linuxiclouddbusadaptor.h"

static LinuxICloud::LinuxICloudService *g_service = nullptr;

static void signalHandler(int sig)
{
    qInfo() << "Received signal" << sig << ", shutting down";
    if (g_service) {
        g_service->shutdown();
    }
    QCoreApplication::quit();
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("linuxicloud-daemon"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("LinuxICloud — iCloud Drive daemon"));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption configOpt(
        {QStringLiteral("c"), QStringLiteral("config")},
        QStringLiteral("Path to config file"),
        QStringLiteral("path"),
        QDir::homePath() + QStringLiteral("/.config/icloud-linux/config.json"));
    parser.addOption(configOpt);

    QCommandLineOption debugOpt(
        {QStringLiteral("d"), QStringLiteral("debug")},
        QStringLiteral("Enable debug logging"));
    parser.addOption(debugOpt);

    parser.process(app);

    // Load config
    auto config = LinuxICloud::Config::load(parser.value(configOpt));

    // Create service
    auto service = new LinuxICloud::LinuxICloudService(&app);
    g_service = service;

    // Register D-Bus FIRST — so plasmoid can reach us even without credentials
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.registerService(QStringLiteral("me.linuxicloud"))) {
        qCritical() << "Failed to register D-Bus service me.linuxicloud";
        return 1;
    }

    // Initialize service FIRST if credentials exist, so the D-Bus adaptor
    // can see real state/engine/fuse pointers (not the null placeholders we
    // had before). If no credentials, we still register the adaptor so the
    // plasmoid can call AuthStart / SaveConfig in standby mode.
    if (!config.username.isEmpty() && !config.password.isEmpty()) {
        if (!service->initialize(config)) {
            qWarning() << "Service initialization failed — running in standby mode";
        }
    } else {
        qInfo() << "No credentials configured — running in standby mode (setup via plasmoid)";
    }

    // Create D-Bus adaptor AFTER initialize — reads the live pointers.
    // When running in standby mode (no credentials), the pointers stay null
    // and the adaptor's getters fall back to "standby" safely.
    new LinuxICloud::LinuxICloudDBusAdaptor(
        service->state(), service->engine(), service->fuse(),
        config.username, config.refreshIntervalSeconds,
        config.uploadIntervalSeconds, service);

    bus.registerObject(QStringLiteral("/me/linuxicloud"), service);

    qInfo() << "LinuxICloud daemon D-Bus registered on me.linuxicloud";

    // Signal handling
    std::signal(SIGTERM, signalHandler);
    std::signal(SIGINT, signalHandler);

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [service]() {
        service->shutdown();
    });

    return app.exec();
}
