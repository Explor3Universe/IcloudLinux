#include "service/linuxicloudservice.h"
#include "models/syncstate.h"
#include "sync/syncengine.h"
#include "sync/pythonbridge.h"
#include "fuse/fusemount.h"

#include <QDir>
#include <QDebug>

namespace LinuxICloud {

LinuxICloudService::LinuxICloudService(QObject *parent)
    : QObject(parent)
{
}

LinuxICloudService::~LinuxICloudService()
{
    shutdown();
}

bool LinuxICloudService::initialize(const Config &config)
{
    m_config = config;

    // Ensure directories exist
    QDir().mkpath(config.cacheDir);
    QDir().mkpath(config.cookieDir);
    QDir().mkpath(config.mountPoint);

    // Create SQLite state
    QString dbPath = config.cacheDir + QStringLiteral("/state.sqlite3");
    m_state = new SyncState(dbPath, this);
    qInfo() << "SyncState initialized at" << dbPath;

    // Create Python bridge
    m_bridge = new PythonBridge(config.helperPath, config.username,
                                 config.password, config.cookieDir, this);
    m_bridge->start();

    // Create sync engine
    m_engine = new SyncEngine(m_state, m_bridge, this);
    m_engine->setWarmupMode(config.warmupMode);
    m_engine->start(config.uploadIntervalSeconds * 1000,
                    config.refreshIntervalSeconds * 1000);

    // Create FUSE mount
    m_fuse = new FuseMount(config.mountPoint, config.cacheDir, m_state, m_engine, this);
    if (!m_fuse->mount()) {
        qCritical() << "Failed to mount FUSE at" << config.mountPoint;
        return false;
    }

    qInfo() << "LinuxICloud service initialized, mounted at" << config.mountPoint;
    emit initialized();
    return true;
}

void LinuxICloudService::shutdown()
{
    qInfo() << "LinuxICloud service shutting down";

    if (m_fuse) {
        m_fuse->unmount();
    }
    if (m_engine) {
        m_engine->stop();
    }
    if (m_bridge) {
        m_bridge->stop();
    }

    emit shutdownComplete();
}

} // namespace LinuxICloud
