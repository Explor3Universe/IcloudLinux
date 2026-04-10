#pragma once

#include <QString>
#include <QDateTime>
#include <QJsonObject>

namespace LinuxICloud {

struct DriveNode {
    QString path;
    QString parentPath;
    QString type;           // "file" or "folder"
    QString remoteDrivewsid;
    QString remoteDocwsid;
    QString remoteEtag;
    QString remoteZone;
    QString remoteShareId;
    qint64 size = 0;
    qint64 mtime = 0;
    bool hydrated = false;
    bool dirty = false;
    bool tombstone = false;
    QString localSha256;
    qint64 lastSyncedAt = 0;
    QString syncedPath;

    bool isFile() const { return type == QStringLiteral("file"); }
    bool isFolder() const { return type == QStringLiteral("folder"); }

    static DriveNode fromJson(const QJsonObject &obj) {
        DriveNode n;
        n.path = obj.value(QStringLiteral("path")).toString();
        n.parentPath = obj.value(QStringLiteral("parent_path")).toString();
        n.type = obj.value(QStringLiteral("type")).toString();
        n.remoteDrivewsid = obj.value(QStringLiteral("drivewsid")).toString();
        n.remoteDocwsid = obj.value(QStringLiteral("docwsid")).toString();
        n.remoteEtag = obj.value(QStringLiteral("etag")).toString();
        n.remoteZone = obj.value(QStringLiteral("zone")).toString();
        n.size = obj.value(QStringLiteral("size")).toInteger();
        n.mtime = obj.value(QStringLiteral("mtime")).toInteger();
        return n;
    }
};

} // namespace LinuxICloud
