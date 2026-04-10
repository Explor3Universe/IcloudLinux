#pragma once

#include <QObject>
#include <QMutex>
#include <QString>
#include <QVector>
#include <optional>

#include <sqlite3.h>

#include "models/drivenode.h"

namespace LinuxICloud {

class SyncState : public QObject
{
    Q_OBJECT
public:
    explicit SyncState(const QString &dbPath, QObject *parent = nullptr);
    ~SyncState() override;

    // Queries (thread-safe)
    std::optional<DriveNode> getEntry(const QString &path);
    std::optional<DriveNode> getEntryByRemoteId(const QString &drivewsid);
    // Find a row whose synced_path matches the given path. Used to discover
    // a row that was renamed locally but not yet pushed to iCloud — its
    // current `path` differs from the server's, but `synced_path` still
    // points to the server-side name.
    std::optional<DriveNode> getEntryBySyncedPath(const QString &syncedPath);
    QVector<DriveNode> listChildren(const QString &parentPath);
    QVector<DriveNode> listAll();
    QVector<DriveNode> listDirty();
    QVector<DriveNode> listUnhydrated();
    bool exists(const QString &path);

    // Counts (thread-safe)
    int countFiles();
    int countFolders();
    int countPendingUpload();
    int countPendingDownload();
    int countPendingDelete();
    qint64 totalSizeBytes();
    int countEntries();

    // Mutations (thread-safe)
    void upsertEntry(const DriveNode &node);
    void markHydrated(const QString &path, const QString &sha256 = {},
                      qint64 size = -1, qint64 mtime = -1);
    void markDirty(const QString &path, qint64 size = -1, qint64 mtime = -1);
    void markTombstone(const QString &path);
    void markClean(const QString &path, const DriveNode &remoteMeta = {},
                   const QString &sha256 = {});
    // Variant that only clears dirty if size+mtime match the snapshot —
    // protects against losing writes that happened during an in-flight upload.
    bool markCleanIfUnchanged(const QString &path, qint64 expectedSize,
                              qint64 expectedMtime,
                              const DriveNode &remoteMeta = {});
    void removeEntry(const QString &path);
    void removeSubtree(const QString &path);
    void renameTree(const QString &oldPath, const QString &newPath);
    void clearRemoteIdentity(const QString &path);

private:
    void initDb();
    void exec(const QString &sql);
    void execBind(const QString &sql, const QVector<QVariant> &binds);

    QString m_dbPath;
    QMutex m_mutex;
    // Using raw sqlite3 for thread-safe WAL access
    ::sqlite3 *m_db = nullptr;
};

} // namespace LinuxICloud
