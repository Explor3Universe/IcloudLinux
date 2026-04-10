# LinuxIcloud — Complete Project Documentation

> **Comprehensive technical documentation for AI agents and developers**
>
> This document is the single source of truth for understanding, building, debugging,
> and extending the LinuxIcloud project. It is designed to be self-contained — a new
> AI agent or developer should be able to fully understand the codebase from this
> document alone, without reading the source code first.
>
> Total: ~6000 lines across 5 sections, written by 5 specialized AI agents that
> manually reviewed every line of code in their assigned area.

## Project at a glance

**LinuxIcloud** is a native Linux iCloud Drive integration with a KDE Plasma 6
system tray widget. It mounts iCloud Drive via FUSE3 at `~/iCloud/` and provides
a polished plasmoid for management. Architecture:

- **C++ daemon** (Qt6 + CMake + RPM) — owns the FUSE mount, SQLite state,
  background sync engine, and D-Bus interface
- **Python helper subprocess** — wraps the `pyicloud` library for Apple's private
  iCloud API; communicates with the daemon via NDJSON over stdin/stdout
- **KDE Plasma 6 plasmoid** — system tray widget written in QML; communicates with
  the daemon over D-Bus using `gdbus call` invoked through `org.kde.plasma.plasma5support`

Sister projects on the same desktop with the same architecture pattern:
- **LinuxPods** — AirPods integration
- **LinuxIphone** — iPhone integration

## Table of contents

1. [**Part 1: Architecture & C++ Daemon Core**](#part-1-architecture--c-daemon-core)
   — High-level architecture, threading model, FUSE mount implementation,
   service initialization, config loader, two-mode daemon design.

2. [**Part 2: Sync Engine, SQLite State, D-Bus Interface**](#part-2-sync-engine-sqlite-state-d-bus-interface)
   — `DriveNode` data model, complete SQLite schema, `SyncState` API,
   `SyncEngine` orchestration, all D-Bus properties/methods/signals,
   authentication subprocess flow.

3. [**Part 3: Python Helper, NDJSON Protocol, pyicloud Integration**](#part-3-python-helper-ndjson-protocol-pyicloud-integration)
   — Why a Python bridge, full NDJSON wire protocol, every method handler,
   error categories, dual subprocess topology, cookie persistence, worked examples.

4. [**Part 4: KDE Plasma 6 Plasmoid Widget (QML)**](#part-4-kde-plasma-6-plasmoid-widget-qml)
   — Plasmoid metadata, `DbusBackend` D-Bus client, compact and full
   representations, auth flow state machine, all inline components,
   storage ring, theme safety, animation patterns.

5. [**Part 5: Build, Packaging, Deployment & Operations**](#part-5-build-packaging-deployment--operations)
   — CMake build, RPM spec, `build.sh` walkthrough, two-package split,
   systemd integration, installation paths, debugging recipes, common issues.

## File index

| Component | Files |
|---|---|
| Build | `CMakeLists.txt`, `src/CMakeLists.txt`, `linuxicloud.spec`, `build.sh` |
| Daemon entry | `src/daemon/main.cpp` |
| Service | `src/service/linuxicloudservice.{h,cpp}` |
| Config | `src/config/config.{h,cpp}` |
| FUSE | `src/fuse/fusemount.{h,cpp}` |
| Models | `src/models/drivenode.h`, `src/models/syncstate.{h,cpp}` |
| Sync engine | `src/sync/syncengine.{h,cpp}`, `src/sync/pythonbridge.{h,cpp}` |
| D-Bus | `src/dbus/linuxiclouddbusadaptor.h` |
| Python helper | `python/icloud_helper.py` |
| Plasmoid | `plasmoid/metadata.json`, `plasmoid/contents/ui/*.qml` |
| systemd / D-Bus services | `data/linuxicloud-daemon.service`, `data/me.linuxicloud.service`, `data/90-linuxicloud.preset` |

## Quick reference

```bash
# Build & install RPMs
cd ~/Рабочий\ стол/LinuxIcloud
./build.sh --skip-deps
sudo dnf install out/linuxicloud-*.rpm

# Service control
systemctl --user start linuxicloud-daemon
systemctl --user status linuxicloud-daemon
journalctl --user -u linuxicloud-daemon -f

# D-Bus introspection
gdbus introspect --session -d me.linuxicloud -o /me/linuxicloud
gdbus call --session -d me.linuxicloud -o /me/linuxicloud \
    -m org.freedesktop.DBus.Properties.GetAll me.linuxicloud.Manager

# State inspection
sqlite3 ~/.cache/icloud-linux/state.sqlite3 \
    "SELECT path, type, hydrated, dirty, tombstone FROM entries"

# Plasmoid restart
kquitapp6 plasmashell && kstart plasmashell
```

---



---

# LinuxIcloud — Architecture & C++ Daemon Core (Part 1)

This document describes the high-level architecture of **LinuxIcloud**, a native
Linux integration of Apple's iCloud Drive that exposes the remote drive as a
local filesystem at `~/iCloud/` and adds a KDE Plasma 6 widget for management.
This part focuses on the architecture overview and the internals of the C++
daemon. Sync engine, Python bridge, D-Bus interface, Plasma widget, and
packaging are covered in later parts.

The project is the iCloud sibling of two other tools on the same desktop:
`LinuxPods` (AirPods) and `LinuxIphone` (iPhone). All three follow the same
"C++ Qt daemon + Python helper subprocess + Plasma 6 plasmoid" pattern.

---

## 1. High-level architecture

LinuxIcloud is split into three cooperating processes plus a kernel FUSE
mount. The C++ daemon is the orchestrator — it owns the FUSE mount, the SQLite
state database, the sync engine, and the D-Bus interface. A Python helper is
spawned as a child process and speaks NDJSON over its stdin/stdout to reach
Apple via the `pyicloud` library. The Plasma 6 plasmoid is a QML-only widget
that talks to the daemon exclusively through D-Bus (via `gdbus call` from
within QML).

```
+---------------------------------------------------------------------+
|                          User session                              |
|                                                                     |
|   +-----------------+   gdbus call    +---------------------+       |
|   |   Plasma 6      | --------------->|                     |       |
|   |   plasmoid      |   D-Bus         |                     |       |
|   |   (QML)         |<----------------|                     |       |
|   +-----------------+   signals       |                     |       |
|                                       |  linuxicloud-daemon |       |
|   +-----------------+                 |  (C++ / Qt6)        |       |
|   | Apps / Dolphin  |                 |                     |       |
|   |   read/write    |                 |  - LinuxICloud      |       |
|   |    ~/iCloud/    |                 |    Service          |       |
|   +---------+-------+                 |  - SyncState (SQL)  |       |
|             |                         |  - SyncEngine       |       |
|             v                         |  - FuseMount        |       |
|   +---------+-------+   libfuse3      |  - DBusAdaptor      |       |
|   |  Kernel FUSE    |<----loop -------|                     |       |
|   |  (fuse3 module) |   (worker thr)  |                     |       |
|   +-----------------+                 +----------+----------+       |
|                                                  |                  |
|                           NDJSON over stdin/stdout (PythonBridge)   |
|                                                  |                  |
|                                       +----------v----------+       |
|                                       |   icloud_helper.py  |       |
|                                       |   (child process)   |       |
|                                       |   wraps pyicloud    |       |
|                                       +----------+----------+       |
|                                                  |                  |
+--------------------------------------------------|------------------+
                                                   | HTTPS
                                                   v
                                         Apple iCloud Drive API
```

Key notes on this layout:

- The daemon and helper run inside the **user session** — there is no system
  service. Credentials never touch root-owned state.
- The FUSE mount lives in the **kernel**, but its callbacks run inside the
  daemon process (libfuse3 calls into `linuxicloud-daemon` over the
  `/dev/fuse` descriptor).
- The plasmoid is pure QML; it has no C++ plugin, so it can only reach the
  daemon via D-Bus. The daemon therefore publishes a single, flat D-Bus
  interface at `me.linuxicloud` on the session bus (object path
  `/me/linuxicloud`).
- The daemon ships in the `linuxicloud` RPM; the plasmoid ships separately in
  `linuxicloud-plasmoid`.

---

## 2. Threading model

The daemon uses three distinct execution contexts. Keeping them separated is
critical for correctness.

### 2.1 Qt main thread

- Runs the `QCoreApplication` event loop started in
  `daemon/main.cpp:95` (`return app.exec();`).
- Owns every `QObject` that is created with the service as its parent:
  `SyncState`, `PythonBridge`, `SyncEngine`, `FuseMount`. See
  `linuxicloudservice.cpp:33-48`.
- Dispatches D-Bus method calls (incoming method invocations from the plasmoid
  are delivered as Qt events on this thread).
- Runs the `SyncEngine`'s periodic refresh/upload `QTimer` ticks.
- Reads the Python helper's NDJSON stdout via a `QProcess::readyRead*` signal,
  so all Python-bridge replies also land here.

### 2.2 FUSE worker thread

- A single dedicated `QThread` created in `fusemount.cpp:118-125`:

  ```cpp
  m_fuseThread = QThread::create([this]() {
      fuse_loop(m_fuse);
      m_mounted = false;
      QMetaObject::invokeMethod(this, [this]() { emit unmounted(); },
                                Qt::QueuedConnection);
  });
  m_fuseThread->setObjectName(QStringLiteral("FuseLoop"));
  m_fuseThread->start();
  ```

- Its only job is to run `fuse_loop(m_fuse)`. All FUSE callbacks
  (`op_getattr`, `op_read`, `op_write`, etc.) execute on this thread.
- When `fuse_loop` returns (after `fuse_exit` is called from the main thread
  during shutdown), the lambda marks the mount as down and re-enters the main
  thread via `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` to emit
  `unmounted()`. This bounce is what makes the `unmounted` signal safe to
  connect to any main-thread slot.
- **Thread-safety implication:** `SyncState` (SQLite-backed) and `SyncEngine`
  are reached from the FUSE thread on every read/write. They must be written
  so that their public entry points are safe to call from any thread. This is
  why the FUSE code only touches `m_state->getEntry()`, `listChildren()`,
  `markDirty()`, `upsertEntry()`, `markTombstone()`, `renameTree()`, and the
  single `m_engine->requestHydration()` hook — all of which are the documented
  thread-safe façade.

### 2.3 Python bridge subprocess

- `icloud_helper.py` runs as a separate OS process, spawned by `PythonBridge`
  via `QProcess`. It is **not** a Qt thread; it is a fully independent process
  with its own Python GIL.
- Communication is a line-delimited NDJSON protocol over stdin/stdout.
- Because Qt wraps `QProcess` in its signal-based I/O, replies from Python
  arrive as `readyReadStandardOutput` signals on the Qt **main** thread — the
  bridge has no threading concerns from the daemon's side.

### 2.4 Signal handling

`main.cpp:15-22` installs a `std::signal` handler for `SIGTERM` and `SIGINT`
that calls `g_service->shutdown()` and then `QCoreApplication::quit()`. This
runs in signal context, so the handler is deliberately minimal — it only
touches the already-allocated service pointer stored in the global
`g_service`, and then lets Qt's event loop unwind. An additional
`aboutToQuit` lambda on `main.cpp:91-93` guarantees that shutdown also runs
when Qt tears the loop down from inside.

---

## 3. Daemon startup sequence

The entire startup flow lives in `daemon/main.cpp`. Reading it top-to-bottom:

1. **QCoreApplication creation** (`main.cpp:26-28`) — names the application
   `linuxicloud-daemon`, version `0.1.0`. No GUI dependency.
2. **Command-line parsing** (`main.cpp:30-47`) — `QCommandLineParser`
   with two options:
   - `-c, --config <path>` — defaults to
     `~/.config/icloud-linux/config.json`
   - `-d, --debug` — enables debug logging (flag is currently parsed but not
     yet wired into log filtering; left here for forward compatibility).
3. **Config load** (`main.cpp:50`) — `Config::load(path)` in
   `config/config.cpp:21-56` reads the JSON file if it exists and merges it
   onto `Config::defaults()`. If the file is missing or malformed, defaults
   are returned — this is what allows the very first run of the daemon (before
   the user has entered credentials in the plasmoid) to succeed.
4. **Service construction** (`main.cpp:53-54`) — `LinuxICloudService` is
   instantiated with the `QCoreApplication` as its parent, and its address is
   stored in the `g_service` global so the signal handler can reach it.
   Construction is **empty** — the constructor just initializes member
   pointers to `nullptr` (`linuxicloudservice.cpp:12-15`). Nothing is started
   yet.
5. **D-Bus service registration** (`main.cpp:57-61`) — the session bus name
   `me.linuxicloud` is claimed **before** the service is initialized. This is
   deliberate: the plasmoid must be able to reach the daemon even in standby
   mode (no credentials yet), so the bus name has to be live regardless of
   whether the rest of the stack is up.
6. **Conditional service initialization** (`main.cpp:67-73`):
   - If both `username` and `password` are non-empty, call
     `service->initialize(config)`. If that fails, the daemon logs a warning
     and falls back to standby mode instead of exiting.
   - Otherwise, log `"No credentials configured — running in standby mode
     (setup via plasmoid)"` and skip initialization entirely.
7. **D-Bus adaptor creation** (`main.cpp:78-82`) — the
   `LinuxICloudDBusAdaptor` is built **after** `initialize()` so it receives
   the now-live `state()`, `engine()`, `fuse()` pointers. In standby mode
   these pointers are `nullptr`; the adaptor is designed to detect that and
   return safe "standby" placeholder values from its getters.
8. **Object registration** (`main.cpp:83`) —
   `bus.registerObject("/me/linuxicloud", service)` exposes the adaptor at the
   object path. The plasmoid can now `gdbus call --session --dest
   me.linuxicloud --object-path /me/linuxicloud` any exported method.
9. **Signal wiring** (`main.cpp:88-93`) — `SIGTERM`/`SIGINT` handler is
   installed, plus an `aboutToQuit` lambda that guarantees `shutdown()` runs
   even if Qt is quit via some other path.
10. **Event loop** (`main.cpp:95`) — `app.exec()` enters the main loop and
    never returns until quit.

### 3.1 `LinuxICloudService::initialize()` detail

Defined in `linuxicloudservice.cpp:22-57`. In order:

1. **Store config** into `m_config`.
2. **Ensure directories exist** — `cacheDir`, `cookieDir`, `mountPoint`
   are all `mkpath`'d.
3. **Create `SyncState`** — opens (or creates) `state.sqlite3` inside
   `cacheDir`. Parent is `this`, so Qt owns its lifetime.
4. **Create and start `PythonBridge`** — passed the helper path, username,
   password, and cookie directory. `start()` spawns `icloud_helper.py` as a
   child process.
5. **Create and start `SyncEngine`** — wired to the state and bridge.
   `setWarmupMode()` selects warmup behaviour (background/eager/off). Then
   `start(uploadIntervalMs, refreshIntervalMs)` arms two `QTimer`s on the
   main thread.
6. **Create `FuseMount`** — constructed with mount point, cache dir, state
   pointer, and engine pointer. Then `m_fuse->mount()` is called. If it
   returns false, `initialize()` logs critical and returns false (the daemon
   then downgrades to standby mode instead of exiting).
7. **Emit `initialized()`** signal.

### 3.2 `LinuxICloudService::shutdown()`

Defined in `linuxicloudservice.cpp:59-74`. Tears things down in the reverse
order of creation:

1. `m_fuse->unmount()` — calls `fuse_exit`, joins the worker thread (up to
   5s), then `fuse_unmount` + `fuse_destroy`.
2. `m_engine->stop()` — stops refresh/upload timers.
3. `m_bridge->stop()` — terminates the Python subprocess cleanly.

The destructor also calls `shutdown()` (`linuxicloudservice.cpp:17-20`) so
that going out of scope always clears the kernel mount.

---

## 4. Two-mode daemon: initialized vs. standby

LinuxIcloud is unusual in that it is designed to be **running all the time**,
even before the user has configured their Apple ID. This is what makes it
possible to drive the whole setup flow from the Plasma widget. The daemon
has two distinct operating modes:

### 4.1 Standby mode

Triggered when either the config file is missing entirely, or its `username`
and `password` keys are empty (`main.cpp:67`). In this mode:

- `LinuxICloudService::initialize()` is **never called**.
- `m_state`, `m_bridge`, `m_engine`, `m_fuse` all remain `nullptr`.
- No FUSE mount is created; `~/iCloud` is either empty or absent.
- No Python helper process is spawned, so no network traffic.
- The D-Bus service is still registered, and the adaptor is still attached.
  The adaptor's constructor is explicitly tolerant of null pointers — it is
  passed `service->state()`, `service->engine()`, `service->fuse()` without
  checking (`main.cpp:78-82`), and its getters fall back to safe placeholder
  responses.
- The plasmoid can therefore still call `AuthStart` and `SaveConfig` to bring
  the daemon up to full mode later.

### 4.2 Fully-initialized mode

Triggered when credentials are present at startup (or after the plasmoid
writes them via D-Bus and the daemon re-reads config). In this mode, every
pointer on the service is live, the FUSE mount is active, and the sync
engine's timers are running.

The transition from standby to initialized normally goes through the D-Bus
`SaveConfig` + `Restart` path — see the D-Bus part of the documentation.

---

## 5. Inode-less, path-based FUSE design

LinuxIcloud uses libfuse3's **high-level API** (declaring
`FUSE_USE_VERSION=35` in `src/CMakeLists.txt:35` and the same define in
`fusemount.h:9`). The high-level API works in terms of **path strings** — each
callback receives a `const char *path` and must resolve it to an entry each
time.

In `op_init` the configuration explicitly disables inode use
(`fusemount.cpp:154-162`):

```cpp
void *FuseMount::op_init(struct fuse_conn_info *conn, struct fuse_config *cfg)
{
    Q_UNUSED(conn);
    cfg->use_ino = 0;
    cfg->entry_timeout = 1.0;
    cfg->attr_timeout = 1.0;
    cfg->negative_timeout = 1.0;
    return s_instance;
}
```

Why path-based and not the low-level inode API?

1. **iCloud Drive is naturally path-addressed.** The upstream API (pyicloud)
   operates on paths like `/Documents/foo.txt`. Maintaining a bidirectional
   inode↔path map would be pure overhead.
2. **SQLite state is keyed on path.** `SyncState` stores `DriveNode`s indexed
   by their virtual path string. Switching to inodes would require a whole
   second index and cache-invalidation dance.
3. **Rename = subtree rewrite.** Because we're path-addressed, `op_rename`
   collapses to a single `::rename()` of the mirror plus one
   `m_state->renameTree(from, to)` call that rewrites every descendant
   row in a single SQL transaction (`fusemount.cpp:408-446`).
4. **Simpler debugging.** Every FUSE log line carries a human-readable path,
   which makes post-mortem analysis of a misbehaving write trivial.
5. **No inode recycling headaches.** Since `use_ino = 0`, the kernel
   synthesizes inode numbers itself; the daemon never has to allocate, track,
   or reuse them.

The 1-second `entry_timeout`, `attr_timeout`, and `negative_timeout` are a
compromise: short enough that remote changes (from a refresh) become visible
within a second or two, long enough that a `ls -l` of a big directory doesn't
round-trip through FUSE once per entry.

### 5.1 Singleton callback dispatch

FUSE's C API expects plain-C callbacks — function pointers with no `this`
argument. The daemon solves this with a `static FuseMount *s_instance`
pointer (`fusemount.h:64`, initialized in `fusemount.cpp:22` and assigned in
the constructor at `fusemount.cpp:32`). Every static `op_*` function checks
`if (!s_instance) return -EIO;` and then dereferences
`s_instance->m_state` / `s_instance->m_cacheDir` / etc.

This assumes exactly one `FuseMount` instance exists per process, which is
true by construction — `LinuxICloudService` only ever creates one.
`~FuseMount()` clears `s_instance` if it still points at the dying object
(`fusemount.cpp:59-64`) to make double-destruction safe.

---

## 6. Local cache structure — the "mirror"

The daemon keeps a **local mirror** of every file the user touches at
`~/.cache/icloud-linux/mirror/`. This directory is the source of truth for
read/write inside the FUSE mount. It's built in the `FuseMount` constructor:

```cpp
FuseMount::FuseMount(..., const QString &cacheDir, ...)
    : ...
    , m_cacheDir(cacheDir + QStringLiteral("/mirror"))
    ...
{
    s_instance = this;
    QDir().mkpath(m_cacheDir);
    qInfo() << "[FUSE] Initialized: mount=" << mountPoint << "cache=" << m_cacheDir;
}
```

(`fusemount.cpp:24-35`.) Note how `m_cacheDir` appends `/mirror` to whatever
the config said — so the on-disk layout relative to the cache root is:

```
~/.cache/icloud-linux/
├── state.sqlite3         ← SyncState database
└── mirror/               ← FuseMount local mirror cache
    ├── Documents/
    │   └── foo.txt       ← hydrated file content
    ├── Photos/
    └── …
```

The virtual path inside the FUSE mount (`/Documents/foo.txt`) maps
one-to-one onto `mirror/Documents/foo.txt`. No hashing, no GUIDs — the mirror
layout **is** the iCloud layout.

### 6.1 Hydration states

Every `DriveNode` in `SyncState` has a `hydrated` boolean flag and a `dirty`
flag:

- **Not hydrated, not dirty** — the metadata exists in SQL, but the file body
  is not yet in the mirror. Reads return zero-padding (see §7.4).
- **Hydrated, not dirty** — the file body is in the mirror and matches what
  Apple has. Reads come straight from disk.
- **Dirty** — the file body in the mirror is **newer** than what Apple has.
  The sync engine will upload it on the next upload tick.

`op_open` triggers hydration if needed via
`s_instance->m_engine->requestHydration(p)` (`fusemount.cpp:232`).

---

## 7. FUSE filesystem implementation — every callback

All callbacks below live in `fusemount.cpp` between lines 154 and 451. Their
signatures are static members declared in `fusemount.h:37-53`. The `ops`
struct is wired up in `FuseMount::mount()` at `fusemount.cpp:75-89`.

### 7.1 `op_init` — FUSE lifecycle setup

- Signature: `static void *op_init(struct fuse_conn_info *, struct fuse_config *)`
- Location: `fusemount.cpp:154-162`.
- Sets `cfg->use_ino = 0` (inode-less mode, see §5).
- Sets entry/attr/negative timeouts to 1.0 second.
- Returns `s_instance` so that any future per-request `fuse_get_context()`
  has the daemon object available (not currently used; reserved).

### 7.2 `op_getattr` — stat()

- Signature: `static int op_getattr(const char *path, struct stat *stbuf,
  struct fuse_file_info *fi)`
- Location: `fusemount.cpp:164-199`.
- Zeros `stbuf`, then special-cases `/` to return a directory stat with
  current time.
- For any other path, fetches `s_instance->m_state->getEntry(p)`. If missing
  returns `-ENOENT`.
- Fills in `st_uid`/`st_gid` from the running user, and `st_atime`/
  `st_ctime`/`st_mtime` from `entry->mtime`.
- For a folder: `S_IFDIR | 0755`, `st_nlink = 2`.
- For a file: `S_IFREG | 0644`, `st_nlink = 1`, `st_size = entry->size`.

Noteworthy: `st_size` comes from the SQL state, **not** from the mirror on
disk. This is what allows unhydrated files to have a correct size before
their content has been downloaded.

### 7.3 `op_readdir` — ls

- Signature: `static int op_readdir(const char *path, void *buf,
  fuse_fill_dir_t filler, off_t offset, struct fuse_file_info *fi, enum
  fuse_readdir_flags flags)`
- Location: `fusemount.cpp:201-219`.
- Always fills `.` and `..` first.
- Calls `m_state->listChildren(p)` to fetch child `DriveNode`s from SQL.
- For each child, passes only the basename (via `QFileInfo(child.path).
  fileName()`) to `filler`.
- Uses `FUSE_FILL_DIR_PLUS` so the kernel can piggyback attributes if the
  filler implementation supports it.

Directory listing is synchronous and purely from the SQL state — no network
call on a listing. Refresh from iCloud is the sync engine's job.

### 7.4 `op_open` — file open, triggers hydration

- Signature: `static int op_open(const char *path, struct fuse_file_info *fi)`
- Location: `fusemount.cpp:221-235`.
- Fetches the entry from SQL. If missing → `-ENOENT`.
- If the entry is a folder → `-EISDIR`.
- If the entry has `hydrated == false`, fires
  `m_engine->requestHydration(p)` to ask the sync engine to download the
  body. This call is expected to be non-blocking.
- Returns 0. No per-open file handle is allocated — reads/writes re-open the
  mirror file each time.

### 7.5 `op_read` — pread() with zero-fill fallback

- Signature: `static int op_read(const char *path, char *buf, size_t size,
  off_t offset, struct fuse_file_info *fi)`
- Location: `fusemount.cpp:237-281`.
- Looks up the entry; rejects folders and missing paths with `-ENOENT`.
- Resolves the local mirror path via `cachePathFor(m_cacheDir, p)`. Empty
  return → path escape → `-EACCES`.
- If the local file does not yet exist (cache miss, not hydrated), returns
  **zero-filled** bytes up to `entry->size - offset`:

  ```cpp
  qint64 readable = qMin((qint64)size, qMax((qint64)0, entry->size - offset));
  memset(buf, 0, readable);
  return (int)readable;
  ```

  This preserves the illusion of a fully-populated filesystem — applications
  that stat files and then read them concurrently with hydration see zeros
  rather than I/O errors, and normal behaviour resumes once hydration
  completes.
- Otherwise, `QFile::open(ReadOnly)`, `seek(offset)`, `read(buf, size)`,
  `close()`. Returns the number of bytes actually read.
- Emits debug-level log lines for each read, plus warnings on open/seek
  failures.

### 7.6 `op_write` — pwrite() marks file dirty

- Signature: `static int op_write(const char *path, const char *buf, size_t
  size, off_t offset, struct fuse_file_info *fi)`
- Location: `fusemount.cpp:283-328`.
- Resolves the local mirror path; path escapes → `-EACCES`.
- Calls `ensureParentDir(local)` to mkpath any missing parent directories in
  the mirror.
- Opens the file `ReadWrite`, adding `Truncate` only if it didn't already
  exist (so pwrite into an existing file preserves earlier bytes).
- `seek(offset)`, `write(buf, size)`, `flush()`, `close()`.
- Grabs `newSize = f.size()` **before** closing.
- Calls `m_state->markDirty(p, newSize, now)` to update SQL and mark the
  entry for upload.
- Returns the number of bytes written.

This is the primary dirty-marking path. After a successful write, the sync
engine's next upload tick will see `dirty == true` and push the new content.

### 7.7 `op_create` — O_CREAT

- Signature: `static int op_create(const char *path, mode_t mode, struct
  fuse_file_info *fi)`
- Location: `fusemount.cpp:330-361`.
- Computes `parent = QFileInfo(p).path()`, defaulting to `/` if empty.
- Creates an empty local mirror file (`QIODevice::WriteOnly | Truncate`).
- Builds a fresh `DriveNode`:

  ```cpp
  DriveNode n;
  n.path = p;
  n.parentPath = parent;
  n.type = "file";
  n.size = 0;
  n.mtime = std::time(nullptr);
  n.hydrated = true;   // empty body is trivially "hydrated"
  n.dirty = true;      // must be uploaded
  m_state->upsertEntry(n);
  ```

- Returns 0. The actual data bytes (if any) come in via subsequent
  `op_write` calls.

### 7.8 `op_mkdir` — create directory

- Signature: `static int op_mkdir(const char *path, mode_t mode)`
- Location: `fusemount.cpp:363-380`.
- Unlike `op_create`, it does **not** make the directory in the mirror. The
  mirror only materializes on write. The folder exists purely in SQL state,
  and the mirror directory will be `mkpath`'d on demand the first time a
  child file is written via `ensureParentDir`.
- Inserts a `DriveNode` with `type = "folder"`, `hydrated = true`, `dirty =
  true`.

### 7.9 `op_unlink` — remove file (tombstone)

- Signature: `static int op_unlink(const char *path)`
- Location: `fusemount.cpp:382-396`.
- Removes the file from the mirror via `QFile::remove(local)` if a mirror
  file exists.
- Calls `m_state->markTombstone(p)` to flag the entry as deleted.

The sync engine picks up tombstones on its upload tick and issues a delete
call against iCloud. The entry is not physically removed from SQL until the
remote delete succeeds; that's what keeps the delete idempotent and
crash-safe.

### 7.10 `op_rmdir` — remove directory

- Signature: `static int op_rmdir(const char *path)`
- Location: `fusemount.cpp:398-406`.
- Checks `m_state->listChildren(p)`; if any children exist → `-ENOTEMPTY`.
- Otherwise `markTombstone(p)`, same as file deletion.

### 7.11 `op_rename` — rename / move

- Signature: `static int op_rename(const char *from, const char *to, unsigned
  int flags)`
- Location: `fusemount.cpp:408-446`.
- Translates both virtual paths through `cachePathFor()` and, if the source
  mirror exists on disk, physically moves it via a single POSIX `::rename()`
  syscall. That one syscall handles both files and entire directory trees
  atomically. A pre-existing destination is explicitly cleared first
  (`QFile::remove` for files, `QDir::removeRecursively` for directories) so
  the rename can't fail with `EEXIST` or leave two copies behind. Parent
  directories of the destination are created on demand via `ensureParentDir`.
- After the mirror move (or if there was no mirror to move), the call
  delegates to `m_state->renameTree(fromP, toP)`, which rewrites every
  matching row in SQLite inside a single transaction — see Part 2 §4.3.
- On `::rename()` failure the errno is returned straight back to FUSE so the
  caller sees the real cause (`EXDEV`, `EACCES`, etc.).

### 7.12 `op_truncate` — set file size

- Signature: `static int op_truncate(const char *path, off_t size, struct
  fuse_file_info *fi)`
- Location: `fusemount.cpp:448-480`.
- Resolves the mirror path via `cachePathFor()` and calls `ensureParentDir()`
  on it. If the mirror file does not yet exist it is created empty (a common
  case: an editor `open(O_WRONLY|O_TRUNC)`s a file that has never been
  hydrated). It is then resized on disk with `QFile::resize(size)`, so
  subsequent `pread`/`pwrite` traffic and the eventual upload all see the
  correct length immediately. Finally `m_state->markDirty(p, size, now)`
  records the logical size in SQL and schedules a re-upload on the next
  `onUploadTick`. A disk-level failure (create or resize) returns `-EIO`.

### 7.13 `op_release` — file closed

- Signature: `static int op_release(const char *path, struct fuse_file_info
  *fi)`
- Location: `fusemount.cpp:425-439`.
- Logs the close. If the entry is dirty, logs that the sync engine will pick
  it up. Does **not** trigger an immediate upload — uploads are batched by
  the engine's `uploadIntervalSeconds` timer so that a noisy editor saving
  every keystroke doesn't hammer the iCloud API.

### 7.14 `op_statfs` — df output

- Signature: `static int op_statfs(const char *path, struct statvfs *stbuf)`
- Location: `fusemount.cpp:441-451`.
- Reports a fabricated "5 GB total, half free" filesystem with 4 KiB blocks
  and a 255-byte filename limit. iCloud doesn't expose real quota via this
  call path yet, and tools like `df` need *something* to display. This is
  intentionally a placeholder.

---

## 8. Path safety — `cachePathFor()`

A filesystem built on string paths lives or dies by how carefully it handles
directory-traversal attempts. The helper that every read/write goes through
is in `fusemount.cpp:38-51`:

```cpp
static QString cachePathFor(const QString &cacheRoot, const QString &virtualPath)
{
    QString clean = QDir::cleanPath(virtualPath);
    if (clean == QStringLiteral(".") || clean == QStringLiteral("/"))
        return cacheRoot;
    if (clean.startsWith(QLatin1Char('/')))
        clean = clean.mid(1);
    QString abs = QDir(cacheRoot).absoluteFilePath(clean);
    // Ensure abs starts with cacheRoot
    QString resolved = QDir::cleanPath(abs);
    if (!resolved.startsWith(cacheRoot))
        return QString();  // path escapes — refuse
    return resolved;
}
```

Line-by-line:

1. `QDir::cleanPath(virtualPath)` resolves `..`, `.`, and duplicate slashes.
   This is the essential anti-traversal step — `"/Documents/../../etc/passwd"`
   collapses to `/etc/passwd` before any filesystem call touches it.
2. If the cleaned path is `.` or `/` (root), returns the cache root directly.
3. Strips a leading `/` so the path can be joined relative to the cache root
   (virtual paths are absolute inside the mount, but we need a relative path
   on disk).
4. `QDir(cacheRoot).absoluteFilePath(clean)` produces a candidate disk path.
5. Cleans the candidate again (in case any `..` sneaked through a surprise
   path join).
6. **Containment check:** if the resolved path doesn't start with
   `cacheRoot`, return an empty string. Every caller treats empty return as
   "refuse this request" and answers the FUSE op with `-EACCES`:

   - `op_read` → `fusemount.cpp:251-255`
   - `op_write` → `fusemount.cpp:291-295`
   - `op_create` → `fusemount.cpp:340-341`
   - `op_unlink` → `fusemount.cpp:389-392` (silent skip of mirror delete but
     tombstone still marked)

Even though the FUSE kernel module itself normalizes paths before handing
them to the daemon, the daemon refuses to trust that and re-validates on
every hop. This defense-in-depth layer is what makes the mirror directory
safe to live under `~/.cache`, which is writable by the user's apps.

A companion helper `ensureParentDir(localPath)` (`fusemount.cpp:53-57`)
simply `mkpath`s the containing directory of a cache path. Because it's
always fed a `cachePathFor`-sanitized path, it can't be coerced into
creating directories outside the mirror.

---

## 9. Service initialization — component order and dependencies

The creation order inside `LinuxICloudService::initialize()`
(`linuxicloudservice.cpp:22-57`) is **not arbitrary**. Each component
depends on the ones created before it:

```
  [mkpath directories]
          │
          ▼
     SyncState          (opens SQLite DB)
          │
          ▼
   PythonBridge          (spawns icloud_helper.py)
          │
          ▼
    SyncEngine           (needs state + bridge;
          │                starts refresh/upload timers)
          ▼
     FuseMount           (needs state + engine;
                           calls mount())
```

Why this order:

- **Directories first.** `cacheDir`, `cookieDir`, and `mountPoint` are
  created with `QDir().mkpath` (`linuxicloudservice.cpp:27-29`). All the
  following steps assume those paths exist.
- **SyncState before anything else.** It opens the SQLite database at
  `{cacheDir}/state.sqlite3`. Both the bridge (indirectly, via the engine)
  and the FUSE layer need to read/write it.
- **PythonBridge before SyncEngine.** The engine owns the bridge as a
  dependency; its sync operations are expressed as NDJSON calls into the
  bridge's already-running process.
- **SyncEngine before FuseMount.** The engine must exist so that FUSE's
  `op_open` can call `m_engine->requestHydration()`. Starting the engine's
  timers before FUSE is mounted is safe — the first few ticks simply run on
  an empty or cached-only state.
- **FuseMount last.** Once `mount()` returns, the kernel can immediately
  dispatch callbacks into the daemon, which means every previously-created
  component must be fully ready. If `mount()` fails, the engine, bridge, and
  state are still initialized — shutdown still runs cleanly.

Shutdown is the mirror image (`linuxicloudservice.cpp:59-74`): FUSE first
(so no more callbacks come in), then engine (stop timers), then bridge
(terminate subprocess). `SyncState` is not explicitly stopped — its
`QObject` destructor runs when the service is deleted by Qt's parent/child
ownership, at which point SQLite is closed.

---

## 10. Config file format

The config loader is `Config::load` in `config/config.cpp:21-56`. It returns
`Config::defaults()` if the file doesn't exist or isn't valid JSON. Defaults
are defined in `config/config.cpp:11-19`:

| Field                      | Default                                       |
|----------------------------|-----------------------------------------------|
| `cacheDir`                 | `~/.cache/icloud-linux`                       |
| `cookieDir`                | `~/.config/icloud-linux/cookies`              |
| `mountPoint`               | `~/iCloud`                                    |
| `helperPath`               | `/usr/libexec/linuxicloud/icloud_helper.py`   |
| `warmupMode`               | `"background"` (from `config.h:14`)           |
| `conflictMode`             | `"copy"` (from `config.h:15`)                 |
| `uploadIntervalSeconds`    | `30` (from `config.h:16`)                     |
| `refreshIntervalSeconds`   | `300` (from `config.h:17`)                    |
| `warmupWorkers`            | `1` (from `config.h:18`)                      |
| `username` / `password`    | empty → triggers standby mode                 |

The on-disk format at `~/.config/icloud-linux/config.json` is a flat JSON
object. Recognized keys (all optional) are:

```json
{
  "username": "user@example.com",
  "password": "app-specific-password",
  "cache_dir": "/home/nick/.cache/icloud-linux",
  "cookie_dir": "/home/nick/.config/icloud-linux/cookies",
  "mount_point": "/home/nick/iCloud",
  "warmup_mode": "background",
  "upload_interval_seconds": 30,
  "refresh_interval_seconds": 300,
  "warmup_workers": 1,
  "helper_path": "/usr/libexec/linuxicloud/icloud_helper.py"
}
```

Notes:

- Keys in JSON use **snake_case**; they are mapped to camelCase C++ members
  in the loader (`config.cpp:34-54`).
- `conflictMode` is declared in the C++ struct (`config.h:15`) but is **not**
  read from JSON by `Config::load` — it's reserved for a later iteration;
  currently it always takes its default value of `"copy"`.
- Integer keys use `.toInt(default)` so that a malformed value falls back
  silently to the default.
- There is no schema validation beyond "is it a JSON object"; unknown keys
  are ignored.
- The password is stored in cleartext. This is a conscious simplification
  for v0.1 — future versions will switch to libsecret/KWallet. For now, the
  file sits in `~/.config/icloud-linux/` under the user's own permissions.

### 10.1 Relationship to the CLI

The `--config/-c` flag (`main.cpp:35-40`) lets the user point at an
alternate config path. The plasmoid, however, always writes to the default
`~/.config/icloud-linux/config.json` through D-Bus, because it has no way to
know the daemon's CLI arguments.

---

## 11. Build system — CMake / RPM packaging overview

The build is a two-level CMake tree.

### 11.1 Top-level `CMakeLists.txt`

`CMakeLists.txt` (9 lines total) does just the bare minimum:

```cmake
cmake_minimum_required(VERSION 3.20)
project(LinuxIcloud VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

add_subdirectory(src)
```

Points to note:

- **C++17** is the language baseline.
- **AUTOMOC on** — necessary because `LinuxICloudService`, `FuseMount`,
  `PythonBridge`, `SyncEngine`, and the D-Bus adaptor are all `QObject`s
  with `Q_OBJECT` macros that need moc generation.
- The version (`0.1.0`) is authoritative here and is duplicated in
  `main.cpp:28`.

### 11.2 `src/CMakeLists.txt` — daemon target

Dependencies (`src/CMakeLists.txt:1-3`):

- `Qt6 Core Sql Network DBus` — the four Qt modules used by the daemon
  (Core for the event loop, Sql for SQLite, Network for any HTTP glue,
  DBus for the D-Bus adaptor).
- `pkg-config fuse3` — libfuse3.
- `pkg-config sqlite3` — the SQLite C library (Qt's SQL module already links
  SQLite indirectly, but the daemon uses it explicitly through pkg-config to
  future-proof any raw-C SQLite calls).

Source list (`src/CMakeLists.txt:6-14`):

```
daemon/main.cpp
service/linuxicloudservice.cpp
sync/syncengine.cpp
sync/pythonbridge.cpp
fuse/fusemount.cpp
models/syncstate.cpp
config/config.cpp
```

Headers that contain `Q_OBJECT` are listed separately
(`src/CMakeLists.txt:16-25`) so AUTOMOC picks them up even when not included
in a `.cpp` directly:

```
service/linuxicloudservice.h
dbus/linuxiclouddbusadaptor.h
sync/syncengine.h
sync/pythonbridge.h
fuse/fusemount.h
models/drivenode.h
models/syncstate.h
config/config.h
```

The target `linuxicloud-daemon` is built as an executable. Compile defines
set `FUSE_USE_VERSION=35` to match the `#define` inside `fusemount.h` — both
places must agree or libfuse3's ABI selection breaks.

### 11.3 Install layout

`src/CMakeLists.txt:46-78` uses `GNUInstallDirs` and installs:

- `linuxicloud-daemon` → `${CMAKE_INSTALL_BINDIR}` (`/usr/bin`)
- `python/icloud_helper.py` → `${CMAKE_INSTALL_LIBEXECDIR}/linuxicloud`
  (`/usr/libexec/linuxicloud/`), with explicit 0755 permissions.
- `data/linuxicloud-daemon.service` → `/usr/lib/systemd/user`
- `data/me.linuxicloud.service` → D-Bus session service activation file
  under `${CMAKE_INSTALL_DATAROOTDIR}/dbus-1/services/`
- `data/90-linuxicloud.preset` → `/usr/lib/systemd/user-preset` (so the user
  service is auto-enabled on install — see commit `58f3ccb` "Auto-enable
  daemon on install via systemd user preset").
- `plasmoid/` → `${CMAKE_INSTALL_DATAROOTDIR}/plasma/plasmoids/me.linuxicloud.plasmoid`
  (only `*.json` and `*.qml` files are installed).

These install rules are the boundary between the two RPMs:

- The `linuxicloud` RPM picks up the binary, the helper, the systemd unit,
  the systemd preset, and the D-Bus service file.
- The `linuxicloud-plasmoid` RPM picks up only the
  `plasma/plasmoids/me.linuxicloud.plasmoid` tree.

Splitting them lets a user install the plasmoid into a session that already
has the daemon, or uninstall the widget without losing the mount.

---

## 12. Data-flow summary — a write round trip

Tying everything in this document together with a concrete example: a user
editor saves a file `/home/nick/iCloud/Documents/notes.txt`. Here is the
flow, top to bottom:

1. Editor calls `pwrite(fd, buf, size, offset)` on the open file inside the
   FUSE mount. The kernel's FUSE driver serializes the request and hands it
   to `libfuse3` inside `linuxicloud-daemon` on the **FUSE worker thread**.
2. `libfuse3` dispatches `op_write(path, buf, size, offset, fi)`.
   `s_instance` is looked up, the path is validated with `cachePathFor()`
   — no traversal — and the local mirror path
   `~/.cache/icloud-linux/mirror/Documents/notes.txt` is computed.
3. `ensureParentDir` mkpaths `mirror/Documents/`.
4. `QFile` opens the mirror path `ReadWrite` (plus `Truncate` if new),
   seeks, writes, flushes, closes.
5. `m_state->markDirty(path, newSize, now)` updates the SQLite row. This
   flips `dirty = true` for this entry.
6. `op_write` returns `written`. The kernel completes the editor's
   `pwrite()` syscall.
7. Some time later — within `uploadIntervalSeconds` — the `SyncEngine`'s
   upload timer fires on the **main thread**, scans `SyncState` for rows
   where `dirty == true`, and for each one issues an NDJSON command
   (`{"cmd":"upload","path":"/Documents/notes.txt", ...}`) to the
   `PythonBridge`.
8. `icloud_helper.py` reads the line from stdin, calls into `pyicloud` to
   push the file to iCloud, and writes a response line (`{"ok":true}` or an
   error) back on stdout.
9. `QProcess::readyReadStandardOutput` wakes up the main thread; the engine
   parses the response and, on success, clears `dirty` in `SyncState`.

A read round trip is symmetric: `op_open` triggers `requestHydration`, the
engine pushes a `download` command to the bridge, the helper writes the
body into the mirror, and the next `op_read` finds the file on disk and
streams it.

---

## 13. Where to look next

This document ends at the boundary of the C++ daemon core. For the other
subsystems:

- **SyncEngine internals** — `src/sync/syncengine.{h,cpp}`, plus the
  `DriveNode` / `SyncState` models under `src/models/`.
- **Python bridge protocol** — `src/sync/pythonbridge.{h,cpp}` and
  `python/icloud_helper.py`.
- **D-Bus surface** — `src/dbus/linuxiclouddbusadaptor.h` and the service
  activation file `data/me.linuxicloud.service`.
- **Plasmoid** — `plasmoid/contents/ui/*.qml` and its `metadata.json`.
- **Packaging** — the RPM spec, the systemd user unit, and the
  `90-linuxicloud.preset` file that auto-enables the daemon at install time.

Each of these is documented in its own `DOCS_PART*.md` companion file.


---

# LinuxIcloud — Part 2: Sync Engine, SQLite State, and D-Bus Interface

This document is a deep reference for the three components that make up the
"brain" of the LinuxIcloud daemon:

1. **`SyncState`** — the persistent SQLite state layer that tracks every
   known node in iCloud Drive, its hydration/dirty status, and its remote
   identity.
2. **`SyncEngine`** — the periodic orchestrator that drives uploads,
   refreshes remote metadata, and exposes status information.
3. **`LinuxICloudDBusAdaptor`** — the `me.linuxicloud.Manager` D-Bus
   interface used by the KDE Plasma 6 plasmoid and by anything else that
   wants to observe or control the daemon (CLI tools, scripts, etc.).

It is intended to be self-contained: readers should be able to understand
the design, the invariants, and how the moving parts fit together without
having to open the C++ source. Every non-trivial reference is annotated
with a file path and line number in the form `file.cpp:NN`.

---

## Table of contents

1. [Data model: `DriveNode`](#1-data-model-drivenode)
2. [SQLite schema and storage layout](#2-sqlite-schema-and-storage-layout)
3. [Thread safety model](#3-thread-safety-model)
4. [`SyncState` API reference](#4-syncstate-api-reference)
5. [`SyncEngine` architecture](#5-syncengine-architecture)
6. [Sync engine state machine and tick flows](#6-sync-engine-state-machine-and-tick-flows)
7. [D-Bus interface `me.linuxicloud.Manager`](#7-d-bus-interface-melinuxicloudmanager)
8. [Authentication flow](#8-authentication-flow)
9. [Standby mode](#9-standby-mode)
10. [Invariants and gotchas](#10-invariants-and-gotchas)

---

## 1. Data model: `DriveNode`

The common "row" type that travels across every layer — SQLite, SyncEngine,
PythonBridge, and the D-Bus adaptor — is `LinuxICloud::DriveNode`, declared
in `src/models/drivenode.h`.

```cpp
struct DriveNode {
    QString path;            // virtual path inside the mount, e.g. "/Docs/a.txt"
    QString parentPath;      // parent virtual path, "/" for top-level
    QString type;            // "file" or "folder"
    QString remoteDrivewsid; // pyicloud primary node ID
    QString remoteDocwsid;   // pyicloud document ID (files only)
    QString remoteEtag;      // etag, used for conflict detection
    QString remoteZone;      // e.g. "com.apple.CloudDocs"
    QString remoteShareId;   // for shared folders
    qint64  size   = 0;      // bytes
    qint64  mtime  = 0;      // unix epoch seconds
    bool    hydrated  = false; // is content available in the local mirror?
    bool    dirty     = false; // local changes pending upload?
    bool    tombstone = false; // local delete pending remote apply?
    QString localSha256;     // content hash of the hydrated local file
    qint64  lastSyncedAt = 0;
    QString syncedPath;      // last path under which we synced (for renames)
};
```

Helper predicates `isFile()` and `isFolder()` are just string comparisons on
`type` (`drivenode.h:27-28`).

`DriveNode::fromJson(QJsonObject)` (`drivenode.h:30-42`) is the single
decoder used for NDJSON messages received from the Python helper: it
populates `path`, `parent_path`, `type`, `drivewsid`, `docwsid`, `etag`,
`zone`, `size`, and `mtime`. Fields that only ever come from local
observations — `hydrated`, `dirty`, `tombstone`, `localSha256`,
`lastSyncedAt`, `syncedPath` — stay at their defaults after `fromJson`
and are filled in by higher layers before persistence.

The struct is intentionally a POD-ish value: no shared ownership, no Qt
parent, cheap to copy and store in `QVector<DriveNode>`. That simplicity
is what lets both `SyncState::listAll()` and the Python bridge callback
pipelines return results by value without thinking about lifetimes.

---

## 2. SQLite schema and storage layout

### 2.1 Database location

The database lives at whatever path is passed to the `SyncState`
constructor (`syncstate.cpp:11`). In the default daemon configuration
that's `~/.cache/icloud-linux/state.db`. The constructor creates the
parent directory with `QDir().mkpath(...)` (`syncstate.cpp:15`) so the
daemon can start up on a fresh machine with no pre-seeded cache.

### 2.2 PRAGMAs

Immediately after opening the database, two pragmas are set
(`syncstate.cpp:23-24`):

```cpp
sqlite3_exec(m_db, "PRAGMA journal_mode=WAL", nullptr, nullptr, nullptr);
sqlite3_exec(m_db, "PRAGMA busy_timeout=5000", nullptr, nullptr, nullptr);
```

- **`journal_mode=WAL`** switches SQLite from the default rollback journal
  to write-ahead logging. In WAL mode readers do not block writers and
  writers do not block readers, which matters because the FUSE thread,
  the SyncEngine timers, and the D-Bus adaptor all read from the same
  database concurrently.
- **`busy_timeout=5000`** tells SQLite to retry locked operations for up
  to 5 seconds before returning `SQLITE_BUSY`. In practice, given the WAL
  mode and the single-writer discipline (see §3), contention is rare,
  but the timeout is a cheap safety net against pathological scheduling.

### 2.3 The `entries` table

The schema is created exactly once in `SyncState::initDb()`
(`syncstate.cpp:36-70`). The full DDL:

```sql
CREATE TABLE IF NOT EXISTS entries (
    path             TEXT PRIMARY KEY,
    type             TEXT NOT NULL,
    parent_path      TEXT NOT NULL,
    remote_drivewsid TEXT,
    remote_docwsid   TEXT,
    remote_etag      TEXT,
    remote_zone      TEXT,
    remote_shareid   TEXT,
    size             INTEGER NOT NULL DEFAULT 0,
    mtime            INTEGER NOT NULL DEFAULT 0,
    hydrated         INTEGER NOT NULL DEFAULT 0,
    dirty            INTEGER NOT NULL DEFAULT 0,
    tombstone        INTEGER NOT NULL DEFAULT 0,
    local_sha256     TEXT,
    last_synced_at   INTEGER,
    synced_path      TEXT
);

CREATE INDEX IF NOT EXISTS idx_entries_remote_drivewsid
    ON entries(remote_drivewsid);

CREATE INDEX IF NOT EXISTS idx_entries_dirty
    ON entries(dirty, tombstone);
```

#### Column-by-column

| Column | Meaning |
|---|---|
| `path` | **Primary key.** The absolute virtual path inside the mount point, e.g. `/Documents/notes.txt`. The root `/` itself is _not_ stored — it is a synthetic, always-present folder (see §5.3 for the ROOT special case). |
| `type` | Either `"file"` or `"folder"`. Drives most of the conditional logic in the sync engine (`isFile()` / `isFolder()`). |
| `parent_path` | Denormalized pointer to the parent folder's `path`. Children of the root use `"/"`. This is what `listChildren()` filters on, so it is part of every readdir call. |
| `remote_drivewsid` | The pyicloud "drivewsid" — a string like `FILE::com.apple.CloudDocs::<uuid>` or `FOLDER::com.apple.CloudDocs::<uuid>`. This is the primary identifier used when talking to Apple's Drive API. It has a dedicated index because reverse-lookup (`getEntryByRemoteId`) is on the hot path for the refresh loop. |
| `remote_docwsid` | The "docwsid" for files — Apple's per-document identifier. Not all operations need it, but it is persisted for future use (e.g. downloading content). |
| `remote_etag` | ETag from iCloud. Reserved for conflict detection; the current implementation stores it but does not yet branch on it during refresh. |
| `remote_zone` | The iCloud zone string, almost always `com.apple.CloudDocs`. Stored so future support for additional zones (e.g. third-party containers) does not require a schema migration. |
| `remote_shareid` | Share identifier for shared folders. Persisted for future UI that distinguishes owned from shared content. |
| `size` | Size in bytes, `0` for folders and empty files. |
| `mtime` | Last modified time, seconds since the Unix epoch. |
| `hydrated` | `1` if the file content has been materialized in the local mirror under `~/.cache/icloud-linux/mirror` and can be read without hitting the network; `0` otherwise. For folders, the sync engine treats them as "hydrated" by definition (see `onRefreshTick` in `syncengine.cpp:295`). |
| `dirty` | `1` if the local mirror has changes that have not been pushed yet. Set by `notifyDirty()` from the FUSE layer on write/close, and cleared by `markClean()` after a successful upload. |
| `tombstone` | `1` if the entry was deleted locally and the deletion has not yet been applied remotely. A tombstoned entry is also set `dirty = 1` (see `markTombstone` in `syncstate.cpp:321-330`) so the upload loop picks it up. Tombstones are hidden from `listChildren` (§4.1.3). |
| `local_sha256` | SHA-256 hex of the hydrated file. Used by the cache layer to detect redundant re-downloads; populated on hydration and on mark-clean. |
| `last_synced_at` | Unix epoch seconds of the last successful push or pull. |
| `synced_path` | The path the entry had the last time it was cleanly synced. If a local rename has happened, `path` will have moved but `synced_path` still points at the remote's idea of the name, which is what the upload loop needs to send a "rename" op. For fresh upserts it defaults to the current `path`. |

#### Indexes

- **`idx_entries_remote_drivewsid`** — Created because the refresh loop
  calls `getEntryByRemoteId()` once per remote node (`syncengine.cpp:293`),
  which is an O(N) table scan without it. During a refresh of a folder
  with tens of thousands of files this is the difference between
  "instant" and "unusable".
- **`idx_entries_dirty`** — A composite index on `(dirty, tombstone)`.
  Both columns are boolean, so this is effectively a sparse index of
  "things the upload loop has to look at". `listDirty()` and the various
  `countPending*` methods all use it.

### 2.4 Well-known identifiers

The sync engine hard-codes one well-known identifier: the Drive root
drivewsid is `FOLDER::com.apple.CloudDocs::root`
(`syncengine.cpp:220`, `syncengine.cpp:288`). The root is never stored
in the `entries` table — it is synthesized on the fly, which keeps the
"parent lookup" code simple (§6.3).

---

## 3. Thread safety model

`SyncState` is accessed from multiple threads:

- The **FUSE thread** calls `notifyDirty`, `markHydrated`, `getEntry`,
  `listChildren`, etc. on every file-system op.
- The **SyncEngine timers** run on the Qt main thread and fire
  `listDirty`, `upsertEntry`, `markClean`, etc.
- The **D-Bus adaptor** (also main thread) reads counters and listings
  when it answers property queries.

### 3.1 WAL mode for concurrent reads

With `PRAGMA journal_mode=WAL` the database supports multiple concurrent
readers alongside a single writer without blocking. That gives us the
key performance property we need: the FUSE thread can serve
`listChildren` requests while the sync engine is in the middle of
upserting a batch of refreshed metadata.

### 3.2 Single `QMutex` for writes (and all access)

In practice, `SyncState` takes a single `QMutex m_mutex`
(`syncstate.h:59`) at the top of **every** public method — reads and
writes alike (e.g. `syncstate.cpp:143`, `syncstate.cpp:234`,
`syncstate.cpp:365`). That is deliberately conservative: the Qt-side
lock guarantees that `sqlite3_prepare_v2` / `sqlite3_step` /
`sqlite3_finalize` for a given statement run without interleaving from
another thread on the same raw `sqlite3*` handle.

The tradeoff is that we serialize reads that WAL would otherwise let run
in parallel. That's fine for this project: the critical path is small
(index-backed single-row lookups) and the lock is held only for the
duration of the SQL call itself, not across callbacks.

One subtle point: `exists()` does **not** grab the mutex directly — it
calls `getEntry()` which does (`syncstate.cpp:185-188`). That's correct
and intentional; it just means you should not try to hold `m_mutex`
while calling `exists()`.

Similarly, `renameTree()` calls `getEntry()` first (so `getEntry` can
lock), then takes the mutex itself for the two-statement transaction
(`syncstate.cpp:390-456`). Holding the lock across both calls would
deadlock the recursive `getEntry`, hence the two-phase structure.

### 3.3 Why raw `sqlite3` and not `QSqlDatabase`?

`SyncState` uses the raw `sqlite3` C API (`syncstate.h:9`,
`syncstate.h:61`) rather than `QSqlDatabase`. Three reasons:

1. **Thread affinity.** `QSqlDatabase` connections are strongly
   thread-affine — each thread needs its own named connection, and you
   have to manage opening/closing on thread entry/exit. A single raw
   `sqlite3*` handle serialized by a `QMutex` is simpler and avoids the
   per-thread connection bookkeeping.
2. **Explicit WAL control.** We set the journal mode and busy timeout
   with direct `sqlite3_exec` calls at open time. `QSqlDatabase` can do
   this too, but the idiom is clumsier and the direct API makes it
   obvious what's happening to anyone reading the constructor.
3. **Binary size and dependency hygiene.** We already link `sqlite3`
   directly (via Fedora's system library). Adding `Qt6::Sql` just to
   get a thin wrapper over the same underlying library is pure cost.

The helpers `queryNodes()` (`syncstate.cpp:73-115`), `queryInt()`
(`syncstate.cpp:117-127`), and `queryInt64()` (`syncstate.cpp:129-139`)
encapsulate the prepare/step/finalize boilerplate so the rest of the
file stays readable.

---

## 4. `SyncState` API reference

All methods are declared in `src/models/syncstate.h` and implemented in
`src/models/syncstate.cpp`. They are all thread-safe unless noted.

### 4.1 Queries

#### 4.1.1 `std::optional<DriveNode> getEntry(const QString &path)`

**Purpose:** Fetch a single row by its virtual path.
**SQL:** `SELECT * FROM entries WHERE path = ?`
**Return:** `std::nullopt` if not found, otherwise the populated `DriveNode`.
**Called by:** the FUSE layer on nearly every syscall (`getattr`, `open`,
`readdir` parent lookup), and by the sync engine during upload parent
resolution (`syncengine.cpp:223`, `255`).
Location: `syncstate.cpp:141-147`.

#### 4.1.2 `std::optional<DriveNode> getEntryByRemoteId(const QString &drivewsid)`

**Purpose:** Reverse lookup — given a drivewsid coming back from
pyicloud, find any local row that already knows about it.
**SQL:** `SELECT * FROM entries WHERE remote_drivewsid = ?`
**Index used:** `idx_entries_remote_drivewsid`.
**Called by:** `SyncEngine::onRefreshTick` (`syncengine.cpp:293`) when
merging a remote listing into the local state — this is how we detect
"I already have this entry, just update its metadata" vs. "this is a
new entry I need to insert".
Location: `syncstate.cpp:149-155`.

#### 4.1.3 `QVector<DriveNode> listChildren(const QString &parentPath)`

**Purpose:** Enumerate the live children of a folder, sorted for
deterministic ordering.
**SQL:**
```sql
SELECT * FROM entries
WHERE parent_path = ? AND tombstone = 0
ORDER BY path
```
**Note:** Tombstoned entries are excluded — once the user "deletes" a
file, readdir stops showing it immediately, even before the remote
delete has propagated.
**Called by:** the FUSE `readdir` implementation.
Location: `syncstate.cpp:157-163`.

#### 4.1.4 `QVector<DriveNode> listAll()`

**Purpose:** Enumerate every row in the database, tombstones included,
ordered by path. Used primarily by diagnostics and debugging code.
**SQL:** `SELECT * FROM entries ORDER BY path`
Location: `syncstate.cpp:165-169`.

#### 4.1.5 `QVector<DriveNode> listDirty()`

**Purpose:** The worklist for the upload loop.
**SQL:**
```sql
SELECT * FROM entries
WHERE dirty = 1 OR tombstone = 1
ORDER BY path
```
Note that tombstoned entries are also `dirty = 1` by construction (see
`markTombstone` at `syncstate.cpp:324`), so the `OR` is defensive —
even a hypothetical tombstone with `dirty = 0` would still be picked up.
**Index used:** `idx_entries_dirty`.
**Called by:** `SyncEngine::onUploadTick` (`syncengine.cpp:170`).
Location: `syncstate.cpp:171-176`.

#### 4.1.6 `QVector<DriveNode> listUnhydrated()`

**Purpose:** The worklist for warmup / on-demand hydration — all live
files whose content is not yet in the local mirror.
**SQL:**
```sql
SELECT * FROM entries
WHERE type = 'file' AND tombstone = 0 AND hydrated = 0
ORDER BY path
```
Location: `syncstate.cpp:178-183`.

#### 4.1.7 `bool exists(const QString &path)`

Trivial wrapper — returns `getEntry(path).has_value()`
(`syncstate.cpp:185-188`).

### 4.2 Counts

All count methods are single-row aggregate queries; they all take the
mutex for the duration of the call. They back the D-Bus `Total*` and
`Pending*` properties and therefore run on every plasmoid refresh.

| Method | SQL | Lines |
|---|---|---|
| `countFiles()` | `SELECT COUNT(*) FROM entries WHERE type='file' AND tombstone=0` | `syncstate.cpp:190-194` |
| `countFolders()` | `SELECT COUNT(*) FROM entries WHERE type='folder' AND tombstone=0` | `syncstate.cpp:196-200` |
| `countPendingUpload()` | `SELECT COUNT(*) FROM entries WHERE dirty=1 AND tombstone=0` | `syncstate.cpp:202-206` |
| `countPendingDownload()` | `SELECT COUNT(*) FROM entries WHERE hydrated=0 AND tombstone=0 AND type='file'` | `syncstate.cpp:208-212` |
| `countPendingDelete()` | `SELECT COUNT(*) FROM entries WHERE tombstone=1` | `syncstate.cpp:214-218` |
| `totalSizeBytes()` | `SELECT COALESCE(SUM(size),0) FROM entries WHERE tombstone=0` | `syncstate.cpp:220-224` |
| `countEntries()` | `SELECT COUNT(*) FROM entries` | `syncstate.cpp:226-230` |

Semantics notes:

- `countPendingUpload` excludes tombstones — tombstones are counted by
  `countPendingDelete` instead, so the UI can display "uploads" and
  "deletes" separately.
- `countPendingDownload` only counts files; folders are intrinsically
  hydrated (there's nothing to download).
- `totalSizeBytes` uses `COALESCE(..., 0)` to guarantee a zero, not
  `NULL`, on an empty database.

### 4.3 Mutations

#### 4.3.1 `upsertEntry(const DriveNode &n)`

The single write path used for inserting new rows and updating existing
ones. Uses SQLite's `ON CONFLICT(path) DO UPDATE SET ...` upsert
clause (`syncstate.cpp:232-275`). Every column is written — this is the
authoritative persistence of the full `DriveNode`.

Two subtleties:

- Every text column is bound via a lambda that converts an empty
  `QString` to `NULL` (`syncstate.cpp:252-255`). This keeps the
  database free of `""` vs `NULL` ambiguity in the optional remote-id
  columns.
- If `n.syncedPath` is empty, `path` is used instead
  (`syncstate.cpp:271`). That means a fresh upsert is always "synced
  under its current name"; only an explicit later rename can diverge
  `path` from `synced_path`.

Called from `SyncEngine::onRefreshTick` when merging remote listings
(`syncengine.cpp:297`, `303`), and from the FUSE layer for locally
created files/folders.

#### 4.3.2 `markHydrated(path, sha256, size, mtime)`

Flips `hydrated = 1` and optionally updates `local_sha256`, `size`, and
`mtime`. The optional fields use `CASE WHEN ? >= 0 THEN ? ELSE size END`
so the caller can pass `-1` to mean "don't change this"
(`syncstate.cpp:277-299`).

Called by the hydration worker after successfully materializing a file
into the local mirror cache.

#### 4.3.3 `markDirty(path, size, mtime)`

Sets `dirty = 1, tombstone = 0` (resurrecting a tombstoned entry if
any) and optionally updates `size` / `mtime` with the same `CASE` idiom
(`syncstate.cpp:301-319`).

Called from `SyncEngine::notifyDirty` (`syncengine.cpp:120-124`), which
is the FUSE layer's hook for "user wrote to a file, please remember to
upload it".

#### 4.3.4 `markTombstone(path)`

```sql
UPDATE entries SET tombstone = 1, dirty = 1 WHERE path = ?
```

A tombstone is a soft delete: the row stays in the database so we can
remember to tell the remote about it, but it disappears from
`listChildren()` immediately. Setting `dirty = 1` is what guarantees
`listDirty()` will pick it up (`syncstate.cpp:321-330`).

#### 4.3.5 `markClean(path, remoteMeta, sha256)`

The "upload (or remote-create) succeeded" transition. It:

- Sets `dirty = 0, tombstone = 0, hydrated = 1`
- Stamps `last_synced_at = now`
- Sets `synced_path = path` (the current path becomes the new
  authoritative synced name)
- Fills in the remote identifiers (`drivewsid`, `docwsid`, `etag`,
  `zone`) from the `remoteMeta` argument, using `COALESCE` so empty
  fields don't clobber existing values
- Updates `local_sha256` if a new hash was provided

(`syncstate.cpp:332-361`.) Called by `SyncEngine::onUploadTick` after a
successful upload or mkdir (`syncengine.cpp:245`, `269`). Note that in
the current call sites the `remoteMeta` argument is passed as a
default-constructed `DriveNode`, i.e. the remote identifiers are not
re-written on mark-clean; they're assumed already set by the prior
refresh. The argument is wired up so that a future "upload returns new
etag" flow can take advantage of it without changing the signature.

#### 4.3.6 `removeEntry(path)`

Hard delete of a single row: `DELETE FROM entries WHERE path = ?`
(`syncstate.cpp:363-371`). Used when reconciling refresh results that
no longer include a previously known entry that was never locally
modified.

#### 4.3.7 `removeSubtree(path)`

Hard delete of a row and all of its descendants. Uses a two-condition
`OR` so the root of the subtree is caught by the equality branch and
every descendant is caught by a `LIKE 'prefix/%'` branch:

```sql
DELETE FROM entries WHERE path = ? OR path LIKE ?
```

Where `?2` is `path + '/' + '%'` (`syncstate.cpp:373-388`). Called from
`SyncEngine::onUploadTick` after a successful remote delete
(`syncengine.cpp:194`) — by that point the local cache entries are
gone too, so the database should forget the whole subtree.

This query does _not_ currently use an index for the `LIKE` branch;
given the expected number of entries under any single subtree it has
not been a bottleneck, but that is where an index on `path` with the
right collation would go if it ever is.

#### 4.3.8 `renameTree(oldPath, newPath)`

Atomically rewrites an entire subtree of `entries` rows from
`oldPath` to `newPath` (`syncstate.cpp:390-456`). Used by FUSE
`op_rename` (§7.11) after it has moved the mirror on disk, so the
database and the mirror always agree about where a file lives.

The method calls `getEntry(oldPath)` first as an existence check
(that call takes and releases `m_mutex`), then re-acquires `m_mutex`
and wraps the actual work in a single `BEGIN … COMMIT` transaction so
the whole rename is atomic with respect to concurrent readers.

Two `UPDATE` statements run inside the transaction:

1. **The root row.** A straight update of the row whose `path` equals
   `oldPath`, setting `path = newPath`, `parent_path = <parent of
   newPath>` (defaulting to `/`), and `dirty = 1`.
2. **Every descendant.** A single prefix-rewrite using SQLite's 1-indexed
   `SUBSTR()`:

   ```sql
   UPDATE entries SET
     path = ? || SUBSTR(path, ? + 1),
     parent_path = CASE
       WHEN parent_path = ? THEN ?
       WHEN parent_path LIKE ? THEN ? || SUBSTR(parent_path, ? + 1)
       ELSE parent_path END,
     dirty = 1
   WHERE path LIKE ?
   ```

   The `LIKE` pattern is `oldPath + "/%"` so only strict descendants
   match. `path` is rewritten by concatenating `newPath` with
   `SUBSTR(path, len(oldPath)+1)` (which starts at the separator slash,
   so the join stays well-formed). `parent_path` is rewritten with a
   three-arm `CASE`: direct children (parent exactly equals `oldPath`)
   get the literal `newPath`; deeper descendants get the same prefix
   rewrite as `path`; anything else is left untouched — this last arm
   is a defensive no-op but keeps the statement total.

Every touched row is re-marked `dirty = 1` so the upload loop will
notice the new names. For a file rename this is just the single row;
for a deeply nested folder rename it is one row plus every descendant,
which means the upload loop may stream a large batch of
`markDirty`-equivalent state to iCloud on the next tick. That is
acceptable because the recursive rewrite is O(1) round trips against
SQLite regardless of subtree size.

Note the two-phase locking (§3.2): the method calls `getEntry()`
without holding `m_mutex`, then takes `m_mutex` for the transaction.

#### 4.3.9 `clearRemoteIdentity(path)`

```sql
UPDATE entries SET remote_drivewsid = NULL, remote_docwsid = NULL,
    remote_etag = NULL, remote_zone = NULL, remote_shareid = NULL,
    synced_path = NULL, dirty = 1, tombstone = 0
WHERE path = ?
```

Marks a row as "no longer bound to a remote node, please re-upload as a
new file". Used to recover from situations where we think we have a
remote ID but it has gone stale (e.g. the remote was deleted out from
under us while we were offline). (`syncstate.cpp:411-425`.)

---

## 5. `SyncEngine` architecture

Declared in `src/sync/syncengine.h`, implemented in
`src/sync/syncengine.cpp`.

`SyncEngine` owns the two periodic loops that keep the local state in
sync with iCloud. It does not talk to SQLite directly for anything
interesting — it delegates to `SyncState` — and it does not talk to the
network directly either — it delegates to `PythonBridge`. It is the
glue.

### 5.1 Construction and members

```cpp
SyncEngine(SyncState *state, PythonBridge *bridge, QObject *parent);
```

The constructor just stashes the two pointers (`syncengine.cpp:12-17`).
Nothing happens until `start()` is called.

Key members (`syncengine.h:70-88`):

- `SyncState *m_state` / `PythonBridge *m_bridge` — non-owning pointers;
  lifetimes are managed by the daemon `main()`.
- `QString m_cacheRoot` — absolute path to the mirror
  (`~/.cache/icloud-linux/mirror`), initialised in the constructor
  (`syncengine.cpp:18`). Every upload/hydration path is built by
  concatenating `m_cacheRoot + entry.path`, so the engine never needs to
  ask FUSE for the mirror location at runtime.
- `QSet<QString> m_inflightHydrations`, `QSet<QString> m_inflightUploads`
  — de-duplication sets indexed by virtual path. `requestHydration` and
  `uploadDirtyEntry` both consult and mutate these under
  `m_inflightMutex` so that a slow upload or download cannot be started
  twice concurrently if several ticks or FUSE opens race.
- `QMutex m_inflightMutex` — protects the two in-flight sets only; it is
  distinct from `m_statusMutex` to avoid ordering dependencies between
  "is this op in flight?" and "what's the current status string?".
- `QTimer *m_uploadTimer`, `QTimer *m_refreshTimer` — created inside
  `start()`, not in the constructor, so that re-starting the engine
  with different intervals is straightforward.
- `QMutex m_statusMutex` (mutable) — guards all status/counter fields,
  because the FUSE thread can call `notifyDirty()` and the main thread
  can read `status()` at the same time.
- `QString m_status` — starts at `"initializing"`. State machine is
  described in §6.1.
- `QString m_currentOp`, `m_lastError`, `m_lastSyncTime`,
  `m_warmupMode` (default `"background"`).
- `int m_hydrationTotal`, `m_hydrationCompleted` — progress counters
  displayed by the plasmoid.
- `std::deque<RecentChange> m_recentChanges` — ring buffer of the last
  10 changes.

### 5.2 `start(int uploadIntervalMs, int refreshIntervalMs)`

(`syncengine.cpp:19-51`.)

1. Creates the upload `QTimer`, sets its interval (30000 ms in the
   default config), connects it to `onUploadTick`, and starts it.
2. Creates the refresh `QTimer`, sets its interval (300000 ms = 5 min in
   the default config), connects it to `onRefreshTick`, and starts it.
3. Transitions status to `"idle"`.
4. Kicks off the **first** refresh as soon as authentication is ready:
   - If `m_bridge->isAuthenticated()` is already true (persisted cookie
     fast path), schedule `onRefreshTick` via a 500 ms `singleShot` —
     just long enough to let the main event loop breathe before we
     start doing I/O.
   - Otherwise, connect to `PythonBridge::authenticated`
     (`syncengine.cpp:39-44`) with a queued connection, so the initial
     refresh fires the moment pyicloud finishes its handshake.
   - As a belt-and-braces fallback, also schedule a 5000 ms
     `singleShot` that re-checks `isAuthenticated()` and fires
     `onRefreshTick` if the signal was missed (`syncengine.cpp:46-49`).
     This matters in practice because the `authenticated` signal can be
     emitted before the `connect` call runs if the bridge is very fast.

### 5.3 `stop()` / `forceSync()`

`stop()` just stops both timers (`syncengine.cpp:53-57`); the engine can
be re-`start`-ed afterwards.

`forceSync()` is the user-facing "sync now" button. It calls
`onUploadTick()` followed by `onRefreshTick()` synchronously in the
main thread (`syncengine.cpp:101-106`). Both operations are themselves
asynchronous internally (the actual Python bridge calls are callback-
based), so this is safe; the synchronous part is just kicking off both
loops immediately rather than waiting for the next timer fire.

### 5.4 Status accessors

All of `status()`, `currentOperation()`, `lastError()`, `lastSyncTime()`,
`hydrationTotal()`, `hydrationCompleted()`, `recentChanges()`, and
`warmupMode()` take `m_statusMutex` (`syncengine.cpp:59-99`,
`114-118`). They return copies so callers don't need to worry about
the mutex.

`recentChanges()` converts the internal `std::deque` to a `QVector`
inside the lock so that callers have a snapshot.

The mutator helpers `setStatus`, `setCurrentOp`, `setLastError`, and
`recordChange` also take the mutex (`syncengine.cpp:132-166`).
`setStatus` only emits `statusChanged` on an actual change, and it
releases the lock before emitting to avoid holding it across slots.
`setLastError` additionally forces `m_status = "error"` as a side
effect, which is how transient upload failures bubble up into the
Plasma widget.

### 5.5 `notifyDirty` and `requestHydration`

`notifyDirty(path)` is called from the FUSE write/close path
(`syncengine.cpp:123-127`). It just forwards to
`m_state->markDirty(path)`. The comment stresses that this is thread-
safe thanks to SyncState's internal mutex.

`requestHydration(path)` (`syncengine.cpp:129-170`) is the on-demand
download hook called from `op_open` when an un-hydrated file is touched.
It performs the following checks in order:

1. Bail out silently if the bridge is missing or not authenticated.
2. Look up the entry via `m_state->getEntry(path)`. If it's not a file,
   or is already hydrated, return.
3. If the entry has no `remoteDrivewsid`, log a warning and return —
   there is nothing to download (e.g. a file that was created locally
   and hasn't been uploaded yet).
4. Take `m_inflightMutex` and check `m_inflightHydrations`. If the path
   is already being downloaded the call is a no-op; otherwise the path
   is inserted into the set. This is the deduplication guarantee: two
   FUSE `open()`s arriving back-to-back for the same cold file will
   only trigger a single `downloadFile` request.
5. Build the destination path as `m_cacheRoot + path` and set
   `m_currentOp` to `"Downloading <filename>"`.
6. Dispatch `m_bridge->downloadFile(remoteDrivewsid, remoteDocwsid,
   local, cb)`. The callback removes the path from
   `m_inflightHydrations` under the mutex; on success it calls
   `m_state->markHydrated(path)` and records a `"download"` entry in the
   recent-change ring buffer; on failure it populates `lastError` with
   a human-readable `"Download failed: <name> — <err>"` message.

The call is fully asynchronous — `op_open` does not block waiting for
the download to finish. The next `op_read` either finds the mirror fully
populated, or it falls through to the zero-fill path (§7.5) while the
hydration continues in the background.

---

## 6. Sync engine state machine and tick flows

### 6.1 Status state machine

`m_status` is a plain string with these values:

```
initializing ──► idle ──► syncing ──► idle
                  │                     ▲
                  │                     │
                  └─► refreshing ───────┘
                  │
                  └─► error (via setLastError)
```

- **`initializing`** — only between construction and the end of
  `start()`. Set by the default-member-initializer `m_status =
  "initializing"` (`syncengine.h:73`).
- **`idle`** — set by `start()` once the timers are running, and by
  each of `onUploadTick`/`onRefreshTick` when they finish.
- **`syncing`** — set at the top of `onUploadTick` when there is at
  least one dirty entry (`syncengine.cpp:176`). Cleared back to `idle`
  at the end of the tick (`syncengine.cpp:279`).
- **`refreshing`** — set at the top of `onRefreshTick`
  (`syncengine.cpp:284`). Cleared back to `idle` inside the listChildren
  callback (`syncengine.cpp:313`).
- **`error`** — set by `setLastError` whenever a non-empty error message
  arrives (`syncengine.cpp:152-153`). The engine never transitions
  _out_ of `error` automatically; a subsequent successful operation
  simply overwrites `m_status` via `setStatus("idle")` at the end of
  its tick.

The `"standby"` value is **not** produced by `SyncEngine` itself; it is
produced by the D-Bus adaptor when there is no engine at all (see §9).

### 6.2 Recent-change ring buffer

`recordChange(path, action)` (`syncengine.cpp:156-166`):

- Stores only the file name (`QFileInfo(path).fileName()`), not the
  full path — the plasmoid only shows the leaf.
- Uses `QDateTime::currentDateTimeUtc().toString(Qt::ISODate)` as the
  timestamp — the widget is responsible for formatting.
- Pushes to the front of `m_recentChanges` and trims the deque to 10
  entries. This gives the "Recent activity" list in the plasmoid.

Currently recorded actions: `"delete"` (on successful remote delete,
`syncengine.cpp:304`), `"upload"` (on successful upload,
`syncengine.cpp:354`), and `"download"` (on successful hydration,
`syncengine.cpp:162`). mkdir success does not currently record a
change.

### 6.3 `onUploadTick()` and `uploadDirtyEntry()` — full walkthrough

`onUploadTick()` itself is deliberately thin
(`syncengine.cpp:369-386`). Its entire job is to pull the worklist and
dispatch each item to `uploadDirtyEntry()`:

1. **Pull the worklist.** `auto dirty = m_state->listDirty();`
2. **Short-circuit on empty.** If `dirty` is empty, just return — no
   status change, so the engine stays `idle`. This matters because the
   timer fires every 30 s regardless and we don't want a flicker to
   `syncing` on an empty tick.
3. **Transition to `syncing`** and log a `=== TICK START ===` marker
   with the count. Verbose logging is deliberate: uploads are the most
   error-prone flow in the daemon and production debugging depends on
   these lines.
4. **Iterate entries.** For each `DriveNode entry` call
   `uploadDirtyEntry(entry)`. Dispatch is synchronous but the work
   underneath is fully async; the tick method does not wait.
5. **End of tick.** Log `=== TICK END ===`. If both in-flight sets
   (`m_inflightUploads` and `m_inflightHydrations`) are empty the
   status flips back to `idle`; otherwise leave it alone — a later
   callback will flip it back when the last operation resolves. This
   avoids the old "flap to idle then back to syncing" glitch on
   multi-file ticks.

All the real logic lives in `uploadDirtyEntry(const DriveNode &entry)`
(`syncengine.cpp:276-367`). It starts by taking `m_inflightMutex` and
checking `m_inflightUploads`: if this path is already being pushed,
return immediately. Otherwise insert the path and continue. A local
`release` lambda — captured by all callbacks — removes the path from
the set on completion, so every code path below is guaranteed to
release its slot.

The three cases are then decided by inspecting the entry's flags:

#### 6.3.1 Tombstoned → delete remote
Condition: `entry.tombstone` (`syncengine.cpp:290-312`).

- If `remoteDrivewsid` is empty the entry never made it to iCloud in
  the first place; just call `m_state->removeSubtree(entry.path)` and
  release. No network call.
- Otherwise set `currentOp = "Deleting <name>"` and issue
  `m_bridge->deleteNode(remoteDrivewsid, cb)`. On success the callback
  calls `removeSubtree(path)` and `recordChange(path, "delete")`; on
  failure it sets `lastError`. Either way `release(path)` is called.

#### 6.3.2 Dirty folder without a remote ID → mkdir via `ensureParentRemote`
Condition: `entry.isFolder() && entry.remoteDrivewsid.isEmpty()`
(`syncengine.cpp:314-325`).

Calls `ensureParentRemote(entry.path, cb)` — passing the folder's own
path so the helper walks one level up to the grandparent and then
either adopts an existing remote folder or mkdir's this one. When the
callback returns a non-empty remote id it is stamped into the row via
`markClean(path, meta)`. On failure the entry stays dirty for the
next tick.

#### 6.3.3 Dirty file → upload via `ensureParentRemote`
Condition: `entry.isFile() && entry.dirty`
(`syncengine.cpp:327-364`).

Steps:
- Resolve the local path as `m_cacheRoot + entry.path`.
- If the mirror is missing, log a critical error, call
  `setLastError("Local cache missing: <path>")`, release, and return.
- Call `ensureParentRemote(entry.parentPath, cb)` to find (or create)
  the parent folder on iCloud. If the callback hands back an empty
  string the parent could not be established; set `lastError("No
  parent for <path>")` and release.
- Otherwise set `currentOp = "Uploading <name>"` and issue
  `m_bridge->uploadFile(parentRemoteId, localPath, fileName, cb)`. The
  inner callback is captured by value. On success it calls
  `markClean(path)` and `recordChange(path, "upload")`. On failure it
  calls `setLastError("Upload failed: <name> — <err>")` — note the em
  dash, which the plasmoid splits on for two-line error display.

#### 6.3.4 `ensureParentRemote(parentPath, cb)` — recursive parent resolution

Defined at `syncengine.cpp:208-274`. This helper replaces the old
"parent must already be in the DB" precondition and makes arbitrarily
deep new-folder trees uploadable in a single tick.

The algorithm walks up the virtual path until it reaches something
that is already known on iCloud, then walks back down creating folders
as it goes:

1. **Base case.** If `parentPath == "/"`, invoke `cb` immediately with
   the well-known root drivewsid `FOLDER::com.apple.CloudDocs::root`.
2. **Cached case.** Call `m_state->getEntry(parentPath)`. If the row
   exists and already has a non-empty `remoteDrivewsid`, invoke `cb`
   with that id — no network round trip.
3. **Recursive case.** Otherwise compute the grandparent path `gp`
   (via `QFileInfo(parentPath).path()`, defaulting to `/`) and the
   leaf folder name, then call `ensureParentRemote(gp, …)`
   recursively. When the grandparent's remote id `gpRemote` arrives:
   - Call `m_bridge->listChildren(gpRemote, …, gp)` to refresh the
     grandparent's listing. The extra `parentPath` argument is why
     `listChildren` now takes it (Part 3 §4.6). Each child comes back
     with its `path` fully qualified, so a simple
     `c.path == parentPath` comparison finds the folder if it already
     exists remotely.
   - **Found:** stamp the remote ids onto the local row via
     `upsertEntry` (creating it if missing, or patching
     `remoteDrivewsid`/`remoteDocwsid` if the row exists but is
     ID-less), then fire `cb` with that drivewsid.
   - **Not found:** call `m_bridge->mkdirRemote(gpRemote, name, cb2)`.
     On success re-list the grandparent to discover the new folder's
     drivewsid, upsert it, and fire `cb`. On any failure fire `cb`
     with an empty string so the caller can give up cleanly.

Because every hop either hits the DB cache or issues one listing plus
at most one mkdir, the worst-case cost for a brand-new N-deep path is
`O(N)` round trips. The happy path for an existing folder is a single
`getEntry` and zero network calls.

### 6.4 `onRefreshTick()` and `refreshFolder()` — recursive listing walk

`onRefreshTick()` (`syncengine.cpp:435-454`) is the periodic metadata
pull. It is a thin wrapper that just primes the recursive walker:

1. Bail out if `m_bridge` is null or not authenticated.
2. `setStatus("refreshing")` and
   `setCurrentOp("Refreshing remote metadata...")`.
3. Call `refreshFolder("FOLDER::com.apple.CloudDocs::root", "/", 3,
   done)`. The depth argument is fixed at 3 — each tick walks the
   root plus three levels beneath it, which covers the vast majority
   of real-world iCloud Drive layouts without flooding the API. The
   cap can be lifted at the call site without touching the walker.
4. The `done` callback stamps `m_lastSyncTime` (inside the status
   mutex) to "now" in ISO-8601 UTC, clears `currentOp`, sets `idle`,
   and explicitly emits `statusChanged()`. The explicit emit is there
   because `setStatus("idle")` might no-op if we were already `idle`
   when the last callback ran.

The interesting work lives in `refreshFolder(drivewsid, parentPath,
depth, done)` (`syncengine.cpp:388-433`):

1. Call `m_bridge->listChildren(drivewsid, cb, parentPath)`. The
   explicit `parentPath` argument is what lets the Python helper build
   correctly qualified child paths below root.
2. In the callback, iterate each remote `DriveNode` and merge it
   against the local DB:
   - Look up an existing row via `getEntryByRemoteId(remoteDrivewsid)`,
     falling back to `getEntry(node.path)` if the remote id isn't
     known yet.
   - **If not found:** brand-new entry. Set
     `node.hydrated = node.isFolder() || (node.size == 0)` (folders
     and empty files are "trivially hydrated" — there is nothing to
     download), set `node.syncedPath = node.path`, and
     `upsertEntry(node)`.
   - **If found and not locally dirty:** update metadata from the
     remote, but preserve the local `hydrated` flag and `localSha256`
     so a valid mirror is not invalidated by a metadata refresh, then
     `upsertEntry(node)`.
   - **If found and locally dirty:** leave the row alone, except that
     if the local row has no `remoteDrivewsid` yet, adopt the remote
     ids from the listing. Local edits otherwise win until the upload
     loop pushes them — the refresh does not fight with uploads.
   - Collect every folder child into a local `subfolders` vector of
     `<drivewsid, path>` pairs, *only* if `depth > 0`.
3. **Parallel descent.** If `subfolders` is empty, invoke `done` and
   return. Otherwise allocate a `std::shared_ptr<int> remaining =
   subfolders.size()` and, for each subfolder, recurse into
   `refreshFolder(child, path, depth - 1, cb)`. The per-child callback
   decrements `*remaining` and, when it hits zero, invokes the
   top-level `done`. All N subfolders are dispatched concurrently from
   the main thread, so the Python helper processes the requests with
   pipeline parallelism rather than sequentially.

The recursive design means each refresh tick produces a wave of
`list_children` RPCs bounded in depth but not in fan-out — a very
wide folder can still produce dozens of listings per tick. The
depth-3 cap keeps the aggregate bounded in practice.

### 6.5 Hydration progress counters

`m_hydrationTotal` and `m_hydrationCompleted` are exposed via the D-Bus
`HydrationTotal` / `HydrationCompleted` / `HydrationPercent` properties.
They are updated by the hydration worker code (not shown in the files
in scope here) and read via the mutex-protected `hydrationTotal()` /
`hydrationCompleted()` accessors (`syncengine.cpp:83-93`).

---

## 7. D-Bus interface `me.linuxicloud.Manager`

Declared entirely inline in `src/dbus/linuxiclouddbusadaptor.h`. The
adaptor lives at object path `/me/linuxicloud` on the session bus and
exposes a single interface, `me.linuxicloud.Manager`.

```cpp
class LinuxICloudDBusAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "me.linuxicloud.Manager")
    ...
};
```

The adaptor holds non-owning pointers to `SyncState *m_state`,
`SyncEngine *m_engine`, and `FuseMount *m_fuse`, plus the cached account
email, the refresh/upload intervals (for read-only exposure), and the
auth state (see §8).

The constructor calls `setAutoRelaySignals(true)` and connects
`SyncEngine::statusChanged` to its own `emitPropertiesChanged` slot
(`linuxiclouddbusadaptor.h:76-78`), which is how the plasmoid gets
push notifications for updated properties.

### 7.1 Properties (all read-only)

Every property is declared with `Q_PROPERTY(Type Name READ getter)`. The
getters live in the same header. They are all **null-safe**: if any of
`m_engine`, `m_state`, or `m_fuse` is null (see §9, standby mode), they
fall back to a sensible default without dereferencing.

| Property | Type | Getter source | Returns |
|---|---|---|---|
| `Status` | `QString` | `status()` `:82` | `m_engine->status()` or `"standby"` |
| `Connected` | `bool` | `connected()` `:83` | `m_engine && m_engine->status() != "error"` |
| `Mounted` | `bool` | `mounted()` `:84` | `m_fuse && m_fuse->isMounted()` |
| `AccountEmail` | `QString` | `accountEmail()` `:85` | Cached `m_email` (updated by `SaveConfig`) |
| `MountPoint` | `QString` | `mountPoint()` `:86` | `m_fuse->mountPoint()` or `""` |
| `Configured` | `bool` | `configured()` `:130` | `!m_email.isEmpty()` |
| `ConfigPath` | `QString` | `configPath()` `:131` | `~/.config/icloud-linux/config.json` |
| `TotalFiles` | `int` | `totalFiles()` `:88` | `m_state->countFiles()` or `0` |
| `TotalFolders` | `int` | `totalFolders()` `:89` | `m_state->countFolders()` or `0` |
| `PendingUpload` | `int` | `pendingUpload()` `:90` | `m_state->countPendingUpload()` or `0` |
| `PendingDownload` | `int` | `pendingDownload()` `:91` | `m_state->countPendingDownload()` or `0` |
| `PendingDelete` | `int` | `pendingDelete()` `:92` | `m_state->countPendingDelete()` or `0` |
| `HydrationTotal` | `int` | `hydrationTotal()` `:94` | `m_engine->hydrationTotal()` or `0` |
| `HydrationCompleted` | `int` | `hydrationCompleted()` `:95` | `m_engine->hydrationCompleted()` or `0` |
| `HydrationPercent` | `int` | `hydrationPercent()` `:96-99` | `completed * 100 / total`, or `100` if `total == 0` |
| `StorageUsedBytes` | `qlonglong` | `storageUsedBytes()` `:102` | `m_state->totalSizeBytes()` |
| `StorageTotalBytes` | `qlonglong` | `storageTotalBytes()` `:103` | Fixed `5 * 1024³` — the iCloud free-tier quota. Hard-coded until the helper exposes real quota, so the plasmoid can draw a "used / total" ring without an extra RPC. |
| `StorageUsedHuman` | `QString` | `storageUsedHuman()` `:104-109` | Human-formatted (`"B"`, `"KB"`, `"MB"`, `"GB"` with 1–2 decimals) |
| `LastSyncTime` | `QString` | `lastSyncTime()` `:110` | Engine's ISO-8601 timestamp |
| `CurrentOperation` | `QString` | `currentOperation()` `:111` | Engine's current op string |
| `LastError` | `QString` | `lastError()` `:112` | Engine's last error string |
| `RecentChanges` | `QString` | `recentChanges()` `:113-125` | **JSON** — see below |
| `WarmupMode` | `QString` | `warmupMode()` `:126` | Engine's warmup mode or `"background"` |
| `RefreshIntervalSeconds` | `int` | `refreshIntervalSeconds()` `:127` | Stashed from constructor |
| `UploadIntervalSeconds` | `int` | `uploadIntervalSeconds()` `:128` | Stashed from constructor |
| `DaemonVersion` | `QString` | `daemonVersion()` `:129` | Hard-coded `"0.1.0"` |
| `AuthStatus` | `QString` | `authStatus()` `:304` | `m_authStatus` (see §8) |
| `AuthError` | `QString` | `authError()` `:305` | `m_authError` |

#### 7.1.1 `RecentChanges` encoding

This property deliberately returns a JSON **string**, not a D-Bus
struct array, to keep the plasmoid (which calls `gdbus call` from QML
and parses the stdout) trivial. The format is a compact JSON array:

```json
[
  {"path":"notes.txt","action":"upload","time":"2026-04-10T12:34:56Z"},
  {"path":"old.md","action":"delete","time":"2026-04-10T12:30:01Z"}
]
```

Built by iterating the engine's `RecentChange` vector, serializing each
into a `QJsonObject`, and calling
`QJsonDocument(arr).toJson(QJsonDocument::Compact)`
(`linuxiclouddbusadaptor.h:113-125`). If the engine is null (standby),
the getter returns the literal string `"[]"`.

#### 7.1.2 Push notifications: `PropertiesChanged`

The adaptor emits the standard
`org.freedesktop.DBus.Properties.PropertiesChanged` signal via
`emitPropertiesChanged()` (`linuxiclouddbusadaptor.h:311-320`). Instead
of diffing properties, it emits a "changed" signal with an **empty**
changed-properties map and an **empty** invalidated list. That's a
deliberate choice: D-Bus clients that see `PropertiesChanged` with
empty payloads are expected to re-read whatever properties they care
about. The plasmoid uses this as a "dirty bell" and re-polls all
displayed fields in one batch, which keeps the signaling simple on the
daemon side.

`emitPropertiesChanged` is wired to `SyncEngine::statusChanged` in the
constructor, so every engine status transition prompts a re-read.

### 7.2 Methods

All methods are declared in `public slots:` blocks so they are exposed
over D-Bus automatically.

#### Fire-and-forget (`Q_NOREPLY`)

- **`ForceSync()`** (`:136`) — forwards to `m_engine->forceSync()`
  (§5.3). Null-safe.
- **`OpenMountFolder()`** (`:137-139`) — launches `xdg-open` on the
  mount point. Null-safe.
- **`ClearCache()`** (`:140-142`) — currently a placeholder; the
  comment notes that a real implementation will require a daemon
  restart. The slot is in place so the plasmoid button can be wired up
  ahead of time.
- **`SetWarmupMode(QString mode)`** (`:143`) — forwards to
  `m_engine->setWarmupMode(mode)`.
- **`RequestReauth()`** (`:144-146`) — placeholder for "credentials
  went stale, need user to re-enter password". The body is empty in
  the current code.

#### Methods returning a `QString`

- **`SaveConfig(QString username, QString password)`** (`:148-174`)
  Writes `~/.config/icloud-linux/config.json` with the user's
  credentials plus a full set of default paths and intervals:
  - `cache_dir` = `~/.cache/icloud-linux`
  - `cookie_dir` = `~/.config/icloud-linux/cookies`
  - `mount_point` = `~/iCloud`
  - `warmup_mode` = `"background"`
  - `upload_interval_seconds` = `30`
  - `refresh_interval_seconds` = `300`
  - `warmup_workers` = `1`
  - `helper_path` = `/usr/libexec/linuxicloud/icloud_helper.py`

  The file is created with `QFileDevice::ReadOwner |
  QFileDevice::WriteOwner` (mode `0600`) so the password is not
  world-readable. On success it updates the in-memory `m_email` and
  returns `"ok"`; on failure it returns `"Failed to write config"`.

  Note that `SaveConfig` only writes the file — it does **not**
  restart the sync engine. The daemon will pick up the new config on
  its next start. In practice the `AuthStart` flow (below) calls
  `SaveConfig` only after a successful authentication, so the written
  config is always known-good.

- **`AuthStart(QString username, QString password)`** (`:234-280`)
  and **`Submit2FA(QString code)`** (`:282-302`) — documented in §8.

### 7.3 Signals

The adaptor declares one private signal:

```cpp
signals:
    void propertiesChanged();
```

This is the adaptor's own Qt signal; `setAutoRelaySignals(true)` in the
constructor means it is automatically relayed onto the D-Bus interface.
In addition, `emitPropertiesChanged()` manually constructs a
`org.freedesktop.DBus.Properties.PropertiesChanged` signal and sends it
on the session bus (`linuxiclouddbusadaptor.h:313-319`) — that is the
signal the plasmoid actually subscribes to.

---

## 8. Authentication flow

The daemon supports three relevant auth states in addition to the
"everything is fine" state: fresh sign-in, two-factor-auth (2FA), and
Apple's older two-step-authentication (2SA). The D-Bus adaptor owns
this flow entirely; the `SyncEngine`'s `PythonBridge` is used for the
_sync_ path, not the auth path.

### 8.1 Why a separate persistent `QProcess`

The `SyncEngine` talks to pyicloud through a long-lived `PythonBridge`
subprocess that is started with the credentials already persisted in
`config.json`. That subprocess is not usable for initial sign-in for
two reasons:

1. **No credentials yet.** On first run there is no config, so the
   sync engine's bridge cannot even be spawned.
2. **Statefulness across `AuthStart` and `Submit2FA`.** Apple's 2FA
   flow requires that the 2FA code be submitted **through the same
   pyicloud session that initiated the sign-in**. The challenge state
   lives in Python-side objects on the helper process; if you kill the
   process between `AuthStart` and `Submit2FA`, pyicloud has no idea
   what challenge you're responding to.

The solution: the adaptor owns its own dedicated `QProcess *m_authProc`
(`linuxiclouddbusadaptor.h:179`) that is started on `AuthStart` and
kept alive until `Submit2FA` completes (or the flow fails). Only after
a fully successful authentication (including 2FA when required) is the
auth process killed and the config written.

### 8.2 Helper methods

- **`ensureAuthProc()`** (`:182-191`) — Idempotent. If `m_authProc` is
  already running, return. Otherwise `delete` any old process object,
  allocate a new `QProcess`, set `SeparateChannels`, and start
  `python3 /usr/libexec/linuxicloud/icloud_helper.py`. Waits up to
  5 seconds for the process to actually start.

- **`sendAuthCmd(method, params)`** (`:193-219`) — The NDJSON-over-pipe
  request/response wrapper. It:
  1. Calls `ensureAuthProc()`.
  2. Increments `m_authReqId` and builds `{"id":<n>,"method":<m>,
     "params":{...}}`.
  3. Writes the JSON followed by `\n` to stdin, waits up to 3 s for the
     bytes to flush.
  4. Waits up to 30 s for `readyRead` on stdout (2FA flows can take a
     while if the user waits for the code on a second device).
  5. Splits the received buffer on `\n`, parses each non-empty line as
     JSON, and returns the **last** valid JSON object. This handles
     the case where the helper emits log lines followed by the real
     response.

  On any failure, returns `{"error": "..."}` so the caller can branch
  uniformly.

- **`killAuthProc()`** (`:221-230`) — Graceful then hard shutdown:
  writes `{"id":0,"method":"quit"}\n`, waits 2 s for finish, `kill()`s
  if it is still running, then `delete`s the object and nulls
  `m_authProc`.

### 8.3 `AuthStart(username, password)`

(`linuxiclouddbusadaptor.h:234-280`.)

1. Set `m_authStatus = "authenticating"`, clear `m_authError`.
2. Call `killAuthProc()` unconditionally — any previous auth session
   is abandoned. Starts every call from a clean slate.
3. Create the cookie directory `~/.config/icloud-linux/cookies`.
4. Send `auth_start` with `{username, password, cookie_dir}`.
5. Branch on the response:
   - `error` → `m_authStatus = "error"`, stash the error string,
     `killAuthProc()`, return `"error:<msg>"`.
   - `result.status == "authenticated"` → happy path, no 2FA.
     `m_authStatus = "authenticated"`, call `SaveConfig(username,
     password)` to persist credentials, `killAuthProc()`, return
     `"authenticated"`.
   - `result.status == "2fa_required"` → `m_authStatus =
     "2fa_required"`, stash `m_pendingUser`/`m_pendingPass` for the
     follow-up, **do not kill** the process, return `"2fa_required"`.
     The comment on line 269 (`// DO NOT kill process — keep it alive
     for Submit2FA!`) is load-bearing.
   - `result.status == "2sa_required"` → same pattern for 2SA; state
     goes to `"2sa_required"`. (The follow-up method for 2SA is not
     yet implemented; currently Submit2FA is what the plasmoid calls
     for both flows.)
   - Anything else → `killAuthProc()` and return `"unknown:<status>"`.

### 8.4 `Submit2FA(code)`

(`linuxiclouddbusadaptor.h:282-302`.)

1. Set `m_authStatus = "verifying"`, clear `m_authError`.
2. Send `auth_2fa` with `{code}`. Because we did **not** kill the auth
   process in `AuthStart`, this goes to the **same** pyicloud session
   that issued the challenge.
3. On error, revert `m_authStatus` to `"2fa_required"` (so the user
   can try another code), set `m_authError`, return `"error:<msg>"`.
   Note that the auth process is **not** killed on 2FA error — the
   user can submit a different code against the same session.
4. On success, `m_authStatus = "authenticated"`, call
   `SaveConfig(m_pendingUser, m_pendingPass)`, `killAuthProc()`, and
   return `"authenticated"`.

### 8.5 Full state transition diagram

```
          not_authenticated
                  │
           AuthStart()
                  │
                  ▼
           authenticating
           │      │       │
           │      │       └──► error
           │      │              (AuthStart returns "error:...")
           │      │
           │      └──► authenticated  (no 2FA, config saved, proc killed)
           │
           └──► 2fa_required (or 2sa_required)
                  │  proc still running
                  │
             Submit2FA(code)
                  │
                  ▼
               verifying
               │      │
               │      └──► back to 2fa_required on wrong code
               │           (proc still running, user can retry)
               │
               └──► authenticated  (config saved, proc killed)
```

### 8.6 Cookie persistence across daemon restarts

Cookies written by pyicloud during `auth_start` live in
`~/.config/icloud-linux/cookies` — the same directory passed into
`auth_start` and also baked into `config.json` by `SaveConfig`. On
subsequent daemon starts, `PythonBridge` points pyicloud at the same
cookie directory, which is why `PythonBridge::isAuthenticated()` can
return `true` almost immediately and why `SyncEngine::start()` has a
fast-path for "bridge is already authenticated" (`syncengine.cpp:36`).

In practice this means:

- **First run:** plasmoid calls `AuthStart` → `Submit2FA` → `SaveConfig`
  writes credentials → daemon restarts and PythonBridge logs in
  interactively once, caching cookies.
- **Steady state:** daemon starts, PythonBridge picks up cookies,
  `authenticated` signal fires before `SyncEngine` is even constructed,
  the `onRefreshTick` fires from the 500 ms fast-path, and the user
  sees up-to-date status within a second of daemon start.
- **Cookie expiry:** pyicloud returns an auth failure on the next
  refresh, the engine transitions to `"error"`, and the plasmoid shows
  "Re-authentication required". The user presses a button that issues
  `AuthStart` again.

---

## 9. Standby mode

The adaptor is constructible with **null** `m_state`, `m_engine`, and
`m_fuse`, which is what happens when the daemon starts but there is no
saved config yet (so there is nothing to mount or sync). This is
called "standby mode" because the daemon is running, listening on
D-Bus, ready to accept an `AuthStart` call, but not doing any sync or
I/O work.

### 9.1 Null-safe getters

Every property getter in §7.1 checks its backing pointer before
dereferencing. The key one is `status()`:

```cpp
QString status() const {
    return m_engine ? m_engine->status() : QStringLiteral("standby");
}
```

(`linuxiclouddbusadaptor.h:82`). This is the **only** place in the
codebase that produces the string `"standby"` — the engine itself
never uses that value.

Other null-safe getters return conservative zeros or empty strings:

- `connected()` → `false` if no engine
- `mounted()` → `false` if no fuse
- `totalFiles()`, `totalFolders()`, `pendingUpload()`, etc. → `0`
- `storageUsedBytes()` → `0`, `storageUsedHuman()` → `"0 B"`
- `hydrationPercent()` → `100` (because total is 0, and the fallback
  at line 98 is `total > 0 ? ... : 100`)
- `recentChanges()` → `"[]"`
- `warmupMode()` → `"background"`
- `authStatus()` → `"not_authenticated"` (its default initializer,
  `linuxiclouddbusadaptor.h:330`)

### 9.2 How the widget detects standby

The plasmoid polls `Status` and compares it against the literal string
`"standby"`. When it matches, the widget hides the sync UI and shows a
sign-in prompt instead. From the widget's point of view there's no
special "I'm talking to an uninitialized daemon" mode — it's just one
more `Status` value.

After a successful `AuthStart`, the widget typically asks the user to
restart the daemon (so that it re-reads `config.json` and constructs
real `SyncState`/`SyncEngine`/`FuseMount` instances). On the next
start, `Status` will transition out of `"standby"` into
`"initializing"` and then `"idle"`.

---

## 10. Invariants and gotchas

A loose collection of things that are easy to break if you're editing
this code.

1. **The root `/` is not in `entries`.** Any code that needs the root's
   remote identity must use the well-known
   `FOLDER::com.apple.CloudDocs::root` string. `getEntry("/")` returns
   `nullopt`. The upload loop handles this at `syncengine.cpp:219-221`.
2. **`listChildren` hides tombstones, `listAll` does not.** Do not
   change this without auditing the FUSE layer, which relies on
   `listChildren` producing a tombstone-free view.
3. **`markTombstone` implicitly sets `dirty = 1`.** The upload loop's
   `listDirty` WHERE clause is `dirty = 1 OR tombstone = 1`, so in
   principle this double-guard is redundant — but the guarantee lets
   other queries (like `countPendingUpload`, which filters on
   `dirty = 1 AND tombstone = 0`) work correctly. Do not remove the
   `dirty = 1` from `markTombstone`.
4. **`upsertEntry` treats empty `syncedPath` as "use current path".**
   If you ever need to persist an intentionally empty `synced_path`,
   you'll have to add another sentinel.
5. **`renameTree` re-marks every descendant as `dirty = 1`.** The
   single `UPDATE … WHERE path LIKE ?` in §4.3.8 flips the dirty bit
   on every moved row, so a rename of a deep folder will produce a
   large upload tick. This is intentional — the remote nodes do not
   move automatically and each child has to be re-stitched to its new
   parent — but it means "rename a folder with 10k files" and "touch
   10k files" cost the same on the upload side.
6. **`setLastError("")` does not clear `m_status`.** Passing an empty
   string is a no-op on `m_status` (`syncengine.cpp:151-154`); the
   only way to transition out of `"error"` is another `setStatus` call
   from a successful tick.
7. **Upload callbacks run on the bridge's thread.** The closures
   passed into `m_bridge->uploadFile`, `m_bridge->deleteNode`, and
   `m_bridge->mkdirRemote` may be invoked from a non-main thread.
   They only touch `SyncState` (which is mutex-safe) and
   `setLastError`/`recordChange` (which take `m_statusMutex`), so they
   are safe — but adding any other work to these callbacks needs the
   same care.
8. **`SaveConfig` mode `0600`.** The password is written plaintext
   into `config.json`. That's a known, accepted tradeoff for v0.1 — a
   future version will use `libsecret` / kwallet. Do not remove the
   `setPermissions(ReadOwner | WriteOwner)` line without a replacement.
9. **Do not kill `m_authProc` between `AuthStart` and `Submit2FA`.**
   pyicloud's 2FA challenge state is held in memory in the helper.
   `AuthStart` deliberately skips `killAuthProc()` in the
   `2fa_required` and `2sa_required` branches; any refactor that
   unifies the "on exit, kill the process" paths must preserve that
   exception.
10. **The adaptor assumes `m_engine->statusChanged()` is emitted from
    the main thread.** It is — `setStatus` releases the lock before
    `emit` (`syncengine.cpp:137-139`), and the engine's ticks run on
    the main thread. `PropertiesChanged` is sent via
    `QDBusConnection::sessionBus().send(...)` which is also main-thread
    work. If any of this moves to a worker thread, `emitPropertiesChanged`
    will need to be queued.

---

*End of Part 2.*


---

# LinuxIcloud — Part 3: Python Helper, NDJSON Protocol, pyicloud Integration

This document describes the Python side of LinuxIcloud in full detail: the
NDJSON protocol spoken between the C++ daemon and the Python helper, the
`PythonBridge` class that owns the long-lived sync helper, the separate
auth subprocess used for interactive sign-in, and the way `pyicloud` is
wrapped inside `python/icloud_helper.py`.

It is a companion to Parts 1 (daemon architecture) and 2 (D-Bus, FUSE,
SyncEngine). Part 3 stays entirely on the Python bridge boundary.

---

## Table of contents

1. Why a Python bridge at all
2. Process topology (one daemon, two helpers)
3. NDJSON wire protocol
4. Method reference
5. Error categories and their meaning
6. `PythonBridge` C++ class
7. The auth subprocess in the D-Bus adaptor
8. pyicloud integration inside `icloud_helper.py`
9. Cookie persistence and silent restarts
10. Logging conventions
11. Worked examples (full NDJSON exchanges)
12. Failure modes and recovery
13. Extending the helper

---

## 1. Why a Python bridge at all

Apple's iCloud Drive API is a private, undocumented HTTP API fronted by
`p0*-drivews.icloud.com` endpoints. Authentication uses SRP-6a with an
Apple-specific anti-bot flow (`X-Apple-*` headers, GSA tokens, hardware
fingerprint cookies, 2FA trust tokens, webauthn-style device challenges).
The only maintained open-source implementation of all this is
[pyicloud](https://github.com/picklepete/pyicloud) in Python.

Rewriting SRP-6a plus Apple's anti-bot endpoints in C++ is impractical
and fragile: Apple changes fingerprint heuristics every few months, and
the Python library is where the community absorbs those changes. The
project therefore delegates every iCloud API call to a Python subprocess
and speaks a small JSON RPC over stdin/stdout.

Design constraints the protocol must satisfy:

- Must be bidirectional with request/response correlation (several sync
  workers can issue requests concurrently and responses can arrive out
  of order).
- Must be crash-recoverable: if the helper dies, the daemon restarts it
  and resumes; pending callbacks are failed with `bridge_crashed`.
- Must survive restarts of the whole daemon without forcing the user to
  re-do 2FA. This is solved by pyicloud's cookie jar, not by the
  protocol itself.
- Must keep a pyicloud session alive *across* the boundary between
  `AuthStart` (password submitted) and `Submit2FA` (6-digit code
  submitted) — hence the second, separate helper process owned by the
  D-Bus adaptor.

---

## 2. Process topology

At runtime there can be **two** `python3 icloud_helper.py` processes
simultaneously:

```
linuxicloud-daemon (C++)
├── SyncEngine
│   └── PythonBridge  ──spawn──▶  python3 icloud_helper.py  (long-lived)
│                                 ▲
│                                 │  NDJSON on stdin/stdout
│                                 │  (list_children, download, upload, ...)
│
└── LinuxICloudDBusAdaptor
    └── m_authProc    ──spawn──▶  python3 icloud_helper.py  (short-lived)
                                  ▲
                                  │  NDJSON, synchronous
                                  │  (auth_start, auth_2fa, quit)
```

The two processes are intentionally independent:

- The `PythonBridge` one is created by `SyncEngine` and only makes sense
  *after* the user has valid credentials in `config.json`. It is
  long-lived (days/weeks).
- The auth subprocess is created by the D-Bus adaptor the moment the
  user presses "Sign in" in the plasmoid. Its sole job is to hold a
  pyicloud session alive between the password submission and the 2FA
  code submission, which can be minutes apart. Once 2FA succeeds the
  cookies are persisted by pyicloud to `cookie_dir` and this process is
  killed. The long-lived `PythonBridge` can then be (re)started by
  `SyncEngine` and will pick up the trusted session silently.

This split is the reason the same NDJSON protocol has *two* callers in
the C++ tree.

---

## 3. NDJSON wire protocol

### 3.1 Framing

The protocol is **NDJSON** (newline-delimited JSON):

- Each message is a single JSON object.
- Each message is terminated by a single `\n` byte.
- Requests flow `daemon -> helper` on the helper's **stdin**.
- Responses flow `helper -> daemon` on the helper's **stdout**.
- The helper's **stderr** is reserved for logs and must not be parsed.
- Empty lines are skipped by both sides.
- Messages are encoded with `ensure_ascii=False` (Python side,
  `icloud_helper.py:27`) and `QJsonDocument::Compact` (C++ side,
  `pythonbridge.cpp:118`), i.e. no pretty-printing, no BOM.

On the C++ side, `PythonBridge::onReadyRead` (`pythonbridge.cpp:123-147`)
buffers incoming bytes in `m_readBuffer`, splits on `\n`, trims empty
lines, and parses each line independently so that partial reads are
tolerated.

On the Python side, `main()` (`icloud_helper.py:390-418`) uses
`for line in sys.stdin`, which naturally yields one JSON object per
line.

### 3.2 Request shape

```json
{"id": <int>, "method": "<name>", "params": { ... }}
```

- `id`: non-zero positive integer chosen by the daemon. `PythonBridge`
  uses `m_nextId++` starting from 1 (`pythonbridge.h:67`). The adaptor
  auth subprocess uses a separate counter `m_authReqId`
  (`linuxiclouddbusadaptor.h:180`).
- `method`: name of one of the handlers registered in `HANDLERS`
  (`icloud_helper.py:374-387`). Unknown names return
  `unknown_method: <name>`.
- `params`: optional object. Missing keys default to sensible values
  via `.get()` in each handler.

The special request `{"id":0,"method":"quit"}` is used by both the
`PythonBridge::stop()` (`pythonbridge.cpp:36`) and the adaptor's
`killAuthProc()` (`linuxiclouddbusadaptor.h:223`) to shut the helper
down cleanly. The helper replies with `"bye"` and breaks its main loop
(`icloud_helper.py:405-407`).

### 3.3 Response shape

Success:

```json
{"id": <int>, "result": <any JSON value>}
```

Failure:

```json
{"id": <int>, "error": "<category>:<human message>"}
```

Exactly one of `result` / `error` is present. This is enforced by
`respond()` (`icloud_helper.py:21-28`): if `error` is truthy it writes
`error`, otherwise it writes `result` (defaulting to the string `"ok"`
if no result was given).

`result` is typed per method. It can be:

- an object (e.g. `{"status": "authenticated"}`),
- an array (e.g. the list returned by `list_children`),
- a plain string (e.g. `"uploaded"`, `"deleted"`, `"created"`,
  `"renamed"`, `"bye"`),
- or `"ok"` implicitly when the handler did not provide one.

The daemon correlates replies by `id`. `PythonBridge::handleResponse`
(`pythonbridge.cpp:149-168`) looks up the pending callback in
`m_callbacks`, erases it, and invokes it with the full response object.
If no callback is registered for the id, the message is logged as
`[PyBridge.recv] No callback for id=`. The adaptor auth path does not
use ids at all — it expects exactly one reply per request because it
uses a synchronous `waitForReadyRead()`.

### 3.4 Ordering and concurrency

`PythonBridge` may have many in-flight requests. The helper is
**single-threaded**: it reads one line from stdin, dispatches the
handler, writes one line to stdout, and reads the next. So from the
daemon's point of view responses arrive strictly in the order requests
were issued. The `id` correlation exists so that the C++ side does not
need to care about ordering at all — it just calls the callback whose
id matches.

Concurrent *physical* writes to the helper's stdin are not a concern
because `PythonBridge::sendRequest` is always called on the same thread
(the Qt main thread). `m_callbacks` is therefore a plain `QHash` with
no locking.

### 3.5 End of stream

If the helper dies, `QProcess::finished` fires, `onProcessFinished`
(`pythonbridge.cpp:170-189`) logs `=== PROCESS DIED ===`, drains
stderr, clears `m_authenticated`, emits `bridgeStopped`, and fails
every pending callback with `{"error": "bridge_crashed"}`. The next
public API call will transparently restart the helper through
`ensureProcess()` (`pythonbridge.cpp:50-109`).

---

## 4. Method reference

All methods are registered in `HANDLERS` at `icloud_helper.py:374-387`.

### 4.1 `auth_start`

Start or resume a pyicloud session. Also aliased as `init`
(`icloud_helper.py:375`) for backwards compatibility with the first
revision of the daemon, which sent `{"method":"init"}` on startup.
Implementation: `handle_auth_start` (`icloud_helper.py:33-84`).

Params:

| key          | type   | required | notes                                    |
|--------------|--------|----------|------------------------------------------|
| `username`   | string | yes      | Apple ID email                           |
| `password`   | string | yes      | App-specific or account password         |
| `cookie_dir` | string | no       | Directory for pyicloud's cookie jar      |

If `cookie_dir` is provided the helper creates it with
`os.makedirs(cookie_dir, exist_ok=True)` (`icloud_helper.py:44`) and
passes it to `PyiCloudService(..., cookie_directory=cookie_dir)`.

Result — one of:

```json
{"status": "authenticated"}
{"status": "2fa_required"}
{"status": "2sa_required", "devices": [{"index": 0, "name": "...", "type": "..."}]}
```

On failure the error category is one of `invalid_credentials`,
`network_error`, `server_error`, or `auth_error` — see section 5.

### 4.2 `auth_2fa`

Submit a 6-digit 2FA code to an existing session. Implementation:
`handle_auth_2fa` (`icloud_helper.py:87-115`).

Params:

| key    | type   | required | notes            |
|--------|--------|----------|------------------|
| `code` | string | yes      | exactly 6 digits |

Pre-validation: the code is stripped and checked with
`len(code) != 6 or not code.isdigit()` before being sent to Apple.
Invalid input returns `invalid_code: must be 6 digits` without
burning a real attempt against Apple.

On acceptance the helper calls `api.trust_session()` (wrapped in
`try/except`, non-fatal on failure — `icloud_helper.py:108-113`) so
that future sessions can skip 2FA.

Result: `{"status": "authenticated"}` on success.

### 4.3 `auth_2sa_select`

Two-step authentication (the older Apple flow still used on some
accounts). Picks a device to receive the verification code.
Implementation: `handle_auth_2sa_select` (`icloud_helper.py:118-133`).

Params:

| key             | type | required | notes                              |
|-----------------|------|----------|------------------------------------|
| `device_index`  | int  | yes      | index into `devices` from `auth_start` |

Result: `{"status": "code_sent"}`.

Errors: `no_session`, `invalid_device`, `send_code_error`.

### 4.4 `auth_2sa_verify`

Verify the 2SA code on the chosen device. Implementation:
`handle_auth_2sa_verify` (`icloud_helper.py:136-159`).

Params: `device_index` (int), `code` (string).

Result: `{"status": "authenticated"}`.

Errors: `no_session`, `invalid_device`, `validation_error`,
`invalid_code`.

### 4.5 `auth_status`

Cheap introspection of the current session. Implementation:
`handle_auth_status` (`icloud_helper.py:162-172`).

Params: none.

Result — one of:

```json
{"status": "not_authenticated"}
{"status": "2fa_pending"}
{"status": "2sa_pending"}
{"status": "authenticated"}
```

### 4.6 `list_children`

Enumerate the children of a drive node. Implementation:
`handle_list_children` (`icloud_helper.py:177-231`).

Params:

| key            | type   | required | default                                    |
|----------------|--------|----------|--------------------------------------------|
| `drivewsid`    | string | no       | `FOLDER::com.apple.CloudDocs::root`        |
| `parent_path`  | string | no       | `/`                                        |

Resolution goes exclusively through `_find_node(drivewsid)`
(`icloud_helper.py:186`). That helper (see §8.4) special-cases the
root drivewsid by returning `api.drive.root` directly, and for any
other id calls `api.drive._get_node_data(drivewsid)`. The old path of
`api.drive[drivewsid]` is no longer used because it fails for any
node that pyicloud has not yet cached — which is always true the first
time the recursive refresh walker (Part 2 §6.4) descends into a
subfolder. If `_find_node` returns `None` the method responds with
`node_not_found`.

`api.drive._get_node_data` returns a raw JSON dict rather than a
`DriveNode` instance, so the handler detects that case and wraps it:

```python
if isinstance(node, dict):
    from pyicloud.services.drive import DriveNode
    node = DriveNode(api.drive, node)
```

(`icloud_helper.py:194-196`.) After wrapping, the rest of the handler
treats every node uniformly.

If `drivewsid == "FOLDER::com.apple.CloudDocs::root"` the handler
force-resets `parent_path` to `"/"` regardless of what the caller
passed — the root is always rooted at `/`, and this guards against a
bogus `parent_path` poisoning the path-building loop below.

`node.get_children(force=True)` bypasses pyicloud's internal cache so
that every sync tick sees fresh data from Apple. This matters because
another device may have changed the Drive.

For each child the handler builds a JSON object containing:

- `path`: POSIX path built from `parent_path + name`. The root case
  produces `/<name>`; non-root produces `<parent>/<name>` with a
  single slash (`icloud_helper.py:201-204`).
- `parent_path`: echoed back for the daemon's convenience.
- `drivewsid`: from `child.data["drivewsid"]`.
- `docwsid`: from `child.data["docwsid"]` (empty for folders).
- `name`: `child.name`.
- `type`: `"folder"` or `"file"`, see folder detection below.
- `size`: integer bytes, coerced from `getattr(child, "size", 0)`.
- `etag`: from `child.data["etag"]`, used by the daemon to detect
  remote changes.
- `zone`: iCloud zone id from `child.data["zone"]`.
- `mtime`: seconds since epoch. `child.date_modified` is a
  `datetime.datetime`; the helper converts it via `.timestamp()` and
  `int()` (`icloud_helper.py:221-225`). If missing, `mtime` is `0`.

**Folder detection**: pyicloud is inconsistent about `child.type`.
The helper treats a child as a folder if either

```python
str(child.type).lower() == "folder"
```

or

```python
child.data["drivewsid"].startswith("FOLDER::")
```

(`icloud_helper.py:206-208`). The `FOLDER::` prefix is a reliable
Apple-side marker that survives cases where `child.type` is empty or
a private placeholder.

Result: a JSON array of those objects. An empty folder returns `[]`.

### 4.7 `download`

Stream a file from iCloud to disk. Implementation: `handle_download`
(`icloud_helper.py:234-256`).

Params:

| key          | type   | required | notes                        |
|--------------|--------|----------|------------------------------|
| `drivewsid`  | string | yes      | file node id                 |
| `docwsid`    | string | no       | sent by C++ but not used     |
| `dest_path`  | string | yes      | absolute local path          |

Behaviour:

1. Resolve the node with `_find_node(drivewsid)`. Return
   `node_not_found` if missing.
2. Call `node.open(stream=True)` — returns a requests-style
   streaming response.
3. `os.makedirs(os.path.dirname(dest), exist_ok=True)` — create the
   destination directory if needed.
4. Write chunks of 256 KiB into `dest + ".tmp"`.
5. `os.replace(tmp, dest)` — atomic rename so partial downloads never
   leave a truncated target.

Result: `{"path": "<dest>", "size": <int bytes>}`.

### 4.8 `upload`

Upload a local file into a drive folder. Implementation:
`handle_upload` (`icloud_helper.py:259-308`). This handler is the most
heavily logged because it is the flow most likely to fail in subtle
ways (parent missing, file vanished, pyicloud rejecting the upload).

Params:

| key                | type   | required | notes                           |
|--------------------|--------|----------|---------------------------------|
| `parent_drivewsid` | string | yes      | destination folder drivewsid    |
| `local_path`       | string | yes      | absolute path to source file    |
| `file_name`        | string | yes      | name to use on the server       |

Behaviour:

1. Verify the local file exists (`os.path.exists`). Otherwise return
   `local_file_missing: <path>`.
2. Log the file size.
3. Resolve the parent via `_find_node(parent_id)`; return
   `parent_not_found` on failure.
4. Read the file fully into memory as `bytes`, wrap it in
   `io.BytesIO`, and set `data.name = file_name`. pyicloud uses
   `data.name` as the server-side filename and ignores any other
   indication.
5. Call `parent.upload(data)`.

Result: the literal string `"uploaded"`.

The reason the file is fully read into memory rather than streamed is
that pyicloud's `DriveNode.upload` internally uses `requests` with a
`files=` multipart dict, which will `.seek(0)` the object and expects
`.read()` to work — a plain file handle also works but `BytesIO`
avoids tripping over sockets that buffer across retries.

### 4.9 `delete`

Implementation: `handle_delete` (`icloud_helper.py:311-322`).

Params: `drivewsid`.

Behaviour: `_find_node(drivewsid).delete()`. If the node cannot be
found, the helper silently responds `"deleted"` without raising —
this is deliberate so that local-delete → remote-delete races do not
leave the daemon stuck re-sending the request.

Result: `"deleted"`.

### 4.10 `mkdir`

Implementation: `handle_mkdir` (`icloud_helper.py:325-338`).

Params:

| key                | type   | required |
|--------------------|--------|----------|
| `parent_drivewsid` | string | yes      |
| `name`             | string | yes      |

Behaviour: `_find_node(parent_drivewsid).mkdir(name)`.

Result: `"created"`. Errors: `parent_not_found`, or whatever pyicloud
raises wrapped as a bare message.

### 4.11 `rename`

Implementation: `handle_rename` (`icloud_helper.py:341-352`).

Params:

| key         | type   | required | notes                       |
|-------------|--------|----------|-----------------------------|
| `drivewsid` | string | yes      | node to rename              |
| `name`      | string | yes      | new name (not a full path)  |

Behaviour: `_find_node(drivewsid).rename(name)`. Silent if the node
is gone. Result: `"renamed"`.

### 4.12 `quit`

Not in `HANDLERS`; handled directly by `main()`
(`icloud_helper.py:405-407`). Replies `"bye"` and breaks the loop.

---

## 5. Error categories

Errors use the convention `"<category>: <human message>"`. The C++
side does not parse the message; it only looks for the `error` key's
presence in `handleResponse` and, as a heuristic, scans the string
for the substring `auth` to decide whether to emit `authRequired()`
(`pythonbridge.cpp:164-167`).

| Prefix               | Where raised                                   | Meaning                                                                 |
|----------------------|------------------------------------------------|-------------------------------------------------------------------------|
| `invalid_credentials:` | `handle_auth_start:40, 64`                   | Username/password empty or rejected with a FailedLogin/401 from Apple. |
| `network_error:`     | `handle_auth_start:57`                         | `ConnectionError`/`Timeout`/`connection` in the exception.             |
| `server_error:`      | `handle_auth_start:54, 62`                     | Apple returned 500/502/503 or the literal "Temporarily Unavailable". Retry in a minute. |
| `auth_error:`        | `handle_auth_start:66`                         | Any other pyicloud auth exception — fallthrough.                       |
| `no_session:`        | `handle_auth_2fa:90`, `handle_auth_2sa_*:121,139` | `auth_*` method called before `auth_start`, i.e. `api` is still `None`. |
| `invalid_code:`      | `handle_auth_2fa:95, 105`, `handle_auth_2sa_verify:156` | Code wrong length, non-digit, or rejected by Apple.                    |
| `invalid_device:`    | `handle_auth_2sa_select:128`, `handle_auth_2sa_verify:148` | 2SA device index out of range.                                         |
| `send_code_error:`   | `handle_auth_2sa_select:133`                   | Apple refused to send the verification code.                           |
| `validation_error:`  | `handle_auth_2fa:101`, `handle_auth_2sa_verify:152` | pyicloud raised while validating the code (distinct from Apple saying "no"). |
| `not_authenticated`  | `handle_list_children:180`, `handle_download:237`, `handle_upload:264`, `handle_delete:314`, `handle_mkdir:327`, `handle_rename:344` | Drive operation attempted before a successful `auth_start` + (optionally) `auth_2fa`. |
| `node_not_found`     | `handle_list_children:192`, `handle_download:244` | `_find_node` returned `None` for the given drivewsid.                  |
| `parent_not_found`   | `handle_upload:285`, `handle_mkdir:333`        | Upload/mkdir target folder does not resolve.                           |
| `local_file_missing:` | `handle_upload:274`                           | Source file for upload does not exist on disk.                         |
| `internal_error:`    | `main:414`                                     | Handler raised an unexpected exception; the full traceback is included. |
| `unknown_method:`    | `main:416`                                     | No handler registered for the method.                                  |
| `bridge_crashed`     | `pythonbridge.cpp:186`                         | Synthesised by C++ when the helper process dies with pending callbacks. |
| `timeout`            | `linuxiclouddbusadaptor.h:207`                 | Auth subprocess did not respond within 30s of `waitForReadyRead`.      |
| `helper not running` | `linuxiclouddbusadaptor.h:196`                 | Auth subprocess failed to start.                                       |

Notes on the detection logic in `handle_auth_start` (lines 49-67):

```python
except Exception as e:
    msg = str(e)
    ename = type(e).__name__
    if "503" in msg or "502" in msg or "500" in msg or "Temporarily Unavailable" in msg:
        respond(req_id, error="server_error: ...")
        return
    if "ConnectionError" in ename or "Timeout" in ename or "connection" in msg.lower():
        respond(req_id, error=f"network_error: {msg}")
        return
    if "FailedLogin" in ename or "401" in msg:
        if "srp" in msg.lower() and ("503" in msg or "502" in msg or "Unavailable" in msg):
            respond(req_id, error="server_error: Apple servers busy. Try again later.")
        else:
            respond(req_id, error="invalid_credentials: Wrong Apple ID or password")
        return
    respond(req_id, error=f"auth_error: {msg}")
```

The nested 503-inside-FailedLogin check exists because pyicloud
sometimes wraps a 503 from Apple's SRP endpoint as a generic
`PyiCloudFailedLoginException`. Without the inner check the user
would see "wrong password" when in fact Apple's servers were down.

---

## 6. `PythonBridge` C++ class

`src/sync/pythonbridge.h` and `src/sync/pythonbridge.cpp`.

### 6.1 Construction

```cpp
PythonBridge(const QString &helperPath,
             const QString &username,
             const QString &password,
             const QString &cookieDir,
             QObject *parent = nullptr);
```

The constructor only stores the parameters; it does *not* start the
process. Call `start()` explicitly so that `SyncEngine` controls the
lifecycle. `pythonbridge.cpp:10-21`.

Destructor calls `stop()`. `pythonbridge.cpp:23-26`.

### 6.2 `start` / `stop` / `ensureProcess`

- `start()` — delegates to `ensureProcess()`. `pythonbridge.cpp:28-31`.
- `stop()` — writes `{"id":0,"method":"quit"}\n`, waits up to 3 s for
  the process to exit, `kill()` if it did not, `delete m_process`,
  `m_process = nullptr`. `pythonbridge.cpp:33-43`.
- `ensureProcess()` — idempotent starter. `pythonbridge.cpp:50-109`.

`ensureProcess()` behaviour in detail:

1. If `m_process` already running, return.
2. Otherwise `delete` any stale `QProcess` (the previous one may have
   died).
3. Create a new `QProcess`, set `SeparateChannels` so stderr stays
   separate (the helper uses stderr for logs).
4. Connect `readyReadStandardOutput -> onReadyRead` and `finished ->
   onProcessFinished`.
5. `python3 <m_helperPath>` via `start()`, then `waitForStarted(5000)`.
6. On start failure: `qCritical()`, emit `bridgeError`, return.
7. Otherwise immediately enqueue an `auth_start` request with
   username/password/cookie_dir from the constructor. The callback:
   - On `error` — `m_authenticated = false`, emit `authRequired` and
     `bridgeError`.
   - On `status == "authenticated"` — `m_authenticated = true`, emit
     `authenticated`.
   - On any other status (`2fa_required`/`2sa_required`) —
     `m_authenticated = false`, emit `authRequired`. The daemon
     cannot complete interactive 2FA from this process; it is the
     plasmoid's auth subprocess that handles that.
8. Emit `bridgeStarted`.

This implements the **silent restart** pattern: if the user has
authenticated once via the plasmoid and the cookies are still valid,
`PyiCloudService(..., cookie_directory=...)` inside the helper
returns `requires_2fa == False` immediately and the daemon flips to
`authenticated` without any user interaction. Comment at
`pythonbridge.cpp:72-74` spells this out.

### 6.3 `sendRequest`

```cpp
void PythonBridge::sendRequest(const QJsonObject &request)
```

Writes `QJsonDocument(request).toJson(Compact) + "\n"` to the
process's stdin. Logs every send at INFO level as
`[PyBridge.send] >>> ...`. If the process is not running, logs a
critical error and silently drops the request (caller never learns) —
this is a known rough edge: a pending callback leak is possible here
if the caller does not also handle the `bridgeStopped` signal.
`pythonbridge.cpp:111-121`.

### 6.4 `onReadyRead` — NDJSON line assembler

```cpp
void PythonBridge::onReadyRead()
{
    m_readBuffer += m_process->readAllStandardOutput();

    while (true) {
        int idx = m_readBuffer.indexOf('\n');
        if (idx < 0)
            break;

        QByteArray line = m_readBuffer.left(idx);
        m_readBuffer = m_readBuffer.mid(idx + 1);

        if (line.trimmed().isEmpty())
            continue;

        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error != QJsonParseError::NoError) {
            qWarning() << "Bridge JSON parse error:" << err.errorString();
            continue;
        }

        handleResponse(doc.object());
    }
}
```

Key points:

- Bytes are appended to a persistent `m_readBuffer` so that partial
  lines between reads are tolerated.
- The loop consumes every complete line available; if half a line
  remains it stays in the buffer until the next read.
- Parse errors do not abort the loop — the offending line is dropped
  and the next one is tried. This matters because any stderr that
  accidentally leaks into stdout (currently impossible because
  `SeparateChannels` is set, but defensive programming) would
  otherwise hang the daemon.

`pythonbridge.cpp:123-147`.

### 6.5 `handleResponse`

```cpp
void PythonBridge::handleResponse(const QJsonObject &response)
{
    int id = response.value("id").toInt();
    qInfo() << "[PyBridge.recv] <<<" << ...;

    auto it = m_callbacks.find(id);
    if (it != m_callbacks.end()) {
        auto cb = it.value();
        m_callbacks.erase(it);
        cb(response);
    } else {
        qWarning() << "[PyBridge.recv] No callback for id=" << id;
    }

    if (response.value("error").toString().contains("auth", Qt::CaseInsensitive)) {
        emit authRequired();
    }
}
```

The callback is erased *before* invocation so that re-entrant calls
cannot see a stale entry. The `authRequired` heuristic fires on any
error whose message contains the substring `auth` (case-insensitive),
which catches `not_authenticated`, `auth_error`, and `no_session`.

`pythonbridge.cpp:149-168`.

### 6.6 `onProcessFinished`

On unexpected exit:

1. `qCritical()` with exit code and status.
2. Drain stderr (still available on the dying `QProcess`) and log it
   — this is the only way to surface Python tracebacks that were
   written to stderr right before the crash.
3. `m_authenticated = false`.
4. Emit `bridgeStopped`.
5. Copy `m_callbacks`, clear it, then for each copied callback invoke
   with `{"error": "bridge_crashed"}`. The copy-before-clear is
   essential: a callback might synchronously call back into the
   bridge, triggering `ensureProcess()` which queues a new auth —
   that new entry must not be wiped.

`pythonbridge.cpp:170-189`.

### 6.7 Public async API

All methods follow the same pattern:

1. `ensureProcess()` — guarantees the helper is running, transparently
   restarting it if it crashed.
2. Allocate `id = m_nextId++`.
3. Build the request JSON.
4. Register the callback in `m_callbacks[id]`.
5. `sendRequest(req)`.

The public callback types are simple:

```cpp
using NodeCallback = std::function<void(QVector<DriveNode>)>;
using BoolCallback = std::function<void(bool, const QString &error)>;
using DataCallback = std::function<void(const QByteArray &data)>; // declared but unused
```

`BoolCallback` is used by almost every method; the callback simply
checks `!resp.contains("error")` and forwards the error string.
`listChildren` parses `resp["result"]` as an array and converts each
element via `DriveNode::fromJson(...)` before handing to the caller.

`listChildren` has a third, optional argument besides the drivewsid
and the callback: `const QString &parentPath = "/"`. It is forwarded
to the helper as the `parent_path` param so the helper can build
fully-qualified child paths (§4.6). The default of `/` is correct for
the root listing; every other caller inside `SyncEngine` now passes
the actual parent path. The signature lives at `pythonbridge.h:36-37`
and the implementation at `pythonbridge.cpp:207-228`.

The `authenticate(BoolCallback)` method
(`pythonbridge.cpp:193-205`) is a legacy entry point: it sends a bare
`{"method":"auth"}` with no params, which the helper does not
implement. It is kept for API symmetry but the real auth happens
automatically inside `ensureProcess()`.

---

## 7. The auth subprocess in the D-Bus adaptor

`src/dbus/linuxiclouddbusadaptor.h`. The adaptor owns a **second**
`QProcess *m_authProc` (`linuxiclouddbusadaptor.h:179`) used only
during interactive sign-in from the plasmoid.

### 7.1 Why a second process

`PythonBridge` lives inside `SyncEngine`. `SyncEngine` is only
constructed after `config.json` contains valid credentials (username
+ password). On a fresh install those fields are empty, so
`SyncEngine` does not exist yet, so `PythonBridge` does not exist
yet, so there is no helper for the plasmoid to talk to. The adaptor
therefore spawns its own.

Even on a reconfigured system this separation is valuable: the auth
flow needs to keep a pyicloud session alive *between* two D-Bus
calls from the plasmoid:

1. `AuthStart(username, password)` — may return `2fa_required`.
2. User reads the code from their iPhone, types it in.
3. `Submit2FA(code)` — minutes later.

The pyicloud `api` object is a Python global inside the helper
process (`icloud_helper.py:18`). It exists for as long as the
process lives, and dies with it. So if the adaptor killed the helper
after step 1, the helper in step 3 would have a fresh `api = None`
and reject the code with `no_session`.

Hence `AuthStart` does **not** kill the auth process on the
`2fa_required` / `2sa_required` paths:

```cpp
} else if (status == "2fa_required") {
    m_authStatus = "2fa_required";
    m_pendingUser = username;
    m_pendingPass = password;
    // DO NOT kill process — keep it alive for Submit2FA!
    return "2fa_required";
}
```

`linuxiclouddbusadaptor.h:265-270`.

### 7.2 `ensureAuthProc`

```cpp
void ensureAuthProc() {
    if (m_authProc && m_authProc->state() == QProcess::Running)
        return;
    delete m_authProc;
    m_authProc = new QProcess(parent());
    m_authProc->setProcessChannelMode(QProcess::SeparateChannels);
    m_authProc->start("python3",
        {"/usr/libexec/linuxicloud/icloud_helper.py"});
    m_authProc->waitForStarted(5000);
}
```

Unlike `PythonBridge::ensureProcess`, this one:

- Hard-codes the helper path at `/usr/libexec/linuxicloud/
  icloud_helper.py`.
- Does **not** send any `auth_start` on startup — the caller
  (`AuthStart`) will send it next.
- Does not hook up `readyRead` signals. All I/O is synchronous via
  `sendAuthCmd`.

`linuxiclouddbusadaptor.h:182-191`.

### 7.3 `sendAuthCmd`

```cpp
QJsonObject sendAuthCmd(const QString &method, const QJsonObject &params) {
    ensureAuthProc();
    if (!m_authProc || m_authProc->state() != QProcess::Running)
        return {{"error", "helper not running"}};

    m_authReqId++;
    QJsonObject req;
    req["id"] = m_authReqId;
    req["method"] = method;
    req["params"] = params;
    m_authProc->write(QJsonDocument(req).toJson(Compact) + "\n");
    m_authProc->waitForBytesWritten(3000);

    if (!m_authProc->waitForReadyRead(30000))
        return {{"error", "timeout"}};

    QByteArray raw = m_authProc->readAllStandardOutput();
    QJsonObject resp;
    for (const QByteArray &line : raw.split('\n')) {
        if (line.trimmed().isEmpty()) continue;
        QJsonDocument doc = QJsonDocument::fromJson(line);
        if (doc.isObject()) resp = doc.object();
    }
    return resp;
}
```

This is intentionally synchronous. The D-Bus call from the plasmoid
is itself a blocking RPC — the plasmoid pops a spinner and waits.
`waitForReadyRead(30000)` gives Apple 30 s to respond to the SRP
exchange, which is comfortably more than needed in practice.

Note the "take the last non-empty line" pattern
(`linuxiclouddbusadaptor.h:212-217`). A single `readAllStandardOutput`
may in theory return multiple lines if the helper wrote more than one
before the C++ side was scheduled; the loop picks the last parseable
object. In practice the helper writes exactly one response per
request, so the loop runs once.

`linuxiclouddbusadaptor.h:193-219`.

### 7.4 `killAuthProc`

```cpp
void killAuthProc() {
    if (m_authProc) {
        m_authProc->write("{\"id\":0,\"method\":\"quit\"}\n");
        m_authProc->waitForFinished(2000);
        if (m_authProc->state() != QProcess::NotRunning)
            m_authProc->kill();
        delete m_authProc;
        m_authProc = nullptr;
    }
}
```

Same shutdown dance as `PythonBridge::stop` but with a shorter
timeout (2 s) because the helper is idle after a successful auth
flow. `linuxiclouddbusadaptor.h:221-230`.

### 7.5 `AuthStart`

`linuxiclouddbusadaptor.h:234-280`.

```cpp
QString AuthStart(const QString &username, const QString &password) {
    m_authStatus = "authenticating";
    m_authError.clear();

    killAuthProc();  // start fresh

    QString cookieDir = QDir::homePath() + "/.config/icloud-linux/cookies";
    QDir().mkpath(cookieDir);

    QJsonObject resp = sendAuthCmd("auth_start", {
        {"username", username},
        {"password", password},
        {"cookie_dir", cookieDir},
    });

    if (resp.contains("error")) {
        m_authStatus = "error";
        m_authError = resp["error"].toString();
        killAuthProc();
        return "error:" + m_authError;
    }

    QString status = resp["result"].toObject()["status"].toString();

    if (status == "authenticated") {
        m_authStatus = "authenticated";
        SaveConfig(username, password);
        killAuthProc();                  // no 2FA needed → dispose
        return "authenticated";
    } else if (status == "2fa_required") {
        m_authStatus = "2fa_required";
        m_pendingUser = username;
        m_pendingPass = password;
        // keep process alive
        return "2fa_required";
    } else if (status == "2sa_required") {
        m_authStatus = "2sa_required";
        m_pendingUser = username;
        m_pendingPass = password;
        return "2sa_required";
    }

    killAuthProc();
    return "unknown:" + status;
}
```

Return string contract toward the plasmoid:

- `"authenticated"` — done, config saved.
- `"2fa_required"` — call `Submit2FA(code)` next.
- `"2sa_required"` — legacy path, call the 2SA methods next.
- `"error:<category>:<message>"` — show the message in the UI.
- `"unknown:<status>"` — should never happen; indicates protocol
  drift between plasmoid and helper.

`SaveConfig` is called *only* on the `authenticated` branch (either
directly here or from `Submit2FA`) so that bad credentials are not
persisted.

### 7.6 `Submit2FA`

`linuxiclouddbusadaptor.h:282-302`.

```cpp
QString Submit2FA(const QString &code) {
    m_authStatus = "verifying";
    m_authError.clear();

    // SAME python process created by AuthStart
    QJsonObject resp = sendAuthCmd("auth_2fa", {{"code", code}});

    if (resp.contains("error")) {
        m_authStatus = "2fa_required";  // stay in 2FA for retry
        m_authError = resp["error"].toString();
        return "error:" + m_authError;
    }

    m_authStatus = "authenticated";
    m_authError.clear();
    SaveConfig(m_pendingUser, m_pendingPass);
    killAuthProc();
    return "authenticated";
}
```

Two important behaviours:

- On wrong code, `m_authStatus` reverts to `2fa_required` (not
  `error`) so that the plasmoid lets the user try again without
  going through the password screen.
- On success, `SaveConfig` uses the stashed `m_pendingUser`/
  `m_pendingPass`, and the auth process is killed. The daemon's
  `SyncEngine` (via `PythonBridge`) will now read the cookie jar on
  its next startup and get `authenticated` silently.

The matching 2SA methods exist elsewhere in the adaptor (not shown
here but follow the same pattern using `auth_2sa_select` and
`auth_2sa_verify`).

---

## 8. pyicloud integration inside `icloud_helper.py`

### 8.1 The global `api`

```python
api = None  # PyiCloudService instance — persists across calls
```

`icloud_helper.py:18`. Every Drive handler checks `if api is None`
and returns `not_authenticated` if so. The auth handlers mutate this
global.

This global-state style is deliberate: a helper process is owned by
exactly one client (either the daemon or the adaptor), so there is
no multiplexing to worry about.

### 8.2 Initialisation

```python
from pyicloud import PyiCloudService
api = PyiCloudService(username, password, cookie_directory=cookie_dir or None)
```

`icloud_helper.py:47-48`. `cookie_dir or None` ensures that an empty
string falls back to pyicloud's default location (user's home).

`PyiCloudService.__init__` is the call that actually hits Apple: it
performs SRP-6a, submits trust tokens, and decides whether 2FA/2SA is
still required. After construction, three flags matter:

- `api.requires_2fa` — modern (post-2019) 2FA flow, 6-digit code on
  a trusted Apple device.
- `api.requires_2sa` — legacy 2SA flow, SMS/device selection.
- `api.is_trusted_session` — true if Apple trusts this machine and
  no further interaction is needed.

The helper inspects them in order (`icloud_helper.py:69-84`) and
reports the corresponding status.

For 2SA, the helper also enumerates `api.trusted_devices` and
packages each into `{index, name, type}` for the plasmoid to show.

### 8.3 Completing 2FA

```python
result = api.validate_2fa_code(code)
if not result:
    respond(req_id, error="invalid_code: code rejected by Apple")
    return

try:
    if not api.is_trusted_session:
        api.trust_session()
except Exception:
    pass  # non-fatal
```

`icloud_helper.py:99-113`. `trust_session()` asks Apple to issue a
persistent trust token for this device fingerprint. That token is
written into the cookie jar. If pyicloud cannot trust the session
(some account configurations refuse this), the helper logs nothing
and carries on — the user will simply have to re-enter 2FA next time
the session expires.

### 8.4 `_find_node`

```python
def _find_node(drivewsid):
    global api
    if not drivewsid or not api:
        return None
    if drivewsid == "FOLDER::com.apple.CloudDocs::root":
        return api.drive.root
    try:
        return api.drive._get_node_data(drivewsid)
    except Exception:
        pass
    try:
        from pyicloud.services.drive import DriveNode
        return DriveNode(api.drive, {"drivewsid": drivewsid})
    except Exception:
        return None
```

`icloud_helper.py:358-372`. Three-tier lookup:

1. Root shortcut — pyicloud's `api.drive.root` is already a
   well-formed `DriveNode`.
2. Private `_get_node_data` — pyicloud's internal cache lookup; it
   returns a raw node-data **dict** (or raises). Callers that need to
   invoke `DriveNode` methods (`list_children` in particular) must
   wrap the dict in `DriveNode(api.drive, data)` before use; see §4.6
   for the wrapping pattern. Callers that only care about the
   drivewsid (e.g. `delete`, `rename`) can treat the return value
   opaquely.
3. Manual reconstruction — instantiate a `DriveNode` with just the
   drivewsid. This is a fallback for cases where the node is not in
   pyicloud's cache yet but the daemon remembers the drivewsid from
   a previous sync tick. The resulting node can still perform
   `delete`, `rename`, `open(stream=True)` and `upload` because
   those only need the drivewsid.

This tiered approach is why `delete` and `rename` work even after
the daemon has been restarted and pyicloud has "forgotten" the node,
and — since the recursive refresh walker — it is also what lets
`list_children` succeed against arbitrary subfolder drivewsids that
pyicloud has never indexed.

### 8.5 DriveNode operations

- `node.get_children(force=True)` — fetch children, bypassing
  pyicloud's cache. Used only by `list_children`.
- `node.open(stream=True)` — returns a streaming `requests.Response`.
  Used by `download`.
- `node.upload(BytesIO)` — multipart upload. Used by `upload`. The
  `.name` attribute of the stream is the server-side filename.
- `node.delete()` — moves to iCloud's trash. Used by `delete`.
- `node.mkdir(name)` — create subfolder. Used by `mkdir`.
- `node.rename(name)` — rename in place. Used by `rename`.

### 8.6 Path construction in `list_children`

```python
if parent_path == "/":
    child_path = "/" + name
else:
    child_path = parent_path.rstrip("/") + "/" + name
```

`icloud_helper.py:201-204`. The daemon passes the parent's absolute
POSIX path in `parent_path`; the helper appends each child's name.
The `rstrip("/")` guard is defensive — the daemon always passes
slash-less paths but if one slips through the helper does not emit
`//`.

Absolute paths are important because the daemon's `SyncState`
indexes everything by POSIX path inside the FUSE mount and never by
drivewsid alone.

---

## 9. Cookie persistence and silent restarts

pyicloud stores three things in `cookie_directory`:

- A pickled `requests.Session.cookies` jar.
- The SRP trust token (written by `trust_session()`).
- The session property file `XXX.session` containing per-session
  state used by `api.requires_2fa` on the next instantiation.

The daemon's `SaveConfig` writes `cookie_dir` as
`~/.config/icloud-linux/cookies`
(`linuxiclouddbusadaptor.h:156`). Both helper processes
(`PythonBridge` and the adaptor auth subprocess) use the same path,
so they share the cookie jar.

End-to-end silent-restart flow:

1. User signs in via plasmoid. `AuthStart` writes `cookie_dir`, 2FA
   happens, `trust_session()` stores the trust token.
2. `Submit2FA` returns `authenticated`, `SaveConfig` persists
   credentials, `killAuthProc()` disposes the adaptor helper.
3. The daemon's `SyncEngine` constructs `PythonBridge` with the same
   `cookieDir`.
4. `PythonBridge::ensureProcess` spawns `icloud_helper.py`, which on
   `auth_start` calls `PyiCloudService(..., cookie_directory=...)`.
5. pyicloud finds the trust token, sees `requires_2fa == False`, and
   returns an authenticated session without any prompts.
6. The helper responds `{"status": "authenticated"}`, the bridge
   emits `authenticated`, and sync starts.

If at any point the cookies are deleted, expire, or Apple rotates
trust, step 5 sees `requires_2fa == True` and the bridge emits
`authRequired` so that the tray icon can redirect the user to the
sign-in flow.

---

## 10. Logging

### 10.1 Python helper

`icloud_helper.py:15-16`:

```python
logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [helper] %(message)s",
    stream=sys.stderr,
)
log = logging.getLogger("icloud-helper")
```

Everything goes to **stderr** so that stdout stays clean for NDJSON.
The C++ side captures stderr only on process death (`onProcessFinished`,
`pythonbridge.cpp:173-177`) but systemd's user service captures stderr
from the daemon as a whole, so during normal operation the helper's
logs end up in `journalctl --user -u linuxicloud-daemon` anyway.

Per-handler prefixes:

- `[upload] ...` — heavy logging in `handle_upload`
  (`icloud_helper.py:261-308`), including payload size, parent
  resolution, and full tracebacks on failure.
- `[list_children] ...` — on error via `log.error` at
  `icloud_helper.py:230`.
- Lifecycle — `icloud_helper.py:391, 418`: `iCloud helper started` /
  `iCloud helper exiting`.

### 10.2 C++ PythonBridge

- `[PyBridge.send] >>>` — every request, logged at INFO
  (`pythonbridge.cpp:119`).
- `[PyBridge.recv] <<<` — every response, INFO
  (`pythonbridge.cpp:152`).
- `[PyBridge.recv] No callback for id=` — WARNING
  (`pythonbridge.cpp:160`). Indicates a protocol drift or a late
  response after a crash-and-restart.
- `[PyBridge] === PROCESS DIED ===` — CRITICAL
  (`pythonbridge.cpp:172`).
- `[PyBridge] stderr: ...` — CRITICAL on death
  (`pythonbridge.cpp:176`).
- `PythonBridge auth_start failed:` — WARNING
  (`pythonbridge.cpp:87`).
- `PythonBridge authenticated via persisted cookies` — INFO on the
  happy path (`pythonbridge.cpp:96`).
- `PythonBridge auth_start requires interactive step:` — WARNING
  (`pythonbridge.cpp:100`).

### 10.3 Auth subprocess

The adaptor path does not log every request. It relies on the
helper's stderr being captured by the daemon's logging sink, and on
the return string of `AuthStart`/`Submit2FA` being visible in the
plasmoid. A future improvement would be to mirror the `[PyBridge]`
log prefixes in the auth path.

---

## 11. Worked examples

### 11.1 Silent startup

Daemon starts, finds valid cookies. Note the `id` numbering:

```text
[PyBridge.send] >>> {"id":1,"method":"auth_start","params":{"cookie_dir":"/home/nick/.config/icloud-linux/cookies","password":"***","username":"me@icloud.com"}}
[PyBridge.recv] <<< {"id":1,"result":{"status":"authenticated"}}
```

C++ flips `m_authenticated = true` and emits `authenticated`. The
bridge is ready for any sync method.

### 11.2 First-time interactive sign-in (2FA path)

Plasmoid → adaptor → auth subprocess:

```text
// AuthStart called
stdin:  {"id":1,"method":"auth_start","params":{"username":"me@icloud.com","password":"hunter2","cookie_dir":"/home/nick/.config/icloud-linux/cookies"}}
stdout: {"id":1,"result":{"status":"2fa_required"}}

// auth process left alive; user types code from iPhone
// Submit2FA called
stdin:  {"id":2,"method":"auth_2fa","params":{"code":"123456"}}
stdout: {"id":2,"result":{"status":"authenticated"}}

// adaptor now calls killAuthProc
stdin:  {"id":0,"method":"quit"}
stdout: {"id":0,"result":"bye"}
// process exits
```

After this the next `PythonBridge::start()` will see
`{"status":"authenticated"}` from persisted cookies.

### 11.3 Listing the root folder

```text
[PyBridge.send] >>> {"id":7,"method":"list_children","params":{"drivewsid":"FOLDER::com.apple.CloudDocs::root"}}
[PyBridge.recv] <<< {"id":7,"result":[
  {"path":"/Documents","parent_path":"/","drivewsid":"FOLDER::com.apple.CloudDocs::D1","docwsid":"","name":"Documents","type":"folder","size":0,"etag":"c0::","zone":"com.apple.CloudDocs","mtime":1700000000},
  {"path":"/photo.jpg","parent_path":"/","drivewsid":"FILE::com.apple.CloudDocs::F1","docwsid":"F1","name":"photo.jpg","type":"file","size":2048000,"etag":"c1::abcd","zone":"com.apple.CloudDocs","mtime":1702000000}
]}
```

Note the mix of `FOLDER::` / `FILE::` prefixes and how the helper
maps them to `"type"`.

### 11.4 Uploading a local file

```text
[PyBridge.send] >>> {"id":12,"method":"upload","params":{"parent_drivewsid":"FOLDER::com.apple.CloudDocs::D1","local_path":"/home/nick/iCloud/Documents/notes.md","file_name":"notes.md"}}
// helper stderr:
[upload] called with params={'parent_drivewsid': 'FOLDER::...::D1', 'local_path': '/home/nick/iCloud/Documents/notes.md', 'file_name': 'notes.md'}
[upload] parent_id=FOLDER::...::D1 local_path=/home/nick/iCloud/Documents/notes.md file_name=notes.md
[upload] local file size: 4096 bytes
[upload] finding parent node for drivewsid=FOLDER::...::D1
[upload] parent node found: ..., type=DriveNode
[upload] read 4096 bytes from local file
[upload] calling parent.upload(...)
[upload] parent.upload returned: None
[upload] SUCCESS: notes.md (4096 bytes)
[PyBridge.recv] <<< {"id":12,"result":"uploaded"}
```

### 11.5 Upload where the local file has vanished

```text
[PyBridge.send] >>> {"id":13,"method":"upload","params":{"parent_drivewsid":"FOLDER::...::D1","local_path":"/tmp/gone.txt","file_name":"gone.txt"}}
[PyBridge.recv] <<< {"id":13,"error":"local_file_missing: /tmp/gone.txt"}
```

`SyncEngine` will drop the pending upload and log the error; the
user sees it on the next status refresh.

### 11.6 Wrong 2FA code

```text
stdin:  {"id":2,"method":"auth_2fa","params":{"code":"000000"}}
stdout: {"id":2,"error":"invalid_code: code rejected by Apple"}
```

The adaptor leaves `m_authStatus = "2fa_required"` so the plasmoid
UI stays on the code screen.

### 11.7 Apple server hiccup

```text
[PyBridge.send] >>> {"id":1,"method":"auth_start","params":{...}}
[PyBridge.recv] <<< {"id":1,"error":"server_error: Apple servers temporarily unavailable. Try again in a minute."}
```

`PythonBridge` emits `authRequired` (because the error substring
contains `auth`? no — `server_error` does not contain `auth`, so the
heuristic at `pythonbridge.cpp:164-167` does NOT fire here). Instead
the bridge emits `bridgeError` from the `auth_start` callback
(`pythonbridge.cpp:90`), which `SyncEngine` surfaces as
`LastError` on the D-Bus interface.

### 11.8 Crash recovery

```text
[PyBridge.send] >>> {"id":42,"method":"download","params":{...}}
[PyBridge] === PROCESS DIED === code: -1 status: 1
[PyBridge] stderr: Traceback (most recent call last): ... MemoryError
// m_callbacks is drained; callback for id=42 is called with {"error":"bridge_crashed"}
// next call into PythonBridge re-enters ensureProcess(), which respawns the helper
[PyBridge.send] >>> {"id":43,"method":"auth_start","params":{...}}
[PyBridge.recv] <<< {"id":43,"result":{"status":"authenticated"}}
```

The daemon continues without user intervention; the pending download
is retried by `SyncEngine` on its next tick.

---

## 12. Failure modes and recovery

| Failure                                    | Detection                                                                        | Recovery                                                                 |
|--------------------------------------------|----------------------------------------------------------------------------------|--------------------------------------------------------------------------|
| Helper process fails to start              | `waitForStarted(5000)` returns false                                             | `bridgeError` emitted; next API call retries                             |
| Helper dies mid-request                    | `QProcess::finished` → `onProcessFinished`                                       | All pending callbacks get `bridge_crashed`; next call restarts           |
| Stdin blocked / helper hung                | No timeout in `PythonBridge` (async model)                                       | Observable only via Qt event loop stalls; operational bug                |
| Auth subprocess hung                       | `waitForReadyRead(30000)` returns false                                          | `{"error":"timeout"}` to the plasmoid                                    |
| Cookies expired                            | `auth_start` returns `2fa_required` on daemon startup                            | `authRequired` signal → plasmoid re-auth                                 |
| Apple 503                                  | Exception string contains `503` / `Temporarily Unavailable`                      | `server_error:` → UI asks user to retry                                  |
| Wrong password                             | `FailedLogin` / `401` without 503 markers                                        | `invalid_credentials:` → UI shows "wrong password"                       |
| Parent folder deleted between tick and upload | `parent.upload` raises a node-not-found                                        | Handler catches, responds with the exception string                      |
| Local file deleted between tick and upload | `os.path.exists` check                                                           | `local_file_missing:` → `SyncEngine` drops the pending upload            |
| Node cache miss in pyicloud                | `_find_node` falls through the tiers                                             | Manual `DriveNode` reconstruction still allows delete/rename/download    |
| Non-JSON line on stdout                    | `QJsonParseError` in `onReadyRead`                                               | Line dropped, parser continues                                           |
| Orphan callback (response after crash)     | `[PyBridge.recv] No callback for id=` warning                                    | Ignored                                                                  |
| Unknown method name                        | Helper `HANDLERS.get(method)` returns `None`                                     | `unknown_method:` error                                                  |
| Exception inside a handler                 | `try/except` around `handler(req_id, params)` in `main`                          | `internal_error: <full traceback>`                                       |

---

## 13. Extending the helper

To add a new method (example: `move`):

1. Write `handle_move(req_id, params)` in `icloud_helper.py`. It must
   call `respond(req_id, result)` or `respond(req_id, error="...")`
   exactly once.
2. Register it in `HANDLERS` at `icloud_helper.py:374-387`:
   ```python
   "move": handle_move,
   ```
3. In `pythonbridge.h` add a public method signature, e.g.
   `void moveNode(const QString &drivewsid, const QString &newParent, BoolCallback cb);`.
4. In `pythonbridge.cpp` implement it with the same pattern as
   `deleteNode` (allocate id, build params, register callback,
   `sendRequest`).
5. If the method needs a user-facing D-Bus entry, expose it via
   `LinuxICloudDBusAdaptor` and wire it through `SyncEngine`.
6. Pick a meaningful error prefix and document it in section 5 of
   this file.

When adding a new auth-related method that has to share session
state across D-Bus calls, reuse the adaptor's `sendAuthCmd` rather
than going through `PythonBridge`.

---

## Appendix A — File map

| Path                                                                | Purpose                                      |
|---------------------------------------------------------------------|----------------------------------------------|
| `python/icloud_helper.py`                                           | NDJSON helper, pyicloud wrapper              |
| `src/sync/pythonbridge.h`                                           | `PythonBridge` class declaration             |
| `src/sync/pythonbridge.cpp`                                         | `PythonBridge` implementation                |
| `src/dbus/linuxiclouddbusadaptor.h` (`ensureAuthProc` onwards)      | Interactive auth subprocess                  |

Installed helper path at runtime:
`/usr/libexec/linuxicloud/icloud_helper.py`
(hard-coded at `linuxiclouddbusadaptor.h:189`, configurable for the
daemon's bridge via `helper_path` in `config.json` —
`linuxiclouddbusadaptor.h:162`).

## Appendix B — Quick protocol cheat sheet

```text
# auth (interactive, via adaptor auth subprocess)
→ {"id":1,"method":"auth_start","params":{"username":"...","password":"...","cookie_dir":"..."}}
← {"id":1,"result":{"status":"authenticated" | "2fa_required" | "2sa_required"}}
  or {"id":1,"error":"invalid_credentials:..." | "server_error:..." | "network_error:..." | "auth_error:..."}

→ {"id":2,"method":"auth_2fa","params":{"code":"123456"}}
← {"id":2,"result":{"status":"authenticated"}}
  or {"id":2,"error":"no_session:..." | "invalid_code:..." | "validation_error:..."}

# drive (via PythonBridge)
→ {"id":N,"method":"list_children","params":{"drivewsid":"...","parent_path":"..."}}
← {"id":N,"result":[{...}, ...]}

→ {"id":N,"method":"download","params":{"drivewsid":"...","dest_path":"..."}}
← {"id":N,"result":{"path":"...","size":1234}}

→ {"id":N,"method":"upload","params":{"parent_drivewsid":"...","local_path":"...","file_name":"..."}}
← {"id":N,"result":"uploaded"}

→ {"id":N,"method":"delete","params":{"drivewsid":"..."}}
← {"id":N,"result":"deleted"}

→ {"id":N,"method":"mkdir","params":{"parent_drivewsid":"...","name":"..."}}
← {"id":N,"result":"created"}

→ {"id":N,"method":"rename","params":{"drivewsid":"...","name":"..."}}
← {"id":N,"result":"renamed"}

# shutdown
→ {"id":0,"method":"quit"}
← {"id":0,"result":"bye"}
```


---

# LinuxIcloud — Part 4: KDE Plasma 6 Plasmoid Widget (QML)

This document covers the LinuxIcloud desktop applet: a native KDE Plasma 6
system-tray plasmoid written entirely in QML. The plasmoid is a thin UI
layer — all business logic lives in the C++ daemon — but it is a
deliberately rich one, with its own auth wizard, an Apple-style storage
bar, a single animated sync-activity row, a 3-button action bar, a
collapsible settings card, and an account card. The redesign pass that
produced the current layout deliberately removed the old Quick Stats
grid, the Browse Files row, the separate Sync Progress card with its
hydration bar and pending pills, the Recent Files card, the 4-button
Quick Actions grid, and the System info card — see §5.9.6 for the
full removal list and rationale.

The plasmoid talks to the daemon over D-Bus, but it does not link against any
C++ D-Bus bindings. Instead, following the pattern established by its sister
projects **LinuxPods** and **LinuxIphone**, it shells out to `gdbus call`
through `org.kde.plasma.plasma5support`'s `executable` engine and parses the
textual response. This keeps the plasmoid pure-QML and installable as a plain
Plasma package — no shared libraries, no Qt plugins, no compilation step.

---

## 1. Package layout and metadata

The plasmoid is a standard `Plasma/Applet` KPackage:

```
plasmoid/
├── metadata.json
└── contents/
    └── ui/
        ├── main.qml                  # PlasmoidItem root
        ├── DbusBackend.qml           # D-Bus client (polling + commands)
        ├── CompactRepresentation.qml # tray icon
        ├── FullRepresentation.qml    # main popup
        ├── StorageRing.qml           # circular storage gauge
        └── FeatureRow.qml            # settings toggle row
```

### `metadata.json`

```json
{
    "KPackageStructure": "Plasma/Applet",
    "KPlugin": {
        "Authors": [{ "Name": "LinuxIcloud Contributors" }],
        "Category": "System Information",
        "Description": "iCloud Drive sync status and management",
        "EnabledByDefault": true,
        "Icon": "folder-cloud",
        "Id": "me.linuxicloud.plasmoid",
        "License": "GPL-3.0-or-later",
        "Name": "LinuxICloud",
        "Version": "0.1.0"
    },
    "X-Plasma-API-Minimum-Version": "6.0",
    "X-Plasma-MainScript": "ui/main.qml",
    "X-Plasma-NotificationArea": "true",
    "X-Plasma-NotificationAreaCategory": "System Services"
}
```

Key fields:

- **`KPackageStructure: Plasma/Applet`** — selects the applet package kind, so
  `kpackagetool6 -t Plasma/Applet` can install/remove it.
- **`KPlugin.Id: me.linuxicloud.plasmoid`** — unique plugin identifier. The
  plasmoid installs to `~/.local/share/plasma/plasmoids/me.linuxicloud.plasmoid/`
  (user) or `/usr/share/plasma/plasmoids/...` (system).
- **`KPlugin.Icon: folder-cloud`** — freedesktop icon used everywhere the
  plasmoid is represented (widget chooser, tray, etc.).
- **`X-Plasma-API-Minimum-Version: 6.0`** — requires Plasma 6.0+ (Qt 6). The
  code uses modern `PlasmoidItem`, `plasma5support`, Kirigami 6 tokens, and
  inline `component` declarations, all of which need the Plasma 6 QML runtime.
- **`X-Plasma-MainScript: ui/main.qml`** — entry point loaded by the shell.
- **`X-Plasma-NotificationArea: "true"`** — advertises the applet to the System
  Tray applet, which auto-adds it when enabled. Without this the plasmoid would
  only be reachable from the "Add Widgets" dialog.
- **`X-Plasma-NotificationAreaCategory: System Services`** — category used by
  the tray grouping in System Settings.

---

## 2. `main.qml` — `PlasmoidItem` root

`main.qml` is tiny (43 lines): it wires the backend, maps daemon state onto the
tray applet's public API, and delegates to the compact/full representations.

```qml
PlasmoidItem {
    id: root

    property alias backend: _backend
    DbusBackend { id: _backend }

    Plasmoid.status: _backend.available
        ? PlasmaCore.Types.ActiveStatus
        : PlasmaCore.Types.PassiveStatus

    Plasmoid.icon: "folder-cloud"
    ...
    compactRepresentation: CompactRepresentation { backend: root.backend }
    fullRepresentation:    FullRepresentation    { backend: root.backend }
}
```

### Backend instantiation

`DbusBackend` is a `QtObject` — not a visual item — so it has no parent on the
scene graph. It is instantiated as an **id child** of the root and exposed via
`property alias backend: _backend`. Both representations pin the backend
through their `required property var backend`, which keeps a single polling
timer shared across all views. See `main.qml:8-9`.

### Tray status logic

`Plasmoid.status` controls whether the tray applet collapses the icon into the
"hidden" overflow. The rule is binary and lives at `main.qml:11-13`:

- `ActiveStatus` → daemon is running (`_backend.available` is `true`).
- `PassiveStatus` → daemon not running, the icon folds into the overflow
  chevron so the user isn't nagged by a disabled cloud icon.

The daemon-available check is driven by `_parse()` in `DbusBackend.qml`: if the
`gdbus` call produces an empty or malformed reply, `available` is flipped to
`false` and the plasmoid goes passive automatically.

### Tooltip composition (`main.qml:17-37`)

`toolTipMainText` is the static string `"iCloud Drive"`. `toolTipSubText` is
assembled dynamically and fully localized via the `_backend.ru` flag: it
starts with the localized status word, then appends `usedHuman / totalHuman`
(Apple-style "X of Y" storage, not the old file count), and finally the
pending-upload count if non-zero. Parts are joined by the middle-dot `·`:

```qml
toolTipSubText: {
    if (!_backend.available) return _backend.ru ? "Демон не запущен" : "Daemon not running";
    let parts = [];
    let s = _backend.status;
    let st = s;
    if (_backend.ru) {
        st = ({idle:"В норме", syncing:"Загрузка", refreshing:"Проверка",
               error:"Ошибка", auth_required:"Требуется вход",
               initializing:"Запуск"})[s] || s;
    } else {
        st = s.charAt(0).toUpperCase() + s.slice(1);
    }
    parts.push(st);
    if (_backend.storageUsedHuman.length > 0)
        parts.push(_backend.storageUsedHuman + " / " + _backend.storageTotalHuman);
    if (_backend.pendingUpload > 0)
        parts.push(_backend.pendingUpload + (_backend.ru ? " ожидают загрузки" : " pending upload"));
    return parts.join(" \u00b7 ");
}
```

Removing the file count from the tooltip is deliberate — raw counts are
noisy and unhelpful at a glance; storage usage is the one number a user
actually wants to read on hover. `storageTotalHuman` is populated from the
new `StorageTotalBytes` D-Bus property (see DbusBackend below).

### Badge text (`main.qml:43`)

The tray badge is deliberately disabled:

```qml
badgeText: ""
```

The status dot inside `CompactRepresentation` already conveys
idle / syncing / error / auth_required at a glance, and the design explicitly
does **not** want numeric counts (files, pending uploads) floating on the
tray icon. The old "`↻` while syncing / integer while pending / empty
otherwise" behaviour was removed together with the compact-view pending
badge — the user is never shown a raw integer on the tray. Hydration
progress stays inside the popup.

### Representations

```qml
compactRepresentation: CompactRepresentation { backend: root.backend }
fullRepresentation:    FullRepresentation    { backend: root.backend }
```

Both are delegated to dedicated files. Plasma decides which to show based on
the host: the tray shows the compact view; clicking it pops up the full view.

---

## 3. `DbusBackend.qml` — the D-Bus client

This is the most load-bearing file after `FullRepresentation.qml`. It is a
pure-QML D-Bus client that speaks to the daemon's `me.linuxicloud.Manager`
interface without any native plugin, by shelling out to `gdbus` and parsing its
output with a regular expression.

### Why `gdbus` and not `QtDBus`?

Plasma 6 ships `QtDBus`, but exposing it to QML requires a C++ plugin; the
plasmoid would need a compiled `plugin.so` and a `qmldir`, which in turn means
per-Plasma-version ABI headaches. Instead, LinuxIcloud reuses the
**LinuxPods/LinuxIphone pattern**: drive a `org.kde.plasma.plasma5support`
`DataSource` with `engine: "executable"`, pass the `gdbus call` command line as
a source string, and get the stdout back in `onNewData`. This keeps the
plasmoid a zero-dependency QML package.

### Three DataSources, three jobs

The backend keeps three separate `P5.DataSource` instances — all bound to the
`"executable"` engine — each handling a different class of call:

| DataSource | Purpose | Output handling |
|---|---|---|
| `_pollDs` | Runs `org.freedesktop.DBus.Properties.GetAll` every tick, refreshes every property. | Parsed by `_parse()` into QML properties. |
| `_cmdDs`  | Fire-and-forget commands (`ForceSync`, `ClearCache`, `OpenMountFolder`, etc.) plus shell helpers (`signOut`, `openUrl`). | Ignored, then calls `_poll()` to refresh state. |
| `_authDs` | Auth-specific calls (`AuthStart`, `Submit2FA`) that **do** return a string we need to inspect. | Parses the `('value',)` tuple with `indexOf`/`lastIndexOf` and writes it to `lastAuthResult`. |

Why three rather than one? Because `DataSource.connectSource(cmd)` uses the
command string itself as both the source key and as the `onNewData` argument.
If the same data source had different parsing requirements, you'd have to
branch inside `onNewData` on the command text. Splitting them makes the parsing
policy static and keeps polling replies from accidentally being interpreted as
auth replies.

### The polling timer (`DbusBackend.qml:66-72`)

```qml
property var _timer: Timer {
    interval: 2000
    running: true
    repeat: true
    triggeredOnStart: true
    onTriggered: _poll()
}
```

A single 2 s `Timer` fires `_poll()` continuously. `triggeredOnStart: true`
means the first `_poll()` runs immediately on component creation, so the
popup doesn't render a blank frame before the first tick.

### `_poll()` — properties snapshot

```qml
function _poll() {
    _seq++
    const cmd = "gdbus call --session -d me.linuxicloud "
        + "-o /me/linuxicloud "
        + "-m org.freedesktop.DBus.Properties.GetAll "
        + "me.linuxicloud.Manager #" + _seq
    _pollDs.connectSource(cmd)
}
```

Three things worth noting:

1. **`_seq++` is a cache-buster.** `DataSource` caches results by source
   string; if we sent the identical command every 2 s, the engine would return
   the stale cached stdout. Appending `#N` as a shell comment makes each source
   unique without changing the command's semantics.
2. **`GetAll` fetches every property in one round-trip.** Rather than
   individually getting `Status`, `TotalFiles`, `StorageUsedBytes`, etc., the
   backend asks for the full property dictionary once and parses it. This is
   cheaper and guarantees a consistent snapshot.
3. **`onNewData` calls `disconnectSource(cmd)`** — otherwise the DataSource
   would keep the source alive and leak (each tick adds a new one).

### `_parse()` — regex-based gdbus output parsing

The output of `GetAll` over gdbus looks like this (reformatted):

```
({'Status': <'idle'>, 'Connected': <true>, 'TotalFiles': <int64 2413>,
  'StorageUsedHuman': <'1.2 GB'>, 'RefreshIntervalSeconds': <uint32 300>, ...},)
```

The parser at `DbusBackend.qml:172-226` walks this with a single regex:

```qml
let re = /('([^']+)':\s*<([^>]*)>)/g
```

For each `'Key': <value>` match it inspects the raw value and coerces:

- `true` / `false` → booleans
- `'...'` → stripped string
- `int64 N` / `int32 N` / `uint32 N` → `parseInt`
- Numeric literals without a prefix → `Number(raw)`
- Anything else → raw text

The parsed key/value pairs are poured into a local `props` dictionary and then
assigned with a `v(key, def)` helper that supplies defaults for missing keys.
This means a daemon that added a new property wouldn't break the plasmoid —
unknown keys are simply dropped, and the plasmoid falls back to defaults for
any property the daemon hasn't exposed yet.

Failure fallback (`DbusBackend.qml:172-176`):

```qml
if (!stdout || stdout.indexOf("(") === -1) {
    available = false
    return
}
available = true
```

Any reply that doesn't contain `(` (e.g. an error message, or an empty stdout
from `gdbus` when the bus name isn't owned) flips `available = false`, which in
turn flips `Plasmoid.status` to `PassiveStatus` via `main.qml`.

### Properties exposed

Every D-Bus property on `me.linuxicloud.Manager` is mirrored 1:1 as a QML
property (`DbusBackend.qml:7-46`):

| QML property | Type | D-Bus key | Meaning |
|---|---|---|---|
| `available` | bool | (derived) | Daemon reachable |
| `connected` | bool | `Connected` | Network connectivity |
| `status` | string | `Status` | `idle` / `syncing` / `refreshing` / `initializing` / `auth_required` / `error` |
| `accountEmail` | string | `AccountEmail` | Logged-in Apple ID |
| `mountPoint` | string | `MountPoint` | Filesystem mount path |
| `totalFiles` / `totalFolders` | int | `TotalFiles` / `TotalFolders` | Counts |
| `pendingUpload` / `pendingDownload` / `pendingDelete` | int | `PendingUpload` / ... | Queue depths |
| `hydrationTotal` / `hydrationCompleted` / `hydrationPercent` | int | `HydrationTotal` / ... | Warmup progress |
| `storageUsedBytes` / `storageUsedHuman` | real / string | `StorageUsedBytes` / (derived) | Bytes used; `storageUsedHuman` is built locally by `formatBytes()` so the unit suffix is localized |
| `storageTotalBytes` / `storageTotalHuman` | real / string | `StorageTotalBytes` / (derived) | Plan size in bytes (default `5368709120` — the iCloud free tier) and its localized human form. The daemon publishes `StorageTotalBytes` as a new D-Bus property; if missing, the default is used, keeping the plasmoid compatible with older daemon builds |
| `ru` | bool (readonly) | — | `Qt.locale().name.indexOf("ru") === 0`. Single source of truth for the "is this a Russian locale?" branch throughout the UI |
| `lastSyncTime` / `nextRefreshTime` | string (ISO) | `LastSyncTime` / `NextRefreshTime` | Timestamps |
| `refreshIntervalSeconds` / `uploadIntervalSeconds` | int | ... | Config |
| `warmupMode` | string | `WarmupMode` | `background` / `lazy` |
| `currentOperation` | string | `CurrentOperation` | Free-form text |
| `lastError` | string | `LastError` | Last non-fatal error |
| `recentChangesJson` | string | `RecentChanges` | Serialized JSON array |
| `daemonVersion` | string | `DaemonVersion` | Semver |
| `configured` | bool | `Configured` | Has saved config |
| `configPath` | string | `ConfigPath` | Path of the JSON config |
| `authStatus` / `authError` | string | `AuthStatus` / `AuthError` | Auth state machine |

Plus one derived property used only by the auth flow:

- `lastAuthResult` — set from the parsed return value of `AuthStart` /
  `Submit2FA` over `_authDs`.

### `_call()` — the generic command sender

```qml
function _call(method, arg) {
    _seq++
    const a = arg !== undefined ? " " + arg : ""
    const cmd = "gdbus call --session -d me.linuxicloud "
        + "-o /me/linuxicloud "
        + "-m me.linuxicloud.Manager." + method + a + " #" + _seq
    _cmdDs.connectSource(cmd)
}
```

`_call` accepts an optional pre-quoted argument string. The convenience
methods wrap it (`DbusBackend.qml:92-99`):

```qml
function forceSync()           { _call("ForceSync") }
function openMountFolder()     { _call("OpenMountFolder") }
function clearCache()          { _call("ClearCache") }
function requestReauth()       { _call("RequestReauth") }
function setWarmupMode(m)      { _call("SetWarmupMode", "'" + m + "'") }
function setRefreshInterval(s) { _call("SetRefreshInterval", s) }
function setUploadInterval(s)  { _call("SetUploadInterval", s) }
function saveConfig(user, pass) { _call("SaveConfig", "'" + user + "' '" + pass + "'") }
```

After the command completes, `_cmdDs.onNewData` triggers an immediate
`_poll()` so the UI catches up without waiting for the 2 s timer.

### `signOut()` — a shell escape hatch (`DbusBackend.qml:103-107`)

There is no `SignOut` method on the daemon yet, so the plasmoid uses plain shell
to wipe the credentials and bounce the unit:

```qml
function signOut() {
    _seq++
    const cmd = "sh -c 'rm -rf ~/.config/icloud-linux/config.json "
              + "~/.config/icloud-linux/cookies && "
              + "systemctl --user restart linuxicloud-daemon' #" + _seq
    _cmdDs.connectSource(cmd)
}
```

After the unit restarts, the daemon wakes up without credentials and `GetAll`
starts returning `Configured=false` — this cascades through `main.qml`,
`FullRepresentation.qml`, and eventually bounces the user to the login screen.

### `openUrl(url)`

A wrapper around `xdg-open`, with single-quote escaping for URLs that might
contain apostrophes:

```qml
function openUrl(url) {
    _seq++
    const cmd = "xdg-open '" + url.replace(/'/g, "'\\''") + "' #" + _seq
    _cmdDs.connectSource(cmd)
}
```

Used for the `iCloud.com` button and for opening recent files.

### Auth methods (`DbusBackend.qml:116-152`)

`authStart` and `submit2FA` are the only methods whose *return value* we care
about, so they go through `_authDs` rather than `_cmdDs`:

```qml
function authStart(email, password) {
    _seq++
    let cmd = "gdbus call --session -d me.linuxicloud -o /me/linuxicloud "
        + "-m me.linuxicloud.Manager.AuthStart "
        + "'" + email.replace(/'/g, "'\\''") + "' "
        + "'" + password.replace(/'/g, "'\\''") + "' #" + _seq
    lastAuthResult = ""
    _authDs.connectSource(cmd)
}
```

When the call completes, `_authDs.onNewData` parses the `('value',)` tuple:

```qml
let start = out.indexOf("('")
let end   = out.lastIndexOf("',)")
if (start >= 0 && end > start) {
    lastAuthResult = out.substring(start + 2, end)
} else {
    lastAuthResult = "error:parse_failed"
}
Qt.callLater(_poll)
```

The use of `lastIndexOf("',)")` rather than `indexOf` is deliberate — if the
value contains an embedded `',)` substring (e.g. an error message with
punctuation) the greedy match still finds the final closing tuple delimiter.
After writing `lastAuthResult`, `Qt.callLater(_poll)` asynchronously refreshes
the state snapshot so the main view picks up the new `authStatus`.

Expected `lastAuthResult` values (as produced by the daemon):

- `authenticated` — success, main view unlocks.
- `2fa_required` — ask for the 6-digit code.
- `error:<message>` — login failed; the message surfaces on the login screen.

### Helper functions

The backend exposes a small, localized formatting toolkit consumed by both
representations. Every helper branches on the readonly `ru` flag so QML
call-sites never need to know what locale they're in.

```qml
function formatBytes(bytes)       // "1.2 MB" / "1.2 МБ"
function relativeTime(iso)        // "5m ago" / "5 мин назад" / "never" / "никогда"
function formatTime(iso)          // "14:32" — 24-hour HH:mm, empty if invalid
function tr(key)                  // dictionary lookup, falls back to key
```

**`formatBytes(bytes)`** uses B / KB / MB / GB (localized to Б / КБ / МБ / ГБ
in Russian). It is the single chokepoint for byte formatting — `_parse()`
now rebuilds `storageUsedHuman` and `storageTotalHuman` locally by calling
`formatBytes(storageUsedBytes)` / `formatBytes(storageTotalBytes)`, so the
unit suffix always matches the Plasma locale even though the daemon keeps
emitting English strings.

**`relativeTime(iso)`** has full RU/EN branches:

```qml
if (ru) {
    if (diff < 60)    return "только что";
    if (diff < 3600)  return Math.floor(diff / 60)    + " мин назад";
    if (diff < 86400) return Math.floor(diff / 3600)  + " ч назад";
    return Math.floor(diff / 86400) + " дн назад";
} else {
    if (diff < 60)    return "just now";
    if (diff < 3600)  return Math.floor(diff / 60)    + "m ago";
    if (diff < 86400) return Math.floor(diff / 3600)  + "h ago";
    return Math.floor(diff / 86400) + "d ago";
}
```

An empty input returns `"никогда"` / `"never"`. The function still ignores
timezones — it treats the ISO timestamp as-is.

**`formatTime(iso)`** is a new helper that returns a zero-padded 24-hour
`HH:mm` of the given ISO timestamp, or the empty string if the date is
invalid. It is used by the "last check" line in the main view to append an
absolute wall-clock stamp (`Проверено 5 мин назад · 14:32`) next to the
relative one.

**`tr(key)`** is a centralized translation table. It holds an `en` and a
`ruT` dictionary of short UI strings (≈18 keys: `up_to_date`, `uploading`,
`downloading`, `refreshing`, `sync_error`, `sign_in_required`, `syncing`,
`sync_now`, `open_folder`, `settings`, `of`, `used`, `free`, `checked`,
`never`, `account`, `sign_out`, `sync_status`, `storage`). It returns
`ru ? ruT[key] : en[key]`, falling back to the raw `key` if the entry is
missing, so adding a new caller never crashes the UI.

### i18n approach — `ru` flag + `tr()` dictionary, no `.po` files

The plasmoid does **not** use `ki18n` / Gettext / `.po` catalogs. Instead,
all user-visible strings go through one of two paths:

1. **Inline ternary** — `backend.ru ? "русский текст" : "english text"`.
   Used for one-off strings that only appear in a single place
   (header status pill labels, `PlaceholderMessage` text, Settings card
   titles, sign-out confirmation, etc.).
2. **Centralized table** — `backend.tr("key")` for strings that either
   repeat (`Sync Now`, `Open Folder`, `of`, `used`, `free`) or need to be
   edited from a single location.

The rationale for skipping `ki18n` is pragmatic: the plasmoid ships as a
pure-QML KPackage with no build step, so adding proper `.po` catalogs
would require CMake plumbing, an `extract-messages.sh` invocation, a
runtime `Qt.uiLanguage` binding, and per-language files living in
`contents/locale/`. For the current two-language scope (Russian and
English) a hand-rolled table is both smaller and faster to ship. When more
languages are needed the plan is to migrate `tr()` to a proper catalog
without changing any call-sites.

---

## 4. `CompactRepresentation.qml` — the tray icon

The compact representation is what lives in the system tray. It is a 30-line
item that stacks three elements inside a square `Item` the size of a medium
Kirigami icon:

1. The `folder-cloud` icon itself.
2. A coloured status dot in the bottom-right corner.
3. A pending-count badge in the top-left corner.

### Hover + click (`CompactRepresentation.qml:12-17`)

```qml
MouseArea {
    id: compact
    anchors.fill: parent
    hoverEnabled: true
    onClicked: expanded = !expanded
}
```

`expanded` is an implicit property on `PlasmoidItem` that toggles the popup.
The click flips it, and Plasma handles the popup positioning/animation.

### The icon

```qml
Kirigami.Icon {
    anchors.fill: parent
    source: "folder-cloud"
    active: compact.containsMouse
    opacity: backend.available ? (backend.connected ? 1.0 : 0.5) : 0.3
    Behavior on opacity { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
}
```

- `active: compact.containsMouse` — Kirigami's `active` property flips the icon
  to its "hovered" rendering (typically a brightened variant).
- Three opacity levels communicate health at a glance: 1.0 = fully connected,
  0.5 = daemon up but offline, 0.3 = daemon unreachable.
- The 300 ms `OutCubic` behaviour smooths transitions between states so the
  icon fades rather than pops.

### Status dot (`CompactRepresentation.qml:29-59`)

A small circle (30 % of the parent's width) anchored to the bottom-right
corner. Colours come from Kirigami theme tokens and switch on `backend.status`:

```qml
color: {
    if (backend.status === "idle")       return Kirigami.Theme.positiveTextColor;
    if (backend.status === "syncing"
     || backend.status === "refreshing") return Kirigami.Theme.highlightColor;
    if (backend.status === "auth_required") return Kirigami.Theme.neutralTextColor;
    if (backend.status === "error")      return Kirigami.Theme.negativeTextColor;
    return Kirigami.Theme.disabledTextColor;
}
Behavior on color { ColorAnimation { duration: 400 } }
```

And a pulse animation runs while syncing:

```qml
SequentialAnimation {
    running: backend.status === "syncing" || backend.status === "refreshing"
    loops: Animation.Infinite
    NumberAnimation { target: statusDot; property: "scale"; to: 1.3; duration: 600; ... }
    NumberAnimation { target: statusDot; property: "scale"; to: 1.0; duration: 600; ... }
    onRunningChanged: if (!running) statusDot.scale = 1.0
}
```

The `onRunningChanged` handler resets the scale on stop — without it, if the
animation happened to be caught mid-pulse on a state change, the dot would be
left stuck at a non-unit scale.

A 1.5 px border in `Kirigami.Theme.backgroundColor` separates the dot from the
icon so it remains visible on any wallpaper or theme.

### Pending count badge — removed

Earlier revisions of the plasmoid painted a numeric pending-count
`Rectangle` in the top-left corner of the tray icon. The redesign removed it
entirely:

```qml
// Pending badge removed per design — the status dot tells the story.
```

The remaining tray vocabulary is deliberately minimal: the `folder-cloud`
icon, its opacity (reachable / offline / unreachable), and the coloured
status dot. There is no integer on the tray, ever — neither from the
compact view nor from `PlasmoidItem.badgeText`, which is also pinned to `""`.
The `org.kde.plasma.components` import that used to back the badge label
was dropped from the file as well, since no `PC3` widgets remain in
`CompactRepresentation.qml`.

---

## 5. `FullRepresentation.qml` — the main popup

This is the complex file (1410 lines). It implements two completely distinct
UX flows inside a single `ColumnLayout`, gated by a computed `setupVisible`
flag:

1. **The auth wizard** — login → authenticating → 2FA → success.
2. **The main view** — header / storage hero / sync activity + last-check
   line / 3-button action bar / collapsible settings / account.

Inline at the bottom of the file are the custom components used throughout
(`GlassCard`, `SectionTitle`, `DetailRow`, plus legacy `ActionButton`,
`StatCard`, `PrimaryButton`, `PendingPill`, `RecentFileRow` components
that are kept defined but no longer instantiated by the main view — they
remain available for future reuse and to keep the file self-contained).

### Sizing

```qml
Layout.minimumWidth:   Kirigami.Units.gridUnit * 22
Layout.minimumHeight:  Kirigami.Units.gridUnit * 20
Layout.preferredWidth: Kirigami.Units.gridUnit * 24
Layout.preferredHeight: Kirigami.Units.gridUnit * 34
```

The popup is sized in grid units so it scales with system font size rather
than pixels. The preferred height is noticeably taller than the minimum to
accommodate the full stack of glass cards.

### 5.1 Header (`FullRepresentation.qml:22-125`)

The header is a `Rectangle` that sits above every other view (auth or main).
Its background is `highlightColor` at 6 % alpha, giving a subtle tint strip.
Inside is a `RowLayout` with:

1. A 36×36 rounded-square tile (radius 10) containing the `folder-cloud` icon
   tinted in `highlightColor`.
2. A `ColumnLayout` with `"iCloud Drive"` (bold) and a subtitle that is either
   the account email, the current status, or the fallback
   `"Daemon not running"`.
3. A **status pill** — a pill-shaped `Rectangle` whose background and label
   colour switch based on `backend.status`:

```qml
radius: height / 2
color: {
    let s = backend.status;
    if (s === "idle")        return Qt.rgba(positiveTextColor.r,g,b, 0.15);
    if (s === "syncing"
     || s === "refreshing")  return Qt.rgba(highlightColor.r,g,b, 0.15);
    if (s === "error")       return Qt.rgba(negativeTextColor.r,g,b, 0.15);
    if (s === "auth_required") return Qt.rgba(neutralTextColor.r,g,b, 0.15);
    return Qt.rgba(textColor.r,g,b, 0.1);
}
Behavior on color { ColorAnimation { duration: 300 } }
```

Labels read `Idle`, `Syncing`, `Refreshing`, `Error`, `Auth`, `Init` in
English and `В норме`, `Загрузка`, `Проверка`, `Ошибка`, `Вход`, `Запуск`
in Russian — the branch is on `backend.ru`. They fall back to the raw
status string for any unknown value. The subtitle under the `iCloud Drive`
title also branches on `backend.ru` for the `"Daemon not running"` /
`"Демон не запущен"` fallback; the `PlaceholderMessage` body lower in the
file does the same.

### 5.2 Daemon-not-running placeholder (`FullRepresentation.qml:130-137`)

```qml
PlasmaExtras.PlaceholderMessage {
    visible: !backend.available && !setupVisible
    iconName: "folder-cloud"
    text: "Daemon not running"
    explanation: "systemctl --user start linuxicloud-daemon"
}
```

A bog-standard `PlaceholderMessage` from `org.kde.plasma.extras`. It only shows
when the daemon is unreachable **and** the setup flow isn't in progress — so
the daemon can die mid-auth without the auth UI being replaced.

### 5.3 `setupVisible` state machine

This is the core of the "which view do we show?" logic. Defined at
`FullRepresentation.qml:147-195`:

```qml
property bool setupVisible: forceSetup
    || (backend.available && !backend.configured)
    || root.authScreen === "authenticating"
    || root.authScreen === "twofa"
    || root.authScreen === "success"
property bool forceSetup: false
property string authScreen: "login"   // login | authenticating | twofa | success | error
```

Translation:

- `forceSetup` — user tapped the `Setup` action card in the main view; this
  forces re-entry to the login screen even when a config exists.
- `(available && !configured)` — daemon is up but no config is saved, so there
  is literally nothing else to show.
- Any mid-wizard screen (`authenticating`, `twofa`, `success`) — we don't want
  the main view flashing up behind a 2FA prompt.

Crucially, once `Configured=true` the plasmoid **never** bounces back to the
login screen on its own. The only way to get back to login is `forceSetup`, and
`forceSetup` is only set from the user-visible `Setup` `ActionButton`.

### 5.4 Auth state transitions

There are *two* sources of auth-state changes, which converge on `authScreen`:

**(a) Polling fallback** — a `Timer` that runs while the user is on the
`authenticating` screen, polling `backend.authStatus` every 500 ms:

```qml
Timer {
    interval: 500
    running: root.setupVisible && (root.authScreen === "authenticating")
    repeat: true
    onTriggered: {
        let s = backend.authStatus
        if (s === root._prevAuthStatus) return
        root._prevAuthStatus = s
        if (s === "authenticated") root.authScreen = "success"
        else if (s === "2fa_required") root.authScreen = "twofa"
        else if (s === "error") {
            root.authError = backend.authError
            root.authScreen = "login"
        }
    }
}
```

This is needed because the D-Bus reply might be slower than the daemon's
internal state change — the daemon can already be in `2fa_required` before
`AuthStart` returns.

**(b) Direct method reply** — a `Connections` block watching
`lastAuthResult`, which is written synchronously in `_authDs.onNewData`:

```qml
Connections {
    target: backend
    function onLastAuthResultChanged() {
        let r = backend.lastAuthResult
        if (!r) return
        if (r === "authenticated")     root.authScreen = "success"
        else if (r === "2fa_required") root.authScreen = "twofa"
        else if (r.startsWith("error:")) {
            root.authError = r.substring(6)
            root.authScreen = "login"
        }
    }
}
```

Either path can move the UI forward. The two paths are idempotent — they both
assign the same screen strings — so it doesn't matter if both fire.

### 5.5 Login screen (`FullRepresentation.qml:198-312`)

Visible when `setupVisible && authScreen === "login"`. Layout:

1. Top spacer.
2. **Glow icon** — a 72×72 rounded highlight-tinted circle with an infinite
   1.08↔1.0 scale breathing animation, with a `folder-cloud` icon centered on
   top.
3. Title: `"iCloud Drive"` (bold, +4 px).
4. Subtitle: `"Sign in with your Apple ID"` (55 % opacity).
5. **Email field** — `QQC2.TextField` with `Qt.ImhEmailCharactersOnly`; on
   Return it advances focus to the password field. `Component.onCompleted`
   grabs focus automatically if the setup flow is visible.
6. **Password field** — `echoMode: TextInput.Password`; on Return it validates
   and calls `backend.authStart(...)`.
7. Inline error `Label` shown when `authError.length > 0`, in
   `negativeTextColor` with wrap.
8. **Sign In button** (`PC3.Button`) — disabled until both fields are filled;
   on click sets `authScreen = "authenticating"` and calls
   `backend.authStart(email, password)`.
9. A small `Cancel` link at the bottom, visible only when `backend.configured`
   is true (so the user can back out of re-setup).

### 5.6 Authenticating screen (`FullRepresentation.qml:315-336`)

A centered `PC3.BusyIndicator` + `"Signing in..."` label. Nothing interactive;
it just waits for one of the two state sources above to move `authScreen` to
`twofa` / `success` / (back to) `login`.

### 5.7 2FA screen (`FullRepresentation.qml:339-433`)

- Icon: `security-high` tinted in highlight.
- Title: `"Two-Factor Authentication"`.
- Subtitle: `"Enter the 6-digit code sent to your Apple devices"`.
- A `QQC2.TextField` with `maximumLength: 6`, `Qt.ImhDigitsOnly`,
  `horizontalAlignment: Text.AlignHCenter`, large bold font and 8 px letter
  spacing — it visually resembles a slot-style code input without actually
  being one.
- The field grabs focus via `Component.onCompleted: forceActiveFocus()`.
- **Verify button** — label is `"Verify Code (N/6)"` live-counting what the
  user has typed. Disabled until exactly 6 chars. On click, transitions to
  `authenticating` and calls `backend.submit2FA(code)`.
- **Back to Sign In** flat button that resets `authScreen = "login"` and
  clears `authError`.

### 5.8 Success screen (`FullRepresentation.qml:436-508`)

The visual parts are a big green `dialog-ok` icon, a `"Connected!"` label, a
`"Restarting daemon..."` subtitle, and a spinner.

The icon animates in with a spring:

```qml
Kirigami.Icon {
    id: successIcon
    scale: 0
    Component.onCompleted: scale = 1.0
    Behavior on scale {
        NumberAnimation { duration: 500; easing.type: Easing.OutBack; easing.overshoot: 2 }
    }
}
```

Two `Timer`s drive the restart+dismiss sequence:

```qml
Timer {
    interval: 2000
    running: root.authScreen === "success"
    onTriggered: restartDs.connectSource("systemctl --user restart linuxicloud-daemon")
}

Timer {
    interval: 5000
    running: root.authScreen === "success"
    onTriggered: {
        root.forceSetup = false
        root.authScreen = "login"   // reset for reuse, but setupVisible=false now
    }
}
```

The `restartDs` is a local inline `P5.DataSource` just for the systemctl call;
it's scoped to this screen to avoid mixing into `_cmdDs`.

### 5.9 Main content `ScrollView` (`FullRepresentation.qml:513-1012`)

The main view wraps everything in a `QQC2.ScrollView` because the
vertical stack (storage hero, activity + last-check, action bar, optional
settings, account) can still exceed the popup's minimum height on small
panels. Horizontal scrolling is permanently disabled:

```qml
QQC2.ScrollView {
    visible: backend.available && !root.setupVisible
    QQC2.ScrollBar.horizontal.policy: QQC2.ScrollBar.AlwaysOff
    contentWidth: availableWidth
    ...
}
```

Inside is a `ColumnLayout` whose width is bound to `parent.width`. Each
child applies its own `Layout.leftMargin` / `Layout.rightMargin` of
`Kirigami.Units.largeSpacing` so they don't touch the scroll track.

#### 5.9.0 Design language — one column, five blocks

The main view is deliberately one vertical column of five blocks, every
one of them load-bearing:

1. **Storage hero card** — a `GlassCard` wrapping the new capsule
   `StorageRing`. This is the single visual anchor of the popup; its
   colour shifts as usage crosses the 80 % and 95 % thresholds, and the
   fill pulses while the daemon is syncing. See §5.9.2.
2. **Sync activity row** — a 16 px icon plus a single line of localized
   text (`Up to date` / `Uploading` / `Downloading` / `Refreshing
   metadata` / `Sync error` / `Sign-in required`) and an optional `+N`
   suffix for queued work beyond the current operation. See §5.9.3.
3. **Last-check line** — a dimmed caption beneath the activity row
   reading `Checked 5m ago · 14:32`, re-rendered every 30 seconds so the
   relative stamp stays fresh without a D-Bus round-trip. See §5.9.3.
4. **3-button action bar** — `Sync Now` (highlighted, disabled while
   syncing), `Open Folder`, and `Settings` (flat, toggles the
   collapsible card below). See §5.9.4.
5. **Collapsible Settings card** plus the always-visible **Account
   card** with its two-tap Sign Out button. Clear Cache lives inside
   Settings and nowhere else. See §5.9.5 and §5.9.7.

The guiding principle is **no raw counts on the top level**. Previous
iterations surfaced `TotalFiles`, `TotalFolders`, hydration percentages,
upload / download / delete queue depths, and a list of the most recent
ten changes. The new layout shows *none* of those numbers: the only
integer the user sees on the top level is the storage percentage in the
hero card. Work-in-progress is communicated by the activity icon, the
activity label, the pulsing capsule, and a compact `+N` badge when the
queue has more than one item. The user never needs to understand the
difference between "pending upload" and "pending delete" to read the
popup.

Localization is equally minimal: there is no `ki18n`, no `.po`
catalogues, no `CMakeLists.txt` i18n plumbing. Every string is either
an inline `backend.ru ? "русский" : "english"` ternary (for one-off
labels) or a lookup in the `backend.tr(key)` dictionary (for strings
that repeat). The `backend.ru` flag is a single readonly property
derived once from `Qt.locale().name` — see the DbusBackend section
above for details.

#### 5.9.1 Error box

Shown only when `backend.lastError.length > 0`. A rounded 12 px radius
rectangle with 8 % red tint, a dialog-warning icon, and the error text wrapped.
This is a non-blocking toast that's pinned just under the header.

#### 5.9.2 Storage hero card

The first child of the main view is a `GlassCard` wrapping the new
`StorageRing` component (which, despite its file name, is now a horizontal
capsule bar — see §6). All four human-readable slots and the three label
slots are bound from the backend, and localized labels are pulled from
`backend.tr()`:

```qml
GlassCard {
    StorageRing {
        id: storageWidget
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        usedBytes:  backend.storageUsedBytes
        totalBytes: backend.storageTotalBytes
        usedHuman:  backend.storageUsedHuman
        totalHuman: backend.storageTotalHuman
        freeHuman:  backend.formatBytes(Math.max(0, backend.storageTotalBytes - backend.storageUsedBytes))
        syncing:    backend.status === "syncing" || backend.status === "refreshing"
        labelOf:    backend.tr("of")
        labelUsed:  backend.tr("used")
        labelFree:  backend.tr("free")
    }
}
```

Free space is computed in the plasmoid (`totalBytes - usedBytes`, clamped
to zero) rather than shipped from the daemon — this keeps the D-Bus surface
minimal and avoids a free-byte property that would need to stay in sync
with the used one.

#### 5.9.3 Sync activity row + last-check line

A two-line block, sitting just below the storage card with slight extra
horizontal padding so it reads like a caption rather than another card:

**Line 1 — activity row.** A 16 × 16 `Kirigami.Icon` whose source, colour,
and rotation are bound to `backend.status`:

| Status | Icon | Colour | Extra |
|---|---|---|---|
| `error` | `dialog-error` | negative | — |
| `auth_required` | `dialog-password` | neutral | — |
| `refreshing` | `view-refresh` | highlight | infinite 1200 ms `RotationAnimator` |
| `syncing` (upload) | `go-up` | highlight | — |
| `syncing` (download) | `go-down` | highlight | chosen when `currentOperation` matches `/download/i` |
| `idle` | `emblem-ok-symbolic` | positive | — |

Next to the icon is a label that resolves the headline text via
`backend.tr()`:

```qml
if (s === "error")         return backend.tr("sync_error");
if (s === "auth_required") return backend.tr("sign_in_required");
if (s === "refreshing")    return backend.tr("refreshing");
if (s === "syncing")       return backend.currentOperation || backend.tr("syncing");
return backend.tr("up_to_date");
```

When there is actual queued work a `+N` suffix appears beside the text,
showing how many items are still waiting **beyond** the one currently being
processed:

```qml
visible: (backend.pendingUpload + backend.pendingDelete) > 1
         && backend.status === "syncing"
text: "+" + (backend.pendingUpload + backend.pendingDelete - 1)
```

This is deliberately subtler than the old `PendingPill` triple (upload /
download / delete) — one headline operation plus a compact "and N more"
rather than three separate counters.

**Line 2 — last-check stamp.** A small dimmed label reading
`Проверено 5 мин назад · 14:32` (EN: `Checked 5m ago · 14:32`), composed of
`backend.tr("checked") + " " + backend.relativeTime(lastSyncTime)` and an
optional `backend.formatTime(lastSyncTime)` for the absolute wall-clock
stamp. When `lastSyncTime` is empty the relative half is replaced with
`backend.tr("never")`. A local `Timer { interval: 30000; repeat: true }`
re-touches the `text` binding every 30 seconds so the relative time stays
fresh even if no D-Bus property changed.

#### 5.9.4 Action bar (3 buttons)

A single `RowLayout` of three 40-px-tall `PC3.Button`s replacing the older
Browse Files row, Quick Actions grid, and separate Settings card headers:

1. **Sync Now** — `highlighted: true` (filled accent), icon `view-refresh`,
   label `backend.tr("sync_now")`. Disabled while `status` is `syncing` or
   `refreshing` (the label flips to `backend.tr("syncing")` to echo the
   activity row). Clicking calls `backend.forceSync()`.
2. **Open Folder** — icon `folder-open-symbolic`, label
   `backend.tr("open_folder")`. Disabled when `mountPoint` is empty. Calls
   `backend.openMountFolder()`.
3. **Settings** — icon `configure`, label `backend.tr("settings")`,
   `flat: true`. Toggles the `expanded` boolean on the Settings card below,
   so it's a disclosure button rather than a navigation target.

The three primary user actions are kept intentionally flat — there is no
Setup card for re-entering the auth wizard (that now lives as a tap on the
account row) and no Clear Cache on the top level. The old `ActionButton`
component and its 2×2 grid are still defined at the bottom of the file for
internal reuse but no longer instantiated from the main view.

#### 5.9.5 Collapsible Settings card

A `GlassCard` with a `property bool expanded: false`; its `visible` is
bound to `expanded` so the card only exists in the layout when the user
has explicitly asked for it. Contents:

- `SectionTitle { text: backend.ru ? "НАСТРОЙКИ" : "SETTINGS" }`
- `DetailRow` — mount point (only if set).
- `DetailRow` — refresh interval in minutes.
- `DetailRow` — upload interval in seconds.
- A thin 1 px divider at 6 % text-colour alpha.
- A flat `PC3.Button` labelled `"Clear local cache"` /
  `"Очистить локальный кэш"` with icon `edit-clear-history`, wired to
  `backend.clearCache()`. This is the new home for the destructive action
  that used to sit in the top-level Quick Actions grid — it is now buried
  behind the Settings disclosure so the user has to opt in.

The `"Background warmup"` `FeatureRow` toggle is gone; warmup mode is now
daemon-controlled. Refresh/upload intervals remain display-only.

#### 5.9.6 Removed cards (Quick Stats, Browse Files, Sync Progress, Recent Files, Info)

Several cards from the previous layout were deleted outright as part of
the "Apple-quality" simplification pass:

- **Quick Stats grid** (Files / Folders / Used / Last Sync StatCards) —
  raw file and folder counts are rarely what the user actually cares
  about; "Used" is absorbed into the storage hero, and "Last Sync" moved
  into the new last-check line underneath the activity row.
- **Browse Files row** (Open in Files / iCloud.com) — Open Folder moved
  into the 3-button action bar; the iCloud.com link was deemed redundant
  with the Open Folder action and removed.
- **Sync Status card** (percentage pill, hydration progress bar with
  shimmer, "N / M files cached" label, Upload/Download/Delete
  `PendingPill` trio) — replaced by the much more compact activity row.
  The capsule in the storage hero already pulses while syncing, which is
  sufficient feedback for the "something is happening" signal.
- **Recent Files card** (`RECENT FILES` title + `Repeater` of up to 10
  `RecentFileRow`s parsing `recentChangesJson`) — removed. The row
  component is still defined inline at the bottom of the file but is no
  longer instantiated.
- **System info card** (`SYSTEM` title with Mount / Next Refresh / Version
  DetailRows) — removed. Mount point moved into the Settings card;
  daemon version and next-refresh ETA are no longer surfaced in the UI.
- **Quick Actions 2×2 grid** (Force Sync / Open Folder / Setup /
  Clear Cache) — replaced by the 3-button action bar; Clear Cache moved
  into the Settings card; the Setup action is gone (to re-enter the auth
  wizard the user has to wipe the config via Sign Out).

#### 5.9.7 Account card

A `GlassCard` with `ACCOUNT` / `АККАУНТ` title, then:

- A 40×40 circular avatar (radius 20) with the first letter of the account
  email in bold highlight-tinted text.
- Email + a subtitle built from `backend.storageTotalHuman`:
  `"5 GB plan"` in English, `"5 GB · бесплатный план"` in Russian. The plan
  size comes from the new `storageTotalBytes` D-Bus property rather than
  being hard-coded.
- A small green `dialog-ok-apply` check icon on the right.

And underneath, a **dangerous Sign Out button** with two-tap confirmation:

```qml
property bool confirm: false
...
onClicked: {
    if (signOutBtn.confirm) {
        backend.signOut()
        signOutBtn.confirm = false
    } else {
        signOutBtn.confirm = true
        soResetTimer.restart()
    }
}
Timer {
    id: soResetTimer
    interval: 3000
    onTriggered: signOutBtn.confirm = false
}
```

First tap flips to `"Tap again to confirm sign out"` (and swaps the icon to a
warning triangle). Second tap within 3 seconds calls `backend.signOut()`. If
the user hesitates, the timer resets the button to its idle state so a stray
confirmation can't happen much later.

### 5.10 Inline components

All defined at the bottom of `FullRepresentation.qml` using the QML 6
`component` keyword — they're file-scoped inner types, not separate files.

#### GlassCard (`:1018-1030`)

The shared rounded-rectangle container:

```qml
component GlassCard: Rectangle {
    Layout.fillWidth: true
    implicitHeight: children.length > 0 ? children[0].implicitHeight + Kirigami.Units.largeSpacing * 2 : 0
    radius: 12
    color: Qt.rgba(textColor.r, textColor.g, textColor.b, 0.04)
    border.width: 1
    border.color: Qt.rgba(textColor.r, textColor.g, textColor.b, 0.06)
}
```

4 % fill, 6 % border, 12 px radius — a frosted "card". `implicitHeight` is
computed from the first child's `implicitHeight` plus padding, so the user can
just drop a `ColumnLayout` in and the card shrinks/grows with it.

#### SectionTitle (`:1032-1037`)

Uppercase-bold label (you pass `"SETTINGS"` already uppercased), 0.8 px letter
spacing, 45 % opacity.

#### DetailRow (`:1039-1071`)

Icon + left-aligned label + flexible spacer + right-aligned value, with value
truncated to `root.width * 0.5` on ellipsis.

#### ActionButton (`:1073-1126`)

Big square button for the Quick Actions grid. Renders an icon above a label,
has hover colour/border animations (150 ms `ColorAnimation`), and a press
scale-down:

```qml
MouseArea {
    ...
    onPressed: parent.scale = 0.95
    onReleased: parent.scale = 1.0
}
Behavior on scale { NumberAnimation { duration: 80 } }
```

Honours its own `enabled` property — dimmed (`opacity: 0.4`) and non-clickable
when disabled, and the cursor is an arrow rather than a pointing hand.

#### StatCard (`:1129-1185`)

72 px tall rounded tile with a coloured icon chip + label + big bold value.
Accent colour is exposed as a property so each of the four stats can use a
different theme token.

#### PrimaryButton (`:1188-1247`)

Filled vs outlined variants, controlled by `primary` property. Colour logic
deliberately chains `enabled` → `primary` → `hover` so the button remains
visually correct in all combinations. On press it scales to 0.96 with an 80 ms
behaviour; labels use `highlightedTextColor` when primary and `textColor` when
outlined.

#### PendingPill (`:1250-1287`)

Small chip: colored square with icon + count + label stacked vertically to the
right. Used inside the Sync Status card for the Upload/Download/Delete
counters.

#### RecentFileRow (`:1290-1409`)

The most behaviour-rich of the inline components. It takes `path`, `action`,
`time` from the JSON entry and renders:

- A **type icon** derived from the file extension, via three helper
  functions: `_basename`, `_ext`, `_typeIcon`. The `_typeIcon` mapping covers
  PDFs, images, video, audio, office docs, archives, plain text, and source
  code — see `:1314-1328`. Unknown extensions get `text-x-generic`; no
  extension at all gets `folder`.
- The file's **basename** as the main label (elided in the middle).
- An **action badge** — `uploaded` / `cached` / `deleted`, colour-coded via
  `_actionColor` (highlight / positive / negative). The badge is a pill-radius
  rectangle filled at 14 % of the accent colour with the label in the full
  accent.
- A **relative time** string on the right (`backend.relativeTime(time)`).

Clicking the row calls `activated()`, which the caller binds to
`backend.openUrl(mountPoint + "/" + path)`.

---

## 6. `StorageRing.qml` — the horizontal storage bar

> The file is still called `StorageRing.qml` so existing imports don't
> break, but it no longer contains a ring. It is a horizontal capsule
> "storage bar" in the style of Apple's System Settings → General →
> Storage indicator. The root element is a `ColumnLayout`, not an `Item`,
> so parents that previously wrapped it in a centering `Item` now just
> drop it into a `ColumnLayout`/`GlassCard` directly.

### Public API

```qml
property real usedBytes: 0
property real totalBytes: 5368709120    // 5 GB free-plan default
property string usedHuman: ""
property string totalHuman: ""
property string freeHuman: ""
property bool syncing: false

// Localized labels — passed in by the parent via backend.tr(...)
property string labelOf:   "of"
property string labelUsed: "Used"
property string labelFree: "Free"
```

`usedHuman`, `totalHuman`, and `freeHuman` are pre-formatted strings
supplied by the caller (which obtains them via `backend.formatBytes(...)`
so they are locale-aware). The component does no formatting itself.

The three `labelOf` / `labelUsed` / `labelFree` slots exist because the
component has no direct handle on the backend — `FullRepresentation`
injects them via `backend.tr("of")`, `backend.tr("used")`, `backend.tr("free")`.

### Derived values

```qml
readonly property real frac: totalBytes > 0 ? Math.min(usedBytes / totalBytes, 1) : 0
readonly property int  pct:  Math.round(frac * 100)
readonly property color fillColor:
    frac >= 0.95 ? Kirigami.Theme.negativeTextColor :
    frac >= 0.80 ? Kirigami.Theme.neutralTextColor :
                   Kirigami.Theme.highlightColor
```

The colour thresholds match the old ring (`>= 95 %` → negative / red,
`>= 80 %` → neutral / amber, everything else → highlight / accent).

### Layout — three rows

1. **Headline row** — `"4.2 GB of 5 GB"` on the left (bound to
   `usedHuman + " " + labelOf + " " + totalHuman`) and a `pct` percentage
   on the right, tinted with `fillColor` and bolded. Both labels use
   DemiBold/Bold weight, +1 px font size, and `-0.2` letter spacing for a
   tighter Apple-like feel.
2. **Capsule bar** — a 10 px tall `Item` with two stacked `Rectangle`s:
   a track at 10 % text-colour alpha and a fill clipped to
   `parent.width * frac`, both with a `5 px` radius. The fill has a
   `Behavior on width` (650 ms `OutCubic`) and `Behavior on color`
   (400 ms) so transitions from 0 or across threshold colours are
   smooth. While `syncing`, a `SequentialAnimation on opacity` pulses the
   fill between 1.0 and 0.65 (1100 ms per leg, `InOutSine`).
3. **Legend** — two dot + label pairs side by side:
   - **Used** (filled dot in `fillColor`): `labelUsed + " " + usedHuman`.
   - **Free** (outlined dot, 1.5 px border at 55 % text-colour alpha):
     `labelFree + " " + freeHuman`.
   Both labels are rendered at small-font size, 65 % opacity, Medium weight.

### Why no ring?

The previous radial ring implementation was structurally broken (the
`PathAngleArc`'s centre/radius math drifted on Plasma theme changes),
visually crowded at small sizes, and competed with the rest of the
popup's rectangular language. A flat capsule bar fixes all three: it
tracks the popup width, mirrors the visual vocabulary of KDE's own
System Settings storage pages, and maps directly onto the "X of Y" mental
model users already have from Apple's UI.

---

## 7. `FeatureRow.qml` — the settings toggle row

A 27-line `RowLayout` used for toggle-style settings:

```qml
RowLayout {
    id: root
    property string text: ""
    property bool checked: false
    signal toggled(bool checked)

    Layout.fillWidth: true
    spacing: Kirigami.Units.smallSpacing

    PC3.Label {
        text: root.text
        Layout.fillWidth: true
        font.pixelSize: Kirigami.Theme.smallFont.pixelSize
        font.weight: Font.Medium
    }

    PC3.Switch {
        checked: root.checked
        onToggled: root.toggled(checked)
    }
}
```

Callers bind `checked` to a backend property and handle `toggled` to fire the
appropriate D-Bus method. The switch's `onToggled` signal (not
`onCheckedChanged`) is used so changes made from QML bindings don't
re-trigger the setter in a loop.

Example usage from `FullRepresentation.qml:821-825`:

```qml
FeatureRow {
    text: "Background warmup"
    checked: backend.warmupMode === "background"
    onToggled: (c) => backend.setWarmupMode(c ? "background" : "lazy")
}
```

---

## 8. Theme safety

The plasmoid does not hard-code a single hex colour anywhere. Every brush
is either a theme token from `Kirigami.Theme` or a derivative of one via
`Qt.rgba(token.r, token.g, token.b, alpha)`.

Tokens used:

| Token | Where | Meaning |
|---|---|---|
| `highlightColor` | ring, pills, titles, syncing states, primary buttons | The system accent |
| `highlightedTextColor` | text on filled primary buttons | Contrast-correct for accent fills |
| `textColor` | glass card tints, dividers, labels | Default text |
| `backgroundColor` | status-dot border | Popup background |
| `positiveTextColor` | idle state, "Used" card, download pill, success icon | Green token |
| `neutralTextColor` | auth-required state, "Folders" card, 80–95 % warning | Amber token |
| `negativeTextColor` | error banner, delete pill, sign-out button | Red token |
| `disabledTextColor` | compact status dot fallback | Desaturated token |

Because all tints go through `Qt.rgba(token.r, token.g, token.b, alpha)`, light
and dark Plasma themes both produce the right contrast automatically — there
is no per-theme branching in the QML.

---

## 9. Animation patterns

A small, consistent vocabulary of animation primitives shows up across all
files. Documenting them in one place:

### `Behavior on <property>`

For smooth single-value transitions. Used on:

- `opacity` of the compact tray icon, 300 ms `OutCubic` (`CompactRepresentation.qml:25`)
- `color` of the status dot, 400 ms `ColorAnimation` (`CompactRepresentation.qml:49`)
- `animatedSweep` of the storage ring, 800 ms `OutCubic` (`StorageRing.qml:24`)
- Hydration bar `width`, 400 ms `OutCubic` (`FullRepresentation.qml:672`)
- Status pill `color`, 300 ms (`FullRepresentation.qml:96`)
- Glass card and button hover `color` / `border.color`, 150 ms
- Action button `scale`, 80 ms for press feedback
- Primary button `scale`, 80 ms
- Sign-out button `color` / `border.color`, 150 ms
- Recent file row `color`, 120 ms hover tint
- Success icon `scale`, 500 ms `OutBack` with `overshoot: 2` (a spring pop)

### `SequentialAnimation { loops: Animation.Infinite }`

For repeating effects that should run only while a condition holds:

- Compact status dot **pulse**, 1.0 ↔ 1.3 scale, 600 ms sine per leg.
- Login screen **breathing glow**, 1.0 ↔ 1.08 scale, 2000 ms per leg.
- Storage ring **sync pulse**, 0.65 ↔ 1.0 opacity, 1000 ms per leg.
- Hydration bar **shimmer**, 0.0 → 1.0 shimmerPos over 1400 ms then
  instant 1.0 → 0.0 reset.

Every one of these pairs its `running` binding with an `onRunningChanged`
handler (or equivalent reset) that snaps the animated property back to its
resting value when the animation stops, so nothing is ever left stuck
mid-cycle.

### `NumberAnimation` on initial state

Success icon scale-in via `Component.onCompleted: scale = 1.0` combined with a
`Behavior on scale` using `Easing.OutBack` and `overshoot: 2`. This produces a
springy "pop in" without needing an explicit `SequentialAnimation`.

---

## 10. Putting it together — the end-to-end flow

A typical session looks like:

1. User installs the plasmoid and adds it to the system tray. `Plasmoid.status`
   is `Passive` until the daemon starts, so it sits quietly in the overflow.
2. User starts `linuxicloud-daemon` via `systemctl --user`. Within 2 s the
   plasmoid polls `GetAll`, sees `available = true` and `configured = false`,
   and immediately unlocks `setupVisible = true` → the login screen.
3. User types email + password, taps **Sign In**. `authScreen → authenticating`.
   `backend.authStart(...)` fires via `_authDs`.
4. The daemon responds with `2fa_required`. Either the `_authDs` parser or the
   500 ms polling timer spots it first; either way `authScreen → twofa`.
5. User types the 6-digit code, taps **Verify Code (6/6)**.
   `authScreen → authenticating` again, `backend.submit2FA(code)` fires.
6. Daemon responds with `authenticated`. `authScreen → success`. Success icon
   pops in with its spring; 2 s later the plasmoid runs
   `systemctl --user restart linuxicloud-daemon`; 5 s later `forceSetup` is
   cleared and `authScreen` resets to `login`.
7. With `configured = true`, `setupVisible` evaluates to `false` and the main
   view takes over. The `ColumnLayout` inside the `ScrollView` hydrates itself
   from the polled properties: header + storage ring + stats + recent files +
   actions + settings + system info + account.
8. Every 2 s the polling timer calls `_poll()` and the parsed properties
   propagate through all the bindings — progress bars animate, the status pill
   morphs colour, the tray badge updates, the ring sweep advances, etc.
9. When the user taps **Sign Out** twice, the shell command wipes config and
   cookies and bounces the unit. After restart, the next poll reports
   `Configured = false`, `setupVisible` flips back to `true`, and the login
   screen reappears.

At no point does the plasmoid maintain state that isn't derivable from either
the polled D-Bus snapshot or the short-lived wizard variables (`forceSetup`,
`authScreen`, `authError`). That makes the QML almost entirely reactive — the
daemon is the single source of truth.

---

## Appendix — File/line index

For quick navigation:

- `plasmoid/metadata.json` — package manifest.
- `plasmoid/contents/ui/main.qml:5-43` — `PlasmoidItem`, status, tooltip, badge.
- `plasmoid/contents/ui/DbusBackend.qml:7-46` — property mirror.
- `plasmoid/contents/ui/DbusBackend.qml:50-72` — DataSources + polling timer.
- `plasmoid/contents/ui/DbusBackend.qml:74-113` — `_poll`, `_call`, generic methods, `signOut`, `openUrl`.
- `plasmoid/contents/ui/DbusBackend.qml:116-152` — auth DataSource and methods.
- `plasmoid/contents/ui/DbusBackend.qml:154-170` — `formatBytes`, `relativeTime`.
- `plasmoid/contents/ui/DbusBackend.qml:172-226` — `_parse()` regex decoder.
- `plasmoid/contents/ui/CompactRepresentation.qml:19-59` — icon + status dot + pulse.
- `plasmoid/contents/ui/CompactRepresentation.qml:62-82` — pending badge.
- `plasmoid/contents/ui/FullRepresentation.qml:22-125` — header + status pill.
- `plasmoid/contents/ui/FullRepresentation.qml:147-195` — `setupVisible` logic + auth transitions.
- `plasmoid/contents/ui/FullRepresentation.qml:198-312` — login screen.
- `plasmoid/contents/ui/FullRepresentation.qml:315-336` — authenticating screen.
- `plasmoid/contents/ui/FullRepresentation.qml:339-433` — 2FA screen.
- `plasmoid/contents/ui/FullRepresentation.qml:436-508` — success screen + auto-restart.
- `plasmoid/contents/ui/FullRepresentation.qml:513-1012` — main view ScrollView.
- `plasmoid/contents/ui/FullRepresentation.qml:1018-1409` — inline components.
- `plasmoid/contents/ui/StorageRing.qml:7-145` — storage ring widget.
- `plasmoid/contents/ui/FeatureRow.qml:6-27` — settings toggle row.


---

# LinuxIcloud — Build, Packaging, Deployment & Operations

This document is the authoritative reference for everything that happens
**between a git checkout and a running, debuggable installation** of
LinuxIcloud on a Fedora/RHEL-family host. It covers the CMake build,
the RPM spec, the `build.sh` driver, the systemd/D-Bus integration,
install paths, runtime data layout, and day-to-day operator procedures
(start/stop/logs/debug/fix).

It is written to be **self-contained**: another engineer (or AI) should
be able to clone the tree, produce RPMs, install them on a clean box,
diagnose a failure, and ship a fix using only this document.

---

## Table of contents

1. Project layout
2. CMake build system
3. Manual (non-RPM) build
4. RPM spec — line-by-line
5. `build.sh` — line-by-line
6. Two-package split rationale
7. systemd user service
8. D-Bus activation
9. systemd preset (auto-enable)
10. Installed file inventory
11. User-space data paths
12. Operational procedures (build, install, service, logs)
13. Debugging recipes (D-Bus, SQLite, FUSE, Plasmoid)
14. Common issues and fixes
15. System package dependencies

---

## 1. Project layout

Top of the repo (`/home/nick/Рабочий стол/LinuxIcloud/`):

```
CMakeLists.txt              # Top-level CMake
linuxicloud.spec            # RPM spec (2 packages)
build.sh                    # rpmbuild driver
src/                        # C++ daemon sources
  CMakeLists.txt
  daemon/main.cpp
  service/linuxicloudservice.{cpp,h}
  sync/{syncengine,pythonbridge}.{cpp,h}
  fuse/fusemount.{cpp,h}
  models/{drivenode.h,syncstate.{cpp,h}}
  config/config.{cpp,h}
  dbus/linuxiclouddbusadaptor.h
plasmoid/                   # KDE Plasma 6 widget (QML + metadata.json)
python/icloud_helper.py     # pyicloud bridge (stdio JSON-RPC)
data/
  linuxicloud-daemon.service
  me.linuxicloud.service
  90-linuxicloud.preset
out/                        # Built RPMs land here
```

Note the top-level directory contains a Cyrillic segment
(`Рабочий стол`). This is fine for CMake and rpmbuild **only if
`LINUXICLOUD_BUILD_DIR` points at an ASCII, space-free path** —
`build.sh` enforces this; see section 5.

---

## 2. CMake build system

### 2.1 Top-level `CMakeLists.txt`

File: `/home/nick/Рабочий стол/LinuxIcloud/CMakeLists.txt`

```cmake
cmake_minimum_required(VERSION 3.20)
project(LinuxIcloud VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

add_subdirectory(src)
```

Key decisions:

- **CMake >= 3.20** — required for `%cmake` macro in Fedora and for
  proper Qt6 + `pkg_check_modules` support.
- **Project version `0.1.0`** — kept in sync with the `Version:` field
  of the RPM spec. Bump both places together.
- **C++17** — needed for `std::filesystem`, structured bindings, and
  `std::optional` used in the sync engine.
- **`CMAKE_AUTOMOC ON`** — globally enables Qt's meta-object compiler
  so the daemon's `Q_OBJECT`/`Q_SIGNALS`/`Q_SLOTS` types (and the
  auto-generated D-Bus adaptor) compile without manual `moc` calls.
- The entire build lives under `src/` — top level only descends into it.

### 2.2 Daemon `src/CMakeLists.txt`

File: `/home/nick/Рабочий стол/LinuxIcloud/src/CMakeLists.txt`

**Dependencies located:**

```cmake
find_package(Qt6 REQUIRED COMPONENTS Core Sql Network DBus)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FUSE3 REQUIRED fuse3)
pkg_check_modules(SQLITE3 REQUIRED sqlite3)
```

Qt6 components pulled in:

| Component    | Why                                                    |
|--------------|--------------------------------------------------------|
| `Qt6::Core`  | `QObject`, `QCoreApplication`, signals/slots, QJson    |
| `Qt6::Sql`   | `QSqlDatabase` wrapper over sqlite3 for `SyncState`    |
| `Qt6::Network` | HTTP client used for thumbnails / auxiliary requests |
| `Qt6::DBus`  | Session-bus service + auto-generated adaptor           |

Native libs located via `pkg-config`:

- `fuse3` — provides `libfuse3` (user-space mount implementation).
- `sqlite3` — raw handle used alongside `QSqlDatabase` where needed.

**Sources and headers:**

```cmake
set(DAEMON_SOURCES
    daemon/main.cpp
    service/linuxicloudservice.cpp
    sync/syncengine.cpp
    sync/pythonbridge.cpp
    fuse/fusemount.cpp
    models/syncstate.cpp
    config/config.cpp
)

set(DAEMON_HEADERS
    service/linuxicloudservice.h
    dbus/linuxiclouddbusadaptor.h
    sync/syncengine.h
    sync/pythonbridge.h
    fuse/fusemount.h
    models/drivenode.h
    models/syncstate.h
    config/config.h
)
```

Headers are listed explicitly (not just `.cpp` files) so `AUTOMOC`
sees every `Q_OBJECT` class and generates the matching `moc_*.cpp`.

**Target:**

```cmake
add_executable(linuxicloud-daemon ${DAEMON_SOURCES} ${DAEMON_HEADERS})

target_include_directories(linuxicloud-daemon PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${FUSE3_INCLUDE_DIRS}
    ${SQLITE3_INCLUDE_DIRS}
)

target_compile_definitions(linuxicloud-daemon PRIVATE FUSE_USE_VERSION=35)

target_link_libraries(linuxicloud-daemon PRIVATE
    Qt6::Core
    Qt6::Sql
    Qt6::Network
    Qt6::DBus
    ${FUSE3_LIBRARIES}
    ${SQLITE3_LIBRARIES}
)
```

Notes:

- `FUSE_USE_VERSION=35` is the FUSE 3.x ABI. Never change this without
  also updating `fuse/fusemount.cpp` callback signatures — FUSE is
  source-incompatible between major ABI levels.
- `CMAKE_CURRENT_SOURCE_DIR` is added so every source can include
  headers with the top-level relative path (e.g.
  `#include "sync/syncengine.h"`) without needing `../`.
- Qt6 targets are "modern CMake" — they carry include dirs and
  compile flags transitively, so no explicit `${Qt6_INCLUDE_DIRS}`
  is needed.

### 2.3 Install rules

```cmake
include(GNUInstallDirs)

install(TARGETS linuxicloud-daemon DESTINATION ${CMAKE_INSTALL_BINDIR})

install(FILES ${CMAKE_SOURCE_DIR}/python/icloud_helper.py
    DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/linuxicloud
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                GROUP_READ GROUP_EXECUTE
                WORLD_READ WORLD_EXECUTE
)

install(FILES ${CMAKE_SOURCE_DIR}/data/linuxicloud-daemon.service
    DESTINATION /usr/lib/systemd/user)

install(FILES ${CMAKE_SOURCE_DIR}/data/me.linuxicloud.service
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/dbus-1/services)

install(FILES ${CMAKE_SOURCE_DIR}/data/90-linuxicloud.preset
    DESTINATION /usr/lib/systemd/user-preset)

install(DIRECTORY ${CMAKE_SOURCE_DIR}/plasmoid/
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/plasma/plasmoids/me.linuxicloud.plasmoid
    FILES_MATCHING
    PATTERN "*.json"
    PATTERN "*.qml"
)
```

Key points:

- `GNUInstallDirs` gives us `CMAKE_INSTALL_BINDIR` (`bin`),
  `CMAKE_INSTALL_LIBEXECDIR` (`libexec`), `CMAKE_INSTALL_DATAROOTDIR`
  (`share`) — these **honour `CMAKE_INSTALL_PREFIX`**, which rpmbuild
  sets to `/usr` via the `%cmake` macro.
- The Python helper is explicitly marked executable (0755) in the
  install rule so the daemon's `QProcess` spawn does not require a
  `python3 /path/script.py` prefix.
- The systemd unit and user-preset are installed to **hard-coded
  `/usr/lib/...`** paths, not `%_userunitdir`. This is intentional —
  CMake does not natively know Fedora's unit-dir conventions. The spec
  file's `%files` section then references `%{_userunitdir}` which
  Fedora defines as `/usr/lib/systemd/user`, so the paths line up.
- The plasmoid is installed as a directory, filtered to `*.json` +
  `*.qml`. This deliberately excludes source artifacts
  (`.gitignore`, editor swap files, etc.) from the subpackage.

---

## 3. Manual (non-RPM) build

For local iteration without touching rpmbuild:

```bash
cd ~/Рабочий\ стол/LinuxIcloud
cmake -S . -B build
cmake --build build -j$(nproc)
sudo cmake --install build
```

What this produces:

- `build/src/linuxicloud-daemon` — the compiled binary (run directly
  for quick tests, even without `make install`).
- After `cmake --install`, the system paths listed in section 10
  become populated. You still need to
  `systemctl --user daemon-reload && systemctl --user restart linuxicloud-daemon`
  to pick up changes.

For iteration on the plasmoid only, installing via `kpackagetool6` is
faster than reinstalling the RPM:

```bash
kpackagetool6 -t Plasma/Applet -u plasmoid/
kquitapp6 plasmashell && kstart plasmashell
```

---

## 4. RPM spec — `linuxicloud.spec`

File: `/home/nick/Рабочий стол/LinuxIcloud/linuxicloud.spec`

### 4.1 Header

```spec
Name:           linuxicloud
Version:        0.1.0
Release:        1%{?dist}
Summary:        iCloud Drive daemon for Linux

License:        GPL-3.0-or-later
Source0:        %{name}-%{version}.tar.gz
```

- `%{?dist}` expands to e.g. `.fc43`, giving an RPM named
  `linuxicloud-0.1.0-1.fc43.x86_64.rpm`.
- `Source0` is the tarball that `build.sh` synthesizes and drops into
  `$TOPDIR/SOURCES/`; it must be named exactly
  `linuxicloud-<Version>.tar.gz` and contain a top-level directory of
  the same name.
- `License: GPL-3.0-or-later` — SPDX identifier, required by Fedora
  packaging guidelines.

### 4.2 BuildRequires

```spec
BuildRequires:  cmake >= 3.20
BuildRequires:  gcc-c++
BuildRequires:  qt6-qtbase-devel
BuildRequires:  fuse3-devel
BuildRequires:  sqlite-devel
BuildRequires:  pkgconfig
BuildRequires:  systemd-rpm-macros
```

| Package               | Gives us                                     |
|-----------------------|----------------------------------------------|
| `cmake`               | Build system (3.20+ for `%cmake` macro)      |
| `gcc-c++`             | C++17 compiler                               |
| `qt6-qtbase-devel`    | Core/Sql/Network/DBus headers + CMake files  |
| `fuse3-devel`         | `fuse3.h`, `fuse_lowlevel.h`, pkg-config     |
| `sqlite-devel`        | `sqlite3.h` + pkg-config                     |
| `pkgconfig`           | Needed for `pkg_check_modules`               |
| `systemd-rpm-macros`  | `%systemd_user_post`/`preun`/`postun_with_restart` and `%_userunitdir` / `%_userpresetdir` |

### 4.3 Runtime Requires

```spec
Requires:       fuse3
Requires:       python3
Requires:       python3-pip
```

- `fuse3` — the userspace FUSE runtime (provides `fusermount3` used
  in `ExecStartPre`/`ExecStop`).
- `python3` — the helper interpreter.
- `python3-pip` — **not** used at runtime; it's there so the user can
  install `pyicloud` via pip on demand if the distro does not package
  it. Once `python3-pyicloud` ships in Fedora proper, this should
  become a direct `Requires: python3-pyicloud` and `python3-pip`
  should be dropped.

### 4.4 %description and plasmoid subpackage

```spec
%description
LinuxICloud is a native C++ daemon that mounts iCloud Drive as a local
FUSE filesystem on Linux. Exposes sync status and control over D-Bus.

%package        plasmoid
Summary:        KDE Plasma 6 system tray widget for LinuxICloud
Requires:       %{name} = %{version}-%{release}

%description    plasmoid
KDE Plasma 6 system tray widget for LinuxICloud. Shows iCloud Drive
sync status, storage usage, recent changes, and provides control.
```

The `Requires: %{name} = %{version}-%{release}` pin is strict by
design — a mismatched daemon/plasmoid combo can easily use D-Bus
properties that don't exist yet, so we force a lock-step upgrade.

### 4.5 Build macros

```spec
%prep
%autosetup -n %{name}-%{version}

%build
%cmake
%cmake_build

%install
%cmake_install
```

- `%autosetup` unpacks `Source0` into `%{_builddir}/%{name}-%{version}`
  and applies any patches (none currently).
- `%cmake` invokes CMake with Fedora's standard flags:
  `-DCMAKE_INSTALL_PREFIX=/usr`, the correct `lib`/`libexec` split for
  the arch, `-DCMAKE_BUILD_TYPE=RelWithDebInfo`, and enables hardening
  (`-fstack-protector-strong`, `_FORTIFY_SOURCE=3`, etc.).
- `%cmake_build` runs the parallel build.
- `%cmake_install` runs `cmake --install` into `%{buildroot}`.

### 4.6 Scriptlets

```spec
%post
%systemd_user_post linuxicloud-daemon.service

%preun
%systemd_user_preun linuxicloud-daemon.service

%postun
%systemd_user_postun_with_restart linuxicloud-daemon.service
```

These are the standard systemd **user** scriptlets (note the `_user_`
infix — these differ from the system-service variants):

- `%post` consults the user preset (`90-linuxicloud.preset`) and
  enables the unit for every user on first install. Combined with the
  preset file shipping `enable linuxicloud-daemon.service`, this
  auto-starts the daemon on next login.
- `%preun` disables the unit cleanly on uninstall (only on the
  terminal removal, not on upgrade).
- `%postun_with_restart` restarts the unit on upgrade so the new
  binary actually starts running without requiring the user to log out
  and back in.

### 4.7 %files — the RPM split

```spec
%files
%{_bindir}/linuxicloud-daemon
%{_libexecdir}/linuxicloud/icloud_helper.py
%{_datadir}/dbus-1/services/me.linuxicloud.service
%{_userunitdir}/linuxicloud-daemon.service
%{_userpresetdir}/90-linuxicloud.preset

%files plasmoid
%{_datadir}/plasma/plasmoids/me.linuxicloud.plasmoid/
```

The base `linuxicloud` package contains **zero GUI assets** — a headless
server can install it and run the daemon without pulling in any of KDE.
The plasmoid is a trailing-slash directory so that all QML/JSON files
underneath are owned by that subpackage.

---

## 5. `build.sh` — walk-through

File: `/home/nick/Рабочий стол/LinuxIcloud/build.sh`

### 5.1 Boilerplate + paths

```bash
#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SPEC="$SCRIPT_DIR/linuxicloud.spec"
SRC_DIR="$SCRIPT_DIR/src"
OUTDIR="$SCRIPT_DIR/out"
```

`set -euo pipefail` makes the script abort on any failure, undefined
variable use, or broken pipe. `SCRIPT_DIR` is resolved via `cd + pwd`
so symlinks to `build.sh` work correctly.

### 5.2 Space-safe `_topdir`

```bash
TOPDIR="${LINUXICLOUD_BUILD_DIR:-$HOME/.cache/linuxicloud-rpmbuild}"
if [[ "$TOPDIR" == *" "* ]]; then
    echo "ERROR: TOPDIR path contains spaces. Set LINUXICLOUD_BUILD_DIR to a space-free path." >&2
    TOPDIR="/tmp/linuxicloud-rpmbuild"
    echo "Using fallback: $TOPDIR"
fi
```

`rpmbuild` is famously hostile to whitespace in `_topdir`. The
default `$HOME/.cache/...` is usually safe, but because this repo
lives under `Рабочий стол` we cannot use `$SCRIPT_DIR` for rpmbuild.
The guard rejects any space in `TOPDIR` and falls back to `/tmp`.
To force a specific location:

```bash
LINUXICLOUD_BUILD_DIR=/var/tmp/licbuild ./build.sh
```

### 5.3 Argument parsing

```bash
SKIP_DEPS=0
for arg in "$@"; do
    case "$arg" in
        --skip-deps) SKIP_DEPS=1 ;;
        -h|--help) echo "Usage: $0 [--skip-deps]"; exit 0 ;;
    esac
done
```

Only one option: `--skip-deps` suppresses the `dnf builddep` call.
Use it on iterative rebuilds when you know the deps are already
installed (saves ~3-5 s per build).

### 5.4 Sanity checks and version extraction

```bash
[[ -f "$SPEC" ]] || { echo "ERROR: $SPEC not found" >&2; exit 1; }
[[ -d "$SRC_DIR" ]] || { echo "ERROR: $SRC_DIR not found" >&2; exit 1; }

NAME=$(awk '/^Name:/    {print $2; exit}' "$SPEC")
VERSION=$(awk '/^Version:/ {print $2; exit}' "$SPEC")
TARBALL="${NAME}-${VERSION}.tar.gz"
```

`awk` pulls `Name:` and `Version:` directly from the spec so the
tarball filename always matches `Source0:`. Never set `VERSION`
manually in `build.sh`; always bump the spec.

### 5.5 Rpmbuild tree setup

```bash
echo ">>> Preparing rpmbuild tree at $TOPDIR"
mkdir -p "$TOPDIR"/{BUILD,BUILDROOT,RPMS,SOURCES,SPECS,SRPMS}
mkdir -p "$OUTDIR"
```

Creates the classic rpmbuild layout under `$TOPDIR`:

```
BUILD/       # %_builddir   — unpacked sources, objects
BUILDROOT/   # %buildroot   — staged install tree
RPMS/        # binary .rpms
SOURCES/     # Source0 tarball(s)
SPECS/       # copy of the spec
SRPMS/       # source .rpms
```

### 5.6 Tarball synthesis

```bash
echo ">>> Building source tarball"
TMPDIR_TAR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_TAR"' EXIT

PKGDIR="$TMPDIR_TAR/${NAME}-${VERSION}"
mkdir -p "$PKGDIR"
cp -r "$SCRIPT_DIR/src" "$PKGDIR/"
cp -r "$SCRIPT_DIR/plasmoid" "$PKGDIR/"
cp -r "$SCRIPT_DIR/data" "$PKGDIR/"
cp -r "$SCRIPT_DIR/python" "$PKGDIR/"
cp "$SCRIPT_DIR/CMakeLists.txt" "$PKGDIR/"
for f in LICENSE README.md; do
    [[ -f "$SCRIPT_DIR/$f" ]] && cp "$SCRIPT_DIR/$f" "$PKGDIR/"
done

tar czf "$TOPDIR/SOURCES/$TARBALL" -C "$TMPDIR_TAR" "${NAME}-${VERSION}"
cp "$SPEC" "$TOPDIR/SPECS/"
```

What ships into `Source0`:

| Path in tarball  | From repo        | Required |
|------------------|------------------|----------|
| `src/`           | `src/`           | yes      |
| `plasmoid/`      | `plasmoid/`      | yes      |
| `data/`          | `data/`          | yes      |
| `python/`        | `python/`        | yes      |
| `CMakeLists.txt` | `CMakeLists.txt` | yes      |
| `LICENSE`        | `LICENSE`        | optional |
| `README.md`      | `README.md`      | optional |

Anything outside this list (`.git/`, `build/`, `out/`, editor files,
`.playwright-mcp/`) is **not** copied, which keeps the source tarball
clean and reproducible. The `trap` guarantees the temp dir is
cleaned on exit, even on failure.

### 5.7 Deps + rpmbuild

```bash
if [[ $SKIP_DEPS -eq 0 ]]; then
    echo ">>> Installing build dependencies"
    sudo dnf builddep -y "$SPEC"
else
    echo ">>> Skipping dnf builddep"
fi

echo ">>> Running rpmbuild"
rpmbuild --define "_topdir $TOPDIR" -ba "$TOPDIR/SPECS/$(basename "$SPEC")"
```

- `dnf builddep -y` reads `BuildRequires:` from the spec and installs
  anything missing.
- `rpmbuild -ba` = "build all": both the SRPM and binary RPMs.
- `--define "_topdir ..."` is how we override the default
  `~/rpmbuild` without touching `~/.rpmmacros`.

### 5.8 Collection

```bash
echo ">>> Collecting RPMs"
rm -f "$OUTDIR"/*.rpm
find "$TOPDIR/RPMS" -name '*.rpm' -exec cp -v {} "$OUTDIR/" \;
find "$TOPDIR/SRPMS" -name '*.rpm' -exec cp -v {} "$OUTDIR/" \;

echo ""
echo "Done. RPMs:"
ls -1 "$OUTDIR"/*.rpm 2>/dev/null || echo "(none found)"
echo ""
echo "Install: sudo dnf install $OUTDIR/${NAME}-*.rpm"
```

`out/` is wiped first so old artifacts can't shadow a new build.
Both binary RPMs (two of them, thanks to the subpackage split) plus
the SRPM land in `out/`.

---

## 6. Two-package RPM split

Why not one big RPM:

| Reason                | Explanation                                                                 |
|-----------------------|-----------------------------------------------------------------------------|
| Headless servers      | A headless box (NAS, backup host) can install `linuxicloud` without KDE.    |
| Non-KDE desktops      | GNOME/XFCE/Sway users shouldn't have to install plasma widgets.             |
| Independent lifecycle | The plasmoid can be uninstalled without killing the sync.                   |
| Clean dep graph       | The base RPM only Requires `fuse3`, `python3`. Plasmoid pulls in Plasma.    |
| Smaller upgrades      | Typo-fix-only changes to QML ship as a tiny plasmoid update.                |

The `Requires: %{name} = %{version}-%{release}` pin means that
`dnf upgrade linuxicloud` will pull the matching plasmoid if it is
already installed — you never get version skew.

---

## 7. systemd user service

File: `/home/nick/Рабочий стол/LinuxIcloud/data/linuxicloud-daemon.service`

```ini
[Unit]
Description=LinuxICloud iCloud Drive Daemon
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
ExecStartPre=-/usr/bin/fusermount3 -uz %h/iCloud
ExecStart=/usr/bin/linuxicloud-daemon
ExecStop=-/usr/bin/fusermount3 -uz %h/iCloud
Restart=on-failure
RestartSec=15

# Enable verbose logging
Environment="QT_LOGGING_RULES=*.debug=true;qt.*.debug=false"
Environment="QT_FORCE_STDERR_LOGGING=1"

[Install]
WantedBy=default.target
```

Line-by-line:

- **`[Unit] After=/Wants=network-online.target`** — the daemon fails
  loudly if Apple's servers are unreachable on startup, so we wait
  for `NetworkManager-wait-online` (or systemd-networkd's equivalent)
  to declare the link up.
- **`Type=simple`** — `linuxicloud-daemon` runs in the foreground and
  does not fork. systemd considers it "started" as soon as `exec(2)`
  returns successfully. The D-Bus service file provides the "ready"
  handshake via name acquisition.
- **`ExecStartPre=-/usr/bin/fusermount3 -uz %h/iCloud`** — the leading
  `-` means "ignore failure", and `-uz` does a lazy unmount. This
  cleans up a stale FUSE mount left behind by a crash, so the new
  daemon can remount `~/iCloud` without `EBUSY`.
- **`ExecStart=/usr/bin/linuxicloud-daemon`** — the daemon binary.
- **`ExecStop=-/usr/bin/fusermount3 -uz %h/iCloud`** — symmetric
  cleanup on stop; again `-` because the mount may already be gone.
- **`Restart=on-failure` + `RestartSec=15`** — auto-restart on crash
  with a 15-second back-off to avoid hammering Apple's servers during
  a flapping failure.
- **`Environment="QT_LOGGING_RULES=..."`** — enables every
  `qCDebug()` category (`*.debug=true`) but suppresses Qt's own
  internal noise (`qt.*.debug=false`). This is what makes the
  `[FUSE.create]`, `[SyncEngine.upload]`, `[PyBridge.*]` tags appear in
  `journalctl` by default.
- **`Environment="QT_FORCE_STDERR_LOGGING=1"`** — forces Qt to always
  write to stderr even when the process is not attached to a TTY, so
  systemd-journald captures everything.
- **`WantedBy=default.target`** — this is the **user** session's
  default target (the equivalent of `multi-user.target` for a user
  unit). When the user logs in, systemd starts the daemon.

Install location (via CMake): `/usr/lib/systemd/user/linuxicloud-daemon.service`

Use with `systemctl --user ...`, never `systemctl ...` (the latter is
for system units).

---

## 8. D-Bus activation

File: `/home/nick/Рабочий стол/LinuxIcloud/data/me.linuxicloud.service`

```ini
[D-BUS Service]
Name=me.linuxicloud
Exec=/usr/bin/linuxicloud-daemon
SystemdService=linuxicloud-daemon.service
```

- **`Name=me.linuxicloud`** — the well-known name the daemon
  acquires on the session bus. Every D-Bus client (plasmoid,
  `gdbus`, `dbus-send`, `icloudctl`) addresses this name.
- **`Exec=/usr/bin/linuxicloud-daemon`** — fallback activation
  command used if systemd is not available.
- **`SystemdService=linuxicloud-daemon.service`** — the preferred
  activation path: when a client calls `me.linuxicloud` and no
  process owns the name, `dbus-broker` asks systemd to start this
  **user** unit, then forwards the pending method call once the name
  is taken. This is why the daemon can be started simply by the
  plasmoid opening its D-Bus connection, even if the unit is
  disabled.

Install location: `/usr/share/dbus-1/services/me.linuxicloud.service`.

This is the **session** D-Bus services directory. Never put this file
under `/usr/share/dbus-1/system-services/` — the daemon is explicitly
user-scoped (credentials + FUSE mount live in `$HOME`).

Verify activation is wired up correctly:

```bash
busctl --user list | grep linuxicloud
gdbus introspect --session -d me.linuxicloud -o /me/linuxicloud
```

---

## 9. systemd preset — auto-enable on install

File: `/home/nick/Рабочий стол/LinuxIcloud/data/90-linuxicloud.preset`

```ini
enable linuxicloud-daemon.service
```

Install location: `/usr/lib/systemd/user-preset/90-linuxicloud.preset`.

The `90-` prefix puts it late in the preset evaluation order so
distro/admin presets (`10-*`, `50-*`) win if they explicitly disable
us. The `%systemd_user_post` scriptlet in the spec consults this
file on first install and enables the unit for every user (via
`systemctl --global`-style preset handling).

Effect: a fresh `dnf install linuxicloud` does not require any
`systemctl --user enable` invocation — the unit is enabled
automatically, and the daemon starts on next login / session.

---

## 10. Installed file inventory

From `rpm -ql linuxicloud` and `rpm -ql linuxicloud-plasmoid`:

### `linuxicloud` (base package)

| Path                                                   | Purpose                                   |
|--------------------------------------------------------|-------------------------------------------|
| `/usr/bin/linuxicloud-daemon`                          | Main C++ daemon binary                    |
| `/usr/libexec/linuxicloud/icloud_helper.py`            | Python pyicloud bridge (stdio JSON-RPC)   |
| `/usr/lib/systemd/user/linuxicloud-daemon.service`     | systemd user unit                         |
| `/usr/share/dbus-1/services/me.linuxicloud.service`    | D-Bus session activation                  |
| `/usr/lib/systemd/user-preset/90-linuxicloud.preset`   | Auto-enable on install                    |
| `/usr/lib/.build-id/<hash>`                            | debuginfo build-id link (rpm built-in)    |

### `linuxicloud-plasmoid`

| Path                                                                               | Purpose                              |
|------------------------------------------------------------------------------------|--------------------------------------|
| `/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/`                             | Root directory of the widget         |
| `/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/metadata.json`                | KPackage metadata                    |
| `/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/contents/ui/main.qml`         | Entry point                          |
| `/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/contents/ui/CompactRepresentation.qml` | Panel icon view                 |
| `/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/contents/ui/FullRepresentation.qml`    | Popup view                       |
| `/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/contents/ui/DbusBackend.qml`  | D-Bus client helper                  |
| `/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/contents/ui/FeatureRow.qml`   | Reusable list-row component          |
| `/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/contents/ui/StorageRing.qml`  | Storage-usage donut                  |

---

## 11. User-space data paths

Nothing below is shipped by the RPM; these paths are created at
runtime by the daemon.

| Path                                         | Purpose                                              |
|----------------------------------------------|------------------------------------------------------|
| `~/.config/icloud-linux/config.json`         | Credentials + settings (mode `0600`)                 |
| `~/.config/icloud-linux/cookies/`            | pyicloud session cookies (2FA trust tokens)          |
| `~/.cache/icloud-linux/state.sqlite3`        | `SyncState` database — inode mapping, dirty flags    |
| `~/.cache/icloud-linux/mirror/`              | Local file cache (hydrated content)                  |
| `~/iCloud/`                                  | FUSE mount point                                     |

Points of note:

- **`config.json` must be `0600`** — it holds the Apple ID and
  (optionally) an app-specific password. The daemon refuses to start
  if the permissions are wider.
- **`cookies/`** contains a pyicloud session blob that survives 2FA;
  deleting it forces reauth.
- **`state.sqlite3`** has schema-managed tables. The key one is
  `entries(path, type, hydrated, dirty, tombstone, mtime, size, etag)`.
- **`mirror/`** is a content-addressable cache keyed by etag. Safe to
  delete entirely — contents will rehydrate on demand.
- **`~/iCloud/`** is the FUSE mount point. If you `ls` it and see
  nothing, the daemon is not running or the mount is stale.

---

## 12. Operational procedures

### 12.1 Building RPMs from source

```bash
cd ~/Рабочий\ стол/LinuxIcloud
./build.sh                         # Full build, installs BuildRequires
./build.sh --skip-deps             # Skip `dnf builddep` on rebuilds
LINUXICLOUD_BUILD_DIR=/tmp/lic ./build.sh   # Override _topdir
```

Result: two RPMs + one SRPM in `./out/`.

Install them:

```bash
sudo dnf install out/linuxicloud-*.rpm
# or just the daemon:
sudo dnf install out/linuxicloud-0.1.0-*.x86_64.rpm
```

Upgrade in place:

```bash
sudo dnf upgrade out/linuxicloud-*.rpm
# %postun_with_restart restarts the running daemon automatically
```

Uninstall:

```bash
sudo dnf remove linuxicloud-plasmoid linuxicloud
```

### 12.2 Service management

All commands use `--user`; the daemon is **never** a system service.

```bash
systemctl --user start   linuxicloud-daemon
systemctl --user stop    linuxicloud-daemon
systemctl --user restart linuxicloud-daemon
systemctl --user status  linuxicloud-daemon
systemctl --user enable  linuxicloud-daemon     # Persist across logins
systemctl --user disable linuxicloud-daemon
systemctl --user daemon-reload                   # After editing the unit
```

Common patterns:

```bash
# Full restart + tail logs in one go
systemctl --user restart linuxicloud-daemon && \
  journalctl --user -u linuxicloud-daemon -f

# Is it actually running?
systemctl --user is-active linuxicloud-daemon

# When was it last restarted?
systemctl --user show linuxicloud-daemon -p ActiveEnterTimestamp
```

### 12.3 Logs

```bash
journalctl --user -u linuxicloud-daemon -f                  # Follow
journalctl --user -u linuxicloud-daemon --since "5 min ago" # Recent window
journalctl --user -u linuxicloud-daemon -b                  # Since boot
journalctl --user -u linuxicloud-daemon | grep PyBridge     # Filter
journalctl --user -u linuxicloud-daemon -p err              # Errors only
```

#### Log prefixes (cheat sheet)

Each category corresponds to a `qCDebug()` call site in the C++
source or to a `print()` in `icloud_helper.py`:

| Prefix                         | Source                          | Meaning                                    |
|--------------------------------|---------------------------------|--------------------------------------------|
| `[FUSE.create]`                | `fuse/fusemount.cpp`            | File creation syscall reached the daemon   |
| `[FUSE.write]`                 | `fuse/fusemount.cpp`            | Write buffer received                      |
| `[FUSE.read]`                  | `fuse/fusemount.cpp`            | Read request (triggers hydration)          |
| `[FUSE.release]`               | `fuse/fusemount.cpp`            | File handle closed — upload trigger        |
| `[FUSE.unlink]`                | `fuse/fusemount.cpp`            | Deletion (sets tombstone)                  |
| `[SyncEngine.upload]`          | `sync/syncengine.cpp`           | Upload path — bracketed by `=== TICK START ===` / `=== TICK END ===` |
| `[PyBridge.send] >>>`          | `sync/pythonbridge.cpp`         | JSON-RPC command sent to Python helper     |
| `[PyBridge.recv] <<<`          | `sync/pythonbridge.cpp`         | JSON-RPC response received                 |
| `[upload]`                     | `python/icloud_helper.py`       | pyicloud upload call                       |
| `[list_children]`              | `python/icloud_helper.py`       | Directory listing RPC                      |

A healthy upload tick looks like:

```
=== TICK START ===
[SyncEngine.upload] dirty=1 tombstones=0
[PyBridge.send] >>> {"op":"upload","path":"/Notes/x.md",...}
[upload] /Notes/x.md (1243 bytes) -> ok
[PyBridge.recv] <<< {"ok":true,"etag":"..."}
=== TICK END ===
```

### 12.4 D-Bus debugging

```bash
# Is the name claimed?
busctl --user list | grep linuxicloud

# Full introspection XML
gdbus introspect --session -d me.linuxicloud -o /me/linuxicloud

# Dump all properties at once
gdbus call --session -d me.linuxicloud -o /me/linuxicloud \
  -m org.freedesktop.DBus.Properties.GetAll me.linuxicloud.Manager

# Trigger a sync cycle manually
gdbus call --session -d me.linuxicloud -o /me/linuxicloud \
  -m me.linuxicloud.Manager.ForceSync

# Listen for PropertiesChanged signals
gdbus monitor --session -d me.linuxicloud
```

If `busctl --user list` does not show `me.linuxicloud`, the daemon
either failed to start or failed to register the name — check
`journalctl --user -u linuxicloud-daemon` for
`"Failed to register service"` errors.

### 12.5 Inspecting sync state

```bash
# Look at the entries table
sqlite3 ~/.cache/icloud-linux/state.sqlite3 \
  "SELECT path, type, hydrated, dirty, tombstone FROM entries"

# Files currently needing upload
sqlite3 ~/.cache/icloud-linux/state.sqlite3 \
  "SELECT path FROM entries WHERE dirty=1 AND tombstone=0"

# Files waiting for hydration
sqlite3 ~/.cache/icloud-linux/state.sqlite3 \
  "SELECT path FROM entries WHERE hydrated=0 AND type='file'"

# Schema dump
sqlite3 ~/.cache/icloud-linux/state.sqlite3 ".schema entries"

# Quick look at the on-disk cache
ls -la ~/.cache/icloud-linux/mirror/

# Look at the mount
ls -la ~/iCloud/
mount | grep iCloud
```

**Never** modify `state.sqlite3` while the daemon is running. Stop
the daemon first:

```bash
systemctl --user stop linuxicloud-daemon
sqlite3 ~/.cache/icloud-linux/state.sqlite3 'UPDATE entries SET dirty=0 WHERE path="..."'
systemctl --user start linuxicloud-daemon
```

### 12.6 Plasmoid debugging

```bash
# Reload plasmashell after QML edits
kquitapp6 plasmashell && kstart plasmashell

# Catch QML errors on reload
journalctl --user --since "1 min ago" | grep -iE 'qml|plasma'

# Install a dev copy into $HOME without touching system files
kpackagetool6 -t Plasma/Applet --install  plasmoid/
kpackagetool6 -t Plasma/Applet --upgrade  plasmoid/
kpackagetool6 -t Plasma/Applet --remove   me.linuxicloud.plasmoid

# Ask Plasma where it's loading the widget from
kpackagetool6 -t Plasma/Applet -l | grep linuxicloud
kpackagetool6 -t Plasma/Applet --show me.linuxicloud.plasmoid
```

The plasmoid's `DbusBackend.qml` is the single point of contact with
the daemon — if the widget shows "disconnected", open that file and
confirm the service name / object path / interface strings match the
daemon's registered names (see `src/dbus/linuxiclouddbusadaptor.h`).

---

## 13. Common issues and fixes

### Daemon won't start

```bash
journalctl --user -u linuxicloud-daemon -n 100 --no-pager
```

Likely causes:

- `config.json` missing or wrong permissions — fix with
  `chmod 600 ~/.config/icloud-linux/config.json`.
- Python helper not executable — reinstall the RPM.
- `pyicloud` not installed — `pip install --user pyicloud`.
- Network offline — unit will auto-retry every 15 s.

### Stale FUSE mount (`Transport endpoint is not connected`)

```bash
fusermount3 -uz ~/iCloud
systemctl --user restart linuxicloud-daemon
```

The `-z` flag forces a lazy unmount even if processes still have the
mount open.

### Apple account locked / 2FA required

1. Visit https://iforgot.apple.com and unlock the account (or approve
   the trust request on an Apple device).
2. Delete stale cookies: `rm -rf ~/.config/icloud-linux/cookies/`.
3. Restart the daemon: `systemctl --user restart linuxicloud-daemon`.
4. Watch the journal for a `[PyBridge.recv] <<< {"requires_2fa":true}`
   response; complete the 2FA flow via `icloudctl auth` or the
   plasmoid.

### Multiple plasmoid copies loaded

KDE searches three locations for plasmoids:

```
~/.local/share/plasma/plasmoids/me.linuxicloud.plasmoid/
/usr/local/share/plasma/plasmoids/me.linuxicloud.plasmoid/
/usr/share/plasma/plasmoids/me.linuxicloud.plasmoid/       <-- RPM
```

If you ever ran `kpackagetool6 --install` without later removing it,
the user copy will shadow the RPM version forever. Clean up:

```bash
kpackagetool6 -t Plasma/Applet --remove me.linuxicloud.plasmoid
rm -rf ~/.local/share/plasma/plasmoids/me.linuxicloud.plasmoid
sudo rm -rf /usr/local/share/plasma/plasmoids/me.linuxicloud.plasmoid
kquitapp6 plasmashell && kstart plasmashell
```

### Plasmoid changes not picked up

Plasma caches compiled QML. After editing files in `plasmoid/`:

```bash
rm -rf ~/.cache/plasmashell ~/.cache/ksycoca* ~/.cache/kpackage/
kquitapp6 plasmashell && kstart plasmashell
```

### `dnf install` complains about missing `pyicloud`

`pyicloud` is not yet a Fedora package. Two options:

```bash
pip install --user pyicloud             # per-user
sudo pip install pyicloud               # system-wide
```

Either location is found by the helper script because
`icloud_helper.py` uses the system `python3` resolver.

---

## 14. System package dependencies

Runtime (installed automatically by the RPM):

| Package     | Why                                     |
|-------------|-----------------------------------------|
| `fuse3`     | Provides `libfuse3`, `fusermount3`      |
| `python3`   | Runs `icloud_helper.py`                 |
| `python3-pip` | Lets users install `pyicloud` easily  |
| `qt6-qtbase` | Pulled in as dep of `qt6-qtbase-devel` at build time; runtime libs come via the binary's automatic Requires |
| `sqlite-libs` | Same — automatic `Requires` from `ldd` |

Runtime (install yourself if not present):

```bash
# Fedora native (if/when packaged)
sudo dnf install python3-pyicloud

# Fallback
pip install --user pyicloud
```

Build-time (listed under `BuildRequires:`; `build.sh` installs them
via `dnf builddep`):

```
cmake >= 3.20
gcc-c++
qt6-qtbase-devel
fuse3-devel
sqlite-devel
pkgconfig
systemd-rpm-macros
```

---

## 15. Quick reference card

```bash
# === Build ===
./build.sh                                # full RPM build
./build.sh --skip-deps                    # rebuild, deps already there
sudo dnf install out/linuxicloud-*.rpm    # install

# === Run ===
systemctl --user enable --now linuxicloud-daemon
systemctl --user status linuxicloud-daemon

# === Debug ===
journalctl --user -u linuxicloud-daemon -f
gdbus introspect --session -d me.linuxicloud -o /me/linuxicloud
sqlite3 ~/.cache/icloud-linux/state.sqlite3 \
  "SELECT path,dirty,tombstone FROM entries WHERE dirty=1"

# === Recover ===
fusermount3 -uz ~/iCloud
rm -rf ~/.cache/icloud-linux/mirror
systemctl --user restart linuxicloud-daemon

# === Uninstall ===
sudo dnf remove linuxicloud-plasmoid linuxicloud
rm -rf ~/.config/icloud-linux ~/.cache/icloud-linux
```

That's the complete build-to-operation lifecycle. Every command, path,
and config key above is taken directly from the files listed at the
top of this document and from `rpm -ql` on a real install.
