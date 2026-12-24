// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "service.h"

#include <QDBusAbstractAdaptor>
#include <QDBusContext>
#include <QDBusMessage>

using VariantMapList = QList<QVariantMap>;

namespace icloud {

// What the widget and the app talk to, described in docs/ARCHITECTURE.md.
// Anything that needs the network answers late and does not block the bus.
class DBusInterface : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.github.Explor3Universe.LinuxIcloud")

    Q_PROPERTY(QVariantMap Status READ status)
    Q_PROPERTY(QVariantMap Storage READ storage)
    Q_PROPERTY(QVariantMap Settings READ settings)

public:
    explicit DBusInterface(Service &service);
    // Waits for the calls that are being answered.
    ~DBusInterface() override { m_pool.waitForDone(); }

    static void registerTypes();

    QVariantMap status() const;
    QVariantMap storage() const;
    QVariantMap settings() const;

public Q_SLOTS:
    void SignIn();
    void CancelSignIn();
    void SignOut();

    VariantMapList List(const QString &folder, bool refresh, const QDBusMessage &message);
    VariantMapList Recent(int count, const QDBusMessage &message);
    QVariantMap CreateFolder(const QString &parent, const QString &name, const QDBusMessage &message);
    QVariantMap Rename(const QString &id, const QString &name, const QDBusMessage &message);
    void Move(const QStringList &ids, const QString &folder, const QDBusMessage &message);
    void Trash(const QStringList &ids, const QDBusMessage &message);

    VariantMapList ListTrash(const QDBusMessage &message);
    void Restore(const QStringList &ids, const QDBusMessage &message);
    void Erase(const QStringList &ids, const QDBusMessage &message);

    void Upload(const QStringList &files, const QString &folder);
    void Download(const QStringList &ids, const QString &directory);
    VariantMapList Transfers();
    void CancelTransfer(qulonglong id);
    void RetryTransfer(qulonglong id);
    void ClearTransfers();

    void RefreshStorage();
    void SetMountEnabled(bool enabled);
    void SetCacheLimit(qlonglong bytes);
    void ClearCache();

Q_SIGNALS:
    void FolderChanged(const QString &id);
    void TrashChanged();
    void TransferChanged(const QVariantMap &transfer);
    void TransferRemoved(qulonglong id);

private:
    template<typename Work>
    void answer(const QDBusMessage &message, Work work);
    void announceProperties();
    Result<void> forTrashed(const QStringList &ids, const std::function<Result<void>(const Item &)> &act);

    Service &m_service;
    QThreadPool m_pool;
};

} // namespace icloud
