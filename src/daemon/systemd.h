// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QByteArray>

class QObject;

// The part of a service manager's protocol a daemon needs. Without one, all of
// this does nothing.
namespace icloud::systemd {

// Shown by "systemctl --user status".
void setStatus(const QByteArray &text);
// Lets the service manager know that the event loop is alive, as often as it
// wants to hear that. If it stops hearing it, it starts the daemon anew.
void startWatchdog(QObject *parent);

} // namespace icloud::systemd
