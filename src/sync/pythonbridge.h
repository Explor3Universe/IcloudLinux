#pragma once

#include <QObject>
#include <QProcess>
#include <QJsonObject>
#include <QHash>
#include <QMutex>
#include <functional>

#include "models/drivenode.h"

namespace LinuxICloud {

class PythonBridge : public QObject
{
    Q_OBJECT
public:
    explicit PythonBridge(const QString &helperPath,
                          const QString &username,
                          const QString &password,
                          const QString &cookieDir,
                          QObject *parent = nullptr);
    ~PythonBridge() override;

    void start();
    void stop();
    bool isRunning() const;
    bool isAuthenticated() const { return m_authenticated; }

    // Async API — callbacks called on the main thread
    using NodeCallback = std::function<void(QVector<DriveNode>)>;
    using BoolCallback = std::function<void(bool, const QString &error)>;
    using DataCallback = std::function<void(const QByteArray &data)>;

    void authenticate(BoolCallback cb);
    void listChildren(const QString &drivewsid, NodeCallback cb,
                      const QString &parentPath = QStringLiteral("/"));
    void downloadFile(const QString &drivewsid, const QString &docwsid,
                      const QString &destPath, BoolCallback cb);
    void uploadFile(const QString &parentDrivewsid, const QString &localPath,
                    const QString &fileName, BoolCallback cb,
                    const QString &parentDocwsid = QString(),
                    const QString &parentZone = QString());
    void deleteNode(const QString &drivewsid, BoolCallback cb,
                    const QString &etag = QString());
    void mkdirRemote(const QString &parentDrivewsid, const QString &name, BoolCallback cb);
    void renameNode(const QString &drivewsid, const QString &newName, BoolCallback cb,
                    const QString &etag = QString());

    // Server-reported account storage (covers Drive + Photos + Backups + Mail + …)
    using StorageCallback = std::function<void(qint64 used, qint64 total, bool ok, const QString &err)>;
    void accountStorage(StorageCallback cb);

    // Trash
    void listTrash(NodeCallback cb);
    void recoverNode(const QString &drivewsid, BoolCallback cb,
                     const QString &etag = QString());
    void deleteForever(const QString &drivewsid, BoolCallback cb,
                       const QString &etag = QString());
    void emptyTrash(BoolCallback cb);

    // Paired Apple devices on the account
    using JsonCallback = std::function<void(const QJsonArray &items, bool ok, const QString &err)>;
    void accountDevices(JsonCallback cb);

signals:
    void bridgeStarted();
    void bridgeStopped();
    void bridgeError(const QString &error);
    void authRequired();
    void authenticated();

private slots:
    void onReadyRead();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);

private:
    void sendRequest(const QJsonObject &request);
    void handleResponse(const QJsonObject &response);
    void ensureProcess();

    QString m_helperPath;
    QString m_username;
    QString m_password;
    QString m_cookieDir;
    QProcess *m_process = nullptr;
    QByteArray m_readBuffer;
    int m_nextId = 1;
    bool m_authenticated = false;

    QHash<int, std::function<void(QJsonObject)>> m_callbacks;
};

} // namespace LinuxICloud
