#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A small iCloud Drive that lives in memory.

Speaks just enough of Apple's web protocol for the daemon, so that tests and
screenshots need neither an account nor the network:

    fakeicloud.py --port 8099 --demo
    LINUXICLOUD_TEST_SERVER=http://127.0.0.1:8099 linuxicloud-daemon

POST /control changes its mood: {"latency": 0.3}, {"fail": 2, "status": 503},
{"expire": true}, {"quota": true}, {"lose_answer": 1} (does what a commit asks
for and breaks the connection), {"hang": true} (never answers),
{"late_answer": 0.5} (commits at once, but says so only later),
{"portal": true} (something else answers with a web page), {"refuse": 2}
(turns the next commits away for a moment), {"cut": 3} (breaks off the next
downloads in the middle), {"retry_after": 2} (goes along with "fail"),
{"busy_after_loss": 8} (turns that many changes away after a lost answer),
{"pcs": true, "approval": 1} (Advanced Data Protection: a device agrees after
having been asked that many times in vain).
The counters tell what has arrived: requests, connections, commits, puts.
"""

import argparse
import hashlib
import json
import re
import socket
import threading
import time
import uuid
from datetime import datetime, timedelta, timezone
from email.parser import BytesParser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

ZONE = "com.apple.CloudDocs"
ROOT = f"FOLDER::{ZONE}::root"
TRASH = f"FOLDER::{ZONE}::TRASH_ROOT"

lock = threading.RLock()
zone = threading.Lock()  # held by whoever changes something
nodes: dict[str, dict] = {}  # drivewsid -> node
blobs: dict[str, bytes] = {}  # checksum -> contents
pending: dict[str, str] = {}  # upload token -> document id
mood = {"latency": 0.0, "fail": 0, "status": 503, "expired": False, "quota": False, "bandwidth": 0,
        "lose_answer": 0, "hang": False, "late_answer": 0, "portal": False, "refuse": 0, "cut": 0,
        "retry_after": 0, "busy_after_loss": 0, "busy": 0,
        "pcs": False, "approval": 0}
counters = {"etag": 1, "requests": 0, "ranges": 0, "connections": 0, "commits": 0, "puts": 0, "folders": 0}


def stamp(seconds):
    return datetime.fromtimestamp(seconds, timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def new_etag():
    counters["etag"] += 1
    return f"{counters['etag']:x}::{counters['etag']:x}"


def split_name(name, folder):
    stem, dot, extension = name.rpartition(".")
    return (name, None) if folder or not dot or not stem else (stem, extension)


def full_name(node):
    return node["name"] + (f".{node['extension']}" if node.get("extension") else "")


def children(parent):
    return [n for n in nodes.values() if n["parentId"] == parent]


def rename(node, name):
    node["name"], extension = split_name(name, node["type"] != "FILE")
    node.pop("extension", None)
    if extension:
        node["extension"] = extension


def free_name(name, parent, but=None):
    taken = {full_name(n) for n in children(parent) if n is not but}
    stem, extension = split_name(name, False)
    candidate, number = name, 2
    while candidate in taken:
        candidate = f"{stem} {number}" + (f".{extension}" if extension else "")
        number += 1
    return candidate


def add(parent, name, data=None, kind=None, modified=None, document=None, size=None):
    document = document or str(uuid.uuid4()).upper()
    kind = kind or ("FOLDER" if data is None and size is None else "FILE")
    modified = modified or time.time()
    node = {
        "drivewsid": f"{'FILE' if kind == 'FILE' else 'FOLDER'}::{ZONE}::{document}",
        "docwsid": document, "zone": ZONE, "parentId": parent, "type": kind, "etag": new_etag(),
        "dateCreated": stamp(modified),
    }
    rename(node, name)
    if kind == "FILE":
        node["dateModified"] = node["dateChanged"] = stamp(modified)
        node["size"] = len(data) if data is not None else size
        node["blob"] = hashlib.sha1(data if data is not None else document.encode()).hexdigest()
        blobs[node["blob"]] = data if data is not None else b""
    nodes[node["drivewsid"]] = node
    return node


def public(node, **more):
    view = {k: v for k, v in node.items() if k not in ("blob", "home")}
    if node["type"] != "FILE":
        view["directChildrenCount"] = len(children(node["drivewsid"]))
    return view | more


def descendants(node):
    for child in children(node["drivewsid"]):
        yield child
        yield from descendants(child)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def setup(self):
        super().setup()
        with lock:
            counters["connections"] += 1

    def log_message(self, *args):
        pass

    def answer(self, body, status=200, headers=()):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(status)
        if not isinstance(body, bytes):
            self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        for name, value in headers:
            self.send_header(name, value)
        self.end_headers()
        if mood["bandwidth"] and len(data) > 65536:
            for start in range(0, len(data), 65536):
                self.wfile.write(data[start:start + 65536])
                time.sleep(65536 / mood["bandwidth"])
        else:
            self.wfile.write(data)

    def refuse(self, status, code, reason="", headers=()):
        self.answer({"error_code": code, "serverErrorCode": code, "reason": reason or code}, status, headers)

    def hang_up(self):
        mood["busy"], mood["busy_after_loss"] = mood["busy_after_loss"], 0
        self.close_connection = True
        self.connection.shutdown(socket.SHUT_RDWR)

    def do_GET(self):
        self.handle_request(b"")

    def do_POST(self):
        length = int(self.headers.get("Content-Length") or 0)
        if self.headers.get("Transfer-Encoding") == "chunked":
            parts = []
            while size := int(self.rfile.readline(), 16):
                parts.append(self.rfile.read(size))
                self.rfile.readline()
            self.rfile.readline()
            body = b"".join(parts)
        elif mood["bandwidth"] and length > 65536:
            parts = []
            while length:
                parts.append(self.rfile.read(min(65536, length)))
                length -= len(parts[-1])
                time.sleep(65536 / mood["bandwidth"])
            body = b"".join(parts)
        else:
            body = self.rfile.read(length)
        self.handle_request(body)

    def handle_request(self, body):
        url = urlsplit(self.path)
        path, query = url.path, {k: v[0] for k, v in parse_qs(url.query).items()}
        if path == "/control":
            with lock:
                change = json.loads(body or b"{}")
                if change.pop("expire", False):
                    mood["expired"] = True
                mood.update(change)
            return self.answer({"mood": mood, "counters": counters})
        if path == "/fill":
            wanted = json.loads(body)
            with lock:
                for number, name in enumerate(wanted["files"]):
                    add(ROOT, name, b"." * (number * 37 % 101), modified=time.time() - number * 1000)
                add(ROOT, wanted["folder"])
                add(ROOT, wanted["library"], kind="APP_LIBRARY")
            return self.answer({})
        if mood["portal"]:
            return self.answer(b"<html>Welcome to the hotel</html>", 403, [("Content-Type", "text/html")])
        while mood["hang"]:
            time.sleep(0.05)
        time.sleep(mood["latency"])
        with lock:
            counters["requests"] += 1
            if mood["fail"] > 0:
                mood["fail"] -= 1
                wait = [("Retry-After", str(mood["retry_after"]))] if mood["retry_after"] else []
                return self.refuse(mood["status"], "TRY_AGAIN_LATER", headers=wait)
        if path.startswith("/blob/"):
            return self.blob(path[6:])
        if path.startswith("/setup/ws/1/"):
            return self.account(path[12:], body)
        if mood["pcs"] and "PCS-Documents" not in (self.headers["Cookie"] or "") and "X-Test" not in self.headers:
            return self.refuse(421, "PCS_REQUIRED")
        if mood["expired"]:
            return self.refuse(421, "AUTHENTICATION_FAILED", "Missing X-APPLE-WEBAUTH-TOKEN cookie")
        if path.startswith("/put/"):
            return self.put(path[5:], body)
        payload = json.loads(body) if body else None
        change = path[1:] not in ("retrieveItemDetailsInFolders",) and "upload/web" not in path and self.command == "POST"
        if change and mood["busy"] > 0:
            mood["busy"] -= 1
            return self.refuse(409, "ZONE_BUSY", "There was a concurrent write. Retry request")
        if change and not zone.acquire(blocking=False):
            return self.refuse(409, "ZONE_BUSY", "There was a concurrent write. Retry request")
        try:
            if change:
                time.sleep(0.03)  # long enough to get in each other's way
            self.route(path, query, payload)
        finally:
            if change:
                zone.release()
        self.wfile.flush()

    def route(self, path, query, payload):
        with lock:
            if match := re.fullmatch(r"/ws/[^/]+/(.+)", path):
                return self.documents(match[1], query, payload)
            return self.drive(path[1:], payload)

    def account(self, what, body):
        base = f"http://{self.headers['Host']}"
        if what == "storageUsageInfo":
            used = {"photos": 121 * 2**30, "backup": 28 * 2**30, "docs": 22 * 2**30, "mail": 3 * 2**30,
                    "messages": 6 * 2**30}
            return self.answer({
                "storageUsageByMedia": [{"mediaKey": k, "displayLabel": k, "displayColor": "888888",
                                         "usageInBytes": v} for k, v in used.items()],
                "storageUsageInfo": {"usedStorageInBytes": sum(used.values()),
                                     "totalStorageInBytes": 200 * 2**30},
            })
        if what == "requestPCS":
            mood["approval"] -= 1
            if mood["approval"] >= 0:
                return self.answer({"status": "failure", "message": "Requested the device to upload cookies."})
            return self.answer({"status": "success"}, headers=[
                ("Set-Cookie", "X-APPLE-WEBAUTH-PCS-Documents=1; Path=/; Max-Age=1000")])
        if what == "accountLogin":
            token = json.loads(body).get("dsWebAuthToken")
            if token not in ("good", "other"):
                return self.answer({"success": False, "reasonCode": "9000", "error": "Invalid Session Token"}, 400)
            mood["expired"] = False
            mood["account"] = "2" if token == "other" else "1"
        elif what == "validate" and mood["expired"]:
            return self.refuse(421, "AUTHENTICATION_FAILED")
        self.answer({
            "dsInfo": {"dsid": mood.get("account", "1"), "fullName": "Alex Appleseed", "appleId": "alex@icloud.com"},
            "webservices": {key: {"url": base, "status": "active", "pcsRequired": mood["pcs"]}
                            for key in ("drivews", "docws", "account")},
        }, headers=[("Set-Cookie", "X-APPLE-WEBAUTH-TOKEN=1; Path=/; Max-Age=1000")])

    def drive(self, what, payload):
        if what == "retrieveItemDetailsInFolders":
            result = []
            for wanted in payload:
                folder = wanted["drivewsid"]
                if folder not in (ROOT, TRASH) and folder not in nodes:
                    result.append({"items": [], "numberOfItems": 0, "status": "ID_INVALID"})
                    continue
                items = [public(n) for n in children(folder)]
                result.append({"drivewsid": folder, "items": items, "numberOfItems": len(items), "status": "OK"})
            return self.answer(result)
        if what == "createFolders":
            parent, wanted = payload["destinationDrivewsId"], payload["folders"][0]
            if any(full_name(n) == wanted["name"] for n in children(parent)) or "/" in wanted["name"]:
                return self.answer({"folders": [{"clientId": wanted["clientId"], "status": "UNKNOWN"}]})
            node = add(parent, wanted["name"])
            counters["folders"] += 1
            if mood["lose_answer"] > 0:
                mood["lose_answer"] -= 1
                return self.hang_up()
            return self.answer({"folders": [public(node, clientId=wanted["clientId"], status="OK")]})

        if what == "moveItemsToTrash":
            result = []
            for item in payload["items"]:
                if node := nodes.get(item["drivewsid"]):
                    node |= {"home": node["parentId"], "restorePath": full_name(node), "etag": new_etag(),
                             "dateExpiration": stamp(time.time() + 30 * 86400), "parentId": TRASH}
                    result.append(public(node, status="OK"))
                else:
                    result.append({"status": "ID_INVALID"})
            return self.answer({"items": result})

        item = payload["items"][0]
        node = nodes.get(item["drivewsid"])
        if not node:
            return self.answer({"items": [{"status": "ID_INVALID"}]})
        if what == "deleteItems":
            for gone in [*descendants(node), node]:
                del nodes[gone["drivewsid"]]
            return self.answer({"items": [{"drivewsid": item["drivewsid"], "status": "OK"}]})
        if what == "renameItems":
            rename(node, free_name(item["name"], node["parentId"], node))
        elif what == "moveItems":
            node["parentId"] = payload["destinationDrivewsId"]
            rename(node, free_name(full_name(node), node["parentId"], node))
        elif what == "putBackItemsFromTrash":
            node["parentId"] = node.pop("home", ROOT)
            node.pop("restorePath", None)
            node.pop("dateExpiration", None)
            rename(node, free_name(full_name(node), node["parentId"], node))
        node["etag"] = new_etag()
        if mood["lose_answer"] > 0:
            mood["lose_answer"] -= 1
            return self.hang_up()
        self.answer({"items": [public(node, status="OK")]})

    def documents(self, what, query, payload):
        base = f"http://{self.headers['Host']}"
        if what == "download/by_id":
            node = nodes.get(f"FILE::{ZONE}::{query['document_id']}")
            if not node:
                return self.refuse(404, "NOT_FOUND")
            return self.answer({"data_token": {"url": f"{base}/blob/{node['blob']}", "signature": node["blob"]}})
        if what == "upload/web":
            if mood["quota"]:
                return self.refuse(507, "QUOTA_EXCEEDED")
            document = str(uuid.uuid4()).upper()
            return self.answer([{"document_id": document, "url": f"{base}/put/{document}"}])
        if what == "update/documents":
            counters["commits"] += 1
            if mood["refuse"] > 0:
                mood["refuse"] -= 1
                return self.refuse(503, "INTERNAL_FAILURE")
            document, data = payload["document_id"], blobs[payload["data"]["signature"]]
            name = payload["path"]["path"]
            folder = payload["path"]["starting_document_id"]
            parent = f"FOLDER::{ZONE}::{folder}"
            if parent != ROOT and parent not in nodes:
                return self.refuse(404, "NOT_FOUND")
            node = nodes.get(f"FILE::{ZONE}::{document}")
            if payload["command"] == "modify_file":
                if not node or node["parentId"] == TRASH:
                    return self.refuse(404, "NOT_FOUND")
                node["blob"], node["size"] = payload["data"]["signature"], len(data)
                node["dateModified"], node["etag"] = stamp(time.time()), new_etag()
                modified = time.time()
            else:
                if any(full_name(n) == name for n in children(parent)) and not payload["allow_conflict"]:
                    return self.refuse(409, "UNIQUE_FIELD_FAILURE")
                modified = payload["mtime"] / 1000
                node = add(parent, free_name(name, parent), data, modified=modified, document=document)
            if mood["late_answer"]:
                lock.release()  # others see the result already
                time.sleep(mood["late_answer"])
                lock.acquire()
            if mood["lose_answer"] > 0:
                mood["lose_answer"] -= 1
                return self.hang_up()
            return self.answer({"results": [{"status": {"status_code": 0}, "document": {
                "document_id": document, "name": full_name(node), "size": node["size"], "etag": node["etag"],
                "zone": ZONE, "mtime": int(modified) * 1000}}]})
        self.refuse(404, "NOT_FOUND")

    def put(self, _document, body):
        head = b"Content-Type: " + self.headers["Content-Type"].encode() + b"\r\n\r\n"
        data = BytesParser().parsebytes(head + body).get_payload()[0].get_payload(decode=True)
        checksum = hashlib.sha1(data).hexdigest()
        blobs[checksum] = data
        with lock:
            counters["puts"] += 1
        self.answer({"singleFile": {"fileChecksum": checksum, "referenceChecksum": checksum,
                                    "wrappingKey": "k", "receipt": "r", "size": len(data)}})

    def blob(self, checksum):
        data = blobs[checksum]
        with lock:
            cut = mood["cut"] > 0 and len(data) > 65536
            mood["cut"] -= cut
        if cut:
            first = int(re.match(r"bytes=(\d+)", self.headers.get("Range", "bytes=0"))[1])
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {first}-{len(data) - 1}/{len(data)}")
            self.send_header("Content-Length", str(len(data) - first))
            self.end_headers()
            self.wfile.write(data[first:first + 50_000])
            return self.hang_up()
        if match := re.fullmatch(r"bytes=(\d+)-(\d*)", self.headers.get("Range", "")):
            counters["ranges"] += 1
            first, last = int(match[1]), int(match[2] or len(data) - 1)
            part = data[first:last + 1]
            return self.answer(part, 206, [("Content-Range", f"bytes {first}-{first + len(part) - 1}/{len(data)}")])
        self.answer(data)


def fill_demo():
    now = time.time()
    hour, day = 3600, 86400
    documents = add(ROOT, "Documents", modified=now - 400 * day)
    photos = add(ROOT, "Travel", modified=now - 300 * day)
    work = add(ROOT, "Work", modified=now - 200 * day)
    add(ROOT, "Downloads", modified=now - 100 * day)
    pages = add(ROOT, "Pages", kind="APP_LIBRARY", modified=now - 500 * day)
    add(ROOT, "Shortcuts", kind="APP_LIBRARY", modified=now - 500 * day)
    add(ROOT, "Budget 2027.xlsx", size=48_200, modified=now - 2 * hour)
    add(ROOT, "Lease agreement.pdf", size=1_840_000, modified=now - 26 * hour)
    add(ROOT, "Voice memo.m4a", size=5_310_000, modified=now - 9 * day)
    add(documents["drivewsid"], "CV.pdf", size=212_000, modified=now - 5 * hour)
    add(documents["drivewsid"], "Letter.docx", size=31_000, modified=now - 40 * day)
    add(documents["drivewsid"], "Notes.md", b"# Notes\n", modified=now - 14 * 60)
    add(documents["drivewsid"], "Scans", modified=now - 40 * day)
    for number, size in enumerate((3_120_000, 2_870_000, 4_410_000, 3_650_000), 4101):
        add(photos["drivewsid"], f"IMG_{number}.HEIC", size=size, modified=now - (50 + number % 7) * day)
    add(photos["drivewsid"], "Sunrise.mp4", size=186_000_000, modified=now - 3 * day)
    add(work["drivewsid"], "Brand assets.zip", size=64_000_000, modified=now - 6 * day)
    add(work["drivewsid"], "Roadmap.key", size=9_400_000, modified=now - 30 * hour)
    add(pages["drivewsid"], "Recipe book.pages", size=2_200_000, modified=now - 70 * day)
    for name, size, age in (("Old draft.docx", 28_000, 2), ("Screenshot 14.png", 820_000, 11)):
        node = add(ROOT, name, size=size, modified=now - 20 * day)
        node |= {"home": ROOT, "restorePath": name, "parentId": TRASH,
                 "dateExpiration": stamp(now + (30 - age) * day)}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--demo", action="store_true", help="start with some files")
    options = parser.parse_args()
    if options.demo:
        fill_demo()
    server = ThreadingHTTPServer(("127.0.0.1", options.port), Handler)
    server.daemon_threads = True
    print(server.server_address[1], flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
