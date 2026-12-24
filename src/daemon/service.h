// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "desktop.h"
#include "mount.h"
#include "networkwatch.h"

#include <QDBusUnixFileDescriptor>
#include <QPointer>
#include <QProcess>
#include <QSettings>

namespace icloud {

// Puts the parts together and decides when each of them is on.
class Service : public QObject
{
    Q_OBJECT
public:
    enum State {
        Starting, // waiting for the keyring
        SignedOut,
        SigningIn,
        Connecting,
        Approval, // a trusted device has to agree
        Online,
        Offline,
    };

    Service();
    ~Service() override;
    void start();
    // Brings everything to an end. Nothing blocks for long after this.
    void stop();

    State state() const { return m_state; }
    QString stateName() const;
    Account account() const { return m_session.account(); }
    Storage storage() const { return m_storage; }
    QString lastError() const { return m_lastError; }
    QString mountPoint() const;
    bool mounted() const { return m_mount.active(); }

    Library &library() { return m_library; }
    Transfers &transfers() { return m_transfers; }

    void signIn();
    void cancelSignIn();
    void signOut();
    void refreshStorage();

    bool mountEnabled() const;
    void setMountEnabled(bool enabled);
    qint64 cacheLimit() const;
    void setCacheLimit(qint64 bytes);
    qint64 cacheUsed() const { return m_cache.usedBytes(); }
    void clearCache() { m_cache.clear(); }

Q_SIGNALS:
    void changed(); // state, account, storage or settings

private Q_SLOTS:
    void prepareForSleep(bool sleeping);

private:
    void setState(State state, const QString &error = {});
    // Finds out whether iCloud can be reached, and takes it from there.
    void probe();
    void probeSoon();
    void connected(const Result<void> &result);
    bool wayOut() const;
    void delaySleep();
    void finishSignIn(const QByteArray &output);
    void updateMount();
    void openAccount();
    void saveSession();
    void networkChanged();

    HttpClient m_http;
    NetworkWatch m_network;
    Session m_session;
    DriveApi m_drive;
    QSettings m_settings;
    ContentCache m_cache;
    Library m_library;
    Transfers m_transfers;
    Mount m_mount;
    ProgressJob m_progress;

    State m_state = Starting;
    QString m_lastError;
    QString m_account;
    bool m_saveNeeded = false;
    bool m_mountBusy = false; // on its way out, which may take a while
    bool m_signingOut = false;
    bool m_signInWanted = false;
    bool m_probing = false;
    bool m_probeAgain = false;
    int m_failures = 0; // in a row
    bool m_networkIsNew = false;
    bool m_asleep = false;
    std::atomic_bool m_missed = false; // see HttpClient::onMissed
    std::atomic_bool m_proxied = false;
    QDBusUnixFileDescriptor m_sleepDelay;
    std::mutex m_keyring;
    Storage m_storage;
    QTimer m_saveTimer;
    QTimer m_retryTimer;
    QTimer m_storageTimer;
    QPointer<QProcess> m_login;
    std::chrono::steady_clock::time_point m_probedAt;
    std::chrono::steady_clock::time_point m_complainedAt;
    std::chrono::steady_clock::time_point m_storageAt;
    // Blocking work that is neither a listing nor a transfer.
    QThreadPool m_pool;
};

} // namespace icloud
