#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Makes one ECDSA P-256 key pair for a cloud server (design 7.3), for the owner to run.
#   tools/make_cloud_key.py <key file>
# The private key is written to <key file>, outside the repository, encrypted with the passphrase typed at the prompt
# (any length); Enter alone writes it unencrypted. Printed: the public key line, the base64 of the DER public key, which
# msb-newkey --spare takes on the server and a connection line carries.
import base64
import getpass
import os
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_release_keys  # noqa: E402
import relsign  # noqa: E402
from relsign import ReleaseError  # noqa: E402


def public_line(path, passphrase):
    """The base64 of the DER SubjectPublicKeyInfo of the private key at path."""
    return base64.b64encode(relsign.der_of_point(relsign.public_point(path, passphrase))).decode()


def run(path, repo=relsign.REPO, prompt=getpass.getpass):
    """Writes the key file and returns the public key line."""
    if relsign.inside(path, repo):
        raise ReleaseError("%s is inside the repository: private keys never go there" % path)
    if os.path.lexists(path):
        raise ReleaseError("%s exists: a key is not written over" % path)
    passphrase = make_release_keys.ask_new("cloud server", prompt)
    old = os.umask(0o077)
    try:
        make_release_keys.generate(path, passphrase)
    finally:
        os.umask(old)
    return public_line(path, passphrase)


def main(argv):
    if len(argv) != 1:
        print("usage: make_cloud_key.py <key file>", file=sys.stderr)
        return 2
    try:
        line = run(argv[0])
    except (ReleaseError, OSError) as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    print("private key written to %s; keep a copy of it off this machine" % argv[0])
    print("public key line:")
    print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
