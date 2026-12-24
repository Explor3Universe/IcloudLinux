// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "session.h"

#include <QList>
#include <QMetaType>

namespace icloud {

inline const QString kRootId = QStringLiteral("FOLDER::com.apple.CloudDocs::root");
inline const QString kTrashId = QStringLiteral("FOLDER::com.apple.CloudDocs::TRASH_ROOT");

struct Item {
    enum Type { File, Folder, Library };

    QString id;       // "drivewsid": type, zone and document id in one
    QString document; // "docwsid"
    QString zone;
    QString etag;
    QString parent;
    QString name; // with the extension
    Type type = File;
    qint64 size = 0;
    qint64 modified = 0; // seconds since the epoch
    int children = -1;   // direct ones of a folder, -1 if unknown
    QString restorePath; // in the trash: where it was
    qint64 expires = 0;  // in the trash: when Apple erases it
    QString owner;       // in someone else's shared folder
    QJsonObject share;

    bool isFolder() const { return type != File; }
};

struct Listing {
    QList<Item> items;
    // False if Apple says there is more than it sent. What is missing then has
    // not necessarily gone.
    bool complete = true;
};

struct Storage {
    struct Part {
        QString key;
        QString label;
        QString color;
        qint64 bytes = 0;
    };
    qint64 used = 0;
    qint64 total = 0;
    QList<Part> parts;
};

struct Download {
    QByteArray url;
    QByteArray signature; // changes with the contents
    // A folder posing as a file (Pages, Keynote). It arrives as an archive
    // whose size has nothing to do with the one in the listing.
    bool package = false;
};

// Contents that have arrived at Apple, but do not belong to any file yet. If
// only the last step fails, there is no need to send them again.
struct UploadReceipt {
    QString document;
    QString zone;
    QJsonObject stored;
    qint64 size = 0;
    qint64 modified = 0; // of the local file
    std::chrono::steady_clock::time_point at;
};

struct UploadJob {
    QString file; // on the local disk
    QString name;
    Item folder;
    QString replaces; // document id to overwrite; empty makes a new file
    qint64 modified = 0;
    std::function<void(qint64 sent)> progress;
    // Asked once the contents are there and before they take effect, with the
    // document id a new file will get and the signature download() will report
    // for them. False leaves everything as it was.
    std::function<bool(const QString &document, const QByteArray &signature)> confirm;
    // Kept from one attempt to the next as long as the file stays the same.
    std::optional<UploadReceipt> *receipt = nullptr;
    CancelPtr cancel;
};

// iCloud Drive as its web client sees it. Blocking, for use from any thread.
class DriveApi
{
public:
    explicit DriveApi(HttpClient &http, Session &session) : m_http(http), m_session(session) { }

    Result<Listing> list(const Item &folder);
    Result<Item> createFolder(const QString &parentId, const QString &name);
    Result<Item> rename(const Item &item, const QString &name);
    Result<Item> move(const Item &item, const QString &folderId);

    // To "Recently Deleted" and back.
    // One request for all; the results are in the order of the items.
    Result<QList<Result<Item>>> trash(const QList<Item> &items);
    Result<Item> restore(const Item &item);
    Result<void> erase(const Item &item);

    Result<Download> download(const Item &item);
    // A file that is there already is kept under a numbered name unless the job
    // says to replace it.
    Result<Item> upload(const UploadJob &job);

    Result<Storage> storage();

private:
    using Change = std::function<Result<Item>(const Item &)>;
    Result<Item> insist(const Item &item, const QString &folderId, const Change &change);
    Result<UploadReceipt> sendContents(const UploadJob &job);
    Result<Item> single(const QString &path, QJsonObject body, const QString &listKey);
    Result<QList<Result<Item>>> change(const QString &path, const QJsonObject &body, const QString &listKey,
                                       std::chrono::seconds grace = HttpRequest().grace);

    HttpClient &m_http;
    Session &m_session;
    // Two changes at once make Apple turn one of them away.
    std::mutex m_changing;
};

// An id says all a request needs to know about a folder.
Item folderFromId(const QString &id);

// For tests.
Item itemFromJson(const QJsonObject &json);
QString joinName(const QString &name, const QString &extension);

} // namespace icloud

Q_DECLARE_METATYPE(icloud::Item)
