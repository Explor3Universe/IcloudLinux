// SPDX-License-Identifier: GPL-3.0-or-later
#include "desktop.h"

#include <KLocalizedString>

#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace icloud {

namespace {

const QString kViewServer = u"org.kde.kuiserver"_s;
const QString kViewInterface = u"org.kde.JobViewV3"_s;

bool isActive(const Transfer &transfer)
{
    return transfer.state == Transfer::Queued || transfer.state == Transfer::Running;
}

} // namespace

ProgressJob::ProgressJob(Transfers &transfers) : m_transfers(transfers)
{
    connect(&transfers, &Transfers::changed, this, &ProgressJob::changed);
    connect(&transfers, &Transfers::removed, this, &ProgressJob::removed);
    m_delay.setSingleShot(true);
    m_delay.setInterval(1500ms);
    connect(&m_delay, &QTimer::timeout, this, &ProgressJob::request);
    m_refresh.setInterval(500ms);
    connect(&m_refresh, &QTimer::timeout, this, &ProgressJob::update);
}

void ProgressJob::changed(const Transfer &transfer)
{
    if (isActive(transfer) || m_batch.contains(transfer.id))
        m_batch.insert(transfer.id, transfer);
    const bool active = std::ranges::any_of(m_batch, isActive);
    if (!active)
        finish();
    else if (!m_requested && !m_delay.isActive())
        m_delay.start();
}

void ProgressJob::removed(quint64 id)
{
    m_batch.remove(id);
    if (std::ranges::none_of(m_batch, isActive))
        finish();
}

void ProgressJob::request()
{
    m_requested = true;
    auto message = QDBusMessage::createMethodCall(kViewServer, u"/JobViewServer"_s,
                                                  u"org.kde.JobViewServerV2"_s, u"requestView"_s);
    message << kAppId << 1 /* can be cancelled */ << QVariantMap{{u"immediate"_s, true}};
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher] {
        watcher->deleteLater();
        const QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        if (reply.isError())
            return; // not Plasma
        m_view = reply.value().path();
        QDBusConnection::sessionBus().connect(kViewServer, m_view, kViewInterface, u"cancelRequested"_s, this,
                                              SLOT(cancelRequested()));
        if (!m_requested) {
            m_requested = true;
            finish(); // was over before the view was there
            return;
        }
        update();
        m_refresh.start();
    });
}

void ProgressJob::update()
{
    if (m_view.isEmpty())
        return;
    qint64 total = 0;
    qint64 done = 0;
    int files = 0;
    int finished = 0;
    int uploads = 0;
    QString current;
    for (const Transfer &transfer : std::as_const(m_batch)) {
        ++files;
        uploads += transfer.kind == Transfer::Upload;
        finished += transfer.state == Transfer::Done;
        total += transfer.total;
        done += transfer.state == Transfer::Done ? transfer.total : transfer.done;
        if (transfer.state == Transfer::Running)
            current = transfer.name;
    }
    const QVariantMap properties{
        {u"title"_s, uploads == files ? i18n("Uploading to iCloud")
                      : uploads == 0 ? i18n("Downloading from iCloud")
                                     : i18n("Transferring files with iCloud")},
        {u"totalBytes"_s, quint64(total)},
        {u"processedBytes"_s, quint64(done)},
        {u"totalFiles"_s, quint64(files)},
        {u"processedFiles"_s, quint64(finished)},
        {u"percent"_s, uint(total > 0 ? done * 100 / total : 0)},
        {u"descriptionLabel1"_s, i18n("File")},
        {u"descriptionValue1"_s, current},
    };
    auto message = QDBusMessage::createMethodCall(kViewServer, m_view, kViewInterface, u"update"_s);
    message << properties;
    QDBusConnection::sessionBus().call(message, QDBus::NoBlock);
}

void ProgressJob::finish()
{
    m_delay.stop();
    m_refresh.stop();
    if (!m_view.isEmpty()) {
        update();
        auto message = QDBusMessage::createMethodCall(kViewServer, m_view, kViewInterface, u"terminate"_s);
        message << uint(0) << QString() << QVariantMap();
        QDBusConnection::sessionBus().call(message, QDBus::NoBlock);
        QDBusConnection::sessionBus().disconnect(kViewServer, m_view, kViewInterface, u"cancelRequested"_s, this,
                                                 SLOT(cancelRequested()));
        m_view.clear();
    }
    m_requested = false;
    m_batch.clear();
}

void ProgressJob::cancelRequested()
{
    const auto batch = m_batch;
    for (const Transfer &transfer : batch) {
        if (isActive(transfer))
            m_transfers.cancel(transfer.id);
    }
}

namespace desktop {

void notify(const QString &title, const QString &text, const QString &icon)
{
    auto message = QDBusMessage::createMethodCall(u"org.freedesktop.Notifications"_s, u"/org/freedesktop/Notifications"_s,
                                                  u"org.freedesktop.Notifications"_s, u"Notify"_s);
    message << i18n("iCloud Drive") << uint(0) << icon << title << text << QStringList()
            << QVariantMap{{u"desktop-entry"_s, kAppId}} << -1;
    QDBusConnection::sessionBus().call(message, QDBus::NoBlock);
}

void filesChanged(const QString &directory)
{
    auto message = QDBusMessage::createSignal(u"/"_s, u"org.kde.KDirNotify"_s, u"FilesAdded"_s);
    message << QUrl::fromLocalFile(directory).toString();
    QDBusConnection::sessionBus().send(message);
}

namespace {

QString placesFile()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + u"/user-places.xbel"_s;
}

bool rewritePlaces(const std::function<bool(QString &)> &edit)
{
    QFile file(placesFile());
    if (!file.open(QIODevice::ReadOnly))
        return false;
    QString xml = QString::fromUtf8(file.readAll());
    if (!edit(xml))
        return false;
    QSaveFile saved(placesFile());
    return saved.open(QIODevice::WriteOnly) && saved.write(xml.toUtf8()) > 0 && saved.commit();
}

} // namespace

void addPlace(const QString &path)
{
    const QString href = QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded).toHtmlEscaped();
    rewritePlaces([&href](QString &xml) {
        const qsizetype end = xml.lastIndexOf("</xbel>"_L1);
        if (end < 0 || xml.contains("href=\""_L1 + href + u'"'))
            return false;
        xml.insert(end, uR"( <bookmark href="%1">
  <title>iCloud Drive</title>
  <info>
   <metadata owner="http://freedesktop.org">
    <bookmark:icon name="folder-cloud"/>
   </metadata>
  </info>
 </bookmark>
)"_s.arg(href));
        return true;
    });
}

void removePlace(const QString &path)
{
    const QString href = QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded).toHtmlEscaped();
    rewritePlaces([&href](QString &xml) {
        const qsizetype start = xml.indexOf(" <bookmark href=\""_L1 + href + u'"');
        const qsizetype end = xml.indexOf("</bookmark>\n"_L1, start);
        if (start < 0 || end < 0)
            return false;
        xml.remove(start, end + 12 - start);
        return true;
    });
}

void keepIndexerOut(const QString &path)
{
    const QString tool = QStandardPaths::findExecutable(u"balooctl6"_s);
    if (tool.isEmpty())
        return;
    auto *list = new QProcess;
    QObject::connect(list, &QProcess::finished, list, [list, tool, path] {
        const auto excluded = QString::fromUtf8(list->readAllStandardOutput()).split(u'\n', Qt::SkipEmptyParts);
        const bool known = std::ranges::any_of(excluded, [&path](const QString &line) {
            return QDir::cleanPath(line.trimmed()) == path;
        });
        if (!known && list->exitCode() == 0)
            QProcess::startDetached(tool, {u"config"_s, u"add"_s, u"excludeFolders"_s, path});
        list->deleteLater();
    });
    list->start(tool, {u"config"_s, u"list"_s, u"excludeFolders"_s});
}

} // namespace desktop
} // namespace icloud
