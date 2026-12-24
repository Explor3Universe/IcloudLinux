# LinuxIcloud

iCloud Drive for the Linux desktop: a folder, a window and a KDE Plasma widget.

![The window and the widget](docs/screenshots/overview.webp)

Files stay in iCloud and are fetched when you open them. Nothing is synchronised and nothing is copied to the
computer in advance.

- **A folder at `~/iCloud`** that every program can use. A film starts playing after the first megabytes, a saved
  document becomes a new version of the same document, and the Delete key moves things to iCloud's
  Recently Deleted, from where Dolphin and Nautilus can put them back.
- **A window** to browse, search, upload, download, rename and move files, restore deleted ones and see what fills the
  storage.
- **A widget** for the system tray with the latest files and what is being uploaded. Drop files on it, or right on its
  icon, to upload them.
- **Signing in on Apple's own page**, with two-factor codes and everything else Apple asks for. The program never sees
  the password. The session is kept in the desktop's keyring (KWallet, GNOME Keyring).
- **Uploads survive** a lost connection, a full storage and a crash. They go on when they can.
- English and Russian.

This is an independent project. It is not made or supported by Apple, and it talks to the same private interface that
icloud.com uses: Apple may change it at any time.

**Status:** 1.0.0 is not released yet. The automated tests pass against a fake iCloud, but signing in through the new
window with a two-factor code has not been tried on a real account so far.

## Install

Fedora 44, KDE Plasma 6. Building in a container needs nothing but Podman:

```bash
./build.sh --container
sudo dnf install ./out/linuxicloud-1.0.0-1.*.x86_64.rpm ./out/linuxicloud-plasmoid-1.0.0-1.*.noarch.rpm
```

Then open **iCloud Drive** from the application menu and sign in. The widget is in *System Tray Settings → Entries*, in
case it does not show up by itself. For the folder to be there right after login, turn on *Start when I log in* in the
settings.

On first sign-in the folder is added to the sidebar of file managers and excluded from KDE's file indexing (Baloo),
which would otherwise read, and so download, every file. If you back up your home directory, make sure the backup stays
on one filesystem (`restic --one-file-system`, `rsync -x`, `borg --one-file-system`).

## Good to know

- The date of a file already in iCloud cannot be changed, and owners and permissions do not exist there. Programs that
  try are told it worked.
- Lock files, swap files and unfinished downloads (`.~lock.*#`, `.*.swp`, `*.part` …) stay on the computer.
- With Advanced Data Protection, one of your devices has to allow access first, as for icloud.com.
- `LINUXICLOUD_SESSION_FILE=/path` keeps the session in a file (mode 600) where there is no keyring.
- `journalctl --user -u linuxicloud-daemon` shows what the service is doing;
  `QT_LOGGING_RULES="linuxicloud.*.debug=true"` adds every request.

## Development

How it works inside: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

```bash
cmake -B build -G Ninja && ninja -C build
ctest --test-dir build --output-on-failure   # against a fake iCloud, no account needed
```

`tests/fakeicloud.py --demo` is an iCloud Drive that lives in memory. Point the daemon at it with
`LINUXICLOUD_TEST_SERVER=http://127.0.0.1:PORT` to work on anything without touching a real account.

## License

GPL-3.0-or-later. The web protocol was worked out with the help of
[pyicloud](https://github.com/timlaing/pyicloud) and [rclone](https://github.com/rclone/rclone).
