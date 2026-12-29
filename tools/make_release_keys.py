#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Makes the release key pair and the offline backup key pair (design 23.8), for the owner to run once.
#   tools/make_release_keys.py <release key file> <backup key file>
# Both private keys are written outside the repository, each encrypted with the passphrase typed at the prompt (any
# length, the same or another for each key); Enter alone writes that key unencrypted.
# The public keys go into src/release_key.h and the statements of the writer's self test into
# src/hal/ambz2/selftest_sig.h; both are committed. Keep a copy of each private key file off this machine, the backup
# key in another place than the release key.
import getpass
import os
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import relsign  # noqa: E402

def ask_new(label, prompt):
    """The passphrase for one key, of any length the owner chooses; Enter alone means none (None): the key file is
    then written unencrypted and is protected only by where it is kept."""
    first = prompt("Passphrase for the %s key (Enter for none): " % label)
    if "\n" in first:
        raise relsign.ReleaseError("a passphrase is one line")
    if prompt("The same again: ") != first:
        raise relsign.ReleaseError("the two passphrases differ")
    return first or None


def generate(path, passphrase):
    cmd = ["genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256", "-out", path]
    if passphrase is None:
        relsign.openssl(cmd, None)
    else:
        relsign.openssl(cmd[:-2] + ["-aes-256-cbc", "-pass", "stdin"] + cmd[-2:], passphrase.encode() + b"\n")


def run(release_path, backup_path, repo=relsign.REPO, prompt=getpass.getpass):
    for path in (release_path, backup_path):
        if relsign.inside(path, repo):
            raise relsign.ReleaseError("%s is inside the repository: private keys never go there" % path)
        if os.path.exists(path):
            raise relsign.ReleaseError("%s exists; a key is not written over" % path)
    if os.path.realpath(release_path) == os.path.realpath(backup_path):
        raise relsign.ReleaseError("the two keys need two files")
    release_pass = ask_new("release", prompt)
    backup_pass = ask_new("backup", prompt)
    os.umask(0o077)
    generate(release_path, release_pass)
    generate(backup_path, backup_pass)
    release = relsign.public_point(release_path, release_pass)
    backup = relsign.public_point(backup_path, backup_pass)
    a, b = relsign.selftest_statements(release_path, backup_path, release_pass, backup_pass)
    header = os.path.join(repo, "src", "release_key.h")
    selftest = os.path.join(repo, "src", "hal", "ambz2", "selftest_sig.h")
    relsign.write_text(header, relsign.key_header(release, backup, False))
    relsign.write_text(selftest, relsign.selftest_header(a, b, False))
    relsign.check_selftest(selftest, release, backup)
    return header, selftest


def main(argv):
    if len(argv) != 2:
        print("usage: make_release_keys.py <release key file> <backup key file>", file=sys.stderr)
        return 2
    try:
        written = run(argv[0], argv[1])
    except relsign.ReleaseError as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    print("private keys: %s and %s" % (argv[0], argv[1]))
    print("commit: %s and %s" % written)
    print("Copy each private key off this machine; keep the backup key in another place than the release key.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
