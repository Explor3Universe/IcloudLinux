// SPDX-License-Identifier: GPL-3.0-or-later
#include "drive.h"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMimeDatabase>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <utility>

using namespace Qt::StringLiterals;

namespace icloud {

namespace {

const QString kDefaultZone = u"com.apple.CloudDocs"_s;
constexpr auto kReceiptLifetime = std::chrono::minutes(30);

qint64 epoch(const QJsonValue &value)
{
    const QDateTime time = QDateTime::fromString(value.toString(), Qt::ISODate);
    return time.isValid() ? time.toSecsSinceEpoch() : 0;
}

QJsonObject reference(const Item &item)
{
    return {{"drivewsid"_L1, item.id}, {"etag"_L1, item.etag}, {"clientId"_L1, item.id}};
}

} // namespace

Item folderFromId(const QString &id)
{
    const QStringList parts = id.split(u"::"_s); // type, zone, document
    Item folder;
    folder.id = id;
    folder.type = Item::Folder;
    folder.zone = parts.value(1);
    folder.document = parts.value(2);
    return folder;
}

QString joinName(const QString &name, const QString &extension)
{
    return extension.isEmpty() ? name : name + u'.' + extension;
}

Item itemFromJson(const QJsonObject &json)
{
    Item item;
    item.id = json["drivewsid"_L1].toString();
    item.document = json["docwsid"_L1].toString();
    item.zone = json["zone"_L1].toString(kDefaultZone);
    item.etag = json["etag"_L1].toString();
    item.parent = json["parentId"_L1].toString();
    item.name = joinName(json["name"_L1].toString(), json["extension"_L1].toString());

    const QString type = json["type"_L1].toString();
    if (type == "APP_LIBRARY"_L1)
        item.type = Item::Library;
    else if (type == "FOLDER"_L1 || (type.isEmpty() && item.id.startsWith("FOLDER"_L1)))
        item.type = Item::Folder;

    item.size = json["size"_L1].toInteger();
    item.modified = epoch(json["dateModified"_L1]);
    if (!item.modified)
        item.modified = epoch(json["dateCreated"_L1]);
    item.children = json["directChildrenCount"_L1].toInt(-1);
    item.restorePath = json["restorePath"_L1].toString();
    item.expires = epoch(json["dateExpiration"_L1]);
    item.share = json["shareID"_L1].toObject();
    if (item.id.contains("_IN_SHARED_FOLDER"_L1))
        item.owner = json["owner"_L1]["ownerRecordName"_L1].toString();
    return item;
}

Result<Listing> DriveApi::list(const Item &folder)
{
    QJsonObject request{{"drivewsid"_L1, folder.id}, {"partialData"_L1, false}};
    if (!folder.share.isEmpty())
        request["shareID"_L1] = folder.share;
    ApiCall call;
    call.path = u"/retrieveItemDetailsInFolders"_s;
    call.body = QJsonArray{request};
    auto answer = m_session.call(call);
    if (!answer)
        return fail(answer.error());

    const QJsonObject details = answer->toArray().first().toObject();
    const QString status = details["status"_L1].toString(u"OK"_s);
    if (status == "ID_INVALID"_L1)
        return fail(Errc::NotFound, u"The folder no longer exists"_s);
    if (status != "OK"_L1 || !details["items"_L1].isArray())
        return fail(Errc::Protocol, u"A folder without a list of items (%1)"_s.arg(status));

    Listing listing;
    listing.complete = details["items"_L1].toArray().size() >= details["numberOfItems"_L1].toInteger();
    for (const QJsonValue value : details["items"_L1].toArray()) {
        Item item = itemFromJson(value.toObject());
        if (!item.id.isEmpty() && !item.name.isEmpty())
            listing.items.append(std::move(item));
    }
    return listing;
}

// Every change is answered with a list that has a status for each item.
Result<QList<Result<Item>>> DriveApi::change(const QString &path, const QJsonObject &body, const QString &listKey,
                                             std::chrono::seconds grace)
{
    ApiCall call;
    call.path = path;
    call.body = body;
    call.repeatable = false;
    call.grace = grace;
    std::unique_lock lock(m_changing);
    auto answer = m_session.call(call);
    lock.unlock();
    if (!answer)
        return fail(answer.error());

    QList<Result<Item>> results;
    for (const QJsonValue value : (*answer)[listKey].toArray()) {
        const QJsonObject json = value.toObject();
        const QString status = json["status"_L1].toString(u"OK"_s);
        if (status == "OK"_L1 && json.contains("drivewsid"_L1))
            results.append(itemFromJson(json));
        else if (status == "ETAG_CONFLICT"_L1 || status == "ID_INVALID"_L1 || status == "NOT_FOUND"_L1)
            results.append(fail(Errc::NotFound, u"It was changed or removed on another device"_s));
        else if (status.contains("QUOTA"_L1))
            results.append(fail(Errc::Quota, status));
        else
            results.append(fail(Errc::Refused, u"iCloud refused: %1"_s.arg(status)));
    }
    return results;
}

Result<Item> DriveApi::single(const QString &path, QJsonObject body, const QString &listKey)
{
    const auto results = change(path, body, listKey);
    if (!results)
        return fail(results.error());
    return results->isEmpty() ? fail(Errc::Protocol, u"An empty answer"_s) : results->constFirst();
}

Result<Item> DriveApi::createFolder(const QString &parentId, const QString &name)
{
    const QString temporary =
        u"FOLDER::UNKNOWN_ZONE::TempId-"_s + QUuid::createUuid().toString(QUuid::WithoutBraces);
    return single(u"/createFolders"_s,
                  {{"destinationDrivewsId"_L1, parentId},
                   {"folders"_L1, QJsonArray{QJsonObject{{"clientId"_L1, temporary}, {"name"_L1, name}}}}},
                  u"folders"_s);
}

// If the answer gets lost, looks into the folder where the item should be by
// now, and asks once more if nothing has happened to it.
Result<Item> DriveApi::insist(const Item &item, const QString &folderId, const Change &change)
{
    Result<Item> result = change(item);
    for (int again = 0; again < 2 && !result && result.error().unclear; ++again) {
        const auto listing = list(folderFromId(folderId));
        if (!listing)
            break;
        const auto there = std::ranges::find(listing->items, item.id, &Item::id);
        if (there != listing->items.cend() && (item.parent != folderId || there->name != item.name))
            return *there;
        result = change(there != listing->items.cend() ? *there : item);
    }
    return result;
}

Result<Item> DriveApi::rename(const Item &item, const QString &name)
{
    return insist(item, item.parent, [this, &name](const Item &now) {
        QJsonObject entry = reference(now);
        entry["name"_L1] = name;
        return single(u"/renameItems"_s, {{"items"_L1, QJsonArray{entry}}}, u"items"_s);
    });
}

Result<Item> DriveApi::move(const Item &item, const QString &folderId)
{
    return insist(item, folderId, [this, &folderId](const Item &now) {
        return single(u"/moveItems"_s,
                      {{"destinationDrivewsId"_L1, folderId}, {"items"_L1, QJsonArray{reference(now)}}},
                      u"items"_s);
    });
}

Result<QList<Result<Item>>> DriveApi::trash(const QList<Item> &items)
{
    QJsonArray references;
    for (const Item &item : items)
        references.append(reference(item));
    // Without a connection this can wait, and nobody has to wait for it.
    auto results = change(u"/moveItemsToTrash"_s, {{"items"_L1, references}}, u"items"_s, std::chrono::seconds(0));
    if (results && results->size() != items.size())
        return fail(Errc::Protocol, u"An answer for other items"_s);
    return results;
}

Result<Item> DriveApi::restore(const Item &item)
{
    return single(u"/putBackItemsFromTrash"_s, {{"items"_L1, QJsonArray{reference(item)}}}, u"items"_s);
}

Result<void> DriveApi::erase(const Item &item)
{
    ApiCall call;
    call.path = u"/deleteItems"_s;
    call.body = QJsonObject{{"items"_L1, QJsonArray{reference(item)}}};
    call.repeatable = false;
    std::unique_lock lock(m_changing);
    auto answer = m_session.call(call);
    lock.unlock();
    if (!answer)
        return fail(answer.error());
    const QString status = (*answer)["items"_L1][0]["status"_L1].toString(u"OK"_s);
    if (status != "OK"_L1)
        return fail(Errc::Refused, u"iCloud refused: %1"_s.arg(status));
    return {};
}

Result<Download> DriveApi::download(const Item &item)
{
    ApiCall call;
    call.service = Endpoint::Documents;
    call.method = "GET";
    call.path = u"/ws/%1/download/by_id"_s.arg(item.zone);
    if (!item.owner.isEmpty())
        call.path += u'/' + QString::fromUtf8(QUrl::toPercentEncoding(item.owner));
    call.query = {{u"document_id"_s, item.document}};
    auto answer = m_session.call(call);
    if (!answer)
        return fail(answer.error());

    const auto url = [&](QLatin1StringView key) { return (*answer)[key]["url"_L1].toString().toUtf8(); };
    const auto signature = [&](QLatin1StringView key) {
        return (*answer)[key]["signature"_L1].toString().toUtf8();
    };
    if (const QByteArray data = url("data_token"_L1); !data.isEmpty())
        return Download{data, signature("data_token"_L1), false};
    if (const QByteArray package = url("package_token"_L1); !package.isEmpty())
        return Download{package, signature("package_token"_L1), true};
    return fail(Errc::Protocol, u"No download address in the answer"_s);
}

Result<UploadReceipt> DriveApi::sendContents(const UploadJob &job)
{
    const QFileInfo file(job.file);
    if (!file.isFile())
        return fail(Errc::Io, u"%1 is gone"_s.arg(job.file));
    UploadReceipt receipt;
    receipt.zone = job.folder.zone;
    receipt.size = file.size();
    receipt.modified = file.lastModified().toMSecsSinceEpoch();

    // 1. Ask where to send it.
    ApiCall ask;
    ask.service = Endpoint::Documents;
    ask.path = u"/ws/%1/upload/web"_s.arg(job.folder.zone);
    ask.body = QJsonObject{
        {"filename"_L1, job.name},
        {"type"_L1, u"FILE"_s},
        {"content_type"_L1, QMimeDatabase().mimeTypeForFile(job.name, QMimeDatabase::MatchExtension).name()},
        {"size"_L1, receipt.size},
    };
    ask.cancel = job.cancel;
    auto place = m_session.call(ask);
    if (!place)
        return fail(place.error());
    const QJsonValue slot = place->toArray().first();
    receipt.document = slot["document_id"_L1].toString();
    const QByteArray url = slot["url"_L1].toString().toUtf8();
    if (receipt.document.isEmpty() || url.isEmpty())
        return fail(Errc::Protocol, u"No upload address in the answer"_s);

    // 2. Send the contents.
    HttpRequest send;
    send.method = "POST";
    send.url = url;
    send.upload = {job.file, job.name.toUtf8()};
    send.sent = job.progress;
    send.cancel = job.cancel;
    send.timeout = {};
    send.patience = std::chrono::minutes(3); // Apple digests a large file before it answers
    auto sent = m_http.perform(send);
    if (!sent)
        return fail(sent.error());
    if (!sent->ok())
        return fail(errorFromResponse(*sent));
    receipt.stored = QJsonDocument::fromJson(sent->body).object()["singleFile"_L1].toObject();
    if (receipt.stored["size"_L1].toInteger(-1) != receipt.size)
        return fail(Errc::Server, u"The file changed while it was being sent"_s);
    receipt.at = std::chrono::steady_clock::now();
    return receipt;
}

Result<Item> DriveApi::upload(const UploadJob &job)
{
    const QFileInfo file(job.file);
    std::optional<UploadReceipt> kept = job.receipt ? std::exchange(*job.receipt, {}) : std::nullopt;
    const bool reused = kept && kept->zone == job.folder.zone && kept->size == file.size()
        && kept->modified == file.lastModified().toMSecsSinceEpoch()
        && std::chrono::steady_clock::now() - kept->at < kReceiptLifetime;
    const auto receipt = reused ? Result<UploadReceipt>(*kept) : sendContents(job);
    if (!receipt)
        return fail(receipt.error());
    const QString &document = receipt->document;
    const QJsonObject &stored = receipt->stored;
    if (job.confirm && !job.confirm(document, stored["fileChecksum"_L1].toString().toUtf8()))
        return fail(Errc::Cancelled, u"no longer wanted"_s);

    // 3. Give the contents a place in the folder. Nothing shows up in iCloud
    // before this.
    QJsonObject data{
        {"signature"_L1, stored["fileChecksum"_L1]},
        {"reference_signature"_L1, stored["referenceChecksum"_L1]},
        {"wrapping_key"_L1, stored["wrappingKey"_L1]},
        {"size"_L1, receipt->size},
    };
    if (stored.contains("receipt"_L1)) // not for empty files
        data["receipt"_L1] = stored["receipt"_L1];
    const bool replace = !job.replaces.isEmpty();
    const qint64 modified = (job.modified ? job.modified : file.lastModified().toSecsSinceEpoch()) * 1000;
    ApiCall commit;
    commit.service = Endpoint::Documents;
    commit.path = u"/ws/%1/update/documents"_s.arg(job.folder.zone);
    commit.body = QJsonObject{
        {"command"_L1, replace ? u"modify_file"_s : u"add_file"_s},
        {"document_id"_L1, replace ? job.replaces : document},
        {"data"_L1, data},
        {"path"_L1, QJsonObject{{"starting_document_id"_L1, job.folder.document}, {"path"_L1, job.name}}},
        {"allow_conflict"_L1, !replace},
        {"create_short_guid"_L1, true},
        {"file_flags"_L1,
         QJsonObject{{"is_writable"_L1, true}, {"is_executable"_L1, false}, {"is_hidden"_L1, false}}},
        {"mtime"_L1, modified},
        {"btime"_L1, modified},
    };
    commit.repeatable = replace;
    std::unique_lock lock(m_changing);
    auto committed = m_session.call(commit);
    lock.unlock();
    if (!committed) {
        // The answer may have been lost on the way back. Sending the file once
        // more would then leave a second copy, so look first.
        if (!replace && committed.error().unclear) {
            if (auto listing = list(job.folder)) {
                for (const Item &item : listing->items) {
                    if (item.document == document)
                        return item;
                }
            }
        }
        if (committed.error().transient() && job.receipt)
            *job.receipt = *receipt;
        // Whatever is wrong with an old receipt, a new one may do.
        if (reused && !committed.error().transient() && !committed.error().unclear
            && committed.error().code != Errc::NotFound)
            return fail(Errc::Server, committed.error().message);
        return fail(committed.error());
    }
    const QJsonObject result = (*committed)["results"_L1][0].toObject();
    const QJsonObject json = result["document"_L1].toObject();
    if (result["status"_L1]["status_code"_L1].toInt() != 0 || json.isEmpty())
        return fail(Errc::Refused, result["status"_L1]["error_message"_L1].toString());

    Item item;
    item.document = json["document_id"_L1].toString();
    item.zone = json["zone"_L1].toString(job.folder.zone);
    item.id = u"FILE::%1::%2"_s.arg(item.zone, item.document);
    item.etag = json["etag"_L1].toString();
    item.parent = job.folder.id;
    item.name = json["name"_L1].toString();
    item.size = json["size"_L1].toInteger();
    item.modified = json["mtime"_L1].toInteger() / 1000;
    return item;
}

Result<Storage> DriveApi::storage()
{
    ApiCall call;
    call.service = Endpoint::Account;
    call.path = u"/setup/ws/1/storageUsageInfo"_s;
    auto answer = m_session.call(call);
    if (!answer)
        return fail(answer.error());

    Storage storage;
    const QJsonValue info = (*answer)["storageUsageInfo"_L1];
    storage.used = info["usedStorageInBytes"_L1].toInteger();
    storage.total = info["totalStorageInBytes"_L1].toInteger();
    if (storage.total <= 0)
        return fail(Errc::Protocol, u"No storage size in the answer"_s);
    for (const QJsonValue part : (*answer)["storageUsageByMedia"_L1].toArray()) {
        storage.parts.append({part["mediaKey"_L1].toString(), part["displayLabel"_L1].toString(),
                              part["displayColor"_L1].toString(), part["usageInBytes"_L1].toInteger()});
    }
    return storage;
}

} // namespace icloud
