// SPDX-License-Identifier: GPL-3.0-or-later
#include "networkwatch.h"

#include <QLoggingCategory>
#include <QSocketNotifier>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace std::chrono_literals;

namespace icloud {

Q_LOGGING_CATEGORY(lcNetwork, "linuxicloud.network", QtInfoMsg)

namespace {

// Changes come in bursts: an address, a route, another route.
constexpr auto kSettle = 400ms;

constexpr quint32 bit(int group)
{
    return 1U << (group - 1);
}

QByteArray text(const sockaddr *address)
{
    char name[INET6_ADDRSTRLEN] = {};
    if (address->sa_family == AF_INET)
        ::inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in *>(address)->sin_addr, name, sizeof name);
    else if (address->sa_family == AF_INET6)
        ::inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6 *>(address)->sin6_addr, name, sizeof name);
    return name;
}

// Connecting a datagram socket sends nothing. It only makes the kernel choose
// the route, with everything that counts for it.
QByteArray sourceFor(const QHostAddress &destination)
{
    sockaddr_storage address = {};
    socklen_t size = 0;
    if (destination.protocol() == QAbstractSocket::IPv4Protocol) {
        auto *v4 = reinterpret_cast<sockaddr_in *>(&address);
        v4->sin_family = AF_INET;
        v4->sin_port = htons(443);
        v4->sin_addr.s_addr = htonl(destination.toIPv4Address());
        size = sizeof *v4;
    } else {
        auto *v6 = reinterpret_cast<sockaddr_in6 *>(&address);
        v6->sin6_family = AF_INET6;
        v6->sin6_port = htons(443);
        const Q_IPV6ADDR raw = destination.toIPv6Address();
        std::copy_n(raw.c, 16, v6->sin6_addr.s6_addr);
        size = sizeof *v6;
    }
    QByteArray source;
    const int probe = ::socket(address.ss_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (probe >= 0 && ::connect(probe, reinterpret_cast<const sockaddr *>(&address), size) == 0) {
        sockaddr_storage own = {};
        socklen_t length = sizeof own;
        if (::getsockname(probe, reinterpret_cast<sockaddr *>(&own), &length) == 0)
            source = text(reinterpret_cast<const sockaddr *>(&own));
    }
    if (probe >= 0)
        ::close(probe);
    return source;
}

} // namespace

NetworkWatch::NetworkWatch(const QList<QHostAddress> &destinations) : m_destinations(destinations)
{
    m_socket = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
    sockaddr_nl address = {};
    address.nl_family = AF_NETLINK;
    // Not the links themselves: every scan for wireless networks shows up there.
    address.nl_groups = bit(RTNLGRP_IPV4_IFADDR) | bit(RTNLGRP_IPV6_IFADDR) | bit(RTNLGRP_IPV4_ROUTE)
        | bit(RTNLGRP_IPV6_ROUTE) | bit(RTNLGRP_IPV4_RULE) | bit(RTNLGRP_IPV6_RULE);
    if (m_socket < 0 || ::bind(m_socket, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0) {
        qCWarning(lcNetwork) << "Cannot watch the network:" << qt_error_string();
    } else {
        auto *notifier = new QSocketNotifier(m_socket, QSocketNotifier::Read, this);
        connect(notifier, &QSocketNotifier::activated, this, &NetworkWatch::drain);
    }
    m_settle.setSingleShot(true);
    m_settle.setInterval(kSettle);
    connect(&m_settle, &QTimer::timeout, this, [this] {
        if (look())
            Q_EMIT changed();
    });
    m_way = find();
}

NetworkWatch::~NetworkWatch()
{
    if (m_socket >= 0)
        ::close(m_socket);
}

void NetworkWatch::drain()
{
    // What exactly has happened does not matter, also not if some of it was
    // lost: find() asks again.
    char buffer[8192];
    while (::recv(m_socket, buffer, sizeof buffer, 0) > 0 || errno == ENOBUFS || errno == EINTR)
        errno = 0;
    if (!m_settle.isActive())
        m_settle.start();
}

NetworkWatch::Way NetworkWatch::find() const
{
    Way way;
    for (const QHostAddress &destination : m_destinations) {
        if (const QByteArray source = sourceFor(destination); !source.isEmpty())
            way.sources.insert(source);
    }
    ifaddrs *all = nullptr;
    if (way.sources.isEmpty() || ::getifaddrs(&all) != 0)
        return way;
    QSet<QByteArray> interfaces;
    for (const ifaddrs *entry = all; entry; entry = entry->ifa_next) {
        if (entry->ifa_addr && way.sources.contains(text(entry->ifa_addr)))
            interfaces.insert(entry->ifa_name);
    }
    for (const ifaddrs *entry = all; entry; entry = entry->ifa_next) {
        if (entry->ifa_addr && interfaces.contains(entry->ifa_name)) {
            if (const QByteArray address = text(entry->ifa_addr); !address.isEmpty())
                way.usable.insert(address);
        }
    }
    ::freeifaddrs(all);
    return way;
}

bool NetworkWatch::look()
{
    const Way way = find();
    if (way == m_way)
        return false;
    // Spare addresses come and go without anyone noticing.
    const bool worthTelling = way.sources != m_way.sources || !way.usable.contains(m_way.usable);
    m_way = way;
    if (worthTelling)
        qCInfo(lcNetwork) << "The way to iCloud has changed," << (reachable() ? "there is one" : "there is none");
    return worthTelling;
}

StillGood NetworkWatch::judge() const
{
    return [usable = m_way.usable](const QByteArray &address) {
        // A connection to a proxy on this computer says nothing about the way
        // behind it.
        return usable.contains(address) || address == "127.0.0.1" || address == "::1";
    };
}

} // namespace icloud
