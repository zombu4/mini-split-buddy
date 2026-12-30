#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Signs the two release files (design 23.2, 23.8), on the owner's machine; no key is in CI.
#   tools/sign_release.py --version 2.4.1 --key <private key file> --out <directory>
#       [--esp .pio/build/esp8266_4m/firmware.bin.gz] [--rtl .pio/build/rtl8720cf/firmware.uf2]
#       (--previous <the UF2 published before> | --first) [--notes <release notes file>]
# The signed files get the release asset names, with licenses.zip and SHA256SUMS.txt beside them. A version with a suffix other than
# -rcN is a test build: its statement says so and it is never published. A release and a pre-release carry both
# boards' files; of a test build, --esp "" or --rtl "" leaves one board out.
# Nothing is written if an image, licenses.zip or the notes hold the signer's home directory or account name in a path,
# or a string of src/secrets.h (4 characters or more, not the time zone).
#   tools/sign_release.py --selftest --key <release key file> --backup-key <backup key file>
# writes src/hal/ambz2/selftest_sig.h.
import argparse
import getpass
import hashlib
import io
import os
import re
import sys
import urllib.error
import urllib.request
import zipfile

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import relsign  # noqa: E402
from relsign import ReleaseError  # noqa: E402

LATEST = "https://github.com/zombu4/mini-split-buddy/releases/latest"
# What a notes file must not hold: an e-mail address, an IPv4 address, a home directory.
PRIVATE = (("an e-mail address", r"[\w.+-]+@[\w-]+\.[\w.]+"),
           ("an IP address", r"\b(?:[0-9]{1,3}\.){3}[0-9]{1,3}\b"),
           ("a home directory path", r"(?:/Users/|/home/|[A-Za-z]:\\Users\\)\w+|~/"))
# Of src/secrets.h: comments, character and string literals; and the lines whose strings are not private (an included
# file name, and the time zone, a public example rule).
C_TOKEN = re.compile(rb'(?<![A-Za-z0-9_])(?:u8|[uUL])?R"([^ ()\\\n]*)\((.*?)\)\1"|//[^\n]*|/\*.*?\*/'
                     rb'|"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'', re.S)
PUBLIC_LINES = re.compile(rb"^[ \t]*#[ \t]*(?:include|define[ \t]+DEFAULT_TIME_ZONE)\b[^\n]*", re.M)
C_ESCAPE = re.compile(rb"\\(x[0-9A-Fa-f]+|[0-7]{1,3}|u[0-9A-Fa-f]{4}|U[0-9A-Fa-f]{8}|.)", re.S)
C_LETTERS = {b"a": b"\a", b"b": b"\b", b"f": b"\f", b"n": b"\n", b"r": b"\r", b"t": b"\t", b"v": b"\v"}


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


def _unescape(found):
    code = found.group(1)
    if len(code) > 1 and code[:1] in (b"u", b"U"):
        return chr(int(code[1:], 16)).encode("utf-8", "replace")
    if len(code) > 1 and code[:1] == b"x":
        return bytes([int(code[1:], 16) & 0xFF])
    if code[:1] in b"01234567":
        return bytes([int(code, 8) & 0xFF])
    return C_LETTERS.get(code, code)


def _uncommented(source):
    return C_TOKEN.sub(lambda t: b" " if t.group(0).startswith((b"//", b"/*")) else t.group(0), source)


def c_strings(source):
    """The values of the string literals of C source; adjacent literals are one value, as the compiler has them."""
    source = source.replace(b"\r\n", b"\n").replace(b"\\\n", b"")
    source = PUBLIC_LINES.sub(b"", source)
    source = _uncommented(source)
    values, end = [], None
    for token in C_TOKEN.finditer(source):
        text = token.group(0)
        if text.startswith(b"'"):
            continue
        value = token.group(2) if token.group(2) is not None else C_ESCAPE.sub(_unescape, text[text.index(b'"') + 1:-1])
        if end is not None and not source[end:token.start()].strip():
            values[-1] += value
        else:
            values.append(value)
        end = token.end()
    return values


def private_items(repo):
    """[(kind, compiled pattern)] of what no released file may hold."""
    items = []
    home = os.path.expanduser("~")
    homes = {h.rstrip("/\\") for h in (home, os.path.realpath(home))} if os.path.isabs(home) else set()
    for h in sorted(homes):
        if h and os.path.dirname(h) != h:
            # Not the start of another account's name.
            items.append(("the signer's home directory", re.compile(re.escape(os.fsencode(h)) + rb"(?![A-Za-z0-9._-])")))
    names = {os.path.basename(h) for h in homes}
    try:
        names.add(getpass.getuser())
    except (KeyError, OSError):
        pass  # no account name known beyond the home directory's
    for name in sorted(n for n in names if n):
        n = re.escape(os.fsencode(name))
        items.append(("the signer's account name in a path",
                      re.compile(rb"/(?:Users|home)/" + n + rb"/|[A-Za-z]:\\Users\\" + n + rb"\\")))
    secrets = os.path.join(repo, "src", "secrets.h")
    if os.path.exists(secrets):
        for value in c_strings(load(secrets)):
            if len(value.decode("utf-8", "replace")) >= 4:
                items.append(("a value of src/secrets.h", re.compile(re.escape(value))))
    return items


def check_private(data, what, items):
    """ReleaseError naming the file, the kind and the offset of the first item data holds; never the value."""
    found = []
    for kind, pattern in items:
        match = pattern.search(data)
        if match:
            found.append((match.start(), kind))
    if found:
        at, kind = min(found)
        raise ReleaseError("%s holds %s at offset %d" % (what, kind, at))


def check_notes(path, items):
    data = load(path)
    text = data.decode("utf-8")
    for what, pattern in PRIVATE:
        if re.search(pattern, text):
            raise ReleaseError("%s holds %s" % (path, what))
    check_private(data, os.path.basename(path), items)


def checked_licences(items):
    """The bytes of licenses.zip, its entry names and contents checked."""
    buffer = io.BytesIO()
    relsign.licences_zip(buffer)
    with zipfile.ZipFile(buffer) as archive:
        for name in archive.namelist():
            check_private(name.encode(), "%s: an entry name" % relsign.LICENCES_ASSET, items)
            check_private(archive.read(name), "%s: %s" % (relsign.LICENCES_ASSET, name), items)
    return buffer.getvalue()


def check_keys_in(image, keys, what):
    for point in keys:
        if point not in image:
            raise ReleaseError("%s was not built with the public keys of src/release_key.h" % what)


def prepare(args, keys, latest, items):
    """Checks everything that can be checked before the passphrase is asked for; returns what is to be signed."""
    number = relsign.version_number(args.version)
    if (number & 0xFF) == relsign.FINAL:
        newest = args.published_latest if args.published_latest is not None else latest()
        if newest and number < relsign.version_number(newest.lstrip("v")):
            raise ReleaseError("release %s is below the published release %s" % (args.version, newest))
    if args.notes:
        check_notes(args.notes, items)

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
        check_private(esp_image, "%s (unpacked)" % os.path.basename(args.esp), items)
    if args.rtl:
        rtl, image = prepare_rtl(args, keys)
        # The file, and the image put together from its blocks: a string can lie across two of them.
        check_private(rtl, os.path.basename(args.rtl), items)
        check_private(image, "%s (image)" % os.path.basename(args.rtl), items)
    return number, esp, rtl, image, checked_licences(items)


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
    number, esp, rtl, image, licences = prepare(args, keys, latest, private_items(repo))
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
    with open(path, "wb") as f:
        f.write(licences)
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
