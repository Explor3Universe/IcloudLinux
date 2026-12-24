// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMetaType>
#include <QString>

#include <expected>

namespace icloud {

enum class Errc {
    Network,   // no route, no DNS, connection dropped, timed out
    Cancelled,
    SignedOut, // no session, or Apple no longer accepts it
    NotFound,
    Exists,
    Quota,
    Changed, // on another device, while we were working with it
    Refused, // Apple understood the request and said no
    Server,  // 5xx, throttling
    Protocol, // the answer makes no sense to us
    Io,       // local disk
};

struct Error {
    Errc code;
    QString message = {};
    // Turned away before anything was done: repeating does no harm.
    bool rejected = false;
    // The answer got lost: what was asked for may have been done.
    bool unclear = false;
    // How long the server wants to be left alone, in seconds.
    int retryAfter = 0;

    // Worth trying again later without anyone changing anything.
    bool transient() const { return code == Errc::Network || code == Errc::Server; }
    int toErrno() const;
    // Stable name, used on D-Bus, where a hyphen is not allowed.
    QString name() const;
};

template<typename T>
using Result = std::expected<T, Error>;

inline std::unexpected<Error> fail(Errc code, QString message)
{
    return std::unexpected(Error{.code = code, .message = std::move(message)});
}

inline std::unexpected<Error> fail(Error error)
{
    return std::unexpected(std::move(error));
}

} // namespace icloud

Q_DECLARE_METATYPE(icloud::Error)
