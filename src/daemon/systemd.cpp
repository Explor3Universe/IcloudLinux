// SPDX-License-Identifier: GPL-3.0-or-later
#include "systemd.h"

#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cstddef>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace icloud::systemd {

namespace {

void notify(const QByteArray &message)
{
    static const QByteArray path = qgetenv("NOTIFY_SOCKET");
    sockaddr_un address = {};
    if (path.size() < 2 || size_t(path.size()) >= sizeof address.sun_path)
        return;
    static const int socket = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    address.sun_family = AF_UNIX;
    std::ranges::copy(path, address.sun_path);
    if (path.startsWith('@'))
        address.sun_path[0] = '\0';
    ::sendto(socket, message.constData(), size_t(message.size()), MSG_NOSIGNAL,
             reinterpret_cast<const sockaddr *>(&address),
             socklen_t(offsetof(sockaddr_un, sun_path) + size_t(path.size())));
}

} // namespace

void setStatus(const QByteArray &text)
{
    notify("STATUS=" + text);
}

void startWatchdog(QObject *parent)
{
    const std::chrono::microseconds limit(qgetenv("WATCHDOG_USEC").toLongLong());
    if (limit.count() <= 0 || qgetenv("WATCHDOG_PID").toLongLong() != ::getpid())
        return;
    auto *timer = new QTimer(parent);
    timer->setTimerType(Qt::CoarseTimer);
    QObject::connect(timer, &QTimer::timeout, parent, [] { notify("WATCHDOG=1"); });
    timer->start(std::chrono::duration_cast<std::chrono::milliseconds>(limit / 3));
}

} // namespace icloud::systemd
