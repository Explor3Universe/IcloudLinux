# How it works

```
 Dolphin, any program        window (linuxicloud)      widget (plasmashell)
         │                            └──────────┬──────────────┘
         │ FUSE                                  │ D-Bus, QML module "…linuxicloud"
 ┌───────▼───────────────────────────────────────▼───────────────┐
 │ linuxicloud-daemon                                            │
 │                                                               │
 │  mount ─── trashfolder          dbusinterface                 │
 │     │            │                    │                       │
 │     └────────────┴──── library ───────┤     service           │
 │                       │      │        │     (session state,   │
 │             contentcache   transfers ─┘      settings, mount) │
 │                       │      │                                │
 │  cloud/:   http ── session ── drive                           │
 └───────────────────────┬───────────────────────────────────────┘
                         │ HTTPS                    linuxicloud-login
                      iCloud  ◄──── Apple's page in Qt WebEngine ─┘
```

| Part | What it does |
|---|---|
| `src/cloud` | The web protocol. Blocking calls on top of libcurl, usable from any thread. |
| `src/daemon/library` | The drive as a tree that fills up as it is looked at, and every change to it. |
| `src/daemon/contentcache` | Contents of files, block by block, with read-ahead. |
| `src/daemon/transfers` | Uploads and downloads with progress, retries and cancelling. |
| `src/daemon/mount`, `trashfolder` | The FUSE filesystem. |
| `src/daemon/service`, `desktop` | Signing in, the state of the connection, suspend; places, notifications, Plasma's job list. |
| `src/daemon/networkwatch` | Which way the packets to iCloud take, from the kernel's routing table. |
| `src/login` | A window with Apple's sign-in page. A process of its own, so that the browser engine is gone afterwards. |
| `src/ui` | The QML module both faces are made of: models over D-Bus and the common components. |
| `src/app`, `plasmoid` | The window and the widget. |

## No synchronisation

There is no timer and no local mirror.

- **Listing.** A folder is listed when someone opens it. What is known already is shown at once and, if it is older than
  ten seconds, refreshed in the background; views are told if something is different. Opening a folder also lists up to
  six of its subfolders, so that the next click is instant.
- **Reading.** Files are fetched in blocks of 1 MiB with ranged requests. Sequential reading widens the read-ahead up to
  32 MiB over several connections. Blocks end up in `~/.cache/linuxicloud/content`, oldest out first (2 GB by default).
  Opening a file whose folder was listed more than ten seconds ago asks iCloud first whether there is a newer version.
- **Writing.** The first write turns a file into a *draft* in `~/.local/state/linuxicloud/drafts`, with a note next to it
  that says where it belongs, which version it is based on and whose account it is for. The draft is uploaded shortly
  after the last writer has closed it, and removed once iCloud has it. Drafts found at startup are sent then.
- **Replacing.** Programs save by writing a new file and renaming it over the old one. The library recognises that and
  uploads the draft as a new version of the existing document (`modify_file`), which keeps its history and its links.
- **Deleting.** What is deleted disappears at once and is reported to iCloud a moment later, in one request. If a folder
  is emptied and removed (`rm -r`), only the folder is sent, so it can be restored whole.

## The connection

- **Small requests** of all threads share one HTTP/2 connection per server (`cloud/multiplexer`), like in a browser.
  **Contents** travel on connections of their own, up to a few side by side. Two minutes after the last request
  everything is closed, and nothing wakes the computer up any more.
- **A dead connection** is noticed by the lack of any packet from the other side, after 12 seconds, or 45 in the middle
  of a file. That says nothing about a server that takes its time: listing the trash may well take Apple ten seconds.
- **Changes of the network** come from the kernel (netlink), whoever makes them: NetworkManager, a VPN, a script. What
  is under way on an address that no longer leads out fails at once and is repeated over the new way.
- **Without a connection** requests wait for up to 15 seconds after the loss, reading for up to 60, and then fail right
  away. The service looks again after 3 seconds, 6, 12 … 5 minutes, and at once when the network changes or someone asks
  for a file. Uploads and deletions wait and go on by themselves.
- **Before the computer sleeps**, logind grants the daemon a moment to let changes under way finish.
- **A request that changes something** never leaves the computer twice. libcurl would do that if a connection it has
  kept open breaks; `HttpRequest::once` forbids it. `Error::unclear` says that the answer got lost and one has to look,
  `Error::rejected` that nothing has happened.
- **After an upload** only the last step is repeated if that one fails. The contents are at Apple already.
- **The session** ends only when Apple says so twice, a few seconds apart. Answers of anything else in between, like the
  login page of a hotel, do not count: Apple's servers call themselves `AppleHttpServer`.
- **Proxies** are those of the desktop's settings.
- systemd restarts the service if it hangs (`WatchdogSec`).

## Rules that keep files safe

- A draft never replaces a version it was not based on. If another device was faster, both are kept: `report.docx` and
  `report 2.docx`.
- What was not finished never replaces a finished version. If the daemon stops or the power fails while a program is
  writing, the draft comes back as `report (recovered).docx`.
- Changes that iCloud has not seen are not thrown away with the file: deleting it in the window or with the file manager
  puts them into the trash of the computer. Only `rm` is taken at its word.
- An open file is bound to the file it was opened as, not to its name. If another file takes its place, writing goes on
  into the old one, as in any Unix file system.
- Nothing is erased for good before a fresh look into iCloud's trash.
- A request that changes something is sent once. If the answer gets lost, the daemon looks for the result before it tries
  again.

`tests/integration.py`, section "What must never happen", has a test for each of these.

## Signing in

Apple changes how signing in works often: SRP, codes from devices, keys, a WebSocket to its push service. Instead of
following that, `linuxicloud-login` shows the real page and waits for the request with which the page opens the iCloud
session (`accountLogin`). The tokens in it, and the cookies, are what the daemon needs. They go to the daemon through a
pipe and then into the keyring. With them the daemon can renew the session by itself, until Apple ends it for good after
some weeks or months.

## Things Apple does

Found out by trying, December 2026:

- `update/documents` with `add_file` and a taken name either fails with `UNIQUE_FIELD_FAILURE` or, with `allow_conflict`,
  creates "name 2". `modify_file` with the id of the existing document replaces its contents.
- `renameItems` to a taken name silently creates "name 2". `createFolders` with a taken name answers 200 with the status
  `UNKNOWN`.
- Any two changes at the same time, also from different devices: 409 `ZONE_BUSY`. Changes are therefore sent one by one
  and repeated when turned away.
- `deleteItems` erases an item for good wherever it is, not only in the trash. `Library::erase` looks into the trash first.
- Download addresses are signed for 60 minutes and support ranges.
- Everything speaks HTTP/2. Seven listings over one connection take as long as over seven.
- `accountLogin` turns down an old token with 400 and the reason 9000, everything else says 421 without its cookies.
- Right after something was moved to the trash, a listing of the trash may not show it yet.
- File names keep whatever Unicode form they came in. macOS likes it decomposed; the library composes them.
- Pages, Keynote and similar documents may be folders. They download as an archive with a size of its own.

## D-Bus

Service and interface `io.github.Explor3Universe.LinuxIcloud`, object `/io/github/Explor3Universe/LinuxIcloud`.

- Properties, each a dictionary, announced with `PropertiesChanged`: `Status` (state, error, name, email, mountPoint,
  mounted), `Storage` (used, total, parts), `Settings` (mount, cacheLimit, cacheUsed).
- States: `starting`, `signed-out`, `signing-in`, `connecting`, `approval`, `online`, `offline`.
- `SignIn`, `CancelSignIn`, `SignOut`
- `List(folder, refresh)`, `Recent(count)`, `CreateFolder(parent, name)`, `Rename(id, name)`, `Move(ids, folder)`,
  `Trash(ids)`; an empty folder id means the top of the drive
- `ListTrash`, `Restore(ids)`, `Erase(ids)`
- `Upload(files, folder)`, `Download(ids, directory)`, `Transfers`, `CancelTransfer(id)`, `RetryTransfer(id)`,
  `ClearTransfers`
- `RefreshStorage`, `SetMountEnabled(on)`, `SetCacheLimit(bytes)`, `ClearCache`
- Signals: `FolderChanged(id)`, `TrashChanged`, `TransferChanged(transfer)`, `TransferRemoved(id)`
- Errors: `…LinuxIcloud.Error.` plus `network`, `server`, `signed_out`, `not_found`, `exists`, `quota`, `refused`,
  `cancelled`, `protocol` or `io`

```bash
gdbus call --session -d io.github.Explor3Universe.LinuxIcloud -o /io/github/Explor3Universe/LinuxIcloud \
    -m io.github.Explor3Universe.LinuxIcloud.List "" false
```

## Tests

`tests/integration.py` starts the real daemon with its own bus, its own directories and `tests/fakeicloud.py`, and uses
the mounted folder the way programs do. The fake server can be slow, busy, full or refuse, see its head. Whatever turns
out to be different at Apple belongs into it. `tests/networkwatch.cpp` plays with networks in a namespace of its own.
