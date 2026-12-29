#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Signs the two release files (design 23.2, 23.8), on the owner's machine; no key is in CI.
#   tools/sign_release.py --version 2.4.1 --key <private key file> --out <directory>
#       [--esp .pio/build/esp8266_4m/firmware.bin.gz] [--rtl .pio/build/rtl8720cf/firmware.uf2]
#       (--previous <the UF2 published before> | --first) [--notes <release notes file>]
# The signed files get the release asset names, with licenses.zip and SHA256SUMS.txt beside them. A version with a suffix other than
# -rcN is a test build: its statement says so and it is never published. A release and a pre-release carry both
# boards' files; of a test build, --esp "" or --rtl "" leaves one board out.
#   tools/sign_release.py --selftest --key <release key file> --backup-key <backup key file>
# writes src/hal/ambz2/selftest_sig.h.
import argparse
import getpass
import hashlib
import os
import re
import sys
import urllib.error
import urllib.request

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import relsign  # noqa: E402
from relsign import ReleaseError  # noqa: E402

LATEST = "https://github.com/zombu4/mini-split-buddy/releases/latest"
# What a notes file must not hold: an e-mail address, an IPv4 address, a home directory.
PRIVATE = (("an e-mail address", r"[\w.+-]+@[\w-]+\.[\w.]+"),
           ("an IP address", r"\b(?:[0-9]{1,3}\.){3}[0-9]{1,3}\b"),
           ("a home directory path", r"(?:/Users/|/home/|[A-Za-z]:\\Users\\)\w+|~/"))


def load(path):
    with open(path, "rb") as f:
        return f.read()


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def published_latest():
    """The version of the newest published full release ("" if there is none)."""
    opener = urllib.request.build_opener(_NoRedirect)
    try:
        opener.open(urllib.request.Request(LATEST, headers={"User-Agent": "minisplit-buddy"}), timeout=20)
    except urllib.error.HTTPError as error:
        found = re.search(r"/releases/tag/v([0-9.]+)$", error.headers.get("Location") or "")
        if found:
            return found.group(1)
        if error.code in (301, 302):
            return ""
        raise ReleaseError("the newest published release could not be read (HTTP %d)" % error.code)
    except OSError as error:
        raise ReleaseError("the newest published release could not be read: %s" % error)
    raise ReleaseError("the newest published release could not be read")


def check_notes(path):
    text = load(path).decode("utf-8")
    for what, pattern in PRIVATE:
        if re.search(pattern, text):
            raise ReleaseError("%s holds %s" % (path, what))


def check_keys_in(image, keys, what):
    for point in keys:
        if point not in image:
            raise ReleaseError("%s was not built with the public keys of src/release_key.h" % what)


def prepare(args, keys, latest):
    """Checks everything that can be checked before the passphrase is asked for; returns what is to be signed."""
    number = relsign.version_number(args.version)
    if (number & 0xFF) == relsign.FINAL:
        newest = args.published_latest if args.published_latest is not None else latest()
        if newest and number < relsign.version_number(newest.lstrip("v")):
            raise ReleaseError("release %s is below the published release %s" % (args.version, newest))
    if args.notes:
        check_notes(args.notes)

    if not (args.esp or args.rtl) or (number & 0xFF and not (args.esp and args.rtl)):
        raise ReleaseError("a release carries the files of both boards")
    esp = rtl = image = None
    if args.esp:
        esp = load(args.esp)
        relsign.esp_check_built(esp)
        esp_image = relsign.esp_image(esp)
        esp_version = relsign.mark_version(esp_image, relsign.ESP_MARK)
        if esp_version != args.version:
            raise ReleaseError("%s is version %s, not %s" % (args.esp, esp_version, args.version))
        check_keys_in(esp_image, keys, args.esp)
    if args.rtl:
        rtl, image = prepare_rtl(args, keys)
    return number, esp, rtl, image


def prepare_rtl(args, keys):
    rtl = load(args.rtl)
    image = relsign.uf2_image(rtl, 1)
    if relsign.uf2_image(rtl, 2) != image:
        raise ReleaseError("the UF2 holds two different images for the two slots")
    rtl_version = relsign.mark_version(image, relsign.RTL_MARK)
    if rtl_version != args.version:
        raise ReleaseError("%s is version %s, not %s" % (args.rtl, rtl_version, args.version))
    check_keys_in(image, keys, args.rtl)
    # The test builds' firmware name goes with a test version only: the dongle takes it with ?testbuild=1 alone.
    if relsign.uf2_firmware(rtl) == relsign.RTL_TEST_FIRMWARE and relsign.version_number(args.version) & 0xFF:
        raise ReleaseError("%s is a test build (its firmware name): it cannot be signed as %s" % (args.rtl, args.version))
    relsign.uf2_room(rtl)
    if args.previous:
        before = relsign.uf2_serial(load(args.previous))
        if relsign.uf2_serial(rtl) <= before:
            raise ReleaseError("the build serial of %s is not above that of the previous release: build it again"
                               % args.rtl)
    elif not args.first:
        raise ReleaseError("name the UF2 published before with --previous, or say --first")
    return rtl, image


def run(args, repo=relsign.REPO, prompt=getpass.getpass, latest=published_latest):
    """Returns the paths written."""
    header = os.path.join(repo, "src", "release_key.h")
    keys = relsign.keys_of(header)
    if relsign.inside(args.key, repo):
        raise ReleaseError("the key file is inside the repository")
    if relsign.holds_test_key(keys, repo):
        raise ReleaseError("src/release_key.h holds test keys; run tools/make_release_keys.py first")

    if args.selftest:
        if not args.backup_key or relsign.inside(args.backup_key, repo):
            raise ReleaseError("--selftest needs --backup-key, a file outside the repository")
        release_pass = prompt("Passphrase of the release key: ")
        backup_pass = prompt("Passphrase of the backup key: ")
        a, b = relsign.selftest_statements(args.key, args.backup_key, release_pass, backup_pass)
        if not relsign.verify(a, keys[0]) or not relsign.verify(b, keys[1]):
            raise ReleaseError("these keys are not the two of src/release_key.h")
        path = os.path.join(repo, "src", "hal", "ambz2", "selftest_sig.h")
        relsign.write_text(path, relsign.selftest_header(a, b, False))
        return [path]

    if not (args.version and args.out):
        raise ReleaseError("--version and --out are needed")
    number, esp, rtl, image = prepare(args, keys, latest)
    passphrase = prompt("Passphrase of the key (Enter if it has none): ") or None
    point = relsign.public_point(args.key, passphrase)
    if point not in keys:
        raise ReleaseError("the key is neither of the two of src/release_key.h")

    # What was signed is read back and verified as a dongle would.
    signed = {}
    if esp:
        head = relsign.statement_head(relsign.TARGET_ESP4M, number, len(esp), relsign.esp_digest(esp))
        out = relsign.esp_attach(esp, relsign.sign(head, args.key, passphrase))
        statement = out[-relsign.SIZE - 4:-4]
        if (not relsign.verify(statement, point) or statement[:relsign.SIGNED] != head
                or relsign.esp_digest(out[:len(esp)]) != relsign.esp_digest(esp)
                or relsign.esp_image(out) != relsign.esp_image(esp)):
            raise ReleaseError("the signed ESP8266 file does not verify")
        signed[relsign.ESP_ASSET] = out
    if rtl:
        head = relsign.statement_head(relsign.TARGET_RTL, number, len(image), relsign.rtl_digest(image))
        out = relsign.uf2_attach(rtl, relsign.sign(head, args.key, passphrase))
        at = relsign.uf2_statement_at(out)
        if (not relsign.verify(out[at:at + relsign.SIZE], point) or out[at:at + relsign.SIGNED] != head
                or relsign.uf2_image(out, 1) != image):
            raise ReleaseError("the signed UF2 does not verify")
        signed[relsign.RTL_ASSET] = out

    os.makedirs(args.out, exist_ok=True)
    written, sums = [], []
    for name, data in signed.items():
        path = os.path.join(args.out, name)
        with open(path, "wb") as f:
            f.write(data)
        written.append(path)
        sums.append("%s  %s\n" % (hashlib.sha256(data).hexdigest(), name))
    # The licence texts go with every release (README, "Releases").
    path = os.path.join(args.out, relsign.LICENCES_ASSET)
    relsign.licences_zip(path)
    written.append(path)
    sums.append("%s  %s\n" % (hashlib.sha256(load(path)).hexdigest(), relsign.LICENCES_ASSET))
    path = os.path.join(args.out, "SHA256SUMS.txt")
    relsign.write_text(path, "".join(sums))
    written.append(path)
    return written


def parser():
    p = argparse.ArgumentParser(description="Sign the release files of Mini Split Buddy.")
    p.add_argument("--version")
    p.add_argument("--key", required=True)
    p.add_argument("--out")
    p.add_argument("--esp", default=os.path.join(relsign.REPO, ".pio", "build", "esp8266_4m", "firmware.bin.gz"))
    p.add_argument("--rtl", default=os.path.join(relsign.REPO, ".pio", "build", "rtl8720cf", "firmware.uf2"))
    p.add_argument("--previous", help="the UF2 of the release published before")
    p.add_argument("--first", action="store_true", help="no UF2 has been published before")
    p.add_argument("--notes", help="the release notes, checked for private details")
    p.add_argument("--published-latest", help="the newest published full release, instead of asking github.com")
    p.add_argument("--selftest", action="store_true")
    p.add_argument("--backup-key")
    return p


def main(argv):
    try:
        written = run(parser().parse_args(argv))
    except (ReleaseError, OSError) as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    for path in written:
        print("wrote %s" % path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
