#pragma once

#include <QObject>
#include <QThread>
#include <QHash>
#include <QMutex>
#include <QSharedPointer>
#include <QString>

#define FUSE_USE_VERSION 35
#include <fuse3/fuse.h>

namespace LinuxICloud {

class SyncState;
class SyncEngine;

class FuseMount : public QObject
{
    Q_OBJECT
public:
    explicit FuseMount(const QString &mountPoint, const QString &cacheDir,
                       SyncState *state, SyncEngine *engine, QObject *parent = nullptr);
    ~FuseMount() override;

    bool mount();
    void unmount();
    bool isMounted() const;
    QString mountPoint() const { return m_mountPoint; }

signals:
    void mounted();
    void unmounted();
    void fuseError(const QString &error);

private:
    // FUSE callbacks (static -> dispatch to singleton)
    static int op_getattr(const char *path, struct stat *stbuf, struct fuse_file_info *fi);
    static int op_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
                          off_t offset, struct fuse_file_info *fi, enum fuse_readdir_flags flags);
    static int op_open(const char *path, struct fuse_file_info *fi);
    static int op_read(const char *path, char *buf, size_t size, off_t offset,
                       struct fuse_file_info *fi);
    static int op_write(const char *path, const char *buf, size_t size, off_t offset,
                        struct fuse_file_info *fi);
    static int op_create(const char *path, mode_t mode, struct fuse_file_info *fi);
    static int op_mkdir(const char *path, mode_t mode);
    static int op_unlink(const char *path);
    static int op_rmdir(const char *path);
    static int op_rename(const char *from, const char *to, unsigned int flags);
    static int op_truncate(const char *path, off_t size, struct fuse_file_info *fi);
    static int op_release(const char *path, struct fuse_file_info *fi);
    static int op_statfs(const char *path, struct statvfs *stbuf);
    static void *op_init(struct fuse_conn_info *conn, struct fuse_config *cfg);

    QString m_mountPoint;
    QString m_cacheDir;     // local mirror cache root
    SyncState *m_state;
    SyncEngine *m_engine;
    QThread *m_fuseThread = nullptr;
    struct fuse *m_fuse = nullptr;
    bool m_mounted = false;

    // Per-path mutex to serialize concurrent op_write/op_create on same path,
    // so two threads can't both Truncate-open and clobber each other's bytes.
    QHash<QString, QSharedPointer<QMutex>> m_pathLocks;
    QMutex m_pathLocksMutex;
    QSharedPointer<QMutex> pathLock(const QString &path);

    // Singleton for FUSE callback dispatch
    static FuseMount *s_instance;
};

} // namespace LinuxICloud
