// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "contentcache.h"

#include <QObject>
#include <QSet>
#include <QTimer>

namespace icloud {

struct Node;
using NodePtr = std::shared_ptr<Node>;

// Contents written on this computer that iCloud does not have yet. They live
// in a file of their own, with a note next to it that says where they belong,
// until the upload is through.
class Draft
{
public:
    // Open only while someone needs it: there may be thousands of drafts.
    class Descriptor
    {
    public:
        explicit Descriptor(int fd) : fd(fd) { }
        ~Descriptor();
        const int fd;
    };
    using DescriptorPtr = std::shared_ptr<Descriptor>;

    explicit Draft(QString file) : file(std::move(file)) { }
    DescriptorPtr open(int flags = 0); // null on failure, see errno

    // All return 0 or an errno.
    int write(const char *data, size_t size, qint64 offset);
    int append(const char *data, size_t size);
    int truncate(qint64 size);

    const QString file;
    std::atomic<qint64> size = 0;
    std::atomic<qint64> modified = 0;
    std::atomic_uint revision = 0; // grows with every change
    std::atomic_bool dirty = false;

    // The rest is guarded by the library.
    int writers = 0;
    std::optional<unsigned> synced; // the revision that is safe on the disk
    std::weak_ptr<Node> owner;
    Item base; // what iCloud had when this was begun; empty for a new file
    // An upload that may or may not have come through: the answer is missing.
    struct Attempt {
        QString document; // for a new file: the id it would have got
        QByteArray signature; // of the contents
        std::optional<unsigned> revision; // of this draft, if it was this one
        bool open() const { return !signature.isEmpty(); }
    };
    Attempt attempt;
    QByteArray note; // as last saved

private:
    int writeAt(int fd, const char *data, size_t size, qint64 offset);
    void touched(qint64 end);

    std::mutex m_mutex;
    std::weak_ptr<Descriptor> m_descriptor;
};
using DraftPtr = std::shared_ptr<Draft>;

// A snapshot of one file or folder.
struct Entry {
    Item item;
    QString name; // as this computer sees it
    QString path; // "/Documents/report.pdf", "/" for the drive itself
    DraftPtr draft;
    NodePtr node; // to ask again later, whatever it is called by then
    unsigned ownVersion = 0; // grows when changes made here have reached iCloud

    qint64 size() const { return draft ? draft->size.load() : item.size; }
    qint64 modified() const { return draft && draft->modified ? draft->modified.load() : item.modified; }
    bool unsent() const { return draft && draft->dirty; }
    bool local() const { return item.document.isEmpty(); } // not in iCloud at all yet
};

// Whether the contents differ. The etag alone also changes with the name.
bool isOtherVersion(const Item &now, const Item &base);

// iCloud Drive as a tree that fills up as it is looked at. Nothing runs on a
// timer: a folder is listed when someone opens it, and what they see is
// refreshed behind their back if it is not brand new. Safe to use from any
// thread; most calls may block on the network.
//
// Rules that keep files safe:
//  - A draft never replaces a version it was not based on. If another device
//    was faster, both are kept.
//  - What was not finished never replaces a finished version.
//  - Nobody's changes are thrown away without asking: they go to the trash.
class Library : public QObject
{
    Q_OBJECT
public:
    enum Freshness {
        Known, // whatever is known; asks iCloud only if nothing is
        Recent, // the same, and refreshes in the background if older than a moment
        Current, // asks iCloud
    };

    Library(DriveApi &drive, ContentCache &cache, const QString &draftDirectory);
    ~Library() override;

    Result<Entry> find(const QString &path, const Interrupted &interrupted = {});
    Result<Entry> entry(const QString &id) const;
    Entry look(const NodePtr &node) const;
    // Before reading or changing contents: makes sure this is what iCloud has,
    // unless that was checked a moment ago or there is no connection.
    Result<Entry> current(const NodePtr &node, const Interrupted &interrupted);
    Result<QList<Entry>> children(const QString &folderId, Freshness freshness,
                                  const Interrupted &interrupted = {});
    // The most recently changed files of the drive and its top folders.
    Result<QList<Entry>> recentFiles(int count);

    Result<Entry> createFolder(const QString &parentId, const QString &name);
    // Moves and renames in one go. An existing file of that name is replaced.
    Result<Entry> rename(const QString &id, const QString &parentId, const QString &name);

    // What happens to contents that iCloud does not have.
    enum Unsent {
        Discard, // the user has deleted the file
        Rescue, // the user expects to find it in the trash: this computer's
    };
    // Returns the item as it now is in the trash.
    Result<Item> trash(const QString &id, Unsent unsent);
    // Gone from the tree at once, from iCloud a moment later, together with
    // whatever else is deleted until then. A folder that is emptied and then
    // removed goes to the trash in one piece.
    Result<void> trashSoon(const QString &id, Unsent unsent);
    // The same for a folder, but only an empty one.
    Result<void> trashEmptyFolder(const QString &id, const Interrupted &interrupted);
    // Sends off what is waiting. Anything that may need a name which has just
    // become free has to do this first.
    void finishTrashing();
    // The same without waiting, when the connection is back.
    void sendTrashSoon();

    Result<QList<Item>> trashed();
    Result<QList<Item>> insideTrashed(const Item &folder);
    Result<Entry> restore(const Item &item);
    Result<void> erase(const Item &item); // for good, and only from the trash

    // Writing. Every open is matched by one close. "Interrupted" is a close
    // the program never asked for.
    Result<Entry> createFile(const QString &parentId, const QString &name);
    Result<DraftPtr> openForWriting(const NodePtr &node, bool truncate, const Interrupted &interrupted);
    void closeAfterWriting(const DraftPtr &draft, bool interrupted = false);
    // Before close() returns to a program: from here on not even a power cut
    // may harm what it has written. It may not be done, though: this also
    // happens when it starts another program. Returns 0 or an errno.
    int sync(const DraftPtr &draft);

    // Uploading. Nothing to send, or not now, is no error.
    struct Sending {
        NodePtr node;
        DraftPtr draft;
        unsigned revision = 0;
        Item item; // where to and under which name; with a document: replaces it
    };
    Result<std::optional<Sending>> prepareToSend(const QString &id);
    // Between these two the file is busy: nobody renames or replaces it, and
    // what a listing says about it does not count.
    bool beginCommit(const Sending &sending, const QString &document, const QByteArray &signature);
    void endCommit(const Sending &sending, const Result<Item> &result);

    // Someone else put a new item there (an upload from the app).
    void added(const Item &item);

    // Starts over for this account and announces its drafts from earlier.
    void open(const QString &account);

Q_SIGNALS:
    void folderChanged(const QString &id, const QString &path);
    void draftReady(const QString &id);
    void draftGone(const QString &id);
    void trashChanged();
    void trashingFailed(const QString &name, const icloud::Error &error);

private:
    using Clock = std::chrono::steady_clock;
    struct Flight {
        NodePtr folder;
        bool done = false;
        std::optional<Error> error;
    };
    // Signals wait here until the lock is off.
    struct News {
        QStringList folders;
        QStringList ready;
        QStringList gone;
    };

    // All of these expect m_mutex to be held.
    NodePtr node(const QString &id) const;
    Entry snapshot(const NodePtr &node) const;
    QString pathOf(const NodePtr &node) const;
    void attach(const NodePtr &node, const NodePtr &parent, const QString &name);
    void detach(const NodePtr &node);
    void remove(const NodePtr &node); // from the tree, without its contents
    void vanish(const NodePtr &node, const NodePtr &refuge); // deleted on another device
    void discard(const NodePtr &node, Unsent unsent); // deleted here
    NodePtr adoptItem(const Item &item, const NodePtr &parent);
    bool merge(const NodePtr &folder, const Listing &listing, Clock::time_point askedAt);
    void rekey(const NodePtr &node, const Item &item);
    void settle(const NodePtr &node, const Item &item, unsigned revision);
    void splitDraft(const NodePtr &node, const QString &name);
    std::shared_ptr<Flight> startListing(const NodePtr &folder, bool ahead = false);
    bool wait(std::unique_lock<std::mutex> &lock, const std::shared_ptr<Flight> &flight,
              const Interrupted &interrupted);
    void waitForCommit(std::unique_lock<std::mutex> &lock, const NodePtr &node);
    void forgetAttempt(const DraftPtr &draft);
    void saveNote(const NodePtr &node, bool durable = true) const;
    void dropDraft(const NodePtr &node);
    void rescue(const QString &file, const QString &name) const;
    DraftPtr newDraft(const NodePtr &owner) const;

    // The rest must not hold it.
    void deliver();
    Result<void> resolveAttempt(const NodePtr &node);
    void listFolder(const Item &folder, const std::shared_ptr<Flight> &flight, bool ahead);
    Result<Item> trashNow(const Item &item);
    Result<Item> withCurrentItem(const QString &id, const std::function<Result<Item>(const Item &)> &change);
    void adoptDrafts();

    DriveApi &m_drive;
    ContentCache &m_cache;
    QDir m_drafts;
    QString m_account;

    mutable std::mutex m_mutex;
    std::condition_variable m_listed;
    NodePtr m_root;
    QHash<QString, NodePtr> m_nodes;
    QList<NodePtr> m_orphans; // drafts in folders not listed yet
    // Files get their iCloud id with the first upload; whoever still holds the
    // one from before finds them through this.
    QHash<QString, QString> m_aliases;
    QHash<QString, Clock::time_point> m_removed;
    QHash<QString, std::shared_ptr<Flight>> m_flights;
    QHash<QString, Item> m_leaving; // deleted here, still in iCloud
    QSet<QString> m_leftovers; // documents nobody wants, should they turn up
    QSet<QString> m_committing; // documents between beginCommit and endCommit
    News m_news;
    std::recursive_mutex m_delivering; // keeps the signals in order

    std::mutex m_trashing;
    std::atomic_int m_trashHolds = 0; // more may be about to join
    QTimer m_trashTimer;
    QThreadPool m_pool;
};

} // namespace icloud
