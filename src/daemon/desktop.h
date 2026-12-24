// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "transfers.h"

#include <QDBusObjectPath>

namespace icloud {

inline const QString kAppId = QStringLiteral("io.github.Explor3Universe.LinuxIcloud");

// Transfers in Plasma's own list of running jobs, next to those of Dolphin,
// with a button to cancel. Short ones never get there.
class ProgressJob : public QObject
{
    Q_OBJECT
public:
    explicit ProgressJob(Transfers &transfers);

private Q_SLOTS:
    void cancelRequested();

private:
    void changed(const Transfer &transfer);
    void removed(quint64 id);
    void request();
    void update();
    void finish();

    Transfers &m_transfers;
    QHash<quint64, Transfer> m_batch; // since the last time nothing was running
    QTimer m_delay;
    QTimer m_refresh;
    QString m_view;
    bool m_requested = false;
};

namespace desktop {

void notify(const QString &title, const QString &text, const QString &icon);
// Folder views refresh when told so; a network folder does not tell the kernel.
void filesChanged(const QString &directory);
// The entry in the sidebar of file managers and file dialogs.
void addPlace(const QString &path);
void removePlace(const QString &path);
// Reading every file to index it would download the whole drive.
void keepIndexerOut(const QString &path);

} // namespace desktop
} // namespace icloud
