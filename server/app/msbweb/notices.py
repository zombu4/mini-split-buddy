# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Warnings that do not depend on mail (design 4.3): one JSON file, written by root's programs, read by the web app.

The program that raised a notice removes it once its cause is gone.
"""
import contextlib
import fcntl
import json
import logging
import os
import shutil
import tempfile
import time

log = logging.getLogger("msbweb.notices")

# Group that may read the file; the web app runs in it.
GROUP = "msbweb"


def read(path):
    """The open notices, each {"id", "text", "since"}. No file means none."""
    try:
        with open(path, encoding="utf-8") as handle:
            items = json.load(handle)
    except FileNotFoundError:
        return []
    except (OSError, ValueError) as error:
        log.warning("notices unreadable: %s", error.__class__.__name__)
        return []
    return [i for i in items if isinstance(i, dict) and {"id", "text", "since"} <= set(i)]


def _write(path, items):
    """Written beside the file and renamed over it, so a reader never sees half of it."""
    folder = os.path.dirname(os.path.abspath(path))
    handle, temporary = tempfile.mkstemp(dir=folder, prefix=".notices-")
    with os.fdopen(handle, "w", encoding="utf-8") as out:
        json.dump(items, out)
    os.chmod(temporary, 0o640)
    try:
        shutil.chown(temporary, group=GROUP)
    except (LookupError, PermissionError):
        # Not the installed server (no such group, or not root): the file keeps the writer's group.
        log.info("notices file keeps the writer's group")
    os.replace(temporary, path)


@contextlib.contextmanager
def _held(path):
    """One writer at a time across programs, from the read to the write. The folder is locked: the file itself is
    replaced by each write."""
    descriptor = os.open(os.path.dirname(os.path.abspath(path)), os.O_RDONLY)
    try:
        fcntl.flock(descriptor, fcntl.LOCK_EX)
        yield
    finally:
        os.close(descriptor)


def raise_(path, notice_id, text):
    """Adds the notice, or updates its text; the time it was first raised stays."""
    with _held(path):
        items = read(path)
        for item in items:
            if item["id"] == notice_id:
                item["text"] = text
                break
        else:
            items.append({"id": notice_id, "text": text, "since": int(time.time())})
        _write(path, items)


def clear(path, notice_id):
    if not os.path.isdir(os.path.dirname(os.path.abspath(path))):
        return
    with _held(path):
        items = read(path)
        left = [i for i in items if i["id"] != notice_id]
        if len(left) != len(items):
            _write(path, left)
