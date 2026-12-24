// SPDX-License-Identifier: GPL-3.0-or-later
#include "service.h"

#include "cloud/secretstore.h"
#include "paths.h"
#include "systemd.h"

#include <KLocalizedString>

#include <QDBusConnection>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QNetworkInformation>
#include <QNetworkProxyFactory>
#include <QRandomGenerator>
#include <QStandardPaths>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace icloud {

Q_LOGGING_CATEGORY(lcService, "linuxicloud.service", QtInfoMsg)

namespace {

constexpr qint64 kDefaultCache = 2LL << 30;
// How soon to look again when iCloud cannot be reached. Anyone who asks for a
// file in the meantime gets a new attempt right away, see probeSoon().
constexpr auto kFirstRetry = 3s;
constexpr auto kLastRetry = 5min;
constexpr auto kProbeAtMostEvery = 3s;
// Asking for approval bothers someone each time.
constexpr auto kAskAgain = 15min;
// Less than logind grants by default.
constexpr auto kLastWords = 3s;

QString writable(QStandardPaths::StandardLocation location, const QString &name)
{
    return QStandardPaths::writableLocation(location) + u"/linuxicloud/"_s + name;
}

// Somewhere at Apple's. Only the way there matters, not whether anyone lives
// at that address.
QList<QHostAddress> destinations()
{
    if (const QString server = qEnvironmentVariable("LINUXICLOUD_TEST_SERVER"); !server.isEmpty())
        return {QHostAddress(QUrl(server).host())};
    return {QHostAddress(u"17.248.0.1"_s), QHostAddress(u"2620:149::1"_s)};
}

// As set up in the settings of the desktop.
QByteArray systemProxy(const QByteArray &server)
{
    const auto proxies =
        QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(QUrl(QString::fromUtf8(server))));
    if (proxies.isEmpty())
        return {};
    const QNetworkProxy &proxy = proxies.first();
    QUrl url;
    if (proxy.type() == QNetworkProxy::HttpProxy || proxy.type() == QNetworkProxy::HttpCachingProxy)
        url.setScheme(u"http"_s);
    else if (proxy.type() == QNetworkProxy::Socks5Proxy)
        url.setScheme(u"socks5h"_s);
    else
        return {};
    url.setHost(proxy.hostName());
    url.setPort(proxy.port());
    url.setUserName(proxy.user());
    url.setPassword(proxy.password());
    return url.toEncoded();
}

} // namespace

Service::Service()
    : m_network(destinations())
    , m_session(m_http)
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
            m_pool.start([this] {
                const Result<void> granted = m_session.awaitApproval();
                QMetaObject::invokeMethod(this, [this, granted] {
                    if (!granted)
                        return connected(granted);
                    setState(Connecting);
                    probe();
                });
            });
        });
    };
    m_http.proxyFor = [this](const QByteArray &server) {
        const QByteArray proxy = systemProxy(server);
        m_proxied = !proxy.isEmpty();
        return proxy;
    };
    m_http.onTrouble = [this] {
        QMetaObject::invokeMethod(this, [this] {
            if (m_state == Online)
                probeSoon();
        });
    };
    m_http.onMissed = [this] {
        if (!m_missed.exchange(true)) // one is enough, however many wait
            QMetaObject::invokeMethod(this, [this] {
                m_missed = false;
                probeSoon();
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

    m_pool.setMaxThreadCount(8); // they mostly wait
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(3s);
    connect(&m_saveTimer, &QTimer::timeout, this, &Service::saveSession);
    m_retryTimer.setSingleShot(true);
    connect(&m_retryTimer, &QTimer::timeout, this, &Service::probe);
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

    connect(&m_network, &NetworkWatch::changed, this, &Service::networkChanged);
    m_http.setOffline(!m_network.reachable());
    // The routing table knows nothing of login pages in hotels.
    if (QNetworkInformation::loadBackendByFeatures(QNetworkInformation::Feature::CaptivePortal)) {
        connect(QNetworkInformation::instance(), &QNetworkInformation::isBehindCaptivePortalChanged, this,
                [this](bool behind) {
                    if (!behind)
                        networkChanged();
                });
    }
    QDBusConnection::systemBus().connect(u"org.freedesktop.login1"_s, u"/org/freedesktop/login1"_s,
                                         u"org.freedesktop.login1.Manager"_s, u"PrepareForSleep"_s, this,
                                         SLOT(prepareForSleep(bool)));
    delaySleep();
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
    if (std::exchange(m_saveNeeded, false))
        saveSession();
    m_pool.waitForDone();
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
    systemd::setStatus((stateName() + (error.isEmpty() ? QString() : u": "_s + error)).toUtf8());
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
            else if (m_session.restore(*saved)) {
                setState(Connecting);
                probe();
            } else {
                setState(SignedOut);
            }
        });
    });
}

// ── The connection ──────────────────────────────────────────────────────

bool Service::wayOut() const
{
    return m_network.reachable() || m_proxied;
}

void Service::probe()
{
    if (!m_session.signedIn() || m_asleep)
        return;
    m_retryTimer.stop();
    if (m_probing) {
        m_probeAgain = true;
        return;
    }
    m_probing = true;
    m_probedAt = std::chrono::steady_clock::now();
    m_pool.start([this] {
        const Result<void> result = m_session.check();
        QMetaObject::invokeMethod(this, [this, result] {
            m_probing = false;
            // Things have changed since this one was sent.
            if (std::exchange(m_probeAgain, false) && !result)
                probe();
            else
                connected(result);
        });
    });
}

// Many may ask at once, and again and again.
void Service::probeSoon()
{
    if (m_probing || !wayOut() || (m_state != Online && m_state != Offline))
        return;
    const auto due = m_probedAt + kProbeAtMostEvery - std::chrono::steady_clock::now();
    if (due <= 0s)
        probe();
    else if (!m_retryTimer.isActive() || m_retryTimer.remainingTimeAsDuration() > due)
        m_retryTimer.start(std::chrono::ceil<std::chrono::milliseconds>(due));
}

void Service::connected(const Result<void> &result)
{
    if (!m_session.signedIn() || (!result && result.error().code == Errc::SignedOut))
        return; // onSignedOut() has seen to it
    if (!result && m_session.approving())
        return; // awaitApproval() will tell
    const bool wasOnline = m_state == Online;
    if (!result) {
        const Error &error = result.error();
        qCInfo(lcService) << "Cannot reach iCloud:" << error.message;
        if (error.code == Errc::Network)
            m_http.setOffline(true);
        // The session is one thing, the files another: they may still work.
        if (error.code == Errc::Network || !wasOnline)
            setState(Offline, error.code == Errc::Refused ? i18n("None of your devices has allowed the access")
                                                          : i18n("No connection to iCloud"));
        if (wayOut()) {
            const auto delay = std::min<std::chrono::milliseconds>(kFirstRetry * (1 << std::min(m_failures++, 7)), kLastRetry);
            // Not together with everybody else after an outage.
            const auto spread = std::chrono::milliseconds(QRandomGenerator::global()->bounded(int(delay.count() / 4)));
            m_retryTimer.start(error.code == Errc::Refused ? kAskAgain : delay + spread);
        }
    } else {
        m_failures = 0;
        m_http.setOffline(false);
        setState(Online);
    }
    openAccount();
    updateMount();
    if (result && (std::exchange(m_networkIsNew, false) || !wasOnline)) {
        m_library.sendTrashSoon();
        m_transfers.resume();
        m_storageAt = {};
        refreshStorage();
    }
}

void Service::networkChanged()
{
    m_http.renewConnections(m_network.judge());
    if (!wayOut()) {
        m_http.setOffline(true);
        m_retryTimer.stop();
        if (m_state == Online || m_state == Connecting)
            setState(Offline, i18n("No network"));
        return;
    }
    m_networkIsNew = true;
    m_failures = 0;
    m_http.excuseOffline(); // it is about to be fine again
    if (m_state == Online || m_state == Offline || m_state == Connecting)
        probe();
}

// Asks logind for a moment before the computer goes to sleep. A change whose
// answer never arrives costs far more than that later.
void Service::delaySleep()
{
    QDBusMessage call = QDBusMessage::createMethodCall(u"org.freedesktop.login1"_s, u"/org/freedesktop/login1"_s,
                                                       u"org.freedesktop.login1.Manager"_s, u"Inhibit"_s);
    call << u"sleep"_s << u"iCloud Drive"_s << i18n("Telling iCloud about the latest changes") << u"delay"_s;
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::systemBus().asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher] {
        watcher->deleteLater();
        const QDBusPendingReply<QDBusUnixFileDescriptor> reply = *watcher;
        if (reply.isValid() && !m_asleep)
            m_sleepDelay = reply.value();
    });
}

void Service::prepareForSleep(bool sleeping)
{
    if (sleeping == m_asleep)
        return;
    m_asleep = sleeping;
    if (sleeping) {
        // The computer waits until the last copy of this is gone.
        const QDBusUnixFileDescriptor delay = std::exchange(m_sleepDelay, {});
        m_retryTimer.stop();
        if (m_state != Online)
            return;
        m_pool.start([this, delay] {
            m_library.finishTrashing();
            QMetaObject::invokeMethod(this, [this, delay] {
                if (!m_asleep)
                    return; // it took too long
                m_http.setOffline(true);
                m_pool.start([this, delay] { m_http.drain(kLastWords); });
            });
        });
        return;
    }
    qCInfo(lcService) << "Awake again";
    delaySleep();
    m_network.look();
    networkChanged();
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
        std::unique_lock keyring(m_keyring);
        if (const auto cleared = SecretStore::clear(); !cleared)
            qCWarning(lcService) << "Cannot remove the session from the keyring:" << cleared.error().message;
        keyring.unlock();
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

// The keyring may be locked and wait for its password.
void Service::saveSession()
{
    m_saveNeeded = false;
    m_pool.start([this] {
        std::lock_guard keyring(m_keyring);
        if (!m_session.signedIn())
            return; // or what signing out has removed would come back
        if (const auto saved = SecretStore::save(m_session.save()); !saved)
            qCWarning(lcService) << "Cannot save the session in the keyring:" << saved.error().message;
    });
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
