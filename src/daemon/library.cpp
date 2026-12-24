// SPDX-License-Identifier: GPL-3.0-or-later
#include "library.h"

#include "names.h"

#include <KLocalizedString>

#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace icloud {

Q_LOGGING_CATEGORY(lcLibrary, "linuxicloud.library", QtInfoMsg)

struct Node {
    Item item;
    QString name;
    std::weak_ptr<Node> parent;
    QHash<QString, NodePtr> children; // by name
    bool listed = false;
    bool complete = true; // Apple sent all there is
    bool gone = false; // from the tree; open handles may still use it
    bool committing = false; // see Library::beginCommit
    std::chrono::steady_clock::time_point askedAt; // for the list we have
    std::chrono::steady_clock::time_point listedAt;
    std::chrono::steady_clock::time_point changedAt; // by us
    unsigned ownVersion = 0;
    DraftPtr draft;
};

namespace {

constexpr auto kRecent = 10s;
// A folder full of changed files is not listed again for each of them.
constexpr auto kCheckedJustNow = 3s;
constexpr int kParallelListings = 4;
// Opening a folder lists this many of its subfolders ahead, so that the next
// click shows its contents at once.
constexpr int kListAhead = 6;
constexpr auto kTrashDelay = 400ms;
constexpr auto kTrashRetry = 30s;
constexpr qsizetype kTrashAtOnce = 50;

const QString kLocalPrefix = u"local:"_s;
const QString kDraftSuffix = u".draft"_s;
const QString kNoteSuffix = u".json"_s;

bool copyFile(int from, int to)
{
    if (::ioctl(to, FICLONE, from) == 0) // shares the blocks on Btrfs and XFS
        return true;
    std::vector<char> buffer(1 << 20);
    qint64 offset = 0;
    while (true) {
        const ssize_t got = ::pread(from, buffer.data(), buffer.size(), offset);
        if (got == 0)
            return true;
        if (got < 0 || ::pwrite(to, buffer.data(), size_t(got), offset) != got)
            return false;
        offset += got;
    }
}

QString newLocalId()
{
    return kLocalPrefix + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QJsonObject describeVersion(const Item &item)
{
    return {{"document"_L1, item.document}, {"etag"_L1, item.etag}, {"modified"_L1, item.modified}, {"size"_L1, item.size}};
}

} // namespace

bool isOtherVersion(const Item &now, const Item &base)
{
    return now.etag != base.etag && (now.modified != base.modified || now.size != base.size);
}

// ── Drafts ──────────────────────────────────────────────────────────────

Draft::Descriptor::~Descriptor()
{
    ::close(fd);
}

Draft::DescriptorPtr Draft::open(int flags)
{
    std::lock_guard lock(m_mutex);
    if (auto descriptor = m_descriptor.lock())
        return descriptor;
    const int fd = ::open(QFile::encodeName(file).constData(), O_RDWR | O_CLOEXEC | flags, 0600);
    if (fd < 0)
        return nullptr;
    auto descriptor = std::make_shared<Descriptor>(fd);
    m_descriptor = descriptor;
    return descriptor;
}

void Draft::touched(qint64 end)
{
    qint64 known = size;
    while (end > known && !size.compare_exchange_weak(known, end)) { }
    modified = QDateTime::currentSecsSinceEpoch();
    dirty = true;
    ++revision;
}

int Draft::write(const char *data, size_t count, qint64 offset)
{
    const DescriptorPtr descriptor = open();
    return descriptor ? writeAt(descriptor->fd, data, count, offset) : errno;
}

int Draft::append(const char *data, size_t count)
{
    const DescriptorPtr descriptor = open();
    if (!descriptor)
        return errno;
    std::lock_guard lock(m_mutex);
    return writeAt(descriptor->fd, data, count, size);
}

int Draft::writeAt(int fd, const char *data, size_t count, qint64 offset)
{
    while (count > 0) {
        const ssize_t written = ::pwrite(fd, data, count, offset);
        if (written < 0) {
            if (errno == EINTR)
                continue;
            return errno;
        }
        data += written;
        offset += written;
        count -= size_t(written);
    }
    touched(offset);
    return 0;
}

int Draft::truncate(qint64 newSize)
{
    const DescriptorPtr descriptor = open();
    if (!descriptor || ::ftruncate(descriptor->fd, newSize) != 0)
        return errno;
    size = newSize;
    touched(newSize);
    return 0;
}

// ── Life ────────────────────────────────────────────────────────────────

Library::Library(DriveApi &drive, ContentCache &cache, const QString &draftDirectory)
    : m_drive(drive), m_cache(cache), m_drafts(draftDirectory)
{
    m_drafts.mkpath(u"."_s);
    QFile::setPermissions(m_drafts.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    m_pool.setMaxThreadCount(kParallelListings);
    m_trashTimer.setSingleShot(true);
    m_trashTimer.setInterval(kTrashDelay);
    connect(&m_trashTimer, &QTimer::timeout, this, [this] {
        if (m_trashHolds > 0)
            m_trashTimer.start(kTrashDelay);
        else
            m_pool.start([this] { finishTrashing(); }, 2);
    });
    open({});
}

Library::~Library()
{
    // Not cleared: others may be waiting for what is in the queue.
    m_pool.waitForDone();
}

void Library::open(const QString &account)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_root && account == m_account)
            return;
        for (const NodePtr &node : std::as_const(m_nodes))
            node->gone = true;
        // Drafts of another account stay on the disk, with their notes.
        m_account = account;
        m_nodes.clear();
        m_orphans.clear();
        m_aliases.clear();
        m_removed.clear();
        m_leaving.clear();
        m_leftovers.clear();
        m_committing.clear();
        m_flights.clear(); // the lists of the other account find no use any more
        m_root = std::make_shared<Node>();
        m_root->item = folderFromId(kRootId);
        m_nodes.insert(kRootId, m_root);
        if (!account.isEmpty())
            adoptDrafts();
    }
    deliver();
}

void Library::deliver()
{
    std::lock_guard delivering(m_delivering);
    News news;
    QList<std::pair<QString, QString>> folders;
    {
        std::lock_guard lock(m_mutex);
        news = std::exchange(m_news, {});
        news.folders.removeDuplicates();
        for (const QString &id : std::as_const(news.folders)) {
            if (const NodePtr folder = node(id))
                folders.append({folder->item.id, pathOf(folder)});
        }
    }
    for (const QString &id : std::as_const(news.gone))
        Q_EMIT draftGone(id);
    for (const QString &id : std::as_const(news.ready))
        Q_EMIT draftReady(id);
    for (const auto &[id, path] : std::as_const(folders))
        Q_EMIT folderChanged(id, path);
}

// ── The tree ────────────────────────────────────────────────────────────

NodePtr Library::node(const QString &id) const
{
    return m_nodes.value(m_aliases.value(id, id));
}

QString Library::pathOf(const NodePtr &node) const
{
    if (node == m_root)
        return u"/"_s;
    QString path;
    for (NodePtr current = node; current != m_root; current = current->parent.lock()) {
        if (!current)
            return {};
        path = u'/' + current->name + path;
    }
    return path;
}

Entry Library::snapshot(const NodePtr &node) const
{
    return {node->item, node->name, pathOf(node), node->draft, node, node->ownVersion};
}

void Library::attach(const NodePtr &node, const NodePtr &parent, const QString &name)
{
    detach(node);
    const NodePtr occupant = parent->children.value(name);
    if (occupant && occupant->item.document.isEmpty() && !node->item.document.isEmpty()) {
        // What is in iCloud keeps its name, ours is the one to give way.
        parent->children.insert(name, node);
        node->name = name;
        node->parent = parent;
        occupant->parent.reset();
        attach(occupant, parent, name);
        occupant->item.name = nameToCloud(occupant->name);
        saveNote(occupant, false);
        return;
    }
    QString unique = name;
    for (int number = 2; parent->children.contains(unique); ++number)
        unique = numberedName(name, number);
    node->name = unique;
    node->parent = parent;
    parent->children.insert(unique, node);
}

void Library::detach(const NodePtr &node)
{
    if (const NodePtr parent = node->parent.lock(); parent && parent->children.value(node->name) == node)
        parent->children.remove(node->name);
    node->parent.reset();
}

void Library::remove(const NodePtr &node)
{
    detach(node);
    m_orphans.removeOne(node);
    m_nodes.remove(node->item.id);
    node->gone = true;
}

void Library::vanish(const NodePtr &node, const NodePtr &refuge)
{
    const auto children = node->children;
    for (const NodePtr &child : children)
        vanish(child, m_root);
    if (!node->draft || !node->draft->dirty || isScratchName(node->name)) {
        dropDraft(node);
        remove(node);
        return;
    }
    // What was written here must not go with it. It becomes a new file, in the
    // same folder if there still is one.
    if (!node->item.document.isEmpty()) {
        m_news.gone.append(node->item.id);
        rekey(node, {});
        node->draft->base = {};
    }
    if (refuge) {
        node->item.parent = refuge->item.id;
        attach(node, refuge, node->name);
        node->item.name = nameToCloud(node->name);
        m_news.folders.append(refuge->item.id);
    }
    saveNote(node);
    if (node->draft->writers == 0)
        m_news.ready.append(node->item.id);
}

void Library::discard(const NodePtr &node, Unsent unsent)
{
    const auto children = node->children;
    for (const NodePtr &child : children)
        discard(child, unsent);
    if (node->draft) {
        m_news.gone.append(node->item.id);
        if (unsent == Rescue && node->draft->dirty && !isScratchName(node->name))
            rescue(node->draft->file, node->name);
        dropDraft(node);
    }
    remove(node);
}

// Gives a node the identity iCloud has for it, or, without one, a local one.
void Library::rekey(const NodePtr &node, const Item &item)
{
    const QString oldId = node->item.id;
    const Item old = node->item;
    m_nodes.remove(oldId);
    node->item = item;
    if (item.id.isEmpty()) {
        node->item.id = newLocalId();
        node->item.name = old.name;
        node->item.parent = old.parent;
    }
    m_nodes.insert(node->item.id, node);
    if (!oldId.isEmpty() && oldId != node->item.id) {
        for (QString &target : m_aliases) {
            if (target == oldId)
                target = node->item.id;
        }
        m_aliases.insert(oldId, node->item.id);
        m_aliases.remove(node->item.id);
    }
}

NodePtr Library::adoptItem(const Item &item, const NodePtr &parent)
{
    NodePtr node = m_nodes.value(item.id);
    if (!node) {
        node = std::make_shared<Node>();
        m_nodes.insert(item.id, node);
        m_aliases.remove(item.id);
    }
    const QString name = nameFromCloud(item.name);
    const bool stays = node->parent.lock() == parent && nameFromCloud(node->item.name) == name;
    node->item = item;
    node->item.parent = parent->item.id;
    if (!stays)
        attach(node, parent, name);
    saveNote(node, false);

    for (qsizetype i = 0; i < m_orphans.size();) {
        if (item.isFolder() && m_orphans[i]->item.parent == item.id) {
            const NodePtr orphan = m_orphans.takeAt(i);
            attach(orphan, node, orphan->name);
        } else {
            ++i;
        }
    }
    return node;
}

// Turns a draft into a file of its own, next to the one it was meant for.
void Library::splitDraft(const NodePtr &node, const QString &name)
{
    const DraftPtr draft = std::exchange(node->draft, nullptr);
    if (!draft)
        return;
    auto copy = std::make_shared<Node>();
    copy->item.name = nameToCloud(name);
    copy->item.parent = node->item.parent;
    rekey(copy, {});
    copy->draft = draft;
    copy->changedAt = Clock::now();
    draft->owner = copy;
    draft->base = {};
    draft->attempt = {};
    if (const NodePtr parent = node->parent.lock()) {
        attach(copy, parent, name);
        copy->item.name = nameToCloud(copy->name);
    } else {
        copy->name = name;
        m_orphans.append(copy);
    }
    saveNote(copy);
    m_news.gone.append(node->item.id);
    if (draft->writers == 0)
        m_news.ready.append(copy->item.id);
    m_news.folders.append(copy->item.parent);
}

// The contents of a draft, as they were at that revision, are in iCloud.
void Library::settle(const NodePtr &node, const Item &item, unsigned revision)
{
    const DraftPtr draft = node->draft;
    const Item before = node->item;
    if (const NodePtr stranger = m_nodes.value(item.id); stranger && stranger != node)
        remove(stranger); // the same document, listed before we knew it was ours
    rekey(node, item);
    node->item.parent = before.parent;
    node->item.name = before.name;
    node->changedAt = Clock::now();
    ++node->ownVersion;
    draft->base = item;
    draft->attempt = {};
    if (draft->revision == revision && draft->writers == 0) {
        node->draft.reset();
        QFile::remove(draft->file + kNoteSuffix);
        m_cache.adopt(item, draft->file);
    } else {
        saveNote(node);
        if (draft->writers == 0)
            m_news.ready.append(node->item.id);
    }
    m_news.folders.append(node->item.parent);
}

bool Library::merge(const NodePtr &folder, const Listing &listing, Clock::time_point askedAt)
{
    bool changed = !folder->listed;
    folder->listed = true;
    folder->complete = listing.complete;
    folder->askedAt = askedAt;
    folder->listedAt = Clock::now();

    // What we did ourselves after asking is not in this answer yet.
    const auto newer = [askedAt](const NodePtr &node) { return node->changedAt > askedAt; };

    QSet<QString> present;
    for (const Item &item : listing.items)
        present.insert(item.id);

    // Leavers go first: a newcomer may have the name of one of them.
    const auto children = folder->children;
    for (const NodePtr &child : children) {
        if (present.contains(child->item.id) || child->item.document.isEmpty() || newer(child)
            || child->committing || !listing.complete)
            continue;
        vanish(child, folder);
        changed = true;
    }
    // What an upload of ours without an answer has become is for
    // resolveAttempt() to say, not a change by someone else.
    QSet<QString> unclear = m_committing;
    for (const NodePtr &child : std::as_const(folder->children)) {
        if (child->draft && child->draft->attempt.open())
            unclear.insert(child->draft->attempt.document);
    }

    for (const Item &item : listing.items) {
        if (const auto removed = m_removed.constFind(item.id); removed != m_removed.cend() && *removed > askedAt)
            continue;
        if (m_leaving.contains(item.id) || unclear.contains(item.document))
            continue;
        if (m_leftovers.remove(item.document)) {
            m_leaving.insert(item.id, item);
            sendTrashSoon();
            continue;
        }
        const NodePtr known = m_nodes.value(item.id);
        if (known && newer(known))
            continue;
        if (known && known->draft && known->draft->dirty && isOtherVersion(item, known->draft->base)) {
            qCInfo(lcLibrary) << "Changed here and on another device, keeping both:" << known->name;
            splitDraft(known, numberedName(known->name, 2));
        }
        const bool same = known && known->parent.lock() == folder && known->item.name == item.name
            && known->item.size == item.size && known->item.modified == item.modified
            && known->item.children == item.children;
        adoptItem(item, folder);
        changed |= !same;
    }
    return changed;
}

// ── Listing ─────────────────────────────────────────────────────────────

std::shared_ptr<Library::Flight> Library::startListing(const NodePtr &folder, bool ahead)
{
    if (auto flight = m_flights.value(folder->item.id))
        return flight;
    auto flight = std::make_shared<Flight>();
    flight->folder = folder;
    m_flights.insert(folder->item.id, flight);
    m_pool.start([this, item = folder->item, flight, ahead] { listFolder(item, flight, ahead); }, ahead ? 0 : 1);
    return flight;
}

void Library::listFolder(const Item &item, const std::shared_ptr<Flight> &flight, bool ahead)
{
    const auto askedAt = Clock::now();
    const auto listing = m_drive.list(item);
    {
        std::lock_guard lock(m_mutex);
        if (m_flights.value(item.id) == flight)
            m_flights.remove(item.id);
        flight->done = true;
        const NodePtr folder = flight->folder->gone ? nullptr : flight->folder;
        if (!listing) {
            flight->error = listing.error();
            if (listing.error().code == Errc::NotFound && folder && folder != m_root && !ahead) {
                if (const NodePtr parent = folder->parent.lock())
                    startListing(parent, true);
            }
        } else if (folder) {
            if (merge(folder, *listing, askedAt))
                m_news.folders.append(item.id);
            if (!ahead) {
                int started = 0;
                for (const NodePtr &child : std::as_const(folder->children)) {
                    if (child->item.isFolder() && !child->listed && child->item.children != 0
                        && ++started <= kListAhead)
                        startListing(child, true);
                }
            }
        }
        m_removed.removeIf([askedAt](const auto &entry) { return entry.value() < askedAt - 5min; });
    }
    m_listed.notify_all();
    deliver();
}

bool Library::wait(std::unique_lock<std::mutex> &lock, const std::shared_ptr<Flight> &flight,
                   const Interrupted &interrupted)
{
    while (!flight->done) {
        m_listed.wait_for(lock, 100ms);
        if (!flight->done && interrupted && interrupted())
            return false;
    }
    return true;
}

void Library::waitForCommit(std::unique_lock<std::mutex> &lock, const NodePtr &node)
{
    while (node && node->committing)
        m_listed.wait_for(lock, 100ms);
}

Result<QList<Entry>> Library::children(const QString &folderId, Freshness freshness,
                                       const Interrupted &interrupted)
{
    std::unique_lock lock(m_mutex);
    const NodePtr folder = node(folderId);
    if (!folder)
        return fail(Errc::NotFound, u"No such folder"_s);
    if (!folder->item.isFolder())
        return fail(Errc::Refused, u"Not a folder"_s);

    if (!folder->listed || freshness == Current) {
        // One that is under way already may have been asked before something
        // the caller knows of.
        if (const auto earlier = m_flights.value(folder->item.id); earlier && freshness == Current && folder->listed) {
            if (!wait(lock, earlier, interrupted))
                return fail(Errc::Cancelled, u"interrupted"_s);
        }
        const auto flight = startListing(folder);
        if (!wait(lock, flight, interrupted))
            return fail(Errc::Cancelled, u"interrupted"_s);
        if (flight->error)
            return fail(*flight->error);
    } else if (freshness == Recent && Clock::now() - folder->listedAt > kRecent) {
        startListing(folder);
    }

    QList<Entry> entries;
    entries.reserve(folder->children.size());
    for (const NodePtr &child : std::as_const(folder->children))
        entries.append(snapshot(child));
    return entries;
}

Result<Entry> Library::entry(const QString &id) const
{
    std::lock_guard lock(m_mutex);
    if (const NodePtr found = node(id))
        return snapshot(found);
    return fail(Errc::NotFound, u"No such file"_s);
}

Entry Library::look(const NodePtr &node) const
{
    std::lock_guard lock(m_mutex);
    return snapshot(node);
}

Result<Entry> Library::current(const NodePtr &node, const Interrupted &interrupted)
{
    std::unique_lock lock(m_mutex);
    const NodePtr parent = node->parent.lock();
    const auto now = Clock::now();
    if (node->gone || node->draft || !parent || node->item.document.isEmpty() || now - parent->listedAt <= kRecent
        || now - node->changedAt <= kRecent)
        return snapshot(node);
    const auto flight = startListing(parent);
    if (!wait(lock, flight, interrupted))
        return fail(Errc::Cancelled, u"interrupted"_s);
    if (flight->error && !flight->error->transient())
        return fail(*flight->error);
    if (node->gone)
        return fail(Errc::NotFound, u"Deleted on another device"_s);
    return snapshot(node);
}

Result<Entry> Library::find(const QString &path, const Interrupted &interrupted)
{
    std::unique_lock lock(m_mutex);
    NodePtr current = m_root;
    const QStringList parts = path.normalized(QString::NormalizationForm_C).split(u'/', Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        if (!current->item.isFolder())
            return fail(Errc::NotFound, u"Not a folder"_s);
        if (!current->listed && !current->children.contains(part)) {
            const QString id = current->item.id;
            lock.unlock();
            if (auto listed = children(id, Known, interrupted); !listed)
                return fail(listed.error());
            lock.lock();
            current = node(id);
            if (!current)
                return fail(Errc::NotFound, u"No such file"_s);
        }
        const NodePtr child = current->children.value(part);
        if (!child)
            return fail(Errc::NotFound, u"No such file"_s);
        current = child;
    }
    return snapshot(current);
}

Result<QList<Entry>> Library::recentFiles(int count)
{
    if (auto top = children(kRootId, Recent); !top)
        return fail(top.error());

    std::unique_lock lock(m_mutex);
    QList<std::shared_ptr<Flight>> flights;
    for (const NodePtr &child : std::as_const(m_root->children)) {
        if (child->item.isFolder() && !child->listed && child->item.children != 0)
            flights.append(startListing(child, true));
    }
    for (const auto &flight : std::as_const(flights))
        wait(lock, flight, {});

    QList<Entry> files;
    for (const NodePtr &node : std::as_const(m_nodes)) {
        if (!node->item.isFolder() && !isScratchName(node->name))
            files.append(snapshot(node));
    }
    lock.unlock();
    const auto newest = files.begin() + std::min<qsizetype>(count, files.size());
    std::partial_sort(files.begin(), newest, files.end(),
                      [](const Entry &a, const Entry &b) { return a.modified() > b.modified(); });
    files.erase(newest, files.end());
    return files;
}

// ── Changes ─────────────────────────────────────────────────────────────

// Apple refuses a change based on an outdated copy. Look again and retry once.
Result<Item> Library::withCurrentItem(const QString &id, const std::function<Result<Item>(const Item &)> &change)
{
    auto now = entry(id);
    if (!now)
        return fail(now.error());
    auto done = change(now->item);
    if (done || done.error().code != Errc::NotFound)
        return done;
    if (auto listed = children(now->item.parent, Current); !listed)
        return fail(listed.error());
    now = entry(id);
    if (!now)
        return fail(now.error());
    return change(now->item);
}

Result<Entry> Library::createFolder(const QString &parentId, const QString &name)
{
    finishTrashing();
    const QString shown = nameFromCloud(name);
    {
        std::lock_guard lock(m_mutex);
        const NodePtr parent = node(parentId);
        if (!parent)
            return fail(Errc::NotFound, u"No such folder"_s);
        if (parent->children.contains(shown))
            return fail(Errc::Exists, u"There is already a \"%1\""_s.arg(shown));
    }
    auto item = m_drive.createFolder(parentId, nameToCloud(name));
    if (!item && item.error().unclear) {
        // There was none of that name, so if there is one now, it is ours.
        if (const auto listing = m_drive.list(folderFromId(parentId))) {
            for (const Item &there : listing->items) {
                if (there.isFolder() && nameFromCloud(there.name) == shown)
                    item = there;
            }
        }
    }
    if (!item) {
        if (item.error().code == Errc::Refused) {
            // Apple does not say why. Usually the name is taken.
            if (auto listed = children(parentId, Current); listed
                && std::ranges::any_of(*listed, [&shown](const Entry &entry) { return entry.name == shown; }))
                return fail(Errc::Exists, u"There is already a \"%1\""_s.arg(shown));
        }
        return fail(item.error());
    }
    added(*item);
    return entry(item->id);
}

void Library::added(const Item &item)
{
    {
        std::lock_guard lock(m_mutex);
        const NodePtr parent = node(item.parent);
        if (!parent)
            return;
        const NodePtr created = adoptItem(item, parent);
        created->changedAt = Clock::now();
        if (item.isFolder() && item.children <= 0) {
            created->listed = true;
            created->listedAt = created->changedAt;
        }
        if (parent->item.children >= 0)
            ++parent->item.children;
        m_news.folders.append(parent->item.id);
    }
    deliver();
}

Result<Entry> Library::rename(const QString &id, const QString &parentId, const QString &name)
{
    finishTrashing();
    const QString shown = nameFromCloud(name);
    std::unique_lock lock(m_mutex);
    // Whoever is just being confirmed by iCloud gets its final identity first.
    waitForCommit(lock, node(id));
    if (const NodePtr folder = node(parentId))
        waitForCommit(lock, folder->children.value(shown));
    const NodePtr moving = node(id);
    const NodePtr target = node(parentId);
    if (!moving || !target)
        return fail(Errc::NotFound, u"No such file"_s);
    if (moving == m_root)
        return fail(Errc::Refused, u"The drive itself cannot be moved"_s);
    const NodePtr source = moving->parent.lock();
    const QString sourceId = source ? source->item.id : QString();
    const QString targetId = target->item.id;
    if (source == target && moving->name == shown)
        return snapshot(moving);

    NodePtr replaced = target->children.value(shown);
    if (replaced == moving)
        replaced.reset();
    if (replaced && (replaced->item.isFolder() || moving->item.isFolder()))
        return fail(Errc::Exists, u"There is already a \"%1\""_s.arg(shown));
    if (!sourceId.isEmpty())
        m_news.folders.append(sourceId);
    m_news.folders.append(targetId);

    if (moving->item.document.isEmpty()) {
        DraftPtr previous;
        if (replaced) {
            // How programs save: write a new file, then put it in place of the
            // old one. For iCloud that makes it a new version of the old one.
            const Item old = replaced->item;
            previous = std::exchange(replaced->draft, nullptr);
            m_news.gone.append(old.id);
            remove(replaced);
            forgetAttempt(moving->draft);
            if (!old.document.isEmpty())
                rekey(moving, old);
            moving->draft->base = previous ? previous->base : old;
            if (previous && previous->attempt.open()) {
                moving->draft->attempt = previous->attempt;
                moving->draft->attempt.revision.reset();
            }
        }
        moving->item.parent = targetId;
        moving->item.name = nameToCloud(name);
        attach(moving, target, shown);
        moving->changedAt = Clock::now();
        saveNote(moving);
        if (previous) {
            // Only now that the new contents are on record.
            QFile::remove(previous->file + kNoteSuffix);
            QFile::remove(previous->file);
        }
        if (moving->draft->writers == 0 && !isScratchName(shown))
            m_news.ready.append(moving->item.id);
        const Entry result = snapshot(moving);
        lock.unlock();
        deliver();
        return result;
    }

    const std::optional<Item> old = replaced ? std::optional(replaced->item) : std::nullopt;
    const QString oldName = moving->item.name;
    lock.unlock();

    // The file to be replaced keeps its place here until all has gone well.
    std::optional<Item> away;
    if (old && !old->document.isEmpty()) {
        auto trashed = withCurrentItem(old->id, [this](const Item &item) { return trashNow(item); });
        if (!trashed)
            return fail(trashed.error());
        away = *trashed;
    }
    std::optional<Error> error;
    std::optional<Item> result;
    if (sourceId != targetId) {
        if (auto moved = withCurrentItem(id, [&](const Item &item) { return m_drive.move(item, targetId); }))
            result = *moved;
        else
            error = moved.error();
    }
    if (!error && nameToCloud(name) != nameToCloud(oldName)) {
        auto renamed = result ? m_drive.rename(*result, nameToCloud(name))
                              : withCurrentItem(id, [&](const Item &item) { return m_drive.rename(item, nameToCloud(name)); });
        if (renamed)
            result = *renamed;
        else
            error = renamed.error();
    }
    if (error && away)
        (void)m_drive.restore(*away);

    lock.lock();
    if (!error && replaced && !replaced->gone) {
        if (replaced->draft)
            forgetAttempt(replaced->draft);
        discard(replaced, Discard);
    }
    if (away) {
        if (!error)
            m_removed.insert(away->id, Clock::now());
    }
    if (result && !moving->gone && node(targetId)) {
        adoptItem(*result, target)->changedAt = Clock::now();
    }
    const Entry now = snapshot(moving);
    lock.unlock();
    deliver();
    if (away && !error)
        Q_EMIT trashChanged();
    if (error)
        return fail(*error);
    return now;
}

// ── Deleting ────────────────────────────────────────────────────────────

Result<Item> Library::trashNow(const Item &item)
{
    const auto results = m_drive.trash({item});
    return results ? results->constFirst() : fail(results.error());
}

Result<Item> Library::trash(const QString &id, Unsent unsent)
{
    Item gone;
    {
        std::unique_lock lock(m_mutex);
        waitForCommit(lock, node(id));
        const NodePtr found = node(id);
        if (!found || found == m_root)
            return fail(Errc::NotFound, u"No such file"_s);
        gone = found->item;
        if (found->draft)
            forgetAttempt(found->draft);
    }
    if (gone.type == Item::Library)
        return fail(Errc::Refused, u"Folders of applications cannot be deleted"_s);
    if (!gone.document.isEmpty()) {
        auto trashed = withCurrentItem(id, [this](const Item &item) { return trashNow(item); });
        if (!trashed)
            return trashed;
        gone = *trashed;
    }
    {
        std::lock_guard lock(m_mutex);
        if (const NodePtr found = node(id)) {
            m_removed.insert(found->item.id, Clock::now());
            if (const NodePtr parent = found->parent.lock()) {
                if (parent->item.children > 0)
                    --parent->item.children;
                m_news.folders.append(parent->item.id);
            }
            discard(found, unsent);
        }
    }
    deliver();
    if (!gone.document.isEmpty())
        Q_EMIT trashChanged();
    return gone;
}

Result<void> Library::trashSoon(const QString &id, Unsent unsent)
{
    {
        std::lock_guard lock(m_mutex);
        const NodePtr leaving = node(id);
        if (!leaving || leaving == m_root)
            return fail(Errc::NotFound, u"No such file"_s);
        if (leaving->item.type == Item::Library)
            return fail(Errc::Refused, u"Folders of applications cannot be deleted"_s);
        const Item item = leaving->item;
        if (const NodePtr parent = leaving->parent.lock()) {
            if (parent->item.children > 0)
                --parent->item.children;
            m_news.folders.append(parent->item.id);
        }
        if (leaving->draft)
            forgetAttempt(leaving->draft);
        discard(leaving, unsent);
        if (!item.document.isEmpty()) {
            // What was in it goes along.
            m_leaving.removeIf([&item](const auto &entry) { return entry.value().parent == item.id; });
            m_leaving.insert(item.id, item);
        }
    }
    sendTrashSoon();
    deliver();
    return {};
}

Result<void> Library::trashEmptyFolder(const QString &id, const Interrupted &interrupted)
{
    ++m_trashHolds;
    const auto release = qScopeGuard([this] { --m_trashHolds; });
    // Another device may have put something there that is not shown yet.
    const auto inside = children(id, Current, interrupted);
    if (!inside)
        return fail(inside.error());
    {
        std::lock_guard lock(m_mutex);
        const NodePtr folder = node(id);
        if (!inside->isEmpty() || !folder || !folder->complete)
            return fail(Errc::Exists, u"The folder is not empty"_s);
    }
    return trashSoon(id, Discard);
}

void Library::sendTrashSoon()
{
    QMetaObject::invokeMethod(&m_trashTimer, [this] { m_trashTimer.start(kTrashDelay); });
}

void Library::finishTrashing()
{
    std::lock_guard trashing(m_trashing);
    QList<Item> items;
    {
        std::lock_guard lock(m_mutex);
        items = m_leaving.values();
    }
    if (items.isEmpty())
        return;

    QSet<QString> disturbed;
    bool later = false;
    for (qsizetype start = 0; start < items.size(); start += kTrashAtOnce) {
        const QList<Item> batch = items.mid(start, kTrashAtOnce);
        const auto results = m_drive.trash(batch);
        for (qsizetype i = 0; i < batch.size(); ++i) {
            const Item &item = batch[i];
            Result<Item> result = results ? (*results)[i] : fail(results.error());
            if (!result && result.error().code == Errc::NotFound) {
                // Outdated. Take what the folder has now, if it is still there.
                if (const auto siblings = m_drive.list(folderFromId(item.parent))) {
                    const auto found = std::ranges::find(siblings->items, item.id, &Item::id);
                    if (found == siblings->items.cend())
                        result = item;
                    else if (!item.isFolder() && isOtherVersion(*found, item))
                        result = fail(Errc::Changed, u"It was changed on another device"_s);
                    else
                        result = trashNow(*found);
                } else {
                    result = fail(siblings.error());
                }
            }
            if (!result && result.error().transient()) {
                later = true; // stays hidden until then
                continue;
            }
            std::lock_guard lock(m_mutex);
            // Unless its folder has followed in the meantime.
            m_leaving.remove(item.id);
            if (result) {
                m_removed.insert(item.id, Clock::now());
                continue;
            }
            qCWarning(lcLibrary) << "Cannot delete" << item.name << result.error().message;
            disturbed.insert(item.parent);
            Q_EMIT trashingFailed(nameFromCloud(item.name), result.error());
        }
    }
    if (later) {
        qCInfo(lcLibrary) << "Deleting has to wait for iCloud";
        QMetaObject::invokeMethod(&m_trashTimer, [this] { m_trashTimer.start(kTrashRetry); });
    }
    // What could not be deleted has to come back.
    for (const QString &folderId : std::as_const(disturbed)) {
        std::lock_guard lock(m_mutex);
        if (const NodePtr folder = node(folderId))
            startListing(folder);
    }
    Q_EMIT trashChanged();
}

Result<QList<Item>> Library::trashed()
{
    const auto listing = m_drive.list(folderFromId(kTrashId));
    return listing ? Result<QList<Item>>(listing->items) : fail(listing.error());
}

Result<QList<Item>> Library::insideTrashed(const Item &folder)
{
    const auto listing = m_drive.list(folder);
    if (!listing)
        return fail(listing.error());
    if (!listing->complete)
        return fail(Errc::Protocol, u"Apple sent only a part of the folder"_s);
    return listing->items;
}

Result<Entry> Library::restore(const Item &item)
{
    auto restored = m_drive.restore(item);
    if (!restored)
        return fail(restored.error());
    {
        std::lock_guard lock(m_mutex);
        m_removed.remove(restored->id);
    }
    added(*restored);
    Q_EMIT trashChanged();
    if (auto known = entry(restored->id))
        return known;
    Entry elsewhere; // in a folder not seen yet
    elsewhere.item = *restored;
    elsewhere.name = nameFromCloud(restored->name);
    return elsewhere;
}

Result<void> Library::erase(const Item &item)
{
    // There is no way back from this. Apple erases the item wherever it is, so
    // make sure nobody has restored it in the meantime.
    const auto trash = trashed();
    if (!trash)
        return fail(trash.error());
    const auto found = std::ranges::find(*trash, item.id, &Item::id);
    if (found == trash->cend())
        return fail(Errc::NotFound, u"It is no longer in the trash"_s);
    auto done = m_drive.erase(*found);
    if (done)
        Q_EMIT trashChanged();
    return done;
}

// ── Notes about drafts ──────────────────────────────────────────────────

DraftPtr Library::newDraft(const NodePtr &owner) const
{
    auto draft = std::make_shared<Draft>(
        m_drafts.filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + kDraftSuffix));
    draft->owner = owner;
    return draft->open(O_CREAT | O_EXCL) ? draft : nullptr;
}

void Library::saveNote(const NodePtr &node, bool durable) const
{
    const DraftPtr draft = node->draft;
    if (!draft)
        return;
    const QJsonObject note{
        {"account"_L1, m_account},
        {"id"_L1, node->item.id},
        {"document"_L1, node->item.document},
        {"zone"_L1, node->item.zone},
        {"etag"_L1, node->item.etag},
        {"parent"_L1, node->item.parent},
        {"name"_L1, node->item.name},
        {"modified"_L1, draft->modified.load()},
        {"size"_L1, draft->size.load()},
        {"open"_L1, draft->writers > 0},
        {"base"_L1, describeVersion(draft->base)},
        {"attempt"_L1,
         QJsonObject{{"document"_L1, draft->attempt.document},
                     {"signature"_L1, QString::fromLatin1(draft->attempt.signature)},
                     {"current"_L1, draft->attempt.revision == draft->revision}}},
    };
    const QByteArray json = QJsonDocument(note).toJson(QJsonDocument::Compact);
    if (json == draft->note)
        return;
    const QString path = draft->file + kNoteSuffix;
    constexpr auto kPrivate = QFile::ReadOwner | QFile::WriteOwner;
    bool saved = false;
    if (durable) {
        QSaveFile file(path);
        saved = file.open(QIODevice::WriteOnly) && file.setPermissions(kPrivate) && file.write(json) == json.size()
            && file.commit();
    } else {
        // Whole or not at all, but without waiting for the disk.
        QFile file(path + u".new"_s);
        saved = file.open(QIODevice::WriteOnly, kPrivate) && file.write(json) == json.size();
        file.close();
        saved = saved && ::rename(QFile::encodeName(file.fileName()).constData(), QFile::encodeName(path).constData()) == 0;
    }
    if (saved)
        draft->note = json;
    else
        qCWarning(lcLibrary) << "Cannot save the note about" << node->name;
}

// Whatever that upload has become, nobody waits for it any more.
void Library::forgetAttempt(const DraftPtr &draft)
{
    if (draft->attempt.open() && draft->base.document.isEmpty())
        m_leftovers.insert(draft->attempt.document);
    draft->attempt = {};
}

void Library::dropDraft(const NodePtr &node)
{
    if (!node->draft)
        return;
    QFile::remove(node->draft->file + kNoteSuffix);
    QFile::remove(node->draft->file); // open descriptors go on working
    node->draft.reset();
}

// To the trash of this computer.
void Library::rescue(const QString &file, const QString &name) const
{
    const QString folder = u"rescued-"_s + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QDir().mkpath(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation));
    if (!m_drafts.mkdir(folder))
        return;
    const QString path = m_drafts.filePath(folder + u'/' + name);
    if (QFile::rename(file, path) && QFile::moveToTrash(path))
        m_drafts.rmdir(folder);
    else
        qCWarning(lcLibrary) << "Kept in" << path;
}

void Library::adoptDrafts()
{
    // Two may claim to be the same file if the power failed at the wrong moment.
    // The one written last is right.
    QStringList files = m_drafts.entryList({u"*"_s + kDraftSuffix}, QDir::Files);
    std::ranges::sort(files, std::greater(), [this](const QString &name) {
        return QFileInfo(m_drafts.filePath(name + kNoteSuffix)).lastModified();
    });
    for (const QString &fileName : std::as_const(files)) {
        const QString path = m_drafts.filePath(fileName);
        const qint64 size = QFileInfo(path).size();
        QFile noteFile(path + kNoteSuffix);
        const QJsonObject note = noteFile.open(QIODevice::ReadOnly)
            ? QJsonDocument::fromJson(noteFile.readAll()).object()
            : QJsonObject();
        if (note["id"_L1].toString().isEmpty()) {
            // Nobody knows what this was. Not for us to throw away, though.
            if (size > 0)
                rescue(path, i18n("Recovered file"));
            else
                QFile::remove(path);
            continue;
        }
        if (note["account"_L1].toString() != m_account)
            continue;

        auto draft = std::make_shared<Draft>(path);
        draft->size = size;
        draft->modified = note["modified"_L1].toInteger();
        draft->dirty = true;
        const QJsonValue attempt = note["attempt"_L1];
        draft->attempt.document = attempt["document"_L1].toString();
        draft->attempt.signature = attempt["signature"_L1].toString().toLatin1();
        if (attempt["current"_L1].toBool())
            draft->attempt.revision = draft->revision;
        draft->base.document = note["base"_L1]["document"_L1].toString();
        draft->base.etag = note["base"_L1]["etag"_L1].toString();
        draft->base.modified = note["base"_L1]["modified"_L1].toInteger();
        draft->base.size = note["base"_L1]["size"_L1].toInteger();

        auto file = std::make_shared<Node>();
        file->item.id = note["id"_L1].toString();
        file->item.document = note["document"_L1].toString();
        file->item.zone = note["zone"_L1].toString();
        file->item.etag = note["etag"_L1].toString();
        file->item.parent = note["parent"_L1].toString();
        file->item.name = note["name"_L1].toString();
        file->item.size = draft->base.size;
        file->item.modified = draft->base.modified;
        file->name = nameFromCloud(file->item.name);

        // Cut off in the middle of writing. That must not replace the version
        // in iCloud, but it may be all there is of somebody's work.
        const bool unfinished = note["open"_L1].toBool() || note["size"_L1].toInteger() != size;
        if ((unfinished && !file->item.document.isEmpty()) || m_nodes.contains(file->item.id)) {
            file->name = markedName(file->name, i18nc("in a file name: what was saved after a crash", "recovered"));
            file->item.name = nameToCloud(file->name);
            file->item.id = newLocalId();
            file->item.document.clear();
            file->item.etag.clear();
            draft->base = {};
            draft->attempt = {};
        }
        file->draft = draft;
        draft->owner = file;
        m_nodes.insert(file->item.id, file);
        if (const NodePtr parent = m_nodes.value(file->item.parent))
            attach(file, parent, file->name);
        else
            m_orphans.append(file);
        saveNote(file);
        if (!isScratchName(file->name))
            m_news.ready.append(file->item.id);
    }
}

// ── Writing ─────────────────────────────────────────────────────────────

Result<Entry> Library::createFile(const QString &parentId, const QString &name)
{
    Entry created;
    {
        std::lock_guard lock(m_mutex);
        const NodePtr parent = node(parentId);
        if (!parent)
            return fail(Errc::NotFound, u"No such folder"_s);
        if (parent->children.contains(name))
            return fail(Errc::Exists, u"There is already a \"%1\""_s.arg(name));
        auto file = std::make_shared<Node>();
        const DraftPtr draft = newDraft(file);
        if (!draft)
            return fail(Errc::Io, qt_error_string());
        draft->writers = 1;
        draft->dirty = true; // an empty file is a file, too
        draft->modified = QDateTime::currentSecsSinceEpoch();

        file->item.name = nameToCloud(name);
        file->item.parent = parent->item.id;
        rekey(file, {});
        file->draft = draft;
        file->changedAt = Clock::now();
        attach(file, parent, name);
        saveNote(file, false);
        m_news.folders.append(parent->item.id);
        created = snapshot(file);
    }
    deliver();
    return created;
}

Result<DraftPtr> Library::openForWriting(const NodePtr &file, bool truncate, const Interrupted &interrupted)
{
    const auto join = [&]() -> Result<DraftPtr> { // m_mutex is held
        if (truncate && file->draft->truncate(0) != 0)
            return fail(Errc::Io, qt_error_string());
        ++file->draft->writers;
        saveNote(file, false);
        return file->draft;
    };

    for (int attempt = 0;; ++attempt) {
        // Based on the version in iCloud, not on the one we remember.
        const auto now = current(file, interrupted);
        if (!now)
            return fail(now.error());
        {
            std::lock_guard lock(m_mutex);
            if (file->draft)
                return join();
        }

        const DraftPtr draft = newDraft(file);
        if (!draft)
            return fail(Errc::Io, qt_error_string());
        const auto discard = [&draft](Error error) {
            QFile::remove(draft->file);
            return fail(std::move(error));
        };
        if (truncate) {
            draft->truncate(0);
        } else if (now->item.size > 0) {
            const auto reader = m_cache.open(now->item);
            const auto path = reader->file().fetchAll(interrupted);
            if (!path) {
                if (path.error().code == Errc::Changed && attempt == 0) {
                    QFile::remove(draft->file);
                    (void)children(now->item.parent, Current, interrupted);
                    continue;
                }
                return discard(path.error());
            }
            QFile source(*path);
            const auto target = draft->open();
            if (!target || !source.open(QIODevice::ReadOnly) || !copyFile(source.handle(), target->fd))
                return discard({Errc::Io, qt_error_string()});
            draft->size = source.size();
            draft->modified = now->item.modified;
        }

        std::lock_guard lock(m_mutex);
        if (file->draft) { // someone was faster
            QFile::remove(draft->file);
            return join();
        }
        draft->writers = 1;
        draft->base = now->item;
        file->draft = draft;
        if (!file->gone)
            saveNote(file, false);
        return draft;
    }
}

int Library::sync(const DraftPtr &draft)
{
    const unsigned revision = draft->revision;
    {
        std::lock_guard lock(m_mutex);
        if (!draft->dirty || draft->synced == revision)
            return 0;
    }
    const auto descriptor = draft->open();
    if (!descriptor || ::fdatasync(descriptor->fd) != 0)
        return errno;
    std::lock_guard lock(m_mutex);
    draft->synced = revision;
    return 0;
}

void Library::closeAfterWriting(const DraftPtr &draft, bool interrupted)
{
    const auto belongs = [&draft](const NodePtr &file) { return file && !file->gone && file->draft == draft; };
    {
        std::lock_guard lock(m_mutex);
        const NodePtr file = draft->owner.lock();
        if (--draft->writers > 0)
            return;
        if (!belongs(file)) {
            // Deleted, or replaced, while it was open.
            QFile::remove(draft->file + kNoteSuffix);
            QFile::remove(draft->file);
            return;
        }
        if (!draft->dirty) {
            dropDraft(file);
            return;
        }
    }
    // The contents have to be on the disk before the note says they are.
    sync(draft);
    {
        std::lock_guard lock(m_mutex);
        const NodePtr file = draft->owner.lock();
        if (!belongs(file) || draft->writers > 0)
            return;
        file->changedAt = Clock::now();
        if (interrupted && !file->item.document.isEmpty()) {
            splitDraft(file, markedName(file->name, i18nc("in a file name: what was saved after a crash", "recovered")));
        } else {
            saveNote(file);
            m_news.folders.append(file->item.parent);
            if (!isScratchName(file->name))
                m_news.ready.append(file->item.id);
        }
    }
    deliver();
}

// ── Uploading ───────────────────────────────────────────────────────────

// Finds out what has become of an upload whose answer is missing.
Result<void> Library::resolveAttempt(const NodePtr &file)
{
    Draft::Attempt attempt;
    Item item;
    {
        std::lock_guard lock(m_mutex);
        if (!file->draft)
            return {};
        attempt = file->draft->attempt;
        item = file->item;
    }
    const auto listing = m_drive.list(folderFromId(item.parent));
    if (!listing)
        return listing.error().code == Errc::NotFound ? Result<void>() : fail(listing.error());
    const auto found = std::ranges::find(listing->items, attempt.document, &Item::document);
    // A new file has arrived if there is a document of that id. For a new
    // version the contents have to tell.
    bool arrived = found != listing->items.cend();
    if (arrived && !item.document.isEmpty()) {
        const auto download = m_drive.download(*found);
        if (!download && download.error().code != Errc::NotFound)
            return fail(download.error());
        // An empty file has no address to download from, but no secrets either.
        arrived = download ? download->signature == attempt.signature : found->size == 0;
    }

    {
        std::lock_guard lock(m_mutex);
        if (file->gone || !file->draft || file->draft->attempt.signature != attempt.signature)
            return {};
        if (arrived) {
            const QString wanted = file->item.name;
            // Without a revision these were the contents of an earlier draft.
            settle(file, *found, attempt.revision.value_or(file->draft->revision - 1));
            if (item.document.isEmpty() && found->name != wanted) {
                file->item.name = found->name; // numbered by Apple
                if (const NodePtr parent = file->parent.lock())
                    attach(file, parent, nameFromCloud(found->name));
                else
                    file->name = nameFromCloud(found->name);
                saveNote(file);
            }
        } else {
            file->draft->attempt = {};
            saveNote(file);
        }
    }
    deliver();
    return {};
}

Result<std::optional<Library::Sending>> Library::prepareToSend(const QString &id)
{
    finishTrashing();
    NodePtr file;
    bool unclear = false;
    {
        std::lock_guard lock(m_mutex);
        file = node(id);
        if (!file || !file->draft || !file->draft->dirty || file->draft->writers > 0)
            return std::nullopt;
        // Or iCloud would give the new one a number.
        const bool taken = std::ranges::any_of(std::as_const(m_leaving), [&file](const Item &item) {
            return item.parent == file->item.parent && item.name == file->item.name;
        });
        if (taken)
            return fail(Errc::Server, u"The file it replaces is not deleted yet"_s);
        unclear = file->draft->attempt.open();
    }
    if (unclear) {
        if (const auto resolved = resolveAttempt(file); !resolved)
            return fail(resolved.error());
    }

    std::unique_lock lock(m_mutex);
    const NodePtr parent = file->parent.lock();
    const bool checked = parent && parent->askedAt > file->changedAt && Clock::now() - parent->askedAt < kCheckedJustNow;
    if (!file->gone && file->draft && !file->item.document.isEmpty() && !checked) {
        // Compares the draft with what is there now, see merge().
        const Item item = file->item;
        lock.unlock();
        if (parent) {
            const auto listed = children(item.parent, Current);
            if (!listed)
                return fail(listed.error().code == Errc::NotFound ? Error{Errc::Server, listed.error().message}
                                                                  : listed.error());
            lock.lock();
        } else {
            // In a folder nobody has opened since the start.
            const auto listing = m_drive.list(folderFromId(item.parent));
            if (!listing && listing.error().code != Errc::NotFound)
                return fail(listing.error());
            lock.lock();
            if (!file->gone && file->draft && !file->parent.lock()) {
                const auto &items = listing ? listing->items : QList<Item>();
                const auto there = std::ranges::find(items, item.id, &Item::id);
                if (there == items.cend())
                    vanish(file, listing ? nullptr : m_root);
                else if (isOtherVersion(*there, file->draft->base))
                    splitDraft(file, numberedName(file->name, 2));
            }
        }
    }

    std::optional<Sending> sending;
    if (!file->gone && file->draft && file->draft->dirty && file->draft->writers == 0 && !file->committing)
        sending = Sending{file, file->draft, file->draft->revision, file->item};
    lock.unlock();
    deliver();
    return sending;
}

bool Library::beginCommit(const Sending &sending, const QString &document, const QByteArray &signature)
{
    std::lock_guard lock(m_mutex);
    const NodePtr &file = sending.node;
    if (file->gone || file->committing || file->draft != sending.draft || sending.draft->writers > 0
        || sending.draft->revision != sending.revision || file->item.document != sending.item.document)
        return false;
    const bool isNew = sending.item.document.isEmpty();
    sending.draft->attempt = {isNew ? document : sending.item.document, signature, sending.revision};
    saveNote(file);
    file->committing = true;
    m_committing.insert(sending.draft->attempt.document);
    return true;
}

void Library::endCommit(const Sending &sending, const Result<Item> &result)
{
    const NodePtr &file = sending.node;
    std::optional<Item> leftover;
    std::optional<Item> misplaced;
    QString wantedName;
    QString wantedParent;
    {
        std::lock_guard lock(m_mutex);
        const QString document = sending.draft->attempt.document;
        const bool isNew = sending.item.document.isEmpty();
        const bool ours = !file->gone && file->draft == sending.draft;
        file->committing = false;
        file->changedAt = Clock::now(); // listings asked for until now know nothing of this
        m_committing.remove(result ? result->document : document);
        m_committing.remove(document);
        if (!result) {
            // A plain "no" settles it. After a broken connection it may be
            // either way, and the next attempt starts with finding out.
            if (!result.error().unclear)
                sending.draft->attempt = {};
            if (ours)
                saveNote(file);
            else if (isNew && sending.draft->attempt.open())
                m_leftovers.insert(document);
        } else if (ours) {
            wantedName = file->item.name;
            wantedParent = file->item.parent;
            const bool moved = wantedName != sending.item.name || wantedParent != sending.item.parent;
            settle(file, *result, sending.revision);
            if (moved) {
                if (result->name != wantedName || wantedParent != result->parent)
                    misplaced = *result;
            } else if (result->name != sending.item.name && isNew) {
                // Another device had used the name in the meantime.
                file->item.name = result->name;
                if (const NodePtr parent = file->parent.lock())
                    attach(file, parent, nameFromCloud(result->name));
                else
                    file->name = nameFromCloud(result->name);
                saveNote(file);
            }
        } else if (isNew) {
            leftover = *result; // deleted while it was on its way
            m_removed.insert(leftover->id, Clock::now());
        }
    }
    m_listed.notify_all(); // see waitForCommit()

    if (leftover) {
        if (const auto trashed = trashNow(*leftover); !trashed) {
            qCWarning(lcLibrary) << "Left behind for now:" << leftover->name << trashed.error().message;
            std::lock_guard lock(m_mutex);
            m_leftovers.insert(leftover->document);
        }
    }
    if (misplaced) {
        // Moved or renamed while it was being sent. Now it can follow.
        std::optional<Error> error;
        Item now = *misplaced;
        if (wantedParent != now.parent) {
            if (auto moved = m_drive.move(now, wantedParent))
                now = *moved;
            else
                error = moved.error();
        }
        if (!error && now.name != wantedName) {
            if (auto renamed = m_drive.rename(now, wantedName))
                now = *renamed;
            else
                error = renamed.error();
        }
        if (error)
            qCWarning(lcLibrary) << "Cannot rename" << misplaced->name << "to" << wantedName << error->message;
        std::lock_guard lock(m_mutex);
        const NodePtr parent = node(now.parent);
        if (m_nodes.contains(now.id) && parent)
            adoptItem(now, parent)->changedAt = Clock::now();
    }
    deliver();
}

} // namespace icloud
