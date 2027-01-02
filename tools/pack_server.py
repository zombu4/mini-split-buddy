#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Builds the server release archive from server/ (design 10.1, 10.6).
#   tools/pack_server.py <version> <out directory>
#   tools/pack_server.py --local <version> <out directory>
# Writes msb-server-<version>.tar.gz (with a VERSION file, without install.sh and the tests) and the two lines
# MSB_VERSION= and MSB_SHA256= of server/install.sh, to be committed before the release is tagged. --local leaves
# install.sh alone: for a copy that goes straight to a server (install.sh --archive <file> --sha256 <sum>).
# The same files give the same archive: names sorted, no times, no owners.
import gzip
import hashlib
import io
import os
import re
import sys
import tarfile

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(REPO, "server", "setup"))
from msbsetup import upgrade  # noqa: E402

# What the archive takes from server/.
PARTS = ("app", "web", "schema", "setup", "design", "README.md", "update_key.pem")
NEEDED = ("setup/install", "setup/upgrade", "setup/msbsetup/mosquitto.py", "app/msbweb/app.py", "schema/001.sql",
          "web/index.html")
SKIPPED = {"__pycache__", ".DS_Store", "tests"}


class PackError(Exception):
    pass


def members(server):
    """[(archive name, file path)] in a fixed order."""
    found = []
    for part in PARTS:
        full = os.path.join(server, part)
        if os.path.isfile(full):
            found.append((part, full))
        elif os.path.isdir(full):
            for folder, folders, files in os.walk(full):
                folders[:] = sorted(f for f in folders if f not in SKIPPED)
                for name in sorted(files):
                    if name in SKIPPED or name.endswith(".pyc"):
                        continue
                    path = os.path.join(folder, name)
                    if os.path.islink(path):
                        raise PackError("%s is a link" % path)
                    found.append((os.path.relpath(path, server).replace(os.sep, "/"), path))
    return sorted(found)


def mode_of(name):
    """The programs of setup/ are run; everything else is only read."""
    runs = name.startswith("setup/") and name.count("/") == 1
    return 0o755 if runs else 0o644


def _entry(name, data, mode):
    info = tarfile.TarInfo(name)
    info.size, info.mode, info.mtime = len(data), mode, 0
    info.uid = info.gid = 0
    info.uname = info.gname = "root"
    return info


def build(version, out_dir, server):
    """Writes the archive and returns (path, SHA-256)."""
    try:
        upgrade.version_key(version)
    except ValueError as error:
        raise PackError(str(error))
    files = members(server)
    names = {name for name, _ in files}
    missing = [name for name in NEEDED if name not in names]
    if missing:
        raise PackError("server/ is not complete: missing %s" % ", ".join(missing))
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.PAX_FORMAT) as out:
        content = (version + "\n").encode("ascii")
        out.addfile(_entry("VERSION", content, 0o644), io.BytesIO(content))
        for name, path in files:
            with open(path, "rb") as f:
                data = f.read()
            out.addfile(_entry(name, data, mode_of(name)), io.BytesIO(data))
    packed = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=packed, mtime=0) as z:
        z.write(raw.getvalue())
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, upgrade.asset_names(version)[0])
    with open(path, "wb") as f:
        f.write(packed.getvalue())
    return path, hashlib.sha256(packed.getvalue()).hexdigest()


def write_lines(script, version, digest):
    """Sets the two lines of install.sh; each has to be there exactly once."""
    with open(script, encoding="utf-8") as f:
        text = f.read()
    for name, value in (("MSB_VERSION", version), ("MSB_SHA256", digest)):
        text, count = re.subn(r'(?m)^%s="[^"\n]*"$' % name, '%s="%s"' % (name, value), text)
        if count != 1:
            raise PackError("%s holds no single %s= line" % (script, name))
    with open(script, "w", encoding="utf-8") as f:
        f.write(text)


def run(version, out_dir, local=False, repo=REPO):
    server = os.path.join(repo, "server")
    path, digest = build(version, out_dir, server)
    if not local:
        write_lines(os.path.join(server, "install.sh"), version, digest)
    return path, digest


def main(argv):
    local = "--local" in argv
    words = [w for w in argv if w != "--local"]
    if len(words) != 2:
        print("usage: pack_server.py [--local] <version> <out directory>", file=sys.stderr)
        return 2
    try:
        path, digest = run(words[0], words[1], local)
    except (PackError, OSError) as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    print("wrote %s" % path)
    print("SHA-256 %s" % digest)
    if not os.path.exists(os.path.join(REPO, "server", "update_key.pem")):
        print("note: there is no server/update_key.pem (tools/make_server_key.py): a server installed from this archive "
              "cannot be upgraded with msb-upgrade")
    if not local:
        print("server/install.sh now names this version and sum: commit it before tagging server-v%s" % words[0])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
