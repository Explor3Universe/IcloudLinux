// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cloud/drive.h"

#include <QDir>
#include <QHash>
#include <QThreadPool>

#include <condition_variable>
#include <mutex>

namespace icloud {

// Asked now and then while something blocks; true gives up.
using Interrupted = std::function<bool()>;

// One version of one file, fetched from iCloud block by block as it is read.
// A film starts playing long before it is here in full, and what nobody looks
// at is never downloaded.
class CachedFile : public std::enable_shared_from_this<CachedFile>
{
public:
    CachedFile(DriveApi &drive, HttpClient &http, QThreadPool &pool, Item item, QString path);
    ~CachedFile();

    qint64 size() const { return m_size; }
    // For packages, whose real size only the download host knows.
    Result<void> resolveSize();

    Result<qint64> read(char *buffer, qint64 size, qint64 offset, qint64 readAhead,
                        const Interrupted &interrupted);
    // The whole file; returns where it is on the disk.
    Result<QString> fetchAll(const Interrupted &interrupted,
                             const std::function<void(qint64)> &progress = {});

    // Fetching ahead stops when the last reader leaves. Returns whether the
    // file has grown on the disk since the last time.
    void attach();
    bool detach();
    bool complete() const;

private:
    enum BlockState : quint8 { Missing, Fetching, Ready };

    bool openLocked();
    void scheduleLocked(qsizetype first, qsizetype last);
    void fetch(qsizetype first, qsizetype last, const CancelPtr &cancel);
    Result<QByteArray> address(bool renew);
    Result<void> waitLocked(std::unique_lock<std::mutex> &lock, qsizetype first, qsizetype last,
                            const Interrupted &interrupted);
    void finishLocked();

    DriveApi &m_drive;
    HttpClient &m_http;
    QThreadPool &m_pool;
    const Item m_item;
    const QString m_path;
    std::atomic<qint64> m_size;

    mutable std::mutex m_mutex;
    std::condition_variable m_arrived;
    std::vector<BlockState> m_blocks;
    qsizetype m_ready = 0;
    std::optional<Error> m_error;
    int m_readers = 0;
    bool m_grown = false;
    CancelPtr m_cancel = std::make_shared<CancelToken>();
    int m_fd = -1;

    std::mutex m_addressMutex;
    QByteArray m_address;
    QByteArray m_signature;
    std::chrono::steady_clock::time_point m_addressUntil;
};

// Someone reading a CachedFile. Notices sequential reading and then fetches
// ahead in growing steps.
class Reader
{
public:
    explicit Reader(std::shared_ptr<CachedFile> file) : m_file(std::move(file)) { m_file->attach(); }
    Result<qint64> read(char *buffer, qint64 size, qint64 offset, const Interrupted &interrupted);
    CachedFile &file() { return *m_file; }

private:
    std::shared_ptr<CachedFile> m_file;
    std::mutex m_mutex;
    qint64 m_next = 0;
    qint64 m_ahead = 0;
};

class ContentCache
{
public:
    ContentCache(DriveApi &drive, HttpClient &http, const QString &directory, qint64 limit);
    ~ContentCache();

    std::shared_ptr<Reader> open(const Item &item);
    // Takes over a file that has just been uploaded, so that reading it again
    // needs no download.
    void adopt(const Item &item, const QString &file);

    qint64 usedBytes() const;
    void setLimit(qint64 bytes);
    void clear();

private:
    std::shared_ptr<CachedFile> file(const Item &item);
    QString pathFor(const Item &item) const;
    void trim();

    DriveApi &m_drive;
    HttpClient &m_http;
    QDir m_directory;
    std::atomic<qint64> m_limit;
    std::mutex m_mutex;
    QHash<QString, std::weak_ptr<CachedFile>> m_open;
    // Programs like to open a file several times in a row: to find out what it
    // is, to preview it, to show it. Partly fetched files wait for that.
    QList<std::shared_ptr<CachedFile>> m_recent;
    QThreadPool m_pool;
};

} // namespace icloud
