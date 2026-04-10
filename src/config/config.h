#pragma once

#include <QString>
#include <QJsonObject>

namespace LinuxICloud {

struct Config {
    QString username;
    QString password;
    QString cacheDir;
    QString cookieDir;
    QString mountPoint;
    QString warmupMode = QStringLiteral("background");
    QString conflictMode = QStringLiteral("copy");
    int uploadIntervalSeconds = 30;
    int refreshIntervalSeconds = 300;
    int warmupWorkers = 1;
    QString helperPath;     // path to icloud_helper.py

    static Config load(const QString &path);
    static Config defaults();
};

} // namespace LinuxICloud
