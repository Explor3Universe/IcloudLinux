// SPDX-License-Identifier: GPL-3.0-or-later
#include "dbusinterface.h"

#include "names.h"

#include <QDBusConnection>
#include <QDBusMetaType>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace icloud {

namespace {

QVariantMap describe(const Entry &entry)
{
    return {
        {u"id"_s, entry.item.id},
        {u"name"_s, entry.name},
        {u"path"_s, entry.path},
        {u"parent"_s, entry.item.parent},
        {u"folder"_s, entry.item.isFolder()},
        {u"library"_s, entry.item.type == Item::Library},
        {u"size"_s, entry.size()},
        {u"modified"_s, entry.modified()},
        {u"children"_s, entry.item.children},
        {u"pending"_s, bool(entry.draft)},
    };
}

QVariantMap describe(const Item &item)
{
    Entry entry;
    entry.item = item;
    entry.name = nameFromCloud(item.name);
    QVariantMap map = describe(entry);
    map[u"restorePath"_s] = item.restorePath;
    map[u"expires"_s] = item.expires;
    return map;
}

QVariantMap describe(const Transfer &transfer)
{
    static const QStringList states{u"queued"_s, u"running"_s, u"waiting"_s, u"failed"_s, u"done"_s};
    return {
        {u"id"_s, transfer.id},
        {u"upload"_s, transfer.kind == Transfer::Upload},
        {u"state"_s, states[transfer.state]},
        {u"name"_s, transfer.name},
        {u"item"_s, transfer.item},
        {u"file"_s, transfer.file},
        {u"total"_s, transfer.total},
        {u"done"_s, transfer.done},
        {u"error"_s, transfer.error ? transfer.error->name() : QString()},
        {u"message"_s, transfer.error ? transfer.error->message : QString()},
    };
}

template<typename T>
VariantMapList describeAll(const QList<T> &list)
{
    VariantMapList result;
    result.reserve(list.size());
    for (const T &one : list)
        result.append(describe(one));
    return result;
}

} // namespace

void DBusInterface::registerTypes()
{
    qDBusRegisterMetaType<VariantMapList>();
}

DBusInterface::DBusInterface(Service &service) : QDBusAbstractAdaptor(&service), m_service(service)
{
    setAutoRelaySignals(false);
    m_pool.setMaxThreadCount(8);
    connect(&service, &Service::changed, this, &DBusInterface::announceProperties);
    connect(&service.library(), &Library::folderChanged, this, &DBusInterface::FolderChanged);
    connect(&service.library(), &Library::trashChanged, this, &DBusInterface::TrashChanged);
    connect(&service.transfers(), &Transfers::changed, this,
            [this](const Transfer &transfer) { Q_EMIT TransferChanged(describe(transfer)); });
    connect(&service.transfers(), &Transfers::removed, this, &DBusInterface::TransferRemoved);
}

template<typename Work>
void DBusInterface::answer(const QDBusMessage &message, Work work)
{
    message.setDelayedReply(true);
    m_pool.start([message, work = std::move(work)] {
        const auto result = work();
        QDBusMessage reply;
        if (!result) {
            reply = message.createErrorReply(kAppId + u".Error."_s + result.error().name(), result.error().message);
        } else if constexpr (std::is_void_v<typename decltype(result)::value_type>) {
            reply = message.createReply();
        } else {
            reply = message.createReply(QVariant::fromValue(*result));
        }
        QDBusConnection::sessionBus().send(reply);
    });
}

void DBusInterface::announceProperties()
{
    auto signal = QDBusMessage::createSignal(u"/io/github/Explor3Universe/LinuxIcloud"_s,
                                             u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s);
    signal << kAppId
           << QVariantMap{{u"Status"_s, status()}, {u"Storage"_s, storage()}, {u"Settings"_s, settings()}}
           << QStringList();
    QDBusConnection::sessionBus().send(signal);
}

QVariantMap DBusInterface::status() const
{
    const Account account = m_service.account();
    return {
        {u"state"_s, m_service.stateName()},
        {u"error"_s, m_service.lastError()},
        {u"name"_s, account.name},
        {u"email"_s, account.email},
        {u"mountPoint"_s, m_service.mountPoint()},
        {u"mounted"_s, m_service.mounted()},
    };
}

QVariantMap DBusInterface::storage() const
{
    const icloud::Storage storage = m_service.storage();
    QVariantMap parts;
    for (const auto &part : storage.parts)
        parts.insert(part.key, part.bytes);
    return {{u"used"_s, storage.used}, {u"total"_s, storage.total}, {u"parts"_s, parts}};
}

QVariantMap DBusInterface::settings() const
{
    return {{u"mount"_s, m_service.mountEnabled()},
            {u"cacheLimit"_s, m_service.cacheLimit()},
            {u"cacheUsed"_s, m_service.cacheUsed()}};
}

void DBusInterface::SignIn() { m_service.signIn(); }
void DBusInterface::CancelSignIn() { m_service.cancelSignIn(); }
void DBusInterface::SignOut() { m_service.signOut(); }

VariantMapList DBusInterface::List(const QString &folder, bool refresh, const QDBusMessage &message)
{
    answer(message, [this, folder, refresh]() -> Result<VariantMapList> {
        const auto children = m_service.library().children(folder.isEmpty() ? kRootId : folder,
                                                           refresh ? Library::Current : Library::Recent);
        if (!children)
            return fail(children.error());
        QList<Entry> shown;
        for (const Entry &entry : *children) {
            if (!isScratchName(entry.name))
                shown.append(entry);
        }
        return describeAll(shown);
    });
    return {};
}

VariantMapList DBusInterface::Recent(int count, const QDBusMessage &message)
{
    answer(message, [this, count]() -> Result<VariantMapList> {
        const auto files = m_service.library().recentFiles(std::clamp(count, 1, 200));
        return files ? Result<VariantMapList>(describeAll(*files)) : fail(files.error());
    });
    return {};
}

QVariantMap DBusInterface::CreateFolder(const QString &parent, const QString &name, const QDBusMessage &message)
{
    answer(message, [this, parent, name]() -> Result<QVariantMap> {
        const auto folder = m_service.library().createFolder(parent.isEmpty() ? kRootId : parent, name.trimmed());
        return folder ? Result<QVariantMap>(describe(*folder)) : fail(folder.error());
    });
    return {};
}

QVariantMap DBusInterface::Rename(const QString &id, const QString &name, const QDBusMessage &message)
{
    answer(message, [this, id, name]() -> Result<QVariantMap> {
        const auto entry = m_service.library().entry(id);
        if (!entry)
            return fail(entry.error());
        const QString wanted = name.trimmed();
        if (wanted.isEmpty())
            return fail(Errc::Refused, u"A name is needed"_s);
        // Unlike a rename in the file system, this never replaces a file.
        const auto siblings = m_service.library().children(entry->item.parent, Library::Known);
        if (siblings && std::ranges::any_of(*siblings, [&](const Entry &other) {
                return other.name == wanted && other.item.id != entry->item.id;
            }))
            return fail(Errc::Exists, u"There is already a \"%1\""_s.arg(wanted));
        const auto renamed = m_service.library().rename(id, entry->item.parent, wanted);
        return renamed ? Result<QVariantMap>(describe(*renamed)) : fail(renamed.error());
    });
    return {};
}

void DBusInterface::Move(const QStringList &ids, const QString &folder, const QDBusMessage &message)
{
    answer(message, [this, ids, folder]() -> Result<void> {
        const QString target = folder.isEmpty() ? kRootId : folder;
        const auto existing = m_service.library().children(target, Library::Known);
        if (!existing)
            return fail(existing.error());
        for (const QString &id : ids) {
            const auto entry = m_service.library().entry(id);
            if (!entry)
                return fail(entry.error());
            if (entry->item.parent == target)
                continue;
            if (std::ranges::any_of(*existing, [&](const Entry &other) { return other.name == entry->name; }))
                return fail(Errc::Exists, u"There is already a \"%1\""_s.arg(entry->name));
            if (const auto moved = m_service.library().rename(id, target, entry->name); !moved)
                return fail(moved.error());
        }
        return {};
    });
}

void DBusInterface::Trash(const QStringList &ids, const QDBusMessage &message)
{
    answer(message, [this, ids]() -> Result<void> {
        for (const QString &id : ids) {
            if (const auto trashed = m_service.library().trashSoon(id, Library::Rescue); !trashed)
                return fail(trashed.error());
        }
        return {}; // failures later on are reported by the service
    });
}

VariantMapList DBusInterface::ListTrash(const QDBusMessage &message)
{
    answer(message, [this]() -> Result<VariantMapList> {
        const auto items = m_service.library().trashed();
        return items ? Result<VariantMapList>(describeAll(*items)) : fail(items.error());
    });
    return {};
}

void DBusInterface::Restore(const QStringList &ids, const QDBusMessage &message)
{
    answer(message, [this, ids] {
        return forTrashed(ids, [this](const Item &item) -> Result<void> {
            const auto restored = m_service.library().restore(item);
            return restored ? Result<void>() : fail(restored.error());
        });
    });
}

void DBusInterface::Erase(const QStringList &ids, const QDBusMessage &message)
{
    answer(message, [this, ids] {
        return forTrashed(ids, [this](const Item &item) { return m_service.library().erase(item); });
    });
}

Result<void> DBusInterface::forTrashed(const QStringList &ids, const std::function<Result<void>(const Item &)> &act)
{
    const auto items = m_service.library().trashed();
    if (!items)
        return fail(items.error());
    for (const QString &id : ids) {
        const auto item = std::ranges::find(*items, id, &Item::id);
        if (item == items->cend())
            return fail(Errc::NotFound, u"It is no longer in the trash"_s);
        if (const auto done = act(*item); !done)
            return done;
    }
    return {};
}

void DBusInterface::Upload(const QStringList &files, const QString &folder)
{
    m_service.transfers().upload(files, folder.isEmpty() ? kRootId : folder);
}

void DBusInterface::Download(const QStringList &ids, const QString &directory)
{
    m_service.transfers().download(ids, directory);
}

VariantMapList DBusInterface::Transfers() { return describeAll(m_service.transfers().all()); }
void DBusInterface::CancelTransfer(qulonglong id) { m_service.transfers().cancel(id); }
void DBusInterface::RetryTransfer(qulonglong id) { m_service.transfers().retry(id); }
void DBusInterface::ClearTransfers() { m_service.transfers().clearFinished(); }

void DBusInterface::RefreshStorage() { m_service.refreshStorage(); }
void DBusInterface::SetMountEnabled(bool enabled) { m_service.setMountEnabled(enabled); }
void DBusInterface::SetCacheLimit(qlonglong bytes) { m_service.setCacheLimit(std::max<qlonglong>(0, bytes)); }

void DBusInterface::ClearCache()
{
    m_service.clearCache();
    announceProperties();
}

} // namespace icloud
