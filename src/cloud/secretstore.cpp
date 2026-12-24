// SPDX-License-Identifier: GPL-3.0-or-later
#include "secretstore.h"

#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>

#undef signals // GLib has a member of that name
#include <libsecret/secret.h>

namespace icloud {

namespace {

const QString sessionFile = qEnvironmentVariable("LINUXICLOUD_SESSION_FILE");

const SecretSchema *schema()
{
    static const SecretSchema schema = {
        "io.github.Explor3Universe.LinuxIcloud",
        SECRET_SCHEMA_NONE,
        {{"kind", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
        0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    };
    return &schema;
}

std::unexpected<Error> fromGError(GError *error)
{
    const QString message = QString::fromUtf8(error->message);
    g_error_free(error);
    return fail(Errc::Io, message);
}

} // namespace

Result<QJsonObject> SecretStore::load()
{
    if (!sessionFile.isEmpty()) {
        QFile file(sessionFile);
        if (!file.exists())
            return QJsonObject();
        if (!file.open(QIODevice::ReadOnly))
            return fail(Errc::Io, file.errorString());
        return QJsonDocument::fromJson(file.readAll()).object();
    }
    GError *error = nullptr;
    gchar *secret = secret_password_lookup_sync(schema(), nullptr, &error, "kind", "session", nullptr);
    if (error)
        return fromGError(error);
    if (!secret)
        return QJsonObject();
    const QJsonObject session = QJsonDocument::fromJson(secret).object();
    secret_password_free(secret);
    return session;
}

Result<void> SecretStore::save(const QJsonObject &session)
{
    const QByteArray json = QJsonDocument(session).toJson(QJsonDocument::Compact);
    if (!sessionFile.isEmpty()) {
        QSaveFile file(sessionFile);
        if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
            || file.write(json) != json.size() || !file.commit())
            return fail(Errc::Io, file.errorString());
        return {};
    }
    GError *error = nullptr;
    secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, "iCloud session", json.constData(),
                               nullptr, &error, "kind", "session", nullptr);
    if (error)
        return fromGError(error);
    return {};
}

Result<void> SecretStore::clear()
{
    if (!sessionFile.isEmpty()) {
        QFile::remove(sessionFile);
        return {};
    }
    GError *error = nullptr;
    secret_password_clear_sync(schema(), nullptr, &error, "kind", "session", nullptr);
    if (error)
        return fromGError(error);
    return {};
}

} // namespace icloud
