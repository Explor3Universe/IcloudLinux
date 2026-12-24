// SPDX-License-Identifier: GPL-3.0-or-later
#include "contentcache.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QLoggingCategory>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace icloud {

Q_LOGGING_CATEGORY(lcCache, "linuxicloud.cache", QtInfoMsg)

namespace {

constexpr qint64 kBlock = 1 << 20;
// One request asks for at most this many blocks; more run side by side.
constexpr qsizetype kBlocksPerRequest = 8;
constexpr qint64 kFirstAhead = 2 * kBlock;
constexpr qint64 kMaxAhead = 32 * kBlock;
constexpr int kParallelRequests = 6;
constexpr qsizetype kRecentFiles = 16;
constexpr int kAttempts = 4;
// Apple signs download addresses for an hour.
constexpr auto kAddressLifetime = 50min;
constexpr auto kReadTimeout = 90s;
// How long reading outlasts a lost connection.
constexpr auto kReadGrace = 60s;

const QString kPartial = u".part"_s;

qsizetype blockCount(qint64 size)
{
    return qsizetype((size + kBlock - 1) / kBlock);
}

} // namespace

CachedFile::CachedFile(DriveApi &drive, HttpClient &http, QThreadPool &pool, Item item, QString path)
    : m_drive(drive)
    , m_http(http)
    , m_pool(pool)
    , m_item(std::move(item))
    , m_path(std::move(path))
    , m_size(m_item.size)
{
    m_fd = ::open(QFile::encodeName(m_path).constData(), O_RDONLY | O_CLOEXEC);
    struct stat info;
    if (m_fd >= 0 && ::fstat(m_fd, &info) == 0) {
        m_size = info.st_size;
        m_blocks.assign(size_t(blockCount(m_size)), Ready);
        m_ready = qsizetype(m_blocks.size());
        ::futimens(m_fd, nullptr); // recently used
    } else {
        m_blocks.assign(size_t(blockCount(m_size)), Missing);
    }
}

CachedFile::~CachedFile()
{
    if (m_fd >= 0)
        ::close(m_fd);
    if (!complete())
        QFile::remove(m_path + kPartial);
}

bool CachedFile::complete() const
{
    std::lock_guard lock(m_mutex);
    return m_fd >= 0 && m_ready == qsizetype(m_blocks.size());
}

bool CachedFile::openLocked()
{
    if (m_fd >= 0)
        return true;
    m_fd = ::open(QFile::encodeName(m_path + kPartial).constData(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC,
                  0600);
    if (m_fd < 0 || ::ftruncate(m_fd, m_size) != 0) {
        m_error = Error{.code = Errc::Io, .message = u"Cannot write to the cache: %1"_s.arg(qt_error_string())};
        return false;
    }
    if (m_blocks.empty())
        finishLocked();
    return true;
}

void CachedFile::finishLocked()
{
    // The descriptor stays valid under the new name.
    if (::rename(QFile::encodeName(m_path + kPartial).constData(), QFile::encodeName(m_path).constData()) != 0)
        qCWarning(lcCache) << "Cannot keep" << m_path << qt_error_string();
}

Result<QByteArray> CachedFile::address(bool renew)
{
    std::lock_guard lock(m_addressMutex);
    const auto now = std::chrono::steady_clock::now();
    if (renew || m_address.isEmpty() || now >= m_addressUntil) {
        auto download = m_drive.download(m_item);
        if (!download)
            return fail(download.error());
        // The blocks we have and the blocks to come have to be of one version.
        if (!m_signature.isEmpty() && download->signature != m_signature)
            return fail(Errc::Changed, u"The file has changed in iCloud"_s);
        m_signature = download->signature;
        m_address = download->url;
        m_addressUntil = now + kAddressLifetime;
    }
    return m_address;
}

Result<void> CachedFile::resolveSize()
{
    if (complete())
        return {};
    auto download = m_drive.download(m_item);
    if (!download)
        return fail(download.error());
    if (!download->package)
        return {};

    HttpRequest probe;
    probe.url = download->url;
    probe.range = "0-0";
    auto response = m_http.perform(probe);
    if (!response)
        return fail(response.error());
    const qint64 size = response->totalSize();
    if (!response->ok() || size <= 0)
        return fail(Errc::Protocol, u"The size of the package is unknown"_s);

    std::lock_guard lock(m_mutex);
    if (m_ready == 0 && m_fd < 0) {
        m_size = size;
        m_blocks.assign(size_t(blockCount(size)), Missing);
    }
    return {};
}

void CachedFile::scheduleLocked(qsizetype first, qsizetype last)
{
    last = std::min(last, qsizetype(m_blocks.size()) - 1);
    for (qsizetype block = first; block <= last;) {
        if (m_blocks[size_t(block)] != Missing) {
            ++block;
            continue;
        }
        qsizetype end = block;
        while (end + 1 <= last && end + 1 - block < kBlocksPerRequest && m_blocks[size_t(end + 1)] == Missing)
            ++end;
        for (qsizetype i = block; i <= end; ++i)
            m_blocks[size_t(i)] = Fetching;
        m_pool.start([self = shared_from_this(), block, end, cancel = m_cancel] {
            self->fetch(block, end, cancel);
        });
        block = end + 1;
    }
}

void CachedFile::fetch(qsizetype first, qsizetype last, const CancelPtr &cancel)
{
    const qint64 end = std::min<qint64>((last + 1) * kBlock, m_size);
    qint64 position = first * kBlock;
    Error error{.code = Errc::Network};
    bool renewAddress = false;

    qint64 reached = position;
    for (int attempt = 0; attempt < kAttempts && position < end; ++attempt) {
        if (position > reached) {
            reached = position; // slowly, but it gets there
            attempt = 1;
        }
        if (attempt > 0)
            m_http.pause(std::chrono::milliseconds(250 << attempt));
        // A program in the middle of a file rather waits than fails.
        if (!m_http.awaitConnection(kReadGrace, cancel) && !cancel->cancelled()) {
            error = {.code = Errc::Network, .message = u"no connection"_s};
            break;
        }
        if (cancel->cancelled()) {
            error = {.code = Errc::Cancelled, .message = u"cancelled"_s};
            break;
        }
        auto url = address(renewAddress);
        if (!url) {
            error = url.error();
            if (!error.transient())
                break;
            continue;
        }
        renewAddress = false;

        HttpRequest request;
        request.url = *url;
        request.range = QByteArray::number(position) + '-' + QByteArray::number(end - 1);
        request.timeout = {};
        request.cancel = cancel;
        bool otherVersion = false;
        request.sink = [&](const HttpResponse &head, const char *data, qsizetype size) {
            otherVersion = head.totalSize() != m_size;
            if (otherVersion || (head.status != 206 && position > 0))
                return false;
            if (position + size > end || ::pwrite(m_fd, data, size_t(size), position) != size)
                return false;
            const qint64 before = position / kBlock;
            position += size;
            const qint64 done = position == end ? last + 1 : position / kBlock;
            if (done > before) {
                std::lock_guard lock(m_mutex);
                for (qint64 block = before; block < done; ++block) {
                    m_blocks[size_t(block)] = Ready;
                    ++m_ready;
                }
                m_grown = true;
                m_error.reset();
                if (m_ready == qsizetype(m_blocks.size()))
                    finishLocked();
                m_arrived.notify_all();
            }
            return true;
        };
        auto response = m_http.perform(request);
        if (otherVersion) {
            error = {.code = Errc::Changed, .message = u"The file has changed in iCloud"_s};
            break;
        }
        if (!response) {
            error = response.error();
            if (!error.transient())
                break;
        } else if (response->status == 403 || response->status == 404 || response->status == 410) {
            error = {.code = Errc::NotFound, .message = u"The download address has expired"_s};
            renewAddress = true;
        } else if (!response->ok()) {
            error = errorFromResponse(*response);
        }
    }

    if (position < end) {
        if (error.code != Errc::Cancelled)
            qCWarning(lcCache) << "Cannot read" << m_item.name << ":" << error.message;
        std::lock_guard lock(m_mutex);
        for (qsizetype block = qsizetype(position / kBlock); block <= last; ++block)
            m_blocks[size_t(block)] = Missing;
        m_error = error;
        m_arrived.notify_all();
    }
}

Result<void> CachedFile::waitLocked(std::unique_lock<std::mutex> &lock, qsizetype first, qsizetype last,
                                    const Interrupted &interrupted)
{
    const auto deadline = std::chrono::steady_clock::now() + kReadTimeout;
    const auto ready = [&] {
        return std::all_of(m_blocks.begin() + first, m_blocks.begin() + last + 1,
                           [](BlockState state) { return state == Ready; });
    };
    while (!ready()) {
        const bool missing = std::any_of(m_blocks.begin() + first, m_blocks.begin() + last + 1,
                                         [](BlockState state) { return state == Missing; });
        if (missing) {
            // A cancelled fetch belonged to an earlier reader; start over.
            if (m_error && m_error->code != Errc::Cancelled)
                return fail(*m_error);
            m_error.reset();
            scheduleLocked(first, last);
        }
        m_arrived.wait_for(lock, 200ms);
        if (interrupted && interrupted())
            return fail(Errc::Cancelled, u"interrupted"_s);
        if (std::chrono::steady_clock::now() > deadline)
            return fail(Errc::Network, u"iCloud does not answer"_s);
    }
    return {};
}

Result<qint64> CachedFile::read(char *buffer, qint64 size, qint64 offset, qint64 readAhead,
                                const Interrupted &interrupted)
{
    size = std::min(size, m_size - offset);
    if (size <= 0)
        return 0;
    {
        std::unique_lock lock(m_mutex);
        if (m_ready != qsizetype(m_blocks.size()) || m_fd < 0) {
            m_error.reset();
            if (!openLocked())
                return fail(*m_error);
            const auto first = qsizetype(offset / kBlock);
            const auto last = qsizetype((offset + size - 1) / kBlock);
            scheduleLocked(first, last);
            // Ask for the next stretch while half of the current one is still
            // ahead, and in one go rather than block by block.
            const auto wanted = last + qsizetype(readAhead / kBlock);
            auto known = last;
            while (known + 1 < qsizetype(m_blocks.size()) && m_blocks[size_t(known + 1)] != Missing)
                ++known;
            if (known - last <= (wanted - last) / 2)
                scheduleLocked(known + 1, wanted);

            if (auto arrived = waitLocked(lock, first, last, interrupted); !arrived)
                return fail(arrived.error());
        }
    }
    const ssize_t got = ::pread(m_fd, buffer, size_t(size), offset);
    if (got < 0)
        return fail(Errc::Io, qt_error_string());
    return got;
}

Result<QString> CachedFile::fetchAll(const Interrupted &interrupted,
                                     const std::function<void(qint64)> &progress)
{
    std::unique_lock lock(m_mutex);
    if (!openLocked())
        return fail(*m_error);
    m_error.reset();
    const auto count = qsizetype(m_blocks.size());
    // A stretch at a time, so that someone reading elsewhere in the file is not
    // stuck behind all of it.
    constexpr qsizetype kStretch = 4 * kBlocksPerRequest;
    for (qsizetype block = 0; block < count; block += kBlocksPerRequest) {
        scheduleLocked(block, block + kStretch - 1);
        const qsizetype last = std::min(block + kBlocksPerRequest, count) - 1;
        if (auto arrived = waitLocked(lock, block, last, interrupted); !arrived)
            return fail(arrived.error());
        if (progress)
            progress(std::min<qint64>(m_size, (last + 1) * kBlock));
    }
    return m_path;
}

void CachedFile::attach()
{
    std::lock_guard lock(m_mutex);
    ++m_readers;
    if (m_cancel->cancelled())
        m_cancel = std::make_shared<CancelToken>();
}

bool CachedFile::detach()
{
    std::lock_guard lock(m_mutex);
    if (--m_readers == 0)
        m_cancel->cancel();
    return std::exchange(m_grown, false);
}

Result<qint64> Reader::read(char *buffer, qint64 size, qint64 offset, const Interrupted &interrupted)
{
    qint64 ahead = 0;
    {
        // The kernel sends reads from several threads, slightly out of order.
        std::lock_guard lock(m_mutex);
        const bool sequential = std::abs(offset - m_next) <= kBlock;
        if (!sequential)
            m_ahead = 0;
        else if (offset + size > m_next && offset > 0)
            m_ahead = std::clamp(m_ahead + size * 4, kFirstAhead, kMaxAhead);
        m_next = sequential ? std::max(m_next, offset + size) : offset + size;
        ahead = m_ahead;
    }
    return m_file->read(buffer, size, offset, ahead, interrupted);
}

ContentCache::ContentCache(DriveApi &drive, HttpClient &http, const QString &directory, qint64 limit)
    : m_drive(drive), m_http(http), m_directory(directory), m_limit(limit)
{
    m_directory.mkpath(u"."_s);
    QFile::setPermissions(m_directory.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    m_pool.setMaxThreadCount(kParallelRequests);
    // Left behind by a crash: nobody knows which blocks are good.
    for (const QString &name : m_directory.entryList({u"*"_s + kPartial}, QDir::Files))
        m_directory.remove(name);
}

ContentCache::~ContentCache()
{
    m_pool.clear();
    m_pool.waitForDone();
}

QString ContentCache::pathFor(const Item &item) const
{
    // The etag also changes with a rename. The date and the size only change
    // with the contents.
    const QString key = item.document + u'|' + QString::number(item.modified) + u'|' + QString::number(item.size);
    return m_directory.filePath(
        QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex()));
}

std::shared_ptr<CachedFile> ContentCache::file(const Item &item)
{
    const QString path = pathFor(item);
    std::shared_ptr<CachedFile> dropped; // outlives the lock: closing takes time
    std::lock_guard lock(m_mutex);
    auto file = m_open.value(path).lock();
    if (!file) {
        file = std::make_shared<CachedFile>(m_drive, m_http, m_pool, item, path);
        m_open.insert(path, file);
    }
    m_recent.removeOne(file);
    m_recent.append(file);
    if (m_recent.size() > kRecentFiles)
        dropped = m_recent.takeFirst();
    return file;
}

std::shared_ptr<Reader> ContentCache::open(const Item &item)
{
    return std::shared_ptr<Reader>(new Reader(file(item)), [this](Reader *reader) {
        const bool grown = reader->file().detach();
        delete reader;
        if (grown)
            trim();
    });
}

void ContentCache::adopt(const Item &item, const QString &file)
{
    const QString path = pathFor(item);
    if (::rename(QFile::encodeName(file).constData(), QFile::encodeName(path).constData()) != 0) {
        // Different filesystems. The contents can be downloaded again.
        QFile::remove(file);
    }
    trim();
}

qint64 ContentCache::usedBytes() const
{
    qint64 used = 0;
    for (const QFileInfo &info : m_directory.entryInfoList(QDir::Files)) {
        struct stat details;
        if (::stat(QFile::encodeName(info.filePath()).constData(), &details) == 0)
            used += details.st_blocks * 512;
    }
    return used;
}

void ContentCache::setLimit(qint64 bytes)
{
    m_limit = bytes;
    trim();
}

void ContentCache::trim()
{
    qint64 excess = usedBytes() - m_limit;
    if (excess <= 0)
        return;
    std::lock_guard lock(m_mutex);
    m_recent.clear();
    m_open.removeIf([](const auto &entry) { return entry.value().expired(); });
    for (const QFileInfo &info : m_directory.entryInfoList(QDir::Files, QDir::Time | QDir::Reversed)) {
        if (excess <= 0)
            break;
        if (info.fileName().endsWith(kPartial) || m_open.contains(info.filePath()))
            continue;
        if (QFile::remove(info.filePath()))
            excess -= info.size();
    }
}

void ContentCache::clear()
{
    std::lock_guard lock(m_mutex);
    m_recent.clear();
    m_open.removeIf([](const auto &entry) { return entry.value().expired(); });
    for (const QFileInfo &info : m_directory.entryInfoList(QDir::Files)) {
        if (!m_open.contains(info.filePath()) && !info.fileName().endsWith(kPartial))
            QFile::remove(info.filePath());
    }
}

} // namespace icloud
