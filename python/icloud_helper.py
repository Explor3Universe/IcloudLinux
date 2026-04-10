#!/usr/bin/env python3
"""iCloud Drive Python bridge — NDJSON protocol over stdin/stdout.

Handles pyicloud authentication (including 2FA/2SA), session persistence,
and Drive operations. Designed to be crash-recoverable: the C++ daemon
restarts this process if it dies.
"""

import json
import os
import sys
import traceback
import logging

logging.basicConfig(level=logging.INFO, format="%(asctime)s [helper] %(message)s", stream=sys.stderr)
log = logging.getLogger("icloud-helper")

api = None  # PyiCloudService instance — persists across calls


def respond(req_id, result=None, error=None):
    resp = {"id": req_id}
    if error:
        resp["error"] = str(error)
    else:
        resp["result"] = result if result is not None else "ok"
    sys.stdout.write(json.dumps(resp, ensure_ascii=False) + "\n")
    sys.stdout.flush()


# ── Authentication ─────────────────────────────────────────────────

def handle_auth_start(req_id, params):
    global api
    username = params.get("username", "")
    password = params.get("password", "")
    cookie_dir = params.get("cookie_dir", "")

    if not username or not password:
        respond(req_id, error="invalid_credentials: username and password required")
        return

    if cookie_dir:
        os.makedirs(cookie_dir, exist_ok=True)

    try:
        from pyicloud import PyiCloudService
        api = PyiCloudService(username, password, cookie_directory=cookie_dir or None)
    except Exception as e:
        msg = str(e)
        ename = type(e).__name__
        # Detect Apple server errors (503, 500) vs actual auth failures
        if "503" in msg or "502" in msg or "500" in msg or "Temporarily Unavailable" in msg:
            respond(req_id, error=f"server_error: Apple servers temporarily unavailable. Try again in a minute.")
            return
        if "ConnectionError" in ename or "Timeout" in ename or "connection" in msg.lower():
            respond(req_id, error=f"network_error: {msg}")
            return
        if "FailedLogin" in ename or "401" in msg:
            # Could be wrong password OR server issue wrapped in FailedLogin
            if "srp" in msg.lower() and ("503" in msg or "502" in msg or "Unavailable" in msg):
                respond(req_id, error=f"server_error: Apple servers busy. Try again later.")
            else:
                respond(req_id, error=f"invalid_credentials: Wrong Apple ID or password")
            return
        respond(req_id, error=f"auth_error: {msg}")
        return

    if api.requires_2fa:
        respond(req_id, {"status": "2fa_required"})
    elif api.requires_2sa:
        devices = []
        try:
            for i, d in enumerate(api.trusted_devices):
                devices.append({
                    "index": i,
                    "name": d.get("deviceName", d.get("phoneNumber", f"Device {i}")),
                    "type": d.get("deviceType", "unknown"),
                })
        except Exception:
            pass
        respond(req_id, {"status": "2sa_required", "devices": devices})
    else:
        respond(req_id, {"status": "authenticated"})


def handle_auth_2fa(req_id, params):
    global api
    if api is None:
        respond(req_id, error="no_session: call auth_start first")
        return

    code = str(params.get("code", "")).strip()
    if len(code) != 6 or not code.isdigit():
        respond(req_id, error="invalid_code: must be 6 digits")
        return

    try:
        result = api.validate_2fa_code(code)
    except Exception as e:
        respond(req_id, error=f"validation_error: {e}")
        return

    if not result:
        respond(req_id, error="invalid_code: code rejected by Apple")
        return

    # Trust session so we don't need 2FA next time
    try:
        if not api.is_trusted_session:
            api.trust_session()
    except Exception:
        pass  # non-fatal

    respond(req_id, {"status": "authenticated"})


def handle_auth_2sa_select(req_id, params):
    global api
    if api is None:
        respond(req_id, error="no_session: call auth_start first")
        return

    idx = int(params.get("device_index", 0))
    try:
        devices = api.trusted_devices
        if idx < 0 or idx >= len(devices):
            respond(req_id, error=f"invalid_device: index {idx} out of range")
            return
        api.send_verification_code(devices[idx])
        respond(req_id, {"status": "code_sent"})
    except Exception as e:
        respond(req_id, error=f"send_code_error: {e}")


def handle_auth_2sa_verify(req_id, params):
    global api
    if api is None:
        respond(req_id, error="no_session: call auth_start first")
        return

    idx = int(params.get("device_index", 0))
    code = str(params.get("code", "")).strip()

    try:
        devices = api.trusted_devices
        if idx < 0 or idx >= len(devices):
            respond(req_id, error=f"invalid_device: index {idx}")
            return
        result = api.validate_verification_code(devices[idx], code)
    except Exception as e:
        respond(req_id, error=f"validation_error: {e}")
        return

    if not result:
        respond(req_id, error="invalid_code: verification code rejected")
        return

    respond(req_id, {"status": "authenticated"})


def handle_account_storage(req_id, params):
    """Returns iCloud account storage as reported by Apple's servers
    (covers Drive + Photos + Backups + Mail + everything Apple counts).
    """
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    try:
        usage = api.account.storage.usage
        result = {
            "used_bytes":  int(usage.used_storage_in_bytes),
            "total_bytes": int(usage.total_storage_in_bytes),
        }
        # Per-media breakdown is useful for the UI
        try:
            media = {}
            for key, m in api.account.storage.usages_by_media.items():
                media[key] = int(getattr(m, "usage_in_bytes", 0)
                                 or m.__dict__.get("usage_data", {}).get("usageInBytes", 0))
            result["by_media"] = media
        except Exception:
            pass
        respond(req_id, result)
    except Exception as e:
        log.error("account_storage: %s", e)
        respond(req_id, error=str(e))


def handle_auth_status(req_id, params):
    global api
    if api is None:
        respond(req_id, {"status": "not_authenticated"})
        return
    if api.requires_2fa:
        respond(req_id, {"status": "2fa_pending"})
    elif api.requires_2sa:
        respond(req_id, {"status": "2sa_pending"})
    else:
        respond(req_id, {"status": "authenticated"})


# ── Drive operations ───────────────────────────────────────────────

def handle_list_children(req_id, params):
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return

    drivewsid = params.get("drivewsid", "FOLDER::com.apple.CloudDocs::root")
    parent_path = params.get("parent_path", "/")
    try:
        node = _find_node(drivewsid)
        if node is None:
            respond(req_id, error="node_not_found")
            return
        if drivewsid == "FOLDER::com.apple.CloudDocs::root":
            parent_path = "/"

        # Some nodes returned by _get_node_data are raw dicts; wrap in DriveNode
        if isinstance(node, dict):
            from pyicloud.services.drive import DriveNode
            node = DriveNode(api.drive, node)

        children = node.get_children(force=True)
        result = []
        for child in children:
            data = getattr(child, "data", {})
            name = child.name
            # Build POSIX path from parent_path + child name
            if parent_path == "/":
                child_path = "/" + name
            else:
                child_path = parent_path.rstrip("/") + "/" + name
            # Folders are detected either by type=="folder" OR drivewsid starts with "FOLDER::"
            child_drivewsid = data.get("drivewsid", "")
            child_type_str = str(getattr(child, "type", "")).lower()
            is_folder = (child_type_str == "folder" or child_drivewsid.startswith("FOLDER::"))
            meta = {
                "path": child_path,
                "parent_path": parent_path,
                "drivewsid": data.get("drivewsid", ""),
                "docwsid": data.get("docwsid", ""),
                "name": name,
                "type": "folder" if is_folder else "file",
                "size": int(getattr(child, "size", 0) or 0),
                "etag": data.get("etag", ""),
                "zone": data.get("zone", ""),
                "mtime": 0,
            }
            dm = getattr(child, "date_modified", None)
            if dm:
                import datetime
                if isinstance(dm, datetime.datetime):
                    meta["mtime"] = int(dm.timestamp())
            result.append(meta)

        respond(req_id, result)
    except Exception as e:
        log.error("list_children: %s", e)
        respond(req_id, error=str(e))


def handle_download(req_id, params):
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    dest = params.get("dest_path", "")
    drivewsid = params.get("drivewsid", "")
    try:
        node = _find_node(drivewsid)
        if not node:
            respond(req_id, error="node_not_found")
            return
        response = node.open(stream=True)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        tmp = dest + ".tmp"
        with open(tmp, "wb") as f:
            for chunk in response.iter_content(256 * 1024):
                if chunk:
                    f.write(chunk)
        os.replace(tmp, dest)
        respond(req_id, {"path": dest, "size": os.path.getsize(dest)})
    except Exception as e:
        respond(req_id, error=str(e))


def handle_upload(req_id, params):
    global api
    log.info(f"[upload] called with params={params}")
    if api is None:
        log.error("[upload] api is None — not authenticated")
        respond(req_id, error="not_authenticated")
        return
    parent_id = params.get("parent_drivewsid", "")
    parent_docwsid = params.get("parent_docwsid", "")
    parent_zone = params.get("parent_zone", "")
    local_path = params.get("local_path", "")
    file_name = params.get("file_name", "")

    log.info(f"[upload] parent_id={parent_id} parent_docwsid={parent_docwsid} "
             f"local_path={local_path} file_name={file_name}")

    if not os.path.exists(local_path):
        log.error(f"[upload] LOCAL FILE DOES NOT EXIST: {local_path}")
        respond(req_id, error=f"local_file_missing: {local_path}")
        return

    file_size = os.path.getsize(local_path)
    log.info(f"[upload] local file size: {file_size} bytes")

    try:
        from pyicloud.services.drive import DriveNode
        log.info(f"[upload] finding parent node for drivewsid={parent_id}")
        parent = _find_node(parent_id)
        if not parent:
            log.error(f"[upload] parent node not found for {parent_id}")
            respond(req_id, error="parent_not_found")
            return

        # Promote raw dicts to DriveNode and ensure docwsid is populated.
        # pyicloud's DriveNode.upload() reaches into self.data["docwsid"];
        # if it's missing we hit a KeyError. _find_node's fallback path can
        # synthesize a DriveNode with only drivewsid, so we patch in the
        # docwsid the C++ side cached from a prior refresh.
        if isinstance(parent, dict):
            parent_dict = dict(parent)
            if not parent_dict.get("docwsid") and parent_docwsid:
                parent_dict["docwsid"] = parent_docwsid
            if not parent_dict.get("zone") and parent_zone:
                parent_dict["zone"] = parent_zone
            parent = DriveNode(api.drive, parent_dict)
        else:
            if not parent.data.get("docwsid") and parent_docwsid:
                parent.data["docwsid"] = parent_docwsid
            if not parent.data.get("zone") and parent_zone:
                parent.data["zone"] = parent_zone

        if not parent.data.get("docwsid"):
            # Last-ditch: walk root to find the parent and harvest its docwsid.
            try:
                for child in api.drive.root.get_children(force=True):
                    if child.data.get("drivewsid") == parent_id:
                        parent = child
                        break
            except Exception as e:
                log.warning(f"[upload] root walk to find parent failed: {e}")

        log.info(f"[upload] parent node ready: docwsid={parent.data.get('docwsid')}, "
                 f"zone={parent.data.get('zone')}")

        # Stream the file directly — DO NOT load it into memory. A 5 GB video
        # would otherwise allocate ~10 GB of Python heap (raw + BytesIO copy).
        with open(local_path, "rb") as f:
            # pyicloud's upload uses .name for the multipart filename;
            # the underlying os.fstat / requests handle streams correctly.
            try:
                f.name  # noqa
            except AttributeError:
                pass
            log.info(f"[upload] streaming {file_size} bytes via file handle")
            log.info(f"[upload] calling parent.upload(...)")
            result = parent.upload(f)
            log.info(f"[upload] parent.upload returned: {result}")

        log.info(f"[upload] SUCCESS: {file_name} ({file_size} bytes)")
        respond(req_id, "uploaded")
    except Exception as e:
        log.error(f"[upload] EXCEPTION: {type(e).__name__}: {e}")
        import traceback
        log.error(traceback.format_exc())
        respond(req_id, error=str(e))


def _ensure_etag(node, drivewsid, etag_hint):
    """Make sure a DriveNode (or dict) has an etag. pyicloud's
    move_to_trash/delete/recover require it. We may receive only a drivewsid
    from C++; in that case the C++ side passes the cached etag from SQLite.
    """
    from pyicloud.services.drive import DriveNode
    if isinstance(node, dict):
        if etag_hint and not node.get("etag"):
            node["etag"] = etag_hint
        if "drivewsid" not in node:
            node["drivewsid"] = drivewsid
        return DriveNode(api.drive, node)
    # Already a DriveNode — patch its data dict if etag is missing
    if not node.data.get("etag") and etag_hint:
        node.data["etag"] = etag_hint
    if not node.data.get("drivewsid"):
        node.data["drivewsid"] = drivewsid
    return node


def handle_delete(req_id, params):
    """Soft delete: move the node to iCloud Drive trash (Recently Deleted).
    The file remains recoverable for ~30 days from the trash.
    """
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    drivewsid = params.get("drivewsid", "")
    etag_hint = params.get("etag", "")
    try:
        node = _find_node(drivewsid)
        if node is None and not etag_hint:
            respond(req_id, error="node_not_found")
            return
        # Synthesize a minimal DriveNode if _find_node failed (file lookups
        # via _get_node_data don't always work — that endpoint is for folders).
        if node is None:
            from pyicloud.services.drive import DriveNode
            node = DriveNode(api.drive, {"drivewsid": drivewsid, "etag": etag_hint})
        else:
            node = _ensure_etag(node, drivewsid, etag_hint)
        node.move_to_trash()
        respond(req_id, "trashed")
    except Exception as e:
        log.error("delete (move_to_trash): %s", e)
        respond(req_id, error=str(e))


def handle_list_trash(req_id, params):
    """Lists items currently in iCloud Drive trash."""
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    try:
        trash = api.drive.trash
        children = trash.get_children(force=True)
        result = []
        for child in children:
            data = getattr(child, "data", {})
            name = child.name
            child_drivewsid = data.get("drivewsid", "")
            child_type_str = str(getattr(child, "type", "")).lower()
            is_folder = (child_type_str == "folder" or child_drivewsid.startswith("FOLDER::"))
            meta = {
                # "path" is what DriveNode.fromJson reads — for trash items
                # we use the bare name since they have no live parent.
                "path": name,
                "name": name,
                "drivewsid": child_drivewsid,
                "docwsid": data.get("docwsid", ""),
                "etag": data.get("etag", ""),
                "type": "folder" if is_folder else "file",
                "size": int(getattr(child, "size", 0) or 0),
                "mtime": 0,
                "restore_path": data.get("restorePath", ""),
            }
            dm = getattr(child, "date_changed", None) or getattr(child, "date_modified", None)
            if dm:
                import datetime
                if isinstance(dm, datetime.datetime):
                    meta["mtime"] = int(dm.timestamp())
            result.append(meta)
        respond(req_id, result)
    except Exception as e:
        log.error("list_trash: %s", e)
        respond(req_id, error=str(e))


def handle_recover(req_id, params):
    """Restores a node from trash back to its original location."""
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    drivewsid = params.get("drivewsid", "")
    etag_hint = params.get("etag", "")
    try:
        # Look it up directly in the trash (where _find_node may not reach)
        from pyicloud.services.drive import DriveNode
        node = None
        try:
            for child in api.drive.trash.get_children(force=True):
                if child.data.get("drivewsid") == drivewsid:
                    node = child
                    break
        except Exception:
            pass
        if node is None:
            node = DriveNode(api.drive, {"drivewsid": drivewsid, "etag": etag_hint})
        else:
            node = _ensure_etag(node, drivewsid, etag_hint)
        node.recover()
        respond(req_id, "recovered")
    except Exception as e:
        log.error("recover: %s", e)
        respond(req_id, error=str(e))


def handle_delete_forever(req_id, params):
    """Permanently erases a node from trash (irreversible)."""
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    drivewsid = params.get("drivewsid", "")
    etag_hint = params.get("etag", "")
    try:
        from pyicloud.services.drive import DriveNode
        node = None
        try:
            for child in api.drive.trash.get_children(force=True):
                if child.data.get("drivewsid") == drivewsid:
                    node = child
                    break
        except Exception:
            pass
        if node is None:
            node = DriveNode(api.drive, {"drivewsid": drivewsid, "etag": etag_hint})
        else:
            node = _ensure_etag(node, drivewsid, etag_hint)
        node.delete_forever()
        respond(req_id, "purged")
    except Exception as e:
        log.error("delete_forever: %s", e)
        respond(req_id, error=str(e))


def handle_empty_trash(req_id, params):
    """Empties iCloud Drive trash entirely (every item is purged)."""
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    try:
        trash = api.drive.trash
        children = trash.get_children(force=True)
        purged = 0
        for child in children:
            try:
                child.delete_forever()
                purged += 1
            except Exception as e:
                log.warning("empty_trash: failed to purge %s: %s", child.name, e)
        respond(req_id, {"purged": purged})
    except Exception as e:
        log.error("empty_trash: %s", e)
        respond(req_id, error=str(e))


def handle_account_devices(req_id, params):
    """Lists Apple devices paired with this Apple ID."""
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    try:
        devices = api.account.devices
        result = []
        for d in devices:
            raw = dict(d) if hasattr(d, "keys") else {}
            # Apple's actual field names are modelLargePhotoURL2x / 1x
            # (NOT modelLargeImageURL — that was a misnomer in earlier code).
            icon_url = (raw.get("modelLargePhotoURL2x")
                        or raw.get("modelLargePhotoURL1x")
                        or raw.get("modelSmallPhotoURL2x")
                        or raw.get("modelSmallPhotoURL1x")
                        or "")
            result.append({
                "name":         raw.get("name", ""),
                "model":        raw.get("modelDisplayName", raw.get("model", "")),
                "model_id":     raw.get("model", ""),
                "os":           raw.get("osVersion", ""),
                "serial":       raw.get("serialNumber", ""),
                "udid":         raw.get("udid", ""),
                "icon_url":     icon_url,
                "paired":       raw.get("pairedWithThisMyMac", False),
            })
        respond(req_id, result)
    except Exception as e:
        log.error("account_devices: %s", e)
        respond(req_id, error=str(e))


def handle_mkdir(req_id, params):
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    try:
        parent = _find_node(params.get("parent_drivewsid", ""))
        if not parent:
            respond(req_id, error="parent_not_found")
            return
        parent.mkdir(params.get("name", ""))
        respond(req_id, "created")
    except Exception as e:
        respond(req_id, error=str(e))


def handle_rename(req_id, params):
    global api
    if api is None:
        respond(req_id, error="not_authenticated")
        return
    drivewsid = params.get("drivewsid", "")
    new_name = params.get("name", "")
    etag_hint = params.get("etag", "")
    try:
        from pyicloud.services.drive import DriveNode
        node = _find_node(drivewsid)
        if node is None and not etag_hint:
            respond(req_id, error="node_not_found")
            return
        if node is None:
            node = DriveNode(api.drive, {"drivewsid": drivewsid, "etag": etag_hint})
        else:
            node = _ensure_etag(node, drivewsid, etag_hint)
        node.rename(new_name)
        respond(req_id, "renamed")
    except Exception as e:
        log.error("rename: %s", e)
        respond(req_id, error=str(e))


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


# ── Dispatcher ─────────────────────────────────────────────────────

HANDLERS = {
    "init": handle_auth_start,  # alias used by the daemon PythonBridge
    "auth_start": handle_auth_start,
    "auth_2fa": handle_auth_2fa,
    "auth_2sa_select": handle_auth_2sa_select,
    "auth_2sa_verify": handle_auth_2sa_verify,
    "auth_status": handle_auth_status,
    "account_storage": handle_account_storage,
    "account_devices": handle_account_devices,
    "list_trash": handle_list_trash,
    "recover": handle_recover,
    "delete_forever": handle_delete_forever,
    "empty_trash": handle_empty_trash,
    "list_children": handle_list_children,
    "download": handle_download,
    "upload": handle_upload,
    "delete": handle_delete,
    "mkdir": handle_mkdir,
    "rename": handle_rename,
}


def main():
    log.info("iCloud helper started")
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except json.JSONDecodeError:
            continue

        req_id = req.get("id", 0)
        method = req.get("method", "")
        params = req.get("params", {})

        if method == "quit":
            respond(req_id, "bye")
            break

        handler = HANDLERS.get(method)
        if handler:
            try:
                handler(req_id, params)
            except Exception as e:
                # Reset session if we got a token / auth error — next call will
                # surface "not_authenticated" cleanly so the daemon can re-auth.
                global api
                ename = type(e).__name__
                msg = str(e)
                if ("Token" in ename or "Token" in msg
                        or "401" in msg or "PCS" in msg
                        or "expired" in msg.lower()):
                    log.warning("[dispatch] auth-related exception, resetting api: %s", e)
                    api = None
                respond(req_id, error=f"internal_error: {traceback.format_exc()}")
        else:
            respond(req_id, error=f"unknown_method: {method}")

    log.info("iCloud helper exiting")


if __name__ == "__main__":
    main()
