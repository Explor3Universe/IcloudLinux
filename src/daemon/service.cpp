// SPDX-License-Identifier: GPL-3.0-or-later
#include "service.h"

#include "cloud/secretstore.h"
#include "paths.h"

#include <KLocalizedString>

#include <QDBusConnection>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QNetworkInformation>
#include <QStandardPaths>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace icloud {

Q_LOGGING_CATEGORY(lcService, "linuxicloud.service", QtInfoMsg)

namespace {

constexpr qint64 kDefaultCache = 2LL << 30;
constexpr auto kReconnect = 30s;

QString writable(QStandardPaths::StandardLocation location, const QString &name)
{
    return QStandardPaths::writableLocation(location) + u"/linuxicloud/"_s + name;
}

} // namespace

Service::Service()
    : m_session(m_http)
    , m_drive(m_http, m_session)
    , m_settings(writable(QStandardPaths::GenericConfigLocation, u"linuxicloud.conf"_s), QSettings::IniFormat)
    , m_cache(m_drive, m_http, writable(QStandardPaths::GenericCacheLocation, u"content"_s),
              m_settings.value("cacheLimit", kDefaultCache).toLongLong())
    , m_library(m_drive, m_cache, writable(QStandardPaths::GenericStateLocation, u"drafts"_s))
    , m_transfers(m_drive, m_http, m_library)
    , m_mount(m_library, m_cache, writable(QStandardPaths::GenericStateLocation, u"trash"_s))
    , m_progress(m_transfers)
{
    // These come from worker threads.
    m_session.onChanged = [this] {
        QMetaObject::invokeMethod(this, [this] {
            m_saveNeeded = true;
            m_saveTimer.start();
        });
    };
    m_session.onSignedOut = [this] {
        QMetaObject::invokeMethod(this, [this] {
            m_saveNeeded = false;
            setState(SignedOut, i18n("Apple ended the session. Sign in again to go on."));
            desktop::notify(i18n("Sign in to iCloud again"),
                            i18n("Apple ended the session. Files waiting to be uploaded are kept."),
                            u"folder-cloud"_s);
        });
    };
    m_session.onApprovalNeeded = [this] {
        QMetaObject::invokeMethod(this, [this] {
            setState(Approval);
            desktop::notify(i18n("Allow access on your iPhone"),
                            i18n("Advanced Data Protection is on. Confirm the request on a trusted device."),
                            u"folder-cloud"_s);
        });
    };

    m_session.onApproved = [this] {
        QMetaObject::invokeMethod(this, [this] {
            if (m_state == Approval)
                connectToCloud();
        });
    };
    m_mount.onEnded = [this] {
        QMetaObject::invokeMethod(this, [this] {
            if (!m_mountBusy && m_mount.active() && !m_mount.connected()) {
                m_mount.stop();
                Q_EMIT changed();
            }
        });
    };

    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(3s);
    connect(&m_saveTimer, &QTimer::timeout, this, &Service::saveSession);
    m_retryTimer.setSingleShot(true);
    m_retryTimer.setInterval(kReconnect);
    connect(&m_retryTimer, &QTimer::timeout, this, &Service::connectToCloud);
    m_storageTimer.setSingleShot(true);
    m_storageTimer.setInterval(5s);
    connect(&m_storageTimer, &QTimer::timeout, this, [this] {
        m_storageAt = {};
        refreshStorage();
    });

    connect(&m_library, &Library::folderChanged, this, [this](const QString &, const QString &path) {
        if (!m_mount.active() || path.isEmpty())
            return;
        desktop::filesChanged(m_mount.path() + (path == "/"_L1 ? QString() : path));
    });
    connect(&m_library, &Library::trashChanged, &m_storageTimer, qOverload<>(&QTimer::start));
    connect(&m_library, &Library::trashingFailed, this, [](const QString &name, const Error &error) {
        desktop::notify(i18n("\"%1\" was not deleted", name), error.message, u"dialog-warning"_s);
    });
    connect(&m_transfers, &Transfers::changed, this, [this](const Transfer &transfer) {
        if (transfer.kind == Transfer::Upload && transfer.state == Transfer::Done)
            m_storageTimer.start();
        const auto now = std::chrono::steady_clock::now();
        if (transfer.kind == Transfer::Upload && transfer.state == Transfer::Failed
            && transfer.error->code != Errc::Cancelled && now - m_complainedAt > 10s) {
            m_complainedAt = now; // a whole folder may be affected
            desktop::notify(transfer.error->code == Errc::Quota ? i18n("iCloud storage is full")
                                                               : i18n("An upload to iCloud has failed"),
                            i18n("\"%1\" was not uploaded.", transfer.name), u"dialog-warning"_s);
        }
    });

    if (QNetworkInformation::loadDefaultBackend()) {
        const auto *network = QNetworkInformation::instance();
        const auto update = [this](QNetworkInformation::Reachability reachability) {
            networkChanged(reachability != QNetworkInformation::Reachability::Disconnected);
        };
        connect(network, &QNetworkInformation::reachabilityChanged, this, update);
        m_http.setOffline(network->reachability() == QNetworkInformation::Reachability::Disconnected);
    }
    QDBusConnection::systemBus().connect(u"org.freedesktop.login1"_s, u"/org/freedesktop/login1"_s,
                                         u"org.freedesktop.login1.Manager"_s, u"PrepareForSleep"_s, this,
                                         SLOT(prepareForSleep(bool)));
}

Service::~Service()
{
    stop();
}

void Service::stop()
{
    if (m_login)
        m_login->kill();
    // What was deleted a moment ago still has to be reported. If that does not
    // work out, it is simply back next time.
    QThreadPool last;
    last.start([this] { m_library.finishTrashing(); });
    last.waitForDone(4000);
    m_http.abort();
    last.waitForDone();
    m_transfers.stop();
    m_mount.stop();
    m_pool.waitForDone();
    if (std::exchange(m_saveNeeded, false))
        saveSession();
}

QString Service::stateName() const
{
    switch (m_state) {
    case Starting: return u"starting"_s;
    case SignedOut: return u"signed-out"_s;
    case SigningIn: return u"signing-in"_s;
    case Connecting: return u"connecting"_s;
    case Approval: return u"approval"_s;
    case Online: return u"online"_s;
    case Offline: return u"offline"_s;
    }
    return {};
}

void Service::setState(State state, const QString &error)
{
    if (m_state == state && m_lastError == error)
        return;
    m_state = state;
    m_lastError = error;
    qCInfo(lcService).noquote() << "State:" << stateName() << error;
    Q_EMIT changed();
}

void Service::start()
{
    // The keyring may ask for its password and take as long as the user does.
    m_pool.start([this] {
        const auto saved = SecretStore::load();
        QMetaObject::invokeMethod(this, [this, saved] {
            if (!saved)
                setState(SignedOut, i18n("The keyring is not available: %1", saved.error().message));
            else if (m_session.restore(*saved))
                connectToCloud();
            else
                setState(SignedOut);
        });
    });
}

void Service::connectToCloud()
{
    if (!m_session.signedIn())
        return;
    m_retryTimer.stop();
    if (m_state != Online)
        setState(Connecting);
    m_pool.start([this] {
        const Result<void> result = m_session.ensure();
        QMetaObject::invokeMethod(this, [this, result] { connected(result); });
    });
}

void Service::connected(const Result<void> &result)
{
    if (!m_session.signedIn())
        return; // onSignedOut() has seen to it
    if (!result) {
        setState(Offline, result.error().message);
        m_retryTimer.start();
    } else {
        setState(Online);
    }
    openAccount();
    updateMount();
    if (result) {
        m_transfers.resume();
        m_storageAt = {};
        refreshStorage();
    }
}

void Service::networkChanged(bool reachable)
{
    m_http.setOffline(!reachable);
    m_http.dropConnections();
    if (m_state != Online && m_state != Offline && m_state != Connecting)
        return;
    if (reachable) {
        connectToCloud();
        m_transfers.resume();
    } else {
        setState(Offline);
    }
}

void Service::prepareForSleep(bool sleeping)
{
    if (sleeping)
        return;
    m_http.dropConnections();
    if (m_state == Online || m_state == Offline)
        connectToCloud();
}

// ── Signing in and out ──────────────────────────────────────────────────

void Service::signIn()
{
    if (m_login || (m_state != SignedOut && m_state != Starting))
        return;
    if (m_signingOut) {
        m_signInWanted = true; // or the one would take the other away
        return;
    }
    const QString program = qEnvironmentVariable("LINUXICLOUD_LOGIN", paths::kLogin);
    m_login = new QProcess(this);
    m_login->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(m_login, &QProcess::finished, this, [this](int code) {
        const QByteArray output = m_login->readAllStandardOutput();
        m_login->deleteLater();
        m_login.clear();
        if (code == 0 && !output.isEmpty())
            finishSignIn(output);
        else
            setState(SignedOut);
    });
    connect(m_login, &QProcess::errorOccurred, this, [this, program](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        m_login->deleteLater();
        m_login.clear();
        setState(SignedOut, i18n("Cannot open the sign-in window (%1)", program));
    });
    setState(SigningIn);
    m_login->start(program, {});
}

void Service::cancelSignIn()
{
    if (m_login)
        m_login->terminate();
}

void Service::finishSignIn(const QByteArray &output)
{
    const QJsonObject json = QJsonDocument::fromJson(output).object();
    BrowserLogin login;
    login.sessionToken = json["sessionToken"_L1].toString();
    login.trustToken = json["trustToken"_L1].toString();
    login.country = json["country"_L1].toString();
    login.domain = json["domain"_L1].toString();
    for (const QJsonValue cookie : json["cookies"_L1].toArray())
        login.cookies.append(cookie.toString().toUtf8());

    setState(Connecting);
    m_pool.start([this, login] {
        const Result<void> result = m_session.signIn(login);
        QMetaObject::invokeMethod(this, [this, result] {
            if (!result) {
                m_session.signOut();
                setState(SignedOut, i18n("Apple did not accept the sign-in: %1", result.error().message));
                return;
            }
            connected(result);
            desktop::keepIndexerOut(mountPoint());
        });
    });
}

void Service::signOut()
{
    m_retryTimer.stop();
    m_saveTimer.stop();
    m_saveNeeded = false;
    m_transfers.forget();
    desktop::removePlace(mountPoint());
    m_storage = {};
    m_account.clear();
    m_signingOut = true;
    m_mountBusy = true;
    setState(SignedOut);
    m_pool.start([this] {
        m_mount.stop();
        m_session.signOut();
        if (const auto cleared = SecretStore::clear(); !cleared)
            qCWarning(lcService) << "Cannot remove the session from the keyring:" << cleared.error().message;
        m_library.open({});
        m_cache.clear();
        QMetaObject::invokeMethod(this, [this] {
            m_signingOut = false;
            m_mountBusy = false;
            Q_EMIT changed();
            if (std::exchange(m_signInWanted, false))
                signIn();
        });
    });
}

void Service::openAccount()
{
    const QString account = m_session.accountId();
    if (account.isEmpty() || account == m_account)
        return;
    if (!m_account.isEmpty()) {
        // Someone else has signed in where the first session had just ended.
        m_transfers.forget();
        m_mount.stop();
        m_cache.clear();
    }
    m_account = account;
    m_library.open(account);
}

void Service::saveSession()
{
    m_saveNeeded = false;
    if (!m_session.signedIn())
        return;
    if (const auto saved = SecretStore::save(m_session.save()); !saved)
        qCWarning(lcService) << "Cannot save the session in the keyring:" << saved.error().message;
}

// ── The rest ────────────────────────────────────────────────────────────

void Service::refreshStorage()
{
    const auto now = std::chrono::steady_clock::now();
    if (m_state != Online || (m_storageAt.time_since_epoch().count() && now - m_storageAt < 60s))
        return;
    m_storageAt = now;
    m_pool.start([this] {
        const auto storage = m_drive.storage();
        if (!storage) {
            qCInfo(lcService) << "Storage:" << storage.error().message;
            return;
        }
        QMetaObject::invokeMethod(this, [this, storage = *storage] {
            m_storage = storage;
            m_mount.setStorage(storage.used, storage.total);
            Q_EMIT changed();
        });
    });
}

QString Service::mountPoint() const
{
    return QDir::cleanPath(m_settings.value("mountPoint", QDir::home().filePath(u"iCloud"_s)).toString());
}

bool Service::mountEnabled() const
{
    return m_settings.value("mount", true).toBool();
}

void Service::setMountEnabled(bool enabled)
{
    m_settings.setValue("mount", enabled);
    updateMount();
    Q_EMIT changed();
}

void Service::updateMount()
{
    const bool wanted = mountEnabled() && (m_state == Online || m_state == Offline);
    if (m_mountBusy || wanted == m_mount.active())
        return;
    if (!wanted) {
        // Programs may be waiting there for an answer from the network.
        m_mountBusy = true;
        desktop::removePlace(mountPoint());
        m_pool.start([this] {
            m_mount.stop();
            QMetaObject::invokeMethod(this, [this] {
                m_mountBusy = false;
                Q_EMIT changed();
                updateMount(); // it may be wanted again by now
            });
        });
    } else if (const auto started = m_mount.start(mountPoint()); started) {
        desktop::addPlace(mountPoint());
    } else {
        qCWarning(lcService) << started.error().message;
        m_lastError = i18n("The folder %1 could not be set up: %2", mountPoint(), started.error().message);
    }
    Q_EMIT changed();
}

qint64 Service::cacheLimit() const
{
    return m_settings.value("cacheLimit", kDefaultCache).toLongLong();
}

void Service::setCacheLimit(qint64 bytes)
{
    m_settings.setValue("cacheLimit", bytes);
    m_cache.setLimit(bytes);
    Q_EMIT changed();
}

} // namespace icloud
