// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "result.h"

#include <QJsonObject>

namespace icloud {

// The session in the desktop's keyring (KWallet, GNOME Keyring), through the
// Secret Service. Blocks while the user unlocks it. Where there is no keyring,
// LINUXICLOUD_SESSION_FILE names a file to use in its place.
class SecretStore
{
public:
    static Result<QJsonObject> load(); // empty if there is none
    static Result<void> save(const QJsonObject &session);
    static Result<void> clear();
};

} // namespace icloud
