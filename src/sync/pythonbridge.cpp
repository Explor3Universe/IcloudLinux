#include "sync/pythonbridge.h"

#include <QJsonDocument>
#include <QJsonArray>
#include <QDebug>
#include <QFileInfo>

namespace LinuxICloud {

PythonBridge::PythonBridge(const QString &helperPath,
                           const QString &username,
                           const QString &password,
                           const QString &cookieDir,
                           QObject *parent)
    : QObject(parent)
    , m_helperPath(helperPath)
    , m_username(username)
    , m_password(password)
    , m_cookieDir(cookieDir)
{
}

PythonBridge::~PythonBridge()
{
    stop();
}

void PythonBridge::start()
{
    ensureProcess();
}

void PythonBridge::stop()
{
    if (m_process) {
        // Disconnect first so onReadyRead/onProcessFinished can't fire on a
        // half-deleted m_process pointer once we tear it down.
        disconnect(m_process, nullptr, this, nullptr);
        m_process->write("{\"id\":0,\"method\":\"quit\"}\n");
        m_process->waitForFinished(3000);
        if (m_process->state() != QProcess::NotRunning)
            m_process->kill();
        m_process->deleteLater();
        m_process = nullptr;
    }
    m_authenticated = false;
}

bool PythonBridge::isRunning() const
{
    return m_process && m_process->state() == QProcess::Running;
}

void PythonBridge::ensureProcess()
{
    if (m_process && m_process->state() == QProcess::Running)
        return;

    delete m_process;
    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::SeparateChannels);

    connect(m_process, &QProcess::readyReadStandardOutput, this, &PythonBridge::onReadyRead);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &PythonBridge::onProcessFinished);

    QStringList args = {m_helperPath};
    m_process->start(QStringLiteral("python3"), args);
    if (!m_process->waitForStarted(5000)) {
        qCritical() << "Failed to start Python bridge:" << m_process->errorString();
        emit bridgeError(m_process->errorString());
        return;
    }

    // Send auth_start with credentials + cookie_dir.
    // pyicloud will automatically reuse a trusted session stored in cookie_dir,
    // so after the user has completed 2FA once via the plasmoid helper,
    // subsequent daemon startups authenticate silently.
    int authId = m_nextId++;
    QJsonObject init;
    init[QStringLiteral("id")] = authId;
    init[QStringLiteral("method")] = QStringLiteral("auth_start");
    init[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("username"), m_username},
        {QStringLiteral("password"), m_password},
        {QStringLiteral("cookie_dir"), m_cookieDir},
    };
    m_callbacks[authId] = [this](const QJsonObject &resp) {
        if (resp.contains(QStringLiteral("error"))) {
            QString err = resp.value(QStringLiteral("error")).toString();
            qWarning() << "PythonBridge auth_start failed:" << err;
            m_authenticated = false;
            emit authRequired();
            emit bridgeError(err);
            return;
        }
        QString status = resp.value(QStringLiteral("result")).toObject()
                             .value(QStringLiteral("status")).toString();
        if (status == QStringLiteral("authenticated")) {
            qInfo() << "PythonBridge authenticated via persisted cookies";
            m_authenticated = true;
            emit authenticated();
        } else {
            qWarning() << "PythonBridge auth_start requires interactive step:" << status
                       << "— daemon needs re-auth via plasmoid";
            m_authenticated = false;
            emit authRequired();
        }
    };
    sendRequest(init);

    emit bridgeStarted();
}

void PythonBridge::sendRequest(const QJsonObject &request)
{
    if (!m_process || m_process->state() != QProcess::Running) {
        qCritical() << "[PyBridge] Bridge not running, cannot send request:"
                    << QJsonDocument(request).toJson(QJsonDocument::Compact);
        return;
    }
    QByteArray data = QJsonDocument(request).toJson(QJsonDocument::Compact);
    qInfo() << "[PyBridge.send] >>>" << data;
    m_process->write(data + "\n");
}

void PythonBridge::onReadyRead()
{
    m_readBuffer += m_process->readAllStandardOutput();

    while (true) {
        int idx = m_readBuffer.indexOf('\n');
        if (idx < 0)
            break;

        QByteArray line = m_readBuffer.left(idx);
        m_readBuffer = m_readBuffer.mid(idx + 1);

        if (line.trimmed().isEmpty())
            continue;

        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error != QJsonParseError::NoError) {
            qWarning() << "Bridge JSON parse error:" << err.errorString();
            continue;
        }

        handleResponse(doc.object());
    }
}

void PythonBridge::handleResponse(const QJsonObject &response)
{
    int id = response.value(QStringLiteral("id")).toInt();
    qInfo() << "[PyBridge.recv] <<<" << QJsonDocument(response).toJson(QJsonDocument::Compact);

    auto it = m_callbacks.find(id);
    if (it != m_callbacks.end()) {
        auto cb = it.value();
        m_callbacks.erase(it);
        cb(response);
    } else {
        qWarning() << "[PyBridge.recv] No callback for id=" << id;
    }

    // Check for auth_required signal
    if (response.value(QStringLiteral("error")).toString().contains(
            QStringLiteral("auth"), Qt::CaseInsensitive)) {
        emit authRequired();
    }
}

void PythonBridge::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
    qCritical() << "[PyBridge] === PROCESS DIED === code:" << exitCode << "status:" << status;
    if (m_process) {
        QByteArray stderr_data = m_process->readAllStandardError();
        if (!stderr_data.isEmpty())
            qCritical() << "[PyBridge] stderr:" << stderr_data;
    }
    m_authenticated = false;
    emit bridgeStopped();

    // Fail all pending callbacks
    auto pending = m_callbacks;
    m_callbacks.clear();
    for (auto &cb : pending) {
        QJsonObject errObj;
        errObj[QStringLiteral("error")] = QStringLiteral("bridge_crashed");
        cb(errObj);
    }
}

// --- Public async API ---

void PythonBridge::authenticate(BoolCallback cb)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("auth");
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

void PythonBridge::listChildren(const QString &drivewsid, NodeCallback cb,
                                 const QString &parentPath)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("list_children");
    req[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("drivewsid"), drivewsid},
        {QStringLiteral("parent_path"), parentPath},
    };

    m_callbacks[id] = [cb](const QJsonObject &resp) {
        QVector<DriveNode> nodes;
        QJsonArray arr = resp.value(QStringLiteral("result")).toArray();
        for (const auto &val : arr)
            nodes.append(DriveNode::fromJson(val.toObject()));
        cb(nodes);
    };
    sendRequest(req);
}

void PythonBridge::downloadFile(const QString &drivewsid, const QString &docwsid,
                                 const QString &destPath, BoolCallback cb)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("download");
    req[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("drivewsid"), drivewsid},
        {QStringLiteral("docwsid"), docwsid},
        {QStringLiteral("dest_path"), destPath},
    };
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

void PythonBridge::uploadFile(const QString &parentDrivewsid, const QString &localPath,
                               const QString &fileName, BoolCallback cb,
                               const QString &parentDocwsid,
                               const QString &parentZone)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("upload");
    req[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("parent_drivewsid"), parentDrivewsid},
        {QStringLiteral("parent_docwsid"), parentDocwsid},
        {QStringLiteral("parent_zone"), parentZone},
        {QStringLiteral("local_path"), localPath},
        {QStringLiteral("file_name"), fileName},
    };
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

void PythonBridge::deleteNode(const QString &drivewsid, BoolCallback cb,
                               const QString &etag)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("delete");
    req[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("drivewsid"), drivewsid},
        {QStringLiteral("etag"), etag},
    };
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

void PythonBridge::mkdirRemote(const QString &parentDrivewsid, const QString &name,
                                BoolCallback cb)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("mkdir");
    req[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("parent_drivewsid"), parentDrivewsid},
        {QStringLiteral("name"), name},
    };
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

void PythonBridge::listTrash(NodeCallback cb)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("list_trash");
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        QVector<DriveNode> nodes;
        QJsonArray arr = resp.value(QStringLiteral("result")).toArray();
        for (const auto &val : arr)
            nodes.append(DriveNode::fromJson(val.toObject()));
        cb(nodes);
    };
    sendRequest(req);
}

void PythonBridge::recoverNode(const QString &drivewsid, BoolCallback cb,
                                const QString &etag)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("recover");
    req[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("drivewsid"), drivewsid},
        {QStringLiteral("etag"), etag},
    };
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

void PythonBridge::deleteForever(const QString &drivewsid, BoolCallback cb,
                                  const QString &etag)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("delete_forever");
    req[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("drivewsid"), drivewsid},
        {QStringLiteral("etag"), etag},
    };
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

void PythonBridge::emptyTrash(BoolCallback cb)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("empty_trash");
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

void PythonBridge::accountDevices(JsonCallback cb)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("account_devices");
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        if (resp.contains(QStringLiteral("error"))) {
            cb(QJsonArray{}, false, resp.value(QStringLiteral("error")).toString());
            return;
        }
        cb(resp.value(QStringLiteral("result")).toArray(), true, QString());
    };
    sendRequest(req);
}

void PythonBridge::accountStorage(StorageCallback cb)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("account_storage");
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        if (resp.contains(QStringLiteral("error"))) {
            cb(0, 0, false, resp.value(QStringLiteral("error")).toString());
            return;
        }
        QJsonObject r = resp.value(QStringLiteral("result")).toObject();
        qint64 used  = (qint64)r.value(QStringLiteral("used_bytes")).toDouble();
        qint64 total = (qint64)r.value(QStringLiteral("total_bytes")).toDouble();
        cb(used, total, true, QString());
    };
    sendRequest(req);
}

void PythonBridge::renameNode(const QString &drivewsid, const QString &newName,
                               BoolCallback cb, const QString &etag)
{
    ensureProcess();
    int id = m_nextId++;
    QJsonObject req;
    req[QStringLiteral("id")] = id;
    req[QStringLiteral("method")] = QStringLiteral("rename");
    req[QStringLiteral("params")] = QJsonObject{
        {QStringLiteral("drivewsid"), drivewsid},
        {QStringLiteral("name"), newName},
        {QStringLiteral("etag"), etag},
    };
    m_callbacks[id] = [cb](const QJsonObject &resp) {
        bool ok = !resp.contains(QStringLiteral("error"));
        cb(ok, resp.value(QStringLiteral("error")).toString());
    };
    sendRequest(req);
}

} // namespace LinuxICloud
