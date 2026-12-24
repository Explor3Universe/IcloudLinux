#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs the real daemon against the fake iCloud and uses the mounted folder the
way programs do. Needs FUSE and dbus-daemon, no account and no network.

    integration.py path/to/linuxicloud-daemon [test name ...]
"""

import contextlib
import errno
import hashlib
import json
import os
import random
import re
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path

HERE = Path(__file__).parent
DAEMON = sys.argv.pop(1) if len(sys.argv) > 1 and os.access(sys.argv[1], os.X_OK) else "linuxicloud-daemon"
NAME = "io.github.Explor3Universe.LinuxIcloud"
ROOT = "FOLDER::com.apple.CloudDocs::root"
TRASH = "FOLDER::com.apple.CloudDocs::TRASH_ROOT"
BUS = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=/tmp</listen>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
"""


def wait_for(check, what, timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if result := check():
            return result
        time.sleep(0.05)
    raise AssertionError(f"timed out: {what}")


class Wire:
    """The way to the server, with a pair of pliers."""

    def __init__(self, port):
        self.port, self.ends, self.intact = port, [], True
        self.plug = socket.create_server(("127.0.0.1", 0))
        self.url = f"http://127.0.0.1:{self.plug.getsockname()[1]}"
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            near, _ = self.plug.accept()
            if not self.intact:
                near.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b"\1\0\0\0\0\0\0\0")
                near.close()
                continue
            far = socket.create_connection(("127.0.0.1", self.port))
            self.ends += [near, far]
            for source, sink in ((near, far), (far, near)):
                threading.Thread(target=self.pump, args=(source, sink), daemon=True).start()

    def pump(self, source, sink):
        with contextlib.suppress(OSError):
            while data := source.recv(65536):
                sink.sendall(data)
        for end in (source, sink):
            with contextlib.suppress(OSError):
                end.shutdown(socket.SHUT_RDWR)

    def cut(self):
        self.intact = False
        for end in self.ends:
            with contextlib.suppress(OSError):
                end.shutdown(socket.SHUT_RDWR)
        self.ends = []

    def mend(self):
        self.intact = True


class Drive(unittest.TestCase):
    def setUp(self):
        self.home = Path(tempfile.mkdtemp(prefix="linuxicloud-", dir=os.environ.get("TEST_DIR")))
        self.mount = self.home / "iCloud"
        self.server = subprocess.Popen([sys.executable, HERE / "fakeicloud.py"], stdout=subprocess.PIPE, text=True)
        self.url = f"http://127.0.0.1:{int(self.server.stdout.readline())}"
        # A bus that starts nothing by itself. Services like the document portal
        # would otherwise take the place of the real ones in the user's session.
        (self.home / "runtime").mkdir(mode=0o700)
        (self.home / "bus.conf").write_text(BUS)
        self.bus = subprocess.Popen(["dbus-daemon", f"--config-file={self.home}/bus.conf", "--print-address=1", "--nofork"],
                                    stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        self.env = os.environ | {
            "DBUS_SESSION_BUS_ADDRESS": (address := self.bus.stdout.readline().strip()),
            "DBUS_SYSTEM_BUS_ADDRESS": address,
            "XDG_RUNTIME_DIR": str(self.home / "runtime"),
            "LINUXICLOUD_TEST_SERVER": self.url,
            "LINUXICLOUD_SESSION_FILE": str(self.home / "session.json"),
            "QT_FORCE_STDERR_LOGGING": "1",
            "QT_LOGGING_RULES": "linuxicloud.http.debug=true",
        } | {f"XDG_{kind}_HOME": str(self.home / kind.lower()) for kind in ("CONFIG", "CACHE", "STATE", "DATA")}
        (self.home / "config/linuxicloud").mkdir(parents=True)
        (self.home / "config/linuxicloud/linuxicloud.conf").write_text(f"[General]\nmountPoint={self.mount}\n")
        (self.home / "session.json").write_text(json.dumps({"sessionToken": "good", "clientId": "test"}))
        self.log = open(self.home / "log", "w")
        self.daemon = None
        self.addCleanup(self.clean_up)
        self.start()

    def clean_up(self):
        if self.daemon.poll() is None:
            self.stop()
        self.assertFalse(os.path.ismount(self.mount), "still mounted")
        for process in (self.bus, self.server):
            process.kill()
            process.wait()
            process.stdout.close()
        self.log.close()
        if sys.exc_info()[0] or not self._outcome.success or os.environ.get("KEEP"):
            print((self.home / "log").read_text()[-3000:], file=sys.stderr)
        shutil.rmtree(self.home, ignore_errors=True)

    def start(self):
        self.daemon = subprocess.Popen([DAEMON], env=self.env, stderr=self.log)
        wait_for(lambda: os.path.ismount(self.mount), "mount")

    def stop(self):
        self.daemon.send_signal(signal.SIGTERM)
        self.assertEqual(self.daemon.wait(10), 0)

    def crash(self):
        self.daemon.kill()
        self.daemon.wait()

    def post(self, path, body):
        request = urllib.request.Request(self.url + path, json.dumps(body).encode(), {"X-Test": "1"})
        while True:
            try:
                with urllib.request.urlopen(request) as answer:
                    return json.load(answer)
            except urllib.error.HTTPError as error:
                if b"ZONE_BUSY" not in error.read():
                    raise
                time.sleep(0.02)

    def control(self, **change):
        return self.post("/control", change)

    def cloud(self, folder=ROOT):
        """What iCloud has, seen from another device: {name: item}."""
        items = self.post("/retrieveItemDetailsInFolders", [{"drivewsid": folder}])[0]["items"]
        return {i["name"] + (f".{i['extension']}" if "extension" in i else ""): i for i in items}

    def contents(self, item):
        with urllib.request.urlopen(f"{self.url}/ws/z/download/by_id?document_id={item['docwsid']}") as answer:
            url = json.load(answer)["data_token"]["url"]
        with urllib.request.urlopen(url) as answer:
            return answer.read()

    def arrives(self, name, data, folder=ROOT):
        def there():
            item = self.cloud(folder).get(name)
            return item if item and self.contents(item) == data else None
        return wait_for(there, f"{name} in iCloud")

    def put(self, name, data, folder=ROOT):
        """Another device adds a file."""
        slot = self.post("/ws/z/upload/web", {})[0]
        body = (b"--b\r\nContent-Disposition: form-data; name=\"files\"; filename=\"f\"\r\n"
                b"Content-Transfer-Encoding: binary\r\n\r\n" + data + b"\r\n--b--\r\n")
        request = urllib.request.Request(slot["url"], body, {"Content-Type": "multipart/form-data; boundary=b"})
        with urllib.request.urlopen(request) as answer:
            stored = json.load(answer)["singleFile"]
        self.post("/ws/z/update/documents", {
            "command": "add_file", "document_id": slot["document_id"], "allow_conflict": True,
            "data": {"signature": stored["fileChecksum"]}, "mtime": time.time() * 1000,
            "path": {"path": name, "starting_document_id": folder.split("::")[2]}})
        return self.cloud(folder)[name]

    def call(self, method, *arguments):
        result = subprocess.run(["gdbus", "call", "--session", "-d", NAME, "-o", "/" + NAME.replace(".", "/"),
                                 "-m", f"{NAME}.{method}", *arguments], env=self.env, capture_output=True, text=True)
        return result.stdout + result.stderr

    def properties(self):
        return subprocess.run(["gdbus", "call", "--session", "-d", NAME, "-o", "/" + NAME.replace(".", "/"), "-m",
                               "org.freedesktop.DBus.Properties.GetAll", NAME],
                              env=self.env, capture_output=True, text=True).stdout

    # ── Writing ────────────────────────────────────────────────────────

    def test_write_and_read_back(self):
        data = random.randbytes(3_000_000)
        (self.mount / "photo.jpg").write_bytes(data)
        self.assertEqual((self.mount / "photo.jpg").read_bytes(), data)
        self.arrives("photo.jpg", data)
        self.assertEqual((self.mount / "photo.jpg").read_bytes(), data)

    def test_empty_file(self):
        (self.mount / "empty").touch()
        self.arrives("empty", b"")

    def test_append_keeps_the_document(self):
        before = self.put("log.txt", b"one\n")
        with open(self.mount / "log.txt", "ab") as file:
            file.write(b"two\n")
        after = self.arrives("log.txt", b"one\ntwo\n")
        self.assertEqual(before["docwsid"], after["docwsid"])

    def test_write_in_the_middle(self):
        data = bytearray(random.randbytes(2_500_000))
        self.put("disk.img", bytes(data))
        with open(self.mount / "disk.img", "r+b") as file:
            file.seek(1_200_000)
            file.write(b"changed")
        data[1_200_000:1_200_007] = b"changed"
        self.arrives("disk.img", bytes(data))

    def test_truncate(self):
        self.put("a.txt", b"0123456789")
        os.truncate(self.mount / "a.txt", 4)
        self.arrives("a.txt", b"0123")
        with open(self.mount / "a.txt", "w") as file:
            file.write("new")
        self.arrives("a.txt", b"new")

    def test_editor_saves_through_a_temporary_file(self):
        before = self.put("letter.odt", b"old")
        (self.mount / ".goutputstream-X1").write_bytes(b"new version")
        os.replace(self.mount / ".goutputstream-X1", self.mount / "letter.odt")
        self.assertEqual((self.mount / "letter.odt").read_bytes(), b"new version")
        after = self.arrives("letter.odt", b"new version")
        self.assertEqual(before["docwsid"], after["docwsid"], "should be a new version, not a new file")
        self.assertEqual(list(self.cloud()), ["letter.odt"])
        self.assertEqual(self.cloud(TRASH), {})

    def test_scratch_files_stay_here(self):
        (self.mount / ".~lock.letter.odt#").write_text("me")
        (self.mount / "film.mkv.part").write_text("half")
        time.sleep(1.5)
        self.assertEqual(self.cloud(), {})
        os.rename(self.mount / "film.mkv.part", self.mount / "film.mkv")
        self.arrives("film.mkv", b"half")
        os.remove(self.mount / ".~lock.letter.odt#")
        self.assertEqual(os.listdir(self.mount), ["film.mkv"])

    def test_opening_for_writing_alone_changes_nothing(self):
        before = self.put("a.txt", b"same")
        with open(self.mount / "a.txt", "r+b") as file:
            self.assertEqual(file.read(), b"same")
        time.sleep(1.2)
        self.assertEqual(self.cloud()["a.txt"]["etag"], before["etag"])

    def test_rename_while_sending(self):
        data = random.randbytes(1_500_000)
        self.control(bandwidth=1_000_000)
        (self.mount / "draft.bin").write_bytes(data)
        time.sleep(1.4)
        os.rename(self.mount / "draft.bin", self.mount / "final.bin")
        self.control(bandwidth=0)
        self.arrives("final.bin", data)
        wait_for(lambda: list(self.cloud()) == ["final.bin"], "only the new name")

    def test_delete_while_sending(self):
        self.control(bandwidth=500_000)
        (self.mount / "oops.bin").write_bytes(random.randbytes(1_000_000))
        time.sleep(1.2)
        os.remove(self.mount / "oops.bin")
        self.control(bandwidth=0)
        time.sleep(1.5)
        self.assertEqual(self.cloud(), {})

    def test_write_again_while_sending(self):
        self.control(bandwidth=800_000)
        (self.mount / "a.bin").write_bytes(random.randbytes(1_000_000))
        time.sleep(1.2)
        (self.mount / "a.bin").write_bytes(b"last word")
        self.control(bandwidth=0)
        self.arrives("a.bin", b"last word")
        time.sleep(1)
        self.assertEqual(list(self.cloud()), ["a.bin"], "no second copy")

    def test_other_devices_get_in_the_way(self):
        stop = threading.Event()

        def other_device():
            while not stop.is_set():
                self.post("/createFolders", {"destinationDrivewsId": ROOT, "folders": [{"clientId": "x", "name": "/"}]})
                time.sleep(0.05)

        device = threading.Thread(target=other_device)
        device.start()
        try:
            for number in range(8):
                (self.mount / f"{number}.txt").write_text(str(number))
            (self.mount / "folder").mkdir()
            wait_for(lambda: len(self.cloud()) == 9, "everything", 30)
        finally:
            stop.set()
            device.join()

    def test_copy_a_tree(self):
        source = self.home / "source"
        for number in range(12):
            folder = source / f"folder {number % 3}" / "deeper"
            folder.mkdir(parents=True, exist_ok=True)
            (folder / f"file {number}.txt").write_text(f"contents {number}")
        shutil.copytree(source, self.mount / "copy")
        self.assertEqual(subprocess.run(["diff", "-r", source, self.mount / "copy"]).returncode, 0)

        def everything():
            top = self.cloud(self.cloud()["copy"]["drivewsid"])
            return sum(len(self.cloud(self.cloud(f["drivewsid"])["deeper"]["drivewsid"])) for f in top.values()) == 12
        wait_for(everything, "all files")

    # ── Reading ────────────────────────────────────────────────────────

    def test_reads_only_what_is_asked_for(self):
        data = random.randbytes(40_000_000)
        self.put("film.mp4", data)
        with open(self.mount / "film.mp4", "rb", buffering=0) as file:
            file.seek(30_000_000)
            self.assertEqual(file.read(1000), data[30_000_000:30_001_000])
        size = sum(f.stat().st_blocks * 512 for f in (self.home / "cache/linuxicloud/content").iterdir())
        self.assertLess(size, 6_000_000)

    def test_reads_large_files_whole(self):
        data = random.randbytes(50_000_000)
        self.put("large.bin", data)
        digest = hashlib.file_digest(open(self.mount / "large.bin", "rb"), "sha1").hexdigest()
        self.assertEqual(digest, hashlib.sha1(data).hexdigest())

    def test_second_read_needs_no_network(self):
        self.put("a.bin", random.randbytes(2_000_000))
        first = (self.mount / "a.bin").read_bytes()
        subprocess.run(["sh", "-c", f"dd of='{self.mount}/a.bin' oflag=nocache conv=notrunc,fdatasync count=0 2>&-"])
        before = self.control()["counters"]["ranges"]
        self.assertEqual((self.mount / "a.bin").read_bytes(), first)
        self.assertEqual(self.control()["counters"]["ranges"], before)

    def test_read_survives_hiccups(self):
        data = random.randbytes(5_000_000)
        self.put("a.bin", data)
        os.listdir(self.mount)
        self.control(fail=2)
        self.assertEqual((self.mount / "a.bin").read_bytes(), data)

    # ── Names ──────────────────────────────────────────────────────────

    def test_decomposed_names(self):
        self.put("Йод и ёж.txt", b"x")  # as macOS writes them
        self.assertEqual((self.mount / "Йод и ёж.txt").read_bytes(), b"x")

    def test_missing_and_existing(self):
        with self.assertRaises(FileNotFoundError):
            open(self.mount / "nothing")
        (self.mount / "folder").mkdir()
        with self.assertRaises(FileExistsError):
            (self.mount / "folder").mkdir()
        (self.mount / "folder/file").write_text("x")
        with self.assertRaises(OSError):
            (self.mount / "folder").rmdir()

    def test_move_between_folders(self):
        self.put("a.txt", b"a")
        (self.mount / "one").mkdir()
        os.rename(self.mount / "a.txt", self.mount / "one/b.txt")
        self.assertEqual((self.mount / "one/b.txt").read_bytes(), b"a")
        self.assertIn("b.txt", self.cloud(self.cloud()["one"]["drivewsid"]))
        self.assertNotIn("a.txt", self.cloud())

    def test_replace_one_cloud_file_with_another(self):
        self.put("a.txt", b"a")
        self.put("b.txt", b"b")
        os.replace(self.mount / "a.txt", self.mount / "b.txt")
        self.assertEqual((self.mount / "b.txt").read_bytes(), b"a")
        self.assertEqual(list(self.cloud()), ["b.txt"])
        self.assertEqual(list(self.cloud(TRASH)), ["b.txt"])

    # ── Trash ──────────────────────────────────────────────────────────

    def test_delete_goes_to_recently_deleted(self):
        self.put("a.txt", b"a")
        os.remove(self.mount / "a.txt")
        self.assertEqual(os.listdir(self.mount), [])
        wait_for(lambda: self.cloud() == {}, "file to go")
        self.assertIn("a.txt", self.cloud(TRASH))

    def test_folder_goes_to_the_trash_in_one_piece(self):
        folder = self.mount / "folder"
        (folder / "sub").mkdir(parents=True)
        for number in range(5):
            (folder / f"{number}.txt").write_text("x")
            (folder / f"sub/{number}.txt").write_text("x")
        item = self.cloud()["folder"]["drivewsid"]
        wait_for(lambda: len(self.cloud(item)) == 6, "upload")
        inner = self.cloud(item)["sub"]["drivewsid"]
        wait_for(lambda: len(self.cloud(inner)) == 5, "upload")
        wait_for(lambda: "'pending': <true>" not in self.call("List", item, "false") + self.call("List", inner, "false"),
                 "drafts to settle")
        self.control(latency=0.25)
        shutil.rmtree(folder)
        wait_for(lambda: self.cloud() == {}, "folder to go")
        self.assertEqual(list(self.cloud(TRASH)), ["folder"])
        self.assertEqual(len(self.cloud(item)), 6, "with everything in it")

    def test_delete_and_create_again_at_once(self):
        self.put("a.txt", b"old")
        os.remove(self.mount / "a.txt")
        (self.mount / "a.txt").write_bytes(b"new")
        self.arrives("a.txt", b"new")
        self.assertEqual(list(self.cloud()), ["a.txt"])
        (self.mount / "d").mkdir()
        (self.mount / "d").rmdir()
        (self.mount / "d").mkdir()
        self.assertIn("d", self.cloud())

    def test_delete_right_before_shutdown(self):
        self.put("a.txt", b"a")
        os.remove(self.mount / "a.txt")
        self.stop()
        self.assertEqual(self.cloud(), {})

    def test_desktop_trash_and_back(self):
        self.put("a.txt", b"a")
        trash = self.mount / f".Trash-{os.getuid()}"
        (trash / "info/a.txt.trashinfo").write_text("[Trash Info]\nPath=a.txt\n")
        os.rename(self.mount / "a.txt", trash / "files/a.txt")
        self.assertIn("a.txt", self.cloud(TRASH))
        self.assertEqual(self.cloud(), {}, "nothing about the trash itself may be uploaded")
        self.assertEqual(os.listdir(trash / "files"), ["a.txt"])
        self.assertEqual((trash / "files/a.txt").read_bytes(), b"a")
        os.rename(trash / "files/a.txt", self.mount / "a.txt")
        self.assertIn("a.txt", self.cloud())
        os.rename(self.mount / "a.txt", trash / "files/a.txt")
        os.remove(trash / "files/a.txt")
        self.assertEqual(self.cloud(TRASH), {})

    def test_never_erases_what_was_restored_elsewhere(self):
        item = self.put("a.txt", b"a")
        trash = self.mount / f".Trash-{os.getuid()}"
        os.rename(self.mount / "a.txt", trash / "files/a.txt")
        self.post("/putBackItemsFromTrash", {"items": [{"drivewsid": item["drivewsid"]}]})
        os.remove(trash / "files/a.txt")  # still listed here
        self.assertIn("a.txt", self.cloud())

    def test_starts(self):
        self.assertEqual(os.listdir(self.mount), [])

    def test_unmounted_from_outside(self):
        subprocess.run(["fusermount3", "-u", self.mount], check=True)
        wait_for(lambda: "'mounted': <false>" in self.properties(), "daemon to notice")
        self.call("SetMountEnabled", "false")
        self.call("SetMountEnabled", "true")
        wait_for(lambda: os.path.ismount(self.mount), "mount")

    # ── Bad weather ────────────────────────────────────────────────────

    def test_nothing_is_lost_in_a_crash(self):
        os.listdir(self.mount)
        self.control(fail=1000)
        (self.mount / "important.txt").write_text("do not lose me")
        time.sleep(1.2)
        self.crash()
        self.control(fail=0)
        self.start()
        self.assertEqual((self.mount / "important.txt").read_text(), "do not lose me")
        self.arrives("important.txt", b"do not lose me")

    def test_session_renews_itself(self):
        self.put("a.txt", b"a")
        self.control(expire=True)
        self.assertEqual(os.listdir(self.mount), ["a.txt"])

    def test_full_storage_is_reported_and_retried(self):
        self.control(quota=True)
        (self.mount / "big.bin").write_bytes(b"big")
        wait_for(lambda: "'quota'" in self.call("Transfers"), "quota error")
        self.assertEqual((self.mount / "big.bin").read_bytes(), b"big")
        self.control(quota=False)
        self.call("RetryTransfer", "1")
        self.arrives("big.bin", b"big")

    def test_changes_from_other_devices_show_up(self):
        os.listdir(self.mount)
        self.put("new.txt", b"n")
        self.call("List", "", "true")
        self.assertEqual(os.listdir(self.mount), ["new.txt"])

    # ── What must never happen ─────────────────────────────────────────

    def save_like_an_editor(self, name, data):
        temporary = self.mount / f".goutputstream-{random.random()}"
        temporary.write_bytes(data)
        os.replace(temporary, self.mount / name)

    def test_two_quick_saves(self):
        self.put("a.txt", b"0")
        self.control(latency=0.4)
        self.save_like_an_editor("a.txt", b"first save, quite long")
        time.sleep(1.6)  # the first one is on its way
        self.save_like_an_editor("a.txt", b"second")
        self.control(latency=0)
        self.arrives("a.txt", b"second")
        time.sleep(1)
        self.assertEqual((self.mount / "a.txt").read_bytes(), b"second")
        self.assertEqual(self.contents(self.cloud()["a.txt"]), b"second")
        self.assertEqual(list(self.cloud()), ["a.txt"])

    def replace(self, name, data):
        """Another device saves a new version."""
        item = self.cloud()[name]
        new = self.put("tmp-upload", data)
        self.post("/deleteItems", {"items": [{"drivewsid": new["drivewsid"]}]})
        self.post("/ws/z/update/documents", {
            "command": "modify_file", "document_id": item["docwsid"], "allow_conflict": False,
            "data": {"signature": hashlib.sha1(data).hexdigest()}, "path": {"path": name, "starting_document_id": "root"}})

    def test_reads_the_version_of_another_device(self):
        for new in (b"a much longer text from the phone", b"short"):
            self.put("a.txt", b"A text of its own")
            self.call("List", "", "true")
            self.assertEqual((self.mount / "a.txt").read_bytes(), b"A text of its own")
            self.replace("a.txt", new)
            time.sleep(10.5)
            self.assertEqual((self.mount / "a.txt").read_bytes(), new)
            self.assertEqual((self.mount / "a.txt").stat().st_size, len(new))
            os.remove(self.mount / "a.txt")
            wait_for(lambda: self.cloud() == {}, "file to go")

    def test_changed_here_and_there(self):
        self.put("a.txt", b"original")
        with open(self.mount / "a.txt", "ab") as file:
            file.write(b" + here")
            file.flush()
            self.replace("a.txt", b"written on the phone")
        wait_for(lambda: len(self.cloud()) == 2, "both versions")
        self.assertEqual({name: self.contents(item) for name, item in self.cloud().items()},
                         {"a.txt": b"written on the phone", "a 2.txt": b"original + here"})
        self.assertEqual(sorted(os.listdir(self.mount)), ["a 2.txt", "a.txt"])

    def test_stopped_while_a_program_is_writing(self):
        self.put("report.txt", b"finished version")
        file = open(self.mount / "report.txt", "r+b", buffering=0)
        file.write(b"HALF")
        os.fsync(file.fileno())
        self.stop()
        try:
            file.close()
        except OSError:
            pass
        self.start()
        self.arrives("report (recovered).txt", b"HALFshed version")
        self.assertEqual(self.contents(self.cloud()["report.txt"]), b"finished version")

    def test_killed_while_a_program_is_writing(self):
        self.put("report.txt", b"finished version")
        file = open(self.mount / "report.txt", "wb", buffering=0)
        file.write(b"half")
        self.crash()
        try:
            file.close()
        except OSError:
            pass
        self.start()
        self.arrives("report (recovered).txt", b"half")
        self.assertEqual(self.contents(self.cloud()["report.txt"]), b"finished version")

    def test_draft_emptied_by_a_power_cut(self):
        self.put("a.txt", b"good")
        with open(self.mount / "a.txt", "ab") as file:
            file.write(b" and more")
            self.control(quota=True)
        wait_for(lambda: "'quota'" in self.call("Transfers"), "quota error")
        self.crash()
        for draft in (self.home / "state/linuxicloud/drafts").glob("*.draft"):
            os.truncate(draft, 0)
        self.control(quota=False)
        self.start()
        self.arrives("a (recovered).txt", b"")
        self.assertEqual(self.contents(self.cloud()["a.txt"]), b"good")

    def test_folder_switched_off_and_on_again(self):
        self.put("a.txt", b"1")
        file = open(self.mount / "a.txt", "ab", buffering=0)
        file.write(b"2")
        self.call("SetMountEnabled", "false")
        wait_for(lambda: not os.path.ismount(self.mount), "unmount")
        self.call("SetMountEnabled", "true")
        wait_for(lambda: os.path.ismount(self.mount), "mount")
        (self.mount / "a.txt").write_bytes(b"3")
        self.arrives("a.txt", b"3")
        self.arrives("a (recovered).txt", b"12")

    def test_readers_see_what_others_write(self):
        self.put("log.txt", b"one\n")
        with open(self.mount / "log.txt", "rb", buffering=0) as reader:
            self.assertEqual(reader.read(), b"one\n")
            for line in (b"two\n", b"three\n", b"four\n"):
                with open(self.mount / "log.txt", "ab") as writer:
                    writer.write(line)
            self.assertEqual(reader.read(), b"two\nthree\nfour\n")
            self.arrives("log.txt", b"one\ntwo\nthree\nfour\n")
            time.sleep(0.3)
            reader.seek(0)
            self.assertEqual(reader.read(), b"one\ntwo\nthree\nfour\n")

    def test_sqlite(self):
        path = str(self.home / "test.db")
        with contextlib.closing(sqlite3.connect(path)) as new:
            new.execute("create table t(x)")
            new.commit()
        self.put("test.db", Path(path).read_bytes())
        one, two = (sqlite3.connect(self.mount / "test.db", timeout=5) for _ in range(2))
        self.assertEqual(two.execute("select count(*) from t").fetchone(), (0,))
        for number in range(40):
            with (one, two)[number % 2] as connection:
                connection.execute("insert into t values (?)", (number,))
        one.close()
        two.close()
        with contextlib.closing(sqlite3.connect(self.mount / "test.db")) as check:
            self.assertEqual(check.execute("select count(*) from t").fetchone(), (40,))
        wait_for(lambda: self.contents(self.cloud()["test.db"]) == (self.mount / "test.db").read_bytes(), "upload")

    @unittest.skipUnless(shutil.which("git"), "needs git")
    def test_git(self):
        git = lambda *arguments: subprocess.run(["git", "-C", self.mount / "repo", "-c", "user.name=a", "-c", "user.email=a@b",
                                                 *arguments], check=True, capture_output=True, text=True).stdout
        self.control(latency=0.02)
        (self.mount / "repo").mkdir()
        git("init", "-q")
        for number in range(6):
            (self.mount / "repo/file.txt").write_text(str(number))
            git("add", ".")
            git("commit", "-q", "-m", str(number))
        self.assertEqual(len(git("log", "--oneline").splitlines()), 6)
        git("fsck", "--strict")
        self.assertEqual(git("status", "--porcelain"), "")

    def test_half_written_files_wait(self):
        self.put("a.txt", b"good")
        with open(self.mount / "a.txt", "ab") as file:
            file.write(b"!")
        with open(self.mount / "a.txt", "r+b", buffering=0) as file:
            file.write(b"half")
            time.sleep(2)
            self.assertEqual(self.contents(self.cloud()["a.txt"]), b"good")
            file.write(b" and whole")
        self.arrives("a.txt", b"half and whole")

    def test_full_folder_in_the_trash_is_not_empty(self):
        (self.mount / "folder/sub").mkdir(parents=True)
        (self.mount / "folder/sub/a.txt").write_text("a")
        folder = self.cloud()["folder"]["drivewsid"]
        sub = self.cloud(folder)["sub"]["drivewsid"]
        self.arrives("a.txt", b"a", sub)
        trash = self.mount / f".Trash-{os.getuid()}/files"
        os.rename(self.mount / "folder", trash / "folder")
        subprocess.run(["find", trash, "-mindepth", "1", "-type", "d", "-empty", "-delete"], check=True)
        with self.assertRaises(OSError):
            (trash / "folder").rmdir()
        self.assertEqual((trash / "folder/sub/a.txt").read_text(), "a")
        self.assertEqual(list(self.cloud(TRASH)), ["folder"])
        self.assertEqual(list(self.cloud(sub)), ["a.txt"])
        shutil.rmtree(trash / "folder")
        self.assertEqual(self.cloud(TRASH), {})

    def trash_here(self):
        return {p.name: p.read_bytes() for p in (self.home / "data/Trash/files").glob("*")}

    def test_trashing_unsent_files_keeps_them(self):
        self.put("old.txt", b"old")
        self.control(quota=True)
        (self.mount / "new.txt").write_bytes(b"only here")
        with open(self.mount / "old.txt", "ab") as file:
            file.write(b" and new")
        (self.mount / "folder").mkdir()
        (self.mount / "folder/inside.txt").write_bytes(b"inside")
        (self.mount / "folder/.directory").write_bytes(b"junk")
        for name in ("new.txt", "old.txt", "folder"):
            identity = re.search(rf"'id': <'([^']+)'>[^}}]*'name': <'{name}'>", self.call("List", "", "false"))[1]
            self.call("Trash", f"['{identity}']")
        self.assertEqual(os.listdir(self.mount), [])
        self.assertEqual(self.trash_here(), {"new.txt": b"only here", "old.txt": b"old and new", "inside.txt": b"inside"})
        self.control(quota=False)
        wait_for(lambda: sorted(self.cloud(TRASH)) == ["folder", "old.txt"], "iCloud's trash")
        time.sleep(1.2)
        self.assertEqual(self.cloud(), {}, "nothing comes back")

    def test_desktop_trash_with_unsent_changes(self):
        self.put("a.txt", b"old")
        self.control(quota=True)
        with open(self.mount / "a.txt", "ab") as file:
            file.write(b" and new")
        trash = self.mount / f".Trash-{os.getuid()}/files"
        os.rename(self.mount / "a.txt", trash / "a.txt")
        self.assertEqual((trash / "a.txt").read_bytes(), b"old and new")

    def test_failed_replacement_harms_nobody(self):
        self.put("a.txt", b"a")
        self.put("b.txt", b"b")
        os.listdir(self.mount)
        self.control(quota=True)
        with open(self.mount / "b.txt", "ab") as file:
            file.write(b" unsent")
        self.post("/deleteItems", {"items": [{"drivewsid": self.cloud()["a.txt"]["drivewsid"]}]})
        with self.assertRaises(OSError):
            os.replace(self.mount / "a.txt", self.mount / "b.txt")
        self.assertEqual((self.mount / "b.txt").read_bytes(), b"b unsent")
        self.assertIn("b.txt", self.cloud())

    def test_names_in_other_encodings(self):
        for name in ("файл".encode("cp1251"), "лайф".encode("cp1251")):
            with self.assertRaises(OSError) as caught:
                open(os.fsencode(self.mount) + b"/" + name + b".txt", "wb")
            self.assertEqual(caught.exception.errno, errno.EILSEQ)

    def test_drafts_belong_to_an_account(self):
        self.control(quota=True)
        (self.mount / "private.txt").write_bytes(b"of the first account")
        wait_for(lambda: "'quota'" in self.call("Transfers"), "quota error")
        self.call("SignOut")
        wait_for(lambda: not os.path.ismount(self.mount), "unmount")
        self.stop()
        self.control(quota=False)
        for token, files in (("other", []), ("good", ["private.txt"])):
            (self.home / "session.json").write_text(json.dumps({"sessionToken": token, "clientId": "test"}))
            self.control(expired=True)
            self.start()
            time.sleep(1.5)
            self.assertEqual(os.listdir(self.mount), files)
            self.assertEqual(list(self.cloud()), files)
            self.stop()
        self.start()

    def test_more_files_than_descriptors(self):
        self.stop()
        self.control(quota=True)
        self.daemon = subprocess.Popen(["prlimit", "--nofile=150:150", DAEMON], env=self.env, stderr=self.log)
        wait_for(lambda: os.path.ismount(self.mount), "mount")
        for number in range(300):
            (self.mount / f"{number}").write_text("x")
        self.assertEqual(len(os.listdir(self.mount)), 300)

    def test_stops_while_calls_are_waiting(self):
        for number in range(12):
            self.post("/createFolders", {"destinationDrivewsId": ROOT, "folders": [{"clientId": "x", "name": str(number)}]})
        self.control(latency=1)
        calls = [subprocess.Popen(["gdbus", "call", "--session", "-d", NAME, "-o", "/" + NAME.replace(".", "/"), "-m",
                                   f"{NAME}.Recent", "5"], env=self.env, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL) for _ in range(3)]
        time.sleep(0.5)
        self.stop()
        for call in calls:
            call.wait()

    def test_stops_quickly_without_an_answer(self):
        self.put("a.txt", b"a")
        os.remove(self.mount / "a.txt")
        (self.mount / "b.txt").write_text("b")
        self.control(hang=True)
        started = time.monotonic()
        self.stop()
        self.assertLess(time.monotonic() - started, 9)
        self.control(hang=False)

    def test_waiting_programs_can_be_interrupted(self):
        self.control(hang=True)
        process = subprocess.Popen(["ls", self.mount], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(0.5)
        process.send_signal(signal.SIGINT)
        process.wait(4)
        self.control(hang=False)

    def test_slow_files_do_not_block_others(self):
        self.put("slow.bin", random.randbytes(30_000_000))
        (self.mount / "local.txt").write_text("here")
        os.listdir(self.mount)
        self.control(hang=True)
        readers = [subprocess.Popen(["dd", f"if={self.mount}/slow.bin", "bs=4k", "count=1", f"skip={256 * n}"],
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) for n in range(20)]
        time.sleep(0.5)
        started = time.monotonic()
        self.assertEqual((self.mount / "local.txt").read_text(), "here")
        self.assertLess(time.monotonic() - started, 2)
        self.control(hang=False)
        for reader in readers:
            reader.wait()

    def test_temporary_file_already_on_its_way(self):
        self.put("index", b"old")
        self.control(latency=0.5)
        (self.mount / "index.new").write_bytes(b"new")
        time.sleep(1.8)
        os.replace(self.mount / "index.new", self.mount / "index")
        self.control(latency=0)
        self.arrives("index", b"new")
        wait_for(lambda: list(self.cloud()) == ["index"], "no leftovers")
        self.assertEqual(os.listdir(self.mount), ["index"])

    def test_handle_on_a_replaced_file(self):
        self.put("a.txt", b"old")
        with open(self.mount / "a.txt", "r+b", buffering=0) as old:
            self.save_like_an_editor("a.txt", b"new")
            old.write(b"XXX")
        self.arrives("a.txt", b"new")
        self.assertEqual((self.mount / "a.txt").read_bytes(), b"new")

    def test_lost_answer_leaves_no_second_copy(self):
        os.listdir(self.mount)
        self.control(lose_answer=1)
        (self.mount / "report.txt").write_bytes(b"report")
        self.arrives("report.txt", b"report")
        self.control(latency=0)
        time.sleep(7)
        self.assertEqual(list(self.cloud()), ["report.txt"])
        self.assertEqual(os.listdir(self.mount), ["report.txt"])
        self.assertNotIn("true", re.findall(r"'pending': <(\w+)>", self.call("List", "", "true")))

    def names(self):
        return sorted(self.cloud()) + sorted(self.cloud(TRASH))

    def test_our_own_uploads_are_no_conflict(self):
        """Lists, saves and late answers in all orders, and nobody else around."""
        self.put("doc.txt", b"0")
        self.control(late_answer=0.4)
        for number in range(8):
            self.save_like_an_editor("doc.txt", b"version %d" % number)
            for _ in range(4):
                time.sleep(random.uniform(0.1, 0.4))
                self.call("List", "", "true")
        self.arrives("doc.txt", b"version 7")
        time.sleep(1.5)
        self.assertEqual(self.names(), ["doc.txt"])
        self.assertEqual(os.listdir(self.mount), ["doc.txt"])

    def test_lost_answer_for_a_new_version(self):
        for crash in (False, True):
            self.put(f"{crash}.txt", b"old")
            self.call("List", "", "true")
            self.control(lose_answer=1)
            with open(self.mount / f"{crash}.txt", "ab") as file:
                file.write(b" and new")
            self.arrives(f"{crash}.txt", b"old and new")
            if crash:
                self.crash()
                self.start()
            time.sleep(6.5)
            with open(self.mount / f"{crash}.txt", "ab") as file:
                file.write(b"er")
            self.arrives(f"{crash}.txt", b"old and newer")
        self.assertEqual(self.names(), ["False.txt", "True.txt"])

    def test_replacing_a_file_that_is_just_being_sent(self):
        self.control(late_answer=0.5)
        for number, wait in enumerate((0.7, 0.85, 1.0, 1.15, 1.3)):
            self.put(f"a{number}", b"new")
            self.call("List", "", "true")
            (self.mount / f"b{number}").write_bytes(b"old")
            time.sleep(wait)
            os.replace(self.mount / f"a{number}", self.mount / f"b{number}")
            self.assertEqual((self.mount / f"b{number}").read_bytes(), b"new")
        self.control(late_answer=0)
        for number in range(5):
            self.arrives(f"b{number}", b"new")
        wait_for(lambda: sorted(self.cloud()) == [f"b{n}" for n in range(5)], "only the new ones")

    def test_deleting_a_moment_after_saving(self):
        for number in range(12):
            path = self.mount / f"{number}"
            path.write_text("x")
            time.sleep(0.78 + number * 0.005)  # when the upload is due
            path.unlink()
        wait_for(lambda: self.cloud() == {}, "all to go")
        self.assertIsNone(self.daemon.poll())

    def test_killed_during_an_atomic_save(self):
        for number in range(4):
            self.put(f"{number}", b"good")
        self.call("List", "", "true")
        self.control(quota=True)
        for number in range(4):
            with open(self.mount / f"{number}", "ab") as file:
                file.write(b"!")
        saver = threading.Thread(target=lambda: [self.save_like_an_editor(f"{n}", b"saved") for n in range(4)])
        saver.start()
        time.sleep(random.uniform(0, 0.02))
        self.daemon.kill()
        try:
            saver.join()
        except OSError:
            pass
        self.daemon.wait()
        self.control(quota=False)
        self.start()
        time.sleep(2)
        for number in range(4):
            # Under its own name, or next to a good version if there was doubt.
            kept = {p.read_bytes() for p in (self.mount / f"{number}", self.mount / f"{number} (recovered)") if p.exists()}
            self.assertTrue(kept & {b"good!", b"saved"}, kept)
            self.assertIn((self.mount / f"{number}").read_bytes(), (b"good", b"good!", b"saved"))

    def test_many_edits_in_one_folder(self):
        for number in range(60):
            self.put(f"{number}", b"old")
        self.call("List", "", "true")
        for number in range(60):
            (self.mount / f"{number}").write_text("new")
        started = time.monotonic()
        wait_for(lambda: all(i["size"] == 3 and self.contents(i) == b"new" for i in self.cloud().values()), "uploads", 30)
        self.assertLess(time.monotonic() - started, 15)

    def test_old_readers_do_not_spoil_a_new_version(self):
        old, new = random.randbytes(400_000), random.randbytes(400_100)
        self.put("a.bin", old)
        self.call("List", "", "true")
        with open(self.mount / "a.bin", "rb", buffering=0) as reader:
            reader.read(1000)
            self.replace("a.bin", new)
            self.call("List", "", "true")
            with self.assertRaises(OSError):
                while reader.read(100_000):
                    pass
            self.assertEqual((self.mount / "a.bin").read_bytes(), new)

    def test_appending_after_a_conflict(self):
        self.put("log.txt", b"start\n")
        with open(self.mount / "log.txt", "ab", buffering=0) as log:
            log.write(b"one\n")
            self.replace("log.txt", b"!")
            self.call("List", "", "true")
            log.write(b"two\n")
            log.write(b"three\n")
        self.arrives("log 2.txt", b"start\none\ntwo\nthree\n")
        self.assertEqual(self.contents(self.cloud()["log.txt"]), b"!")

    def test_folder_emptied_in_the_trash_and_restored(self):
        (self.mount / "folder").mkdir()
        (self.mount / "folder/a.txt").write_text("a")
        folder = self.cloud()["folder"]["drivewsid"]
        self.arrives("a.txt", b"a", folder)
        trash = self.mount / f".Trash-{os.getuid()}/files"
        os.rename(self.mount / "folder", trash / "folder")
        os.remove(trash / "folder/a.txt")
        os.rename(trash / "folder", self.mount / "folder")
        os.rename(self.mount / "folder", trash / "folder")
        self.assertEqual(os.listdir(trash / "folder"), ["a.txt"])
        with self.assertRaises(OSError):
            (trash / "folder").rmdir()

    def test_switching_off_does_not_block_the_service(self):
        self.control(hang=True)
        process = subprocess.Popen(["ls", self.mount], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(0.4)
        started = time.monotonic()
        self.call("SetMountEnabled", "false")
        self.assertIn("mountPoint", self.properties())
        self.assertLess(time.monotonic() - started, 1)
        process.wait(3)
        self.control(hang=False)

    def test_same_name_on_both_sides(self):
        os.listdir(self.mount)
        self.control(quota=True)
        (self.mount / "a.txt").write_bytes(b"here")
        self.put_while_full("a.txt", b"there")
        self.call("List", "", "true")
        self.assertEqual({p.name: p.read_bytes() for p in self.mount.iterdir()}, {"a.txt": b"there", "a 2.txt": b"here"})

    def put_while_full(self, name, data):
        self.control(quota=False)
        self.put(name, data)
        self.control(quota=True)

    def test_slash_in_a_name(self):
        self.control(quota=True)
        (self.mount / "invoice.txt").write_bytes(b"i")
        identity = re.search(r"'id': <'([^']+)'>", self.call("List", "", "false"))[1]
        self.call("Rename", identity, "Invoice 12/26.txt")
        self.assertEqual(os.listdir(self.mount), ["Invoice 12:26.txt"])
        target = self.home / "downloads"
        target.mkdir()
        self.call("Download", f"['{identity}']", str(target))
        wait_for(lambda: (target / "Invoice 12:26.txt").exists(), "download")
        self.assertEqual((target / "Invoice 12:26.txt").read_bytes(), b"i")

    def test_second_daemon_keeps_out(self):
        second = subprocess.run([DAEMON], env=self.env, capture_output=True, timeout=5)
        self.assertEqual(second.returncode, 1)
        (self.mount / "a.txt").write_text("a")
        self.arrives("a.txt", b"a")

    def test_nothing_gets_under_the_mount(self):
        self.crash()
        subprocess.run(["fusermount3", "-uqz", self.mount])
        with self.assertRaises(PermissionError):
            (self.mount / "lost.txt").write_text("x")
        self.start()
        self.assertEqual(os.listdir(self.mount), [])

    def test_mount_point_behind_a_link(self):
        self.stop()
        (self.home / "real").mkdir()
        (self.home / "link").symlink_to(self.home / "real")
        (self.home / "config/linuxicloud/linuxicloud.conf").write_text(f"[General]\nmountPoint={self.home}/link/iCloud\n")
        self.mount = self.home / "real/iCloud"
        self.start()

    # ── Signing in ─────────────────────────────────────────────────────

    def state(self):
        return re.search(r"'state': <'([\w-]+)'>", self.properties())[1]

    def test_sign_out_and_in(self):
        self.put("a.txt", b"a")
        self.call("SignOut")
        wait_for(lambda: not os.path.ismount(self.mount), "unmount")
        self.assertEqual(self.state(), "signed-out")
        wait_for(lambda: not (self.home / "session.json").exists(), "session to be forgotten")
        self.stop()

        window = self.home / "login"
        window.write_text("""#!/bin/sh\necho '{"sessionToken": "good", "domain": "icloud.com", "cookies": []}'\n""")
        window.chmod(0o755)
        self.env["LINUXICLOUD_LOGIN"] = str(window)
        self.daemon = subprocess.Popen([DAEMON], env=self.env, stderr=self.log)
        wait_for(lambda: self.properties() and self.state() == "signed-out", "daemon")
        self.call("SignIn")
        wait_for(lambda: os.path.ismount(self.mount), "mount")
        self.assertEqual(os.listdir(self.mount), ["a.txt"])
        wait_for((self.home / "session.json").exists, "session to be saved")
        self.assertEqual((self.home / "session.json").stat().st_mode & 0o777, 0o600)

    def test_sign_in_right_after_signing_out(self):
        self.stop()
        window = self.home / "login"
        window.write_text("""#!/bin/sh\necho '{"sessionToken": "good", "domain": "icloud.com", "cookies": []}'\n""")
        window.chmod(0o755)
        self.env["LINUXICLOUD_LOGIN"] = str(window)
        self.start()
        self.control(latency=0.6)
        self.call("SignOut")
        self.call("SignIn")
        wait_for(lambda: self.state() == "online" and os.path.ismount(self.mount), "new session")
        time.sleep(1)
        self.assertEqual(self.state(), "online")

    def test_closed_sign_in_window(self):
        self.call("SignOut")
        self.stop()
        self.env["LINUXICLOUD_LOGIN"] = "/bin/false"
        self.daemon = subprocess.Popen([DAEMON], env=self.env, stderr=self.log)
        wait_for(lambda: self.properties() and self.state() == "signed-out", "daemon")
        self.call("SignIn")
        wait_for(lambda: self.state() == "signed-out", "window to be closed")

    def test_session_ended_by_apple(self):
        self.stop()
        (self.home / "session.json").write_text(json.dumps({"sessionToken": "bad", "clientId": "test"}))
        self.control(expired=True)
        self.daemon = subprocess.Popen([DAEMON], env=self.env, stderr=self.log)
        wait_for(lambda: self.properties() and self.state() == "signed-out", "end of the session")

    # ── The connection ─────────────────────────────────────────────────

    def through_wire(self):
        self.stop()
        wire = Wire(int(self.url.rsplit(":", 1)[1]))
        self.env["LINUXICLOUD_TEST_SERVER"] = wire.url
        self.start()
        return wire

    def test_connections_are_reused(self):
        self.call("List", "", "true")
        before = self.control()["counters"]["connections"]
        for number in range(6):
            self.assertNotIn("Error", self.call("CreateFolder", "", str(number)))
        # One of them is this question itself.
        self.assertLessEqual(self.control()["counters"]["connections"] - before, 2)
        self.assertEqual(len(self.cloud()), 6)

    def test_nothing_is_sent_twice_behind_our_back(self):
        """libcurl would, if a connection it had kept open breaks."""
        self.call("CreateFolder", "", "first")
        self.control(lose_answer=1)
        self.assertIn("'name': <'second'>", self.call("CreateFolder", "", "second"))
        self.assertEqual(self.control()["counters"]["folders"], 2)
        self.assertEqual(sorted(self.cloud()), ["first", "second"])

    def test_lost_answer_to_a_rename(self):
        self.post("/createFolders", {"destinationDrivewsId": ROOT, "folders": [{"clientId": "x", "name": "folder"}]})
        folder = self.cloud()["folder"]["drivewsid"]
        self.put("a.txt", b"a")
        os.listdir(self.mount)
        self.control(lose_answer=1)
        os.rename(self.mount / "a.txt", self.mount / "b.txt")
        self.assertEqual(sorted(self.cloud()), ["b.txt", "folder"])
        self.control(lose_answer=1)
        os.rename(self.mount / "b.txt", self.mount / "folder/b.txt")
        self.assertEqual(list(self.cloud(folder)), ["b.txt"])
        self.assertEqual((self.mount / "folder/b.txt").read_bytes(), b"a")

    def test_outage(self):
        self.put("known.txt", b"known")
        wire = self.through_wire()
        self.assertEqual((self.mount / "known.txt").read_bytes(), b"known")
        wire.cut()
        self.call("List", "", "true")
        wait_for(lambda: self.state() == "offline", "outage to be noticed")
        self.assertEqual(os.listdir(self.mount), ["known.txt"])
        self.assertEqual((self.mount / "known.txt").read_bytes(), b"known")
        (self.mount / "new.txt").write_text("written offline")
        os.remove(self.mount / "known.txt")
        time.sleep(3)
        self.assertEqual(os.listdir(self.mount), ["new.txt"])
        self.assertEqual(list(self.cloud()), ["known.txt"])
        wire.mend()
        self.arrives("new.txt", b"written offline")
        wait_for(lambda: "known.txt" in self.cloud(TRASH), "deletion")
        self.assertEqual(self.state(), "online")
        self.assertEqual(os.listdir(self.mount), ["new.txt"])

    def test_long_outage_fails_fast_and_ends_on_demand(self):
        self.post("/createFolders", {"destinationDrivewsId": ROOT, "folders": [{"clientId": "x", "name": "folder"}]})
        folder = self.cloud()["folder"]["drivewsid"]
        self.put("a.txt", b"a", folder)
        wire = self.through_wire()
        os.listdir(self.mount)
        wire.cut()
        self.call("List", "", "true")
        wait_for(lambda: self.state() == "offline", "outage to be noticed")
        time.sleep(16)
        started = time.monotonic()
        self.assertIn("Error.network", self.call("List", folder, "true"))
        self.assertLess(time.monotonic() - started, 1)
        time.sleep(12)  # by now it looks only every now and then
        wire.mend()
        self.call("List", folder, "true")
        wait_for(lambda: self.state() == "online", "someone asking for a file to wake it up", 5)
        self.assertEqual(os.listdir(self.mount / "folder"), ["a.txt"])

    def test_film_goes_on_after_a_short_break(self):
        data = random.randbytes(60_000_000)
        self.put("film.mp4", data)
        wire = self.through_wire()
        with open(self.mount / "film.mp4", "rb", buffering=0) as film:
            seen = film.read(3_000_000)
            wire.cut()
            threading.Timer(5, wire.mend).start()
            while part := film.read(1_000_000):
                seen += part
        self.assertTrue(seen == data)

    def test_downloads_go_on_where_they_broke_off(self):
        data = random.randbytes(6_000_000)
        self.put("a.bin", data)
        os.listdir(self.mount)
        self.control(cut=5)
        self.assertTrue((self.mount / "a.bin").read_bytes() == data)

    def test_hotel_login_page_does_not_sign_out(self):
        self.control(portal=True)
        self.assertIn("Error.", self.call("List", "", "true"))
        self.assertEqual(self.state(), "online")
        self.stop()
        self.daemon = subprocess.Popen([DAEMON], env=self.env, stderr=self.log)
        wait_for(lambda: self.properties() and self.state() == "offline", "failed start")
        self.control(portal=False)
        wait_for(lambda: self.state() == "online" and os.path.ismount(self.mount), "connection")

    def test_only_the_last_step_is_repeated(self):
        self.control(refuse=1)
        data = random.randbytes(3_000_000)
        (self.mount / "large.bin").write_bytes(data)
        self.arrives("large.bin", data)
        counters = self.control()["counters"]
        self.assertEqual((counters["puts"], counters["commits"]), (1, 2))

    def test_lost_answer_and_then_busy(self):
        self.put("doc.txt", b"old")
        self.call("List", "", "true")
        self.control(lose_answer=1, busy_after_loss=8)
        with open(self.mount / "doc.txt", "ab") as file:
            file.write(b" and new")
        wait_for(lambda: self.control()["mood"]["lose_answer"] == 0, "commit")
        wait_for(lambda: "'waiting'" in self.call("Transfers") or "'done'" in self.call("Transfers"), "end", 30)
        wait_for(lambda: "'done'" in self.call("Transfers"), "transfer", 30)
        self.assertEqual(self.names(), ["doc.txt"])
        self.assertEqual(self.contents(self.cloud()["doc.txt"]), b"old and new")

    def test_a_device_has_to_agree(self):
        self.put("a.txt", b"a")
        self.call("List", "", "true")
        self.control(pcs=True, approval=1)
        started = time.monotonic()
        for _ in range(2):  # nobody waits for that
            self.assertIn("Error", self.call("List", "", "true"))
            self.assertEqual(self.state(), "approval")
        self.assertEqual(os.listdir(self.mount), ["a.txt"])
        self.assertLess(time.monotonic() - started, 4)
        wait_for(lambda: self.state() == "online", "approval", 20)
        self.assertIn("a.txt", self.call("List", "", "true"))
        self.assertEqual((self.mount / "a.txt").read_bytes(), b"a")

    def test_saving_without_a_connection_does_not_wait(self):
        self.put("doc.txt", b"old")
        self.put("other.txt", b"x")
        wire = self.through_wire()
        os.listdir(self.mount)
        wire.cut()
        self.call("List", "", "true")
        wait_for(lambda: self.state() == "offline", "outage to be noticed")
        started = time.monotonic()
        os.remove(self.mount / "other.txt")
        time.sleep(0.6)
        self.save_like_an_editor("doc.txt", b"new")
        self.assertLess(time.monotonic() - started, 3)
        wire.mend()
        self.arrives("doc.txt", b"new")
        wait_for(lambda: list(self.cloud()) == ["doc.txt"], "deletion")

    def test_waits_as_long_as_the_server_wants(self):
        self.put("a.txt", b"a")
        self.control(fail=1, retry_after=2)
        started = time.monotonic()
        self.assertIn("a.txt", self.call("List", "", "true"))
        self.assertGreater(time.monotonic() - started, 1.9)

    def test_sleep(self):
        try:
            logind = subprocess.Popen([sys.executable, HERE / "fakelogind.py"], env=self.env, text=True,
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            if logind.stdout.readline() != "ready\n":
                self.skipTest("needs PyGObject")
            self.put("a.txt", b"a")
            self.put("b.txt", b"b")
            self.stop()
            self.start()
            self.assertEqual(logind.stdout.readline(), "delayed\n")
            for name in ("a.txt", "b.txt"):  # the second time after having slept
                os.remove(self.mount / name)
                logind.stdin.write("sleep\n")
                logind.stdin.flush()
                self.assertEqual(logind.stdout.readline(), "released\n")
                self.assertIn(name, self.cloud(TRASH), "went to sleep with something left to say")
                logind.stdin.write("wake\n")
                logind.stdin.flush()
                self.assertEqual(logind.stdout.readline(), "delayed\n")
                self.assertNotIn("Error", self.call("List", "", "true"))
                self.assertEqual(self.state(), "online")
        finally:
            logind.kill()
            logind.wait()
            logind.stdin.close()
            logind.stdout.close()

    # ── The window ─────────────────────────────────────────────────────

    @unittest.skipUnless(os.environ.get("WINDOW_TEST"), "needs the window test program")
    def test_window(self):
        self.post("/fill", {"files": [f"file {n}.txt" for n in range(200)], "folder": "folder", "library": "Pages"})
        self.put("inside.txt", b"x", self.cloud()["folder"]["drivewsid"])
        result = subprocess.run(
            [os.environ["WINDOW_TEST"], HERE.parent / "src/app/Main.qml", *filter(None, [os.environ.get("PICTURES")])],
            env=self.env | {"QT_QPA_PLATFORM": "offscreen", "QT_FORCE_STDERR_LOGGING": "1"},
            capture_output=True, text=True, timeout=110)
        report = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, report)
        self.assertNotRegex(report, r"(TypeError|ReferenceError|Binding loop|Unable to assign)")

    # ── The bus ────────────────────────────────────────────────────────

    def test_bus_interface(self):
        self.assertIn("'name': <'Docs'>", self.call("CreateFolder", "", "Docs"))
        self.assertIn("Error.exists", self.call("CreateFolder", "", "Docs"))
        folder = self.cloud()["Docs"]["drivewsid"]
        local = self.home / "tree"
        (local / "sub").mkdir(parents=True)
        (local / "sub/x.txt").write_text("x")
        self.call("Upload", f"['{local}']", folder)
        wait_for(lambda: "tree" in self.cloud(folder), "folder")
        tree = self.cloud(folder)["tree"]["drivewsid"]
        self.arrives("x.txt", b"x", wait_for(lambda: self.cloud(tree), "sub")["sub"]["drivewsid"])
        target = self.home / "downloads"
        target.mkdir()
        self.call("Download", f"['{folder}']", str(target))
        wait_for(lambda: (target / "Docs/tree/sub/x.txt").exists(), "download")
        self.assertIn("()", self.call("Trash", f"['{folder}']"))
        wait_for(lambda: "Docs" in self.call("ListTrash"), "trash")
        self.assertIn("()", self.call("Restore", f"['{folder}']"))
        self.assertIn("Docs", self.cloud())
        self.assertIn("Error.not_found", self.call("Erase", f"['{folder}']"), "only from the trash")


if __name__ == "__main__":
    unittest.main(verbosity=2)
