#pragma once

#include <QObject>
#include <QTimer>
#include <QMutex>
#include <QSet>
#include <QThreadPool>
#include <QJsonArray>
#include <QHash>
#include <deque>

#include "models/drivenode.h"

namespace LinuxICloud {

class SyncState;
class PythonBridge;

struct RecentChange {
    QString path;
    QString action;
    QString time;
};

class SyncEngine : public QObject
{
    Q_OBJECT
public:
    explicit SyncEngine(SyncState *state, PythonBridge *bridge, QObject *parent = nullptr);

    void start(int uploadIntervalMs, int refreshIntervalMs);
    void stop();

    // Status
    QString status() const;
    QString currentOperation() const;
    QString lastError() const;
    QString lastSyncTime() const;
    int hydrationTotal() const;
    int hydrationCompleted() const;
    QVector<RecentChange> recentChanges() const;

    // Control
    void setWarmupMode(const QString &mode);

public slots:
    void forceSync();

public:
    QString warmupMode() const;

    // Server-reported account storage (Apple's totals — Drive + Photos + …)
    qint64 serverStorageUsed() const;
    qint64 serverStorageTotal() const;
    void refreshServerStorage();

    // Trash & devices — periodically refreshed snapshots, exposed via D-Bus
    QVector<DriveNode> trashItems() const;
    void refreshTrash();
    void recoverFromTrash(const QString &drivewsid, std::function<void(bool, QString)> cb);
    void deleteForeverFromTrash(const QString &drivewsid, std::function<void(bool, QString)> cb);
    void emptyTrashItems(std::function<void(bool, QString)> cb);

    QJsonArray pairedDevices() const;
    void refreshDevices();

    // Called from FUSE thread — both go through QueuedConnection so the
    // actual work happens on the Qt main thread. NEVER touch bridge state
    // synchronously from these.
    void notifyDirty(const QString &path);
    void requestHydration(const QString &path);

private slots:
    void doRequestHydration(const QString &path);
public:

signals:
    void statusChanged();
    void syncError(const QString &error);

private slots:
    void onUploadTick();
    void onRefreshTick();

private:
    void setStatus(const QString &s);
    void setCurrentOp(const QString &op);
    void setLastError(const QString &err);
    void recordChange(const QString &path, const QString &action);
    void doRefresh();
    void doUpload();
    void refreshFolder(const QString &drivewsid, const QString &parentPath,
                       int depth, std::function<void()> done);
    void uploadDirtyEntry(const DriveNode &entry);
    void ensureParentRemote(const QString &parentPath, std::function<void(QString)> cb);

    SyncState *m_state;
    PythonBridge *m_bridge;
    QString m_cacheRoot;
    QSet<QString> m_inflightHydrations;
    QSet<QString> m_inflightUploads;
    QMutex m_inflightMutex;

    // Per-path failure backoff: exponential, capped, persists across ticks
    struct BackoffEntry { int failures; qint64 nextAttemptEpoch; };
    QHash<QString, BackoffEntry> m_backoff;
    mutable QMutex m_backoffMutex;
    bool isBackedOff(const QString &path) const;
    void noteFailure(const QString &path);
    void noteSuccess(const QString &path);

    QTimer *m_uploadTimer = nullptr;
    QTimer *m_refreshTimer = nullptr;

    mutable QMutex m_statusMutex;
    QString m_status = QStringLiteral("initializing");
    QString m_currentOp;
    QString m_lastError;
    QString m_lastSyncTime;
    bool m_refreshInProgress = false;
    bool m_refreshPending = false;  // someone asked while a refresh was running
    QString m_warmupMode = QStringLiteral("background");
    int m_hydrationTotal = 0;
    int m_hydrationCompleted = 0;
    qint64 m_serverStorageUsed = -1;
    qint64 m_serverStorageTotal = -1;
    QVector<DriveNode> m_trashItems;
    QJsonArray m_pairedDevices;
    std::deque<RecentChange> m_recentChanges;
};

} // namespace LinuxICloud
