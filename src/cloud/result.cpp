// SPDX-License-Identifier: GPL-3.0-or-later
#include "result.h"

#include <cerrno>

namespace icloud {

int Error::toErrno() const
{
    switch (code) {
    case Errc::Network: return ENETUNREACH;
    case Errc::Cancelled: return EINTR;
    case Errc::SignedOut: return EACCES;
    case Errc::NotFound: return ENOENT;
    case Errc::Exists: return EEXIST;
    case Errc::Quota: return ENOSPC;
    case Errc::Changed: return ESTALE;
    case Errc::Refused: return EPERM;
    case Errc::Server:
    case Errc::Protocol:
    case Errc::Io: return EIO;
    }
    return EIO;
}

QString Error::name() const
{
    switch (code) {
    case Errc::Network: return QStringLiteral("network");
    case Errc::Cancelled: return QStringLiteral("cancelled");
    case Errc::SignedOut: return QStringLiteral("signed_out");
    case Errc::NotFound: return QStringLiteral("not_found");
    case Errc::Exists: return QStringLiteral("exists");
    case Errc::Quota: return QStringLiteral("quota");
    case Errc::Changed: return QStringLiteral("changed");
    case Errc::Refused: return QStringLiteral("refused");
    case Errc::Server: return QStringLiteral("server");
    case Errc::Protocol: return QStringLiteral("protocol");
    case Errc::Io: return QStringLiteral("io");
    }
    return QStringLiteral("protocol");
}

} // namespace icloud
