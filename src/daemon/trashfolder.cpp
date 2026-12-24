// SPDX-License-Identifier: GPL-3.0-or-later
#include "trashfolder.h"

#include "names.h"

#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>

#include <algorithm>
#include <unistd.h>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace icloud {

TrashFolder::TrashFolder(Library &library, const QString &directory)
    : m_library(library), m_name(u".Trash-%1"_s.arg(::getuid())), m_directory(directory)
{
    for (const QString &part : {u"files"_s, u"info"_s})
        m_directory.mkpath(part);
    for (const QString &part : {u"."_s, u"files"_s, u"info"_s})
        QFile::setPermissions(m_directory.filePath(part),
                              QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    QFile file(m_directory.filePath(u"items.json"_s));
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonObject saved = QJsonDocument::fromJson(file.readAll()).object();
    for (auto it = saved.begin(); it != saved.end(); ++it) {
        const QJsonObject json = it.value().toObject();
        Item item = folderFromId(json["id"_L1].toString());
        item.type = json["folder"_L1].toBool() ? Item::Folder : Item::File;
        item.etag = json["etag"_L1].toString();
        item.name = json["name"_L1].toString();
        item.size = json["size"_L1].toInteger();
        item.modified = json["modified"_L1].toInteger();
        m_items.insert(it.key(), item);
    }
}

void TrashFolder::saveLocked() const
{
    QJsonObject json;
    for (auto it = m_items.begin(); it != m_items.end(); ++it) {
        json[it.key()] = QJsonObject{
            {"id"_L1, it->id},       {"folder"_L1, it->isFolder()}, {"etag"_L1, it->etag},
            {"name"_L1, it->name},   {"size"_L1, it->size},         {"modified"_L1, it->modified},
        };
    }
    QSaveFile file(m_directory.filePath(u"items.json"_s));
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(json).toJson(QJsonDocument::Compact));
        file.commit();
    }
}

bool TrashFolder::contains(const QString &path) const
{
    return QStringView(path).sliced(1).startsWith(m_name)
        && (path.size() == m_name.size() + 1 || path[m_name.size() + 1] == u'/');
}

QString TrashFolder::localPath(const QString &path) const
{
    return m_directory.path() + QStringView(path).sliced(m_name.size() + 1);
}

bool TrashFolder::isFilesFolder(const QString &path) const
{
    return QStringView(path).sliced(m_name.size() + 1) == "/files"_L1;
}

QStringList TrashFolder::parts(const QString &path) const
{
    const QStringView rest = QStringView(path).sliced(m_name.size() + 1);
    return rest.startsWith("/files/"_L1) ? rest.sliced(7).toString().split(u'/', Qt::SkipEmptyParts) : QStringList();
}

QStringList TrashFolder::itemNames() const
{
    std::lock_guard lock(m_mutex);
    return m_items.keys();
}

Result<QList<std::pair<QString, Item>>> TrashFolder::left(const QString &top, const Item &folder)
{
    std::unique_lock lock(m_mutex);
    if (!m_emptying[top].inside.contains(folder.id)) {
        lock.unlock();
        const auto items = m_library.insideTrashed(folder);
        if (!items)
            return fail(items.error());
        lock.lock();
        m_emptying[top].inside.insert(folder.id, *items);
    }
    const Emptying &emptying = m_emptying[top];
    QList<std::pair<QString, Item>> left;
    for (const Item &item : emptying.inside.value(folder.id)) {
        if (!emptying.gone.contains(item.id))
            left.append({nameFromCloud(item.name), item});
    }
    return left;
}

Result<QList<std::pair<QString, Item>>> TrashFolder::inside(const QString &path)
{
    const auto folder = item(path);
    if (!folder)
        return fail(folder.error());
    if (!*folder || !(*folder)->isFolder())
        return fail(Errc::NotFound, u"Not a folder"_s);
    return left(parts(path).first(), **folder);
}

// A folder that comes or goes starts over: what was hidden in it shows again.
void TrashFolder::forgetLocked(const QString &top)
{
    m_items.remove(top);
    m_emptying.remove(top);
}

Result<std::optional<Item>> TrashFolder::item(const QString &path)
{
    const QStringList names = parts(path);
    if (names.isEmpty())
        return std::nullopt;
    Item current;
    {
        std::lock_guard lock(m_mutex);
        const auto found = m_items.constFind(names.first());
        if (found == m_items.cend())
            return std::nullopt;
        current = *found;
    }
    for (qsizetype i = 1; i < names.size(); ++i) {
        const auto items = current.isFolder() ? left(names.first(), current) : fail(Errc::NotFound, u"Not a folder"_s);
        if (!items)
            return fail(items.error());
        const auto next = std::ranges::find(*items, names[i], &std::pair<QString, Item>::first);
        if (next == items->cend())
            return fail(Errc::NotFound, u"No such file"_s);
        current = next->second;
    }
    return current;
}

int TrashFolder::moveIn(const Entry &entry, const QString &path)
{
    const QStringList names = parts(path);
    if (names.size() != 1)
        return EPERM;
    if (entry.unsent()) {
        // iCloud has not seen these contents, so they stay on this computer.
        if (::link(QFile::encodeName(entry.draft->file).constData(), QFile::encodeName(localPath(path)).constData()) != 0)
            return errno;
        const auto trashed = m_library.trash(entry.item.id, Library::Discard);
        if (trashed)
            return 0;
        QFile::remove(localPath(path));
        return trashed.error().toErrno();
    }
    const auto trashed = m_library.trash(entry.item.id, Library::Rescue);
    if (!trashed)
        return trashed.error().toErrno();
    std::lock_guard lock(m_mutex);
    forgetLocked(names.first());
    m_items.insert(names.first(), *trashed);
    saveLocked();
    return 0;
}

int TrashFolder::moveOut(const QString &path, const QString &parentId, const QString &name)
{
    const auto trashed = item(path);
    if (!trashed)
        return trashed.error().toErrno();
    const QStringList names = parts(path);
    if (!*trashed || names.size() != 1)
        return EXDEV; // the caller copies it
    auto restored = m_library.restore(**trashed);
    if (!restored)
        return restored.error().toErrno();
    {
        std::lock_guard lock(m_mutex);
        forgetLocked(names.first());
        saveLocked();
    }
    if (restored->item.parent != parentId || restored->name != name) {
        if (auto moved = m_library.rename(restored->item.id, parentId, name); !moved)
            return moved.error().toErrno();
    }
    return 0;
}

int TrashFolder::erase(const QString &path)
{
    const auto trashed = item(path);
    if (!trashed)
        return trashed.error().toErrno();
    if (!*trashed)
        return ENOENT;
    const Item &item = **trashed;
    if (item.isFolder()) {
        // A tool that cleans up empty folders must not take a full one for one.
        const auto rest = inside(path);
        if (!rest)
            return rest.error().toErrno();
        if (!rest->isEmpty())
            return ENOTEMPTY;
    }
    const QStringList names = parts(path);
    if (names.size() > 1) {
        std::lock_guard lock(m_mutex);
        m_emptying[names.first()].gone.insert(item.id);
        return 0;
    }
    if (auto erased = m_library.erase(item); !erased && erased.error().code != Errc::NotFound)
        return erased.error().toErrno();
    std::lock_guard lock(m_mutex);
    forgetLocked(names.first());
    saveLocked();
    return 0;
}

void TrashFolder::refresh()
{
    {
        std::lock_guard lock(m_mutex);
        const auto now = std::chrono::steady_clock::now();
        if (m_items.isEmpty() || (m_refreshedAt.time_since_epoch().count() && now - m_refreshedAt < 60s))
            return;
        m_refreshedAt = now;
    }
    const auto current = m_library.trashed();
    if (!current)
        return;
    QHash<QString, Item> present;
    for (const Item &item : *current)
        present.insert(item.id, item);

    std::lock_guard lock(m_mutex);
    QStringList gone;
    for (auto it = m_items.begin(); it != m_items.end();) {
        if (const auto found = present.constFind(it->id); found != present.cend()) {
            *it++ = *found;
        } else {
            gone.append(it.key());
            m_emptying.remove(it.key());
            it = m_items.erase(it);
        }
    }
    for (const QString &name : std::as_const(gone))
        m_directory.remove(u"info/"_s + name + u".trashinfo"_s);
    if (!gone.isEmpty())
        saveLocked();
}

} // namespace icloud
