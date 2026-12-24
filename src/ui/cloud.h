// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractListModel>
#include <QDBusPendingCall>
#include <QDBusServiceWatcher>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <qqmlregistration.h>

class QJSEngine;
class QQmlEngine;

using VariantMapList = QList<QVariantMap>;

// The daemon at the other end of the session bus.
namespace Bus {

inline const QString kService = QStringLiteral("io.github.Explor3Universe.LinuxIcloud");
inline const QString kPath = QStringLiteral("/io/github/Explor3Universe/LinuxIcloud");

QDBusPendingCall call(const QString &method, const QVariantList &arguments = {});
// An error in words the user can do something with.
QString explain(const QDBusError &error);
QString explain(const QString &name, const QString &details);

} // namespace Bus

class TransferModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(int count READ rowCount NOTIFY changed)
    Q_PROPERTY(int active READ active NOTIFY changed) // under way or waiting
    Q_PROPERTY(int failed READ failed NOTIFY changed)
    Q_PROPERTY(qreal progress READ progress NOTIFY changed) // of all active ones
    Q_PROPERTY(QVariantMap current READ current NOTIFY changed) // the one to show if there is room for one
    Q_PROPERTY(QVariantMap problem READ problem NOTIFY changed) // the latest that failed

public:
    enum Role { Id = Qt::UserRole + 1, Upload, State, Name, Item, File, Total, Done, Explanation };

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    explicit TransferModel(QObject *parent = nullptr);

    int active() const { return m_summary.active; }
    int failed() const { return m_summary.failed; }
    qreal progress() const { return m_summary.progress; }
    QVariantMap current() const { return m_summary.current; }
    QVariantMap problem() const { return m_summary.problem; }
    QList<qulonglong> failedIds() const;

    void reset(const VariantMapList &transfers);
    void update(const QVariantMap &transfer);
    void remove(qulonglong id);

Q_SIGNALS:
    void changed();

private:
    // There may be thousands, each reporting several times a second, and a
    // dozen bindings that want to know. So it is added up once in a while.
    struct Summary {
        int active = 0;
        int failed = 0;
        qreal progress = 0;
        QVariantMap current;
        QVariantMap problem;
    };
    void summarize();
    int rowOf(qulonglong id) const;
    const QVariantMap &at(int row) const { return m_transfers[m_transfers.size() - 1 - row]; }

    QList<QVariantMap> m_transfers; // oldest first; the view shows them the other way round
    QHash<qulonglong, qsizetype> m_positions;
    Summary m_summary;
    QTimer m_settle;
    // What the current batch has moved already, so that the overall progress
    // does not jump back whenever one file is done.
    qint64 m_batchDone = 0;
};

class Cloud : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool available READ available NOTIFY statusChanged)
    Q_PROPERTY(QString state READ state NOTIFY statusChanged)
    Q_PROPERTY(bool signedIn READ signedIn NOTIFY statusChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY statusChanged)
    Q_PROPERTY(QString accountName READ accountName NOTIFY statusChanged)
    Q_PROPERTY(QString email READ email NOTIFY statusChanged)
    Q_PROPERTY(bool mounted READ mounted NOTIFY statusChanged)
    Q_PROPERTY(QString mountPoint READ mountPoint NOTIFY statusChanged)

    Q_PROPERTY(qreal storageUsed READ storageUsed NOTIFY storageChanged)
    Q_PROPERTY(qreal storageTotal READ storageTotal NOTIFY storageChanged)
    Q_PROPERTY(QVariantList storageParts READ storageParts NOTIFY storageChanged)

    Q_PROPERTY(bool mountEnabled READ mountEnabled WRITE setMountEnabled NOTIFY settingsChanged)
    Q_PROPERTY(qreal cacheLimit READ cacheLimit WRITE setCacheLimit NOTIFY settingsChanged)
    Q_PROPERTY(qreal cacheUsed READ cacheUsed NOTIFY settingsChanged)
    Q_PROPERTY(bool autostart READ autostart WRITE setAutostart NOTIFY autostartChanged)

    Q_PROPERTY(TransferModel *transfers READ transfers CONSTANT)
    Q_PROPERTY(QString rootId READ rootId CONSTANT)
    // Ticks once a minute. Bind to it whatever says "5 minutes ago".
    Q_PROPERTY(int minute READ minute NOTIFY minuteChanged)

public:
    static Cloud *instance();
    static Cloud *create(QQmlEngine *, QJSEngine *);

    bool available() const { return m_available; }
    QString state() const;
    bool signedIn() const;
    QString problem() const { return m_status[QStringLiteral("error")].toString(); }
    QString accountName() const { return m_status[QStringLiteral("name")].toString(); }
    QString email() const { return m_status[QStringLiteral("email")].toString(); }
    bool mounted() const { return m_status[QStringLiteral("mounted")].toBool(); }
    QString mountPoint() const { return m_status[QStringLiteral("mountPoint")].toString(); }

    qreal storageUsed() const { return m_storage[QStringLiteral("used")].toReal(); }
    qreal storageTotal() const { return m_storage[QStringLiteral("total")].toReal(); }
    QVariantList storageParts() const;

    bool mountEnabled() const { return m_settings[QStringLiteral("mount")].toBool(); }
    void setMountEnabled(bool enabled);
    qreal cacheLimit() const { return m_settings[QStringLiteral("cacheLimit")].toReal(); }
    void setCacheLimit(qreal bytes);
    qreal cacheUsed() const { return m_settings[QStringLiteral("cacheUsed")].toReal(); }
    bool autostart() const { return m_autostart; }
    void setAutostart(bool enabled);

    TransferModel *transfers() { return &m_transfers; }
    QString rootId() const { return QStringLiteral("FOLDER::com.apple.CloudDocs::root"); }
    int minute() const { return m_minute; }

    Q_INVOKABLE void start(); // the daemon
    Q_INVOKABLE void signIn();
    Q_INVOKABLE void cancelSignIn();
    Q_INVOKABLE void signOut();
    Q_INVOKABLE void refreshStorage();
    Q_INVOKABLE void clearCache();

    Q_INVOKABLE void createFolder(const QString &parent, const QString &name);
    Q_INVOKABLE void rename(const QString &id, const QString &name);
    Q_INVOKABLE void move(const QStringList &ids, const QString &folder);
    Q_INVOKABLE void trash(const QStringList &ids);
    Q_INVOKABLE void restore(const QStringList &ids);
    Q_INVOKABLE void erase(const QStringList &ids);

    Q_INVOKABLE void upload(const QList<QUrl> &files, const QString &folder = {});
    Q_INVOKABLE void download(const QStringList &ids, const QUrl &directory);
    Q_INVOKABLE void cancelTransfer(qulonglong id);
    Q_INVOKABLE void retryTransfer(qulonglong id);
    Q_INVOKABLE void retryFailed();
    Q_INVOKABLE void clearTransfers();

    // Opens a file with its program, a folder with the file manager. False if
    // that is not possible, see failed().
    Q_INVOKABLE bool open(const QString &path = QStringLiteral("/"));
    // Files of this computer, but not those that are on the drive already.
    Q_INVOKABLE bool canUpload(const QList<QUrl> &files) const;
    Q_INVOKABLE QUrl url(const QString &path) const;
    Q_INVOKABLE void openApp(const QString &page = {});

    Q_INVOKABLE QString formatSize(qreal bytes) const;
    Q_INVOKABLE QString formatAge(qreal seconds, int minute = 0) const;
    Q_INVOKABLE QString formatDaysLeft(qreal seconds, int minute = 0) const;

Q_SIGNALS:
    void statusChanged();
    void storageChanged();
    void settingsChanged();
    void autostartChanged();
    void minuteChanged();
    void connected(); // signed in and online again
    void folderChanged(const QString &id);
    void trashChanged();
    void failed(const QString &message); // something the user asked for

private Q_SLOTS:
    void propertiesChanged(const QString &interface, const QVariantMap &changed, const QStringList &invalidated);
    void transferChanged(const QVariantMap &transfer);
    void transferRemoved(qulonglong id);

private:
    explicit Cloud(QObject *parent = nullptr);
    void fetch();
    void take(const QVariantMap &properties);
    void ask(const QString &method, const QVariantList &arguments);

    QDBusServiceWatcher m_watcher;
    TransferModel m_transfers;
    QVariantMap m_status;
    QVariantMap m_storage;
    QVariantMap m_settings;
    QTimer m_clock;
    int m_minute = 0;
    bool m_available = false;
    bool m_asked = false; // for the daemon, no answer yet
    bool m_wanted = false; // by the user
    bool m_autostart = false;
};
