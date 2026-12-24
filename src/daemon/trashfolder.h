// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "library.h"

namespace icloud {

// File managers keep the trash of a drive in ".Trash-<uid>" at its top, laid
// out as "files" and "info". Taken literally, deleting a file would upload it
// once more into such a folder. Here "files" is a view of iCloud's "Recently
// Deleted" instead, so the Delete key does the same as on a Mac. "info" is an
// ordinary folder on this computer, and so are files iCloud has never seen.
class TrashFolder
{
public:
    TrashFolder(Library &library, const QString &directory);

    // "/.Trash-1000" or below.
    bool contains(const QString &path) const;
    QString name() const { return m_name; }

    // Where a path is on this computer, unless it is in iCloud.
    QString localPath(const QString &path) const;
    bool isFilesFolder(const QString &path) const;
    QStringList itemNames() const; // of "files"

    // Something in iCloud's trash: right in "files", or inside of a folder
    // there. No value means that the path is one of this computer.
    Result<std::optional<Item>> item(const QString &path);
    Result<QList<std::pair<QString, Item>>> inside(const QString &path);

    // These return 0 or an errno.
    int moveIn(const Entry &entry, const QString &path);
    int moveOut(const QString &path, const QString &parentId, const QString &name);
    int erase(const QString &path);
    // Drops what was restored or erased elsewhere.
    void refresh();

private:
    QStringList parts(const QString &path) const; // below "files"
    void saveLocked() const;
    Result<QList<std::pair<QString, Item>>> left(const QString &top, const Item &folder);
    void forgetLocked(const QString &top);

    Library &m_library;
    QString m_name;
    QDir m_directory;
    mutable std::mutex m_mutex;
    QHash<QString, Item> m_items; // by the name in "files"
    // Apple can only erase a deleted folder as a whole. Emptying one step by
    // step is remembered here, and takes effect when the folder itself goes.
    struct Emptying {
        QHash<QString, QList<Item>> inside; // by the id of the folder
        QSet<QString> gone;
    };
    QHash<QString, Emptying> m_emptying; // by the name in "files"
    std::chrono::steady_clock::time_point m_refreshedAt;
};

} // namespace icloud
