#include "config/config.h"
#include "config/paths.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace LinuxICloud {

Config Config::defaults()
{
    Config c;
    c.cacheDir = QDir::homePath() + QStringLiteral("/.cache/icloud-linux");
    c.cookieDir = QDir::homePath() + QStringLiteral("/.config/icloud-linux/cookies");
    c.mountPoint = QDir::homePath() + QStringLiteral("/iCloud");
    c.helperPath = QString::fromUtf8(Paths::kHelperScript);
    return c;
}

Config Config::load(const QString &path)
{
    Config c = defaults();

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return c;

    QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return c;

    QJsonObject obj = doc.object();
    if (obj.contains(QStringLiteral("username")))
        c.username = obj.value(QStringLiteral("username")).toString();
    if (obj.contains(QStringLiteral("password")))
        c.password = obj.value(QStringLiteral("password")).toString();
    if (obj.contains(QStringLiteral("cache_dir")))
        c.cacheDir = obj.value(QStringLiteral("cache_dir")).toString();
    if (obj.contains(QStringLiteral("cookie_dir")))
        c.cookieDir = obj.value(QStringLiteral("cookie_dir")).toString();
    if (obj.contains(QStringLiteral("mount_point")))
        c.mountPoint = obj.value(QStringLiteral("mount_point")).toString();
    if (obj.contains(QStringLiteral("warmup_mode")))
        c.warmupMode = obj.value(QStringLiteral("warmup_mode")).toString();
    if (obj.contains(QStringLiteral("upload_interval_seconds")))
        c.uploadIntervalSeconds = obj.value(QStringLiteral("upload_interval_seconds")).toInt(30);
    if (obj.contains(QStringLiteral("refresh_interval_seconds")))
        c.refreshIntervalSeconds = obj.value(QStringLiteral("refresh_interval_seconds")).toInt(300);
    if (obj.contains(QStringLiteral("warmup_workers")))
        c.warmupWorkers = obj.value(QStringLiteral("warmup_workers")).toInt(1);
    if (obj.contains(QStringLiteral("helper_path")))
        c.helperPath = obj.value(QStringLiteral("helper_path")).toString();

    return c;
}

} // namespace LinuxICloud
