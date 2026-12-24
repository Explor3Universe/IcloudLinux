// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cloud/multiplexer.h"

#include <QHostAddress>
#include <QObject>
#include <QSet>
#include <QTimer>

namespace icloud {

// Knows from the kernel's routing table which way the packets to iCloud take,
// whoever set it up: NetworkManager, a VPN, a script. Sleeps until something
// about it changes.
class NetworkWatch : public QObject
{
    Q_OBJECT
public:
    // Looks for the way to these addresses. No packet is ever sent there.
    explicit NetworkWatch(const QList<QHostAddress> &destinations);
    ~NetworkWatch() override;

    bool reachable() const { return !m_way.sources.isEmpty(); }
    // Whether a connection from this address of ours still leads out.
    StillGood judge() const;
    // Does not wait for the kernel to tell. Returns whether anything is new.
    bool look();

Q_SIGNALS:
    void changed();

private:
    struct Way {
        QSet<QByteArray> sources; // our addresses the kernel would pick
        QSet<QByteArray> usable; // all addresses of the same interfaces
        bool operator==(const Way &) const = default;
    };
    Way find() const;
    void drain();

    const QList<QHostAddress> m_destinations;
    Way m_way;
    int m_socket = -1;
    QTimer m_settle;
};

} // namespace icloud
