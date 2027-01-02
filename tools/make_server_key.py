#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Makes the server-update key (design 10.6), for the owner to run once. It is apart from the firmware's release and
# backup keys.
#   tools/make_server_key.py <private key file>
# The private key is written outside the repository, encrypted with the passphrase typed at the prompt; Enter alone
# writes it unencrypted. The public half goes into server/update_key.pem, which is committed: an installed server takes
# only updates signed with the private half.
import getpass
import os
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_release_keys  # noqa: E402
import relsign  # noqa: E402


def public_pem(key_path, passphrase):
    args, stdin = relsign.pass_args(passphrase)
    return relsign.openssl(["pkey", "-in", key_path, "-pubout"] + args, stdin).decode("ascii")


def run(key_path, repo=relsign.REPO, prompt=getpass.getpass):
    if relsign.inside(key_path, repo):
        raise relsign.ReleaseError("%s is inside the repository: private keys never go there" % key_path)
    if os.path.exists(key_path):
        raise relsign.ReleaseError("%s exists; a key is not written over" % key_path)
    passphrase = make_release_keys.ask_new("server update", prompt)
    os.umask(0o077)
    make_release_keys.generate(key_path, passphrase)
    public = os.path.join(repo, "server", "update_key.pem")
    with open(public, "w", encoding="ascii") as f:
        f.write(public_pem(key_path, passphrase))
    os.chmod(public, 0o644)
    return public


def main(argv):
    if len(argv) != 1:
        print("usage: make_server_key.py <private key file>", file=sys.stderr)
        return 2
    try:
        written = run(argv[0])
    except (relsign.ReleaseError, OSError) as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    print("private key: %s" % argv[0])
    print("commit: %s" % written)
    print("Copy the private key off this machine. A lost key means every server is installed again.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
