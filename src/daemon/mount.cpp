// SPDX-License-Identifier: GPL-3.0-or-later
#define FUSE_USE_VERSION 312

#include "mount.h"

#include "names.h"

#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QProcess>
#include <QScopeGuard>
#include <QStringDecoder>

#include <dirent.h>
#include <fcntl.h>
#include <fuse3/fuse.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace icloud {

Q_LOGGING_CATEGORY(lcMount, "linuxicloud.mount", QtInfoMsg)

// One open file. It belongs to the file it was opened as, whatever that file
// is called later and whatever is put in its place.
struct Handle {
    NodePtr node;
    Item item; // the version the reader is for
    unsigned ownVersion = 0;
    std::shared_ptr<Reader> reader;
    DraftPtr draft;
    Draft::DescriptorPtr contents; // of the draft
    bool writing = false; // holds the draft open
    bool append = false;
    bool package = false;
    std::atomic_bool started = false; // some of it has been handed out
    int fd = -1; // a plain file in the trash folder
    std::mutex mutex;

    ~Handle()
    {
        if (fd >= 0)
            ::close(fd);
    }
};

namespace {

// How long the kernel may take a name for granted. Everything else it asks
// for every time: the answers come from memory, and a file can grow on another
// device at any moment.
constexpr double kNameSeconds = 1;
// Most of them wait for the network, and must not keep others from local files.
constexpr unsigned kWorkers = 64;
// Any signal interrupts a request, even one the program ignores. Only a wait
// that has lasted this long already is given up for it.
constexpr auto kPatience = std::chrono::milliseconds(1500);

Handle *handleOf(const fuse_file_info *info)
{
    return info ? reinterpret_cast<Handle *>(info->fh) : nullptr;
}

thread_local std::chrono::steady_clock::time_point requestStarted;
thread_local const std::atomic_bool *requestPointless = nullptr;

const Interrupted interrupted = [] {
    return *requestPointless
        || (std::chrono::steady_clock::now() - requestStarted > kPatience && fuse_interrupted() != 0);
};


// Names in other encodings all turn into the same question marks, and one file
// would take the place of the other.
bool decode(const char *raw, QString *path)
{
    QStringDecoder decoder(QStringDecoder::Utf8);
    *path = decoder(QByteArrayView(raw));
    return !decoder.hasError();
}

int failure(const Error &error)
{
    if (error.code != Errc::NotFound && error.code != Errc::Cancelled)
        qCInfo(lcMount) << error.name() << error.message;
    return -error.toErrno();
}

int check(int result)
{
    return result < 0 ? -errno : result;
}

void describe(struct stat *out, bool folder, qint64 size, qint64 modified)
{
    *out = {};
    out->st_mode = folder ? S_IFDIR | 0700 : S_IFREG | 0600;
    out->st_nlink = folder ? 2 : 1;
    out->st_uid = ::getuid();
    out->st_gid = ::getgid();
    out->st_size = folder ? 0 : size;
    out->st_blksize = 1 << 20;
    out->st_blocks = (out->st_size + 511) / 512;
    out->st_mtime = out->st_ctime = out->st_atime = modified;
}

void describe(struct stat *out, const Entry &entry)
{
    describe(out, entry.item.isFolder(), entry.size(), entry.modified());
}

// The number of the connection behind our mount, as in
// /sys/fs/fuse/connections. Asks the kernel's list and not the folder: that
// question would come to ourselves, maybe with nobody left to answer it.
std::optional<int> connectionOf(const QString &path)
{
    QByteArray escaped = QFile::encodeName(path);
    escaped.replace('\\', "\\134").replace(' ', "\\040").replace('\t', "\\011").replace('\n', "\\012");
    QFile mounts(u"/proc/self/mountinfo"_s);
    if (!mounts.open(QIODevice::ReadOnly))
        return {};
    std::optional<int> found;
    for (const QByteArray &line : mounts.readAll().split('\n')) {
        // "36 35 0:59 / /home/me/iCloud rw,nosuid - fuse.linuxicloud iCloud rw"
        const QByteArrayList fields = line.split(' ');
        if (fields.value(4) == escaped && line.contains(" - fuse.linuxicloud "))
            found = fields[2].split(':').value(1).toInt();
    }
    return found;
}

// Documents of Apple's own applications may be folders in disguise.
bool mayBePackage(const QString &name)
{
    static const QSet<QString> suffixes{u"pages"_s, u"numbers"_s, u"key"_s, u"band"_s, u"rtfd"_s,
                                        u"logicx"_s, u"playground"_s, u"xcodeproj"_s, u"app"_s};
    return suffixes.contains(QFileInfo(name).suffix().toLower());
}

} // namespace

struct Mount::Operations {
    // Every request goes through here first.
    static Mount &mount()
    {
        Mount &m = *static_cast<Mount *>(fuse_get_context()->private_data);
        requestStarted = std::chrono::steady_clock::now();
        requestPointless = &m.m_stopping;
        return m;
    }

    static QString split(const QString &path, QString *name)
    {
        const qsizetype slash = path.lastIndexOf(u'/');
        *name = path.sliced(slash + 1).normalized(QString::NormalizationForm_C);
        return slash > 0 ? path.first(slash) : u"/"_s;
    }

    static QByteArray local(const Mount &m, const QString &path)
    {
        return QFile::encodeName(m.m_trash.localPath(path));
    }

    static void *init(fuse_conn_info *connection, fuse_config *config)
    {
        config->entry_timeout = kNameSeconds;
        config->attr_timeout = 0;
        config->negative_timeout = 0;
        config->hard_remove = 1; // open files outlive their name here, too,
        config->nullpath_ok = 1; // and then come without a path
        config->intr = 1; // see kPatience
        fuse_set_feature_flag(connection, FUSE_CAP_ATOMIC_O_TRUNC);
        connection->max_readahead = 1 << 20;
        connection->max_background = kWorkers;
        return fuse_get_context()->private_data;
    }

    static int getattr(const char *rawPath, struct stat *out, fuse_file_info *info)
    {
        Mount &m = mount();
        if (Handle *handle = handleOf(info)) {
            if (handle->fd >= 0)
                return check(::fstat(handle->fd, out));
            std::lock_guard lock(handle->mutex);
            if (handle->writing || !handle->node) {
                describe(out, false, handle->draft ? handle->draft->size.load() : handle->item.size,
                         handle->draft ? handle->draft->modified.load() : handle->item.modified);
                return 0;
            }
            const Entry entry = m.m_library.look(handle->node);
            describe(out, false, handle->package && handle->reader ? handle->reader->file().size() : entry.size(),
                     entry.modified());
            return 0;
        }
        QString path;
        if (!decode(rawPath, &path))
            return -ENOENT;
        if (m.m_trash.contains(path)) {
            const auto item = m.m_trash.item(path);
            if (!item)
                return failure(item.error());
            if (!*item)
                return check(::lstat(local(m, path).constData(), out));
            describe(out, (*item)->isFolder(), (*item)->size, (*item)->modified);
            return 0;
        }
        const auto entry = m.m_library.find(path, interrupted);
        if (!entry)
            return failure(entry.error());
        describe(out, *entry);
        return 0;
    }

    static int opendir(const char *rawPath, fuse_file_info *info)
    {
        auto path = std::make_unique<QString>();
        if (!decode(rawPath, path.get()))
            return -ENOENT;
        info->fh = reinterpret_cast<uint64_t>(path.release());
        return 0;
    }

    static int releasedir(const char *, fuse_file_info *info)
    {
        delete reinterpret_cast<QString *>(info->fh);
        return 0;
    }

    static int readdir(const char *, void *buffer, fuse_fill_dir_t fill, off_t, fuse_file_info *info,
                       fuse_readdir_flags)
    {
        Mount &m = mount();
        const QString path = *reinterpret_cast<const QString *>(info->fh);
        fill(buffer, ".", nullptr, 0, fuse_fill_dir_flags(0));
        fill(buffer, "..", nullptr, 0, fuse_fill_dir_flags(0));

        if (m.m_trash.contains(path)) {
            const auto item = m.m_trash.item(path);
            if (!item)
                return failure(item.error());
            if (*item) {
                const auto inside = m.m_trash.inside(path);
                if (!inside)
                    return failure(inside.error());
                for (const auto &[name, item] : *inside)
                    fill(buffer, name.toUtf8().constData(), nullptr, 0, fuse_fill_dir_flags(0));
                return 0;
            }
            if (m.m_trash.isFilesFolder(path)) {
                m.m_trash.refresh();
                for (const QString &name : m.m_trash.itemNames())
                    fill(buffer, name.toUtf8().constData(), nullptr, 0, fuse_fill_dir_flags(0));
            }
            DIR *directory = ::opendir(local(m, path).constData());
            if (!directory)
                return -errno;
            while (const dirent *item = ::readdir(directory)) {
                const QByteArrayView name(item->d_name);
                if (name != "." && name != ".." && name != "items.json")
                    fill(buffer, item->d_name, nullptr, 0, fuse_fill_dir_flags(0));
            }
            ::closedir(directory);
            return 0;
        }

        const auto folder = m.m_library.find(path, interrupted);
        if (!folder)
            return failure(folder.error());
        const auto children = m.m_library.children(folder->item.id, Library::Recent, interrupted);
        if (!children)
            return failure(children.error());
        for (const Entry &entry : *children) {
            struct stat details;
            describe(&details, entry);
            fill(buffer, entry.name.toUtf8().constData(), &details, 0, FUSE_FILL_DIR_PLUS);
        }
        return 0;
    }

    // ── Open files ──────────────────────────────────────────────────────

    static int finish(Mount &m, std::unique_ptr<Handle> handle, fuse_file_info *info)
    {
        std::lock_guard lock(m.m_handlesMutex);
        m.m_handles.insert(handle.get());
        info->fh = reinterpret_cast<uint64_t>(handle.release());
        return 0;
    }

    static void show(Mount &m, Handle &handle, const Entry &entry)
    {
        handle.draft = entry.draft;
        handle.contents = entry.draft ? entry.draft->open() : nullptr;
        handle.item = entry.item;
        handle.ownVersion = entry.ownVersion;
        handle.reader = handle.contents ? nullptr : m.m_cache.open(entry.item);
    }

    static int open(const char *rawPath, fuse_file_info *info)
    {
        Mount &m = mount();
        QString path;
        if (!decode(rawPath, &path))
            return -ENOENT;
        auto handle = std::make_unique<Handle>();

        if (m.m_trash.contains(path)) {
            const auto item = m.m_trash.item(path);
            if (!item)
                return failure(item.error());
            if (*item) {
                if ((info->flags & O_ACCMODE) != O_RDONLY)
                    return -EROFS;
                handle->item = **item;
                handle->reader = m.m_cache.open(**item);
                return finish(m, std::move(handle), info);
            }
            handle->fd = ::open(local(m, path).constData(), info->flags & ~(O_CREAT | O_EXCL), 0600);
            return handle->fd < 0 ? -errno : finish(m, std::move(handle), info);
        }

        const auto found = m.m_library.find(path, interrupted);
        if (!found)
            return failure(found.error());
        if (found->item.isFolder())
            return -EISDIR;
        handle->node = found->node;
        handle->append = info->flags & O_APPEND;
        if (info->flags & O_TRUNC) {
            if (const int error = startWriting(m, *handle, true))
                return -error;
            return finish(m, std::move(handle), info);
        }
        const auto entry = m.m_library.current(found->node, interrupted);
        if (!entry)
            return failure(entry.error());
        show(m, *handle, *entry);
        if (handle->reader && mayBePackage(entry->name)) {
            if (const auto sized = handle->reader->file().resolveSize(); !sized)
                return failure(sized.error());
            // The size in the listing is off, and the kernel would cut the
            // file there.
            handle->package = handle->reader->file().size() != entry->item.size;
            info->direct_io = handle->package;
        }
        return finish(m, std::move(handle), info);
    }

    static int create(const char *rawPath, mode_t mode, fuse_file_info *info)
    {
        Mount &m = mount();
        QString path;
        if (!decode(rawPath, &path))
            return -EILSEQ;
        auto handle = std::make_unique<Handle>();
        if (m.m_trash.contains(path)) {
            handle->fd = ::open(local(m, path).constData(), info->flags | O_CREAT, mode);
            return handle->fd < 0 ? -errno : finish(m, std::move(handle), info);
        }
        QString name;
        const auto parent = m.m_library.find(split(path, &name), interrupted);
        if (!parent)
            return failure(parent.error());
        const auto created = m.m_library.createFile(parent->item.id, name);
        if (!created)
            return failure(created.error());
        handle->node = created->node;
        handle->draft = created->draft;
        handle->contents = created->draft->open();
        handle->writing = true;
        handle->append = info->flags & O_APPEND;
        return finish(m, std::move(handle), info);
    }

    // Only a write turns a file into a draft: many programs open for writing
    // and then just read.
    static int startWriting(Mount &m, Handle &handle, bool truncate)
    {
        std::lock_guard lock(handle.mutex);
        if (handle.writing)
            return truncate ? handle.draft->truncate(0) : 0;
        if (!handle.node)
            return EROFS;
        auto draft = m.m_library.openForWriting(handle.node, truncate, interrupted);
        if (!draft)
            return -failure(draft.error());
        handle.contents = (*draft)->open();
        if (!handle.contents) {
            m.m_library.closeAfterWriting(*draft);
            return EIO;
        }
        handle.draft = *draft;
        handle.reader.reset();
        handle.writing = true;
        return 0;
    }

    static int read(const char *, char *buffer, size_t size, off_t offset, fuse_file_info *info)
    {
        Mount &m = mount();
        Handle &handle = *handleOf(info);
        if (handle.fd >= 0)
            return check(int(::pread(handle.fd, buffer, size, offset)));

        for (int attempt = 0;; ++attempt) {
            std::shared_ptr<Reader> reader;
            Draft::DescriptorPtr contents;
            {
                std::lock_guard lock(handle.mutex);
                if (handle.node && !handle.writing) {
                    // Someone else may have written to the file since. What
                    // another device does only counts for those who open it now.
                    const Entry now = m.m_library.look(handle.node);
                    if (now.draft != handle.draft && (now.draft || now.ownVersion != handle.ownVersion))
                        show(m, handle, now);
                    else if (!now.draft && !handle.draft && now.ownVersion != handle.ownVersion)
                        show(m, handle, now);
                    else if (handle.reader && !handle.package && isOtherVersion(now.item, handle.item))
                        return -ESTALE; // the kernel would show this to readers of the new one
                }
                reader = handle.reader;
                contents = handle.contents;
            }
            if (contents)
                return check(int(::pread(contents->fd, buffer, size, offset)));
            if (!reader)
                return -EIO;
            const auto got = reader->read(buffer, qint64(size), offset, interrupted);
            if (got) {
                handle.started = true;
                return int(*got);
            }
            if (got.error().code != Errc::Changed || !handle.node)
                return failure(got.error());
            // Another version has come between. Whoever has read a part of the
            // old one must not get the rest of the new one.
            (void)m.m_library.children(m.m_library.look(handle.node).item.parent, Library::Current, interrupted);
            if (handle.started || attempt > 0)
                return -ESTALE;
            std::lock_guard lock(handle.mutex);
            show(m, handle, m.m_library.look(handle.node));
        }
    }

    static int write(const char *, const char *data, size_t size, off_t offset, fuse_file_info *info)
    {
        Mount &m = mount();
        Handle &handle = *handleOf(info);
        if (handle.fd >= 0)
            return check(int(::pwrite(handle.fd, data, size, offset)));
        if (const int error = startWriting(m, handle, false))
            return -error;
        // The kernel appends where it thinks the file ends. If the draft has
        // had to become a file of its own, that is the end of another one.
        const int error = handle.append ? handle.draft->append(data, size) : handle.draft->write(data, size, offset);
        return error ? -error : int(size);
    }

    static int truncate(const char *rawPath, off_t size, fuse_file_info *info)
    {
        Mount &m = mount();
        if (Handle *handle = handleOf(info)) {
            if (handle->fd >= 0)
                return check(::ftruncate(handle->fd, size));
            if (const int error = startWriting(m, *handle, size == 0))
                return -error;
            return -handle->draft->truncate(size);
        }
        QString path;
        if (!decode(rawPath, &path))
            return -ENOENT;
        if (m.m_trash.contains(path)) {
            const auto item = m.m_trash.item(path);
            if (!item || *item)
                return item ? -EROFS : failure(item.error());
            return check(::truncate(local(m, path).constData(), size));
        }
        const auto entry = m.m_library.find(path, interrupted);
        if (!entry)
            return failure(entry.error());
        const auto draft = m.m_library.openForWriting(entry->node, size == 0, interrupted);
        if (!draft)
            return failure(draft.error());
        const int error = (*draft)->truncate(size);
        m.m_library.closeAfterWriting(*draft);
        return -error;
    }

    static int fsync(const char *, int, fuse_file_info *info)
    {
        const Handle &handle = *handleOf(info);
        const int fd = handle.fd >= 0 ? handle.fd : handle.writing ? handle.contents->fd : -1;
        return fd >= 0 ? check(::fdatasync(fd)) : 0;
    }

    // On every close(), which waits for this. release() comes some time later.
    static int flush(const char *, fuse_file_info *info)
    {
        Mount &m = mount();
        Handle &handle = *handleOf(info);
        DraftPtr draft;
        {
            std::lock_guard lock(handle.mutex);
            if (handle.writing)
                draft = handle.draft;
        }
        return draft ? -m.m_library.sync(draft) : 0;
    }

    static int release(const char *, fuse_file_info *info)
    {
        Mount &m = mount();
        const std::unique_ptr<Handle> handle(handleOf(info));
        {
            std::lock_guard lock(m.m_handlesMutex);
            m.m_handles.remove(handle.get());
        }
        if (handle->writing)
            m.m_library.closeAfterWriting(handle->draft);
        return 0;
    }

    // ── Names ───────────────────────────────────────────────────────────

    static int mkdir(const char *rawPath, mode_t mode)
    {
        Mount &m = mount();
        QString path;
        if (!decode(rawPath, &path))
            return -EILSEQ;
        if (m.m_trash.contains(path))
            return check(::mkdir(local(m, path).constData(), mode));
        QString name;
        const QString parentPath = split(path, &name);
        if (parentPath == "/"_L1 && name.startsWith(".Trash"_L1))
            return -EPERM;
        const auto parent = m.m_library.find(parentPath, interrupted);
        if (!parent)
            return failure(parent.error());
        const auto created = m.m_library.createFolder(parent->item.id, name);
        return created ? 0 : failure(created.error());
    }

    static int unlink(const char *rawPath)
    {
        Mount &m = mount();
        QString path;
        if (!decode(rawPath, &path))
            return -ENOENT;
        if (m.m_trash.contains(path)) {
            const auto item = m.m_trash.item(path);
            if (!item)
                return failure(item.error());
            return *item ? -m.m_trash.erase(path) : check(::unlink(local(m, path).constData()));
        }
        const auto entry = m.m_library.find(path, interrupted);
        if (!entry)
            return failure(entry.error());
        const auto trashed = m.m_library.trashSoon(entry->item.id, Library::Discard);
        return trashed ? 0 : failure(trashed.error());
    }

    static int rmdir(const char *rawPath)
    {
        Mount &m = mount();
        QString path;
        if (!decode(rawPath, &path))
            return -ENOENT;
        if (m.m_trash.contains(path)) {
            const auto item = m.m_trash.item(path);
            if (!item)
                return failure(item.error());
            return *item ? -m.m_trash.erase(path) : check(::rmdir(local(m, path).constData()));
        }
        const auto entry = m.m_library.find(path, interrupted);
        if (!entry)
            return failure(entry.error());
        const auto trashed = m.m_library.trashEmptyFolder(entry->item.id, interrupted);
        if (!trashed)
            return trashed.error().code == Errc::Exists ? -ENOTEMPTY : failure(trashed.error());
        return 0;
    }

    static int rename(const char *rawFrom, const char *rawTo, unsigned flags)
    {
        Mount &m = mount();
        QString from;
        QString to;
        if (!decode(rawFrom, &from))
            return -ENOENT;
        if (!decode(rawTo, &to))
            return -EILSEQ;
        if (flags & ~unsigned(RENAME_NOREPLACE))
            return -EINVAL;
        QString name;
        if (m.m_trash.contains(from)) {
            const auto item = m.m_trash.item(from);
            if (!item)
                return failure(item.error());
            if (m.m_trash.contains(to)) {
                if (*item)
                    return -EPERM;
                return check(::rename(local(m, from).constData(), local(m, to).constData()));
            }
            const auto parent = m.m_library.find(split(to, &name), interrupted);
            return parent ? -m.m_trash.moveOut(from, parent->item.id, name) : failure(parent.error());
        }
        const auto entry = m.m_library.find(from, interrupted);
        if (!entry)
            return failure(entry.error());
        if (m.m_trash.contains(to))
            return -m.m_trash.moveIn(*entry, to);
        const auto parent = m.m_library.find(split(to, &name), interrupted);
        if (!parent)
            return failure(parent.error());
        const auto existing = m.m_library.find(to, interrupted);
        if (existing && existing->node != entry->node) {
            if (flags & RENAME_NOREPLACE)
                return -EEXIST;
            if (entry->item.isFolder() && !existing->item.isFolder())
                return -ENOTDIR;
            if (existing->item.isFolder()) {
                if (!entry->item.isFolder())
                    return -EISDIR;
                if (const int error = rmdir(rawTo))
                    return error;
            }
        }
        const auto renamed = m.m_library.rename(entry->item.id, parent->item.id, name);
        return renamed ? 0 : failure(renamed.error());
    }

    // iCloud has no owners and no modes. Copying programs insist on setting
    // them and would complain about every file.
    static int chmod(const char *, mode_t, fuse_file_info *) { return 0; }
    static int chown(const char *, uid_t, gid_t, fuse_file_info *) { return 0; }

    static int utimens(const char *rawPath, const timespec times[2], fuse_file_info *info)
    {
        if (times[1].tv_nsec == UTIME_OMIT)
            return 0;
        Mount &m = mount();
        DraftPtr draft;
        QString path;
        if (Handle *handle = handleOf(info)) {
            std::lock_guard lock(handle->mutex);
            draft = handle->draft;
        } else if (decode(rawPath, &path) && !m.m_trash.contains(path)) {
            const auto entry = m.m_library.find(path, interrupted);
            if (!entry)
                return failure(entry.error());
            draft = entry->draft;
        }
        // Travels with the upload. The date of a file that is already in
        // iCloud cannot be changed.
        if (draft)
            draft->modified = times[1].tv_nsec == UTIME_NOW ? ::time(nullptr) : times[1].tv_sec;
        return 0;
    }

    static int statfs(const char *, struct statvfs *out)
    {
        const Mount &m = mount();
        // Programs refuse to copy to a drive without room. Until Apple has told
        // how much there is, assume the best.
        constexpr qint64 kPlenty = 1LL << 40;
        const qint64 total = m.m_total > 0 ? m.m_total.load() : kPlenty;
        const qint64 used = m.m_total > 0 ? m.m_used.load() : 0;
        *out = {};
        out->f_bsize = out->f_frsize = 4096;
        out->f_namemax = 255;
        out->f_blocks = fsblkcnt_t(total / 4096);
        out->f_bfree = out->f_bavail = fsblkcnt_t(std::max<qint64>(0, total - used) / 4096);
        return 0;
    }
};

Mount::Mount(Library &library, ContentCache &cache, const QString &trashDirectory)
    : m_library(library), m_cache(cache), m_trash(library, trashDirectory)
{
}

Mount::~Mount()
{
    stop();
}

Result<void> Mount::start(const QString &wanted)
{
    std::lock_guard lifecycle(m_lifecycle);
    if (m_fuse)
        return {};
    // A crash leaves a dead mount behind, on which even stat() fails.
    if (struct stat info; ::stat(QFile::encodeName(wanted).constData(), &info) != 0 && errno == ENOTCONN)
        QProcess::execute(u"fusermount3"_s, {u"-uqz"_s, wanted});

    const QDir directory(wanted);
    if (!directory.mkpath(u"."_s))
        return fail(Errc::Io, u"Cannot create %1"_s.arg(wanted));
    const QString path = directory.canonicalPath(); // the name the kernel uses
    if (!directory.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        return fail(Errc::Io, u"%1 is not empty"_s.arg(path));

    // While nothing is mounted there, the folder must not take any files: they
    // would vanish under the mount, or keep it from coming back.
    const int below = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    ::fchmod(below, 0700); // fusermount3 insists on it
    const auto protect = qScopeGuard([below] {
        ::fchmod(below, 0500);
        ::close(below);
    });

    fuse_operations operations = {};
    operations.init = Operations::init;
    operations.getattr = Operations::getattr;
    operations.opendir = Operations::opendir;
    operations.readdir = Operations::readdir;
    operations.releasedir = Operations::releasedir;
    operations.open = Operations::open;
    operations.create = Operations::create;
    operations.read = Operations::read;
    operations.write = Operations::write;
    operations.truncate = Operations::truncate;
    operations.fsync = Operations::fsync;
    operations.flush = Operations::flush;
    operations.release = Operations::release;
    operations.mkdir = Operations::mkdir;
    operations.unlink = Operations::unlink;
    operations.rmdir = Operations::rmdir;
    operations.rename = Operations::rename;
    operations.chmod = Operations::chmod;
    operations.chown = Operations::chown;
    operations.utimens = Operations::utimens;
    operations.statfs = Operations::statfs;

    const char *arguments[] = {"linuxicloud", "-o", "default_permissions,noatime,fsname=iCloud,subtype=linuxicloud"};
    fuse_args args = FUSE_ARGS_INIT(3, const_cast<char **>(arguments));
    fuse *instance = fuse_new(&args, &operations, sizeof operations, this);
    fuse_opt_free_args(&args);
    if (!instance)
        return fail(Errc::Io, u"Cannot set up FUSE"_s);
    if (fuse_mount(instance, QFile::encodeName(path).constData()) != 0) {
        fuse_destroy(instance);
        return fail(Errc::Io, u"Cannot mount at %1"_s.arg(path));
    }

    m_stopping = false;
    m_fuse = instance;
    m_path = path;
    m_loop = std::thread([this, instance] {
        fuse_loop_config *config = fuse_loop_cfg_create();
        fuse_loop_cfg_set_clone_fd(config, 1);
        fuse_loop_cfg_set_max_threads(config, kWorkers);
        fuse_loop_mt(instance, config);
        fuse_loop_cfg_destroy(config);
        if (onEnded)
            onEnded();
    });
    qCInfo(lcMount) << "iCloud Drive is at" << path;
    return {};
}

void Mount::stop()
{
    std::lock_guard lifecycle(m_lifecycle);
    if (!m_fuse)
        return;
    m_stopping = true;
    fuse_exit(m_fuse);
    // A program may still have a file open there. Aborting the connection
    // releases it, and our own threads. This has to come before unmounting:
    // the number is up for grabs afterwards, and may already belong to someone
    // else's mount.
    if (const auto connection = connectionOf(m_path)) {
        QFile abort(u"/sys/fs/fuse/connections/%1/abort"_s.arg(*connection));
        if (abort.open(QIODevice::WriteOnly))
            abort.write("1");
        QProcess::execute(u"fusermount3"_s, {u"-uqz"_s, m_path});
    }
    m_loop.join();
    fuse_destroy(m_fuse);
    m_fuse = nullptr;
    // Programs that still had files open will not get to close them.
    for (Handle *handle : std::as_const(m_handles)) {
        if (handle->writing)
            m_library.closeAfterWriting(handle->draft, true);
        delete handle;
    }
    m_handles.clear();
    ::rmdir(QFile::encodeName(m_path).constData()); // only if empty
}

bool Mount::connected() const
{
    return connectionOf(m_path).has_value();
}

void Mount::setStorage(qint64 used, qint64 total)
{
    m_used = used;
    m_total = total;
}

} // namespace icloud
