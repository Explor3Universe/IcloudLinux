// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "trashfolder.h"

#include <thread>

struct fuse;

namespace icloud {

struct Handle;

// The library as a folder on this computer, through FUSE.
class Mount
{
public:
    Mount(Library &library, ContentCache &cache, const QString &trashDirectory);
    ~Mount();

    // Someone unmounted the folder, or stop() did. Comes from another thread;
    // stop() still has to be called.
    std::function<void()> onEnded;

    Result<void> start(const QString &path);
    void stop();
    bool active() const { return m_fuse != nullptr; }
    bool connected() const; // false once the folder has been unmounted
    QString path() const { return m_path; }

    void setStorage(qint64 used, qint64 total);

    struct Operations;

private:
    friend struct Operations;

    Library &m_library;
    ContentCache &m_cache;
    TrashFolder m_trash;
    QString m_path;
    std::mutex m_lifecycle;
    std::atomic<fuse *> m_fuse = nullptr;
    std::atomic_bool m_stopping = false;
    std::thread m_loop;
    std::mutex m_handlesMutex;
    QSet<Handle *> m_handles;
    std::atomic<qint64> m_used = 0;
    std::atomic<qint64> m_total = 0;
};

} // namespace icloud
