// SPDX-License-Identifier: GPL-3.0-or-later
#include "cloud.h"

#include <KLocalizedString>

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDateTime>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QLocale>
#include <QProcess>
#include <QQmlEngine>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace {

const QString kUnit = u"linuxicloud-daemon.service"_s;

bool isActive(const QVariantMap &transfer)
{
    const QString state = transfer[u"state"_s].toString();
    return state == "queued"_L1 || state == "running"_L1 || state == "waiting"_L1;
}

// Maps inside of variants arrive undecoded.
QVariantMap toMap(const QVariant &value)
{
    return value.canConvert<QDBusArgument>() ? qdbus_cast<QVariantMap>(value) : value.toMap();
}

} // namespace

// ── The bus ─────────────────────────────────────────────────────────────

QDBusPendingCall Bus::call(const QString &method, const QVariantList &arguments)
{
    auto message = QDBusMessage::createMethodCall(kService, kPath, kService, method);
    message.setArguments(arguments);
    // iCloud has bad days, and an upload of a folder waits for each of its parts.
    return QDBusConnection::sessionBus().asyncCall(message, 180'000);
}

QString Bus::explain(const QString &name, const QString &details)
{
    if (name == "network"_L1)
        return i18n("No connection to iCloud");
    if (name == "server"_L1)
        return i18n("iCloud is not responding right now");
    if (name == "signed_out"_L1)
        return i18n("Sign in to iCloud first");
    if (name == "not_found"_L1)
        return i18n("It was moved or deleted on another device");
    if (name == "exists"_L1)
        return i18n("This name is taken");
    if (name == "quota"_L1)
        return i18n("iCloud storage is full");
    if (name == "refused"_L1)
        return i18n("iCloud does not allow this");
    if (name == "cancelled"_L1)
        return i18n("Cancelled");
    return details;
}

QString Bus::explain(const QDBusError &error)
{
    const QString prefix = kService + u".Error."_s;
    if (error.name().startsWith(prefix))
        return explain(error.name().sliced(prefix.size()), error.message());
    if (error.type() == QDBusError::ServiceUnknown)
        return i18n("The iCloud service is not running");
    return error.message();
}

// ── Transfers ───────────────────────────────────────────────────────────

TransferModel::TransferModel(QObject *parent) : QAbstractListModel(parent)
{
    m_settle.setSingleShot(true);
    m_settle.setInterval(100);
    m_settle.callOnTimeout(this, &TransferModel::summarize);
}

int TransferModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_transfers.size());
}

QHash<int, QByteArray> TransferModel::roleNames() const
{
    return {{Id, "transferId"}, {Upload, "upload"}, {State, "transferState"}, {Name, "name"},
            {Item, "itemId"},   {File, "file"},     {Total, "total"},         {Done, "done"},
            {Explanation, "explanation"}};
}

QVariant TransferModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};
    const QVariantMap &transfer = at(index.row());
    switch (role) {
    case Id: return transfer[u"id"_s];
    case Upload: return transfer[u"upload"_s];
    case State: return transfer[u"state"_s];
    case Name: return transfer[u"name"_s];
    case Item: return transfer[u"item"_s];
    case File: return transfer[u"file"_s];
    case Total: return transfer[u"total"_s];
    case Done: return transfer[u"done"_s];
    case Explanation: return Bus::explain(transfer[u"error"_s].toString(), transfer[u"message"_s].toString());
    }
    return {};
}

void TransferModel::summarize()
{
    static const QStringList preference{u"waiting"_s, u"queued"_s, u"running"_s};
    Summary summary;
    qint64 total = 0;
    qint64 done = 0;
    qsizetype rank = -1;
    const QVariantMap *current = nullptr;
    const QVariantMap *problem = nullptr;
    for (const QVariantMap &transfer : std::as_const(m_transfers)) {
        const QString state = transfer[u"state"_s].toString();
        if (state == "failed"_L1) {
            ++summary.failed;
            problem = &transfer;
        } else if (const qsizetype own = preference.indexOf(state); own >= 0) {
            ++summary.active;
            total += transfer[u"total"_s].toLongLong();
            done += transfer[u"done"_s].toLongLong();
            if (own >= rank) {
                rank = own;
                current = &transfer;
            }
        }
    }
    if (summary.active == 0)
        m_batchDone = 0;
    total += m_batchDone;
    done += m_batchDone;
    summary.progress = total > 0 ? qreal(done) / qreal(total) : 0;
    const auto explained = [](const QVariantMap *transfer) {
        if (!transfer)
            return QVariantMap();
        QVariantMap map = *transfer;
        map[u"explanation"_s] = Bus::explain(map[u"error"_s].toString(), map[u"message"_s].toString());
        return map;
    };
    summary.current = explained(current);
    summary.problem = explained(problem);
    m_summary = summary;
    Q_EMIT changed();
}

QList<qulonglong> TransferModel::failedIds() const
{
    QList<qulonglong> ids;
    for (const QVariantMap &transfer : m_transfers) {
        if (transfer[u"state"_s] == u"failed"_s)
            ids.append(transfer[u"id"_s].toULongLong());
    }
    return ids;
}

int TransferModel::rowOf(qulonglong id) const
{
    const qsizetype position = m_positions.value(id, -1);
    return position < 0 ? -1 : int(m_transfers.size() - 1 - position);
}

void TransferModel::reset(const VariantMapList &transfers)
{
    beginResetModel();
    m_transfers = transfers;
    m_positions.clear();
    for (qsizetype i = 0; i < m_transfers.size(); ++i)
        m_positions.insert(m_transfers[i][u"id"_s].toULongLong(), i);
    m_batchDone = 0;
    endResetModel();
    summarize();
}

void TransferModel::update(const QVariantMap &transfer)
{
    const qulonglong id = transfer[u"id"_s].toULongLong();
    if (const int row = rowOf(id); row < 0) {
        beginInsertRows({}, 0, 0);
        m_positions.insert(id, m_transfers.size());
        m_transfers.append(transfer);
        endInsertRows();
    } else {
        QVariantMap &known = m_transfers[m_positions[id]];
        if (isActive(known) && transfer[u"state"_s] == u"done"_s)
            m_batchDone += transfer[u"total"_s].toLongLong();
        known = transfer;
        Q_EMIT dataChanged(index(row), index(row));
    }
    if (!m_settle.isActive())
        m_settle.start();
}

void TransferModel::remove(qulonglong id)
{
    const int row = rowOf(id);
    if (row < 0)
        return;
    beginRemoveRows({}, row, row);
    const qsizetype position = m_positions.take(id);
    m_transfers.removeAt(position);
    for (qsizetype &other : m_positions) {
        if (other > position)
            --other;
    }
    endRemoveRows();
    if (!m_settle.isActive())
        m_settle.start();
}

// ── Cloud ───────────────────────────────────────────────────────────────

Cloud *Cloud::instance()
{
    static Cloud *cloud = new Cloud(QGuiApplication::instance());
    return cloud;
}

Cloud *Cloud::create(QQmlEngine *, QJSEngine *)
{
    QJSEngine::setObjectOwnership(instance(), QJSEngine::CppOwnership);
    return instance();
}

Cloud::Cloud(QObject *parent)
    : QObject(parent)
    , m_watcher(Bus::kService, QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForOwnerChange)
{
    qDBusRegisterMetaType<VariantMapList>();

    auto bus = QDBusConnection::sessionBus();
    bus.connect(Bus::kService, Bus::kPath, u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s, this,
                SLOT(propertiesChanged(QString, QVariantMap, QStringList)));
    bus.connect(Bus::kService, Bus::kPath, Bus::kService, u"FolderChanged"_s, this, SIGNAL(folderChanged(QString)));
    bus.connect(Bus::kService, Bus::kPath, Bus::kService, u"TrashChanged"_s, this, SIGNAL(trashChanged()));
    bus.connect(Bus::kService, Bus::kPath, Bus::kService, u"TransferChanged"_s, this,
                SLOT(transferChanged(QVariantMap)));
    bus.connect(Bus::kService, Bus::kPath, Bus::kService, u"TransferRemoved"_s, this,
                SLOT(transferRemoved(qulonglong)));

    connect(&m_watcher, &QDBusServiceWatcher::serviceRegistered, this, &Cloud::fetch);
    connect(&m_watcher, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
        m_available = false;
        m_status.clear();
        m_transfers.reset({});
        Q_EMIT statusChanged();
    });

    m_clock.setInterval(60'000);
    m_clock.callOnTimeout(this, [this] {
        ++m_minute;
        Q_EMIT minuteChanged();
    });
    m_clock.start();

    auto *enabled = new QProcess(this);
    connect(enabled, &QProcess::finished, this, [this, enabled](int code) {
        m_autostart = code == 0;
        Q_EMIT autostartChanged();
        enabled->deleteLater();
    });
    enabled->start(u"systemctl"_s, {u"--user"_s, u"is-enabled"_s, u"--quiet"_s, kUnit});

    fetch(); // starts the daemon if it is not running
}

void Cloud::fetch()
{
    m_asked = true;
    Q_EMIT statusChanged();
    auto message = QDBusMessage::createMethodCall(Bus::kService, Bus::kPath, u"org.freedesktop.DBus.Properties"_s,
                                                  u"GetAll"_s);
    message << Bus::kService;
    auto *properties = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), this);
    connect(properties, &QDBusPendingCallWatcher::finished, this, [this, properties] {
        properties->deleteLater();
        const QDBusPendingReply<QVariantMap> reply = *properties;
        m_asked = false;
        const bool wanted = std::exchange(m_wanted, false);
        m_available = !reply.isError();
        if (reply.isError()) {
            Q_EMIT statusChanged();
            if (wanted)
                Q_EMIT failed(Bus::explain(reply.error()));
            return;
        }
        take(reply.value());
    });
    auto *transfers = new QDBusPendingCallWatcher(Bus::call(u"Transfers"_s), this);
    connect(transfers, &QDBusPendingCallWatcher::finished, this, [this, transfers] {
        transfers->deleteLater();
        const QDBusPendingReply<VariantMapList> reply = *transfers;
        if (!reply.isError())
            m_transfers.reset(reply.value());
    });
}

void Cloud::take(const QVariantMap &properties)
{
    if (const auto status = properties.constFind(u"Status"_s); status != properties.cend()) {
        const bool wasOnline = state() == "online"_L1;
        m_status = toMap(*status);
        Q_EMIT statusChanged();
        if (!wasOnline && state() == "online"_L1)
            Q_EMIT connected();
    }
    if (const auto storage = properties.constFind(u"Storage"_s); storage != properties.cend()) {
        m_storage = toMap(*storage);
        Q_EMIT storageChanged();
    }
    if (const auto settings = properties.constFind(u"Settings"_s); settings != properties.cend()) {
        m_settings = toMap(*settings);
        Q_EMIT settingsChanged();
    }
}

void Cloud::propertiesChanged(const QString &, const QVariantMap &changed, const QStringList &)
{
    take(changed);
}

void Cloud::transferChanged(const QVariantMap &transfer) { m_transfers.update(transfer); }
void Cloud::transferRemoved(qulonglong id) { m_transfers.remove(id); }

QString Cloud::state() const
{
    if (m_available)
        return m_status[u"state"_s].toString();
    return m_asked ? u"starting"_s : u"unavailable"_s;
}

bool Cloud::signedIn() const
{
    const QString now = state();
    return now == "online"_L1 || now == "offline"_L1 || (now == "connecting"_L1 && !email().isEmpty());
}

QVariantList Cloud::storageParts() const
{
    static const QHash<QString, KLocalizedString> labels{
        {u"photos"_s, ki18n("Photos and videos")}, {u"backup"_s, ki18n("Backups")},
        {u"docs"_s, ki18n("Documents")},           {u"mail"_s, ki18n("Mail")},
        {u"messages"_s, ki18n("Messages")},        {u"family"_s, ki18n("Family")},
    };
    const QVariantMap parts = toMap(m_storage[u"parts"_s]);
    QVariantList list;
    for (auto part = parts.begin(); part != parts.end(); ++part) {
        const auto label = labels.constFind(part.key());
        list.append(QVariantMap{{u"label"_s, label == labels.cend() ? part.key() : label->toString()},
                                {u"bytes"_s, part.value().toReal()}});
    }
    std::ranges::sort(list, [](const QVariant &a, const QVariant &b) {
        return a.toMap()[u"bytes"_s].toReal() > b.toMap()[u"bytes"_s].toReal();
    });
    return list;
}

void Cloud::ask(const QString &method, const QVariantList &arguments)
{
    auto *call = new QDBusPendingCallWatcher(Bus::call(method, arguments), this);
    connect(call, &QDBusPendingCallWatcher::finished, this, [this, call] {
        call->deleteLater();
        if (call->isError())
            Q_EMIT failed(Bus::explain(call->error()));
    });
}

void Cloud::start()
{
    m_wanted = true;
    fetch();
}
void Cloud::signIn() { ask(u"SignIn"_s, {}); }
void Cloud::cancelSignIn() { ask(u"CancelSignIn"_s, {}); }
void Cloud::signOut() { ask(u"SignOut"_s, {}); }
void Cloud::refreshStorage() { ask(u"RefreshStorage"_s, {}); }
void Cloud::clearCache() { ask(u"ClearCache"_s, {}); }
void Cloud::setMountEnabled(bool enabled) { ask(u"SetMountEnabled"_s, {enabled}); }
void Cloud::setCacheLimit(qreal bytes) { ask(u"SetCacheLimit"_s, {qlonglong(bytes)}); }

void Cloud::createFolder(const QString &parent, const QString &name) { ask(u"CreateFolder"_s, {parent, name}); }
void Cloud::rename(const QString &id, const QString &name) { ask(u"Rename"_s, {id, name}); }
void Cloud::move(const QStringList &ids, const QString &folder) { ask(u"Move"_s, {ids, folder}); }
void Cloud::trash(const QStringList &ids) { ask(u"Trash"_s, {ids}); }
void Cloud::restore(const QStringList &ids) { ask(u"Restore"_s, {ids}); }
void Cloud::erase(const QStringList &ids) { ask(u"Erase"_s, {ids}); }

void Cloud::upload(const QList<QUrl> &files, const QString &folder)
{
    QStringList paths;
    for (const QUrl &file : files) {
        const QString path = file.toLocalFile();
        // Dropping a file of the drive onto the drive is not an upload.
        if (!path.isEmpty() && !(mounted() && path.startsWith(mountPoint() + u'/')))
            paths.append(path);
    }
    if (!paths.isEmpty())
        ask(u"Upload"_s, {paths, folder});
}

void Cloud::download(const QStringList &ids, const QUrl &directory)
{
    ask(u"Download"_s, {ids, directory.toLocalFile()});
}

void Cloud::cancelTransfer(qulonglong id) { ask(u"CancelTransfer"_s, {id}); }
void Cloud::retryTransfer(qulonglong id) { ask(u"RetryTransfer"_s, {id}); }
void Cloud::retryFailed()
{
    for (const qulonglong id : m_transfers.failedIds())
        retryTransfer(id);
}

void Cloud::clearTransfers() { ask(u"ClearTransfers"_s, {}); }

void Cloud::setAutostart(bool enabled)
{
    auto *change = new QProcess(this);
    connect(change, &QProcess::finished, this, [this, change, enabled](int code) {
        if (code == 0)
            m_autostart = enabled;
        else
            Q_EMIT failed(QString::fromUtf8(change->readAllStandardError()).trimmed());
        Q_EMIT autostartChanged();
        change->deleteLater();
    });
    change->start(u"systemctl"_s, {u"--user"_s, enabled ? u"enable"_s : u"disable"_s, kUnit});
}

QUrl Cloud::url(const QString &path) const
{
    return mounted() ? QUrl::fromLocalFile(mountPoint() + (path == "/"_L1 ? QString() : path)) : QUrl();
}

bool Cloud::open(const QString &path)
{
    if (mounted())
        return QDesktopServices::openUrl(url(path));
    Q_EMIT failed(i18n("Turn on the iCloud folder in the settings to open files"));
    return false;
}

bool Cloud::canUpload(const QList<QUrl> &files) const
{
    return std::ranges::any_of(files, [this](const QUrl &file) {
        const QString path = file.toLocalFile();
        return !path.isEmpty() && !(mounted() && path.startsWith(mountPoint() + u'/'));
    });
}

void Cloud::openApp(const QString &page)
{
    QProcess::startDetached(u"linuxicloud"_s, page.isEmpty() ? QStringList() : QStringList{u"--page"_s, page});
}

// ── Words ───────────────────────────────────────────────────────────────

QString Cloud::formatSize(qreal bytes) const
{
    // Apple sells 200 GB and means 200 * 1024³.
    static const QLocale locale;
    if (bytes < 1024)
        return i18np("%1 byte", "%1 bytes", int(bytes));
    qreal shown = bytes;
    while (shown >= 1024)
        shown /= 1024;
    const bool round = bytes < 1024 * 1024 || shown >= 100 || std::abs(shown - std::round(shown)) < 0.05;
    return locale.formattedDataSize(qint64(bytes), round ? 0 : 1, QLocale::DataSizeTraditionalFormat);
}

QString Cloud::formatAge(qreal seconds, int) const
{
    if (seconds <= 0)
        return {};
    const QDateTime time = QDateTime::fromSecsSinceEpoch(qint64(seconds));
    const QDateTime now = QDateTime::currentDateTime();
    const qint64 minutes = time.secsTo(now) / 60;
    if (minutes < 1)
        return i18n("just now");
    if (minutes < 60)
        return i18np("%1 minute ago", "%1 minutes ago", int(minutes));
    const qint64 days = time.date().daysTo(now.date());
    if (days == 0 || minutes < 6 * 60)
        return i18np("%1 hour ago", "%1 hours ago", int(minutes / 60));
    if (days == 1)
        return i18n("yesterday");
    static const QLocale locale;
    return time.date().year() == now.date().year() ? locale.toString(time.date(), i18nc("date format, this year", "MMM d"))
                                                   : locale.toString(time.date(), i18nc("date format", "MMM d, yyyy"));
}

QString Cloud::formatDaysLeft(qreal seconds, int) const
{
    const qint64 days = std::max<qint64>(0, QDateTime::currentSecsSinceEpoch() > seconds
                                                ? 0
                                                : (qint64(seconds) - QDateTime::currentSecsSinceEpoch()) / 86400);
    return i18np("%1 day left", "%1 days left", int(days));
}
