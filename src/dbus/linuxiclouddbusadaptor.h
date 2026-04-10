#pragma once

#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QString>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "models/syncstate.h"
#include "sync/syncengine.h"
#include "fuse/fusemount.h"
#include "config/paths.h"

namespace LinuxICloud {

class LinuxICloudDBusAdaptor : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "me.linuxicloud.Manager")

    // Connection
    Q_PROPERTY(QString Status READ status)
    Q_PROPERTY(bool Connected READ connected)
    Q_PROPERTY(bool Mounted READ mounted)
    Q_PROPERTY(QString AccountEmail READ accountEmail)
    Q_PROPERTY(QString MountPoint READ mountPoint)

    // Files
    Q_PROPERTY(int TotalFiles READ totalFiles)
    Q_PROPERTY(int TotalFolders READ totalFolders)
    Q_PROPERTY(int PendingUpload READ pendingUpload)
    Q_PROPERTY(int PendingDownload READ pendingDownload)
    Q_PROPERTY(int PendingDelete READ pendingDelete)

    // Hydration
    Q_PROPERTY(int HydrationTotal READ hydrationTotal)
    Q_PROPERTY(int HydrationCompleted READ hydrationCompleted)
    Q_PROPERTY(int HydrationPercent READ hydrationPercent)

    // Storage
    Q_PROPERTY(qlonglong StorageUsedBytes READ storageUsedBytes)
    Q_PROPERTY(QString StorageUsedHuman READ storageUsedHuman)
    Q_PROPERTY(qlonglong StorageTotalBytes READ storageTotalBytes)

    // Sync
    Q_PROPERTY(QString LastSyncTime READ lastSyncTime)
    Q_PROPERTY(QString CurrentOperation READ currentOperation)
    Q_PROPERTY(QString LastError READ lastError)
    Q_PROPERTY(QString RecentChanges READ recentChanges)
    Q_PROPERTY(QString WarmupMode READ warmupMode)
    Q_PROPERTY(int RefreshIntervalSeconds READ refreshIntervalSeconds)
    Q_PROPERTY(int UploadIntervalSeconds READ uploadIntervalSeconds)
    Q_PROPERTY(QString DaemonVersion READ daemonVersion)
    Q_PROPERTY(bool Configured READ configured)
    Q_PROPERTY(QString ConfigPath READ configPath)
    Q_PROPERTY(QString AuthStatus READ authStatus)
    Q_PROPERTY(QString AuthError READ authError)

    // Trash & devices (snapshots, JSON-encoded)
    Q_PROPERTY(QString TrashItems READ trashItemsJson)
    Q_PROPERTY(int TrashCount READ trashCount)
    Q_PROPERTY(QString PairedDevices READ pairedDevicesJson)

public:
    explicit LinuxICloudDBusAdaptor(SyncState *state, SyncEngine *engine,
                                     FuseMount *fuse, const QString &email,
                                     int refreshInterval, int uploadInterval,
                                     QObject *parent)
        : QDBusAbstractAdaptor(parent)
        , m_state(state)
        , m_engine(engine)
        , m_fuse(fuse)
        , m_email(email)
        , m_refreshInterval(refreshInterval)
        , m_uploadInterval(uploadInterval)
    {
        setAutoRelaySignals(true);
        if (engine)
            connect(engine, &SyncEngine::statusChanged, this, &LinuxICloudDBusAdaptor::emitPropertiesChanged);
    }

    // Getters — null-safe for standby mode (no credentials yet)
    QString status() const { return m_engine ? m_engine->status() : QStringLiteral("standby"); }
    bool connected() const { return m_engine && m_engine->status() != QStringLiteral("error"); }
    bool mounted() const { return m_fuse && m_fuse->isMounted(); }
    QString accountEmail() const { return m_email; }
    QString mountPoint() const { return m_fuse ? m_fuse->mountPoint() : QString(); }

    int totalFiles() const { return m_state ? m_state->countFiles() : 0; }
    int totalFolders() const { return m_state ? m_state->countFolders() : 0; }
    int pendingUpload() const { return m_state ? m_state->countPendingUpload() : 0; }
    int pendingDownload() const { return m_state ? m_state->countPendingDownload() : 0; }
    int pendingDelete() const { return m_state ? m_state->countPendingDelete() : 0; }

    int hydrationTotal() const { return m_engine ? m_engine->hydrationTotal() : 0; }
    int hydrationCompleted() const { return m_engine ? m_engine->hydrationCompleted() : 0; }
    int hydrationPercent() const {
        int t = hydrationTotal();
        return t > 0 ? (hydrationCompleted() * 100 / t) : 100;
    }

    // Used bytes — prefer server-reported value (covers Drive + Photos + Backups + …).
    // Falls back to local SQLite sum until the daemon has had a chance to ask Apple.
    qlonglong storageUsedBytes() const {
        if (m_engine) {
            qint64 srv = m_engine->serverStorageUsed();
            if (srv >= 0) return srv;
        }
        return m_state ? m_state->totalSizeBytes() : 0;
    }
    // Total bytes — server-reported quota (5 GB / 50 GB / 200 GB / 2 TB).
    // Falls back to free-tier 5 GB until the server replies.
    qlonglong storageTotalBytes() const {
        if (m_engine) {
            qint64 srv = m_engine->serverStorageTotal();
            if (srv > 0) return srv;
        }
        return 5LL * 1024 * 1024 * 1024;
    }
    QString storageUsedHuman() const {
        qint64 b = storageUsedBytes();
        if (b < 1024) return QString::number(b) + QStringLiteral(" B");
        if (b < 1024 * 1024) return QString::number(b / 1024.0, 'f', 1) + QStringLiteral(" KB");
        if (b < 1024LL * 1024 * 1024) return QString::number(b / (1024.0 * 1024), 'f', 1) + QStringLiteral(" MB");
        return QString::number(b / (1024.0 * 1024 * 1024), 'f', 2) + QStringLiteral(" GB");
    }

    QString lastSyncTime() const { return m_engine ? m_engine->lastSyncTime() : QString(); }
    QString currentOperation() const { return m_engine ? m_engine->currentOperation() : QString(); }
    QString lastError() const { return m_engine ? m_engine->lastError() : QString(); }
    QString recentChanges() const {
        if (!m_engine) return QStringLiteral("[]");
        auto changes = m_engine->recentChanges();
        QJsonArray arr;
        for (const auto &c : changes) {
            QJsonObject obj;
            obj[QStringLiteral("path")] = c.path;
            obj[QStringLiteral("action")] = c.action;
            obj[QStringLiteral("time")] = c.time;
            arr.append(obj);
        }
        return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
    }
    QString warmupMode() const { return m_engine ? m_engine->warmupMode() : QStringLiteral("background"); }
    int refreshIntervalSeconds() const { return m_refreshInterval; }
    int uploadIntervalSeconds() const { return m_uploadInterval; }
    QString daemonVersion() const { return QStringLiteral("0.1.0"); }
    bool configured() const { return !m_email.isEmpty(); }
    QString configPath() const {
        return QDir::homePath() + QStringLiteral("/.config/icloud-linux/config.json");
    }

public slots:
    Q_NOREPLY void ForceSync() { if (m_engine) m_engine->forceSync(); }
    Q_NOREPLY void OpenMountFolder() {
        if (m_fuse) QProcess::startDetached(QStringLiteral("xdg-open"), {m_fuse->mountPoint()});
    }
    Q_NOREPLY void ClearCache() {
        // Placeholder — requires restart
    }
    Q_NOREPLY void SetWarmupMode(const QString &mode) { if (m_engine) m_engine->setWarmupMode(mode); }
    Q_NOREPLY void RequestReauth() {
        // Signal auth required
    }

    // ── Trash management ────────────────────────────────────
    Q_NOREPLY void RefreshTrash() { if (m_engine) m_engine->refreshTrash(); }

    QString RestoreFromTrash(const QString &drivewsid) {
        if (!m_engine) return QStringLiteral("error:no_engine");
        QString resultMsg = QStringLiteral("ok");
        m_engine->recoverFromTrash(drivewsid,
            [](bool ok, const QString &err) {
                Q_UNUSED(ok); Q_UNUSED(err);
            });
        return resultMsg;
    }

    QString DeleteForever(const QString &drivewsid) {
        if (!m_engine) return QStringLiteral("error:no_engine");
        m_engine->deleteForeverFromTrash(drivewsid,
            [](bool ok, const QString &err) {
                Q_UNUSED(ok); Q_UNUSED(err);
            });
        return QStringLiteral("ok");
    }

    QString EmptyTrash() {
        if (!m_engine) return QStringLiteral("error:no_engine");
        m_engine->emptyTrashItems(
            [](bool ok, const QString &err) {
                Q_UNUSED(ok); Q_UNUSED(err);
            });
        return QStringLiteral("ok");
    }

    Q_NOREPLY void RefreshDevices() { if (m_engine) m_engine->refreshDevices(); }

    QString SaveConfig(const QString &username, const QString &password) {
        QString path = configPath();
        QDir().mkpath(QFileInfo(path).absolutePath());

        QJsonObject obj;
        obj[QStringLiteral("username")] = username;
        obj[QStringLiteral("password")] = password;
        obj[QStringLiteral("cache_dir")] = QDir::homePath() + QStringLiteral("/.cache/icloud-linux");
        obj[QStringLiteral("cookie_dir")] = QDir::homePath() + QStringLiteral("/.config/icloud-linux/cookies");
        obj[QStringLiteral("mount_point")] = QDir::homePath() + QStringLiteral("/iCloud");
        obj[QStringLiteral("warmup_mode")] = QStringLiteral("background");
        obj[QStringLiteral("upload_interval_seconds")] = 30;
        obj[QStringLiteral("refresh_interval_seconds")] = 300;
        obj[QStringLiteral("warmup_workers")] = 1;
        obj[QStringLiteral("helper_path")] = QString::fromUtf8(Paths::kHelperScript);

        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) {
            return QStringLiteral("Failed to write config");
        }
        file.write(QJsonDocument(obj).toJson());
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        file.close();

        m_email = username;
        return QStringLiteral("ok");
    }

private:
    // ── Auth: persistent python helper process for the whole auth session ──

    QProcess *m_authProc = nullptr;
    int m_authReqId = 0;

    void ensureAuthProc() {
        if (m_authProc && m_authProc->state() == QProcess::Running)
            return;
        delete m_authProc;
        m_authProc = new QProcess(parent());
        m_authProc->setProcessChannelMode(QProcess::SeparateChannels);
        m_authProc->start(QStringLiteral("python3"),
            {QString::fromUtf8(Paths::kHelperScript)});
        m_authProc->waitForStarted(5000);
    }

    QJsonObject sendAuthCmd(const QString &method, const QJsonObject &params) {
        ensureAuthProc();
        if (!m_authProc || m_authProc->state() != QProcess::Running)
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("helper not running")}};

        m_authReqId++;
        QJsonObject req;
        req[QStringLiteral("id")] = m_authReqId;
        req[QStringLiteral("method")] = method;
        req[QStringLiteral("params")] = params;
        m_authProc->write(QJsonDocument(req).toJson(QJsonDocument::Compact) + "\n");
        m_authProc->waitForBytesWritten(3000);

        if (!m_authProc->waitForReadyRead(30000)) {
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("timeout")}};
        }

        // Read all available lines, take the last non-empty one
        QByteArray raw = m_authProc->readAllStandardOutput();
        QJsonObject resp;
        for (const QByteArray &line : raw.split('\n')) {
            if (line.trimmed().isEmpty()) continue;
            QJsonDocument doc = QJsonDocument::fromJson(line);
            if (doc.isObject()) resp = doc.object();
        }
        return resp;
    }

    void killAuthProc() {
        if (m_authProc) {
            m_authProc->write("{\"id\":0,\"method\":\"quit\"}\n");
            m_authProc->waitForFinished(2000);
            if (m_authProc->state() != QProcess::NotRunning)
                m_authProc->kill();
            delete m_authProc;
            m_authProc = nullptr;
        }
    }

public slots:
    // ── Auth methods — called from plasmoid via gdbus ──────────
    QString AuthStart(const QString &username, const QString &password) {
        m_authStatus = QStringLiteral("authenticating");
        m_authError.clear();

        // Kill any old auth process — start fresh
        killAuthProc();

        QString cookieDir = QDir::homePath() + QStringLiteral("/.config/icloud-linux/cookies");
        QDir().mkpath(cookieDir);

        QJsonObject resp = sendAuthCmd(QStringLiteral("auth_start"), QJsonObject{
            {QStringLiteral("username"), username},
            {QStringLiteral("password"), password},
            {QStringLiteral("cookie_dir"), cookieDir},
        });

        if (resp.contains(QStringLiteral("error"))) {
            m_authStatus = QStringLiteral("error");
            m_authError = resp.value(QStringLiteral("error")).toString();
            killAuthProc();
            return QStringLiteral("error:") + m_authError;
        }

        QString status = resp.value(QStringLiteral("result")).toObject()
                             .value(QStringLiteral("status")).toString();

        if (status == QStringLiteral("authenticated")) {
            m_authStatus = QStringLiteral("authenticated");
            SaveConfig(username, password);
            killAuthProc();
            return QStringLiteral("authenticated");
        } else if (status == QStringLiteral("2fa_required")) {
            m_authStatus = QStringLiteral("2fa_required");
            m_pendingUser = username;
            m_pendingPass = password;
            // DO NOT kill process — keep it alive for Submit2FA!
            return QStringLiteral("2fa_required");
        } else if (status == QStringLiteral("2sa_required")) {
            m_authStatus = QStringLiteral("2sa_required");
            m_pendingUser = username;
            m_pendingPass = password;
            return QStringLiteral("2sa_required");
        }

        killAuthProc();
        return QStringLiteral("unknown:") + status;
    }

    QString Submit2FA(const QString &code) {
        m_authStatus = QStringLiteral("verifying");
        m_authError.clear();

        // Use the SAME python process that AuthStart created!
        QJsonObject resp = sendAuthCmd(QStringLiteral("auth_2fa"), QJsonObject{
            {QStringLiteral("code"), code},
        });

        if (resp.contains(QStringLiteral("error"))) {
            m_authStatus = QStringLiteral("2fa_required");
            m_authError = resp.value(QStringLiteral("error")).toString();
            return QStringLiteral("error:") + m_authError;
        }

        m_authStatus = QStringLiteral("authenticated");
        m_authError.clear();
        SaveConfig(m_pendingUser, m_pendingPass);
        killAuthProc();
        return QStringLiteral("authenticated");
    }

    QString authStatus() const { return m_authStatus; }
    QString authError() const { return m_authError; }

    int trashCount() const { return m_engine ? m_engine->trashItems().size() : 0; }

    QString trashItemsJson() const {
        if (!m_engine) return QStringLiteral("[]");
        QJsonArray arr;
        for (const auto &n : m_engine->trashItems()) {
            QJsonObject o;
            o[QStringLiteral("name")] = n.path; // helper sets name into "path"-like field
            o[QStringLiteral("drivewsid")] = n.remoteDrivewsid;
            o[QStringLiteral("etag")] = n.remoteEtag;
            o[QStringLiteral("size")] = (qint64)n.size;
            o[QStringLiteral("type")] = n.type;
            o[QStringLiteral("mtime")] = (qint64)n.mtime;
            arr.append(o);
        }
        return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
    }

    // Look up an etag in the cached trash snapshot — used when the plasmoid
    // calls Restore/DeleteForever with only a drivewsid.
    QString trashEtagFor(const QString &drivewsid) const {
        if (!m_engine) return QString();
        for (const auto &n : m_engine->trashItems())
            if (n.remoteDrivewsid == drivewsid)
                return n.remoteEtag;
        return QString();
    }

    QString pairedDevicesJson() const {
        if (!m_engine) return QStringLiteral("[]");
        return QString::fromUtf8(
            QJsonDocument(m_engine->pairedDevices()).toJson(QJsonDocument::Compact));
    }

signals:
    void propertiesChanged();

private:
    void emitPropertiesChanged() {
        emit propertiesChanged();
        QDBusMessage msg = QDBusMessage::createSignal(
            QStringLiteral("/me/linuxicloud"),
            QStringLiteral("org.freedesktop.DBus.Properties"),
            QStringLiteral("PropertiesChanged"));
        msg << QStringLiteral("me.linuxicloud.Manager")
            << QVariantMap{} << QStringList{};
        QDBusConnection::sessionBus().send(msg);
    }

    SyncState *m_state;
    SyncEngine *m_engine;
    FuseMount *m_fuse;
    QString m_email;
    int m_refreshInterval;
    int m_uploadInterval;

    // Auth state
    QString m_authStatus = QStringLiteral("not_authenticated");
    QString m_authError;
    QString m_pendingUser;
    QString m_pendingPass;
};

} // namespace LinuxICloud
