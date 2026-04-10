#include "models/syncstate.h"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QVariant>
#include <ctime>

namespace LinuxICloud {

SyncState::SyncState(const QString &dbPath, QObject *parent)
    : QObject(parent)
    , m_dbPath(dbPath)
{
    QDir().mkpath(QFileInfo(dbPath).absolutePath());

    int rc = sqlite3_open(dbPath.toUtf8().constData(), &m_db);
    if (rc != SQLITE_OK) {
        qCritical() << "Failed to open database:" << sqlite3_errmsg(m_db);
        return;
    }

    sqlite3_exec(m_db, "PRAGMA journal_mode=WAL", nullptr, nullptr, nullptr);
    sqlite3_exec(m_db, "PRAGMA busy_timeout=5000", nullptr, nullptr, nullptr);
    initDb();
}

SyncState::~SyncState()
{
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

void SyncState::initDb()
{
    const char *sql = R"(
        CREATE TABLE IF NOT EXISTS entries (
            path TEXT PRIMARY KEY,
            type TEXT NOT NULL,
            parent_path TEXT NOT NULL,
            remote_drivewsid TEXT,
            remote_docwsid TEXT,
            remote_etag TEXT,
            remote_zone TEXT,
            remote_shareid TEXT,
            size INTEGER NOT NULL DEFAULT 0,
            mtime INTEGER NOT NULL DEFAULT 0,
            hydrated INTEGER NOT NULL DEFAULT 0,
            dirty INTEGER NOT NULL DEFAULT 0,
            tombstone INTEGER NOT NULL DEFAULT 0,
            local_sha256 TEXT,
            last_synced_at INTEGER,
            synced_path TEXT
        );
        CREATE INDEX IF NOT EXISTS idx_entries_remote_drivewsid
            ON entries(remote_drivewsid);
        CREATE INDEX IF NOT EXISTS idx_entries_dirty
            ON entries(dirty, tombstone);
    )";

    QMutexLocker lock(&m_mutex);
    char *err = nullptr;
    sqlite3_exec(m_db, sql, nullptr, nullptr, &err);
    if (err) {
        qWarning() << "initDb error:" << err;
        sqlite3_free(err);
    }
}

// Helper: run a SELECT that returns DriveNode rows
static QVector<DriveNode> queryNodes(sqlite3 *db, const char *sql,
                                     const QVector<QVariant> &binds = {})
{
    QVector<DriveNode> result;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return result;

    for (int i = 0; i < binds.size(); ++i) {
        const QVariant &v = binds[i];
        if (v.typeId() == QMetaType::QString)
            sqlite3_bind_text(stmt, i + 1, v.toString().toUtf8().constData(), -1, SQLITE_TRANSIENT);
        else if (v.typeId() == QMetaType::Int || v.typeId() == QMetaType::LongLong)
            sqlite3_bind_int64(stmt, i + 1, v.toLongLong());
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        DriveNode n;
        n.path = QString::fromUtf8((const char *)sqlite3_column_text(stmt, 0));
        n.type = QString::fromUtf8((const char *)sqlite3_column_text(stmt, 1));
        n.parentPath = QString::fromUtf8((const char *)sqlite3_column_text(stmt, 2));
        auto col = [&](int c) -> QString {
            const char *t = (const char *)sqlite3_column_text(stmt, c);
            return t ? QString::fromUtf8(t) : QString();
        };
        n.remoteDrivewsid = col(3);
        n.remoteDocwsid = col(4);
        n.remoteEtag = col(5);
        n.remoteZone = col(6);
        n.remoteShareId = col(7);
        n.size = sqlite3_column_int64(stmt, 8);
        n.mtime = sqlite3_column_int64(stmt, 9);
        n.hydrated = sqlite3_column_int(stmt, 10) != 0;
        n.dirty = sqlite3_column_int(stmt, 11) != 0;
        n.tombstone = sqlite3_column_int(stmt, 12) != 0;
        n.localSha256 = col(13);
        n.lastSyncedAt = sqlite3_column_int64(stmt, 14);
        n.syncedPath = col(15);
        result.append(n);
    }
    sqlite3_finalize(stmt);
    return result;
}

static int queryInt(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return 0;
    int val = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        val = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return val;
}

static qint64 queryInt64(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return 0;
    qint64 val = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        val = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return val;
}

std::optional<DriveNode> SyncState::getEntry(const QString &path)
{
    QMutexLocker lock(&m_mutex);
    auto rows = queryNodes(m_db, "SELECT * FROM entries WHERE path = ?",
                           {path});
    return rows.isEmpty() ? std::nullopt : std::optional(rows.first());
}

std::optional<DriveNode> SyncState::getEntryByRemoteId(const QString &drivewsid)
{
    QMutexLocker lock(&m_mutex);
    auto rows = queryNodes(m_db, "SELECT * FROM entries WHERE remote_drivewsid = ?",
                           {drivewsid});
    return rows.isEmpty() ? std::nullopt : std::optional(rows.first());
}

std::optional<DriveNode> SyncState::getEntryBySyncedPath(const QString &syncedPath)
{
    QMutexLocker lock(&m_mutex);
    auto rows = queryNodes(m_db,
        "SELECT * FROM entries WHERE synced_path = ? AND tombstone = 0",
        {syncedPath});
    return rows.isEmpty() ? std::nullopt : std::optional(rows.first());
}

QVector<DriveNode> SyncState::listChildren(const QString &parentPath)
{
    QMutexLocker lock(&m_mutex);
    return queryNodes(m_db,
        "SELECT * FROM entries WHERE parent_path = ? AND tombstone = 0 ORDER BY path",
        {parentPath});
}

QVector<DriveNode> SyncState::listAll()
{
    QMutexLocker lock(&m_mutex);
    return queryNodes(m_db, "SELECT * FROM entries ORDER BY path");
}

QVector<DriveNode> SyncState::listDirty()
{
    QMutexLocker lock(&m_mutex);
    // Order so that operations don't conflict:
    //   * non-tombstone first (mkdir parent → upload child)
    //   * inside non-tombstone, shorter paths first (parents before children)
    //   * inside tombstone, longer paths first (children before parents)
    return queryNodes(m_db,
        "SELECT * FROM entries "
        "WHERE dirty = 1 OR tombstone = 1 "
        "ORDER BY tombstone ASC, "
        "         CASE WHEN tombstone = 0 THEN LENGTH(path) ELSE -LENGTH(path) END ASC, "
        "         path");
}

QVector<DriveNode> SyncState::listUnhydrated()
{
    QMutexLocker lock(&m_mutex);
    return queryNodes(m_db,
        "SELECT * FROM entries WHERE type = 'file' AND tombstone = 0 AND hydrated = 0 ORDER BY path");
}

bool SyncState::exists(const QString &path)
{
    return getEntry(path).has_value();
}

int SyncState::countFiles()
{
    QMutexLocker lock(&m_mutex);
    return queryInt(m_db, "SELECT COUNT(*) FROM entries WHERE type='file' AND tombstone=0");
}

int SyncState::countFolders()
{
    QMutexLocker lock(&m_mutex);
    return queryInt(m_db, "SELECT COUNT(*) FROM entries WHERE type='folder' AND tombstone=0");
}

int SyncState::countPendingUpload()
{
    QMutexLocker lock(&m_mutex);
    return queryInt(m_db, "SELECT COUNT(*) FROM entries WHERE dirty=1 AND tombstone=0");
}

int SyncState::countPendingDownload()
{
    QMutexLocker lock(&m_mutex);
    return queryInt(m_db, "SELECT COUNT(*) FROM entries WHERE hydrated=0 AND tombstone=0 AND type='file'");
}

int SyncState::countPendingDelete()
{
    QMutexLocker lock(&m_mutex);
    return queryInt(m_db, "SELECT COUNT(*) FROM entries WHERE tombstone=1");
}

qint64 SyncState::totalSizeBytes()
{
    QMutexLocker lock(&m_mutex);
    return queryInt64(m_db, "SELECT COALESCE(SUM(size),0) FROM entries WHERE tombstone=0");
}

int SyncState::countEntries()
{
    QMutexLocker lock(&m_mutex);
    return queryInt(m_db, "SELECT COUNT(*) FROM entries");
}

void SyncState::upsertEntry(const DriveNode &n)
{
    QMutexLocker lock(&m_mutex);
    const char *sql = R"(
        INSERT INTO entries (path, type, parent_path, remote_drivewsid, remote_docwsid,
            remote_etag, remote_zone, remote_shareid, size, mtime, hydrated, dirty,
            tombstone, local_sha256, last_synced_at, synced_path)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(path) DO UPDATE SET
            type=excluded.type, parent_path=excluded.parent_path,
            remote_drivewsid=excluded.remote_drivewsid, remote_docwsid=excluded.remote_docwsid,
            remote_etag=excluded.remote_etag, remote_zone=excluded.remote_zone,
            remote_shareid=excluded.remote_shareid, size=excluded.size, mtime=excluded.mtime,
            hydrated=excluded.hydrated, dirty=excluded.dirty, tombstone=excluded.tombstone,
            local_sha256=excluded.local_sha256, last_synced_at=excluded.last_synced_at,
            synced_path=excluded.synced_path
    )";

    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
    auto bindText = [&](int i, const QString &s) {
        if (s.isNull()) sqlite3_bind_null(stmt, i);
        else sqlite3_bind_text(stmt, i, s.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    };
    bindText(1, n.path);
    bindText(2, n.type);
    bindText(3, n.parentPath);
    bindText(4, n.remoteDrivewsid);
    bindText(5, n.remoteDocwsid);
    bindText(6, n.remoteEtag);
    bindText(7, n.remoteZone);
    bindText(8, n.remoteShareId);
    sqlite3_bind_int64(stmt, 9, n.size);
    sqlite3_bind_int64(stmt, 10, n.mtime);
    sqlite3_bind_int(stmt, 11, n.hydrated ? 1 : 0);
    sqlite3_bind_int(stmt, 12, n.dirty ? 1 : 0);
    sqlite3_bind_int(stmt, 13, n.tombstone ? 1 : 0);
    bindText(14, n.localSha256);
    sqlite3_bind_int64(stmt, 15, n.lastSyncedAt);
    bindText(16, n.syncedPath.isEmpty() ? n.path : n.syncedPath);

    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void SyncState::markHydrated(const QString &path, const QString &sha256,
                              qint64 size, qint64 mtime)
{
    QMutexLocker lock(&m_mutex);
    const char *sql = R"(
        UPDATE entries SET hydrated = 1,
            local_sha256 = COALESCE(?, local_sha256),
            size = CASE WHEN ? >= 0 THEN ? ELSE size END,
            mtime = CASE WHEN ? >= 0 THEN ? ELSE mtime END
        WHERE path = ?
    )";
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
    if (sha256.isEmpty()) sqlite3_bind_null(stmt, 1);
    else sqlite3_bind_text(stmt, 1, sha256.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, size);
    sqlite3_bind_int64(stmt, 3, size);
    sqlite3_bind_int64(stmt, 4, mtime);
    sqlite3_bind_int64(stmt, 5, mtime);
    sqlite3_bind_text(stmt, 6, path.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void SyncState::markDirty(const QString &path, qint64 size, qint64 mtime)
{
    QMutexLocker lock(&m_mutex);
    const char *sql = R"(
        UPDATE entries SET dirty = 1, tombstone = 0,
            size = CASE WHEN ? >= 0 THEN ? ELSE size END,
            mtime = CASE WHEN ? >= 0 THEN ? ELSE mtime END
        WHERE path = ?
    )";
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, size);
    sqlite3_bind_int64(stmt, 2, size);
    sqlite3_bind_int64(stmt, 3, mtime);
    sqlite3_bind_int64(stmt, 4, mtime);
    sqlite3_bind_text(stmt, 5, path.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void SyncState::markTombstone(const QString &path)
{
    QMutexLocker lock(&m_mutex);
    const char *sql = "UPDATE entries SET tombstone = 1, dirty = 1 WHERE path = ?";
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, path.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void SyncState::markClean(const QString &path, const DriveNode &meta, const QString &sha256)
{
    QMutexLocker lock(&m_mutex);
    qint64 now = std::time(nullptr);
    const char *sql = R"(
        UPDATE entries SET dirty = 0, tombstone = 0, hydrated = 1,
            remote_drivewsid = COALESCE(?, remote_drivewsid),
            remote_docwsid = COALESCE(?, remote_docwsid),
            remote_etag = COALESCE(?, remote_etag),
            remote_zone = COALESCE(?, remote_zone),
            local_sha256 = COALESCE(?, local_sha256),
            last_synced_at = ?, synced_path = path
        WHERE path = ?
    )";
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
    auto bindOpt = [&](int i, const QString &s) {
        if (s.isEmpty()) sqlite3_bind_null(stmt, i);
        else sqlite3_bind_text(stmt, i, s.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    };
    bindOpt(1, meta.remoteDrivewsid);
    bindOpt(2, meta.remoteDocwsid);
    bindOpt(3, meta.remoteEtag);
    bindOpt(4, meta.remoteZone);
    bindOpt(5, sha256);
    sqlite3_bind_int64(stmt, 6, now);
    sqlite3_bind_text(stmt, 7, path.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

bool SyncState::markCleanIfUnchanged(const QString &path, qint64 expectedSize,
                                      qint64 expectedMtime, const DriveNode &meta)
{
    QMutexLocker lock(&m_mutex);
    qint64 now = std::time(nullptr);
    const char *sql = R"(
        UPDATE entries SET dirty = 0, tombstone = 0, hydrated = 1,
            remote_drivewsid = COALESCE(?, remote_drivewsid),
            remote_docwsid = COALESCE(?, remote_docwsid),
            remote_etag = COALESCE(?, remote_etag),
            remote_zone = COALESCE(?, remote_zone),
            last_synced_at = ?, synced_path = path
        WHERE path = ? AND size = ? AND mtime = ?
    )";
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
    auto bindOpt = [&](int i, const QString &s) {
        if (s.isEmpty()) sqlite3_bind_null(stmt, i);
        else sqlite3_bind_text(stmt, i, s.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    };
    bindOpt(1, meta.remoteDrivewsid);
    bindOpt(2, meta.remoteDocwsid);
    bindOpt(3, meta.remoteEtag);
    bindOpt(4, meta.remoteZone);
    sqlite3_bind_int64(stmt, 5, now);
    sqlite3_bind_text(stmt, 6, path.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 7, expectedSize);
    sqlite3_bind_int64(stmt, 8, expectedMtime);
    sqlite3_step(stmt);
    int changed = sqlite3_changes(m_db);
    sqlite3_finalize(stmt);
    return changed > 0;
}

void SyncState::removeEntry(const QString &path)
{
    QMutexLocker lock(&m_mutex);
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "DELETE FROM entries WHERE path = ?", -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, path.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void SyncState::removeSubtree(const QString &path)
{
    QMutexLocker lock(&m_mutex);
    QString prefix = path;
    if (!prefix.endsWith(QLatin1Char('/')))
        prefix += QLatin1Char('/');
    QString like = prefix + QStringLiteral("%");

    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, "DELETE FROM entries WHERE path = ? OR path LIKE ?",
                       -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, path.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, like.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void SyncState::renameTree(const QString &oldPath, const QString &newPath)
{
    auto entry = getEntry(oldPath);
    if (!entry) return;

    QMutexLocker lock(&m_mutex);
    sqlite3_exec(m_db, "BEGIN", nullptr, nullptr, nullptr);

    // Update root
    {
        sqlite3_stmt *stmt = nullptr;
        sqlite3_prepare_v2(m_db,
            "UPDATE entries SET path = ?, parent_path = ?, dirty = 1 WHERE path = ?",
            -1, &stmt, nullptr);
        QString newParent = QFileInfo(newPath).path();
        if (newParent.isEmpty()) newParent = QStringLiteral("/");
        sqlite3_bind_text(stmt, 1, newPath.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, newParent.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, oldPath.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    // Update every descendant: replace the oldPath/ prefix in both `path` and
    // `parent_path` columns. SQLite SUBSTR is 1-indexed.
    QString oldPrefix = oldPath;
    if (!oldPrefix.endsWith(QLatin1Char('/'))) oldPrefix += QLatin1Char('/');
    QString newPrefix = newPath;
    if (!newPrefix.endsWith(QLatin1Char('/'))) newPrefix += QLatin1Char('/');

    // SQLite LIKE treats `_` and `%` as wildcards. Folders like "report_2024"
    // would otherwise also match "reportX2024". Escape with backslash.
    auto escapeLike = [](const QString &s) {
        QString r;
        r.reserve(s.size() + 4);
        for (QChar c : s) {
            if (c == QLatin1Char('\\') || c == QLatin1Char('%') || c == QLatin1Char('_'))
                r += QLatin1Char('\\');
            r += c;
        }
        return r;
    };
    QString likePat = escapeLike(oldPrefix) + QStringLiteral("%");

    {
        sqlite3_stmt *stmt = nullptr;
        const char *sql =
            "UPDATE entries SET "
            "  path = ? || SUBSTR(path, ? + 1), "
            "  parent_path = CASE WHEN parent_path = ? THEN ? "
            "                     WHEN parent_path LIKE ? ESCAPE '\\' THEN ? || SUBSTR(parent_path, ? + 1) "
            "                     ELSE parent_path END, "
            "  dirty = 1 "
            "WHERE path LIKE ? ESCAPE '\\'";
        sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
        QByteArray newPrefixUtf = newPrefix.toUtf8();
        QByteArray oldPrefixUtf = oldPrefix.toUtf8();
        QByteArray oldPathUtf = oldPath.toUtf8();
        QByteArray newPathUtf = newPath.toUtf8();
        QByteArray likeUtf = likePat.toUtf8();
        // strip trailing slash for SUBSTR offset purposes
        int oldPrefixLen = oldPrefix.size();   // includes trailing /
        // path replacement: new_prefix || substr(path, oldPrefixLen+1)  -> but we
        // bound new_prefix WITHOUT trailing slash so the slash in SUBSTR remainder
        // does the joining. Adjust:
        QByteArray newPrefixNoSlash = newPath.toUtf8();
        sqlite3_bind_text(stmt, 1, newPrefixNoSlash.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 2, oldPath.size());
        sqlite3_bind_text(stmt, 3, oldPathUtf.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, newPathUtf.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, likeUtf.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, newPathUtf.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 7, oldPath.size());
        sqlite3_bind_text(stmt, 8, likeUtf.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr);
}

void SyncState::clearRemoteIdentity(const QString &path)
{
    QMutexLocker lock(&m_mutex);
    const char *sql = R"(
        UPDATE entries SET remote_drivewsid = NULL, remote_docwsid = NULL,
            remote_etag = NULL, remote_zone = NULL, remote_shareid = NULL,
            synced_path = NULL, dirty = 1, tombstone = 0
        WHERE path = ?
    )";
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, path.toUtf8().constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

void SyncState::exec(const QString &sql)
{
    sqlite3_exec(m_db, sql.toUtf8().constData(), nullptr, nullptr, nullptr);
}

void SyncState::execBind(const QString &sql, const QVector<QVariant> &binds)
{
    Q_UNUSED(sql); Q_UNUSED(binds);
}

} // namespace LinuxICloud
