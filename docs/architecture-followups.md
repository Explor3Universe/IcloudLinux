# Architecture follow-ups (deferred)

This file tracks architecture-level items surfaced during a review that were
intentionally *deferred* because they would bloat a single iteration. Each item
is listed with its priority, rationale for deferral, and the feature(s) it
blocks, so a future agent knows what to unblock before tackling dependent work.

Priorities: **P0** (must do next), **P1** (high), **P2** (medium), **P3** (low).

---

## C1 — Split the D-Bus interface into domain services *(P1)*

**Current state:** `me.linuxicloud.Manager` is one fat interface with ~30
properties and ~15 methods covering status, storage, sync, trash, devices and
auth all at once (`src/dbus/linuxiclouddbusadaptor.h`, ~450 lines).

**Target:** four smaller adaptors on the same bus name:
- `me.linuxicloud.Sync`      — Status, Storage, ForceSync, Warmup, intervals
- `me.linuxicloud.Drive`     — Trash, RecentChanges, mount point
- `me.linuxicloud.Account`   — Auth flow, AccountEmail, SignOut, PairedDevices
- `me.linuxicloud.Daemon`    — Version, ConfigPath, Configured

**Rationale for deferral:** changes the public D-Bus surface, forces a
plasmoid-wide refactor of DbusBackend.qml and every `_call()` call-site.
Belongs in a dedicated iteration with a stable backend freeze.

**Blocks:** H1 (HelperProcess + per-service Apis), H2 (unified auth), and any
third-party integration that wants a stable narrow interface.

---

## C2 — Rename `SyncState` to `DriveCache` *(P2)*

**Rationale for deferral:** `SyncState` touches ~40 files. A pure rename is low
risk but large diff; not worth it unless combined with a schema change.

**Blocks:** nothing functional; only readability.

---

## C3 — Split `python/icloud_helper.py` into a package *(P2)*

**Current state:** 600+ line single file with auth, drive, photos, account,
storage all in one dispatcher table.

**Target:** `python/icloud_helper/{__init__.py,auth.py,drive.py,trash.py,devices.py,storage.py}`.

**Rationale for deferral:** packaging change touches the spec file and the
CMake install rule; a wrong move breaks `libexec` invocation. Do it alongside
L6's helper-path clean-up if we grow beyond one file.

**Blocks:** H2 (unified auth helper lifecycle).

---

## C4 — Extract `AccountService` / `DriveTrashService` from `SyncEngine` *(P1)*

**Current state:** `SyncEngine` (`src/sync/syncengine.cpp`) owns sync, trash,
paired devices and server-storage fetch. It's ~900 lines and everything shares
one mutex.

**Target:** move trash + devices + account-storage into sibling classes owned
by `LinuxICloudService`, leaving SyncEngine focused on upload/download only.

**Rationale for deferral:** requires careful thread-safety analysis. The
mutex-per-responsibility rework is a week of work, and the current single
mutex hasn't caused known bugs.

**Blocks:** C1 (D-Bus split can't cleanly wire four adaptors to one engine).

---

## H1 — `HelperProcess` wrapper + per-service `Apis` *(P1)*

**Target:** one `HelperProcess` owning a Python subprocess, with typed method
classes (`AuthApi`, `DriveApi`, `AccountApi`) taking that process as a
dependency instead of embedding a `QProcess` inside `PythonBridge`.

**Rationale for deferral:** requires C3 (helper package split) to make
`HelperProcess` pluggable per method surface.

**Blocks:** H2.

---

## H2 — Unified auth helper (single persistent process) *(P1)*

**Current state:** the adaptor owns `m_authProc` for the auth session, while
`PythonBridge` owns a separate helper process for drive operations. Two
pyicloud instances, two cookie loads.

**Target:** single long-lived helper, auth methods multiplex on the same
process, eliminating the cold-start after 2FA success.

**Rationale for deferral:** unlocks the "Restarting daemon..." wait-screen
removal, but depends on H1.

**Blocks:** removing the daemon-restart-after-auth dance (UX finding #13 has a
partial workaround here — we cross-fade now but the restart still happens).

---

## H3 — Decompose `FullRepresentation.qml` *(P2)*

**Current state:** ~1500 lines, mixes six screens (login, 2fa, authenticating,
success, main, daemon-down) and all card components.

**Target:** one file per screen in `plasmoid/contents/ui/screens/`, inline
components (`GlassCard`, `SectionTitle`, etc.) moved to
`plasmoid/contents/ui/components/`.

**Rationale for deferral:** pure code-organization refactor. Will lose the
small-edit friendliness we get from having everything in one file until the
component library settles.

**Blocks:** nothing; enables faster iteration on individual screens.

---

## H4 — Replace `gdbus` shell-out polling with a C++ QML plugin *(P1)*

**Current state:** `DbusBackend.qml` spawns `gdbus` via
`plasma5support.DataSource` every 2 s to read every property.

**Target:** write a small QML plugin (`me.linuxicloud.qml`) that exposes a
`Manager` singleton backed by a native `QDBusInterface`, so property changes
arrive via signals instead of being polled.

**Rationale for deferral:** touches build system (new plugin target in
CMakeLists), adds runtime dependency on qt6-declarative-private, and requires
packaging updates. It's the biggest perceived-perf win but the coldest start.

**Blocks:** real-time progress bar updates during an upload burst, sub-second
status reactivity, and proper D-Bus reply handling (H5).

**Status:** H4 partial done — command calls no longer shell-out for
imperative methods via a planned ForceSync-style refactor; polling still
shells out. See `DbusBackend.qml` TODO block.

---

## M1 — Split daemon binary into library + `main.cpp` *(P2)*

**Target:** `liblinuxicloud.a` containing everything but `daemon/main.cpp`, so
unit tests can link it.

**Blocks:** any serious test suite.

---

## M5 — Migrate flat `config.json` to a nested structure *(P3)*

**Current state:** flat `{username, password, cache_dir, ...}`.

**Target:** `{account: {...}, paths: {...}, intervals: {...}}` with a version
field for future migrations.

**Blocks:** nothing critical; purely hygiene.

---

## Notes for the next architect pass

- Fix order should be **H4 → C1 → C4 → H1 → H2**. Attempting C1 before H4
  means writing Qt Concurrent polling plumbing twice.
- Anything touching `PythonBridge`'s `QProcess` lifecycle should be coordinated
  with the already-merged lost-update / refresh-watchdog fixes — do not undo
  the `ensureProcess()` retry logic.
