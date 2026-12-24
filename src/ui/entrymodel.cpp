// SPDX-License-Identifier: GPL-3.0-or-later
#include "entrymodel.h"

#include "cloud.h"

#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QMimeDatabase>
#include <QSet>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace {

// Beyond this many changes at once nobody can follow what moves where.
constexpr qsizetype kAnimatedChanges = 150;

QString iconFor(const QVariantMap &entry)
{
    if (entry[u"folder"_s].toBool()) {
        static const QHash<QString, QString> known{
            {u"documents"_s, u"folder-documents"_s}, {u"документы"_s, u"folder-documents"_s},
            {u"downloads"_s, u"folder-download"_s},  {u"загрузки"_s, u"folder-download"_s},
            {u"desktop"_s, u"user-desktop"_s},       {u"рабочий стол"_s, u"user-desktop"_s},
            {u"music"_s, u"folder-music"_s},         {u"pictures"_s, u"folder-pictures"_s},
            {u"photos"_s, u"folder-pictures"_s},     {u"videos"_s, u"folder-videos"_s},
        };
        return known.value(entry[u"name"_s].toString().toLower(), u"folder"_s);
    }
    static const QHash<QString, QString> apple{
        {u"pages"_s, u"x-office-document"_s},
        {u"numbers"_s, u"x-office-spreadsheet"_s},
        {u"key"_s, u"x-office-presentation"_s},
        {u"heic"_s, u"image-x-generic"_s},
    };
    const QString name = entry[u"name"_s].toString();
    const QString suffix = name.sliced(name.lastIndexOf(u'.') + 1).toLower();
    if (const auto icon = apple.constFind(suffix); icon != apple.cend())
        return *icon;
    static const QMimeDatabase mimes;
    return mimes.mimeTypeForFile(name, QMimeDatabase::MatchExtension).iconName();
}

QString idOf(const QVariantMap &entry)
{
    return entry[u"id"_s].toString();
}

} // namespace

EntryModel::EntryModel(QObject *parent) : QAbstractListModel(parent)
{
    connect(this, &QAbstractItemModel::rowsInserted, this, &EntryModel::countChanged);
    connect(this, &QAbstractItemModel::rowsRemoved, this, &EntryModel::countChanged);
    connect(this, &QAbstractItemModel::modelReset, this, &EntryModel::countChanged);
}

int EntryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_shown.size());
}

QHash<int, QByteArray> EntryModel::roleNames() const
{
    return {{Id, "itemId"},       {Name, "name"},         {Path, "path"},       {Icon, "fileIcon"},
            {Folder, "folder"},   {Library, "library"},   {Size, "size"},       {Modified, "modified"},
            {Children, "children"}, {Pending, "pending"}, {RestorePath, "restorePath"}, {Expires, "expires"}};
}

QVariant EntryModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};
    const QVariantMap &entry = m_shown[index.row()];
    switch (role) {
    case Id: return entry[u"id"_s];
    case Qt::DisplayRole:
    case Name: return entry[u"name"_s];
    case Path: return entry[u"path"_s];
    case Icon: return entry[u"icon"_s];
    case Folder: return entry[u"folder"_s];
    case Library: return entry[u"library"_s];
    case Size: return entry[u"size"_s];
    case Modified: return entry[u"modified"_s];
    case Children: return entry[u"children"_s];
    case Pending: return entry[u"pending"_s];
    case RestorePath: return entry[u"restorePath"_s].toString();
    case Expires: return entry[u"expires"_s].toLongLong();
    }
    return {};
}

QVariantMap EntryModel::get(int row) const
{
    return row >= 0 && row < m_shown.size() ? m_shown[row] : QVariantMap();
}

int EntryModel::rowOf(const QString &id) const
{
    const auto found = std::ranges::find(m_shown, id, idOf);
    return found == m_shown.cend() ? -1 : int(found - m_shown.cbegin());
}

QStringList EntryModel::ids() const
{
    QStringList ids;
    for (const QVariantMap &entry : m_shown)
        ids.append(idOf(entry));
    return ids;
}

QVariantList EntryModel::chosen(const QVariantMap &ids) const
{
    QVariantList entries;
    if (ids.isEmpty())
        return entries;
    for (const QVariantMap &entry : m_shown) {
        if (ids.contains(idOf(entry)))
            entries.append(entry);
    }
    return entries;
}

void EntryModel::arrange(QList<QVariantMap> &) const { }

void EntryModel::refresh()
{
    m_insisted = true;
    load(true);
}

void EntryModel::load(bool refresh)
{
    if (m_call && !refresh) {
        m_again = true; // what is on its way may be outdated already
        return;
    }
    delete m_call;
    const auto [method, arguments] = request(refresh);
    m_call = new QDBusPendingCallWatcher(Bus::call(method, arguments), this);
    connect(m_call, &QDBusPendingCallWatcher::finished, this, &EntryModel::finished);
    if (!m_loading) {
        m_loading = true;
        Q_EMIT loadingChanged();
    }
}

void EntryModel::clear()
{
    delete m_call;
    m_call = nullptr;
    m_again = false;
    m_all.clear();
    if (!m_error.isEmpty()) {
        m_error.clear();
        Q_EMIT errorChanged();
    }
    beginResetModel();
    m_shown.clear();
    endResetModel();
    if (m_ready) {
        m_ready = false;
        Q_EMIT readyChanged();
    }
}

void EntryModel::finished(QDBusPendingCallWatcher *call)
{
    const QDBusPendingReply<VariantMapList> reply = *call;
    call->deleteLater();
    m_call = nullptr;

    const QString error = reply.isError() ? Bus::explain(reply.error()) : QString();
    if (!reply.isError()) {
        m_all = reply.value();
        for (QVariantMap &entry : m_all)
            entry[u"icon"_s] = iconFor(entry);
        rearrange();
        if (!m_ready) {
            m_ready = true;
            Q_EMIT readyChanged();
        }
    }
    if (std::exchange(m_insisted, false) && !error.isEmpty() && !m_shown.isEmpty())
        Q_EMIT Cloud::instance()->failed(error); // no room for it among the files
    if (m_error != error) {
        m_error = error;
        Q_EMIT errorChanged();
    }
    if (std::exchange(m_again, false)) {
        load();
        return;
    }
    m_loading = false;
    Q_EMIT loadingChanged();
}

void EntryModel::rearrange()
{
    QList<QVariantMap> next = m_all;
    arrange(next);
    merge(next);
}

void EntryModel::merge(const QList<QVariantMap> &next)
{
    if (m_shown == next)
        return;
    QSet<QString> staying;
    for (const QVariantMap &entry : next)
        staying.insert(idOf(entry));
    QSet<QString> known;
    for (const QVariantMap &entry : std::as_const(m_shown))
        known.insert(idOf(entry));

    // Rows that come, go, or are out of place, roughly.
    qsizetype changes = 0;
    qsizetype position = 0;
    for (const QVariantMap &entry : std::as_const(m_shown)) {
        if (!staying.contains(idOf(entry)))
            ++changes;
    }
    for (const QVariantMap &entry : next) {
        while (position < m_shown.size() && !staying.contains(idOf(m_shown[position])))
            ++position;
        if (!known.contains(idOf(entry)))
            ++changes;
        else if (position < m_shown.size() && idOf(m_shown[position++]) != idOf(entry))
            ++changes;
    }
    if (m_shown.isEmpty() || next.isEmpty() || changes > kAnimatedChanges) {
        beginResetModel();
        m_shown = next;
        endResetModel();
        return;
    }
    for (qsizetype row = m_shown.size() - 1; row >= 0; --row) {
        if (!staying.contains(idOf(m_shown[row]))) {
            beginRemoveRows({}, int(row), int(row));
            m_shown.removeAt(row);
            endRemoveRows();
        }
    }
    for (qsizetype row = 0; row < next.size(); ++row) {
        const QString id = idOf(next[row]);
        qsizetype from = known.contains(id) ? row : m_shown.size();
        while (from < m_shown.size() && idOf(m_shown[from]) != id)
            ++from;
        if (from == m_shown.size()) {
            beginInsertRows({}, int(row), int(row));
            m_shown.insert(row, next[row]);
            endInsertRows();
            continue;
        }
        if (from != row) {
            beginMoveRows({}, int(from), int(from), {}, int(row));
            m_shown.move(from, row);
            endMoveRows();
        }
        if (m_shown[row] != next[row]) {
            m_shown[row] = next[row];
            Q_EMIT dataChanged(index(int(row)), index(int(row)));
        }
    }
}

// ── A folder ────────────────────────────────────────────────────────────

FolderModel::FolderModel(QObject *parent) : EntryModel(parent)
{
    m_collator.setNumericMode(true); // "Page 9" before "Page 10"
    m_collator.setCaseSensitivity(Qt::CaseInsensitive);
    connect(Cloud::instance(), &Cloud::folderChanged, this, [this](const QString &id) {
        if (id == m_folder || (m_folder.isEmpty() && id == Cloud::instance()->rootId()))
            load();
    });
    connect(Cloud::instance(), &Cloud::connected, this, [this] { load(); });
    QMetaObject::invokeMethod(this, [this] {
        if (!loading() && !ready())
            load();
    }, Qt::QueuedConnection);
}

void FolderModel::setFolder(const QString &id)
{
    if (m_folder == id)
        return;
    m_folder = id;
    m_filter.clear();
    clear();
    Q_EMIT folderChanged();
    Q_EMIT filterChanged();
    load();
}

void FolderModel::setFilter(const QString &filter)
{
    if (m_filter == filter)
        return;
    m_filter = filter;
    Q_EMIT filterChanged();
    rearrange();
}

void FolderModel::setSortBy(SortBy sortBy)
{
    if (m_sortBy == sortBy)
        return;
    m_sortBy = sortBy;
    Q_EMIT sortByChanged();
    rearrange();
}

std::pair<QString, QVariantList> FolderModel::request(bool refresh) const
{
    return {u"List"_s, {m_folder, refresh}};
}

void FolderModel::arrange(QList<QVariantMap> &entries) const
{
    if (!m_filter.isEmpty()) {
        entries.removeIf([this](const QVariantMap &entry) {
            return !entry[u"name"_s].toString().contains(m_filter, Qt::CaseInsensitive);
        });
    }
    std::ranges::sort(entries, [this](const QVariantMap &a, const QVariantMap &b) {
        const bool folderA = a[u"folder"_s].toBool();
        const bool folderB = b[u"folder"_s].toBool();
        if (folderA != folderB)
            return folderA;
        if (!folderA && m_sortBy != ByName) {
            const QString key = m_sortBy == ByDate ? u"modified"_s : u"size"_s;
            const qlonglong left = a[key].toLongLong();
            const qlonglong right = b[key].toLongLong();
            if (left != right)
                return left > right;
        }
        return m_collator.compare(a[u"name"_s].toString(), b[u"name"_s].toString()) < 0;
    });
}

// ── Recent files ────────────────────────────────────────────────────────

RecentModel::RecentModel(QObject *parent) : EntryModel(parent)
{
    // A folder on its way in comes as many changes.
    m_settle.setSingleShot(true);
    m_settle.setInterval(400);
    connect(&m_settle, &QTimer::timeout, this, [this] {
        if (m_active)
            load();
    });
    connect(Cloud::instance(), &Cloud::folderChanged, &m_settle, qOverload<>(&QTimer::start));
    connect(Cloud::instance(), &Cloud::connected, &m_settle, qOverload<>(&QTimer::start));
    QTimer::singleShot(0, this, [this] {
        if (m_active && !loading() && !ready())
            load();
    });
}

void RecentModel::setActive(bool active)
{
    if (m_active == active)
        return;
    m_active = active;
    Q_EMIT activeChanged();
    if (active)
        load();
}

std::pair<QString, QVariantList> RecentModel::request(bool) const
{
    return {u"Recent"_s, {m_limit}};
}

// ── Trash ───────────────────────────────────────────────────────────────

TrashModel::TrashModel(QObject *parent) : EntryModel(parent)
{
    connect(Cloud::instance(), &Cloud::trashChanged, this, [this] { load(); });
    connect(Cloud::instance(), &Cloud::connected, this, [this] { load(); });
    QMetaObject::invokeMethod(this, [this] { load(); }, Qt::QueuedConnection);
}

std::pair<QString, QVariantList> TrashModel::request(bool) const
{
    return {u"ListTrash"_s, {}};
}

void TrashModel::arrange(QList<QVariantMap> &entries) const
{
    std::ranges::sort(entries, [](const QVariantMap &a, const QVariantMap &b) {
        return a[u"expires"_s].toLongLong() > b[u"expires"_s].toLongLong();
    });
}
