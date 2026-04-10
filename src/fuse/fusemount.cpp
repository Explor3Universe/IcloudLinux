#include "fuse/fusemount.h"
#include "models/syncstate.h"
#include "sync/syncengine.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>

#include <QProcess>

#include <cerrno>
#include <cstring>
#include <ctime>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

namespace LinuxICloud {

FuseMount *FuseMount::s_instance = nullptr;

FuseMount::FuseMount(const QString &mountPoint, const QString &cacheDir,
                     SyncState *state, SyncEngine *engine, QObject *parent)
    : QObject(parent)
    , m_mountPoint(mountPoint)
    , m_cacheDir(cacheDir + QStringLiteral("/mirror"))
    , m_state(state)
    , m_engine(engine)
{
    s_instance = this;
    QDir().mkpath(m_cacheDir);
    qInfo() << "[FUSE] Initialized: mount=" << mountPoint << "cache=" << m_cacheDir;
}

// Helper: convert virtual path to local cache path (safe — no directory traversal)
static QString cachePathFor(const QString &cacheRoot, const QString &virtualPath)
{
    QString clean = QDir::cleanPath(virtualPath);
    if (clean == QStringLiteral(".") || clean == QStringLiteral("/"))
        return cacheRoot;
    if (clean.startsWith(QLatin1Char('/')))
        clean = clean.mid(1);
    QString abs = QDir(cacheRoot).absoluteFilePath(clean);
    QString resolved = QDir::cleanPath(abs);
    // Containment check — must be cacheRoot itself OR start with cacheRoot/
    // (defence-in-depth: a sibling like "/.cache/icloud/mirrorbad" must NOT pass).
    if (resolved != cacheRoot && !resolved.startsWith(cacheRoot + QLatin1Char('/')))
        return QString();
    return resolved;
}

static void ensureParentDir(const QString &localPath)
{
    QFileInfo fi(localPath);
    QDir().mkpath(fi.absolutePath());
}

FuseMount::~FuseMount()
{
    unmount();
    if (s_instance == this)
        s_instance = nullptr;
}

QSharedPointer<QMutex> FuseMount::pathLock(const QString &path)
{
    QMutexLocker lk(&m_pathLocksMutex);
    auto it = m_pathLocks.find(path);
    if (it != m_pathLocks.end())
        return *it;
    auto m = QSharedPointer<QMutex>::create();
    m_pathLocks.insert(path, m);
    return m;
}

bool FuseMount::mount()
{
    QDir().mkpath(m_mountPoint);

    // Clean up any stale mount from a previous crashed run.
    // fusermount3 -u is a no-op if nothing is mounted.
    QProcess::execute(QStringLiteral("fusermount3"),
                      {QStringLiteral("-u"), QStringLiteral("-q"), m_mountPoint});

    struct fuse_operations ops = {};
    ops.getattr  = op_getattr;
    ops.readdir  = op_readdir;
    ops.open     = op_open;
    ops.read     = op_read;
    ops.write    = op_write;
    ops.create   = op_create;
    ops.mkdir    = op_mkdir;
    ops.unlink   = op_unlink;
    ops.rmdir    = op_rmdir;
    ops.rename   = op_rename;
    ops.truncate = op_truncate;
    ops.release  = op_release;
    ops.statfs   = op_statfs;
    ops.init     = op_init;

    // libfuse3 removed "nonempty"; use only supported options.
    // Do NOT pass "-f" here — we drive fuse_loop() ourselves on a worker thread,
    // and foreground-mode is implicit for the high-level API when not using fuse_main().
    const char *argv[] = {
        "linuxicloud-daemon",
        "-o", "auto_unmount",
        "-o", "default_permissions",
        "-o", "fsname=linuxicloud",
        "-o", "subtype=icloud",
    };
    const int argc = sizeof(argv) / sizeof(argv[0]);
    struct fuse_args args = FUSE_ARGS_INIT(argc, const_cast<char **>(argv));

    m_fuse = fuse_new(&args, &ops, sizeof(ops), this);
    fuse_opt_free_args(&args);
    if (!m_fuse) {
        emit fuseError(QStringLiteral("fuse_new failed"));
        return false;
    }

    if (fuse_mount(m_fuse, m_mountPoint.toUtf8().constData()) != 0) {
        fuse_destroy(m_fuse);
        m_fuse = nullptr;
        emit fuseError(QStringLiteral("fuse_mount failed"));
        return false;
    }

    m_fuseThread = QThread::create([this]() {
        fuse_loop(m_fuse);
        m_mounted = false;
        QMetaObject::invokeMethod(this, [this]() { emit unmounted(); },
                                  Qt::QueuedConnection);
    });
    m_fuseThread->setObjectName(QStringLiteral("FuseLoop"));
    m_fuseThread->start();
    m_mounted = true;
    emit mounted();
    return true;
}

void FuseMount::unmount()
{
    if (m_fuse && m_mounted) {
        fuse_exit(m_fuse);
        if (m_fuseThread) {
            m_fuseThread->wait(5000);
            delete m_fuseThread;
            m_fuseThread = nullptr;
        }
        fuse_unmount(m_fuse);
        fuse_destroy(m_fuse);
        m_fuse = nullptr;
        m_mounted = false;
    }
}

bool FuseMount::isMounted() const
{
    return m_mounted;
}

// --- FUSE callbacks ---

void *FuseMount::op_init(struct fuse_conn_info *conn, struct fuse_config *cfg)
{
    Q_UNUSED(conn);
    cfg->use_ino = 0;
    cfg->entry_timeout = 1.0;
    cfg->attr_timeout = 1.0;
    cfg->negative_timeout = 1.0;
    return s_instance;
}

int FuseMount::op_getattr(const char *path, struct stat *stbuf, struct fuse_file_info *fi)
{
    Q_UNUSED(fi);
    if (!s_instance) return -EIO;

    memset(stbuf, 0, sizeof(struct stat));
    QString p = QString::fromUtf8(path);

    if (p == QStringLiteral("/")) {
        stbuf->st_mode = S_IFDIR | 0755;
        stbuf->st_nlink = 2;
        stbuf->st_uid = getuid();
        stbuf->st_gid = getgid();
        stbuf->st_atime = stbuf->st_mtime = stbuf->st_ctime = std::time(nullptr);
        return 0;
    }

    auto entry = s_instance->m_state->getEntry(p);
    if (!entry)
        return -ENOENT;

    stbuf->st_uid = getuid();
    stbuf->st_gid = getgid();
    stbuf->st_atime = stbuf->st_ctime = entry->mtime;
    stbuf->st_mtime = entry->mtime;

    if (entry->isFolder()) {
        stbuf->st_mode = S_IFDIR | 0755;
        stbuf->st_nlink = 2;
    } else {
        stbuf->st_mode = S_IFREG | 0644;
        stbuf->st_nlink = 1;
        stbuf->st_size = entry->size;
    }
    return 0;
}

int FuseMount::op_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
                           off_t offset, struct fuse_file_info *fi,
                           enum fuse_readdir_flags flags)
{
    Q_UNUSED(offset); Q_UNUSED(fi); Q_UNUSED(flags);
    if (!s_instance) return -EIO;

    filler(buf, ".", nullptr, 0, FUSE_FILL_DIR_PLUS);
    filler(buf, "..", nullptr, 0, FUSE_FILL_DIR_PLUS);

    QString p = QString::fromUtf8(path);
    auto children = s_instance->m_state->listChildren(p);

    for (const auto &child : children) {
        QString name = QFileInfo(child.path).fileName();
        filler(buf, name.toUtf8().constData(), nullptr, 0, FUSE_FILL_DIR_PLUS);
    }
    return 0;
}

int FuseMount::op_open(const char *path, struct fuse_file_info *fi)
{
    Q_UNUSED(fi);
    if (!s_instance) return -EIO;
    QString p = QString::fromUtf8(path);
    auto entry = s_instance->m_state->getEntry(p);
    if (!entry) return -ENOENT;
    if (entry->isFolder()) return -EISDIR;

    // Trigger hydration if needed
    if (!entry->hydrated)
        s_instance->m_engine->requestHydration(p);

    return 0;
}

int FuseMount::op_read(const char *path, char *buf, size_t size, off_t offset,
                        struct fuse_file_info *fi)
{
    Q_UNUSED(fi);
    if (!s_instance) return -EIO;
    QString p = QString::fromUtf8(path);
    qDebug() << "[FUSE.read] path=" << p << "size=" << size << "offset=" << offset;

    auto entry = s_instance->m_state->getEntry(p);
    if (!entry || entry->isFolder()) {
        qWarning() << "[FUSE.read] ENOENT for" << p;
        return -ENOENT;
    }

    QString local = cachePathFor(s_instance->m_cacheDir, p);
    if (local.isEmpty()) {
        qWarning() << "[FUSE.read] path escape blocked:" << p;
        return -EACCES;
    }

    QFile f(local);
    if (!f.exists()) {
        // CRITICAL: never hand back fake zeros. Apps reading checksums or
        // archives would silently consume the bogus content. Trigger
        // hydration and tell the caller to retry.
        qWarning() << "[FUSE.read] cache miss for unhydrated" << p << "— kicking hydration";
        s_instance->m_engine->requestHydration(p);
        return -EAGAIN;
    }

    if (!f.open(QIODevice::ReadOnly)) {
        qWarning() << "[FUSE.read] failed to open" << local << ":" << f.errorString();
        return -EIO;
    }

    if (!f.seek(offset)) {
        f.close();
        qWarning() << "[FUSE.read] seek failed at" << offset;
        return -EIO;
    }

    qint64 n = f.read(buf, size);
    f.close();
    qDebug() << "[FUSE.read] returned" << n << "bytes for" << p;
    return (int)n;
}

int FuseMount::op_write(const char *path, const char *buf, size_t size, off_t offset,
                         struct fuse_file_info *fi)
{
    Q_UNUSED(fi);
    if (!s_instance) return -EIO;
    QString p = QString::fromUtf8(path);
    qInfo() << "[FUSE.write] path=" << p << "size=" << size << "offset=" << offset;

    QString local = cachePathFor(s_instance->m_cacheDir, p);
    if (local.isEmpty()) {
        qWarning() << "[FUSE.write] path escape blocked:" << p;
        return -EACCES;
    }
    ensureParentDir(local);

    // Serialize concurrent writes/creates on the SAME path so two threads
    // can't both pick the Truncate branch and clobber each other.
    auto lock = s_instance->pathLock(p);
    QMutexLocker lk(lock.data());

    QFile f(local);
    QIODevice::OpenMode mode = QIODevice::ReadWrite;
    if (!f.exists())
        mode |= QIODevice::Truncate;
    if (!f.open(mode)) {
        qCritical() << "[FUSE.write] failed to open" << local << ":" << f.errorString();
        return -EIO;
    }

    if (!f.seek(offset)) {
        f.close();
        qCritical() << "[FUSE.write] seek failed at" << offset;
        return -EIO;
    }

    qint64 written = f.write(buf, size);
    f.flush();
    qint64 newSize = f.size();
    f.close();

    if (written < 0) {
        qCritical() << "[FUSE.write] write failed for" << p;
        return -EIO;
    }

    // Update SyncState: mark dirty + update size/mtime
    s_instance->m_state->markDirty(p, newSize, std::time(nullptr));
    qInfo() << "[FUSE.write] wrote" << written << "bytes to" << p
            << "(new size:" << newSize << "), marked DIRTY";
    return (int)written;
}

int FuseMount::op_create(const char *path, mode_t mode, struct fuse_file_info *fi)
{
    Q_UNUSED(mode); Q_UNUSED(fi);
    if (!s_instance) return -EIO;
    QString p = QString::fromUtf8(path);
    QString parent = QFileInfo(p).path();
    if (parent.isEmpty()) parent = QStringLiteral("/");
    qInfo() << "[FUSE.create] path=" << p << "parent=" << parent;

    QString local = cachePathFor(s_instance->m_cacheDir, p);
    if (local.isEmpty()) return -EACCES;
    ensureParentDir(local);

    auto lock = s_instance->pathLock(p);
    QMutexLocker lk(lock.data());

    QFile f(local);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qCritical() << "[FUSE.create] failed to create" << local << ":" << f.errorString();
        return -EIO;
    }
    f.close();

    // If a row already exists at this path (e.g. an unsynced tombstone from
    // a recent rm-then-touch), preserve its remote_* identifiers so the sync
    // engine knows to update / replace the existing iCloud item rather than
    // orphaning it.
    auto existing = s_instance->m_state->getEntry(p);

    DriveNode n;
    n.path = p;
    n.parentPath = parent;
    n.type = QStringLiteral("file");
    n.size = 0;
    n.mtime = std::time(nullptr);
    n.hydrated = true;
    n.dirty = true;
    if (existing) {
        n.remoteDrivewsid = existing->remoteDrivewsid;
        n.remoteDocwsid   = existing->remoteDocwsid;
        n.remoteEtag      = existing->remoteEtag;
        n.remoteZone      = existing->remoteZone;
        n.remoteShareId   = existing->remoteShareId;
    }
    s_instance->m_state->upsertEntry(n);
    qInfo() << "[FUSE.create] created and marked DIRTY:" << p
            << (existing ? "(re-creating over existing row)" : "");
    return 0;
}

int FuseMount::op_mkdir(const char *path, mode_t mode)
{
    Q_UNUSED(mode);
    if (!s_instance) return -EIO;
    QString p = QString::fromUtf8(path);
    QString parent = QFileInfo(p).path();
    if (parent.isEmpty()) parent = QStringLiteral("/");

    DriveNode n;
    n.path = p;
    n.parentPath = parent;
    n.type = QStringLiteral("folder");
    n.mtime = std::time(nullptr);
    n.hydrated = true;
    n.dirty = true;
    s_instance->m_state->upsertEntry(n);
    return 0;
}

int FuseMount::op_unlink(const char *path)
{
    if (!s_instance) return -EIO;
    QString p = QString::fromUtf8(path);
    qInfo() << "[FUSE.unlink] path=" << p;

    // Remove from local cache
    QString local = cachePathFor(s_instance->m_cacheDir, p);
    if (!local.isEmpty()) {
        QFile::remove(local);
    }
    s_instance->m_state->markTombstone(p);
    qInfo() << "[FUSE.unlink] marked TOMBSTONE:" << p;
    return 0;
}

int FuseMount::op_rmdir(const char *path)
{
    if (!s_instance) return -EIO;
    QString p = QString::fromUtf8(path);
    auto children = s_instance->m_state->listChildren(p);
    if (!children.isEmpty()) return -ENOTEMPTY;
    s_instance->m_state->markTombstone(p);
    return 0;
}

int FuseMount::op_rename(const char *from, const char *to, unsigned int flags)
{
    Q_UNUSED(flags);
    if (!s_instance) return -EIO;
    QString fromP = QString::fromUtf8(from);
    QString toP = QString::fromUtf8(to);
    qInfo() << "[FUSE.rename]" << fromP << "->" << toP;

    QString fromLocal = cachePathFor(s_instance->m_cacheDir, fromP);
    QString toLocal = cachePathFor(s_instance->m_cacheDir, toP);
    if (fromLocal.isEmpty() || toLocal.isEmpty()) {
        qWarning() << "[FUSE.rename] path escape blocked";
        return -EACCES;
    }

    // Move the mirror file/dir on disk if it exists. Use ::rename() so it works
    // for both files and directory trees in one syscall.
    QFileInfo fi(fromLocal);
    if (fi.exists()) {
        ensureParentDir(toLocal);
        // Remove a stale destination first (POSIX rename allows overwrite for files;
        // for safety we explicitly clear).
        QFileInfo dstFi(toLocal);
        if (dstFi.exists()) {
            if (dstFi.isDir())
                QDir(toLocal).removeRecursively();
            else
                QFile::remove(toLocal);
        }
        if (::rename(fromLocal.toUtf8().constData(), toLocal.toUtf8().constData()) != 0) {
            qCritical() << "[FUSE.rename] mirror rename failed:" << strerror(errno);
            return -errno;
        }
        qInfo() << "[FUSE.rename] mirror moved" << fromLocal << "->" << toLocal;
    }

    s_instance->m_state->renameTree(fromP, toP);
    return 0;
}

int FuseMount::op_truncate(const char *path, off_t size, struct fuse_file_info *fi)
{
    Q_UNUSED(fi);
    if (!s_instance) return -EIO;
    QString p = QString::fromUtf8(path);
    qInfo() << "[FUSE.truncate] path=" << p << "newSize=" << size;

    auto entry = s_instance->m_state->getEntry(p);

    // CRITICAL: refuse to truncate an unhydrated file. Otherwise we'd zero out
    // a 1 GB iCloud file by uploading an empty/sparse local mirror.
    // EAGAIN tells the caller to back off; we kick hydration in the meantime.
    if (entry && entry->isFile() && !entry->hydrated && entry->size > 0) {
        qWarning() << "[FUSE.truncate] REFUSED — file not hydrated yet:" << p
                   << "(remote size:" << entry->size << ")";
        s_instance->m_engine->requestHydration(p);
        return -EAGAIN;
    }

    QString local = cachePathFor(s_instance->m_cacheDir, p);
    if (local.isEmpty()) {
        qWarning() << "[FUSE.truncate] path escape blocked:" << p;
        return -EACCES;
    }
    ensureParentDir(local);

    QFile f(local);
    if (!f.exists()) {
        if (!f.open(QIODevice::WriteOnly)) {
            qCritical() << "[FUSE.truncate] failed to create" << local << ":" << f.errorString();
            return -EIO;
        }
        f.close();
    }
    if (!f.resize(size)) {
        qCritical() << "[FUSE.truncate] resize failed:" << f.errorString();
        return -EIO;
    }

    s_instance->m_state->markDirty(p, size, std::time(nullptr));
    qInfo() << "[FUSE.truncate] resized" << p << "to" << size << "bytes, marked DIRTY";
    return 0;
}

int FuseMount::op_release(const char *path, struct fuse_file_info *fi)
{
    Q_UNUSED(fi);
    if (!s_instance) return 0;
    QString p = QString::fromUtf8(path);
    qInfo() << "[FUSE.release] path=" << p << "(file closed)";

    auto entry = s_instance->m_state->getEntry(p);
    if (entry && entry->dirty) {
        qInfo() << "[FUSE.release] file is DIRTY — kicking immediate upload";
        // Queued invocation: don't block the FUSE worker thread waiting for the
        // upload tick to start, and don't do upload work on the FUSE thread.
        QMetaObject::invokeMethod(s_instance->m_engine, "forceSync", Qt::QueuedConnection);
    }
    return 0;
}

int FuseMount::op_statfs(const char *path, struct statvfs *stbuf)
{
    Q_UNUSED(path);
    memset(stbuf, 0, sizeof(struct statvfs));
    stbuf->f_bsize = 4096;
    stbuf->f_frsize = 4096;
    stbuf->f_namemax = 255;

    // Use the real quota from Apple if the daemon has fetched it; otherwise
    // fall back to the 5 GB free-tier so `df`/`cp` don't return ENOSPC for
    // sane uploads on the free plan.
    qint64 total = 5LL * 1024 * 1024 * 1024;
    qint64 used  = 0;
    if (s_instance && s_instance->m_engine) {
        qint64 srvT = s_instance->m_engine->serverStorageTotal();
        qint64 srvU = s_instance->m_engine->serverStorageUsed();
        if (srvT > 0)  total = srvT;
        if (srvU >= 0) used  = srvU;
    }
    qint64 free = qMax((qint64)0, total - used);
    stbuf->f_blocks = total / stbuf->f_frsize;
    stbuf->f_bfree  = free  / stbuf->f_frsize;
    stbuf->f_bavail = stbuf->f_bfree;
    return 0;
}

} // namespace LinuxICloud
