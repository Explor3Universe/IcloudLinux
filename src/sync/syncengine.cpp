#include "sync/syncengine.h"
#include "models/syncstate.h"
#include "sync/pythonbridge.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QPair>
#include <memory>

namespace LinuxICloud {

SyncEngine::SyncEngine(SyncState *state, PythonBridge *bridge, QObject *parent)
    : QObject(parent)
    , m_state(state)
    , m_bridge(bridge)
    , m_cacheRoot(QDir::homePath() + QStringLiteral("/.cache/icloud-linux/mirror"))
{
}

void SyncEngine::start(int uploadIntervalMs, int refreshIntervalMs)
{
    m_uploadTimer = new QTimer(this);
    m_uploadTimer->setInterval(uploadIntervalMs);
    connect(m_uploadTimer, &QTimer::timeout, this, &SyncEngine::onUploadTick);
    m_uploadTimer->start();

    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(refreshIntervalMs);
    connect(m_refreshTimer, &QTimer::timeout, this, &SyncEngine::onRefreshTick);
    m_refreshTimer->start();

    setStatus(QStringLiteral("idle"));

    // Kick off the first refresh as soon as the bridge finishes authenticating
    // (persisted-cookie fast path).  If the bridge is already authenticated by
    // the time we get here, fire immediately; otherwise wait for the signal.
    auto kickoff = [this]() {
        onRefreshTick();
        refreshServerStorage();
        refreshTrash();
        refreshDevices();
    };

    if (m_bridge && m_bridge->isAuthenticated()) {
        QTimer::singleShot(500, this, kickoff);
    } else if (m_bridge) {
        connect(m_bridge, &PythonBridge::authenticated, this,
                [this, kickoff]() {
                    qInfo() << "SyncEngine: bridge authenticated, triggering initial refresh";
                    kickoff();
                },
                Qt::QueuedConnection);
        // Fallback: try after 5s even if the signal was missed.
        QTimer::singleShot(5000, this, [this, kickoff]() {
            if (m_bridge && m_bridge->isAuthenticated())
                kickoff();
        });
    }
}

void SyncEngine::stop()
{
    if (m_uploadTimer) m_uploadTimer->stop();
    if (m_refreshTimer) m_refreshTimer->stop();
}

QString SyncEngine::status() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_status;
}

QString SyncEngine::currentOperation() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_currentOp;
}

QString SyncEngine::lastError() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_lastError;
}

QString SyncEngine::lastSyncTime() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_lastSyncTime;
}

int SyncEngine::hydrationTotal() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_hydrationTotal;
}

int SyncEngine::hydrationCompleted() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_hydrationCompleted;
}

QVector<RecentChange> SyncEngine::recentChanges() const
{
    QMutexLocker lock(&m_statusMutex);
    return QVector<RecentChange>(m_recentChanges.begin(), m_recentChanges.end());
}

void SyncEngine::forceSync()
{
    qInfo() << "Force sync requested";
    onUploadTick();
    onRefreshTick();
    refreshServerStorage();
}

qint64 SyncEngine::serverStorageUsed() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_serverStorageUsed;
}

qint64 SyncEngine::serverStorageTotal() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_serverStorageTotal;
}

// ── Backoff: exponential per-path skip after upload/delete failures ──

bool SyncEngine::isBackedOff(const QString &path) const
{
    QMutexLocker lock(&m_backoffMutex);
    auto it = m_backoff.find(path);
    if (it == m_backoff.end()) return false;
    return QDateTime::currentSecsSinceEpoch() < it->nextAttemptEpoch;
}

void SyncEngine::noteFailure(const QString &path)
{
    QMutexLocker lock(&m_backoffMutex);
    auto &b = m_backoff[path];
    b.failures = qMin(b.failures + 1, 10);
    // 30s, 60s, 120s, 240s, 480s, … cap 30 min
    qint64 delaySec = qMin((qint64)1800, (qint64)30 << qMin(b.failures - 1, 6));
    b.nextAttemptEpoch = QDateTime::currentSecsSinceEpoch() + delaySec;
    qWarning() << "[SyncEngine.backoff]" << path << "failures=" << b.failures
               << "next attempt in" << delaySec << "s";
}

void SyncEngine::noteSuccess(const QString &path)
{
    QMutexLocker lock(&m_backoffMutex);
    m_backoff.remove(path);
}

QVector<DriveNode> SyncEngine::trashItems() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_trashItems;
}

void SyncEngine::refreshTrash()
{
    if (!m_bridge || !m_bridge->isAuthenticated())
        return;
    m_bridge->listTrash([this](QVector<DriveNode> items) {
        {
            QMutexLocker lock(&m_statusMutex);
            m_trashItems = items;
        }
        qInfo() << "[SyncEngine] trash refreshed:" << items.size() << "items";
        emit statusChanged();
    });
}

void SyncEngine::recoverFromTrash(const QString &drivewsid,
                                   std::function<void(bool, QString)> cb)
{
    if (!m_bridge) { cb(false, QStringLiteral("no_bridge")); return; }
    // Look up the etag from the cached trash snapshot — pyicloud needs it.
    QString etag;
    {
        QMutexLocker lock(&m_statusMutex);
        for (const auto &n : m_trashItems)
            if (n.remoteDrivewsid == drivewsid) { etag = n.remoteEtag; break; }
    }
    m_bridge->recoverNode(drivewsid, [this, cb](bool ok, const QString &err) {
        if (ok) {
            refreshTrash();
            // Re-discover the restored node on the next refresh tick
            QTimer::singleShot(0, this, &SyncEngine::onRefreshTick);
        }
        cb(ok, err);
    }, etag);
}

void SyncEngine::deleteForeverFromTrash(const QString &drivewsid,
                                         std::function<void(bool, QString)> cb)
{
    if (!m_bridge) { cb(false, QStringLiteral("no_bridge")); return; }
    QString etag;
    {
        QMutexLocker lock(&m_statusMutex);
        for (const auto &n : m_trashItems)
            if (n.remoteDrivewsid == drivewsid) { etag = n.remoteEtag; break; }
    }
    m_bridge->deleteForever(drivewsid, [this, cb](bool ok, const QString &err) {
        if (ok) refreshTrash();
        cb(ok, err);
    }, etag);
}

void SyncEngine::emptyTrashItems(std::function<void(bool, QString)> cb)
{
    if (!m_bridge) { cb(false, QStringLiteral("no_bridge")); return; }
    m_bridge->emptyTrash([this, cb](bool ok, const QString &err) {
        if (ok) refreshTrash();
        cb(ok, err);
    });
}

QJsonArray SyncEngine::pairedDevices() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_pairedDevices;
}

void SyncEngine::refreshDevices()
{
    if (!m_bridge || !m_bridge->isAuthenticated())
        return;
    m_bridge->accountDevices([this](const QJsonArray &items, bool ok, const QString &err) {
        if (!ok) {
            qWarning() << "[SyncEngine] account_devices failed:" << err;
            return;
        }
        {
            QMutexLocker lock(&m_statusMutex);
            m_pairedDevices = items;
        }
        qInfo() << "[SyncEngine] paired devices refreshed:" << items.size();
        emit statusChanged();
    });
}

void SyncEngine::refreshServerStorage()
{
    if (!m_bridge || !m_bridge->isAuthenticated())
        return;
    m_bridge->accountStorage([this](qint64 used, qint64 total, bool ok, const QString &err) {
        if (!ok) {
            qWarning() << "[SyncEngine] account_storage failed:" << err;
            return;
        }
        {
            QMutexLocker lock(&m_statusMutex);
            m_serverStorageUsed = used;
            m_serverStorageTotal = total;
        }
        qInfo() << "[SyncEngine] server storage:" << used << "/" << total
                << "(" << (total > 0 ? (used * 100 / total) : 0) << "% )";
        emit statusChanged();
    });
}

void SyncEngine::setWarmupMode(const QString &mode)
{
    QMutexLocker lock(&m_statusMutex);
    m_warmupMode = mode;
}

QString SyncEngine::warmupMode() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_warmupMode;
}

void SyncEngine::notifyDirty(const QString &path)
{
    // Thread-safe: SyncState methods are mutex-protected
    m_state->markDirty(path);
}

void SyncEngine::requestHydration(const QString &path)
{
    // Called from the FUSE worker thread. Punt to the main thread to avoid
    // touching PythonBridge::m_callbacks (a QHash) cross-thread.
    QMetaObject::invokeMethod(this, "doRequestHydration", Qt::QueuedConnection,
                              Q_ARG(QString, path));
}

void SyncEngine::doRequestHydration(const QString &path)
{
    if (!m_bridge || !m_bridge->isAuthenticated())
        return;
    // Recompute hydration progress from authoritative SQL counts so the
    // indexing card on the plasmoid actually moves. This runs every time a
    // hydration is requested — cheap (one COUNT each) and always fresh.
    {
        QMutexLocker lock(&m_statusMutex);
        int pendingDl = m_state->countPendingDownload();
        int totalFiles = m_state->countFiles();
        m_hydrationTotal = totalFiles;
        m_hydrationCompleted = qMax(0, totalFiles - pendingDl);
    }
    emit statusChanged();
    auto entry = m_state->getEntry(path);
    if (!entry || !entry->isFile() || entry->hydrated)
        return;
    if (entry->remoteDrivewsid.isEmpty()) {
        qWarning() << "[SyncEngine.hydrate] no remote id for" << path;
        return;
    }

    {
        QMutexLocker lock(&m_inflightMutex);
        if (m_inflightHydrations.contains(path))
            return;
        m_inflightHydrations.insert(path);
    }

    QString local = m_cacheRoot + path;
    qInfo() << "[SyncEngine.hydrate] downloading" << path << "->" << local
            << "(" << entry->size << "bytes)";
    setCurrentOp(QStringLiteral("Downloading ") + QFileInfo(path).fileName());

    m_bridge->downloadFile(entry->remoteDrivewsid, entry->remoteDocwsid, local,
        [this, path](bool ok, const QString &err) {
            {
                QMutexLocker lock(&m_inflightMutex);
                m_inflightHydrations.remove(path);
            }
            if (ok) {
                qInfo() << "[SyncEngine.hydrate] SUCCESS:" << path;
                m_state->markHydrated(path);
                recordChange(path, QStringLiteral("download"));
                // Bump completed counter for the indexing card.
                {
                    QMutexLocker lock(&m_statusMutex);
                    int pendingDl = m_state->countPendingDownload();
                    int totalFiles = m_state->countFiles();
                    m_hydrationTotal = totalFiles;
                    m_hydrationCompleted = qMax(0, totalFiles - pendingDl);
                }
                emit statusChanged();
            } else {
                qCritical() << "[SyncEngine.hydrate] FAILED:" << path << err;
                setLastError(QStringLiteral("Download failed: ") + QFileInfo(path).fileName()
                             + QStringLiteral(" — ") + err);
            }
            setCurrentOp({});
        });
}

void SyncEngine::setStatus(const QString &s)
{
    QMutexLocker lock(&m_statusMutex);
    if (m_status != s) {
        m_status = s;
        lock.unlock();
        emit statusChanged();
    }
}

void SyncEngine::setCurrentOp(const QString &op)
{
    QMutexLocker lock(&m_statusMutex);
    m_currentOp = op;
}

void SyncEngine::setLastError(const QString &err)
{
    {
        QMutexLocker lock(&m_statusMutex);
        m_lastError = err;
        if (!err.isEmpty()) {
            m_status = QStringLiteral("error");
        } else if (m_status == QStringLiteral("error")) {
            // Clearing the error → also clear the error status so the UI
            // banner goes away. Status will be re-set by the next tick.
            m_status = QStringLiteral("idle");
        }
    }
    emit statusChanged();
}

void SyncEngine::recordChange(const QString &path, const QString &action)
{
    QMutexLocker lock(&m_statusMutex);
    RecentChange rc;
    rc.path = QFileInfo(path).fileName();
    rc.action = action;
    rc.time = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    m_recentChanges.push_front(rc);
    while (m_recentChanges.size() > 10)
        m_recentChanges.pop_back();
}

void SyncEngine::ensureParentRemote(const QString &parentPath, std::function<void(QString)> cb)
{
    if (parentPath == QStringLiteral("/")) {
        cb(QStringLiteral("FOLDER::com.apple.CloudDocs::root"));
        return;
    }
    auto parent = m_state->getEntry(parentPath);
    if (parent && !parent->remoteDrivewsid.isEmpty()) {
        cb(parent->remoteDrivewsid);
        return;
    }
    // Recurse: ensure grandparent first, then mkdir this folder remotely.
    QString gp = QFileInfo(parentPath).path();
    if (gp.isEmpty()) gp = QStringLiteral("/");
    QString name = QFileInfo(parentPath).fileName();

    ensureParentRemote(gp, [this, parentPath, name, cb, gp](QString gpRemote) {
        if (gpRemote.isEmpty()) {
            cb({});
            return;
        }
        // Refresh grandparent first to see if folder already exists remotely.
        m_bridge->listChildren(gpRemote,
            [this, parentPath, name, gpRemote, cb](QVector<DriveNode> children) {
                for (auto &c : children) {
                    if (c.path == parentPath && c.isFolder()) {
                        auto ex = m_state->getEntry(c.path);
                        if (!ex) {
                            c.hydrated = true;
                            c.syncedPath = c.path;
                            m_state->upsertEntry(c);
                        } else if (ex->remoteDrivewsid.isEmpty()) {
                            ex->remoteDrivewsid = c.remoteDrivewsid;
                            ex->remoteDocwsid = c.remoteDocwsid;
                            m_state->upsertEntry(*ex);
                        }
                        cb(c.remoteDrivewsid);
                        return;
                    }
                }
                // Not found — create it remotely.
                qInfo() << "[SyncEngine] mkdir remote for" << parentPath << "in" << gpRemote;
                m_bridge->mkdirRemote(gpRemote, name,
                    [this, parentPath, gpRemote, cb](bool ok, const QString &err) {
                        if (!ok) {
                            qCritical() << "[SyncEngine] mkdir failed for" << parentPath << err;
                            cb({});
                            return;
                        }
                        // Re-list grandparent to discover the new folder's drivewsid.
                        m_bridge->listChildren(gpRemote,
                            [this, parentPath, cb](QVector<DriveNode> after) {
                                for (auto &c : after) {
                                    if (c.path == parentPath && c.isFolder()) {
                                        c.hydrated = true;
                                        c.syncedPath = c.path;
                                        m_state->upsertEntry(c);
                                        cb(c.remoteDrivewsid);
                                        return;
                                    }
                                }
                                cb({});
                            }, QFileInfo(parentPath).path().isEmpty() ? QStringLiteral("/") : QFileInfo(parentPath).path());
                    });
            }, gp);
    });
}

void SyncEngine::uploadDirtyEntry(const DriveNode &entry)
{
    {
        QMutexLocker lock(&m_inflightMutex);
        if (m_inflightUploads.contains(entry.path))
            return;
        m_inflightUploads.insert(entry.path);
    }

    auto release = [this](const QString &p) {
        QMutexLocker lock(&m_inflightMutex);
        m_inflightUploads.remove(p);
    };

    if (entry.tombstone) {
        if (entry.remoteDrivewsid.isEmpty()) {
            // Never made it to iCloud — just forget it locally.
            m_state->removeSubtree(entry.path);
            release(entry.path);
            return;
        }
        qInfo() << "[SyncEngine.upload] DELETE remote for" << entry.path
                << "(etag=" << entry.remoteEtag << ")";
        setCurrentOp(QStringLiteral("Deleting ") + QFileInfo(entry.path).fileName());
        m_bridge->deleteNode(entry.remoteDrivewsid,
            [this, path = entry.path, release](bool ok, const QString &err) {
                if (ok) {
                    qInfo() << "[SyncEngine.upload] DELETE success:" << path;
                    m_state->removeSubtree(path);
                    recordChange(path, QStringLiteral("delete"));
                    noteSuccess(path);
                } else {
                    // If the remote item is already gone (network glitch caused
                    // a retry, or another device deleted it first), treat it as
                    // success — otherwise we'd loop forever.
                    // "already gone" — local row is stale, drop it locally:
                    //   not_found / 404 → server doesn't know this id
                    //   KeyError / 'etag' → pyicloud KeyError on missing field
                    //   412 / Precondition → etag mismatch, item likely deleted/modified elsewhere
                    bool alreadyGone = err.contains(QStringLiteral("not_found"))
                                    || err.contains(QStringLiteral("404"))
                                    || err.contains(QStringLiteral("KeyError"))
                                    || err.contains(QStringLiteral("'etag'"))
                                    || err.contains(QStringLiteral("412"))
                                    || err.contains(QStringLiteral("Precondition"));
                    if (alreadyGone) {
                        qWarning() << "[SyncEngine.upload] DELETE: remote already gone, "
                                      "purging local row:" << path << err;
                        m_state->removeSubtree(path);
                        recordChange(path, QStringLiteral("delete"));
                        noteSuccess(path);
                    } else {
                        qCritical() << "[SyncEngine.upload] DELETE failed:" << path << err;
                        setLastError(QStringLiteral("Delete failed: ") + err);
                        noteFailure(path);
                    }
                }
                release(path);
            },
            entry.remoteEtag);
        return;
    }

    if (entry.isFolder() && entry.remoteDrivewsid.isEmpty()) {
        ensureParentRemote(entry.path, [this, path = entry.path, release](QString remoteId) {
            if (!remoteId.isEmpty()) {
                DriveNode meta;
                meta.remoteDrivewsid = remoteId;
                m_state->markClean(path, meta);
                qInfo() << "[SyncEngine.upload] folder ensured remotely:" << path;
            }
            release(path);
        });
        return;
    }

    // ── Detect a pure rename (no content change) ────────────────────
    // Signal: file has remote_drivewsid, synced_path is set and differs
    // from current path, and the on-disk file's mtime hasn't moved since
    // we last marked it clean (no op_write between last sync and rename).
    // Using the LOCAL file's mtime instead of entry.mtime because refresh
    // adoption can overwrite entry.mtime with the server clock and create
    // false-negative skew. POSIX rename does NOT change the file's mtime,
    // only ctime — so a pure rename leaves local mtime untouched.
    bool isPureRename = false;
    if (entry.isFile() && entry.dirty && !entry.remoteDrivewsid.isEmpty()
        && !entry.syncedPath.isEmpty() && entry.syncedPath != entry.path)
    {
        QFileInfo fi(m_cacheRoot + entry.path);
        if (fi.exists()) {
            qint64 fileMtime = fi.lastModified().toSecsSinceEpoch();
            // 10 s slack for clock skew. If the local file hasn't been
            // touched since the last successful sync, it's a pure rename.
            isPureRename = (fileMtime <= entry.lastSyncedAt + 10);
            qInfo() << "[SyncEngine.upload] rename check:" << entry.path
                    << "fileMtime=" << fileMtime
                    << "lastSyncedAt=" << entry.lastSyncedAt
                    << "isPureRename=" << isPureRename;
        }
    }
    if (isPureRename) {
        QString newName = QFileInfo(entry.path).fileName();
        qInfo() << "[SyncEngine.upload] RENAME remote:" << entry.syncedPath
                << "->" << entry.path << "(drivewsid=" << entry.remoteDrivewsid << ")";
        setCurrentOp(QStringLiteral("Renaming ") + newName);
        QString renameEtag = entry.remoteEtag;
        m_bridge->renameNode(entry.remoteDrivewsid, newName,
            [this, path = entry.path, release](bool ok, const QString &err) {
                if (ok) {
                    qInfo() << "[SyncEngine.upload] RENAME SUCCESS:" << path;
                    // Bypass markCleanIfUnchanged — size/mtime are unchanged
                    // by definition for a pure rename, so use plain markClean.
                    m_state->markClean(path);
                    recordChange(path, QStringLiteral("rename"));
                    noteSuccess(path);
                    setLastError(QString());
                    QTimer::singleShot(500, this, &SyncEngine::onRefreshTick);
                } else {
                    qCritical() << "[SyncEngine.upload] RENAME FAILED:" << path << err;
                    setLastError(QStringLiteral("Rename failed: ") + err);
                    noteFailure(path);
                }
                release(path);
            },
            renameEtag);
        return;
    }

    if (entry.isFile() && entry.dirty) {
        QString localPath = m_cacheRoot + entry.path;
        QFileInfo fi(localPath);
        if (!fi.exists()) {
            // No mirror file → upload is impossible. This commonly happens
            // when KIO/Dolphin creates a temporary `.part` file during a
            // copy, our op_create captures it, then the rename to the final
            // name is mishandled or interrupted, leaving an orphan SQL row.
            // Purge it instead of retrying forever.
            qWarning() << "[SyncEngine.upload] LOCAL FILE MISSING — purging orphan SQL row:"
                       << localPath;
            m_state->removeEntry(entry.path);
            noteSuccess(entry.path);  // clear any backoff
            release(entry.path);
            return;
        }

        // Snapshot size+mtime BEFORE the upload so we can detect concurrent
        // edits and avoid the lost-update bug.
        qint64 snapSize  = entry.size;
        qint64 snapMtime = entry.mtime;

        ensureParentRemote(entry.parentPath,
            [this, entry, localPath, snapSize, snapMtime, release](QString parentRemoteId) {
                if (parentRemoteId.isEmpty()) {
                    qCritical() << "[SyncEngine.upload] could not resolve parent for" << entry.path;
                    setLastError(QStringLiteral("No parent for ") + entry.path);
                    noteFailure(entry.path);
                    release(entry.path);
                    return;
                }
                qInfo() << "[SyncEngine.upload] UPLOAD" << entry.path
                        << "to parent" << parentRemoteId;
                // pyicloud's DriveNode.upload reaches into self.data["docwsid"]
                // and self.data["zone"]; we ship them so the helper doesn't
                // need to round-trip another lookup.
                QString parentDocwsid;
                QString parentZone;
                if (entry.parentPath == QStringLiteral("/")) {
                    parentDocwsid = QStringLiteral("root");
                    parentZone    = QStringLiteral("com.apple.CloudDocs");
                } else {
                    auto parent = m_state->getEntry(entry.parentPath);
                    if (parent) {
                        parentDocwsid = parent->remoteDocwsid;
                        parentZone    = parent->remoteZone;
                    }
                }
                setCurrentOp(QStringLiteral("Uploading ") + QFileInfo(entry.path).fileName());
                m_bridge->uploadFile(parentRemoteId, localPath,
                    QFileInfo(entry.path).fileName(),
                    [this, path = entry.path, snapSize, snapMtime, release]
                    (bool ok, const QString &err) {
                        if (ok) {
                            qInfo() << "[SyncEngine.upload] UPLOAD SUCCESS:" << path;
                            // Only clear dirty if no new write happened during upload.
                            bool cleaned = m_state->markCleanIfUnchanged(path, snapSize, snapMtime);
                            if (!cleaned) {
                                qInfo() << "[SyncEngine.upload] file changed mid-upload, "
                                           "leaving dirty for next tick:" << path;
                            }
                            recordChange(path, QStringLiteral("upload"));
                            noteSuccess(path);
                            // Clear sticky error banner now that something worked.
                            setLastError(QString());
                            // C4 fix: schedule a targeted refresh of the parent so
                            // the new file's remote_drivewsid is populated soon.
                            // Without this, an immediate delete after upload would
                            // see remoteDrivewsid empty and orphan the iCloud copy.
                            QTimer::singleShot(500, this, &SyncEngine::onRefreshTick);
                        } else {
                            qCritical() << "[SyncEngine.upload] UPLOAD FAILED:" << path << err;
                            setLastError(QStringLiteral("Upload failed: ")
                                + QFileInfo(path).fileName() + QStringLiteral(" — ") + err);
                            noteFailure(path);
                        }
                        release(path);
                    },
                    parentDocwsid, parentZone);
            });
        return;
    }

    release(entry.path);
}

void SyncEngine::onUploadTick()
{
    auto dirty = m_state->listDirty();
    if (dirty.isEmpty()) {
        return;
    }
    setStatus(QStringLiteral("syncing"));
    qInfo() << "[SyncEngine.upload] === TICK START === found" << dirty.size() << "dirty entries";

    int dispatched = 0;
    for (const auto &entry : dirty) {
        if (isBackedOff(entry.path)) {
            qDebug() << "[SyncEngine.upload] backed off, skipping" << entry.path;
            continue;
        }
        uploadDirtyEntry(entry);
        ++dispatched;
    }
    qInfo() << "[SyncEngine.upload] dispatched" << dispatched << "/" << dirty.size();

    qInfo() << "[SyncEngine.upload] === TICK END ===";
    // Status returns to idle when in-flight ops complete; we don't reset here
    // to avoid flapping. The next refresh tick will set it back.
    if (m_inflightUploads.isEmpty() && m_inflightHydrations.isEmpty())
        setStatus(QStringLiteral("idle"));
}

void SyncEngine::refreshFolder(const QString &drivewsid, const QString &parentPath,
                               int depth, std::function<void()> done)
{
    m_bridge->listChildren(drivewsid,
        [this, parentPath, depth, done](QVector<DriveNode> nodes) {
            qInfo() << "[SyncEngine.refresh]" << parentPath << "->" << nodes.size() << "entries";

            QVector<QPair<QString,QString>> subfolders; // <drivewsid, path>
            for (auto &node : nodes) {
                auto byRemote = m_state->getEntryByRemoteId(node.remoteDrivewsid);
                auto byPath   = m_state->getEntry(node.path);
                // Look up rows that were renamed locally — synced_path still
                // points to the old (server-side) name even though path has
                // moved. This is the bridge between an unsynced local rename
                // and the server's stale view.
                std::optional<DriveNode> bySynced;
                if (!byRemote && !byPath)
                    bySynced = m_state->getEntryBySyncedPath(node.path);

                // ── Detect REMOTE rename or pending LOCAL rename ─────────
                if (byRemote && byRemote->path != node.path) {
                    bool pendingLocalRename =
                        byRemote->dirty && byRemote->syncedPath == node.path;
                    if (!pendingLocalRename) {
                        qInfo() << "[SyncEngine.refresh] remote rename detected:"
                                << byRemote->path << "->" << node.path;
                        m_state->removeEntry(byRemote->path);
                    } else {
                        qInfo() << "[SyncEngine.refresh] pending LOCAL rename, "
                                   "preserving local row:" << byRemote->path
                                << "(server still has" << node.path << ")";
                        continue;
                    }
                }
                // Pending local rename via synced_path lookup — refresh ran
                // AFTER the local mv, the local row no longer matches by path
                // and never had a remote_drivewsid (e.g. brand-new file).
                // Adopt the drivewsid into the renamed local row instead of
                // creating a duplicate. Skip the rest — the upload tick will
                // pick up the rename via the new drivewsid.
                if (bySynced && bySynced->dirty && bySynced->path != node.path) {
                    qInfo() << "[SyncEngine.refresh] pending LOCAL rename via synced_path, "
                               "adopting drivewsid into:" << bySynced->path
                            << "(server has" << node.path << ")";
                    bySynced->remoteDrivewsid = node.remoteDrivewsid;
                    bySynced->remoteDocwsid = node.remoteDocwsid;
                    bySynced->remoteEtag = node.remoteEtag;
                    bySynced->remoteZone = node.remoteZone;
                    if (bySynced->lastSyncedAt == 0)
                        bySynced->lastSyncedAt = QDateTime::currentSecsSinceEpoch();
                    m_state->upsertEntry(*bySynced);
                    continue;
                }

                auto existing = byRemote ? byRemote : byPath;
                if (!existing) {
                    node.hydrated = node.isFolder() || (node.size == 0);
                    node.syncedPath = node.path;
                    m_state->upsertEntry(node);
                } else if (!existing->dirty) {
                    // Preserve client-side fields that the server doesn't know
                    // about — otherwise upsertEntry would clobber them to
                    // defaults and break the rename-detection condition.
                    node.hydrated = existing->hydrated;
                    node.localSha256 = existing->localSha256;
                    node.lastSyncedAt = existing->lastSyncedAt;
                    node.syncedPath = node.path;
                    m_state->upsertEntry(node);
                } else {
                    // Locally dirty — only adopt remote IDs if we don't have them.
                    if (existing->remoteDrivewsid.isEmpty()) {
                        existing->remoteDrivewsid = node.remoteDrivewsid;
                        existing->remoteDocwsid = node.remoteDocwsid;
                        existing->remoteEtag = node.remoteEtag;
                        m_state->upsertEntry(*existing);
                    }
                }
                if (node.isFolder() && depth > 0)
                    subfolders.append({node.remoteDrivewsid, node.path});
            }

            if (subfolders.isEmpty()) {
                done();
                return;
            }

            auto remaining = std::make_shared<int>(subfolders.size());
            for (const auto &sf : subfolders) {
                refreshFolder(sf.first, sf.second, depth - 1,
                    [remaining, done]() {
                        if (--(*remaining) == 0) done();
                    });
            }
        }, parentPath);
}

void SyncEngine::onRefreshTick()
{
    if (!m_bridge || !m_bridge->isAuthenticated())
        return;
    {
        QMutexLocker lock(&m_statusMutex);
        if (m_refreshInProgress) {
            // Don't drop the request — record that someone asked, and we'll
            // run another tick as soon as the current one finishes. This is
            // critical for the C4 fix: a fresh upload schedules a refresh at
            // +500 ms to populate the new file's remote ids; if that gets
            // blocked the new file is left without a drivewsid and the next
            // local rename/delete fails or orphans on iCloud.
            qDebug() << "[SyncEngine.refresh] in progress — marking pending";
            m_refreshPending = true;
            return;
        }
        m_refreshInProgress = true;
        m_refreshPending = false;
        // Update lastSyncTime at START so the UI doesn't show stale "20s ago"
        // immediately after a slow walk completes.
        m_lastSyncTime = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    }
    setStatus(QStringLiteral("refreshing"));
    setCurrentOp(QStringLiteral("Refreshing remote metadata..."));

    refreshServerStorage();

    auto done = std::make_shared<std::function<void()>>();
    auto fired = std::make_shared<bool>(false);
    *done = [this, fired]() {
        if (*fired) return;
        *fired = true;
        bool shouldRunAgain;
        {
            QMutexLocker lock(&m_statusMutex);
            m_refreshInProgress = false;
            shouldRunAgain = m_refreshPending;
            m_refreshPending = false;
            // Refresh hydration totals so the indexing card has accurate
            // numbers right after the metadata walk completes.
            int pendingDl = m_state->countPendingDownload();
            int totalFiles = m_state->countFiles();
            m_hydrationTotal = totalFiles;
            m_hydrationCompleted = qMax(0, totalFiles - pendingDl);
        }
        // Successful refresh → drop any stale error banner.
        setLastError(QString());
        setCurrentOp({});
        setStatus(QStringLiteral("idle"));
        emit statusChanged();
        qInfo() << "[SyncEngine.refresh] === DONE ===";
        if (shouldRunAgain) {
            qInfo() << "[SyncEngine.refresh] pending request was queued — running again";
            QTimer::singleShot(100, this, &SyncEngine::onRefreshTick);
        }
    };

    // Watchdog: if the walk doesn't complete in 60 s (bridge crash, network
    // hang), force-finish so status doesn't stay stuck on "refreshing".
    QTimer::singleShot(60000, this, [done, fired]() {
        if (*fired) return;  // refresh already finished naturally — silent no-op
        qWarning() << "[SyncEngine.refresh] watchdog fired — forcing done()";
        if (done && *done) (*done)();
    });

    refreshFolder(QStringLiteral("FOLDER::com.apple.CloudDocs::root"),
                  QStringLiteral("/"), 3,
                  [done]() { if (*done) (*done)(); });
}

} // namespace LinuxICloud
