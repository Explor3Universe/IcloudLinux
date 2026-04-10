#pragma once

#include <QObject>
#include <QString>

#include "config/config.h"

namespace LinuxICloud {

class SyncState;
class SyncEngine;
class PythonBridge;
class FuseMount;

class LinuxICloudService : public QObject
{
    Q_OBJECT
public:
    explicit LinuxICloudService(QObject *parent = nullptr);
    ~LinuxICloudService() override;

    bool initialize(const Config &config);
    void shutdown();

    SyncState *state() const { return m_state; }
    SyncEngine *engine() const { return m_engine; }
    PythonBridge *bridge() const { return m_bridge; }
    FuseMount *fuse() const { return m_fuse; }

signals:
    void initialized();
    void shutdownComplete();

private:
    Config m_config;
    SyncState *m_state = nullptr;
    PythonBridge *m_bridge = nullptr;
    SyncEngine *m_engine = nullptr;
    FuseMount *m_fuse = nullptr;
};

} // namespace LinuxICloud
