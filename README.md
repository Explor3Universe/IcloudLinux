# LinuxIcloud

Native iCloud Drive integration for Linux. Mounts your iCloud Drive at `~/iCloud/`
via FUSE3 and adds a KDE Plasma 6 system tray widget for management.

> Status: working alpha. Tested on Fedora 43 / KDE Plasma 6.

## Features

- **FUSE3 mount** at `~/iCloud/` — read, write, create, delete, rename via any file
  manager (Dolphin, Nautilus) or command line. Files are uploaded to iCloud
  automatically.
- **Real iCloud Drive trash** — local `rm` moves files to iCloud Trash; restore or
  permanently purge them from the plasmoid.
- **KDE Plasma 6 plasmoid** — premium UI showing storage usage from Apple's
  servers (covers Drive + Photos + Backups + Mail), sync status, paired Apple
  devices with real device photos, last refresh time, login + 2FA flow.
- **2FA login + persistent session** — log in once via the widget; cookies are
  saved so subsequent daemon starts authenticate silently.
- **Server-reported quota** — `df ~/iCloud` returns the real Apple plan size,
  not a fabricated value.
- **Russian + English localization** based on system locale.
- **Smart upload pipeline** — exponential backoff on failures, lost-update
  protection (concurrent edits during upload aren't lost), pure-rename
  detection (uses iCloud rename API instead of re-uploading), automatic orphan
  cleanup, refresh watchdog.

## Architecture

Three cooperating processes:

```
+--------------------+      gdbus call      +-----------------------+
| KDE Plasma 6       |--------------------->|                       |
| plasmoid (QML)     |    me.linuxicloud    |                       |
+--------------------+    D-Bus interface   |                       |
                                            |  linuxicloud-daemon   |
+--------------------+      libfuse3        |  C++ / Qt6            |
| ~/iCloud (FUSE)    |<---------------------|                       |
| read / write       |    worker thread     |  - Drive sync engine  |
+--------------------+                      |  - SQLite metadata    |
                                            |  - FUSE mount         |
                                            |  - D-Bus adapter      |
                                            +-----------+-----------+
                                                        |
                                          NDJSON over stdin/stdout
                                                        |
                                            +-----------v-----------+
                                            |  icloud_helper.py     |
                                            |  Python subprocess    |
                                            |  wraps `pyicloud`     |
                                            +-----------+-----------+
                                                        |
                                                        v  HTTPS
                                              Apple iCloud Drive API
```

The C++ daemon owns the FUSE mount, the SQLite metadata cache, the upload /
refresh tick loop, and the D-Bus interface. The Python helper exists because
Apple's iCloud Drive API uses SRP-6a authentication and a constantly-changing
private endpoint surface — `pyicloud` already handles all of that, so wrapping
it as a subprocess is far less work than reimplementing in C++.

## Project layout

```
src/
├── daemon/main.cpp                 # entry point
├── service/linuxicloudservice.{h,cpp}    # orchestrator
├── config/{config,paths}.{h,cpp,in}      # JSON config + install paths
├── fuse/fusemount.{h,cpp}                # libfuse3 wrapper
├── models/{drivenode.h, syncstate.{h,cpp}}  # SQLite WAL state
├── sync/{syncengine,pythonbridge}.{h,cpp}   # upload/refresh + NDJSON bridge
└── dbus/linuxiclouddbusadaptor.h          # me.linuxicloud.Manager

python/icloud_helper.py             # NDJSON ↔ pyicloud
plasmoid/contents/ui/               # KDE Plasma 6 widget (QML)
data/                               # systemd unit + D-Bus service files
docs/                               # design notes + follow-ups
DOCS.md                             # full technical reference (~6500 lines)
```

## Building (Fedora 43)

```bash
sudo dnf install cmake gcc-c++ qt6-qtbase-devel fuse3-devel sqlite-devel \
                 pkgconfig systemd-rpm-macros python3-pyicloud
./build.sh --skip-deps
sudo dnf install out/linuxicloud-*.rpm
```

After install:

```bash
systemctl --user start linuxicloud-daemon
```

Then add the **iCloud Drive** plasmoid to your panel and log in via the widget.

## Status

Working features:
- FUSE upload / download / delete / rename / trash
- 2FA login + cookie persistence
- Recursive metadata refresh (depth 3)
- Server-reported storage from Apple
- Paired Apple devices with photos
- Per-path exponential backoff
- Pure-rename detection via iCloud rename API
- Lost-update protection
- Automatic orphan cleanup

Not yet implemented (deferred — see `docs/architecture-followups.md`):
- Hide My Email manager
- Find My iPhone
- Photos viewer
- Reminders / Notes / Calendar

## License

Personal project, no formal license yet.

## Acknowledgements

Built on top of [pyicloud](https://github.com/picklepete/pyicloud).
Sister projects with the same C++ daemon + plasmoid pattern: LinuxPods (AirPods),
LinuxIphone (iPhone status).
