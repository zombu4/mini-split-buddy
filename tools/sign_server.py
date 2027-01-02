#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Signs a server release archive on the owner's machine (design 10.6), and checks a published one.
#   tools/sign_server.py <private key file> <msb-server-<version>.tar.gz>
# writes <archive>.sig and checks it against server/update_key.pem; a key that does not match it is refused.
#   tools/sign_server.py --check-published <tag>
# fails unless the release of that tag is marked pre-release and releases/latest still names a firmware (v) tag.
import getpass
import json
import os
import re
import sys
import urllib.error
import urllib.request

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "server", "setup"))
import relsign  # noqa: E402
from msbsetup import upgrade  # noqa: E402
from relsign import ReleaseError  # noqa: E402


def sign(key_path, archive, repo=relsign.REPO, prompt=getpass.getpass):
    """Writes <archive>.sig; returns its path."""
    public = os.path.join(repo, "server", "update_key.pem")
    if relsign.inside(key_path, repo):
        raise ReleaseError("the key file is inside the repository")
    if not os.path.exists(public):
        raise ReleaseError("server/update_key.pem is missing; run tools/make_server_key.py first")
    if not os.path.isfile(archive):
        raise ReleaseError("no such archive: %s" % archive)
    passphrase = prompt("Passphrase of the key (Enter if it has none): ") or None
    args, stdin = relsign.pass_args(passphrase)
    signature = relsign.openssl(["dgst", "-sha256", "-sign", key_path] + args + [archive], stdin)
    path = archive + ".sig"
    with open(path, "wb") as f:
        f.write(signature)
    try:
        relsign.openssl(["dgst", "-sha256", "-verify", public, "-signature", path, archive])
    except ReleaseError:
        os.unlink(path)
        raise ReleaseError("this key does not belong to server/update_key.pem: nothing is signed")
    return path


def fetch(url):
    request = urllib.request.Request(url, headers={"User-Agent": "minisplit-buddy",
                                                   "Accept": "application/vnd.github+json"})
    try:
        with urllib.request.urlopen(request, timeout=30) as reply:
            return json.load(reply)
    except (urllib.error.URLError, OSError, ValueError) as error:
        raise ReleaseError("%s could not be read: %s" % (url, error))


def check_published(tag, get=fetch):
    """A server release is a pre-release with both assets, and "latest" stays a firmware release."""
    if not tag.startswith(upgrade.TAG):
        raise ReleaseError("a server release tag begins with %s" % upgrade.TAG)
    version = tag[len(upgrade.TAG):]
    try:
        upgrade.version_key(version)
    except ValueError as error:
        raise ReleaseError(str(error))
    release = get(upgrade.RELEASES + "/tags/" + tag)
    if release.get("draft"):
        raise ReleaseError("%s is a draft" % tag)
    if release.get("prerelease") is not True:
        raise ReleaseError("%s is not marked pre-release: mark it so now, or dongles see it as the latest" % tag)
    names = {asset.get("name") for asset in release.get("assets") or []}
    wanted = set(upgrade.asset_names(version))
    if names != wanted:
        raise ReleaseError("%s must carry exactly %s" % (tag, ", ".join(sorted(wanted))))
    latest = get(upgrade.RELEASES + "/latest").get("tag_name") or ""
    if not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", latest):
        raise ReleaseError("releases/latest names %r, not a firmware release" % latest)


def main(argv):
    try:
        if len(argv) == 2 and argv[0] == "--check-published":
            check_published(argv[1])
            print("%s is a pre-release and releases/latest is a firmware release" % argv[1])
        elif len(argv) == 2:
            print("wrote %s" % sign(argv[0], argv[1]))
        else:
            print("usage: sign_server.py <key file> <archive> | --check-published <tag>", file=sys.stderr)
            return 2
    except (ReleaseError, OSError) as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
