#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Signs the release file of the 4 MB build (design 23.2, 23.8) and writes every asset of the release, on the owner's
# machine; no key is in CI.
#   tools/sign_release.py --version 2.4.1 --key <release key file> --out <directory> --archives <directory>
#       [--esp .pio/build/esp8266_4m/firmware.bin.gz] --notes <release notes file>
# The signed file gets the release asset name, with licenses.zip and SHA256SUMS.txt beside it. A version with a suffix
# other than -rcN is a test build: its statement says so and it is never published. A release and a pre-release carry
# the source archives of --archives (docs/updates.md, "Releases"). Of a test build neither these archives is asked for or
# copied.
# From 2.5.0-rc1 a release and a pre-release are signed only if the image holds the public cloud server of
# src/cloud_server.h and that server answers with one of its keys (openssl s_client).
# Only the release key signs; --release-key-lost takes the backup key instead, for a release or -rcN.
# Before anything is written the bootloader's inflate (test/native/test_eboot_inflate.cpp) is run on the file, as built
# and as signed; that takes the pinned ESP8266 core, which a build of env esp8266_4m leaves in place. It compares what
# the inflate writes with what the file holds; where firmware.bin lies beside --esp (a build's folder), the file also
# has to hold that image.
# An image with the fault built in for a check on a dongle (MSB_TEST_NOMEM) is signed only with --allow-test-hook, alone
# and with no archives: it is not for publishing.
# Nothing is written if a file to be written, licenses.zip or the notes hold the signer's home directory or account name
# in a path, or a string of src/secrets.h (4 characters or more, not the time zone).
#   tools/sign_release.py --check-archives <directory>
# checks source archives made by hand (and licenses.zip, if the directory holds one) and writes nothing.
import argparse
import atexit
import functools
import getpass
import gzip
import hashlib
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request
import zipfile
import zlib

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import relsign  # noqa: E402
import set_cloud_server  # noqa: E402
from relsign import ReleaseError  # noqa: E402

# The first version whose image holds the public cloud server (src/cloud_server.h).
FIRST_CLOUD = "2.5.0-rc1"

LATEST = "https://github.com/zombu4/mini-split-buddy/releases/latest"
# The source archives of a release (docs/updates.md, "Releases"): the LGPL parts of the images and PubSubClient, so that an image
# can be linked again.
SOURCE_ARCHIVE = "minisplit-buddy-source.tar.gz"
ARCHIVES = (SOURCE_ARCHIVE, "framework-arduinoespressif8266-3.30102.0.tar.gz", "PubSubClient-2.8.tar.gz")
# Compiled into an image with the fault of env esp8266_4m_test_nomem (src/online.cpp).
TEST_HOOK_MARK = b"MSB-TEST-NOMEM"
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


def signer():
    """(home directories, account names) of whoever signs."""
    home = os.path.expanduser("~")
    homes = {h.rstrip("/\\") for h in (home, os.path.realpath(home))} if os.path.isabs(home) else set()
    names = {os.path.basename(h) for h in homes}
    try:
        names.add(getpass.getuser())
    except (KeyError, OSError):
        pass  # no account name known beyond the home directory's
    return homes, {n for n in names if n}


def private_items(repo):
    """[(kind, compiled pattern)] of what no released file may hold."""
    items = []
    homes, names = signer()
    for h in sorted(homes):
        if h and os.path.dirname(h) != h:
            # Not the start of another account's name.
            items.append(("the signer's home directory", re.compile(re.escape(os.fsencode(h)) + rb"(?![A-Za-z0-9._-])")))
    for name in sorted(names):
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


def check_archive(path, items):
    """A source archive: a gzip-compressed tar that reads to its end, with nothing private in its member and owner
    names and, for this project's own source, in its files."""
    what = os.path.basename(path)
    if not os.path.isfile(path) or not os.path.getsize(path):
        raise ReleaseError("%s is missing or empty" % path)
    names = signer()[1]
    members = 0
    try:
        with tarfile.open(path, "r:gz") as archive:
            for member in archive:
                members += 1
                check_private(("/" + member.name + "\0/" + member.linkname).encode("utf-8", "surrogateescape"),
                              "%s: a member name" % what, items)
                if member.uname in names or member.gname in names:
                    raise ReleaseError("%s holds the signer's account name as the owner of a member" % what)
                if what == SOURCE_ARCHIVE and member.isfile():
                    check_private(archive.extractfile(member).read(), "%s: %s" % (what, member.name), items)
        # tarfile stops at the archive's end mark: the whole gzip stream has to be there too.
        with gzip.open(path) as stream:
            while stream.read(1 << 20):
                pass
    except (tarfile.TarError, EOFError, gzip.BadGzipFile, zlib.error) as error:
        raise ReleaseError("%s is not a readable tar.gz archive: %s" % (path, error))
    if not members:
        raise ReleaseError("%s holds no file" % path)


def archive_paths(directory, items):
    """The paths of the source archives in directory, each one checked."""
    paths = [os.path.join(directory, name) for name in ARCHIVES]
    for path in paths:
        check_archive(path, items)
    return paths


def copy_file(source, path):
    """Copies source to path; the SHA-256 of what was written."""
    shutil.copyfile(source, path)
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for piece in iter(lambda: f.read(1 << 20), b""):
            digest.update(piece)
    return digest.hexdigest()


@functools.lru_cache(maxsize=None)
def _inflater():
    """test/native/test_eboot_inflate.cpp, the gzip branch of the bootloader's copy, built once on the uzlib of the
    pinned ESP8266 core, as test/native/run.sh builds it."""
    core = os.path.join(os.environ.get("PLATFORMIO_CORE_DIR") or os.path.expanduser("~/.platformio"), "packages",
                        "framework-arduinoespressif8266")
    package = os.path.join(core, "package.json")
    if not os.path.isfile(package) or b'"version": "3.30102.0"' not in load(package):
        raise ReleaseError("%s is not framework-arduinoespressif8266 3.30102.0 (pio pkg install -e esp8266_4m)" % core)
    work = tempfile.mkdtemp()
    atexit.register(shutil.rmtree, work, True)
    uzlib = os.path.join(core, "tools", "sdk", "uzlib", "src")
    program = os.path.join(work, "inflate")
    try:
        objects = []
        for name in ("tinflate", "tinfgzip", "adler32", "crc32"):
            objects.append(os.path.join(work, name + ".o"))
            subprocess.check_call(["cc", "-O1", "-w", "-DRUNTIME_BITS_TABLES", "-I" + uzlib, "-c",
                                   os.path.join(uzlib, name + ".c"), "-o", objects[-1]])
        subprocess.check_call(["c++", "-std=c++17", "-I" + uzlib,
                               os.path.join(relsign.REPO, "test", "native", "test_eboot_inflate.cpp")]
                              + objects + ["-o", program])
    except subprocess.CalledProcessError as error:
        raise ReleaseError("the bootloader inflate test does not build: %s" % error)
    return program


def eboot_inflate(image, files):
    """ReleaseError unless the bootloader writes image from each of files (bytes)."""
    program = _inflater()
    with tempfile.TemporaryDirectory() as work:
        raw = os.path.join(work, "image.bin")
        with open(raw, "wb") as f:
            f.write(image)
        pairs = []
        for number, data in enumerate(files):
            pairs += [raw, os.path.join(work, "%d.bin.gz" % number)]
            with open(pairs[-1], "wb") as f:
                f.write(data)
        if subprocess.run([program] + pairs).returncode:
            raise ReleaseError("the bootloader's inflate does not give the image the file holds")


def check_keys_in(image, keys, what):
    for point in keys:
        if point not in image:
            raise ReleaseError("%s was not built with the public keys of src/release_key.h" % what)


def prepare(args, keys, latest, items):
    """Checks everything that can be checked before the passphrase is asked for; returns what is to be signed and
    what is to be copied beside it."""
    number = relsign.version_number(args.version)
    published = bool(number & 0xFF) and not args.allow_test_hook  # a release or -rcN that is meant to be published
    full = (number & 0xFF) == relsign.FINAL
    if full and args.allow_test_hook:
        raise ReleaseError("a full release carries no test hook: --allow-test-hook is for a test image")
    if args.release_key_lost and not number & 0xFF:
        raise ReleaseError("--release-key-lost is for a release or -rcN, not for a test build")
    if full:
        newest = args.published_latest if args.published_latest is not None else latest()
        if newest and number < relsign.version_number(newest.lstrip("v")):
            raise ReleaseError("release %s is below the published release %s" % (args.version, newest))
    if args.notes:
        check_notes(args.notes, items)

    if not args.esp:
        raise ReleaseError("there is no file to sign: give --esp")
    esp = load(args.esp)
    relsign.esp_check_built(esp)
    esp_image = relsign.esp_image(esp)
    # A build leaves firmware.bin beside firmware.bin.gz: where it is there, the file has to hold that image.
    raw = args.esp[:-len(".gz")] if args.esp.endswith(".bin.gz") else ""
    if os.path.isfile(raw) and load(raw) != esp_image:
        raise ReleaseError("%s does not hold the image of %s beside it" % (args.esp, os.path.basename(raw)))
    esp_version = relsign.mark_version(esp_image, relsign.ESP_MARK)
    if esp_version != args.version:
        raise ReleaseError("%s is version %s, not %s" % (args.esp, esp_version, args.version))
    check_keys_in(esp_image, keys, args.esp)
    if args.allow_test_hook and TEST_HOOK_MARK not in esp_image:
        raise ReleaseError("%s has no test hook: --allow-test-hook is only for an image that has one" % args.esp)
    if TEST_HOOK_MARK in esp_image and not args.allow_test_hook:
        raise ReleaseError("%s has a fault built in for a test (env esp8266_4m_test_nomem); it is signed only "
                           "with --allow-test-hook and never published" % args.esp)
    check_private(esp_image, "%s (unpacked)" % os.path.basename(args.esp), items)
    copies = []
    if published:
        if not args.archives:
            raise ReleaseError("a release carries the source archives: give --archives (docs/updates.md, \"Releases\")")
        copies = [(os.path.basename(p), p) for p in archive_paths(args.archives, items)]
    if os.path.isdir(args.out):
        for name, path in copies:
            target = os.path.join(args.out, name)
            if os.path.exists(target) and os.path.samefile(target, path):
                raise ReleaseError("%s is already in --out: give another folder" % path)
    return number, esp, checked_licences(items), copies


def run(args, repo=relsign.REPO, prompt=getpass.getpass, latest=published_latest, probe=set_cloud_server.server_key):
    """Returns the paths written."""
    if args.check_archives:
        items = private_items(repo)
        archive_paths(args.check_archives, items)
        licences = os.path.join(args.check_archives, relsign.LICENCES_ASSET)
        if os.path.exists(licences):
            with zipfile.ZipFile(licences) as archive:
                for name in archive.namelist():
                    check_private(name.encode(), "%s: an entry name" % relsign.LICENCES_ASSET, items)
                    check_private(archive.read(name), "%s: %s" % (relsign.LICENCES_ASSET, name), items)
        return []
    if not args.key:
        raise ReleaseError("--key is needed")
    if args.esp is None:
        args.esp = os.path.join(relsign.REPO, ".pio", "build", "esp8266_4m", "firmware.bin.gz")
    header = os.path.join(repo, "src", "release_key.h")
    keys = relsign.keys_of(header)
    if relsign.inside(args.key, repo):
        raise ReleaseError("the key file is inside the repository")
    if relsign.holds_test_key(keys, repo):
        raise ReleaseError("src/release_key.h holds test keys; run tools/make_release_keys.py first")

    if not (args.version and args.out):
        raise ReleaseError("--version and --out are needed")
    number, esp, licences, copies = prepare(args, keys, latest, private_items(repo))
    # A release or -rcN that is meant to be published names a server that answers with one of its keys.
    if number & 0xFF and not args.allow_test_hook and number >= relsign.version_number(FIRST_CLOUD):
        set_cloud_server.check_release(relsign.esp_image(esp), repo, probe)
    passphrase = prompt("Passphrase of the key (Enter if it has none): ") or None
    point = relsign.public_point(args.key, passphrase)
    if point not in keys:
        raise ReleaseError("the key is neither of the two of src/release_key.h")
    if point != keys[1 if args.release_key_lost else 0]:
        raise ReleaseError("--release-key-lost takes the backup key: this is the release key" if args.release_key_lost
                           else "only the release key signs; the backup key stays offline (--release-key-lost)")

    # What was signed is read back and verified as a dongle would.
    head = relsign.statement_head(relsign.TARGET_ESP4M, number, len(esp), relsign.esp_digest(esp))
    signed = relsign.esp_attach(esp, relsign.sign(head, args.key, passphrase))
    statement = signed[-relsign.SIZE - 4:-4]
    if (not relsign.verify(statement, point) or statement[:relsign.SIGNED] != head
            or relsign.esp_digest(signed[:len(esp)]) != relsign.esp_digest(esp)
            or relsign.esp_image(signed) != relsign.esp_image(esp)):
        raise ReleaseError("the signed ESP8266 file does not verify")
    # What eboot will unpack over the running firmware, the file as built and as signed.
    eboot_inflate(relsign.esp_image(esp), [esp, signed])

    os.makedirs(args.out, exist_ok=True)
    path = os.path.join(args.out, relsign.ESP_ASSET)
    with open(path, "wb") as f:
        f.write(signed)
    written = [path]
    sums = ["%s  %s\n" % (hashlib.sha256(signed).hexdigest(), relsign.ESP_ASSET)]
    # The licence texts go with every release (docs/updates.md, "Releases").
    path = os.path.join(args.out, relsign.LICENCES_ASSET)
    with open(path, "wb") as f:
        f.write(licences)
    written.append(path)
    sums.append("%s  %s\n" % (hashlib.sha256(load(path)).hexdigest(), relsign.LICENCES_ASSET))
    for name, source in copies:
        path = os.path.join(args.out, name)
        sums.append("%s  %s\n" % (copy_file(source, path), name))
        written.append(path)
    path = os.path.join(args.out, "SHA256SUMS.txt")
    relsign.write_text(path, "".join(sums))
    written.append(path)
    return written


def parser():
    p = argparse.ArgumentParser(description="Sign the release file of Mini Split Buddy.")
    p.add_argument("--version")
    p.add_argument("--key")
    p.add_argument("--out")
    p.add_argument("--esp", help="default: the build of env esp8266_4m")
    p.add_argument("--archives", help="the folder with the source archives")
    p.add_argument("--check-archives", help="check the source archives in this folder and write nothing")
    p.add_argument("--allow-test-hook", action="store_true", help="sign an image with a built-in test fault")
    p.add_argument("--release-key-lost", action="store_true", help="sign with the backup key")
    p.add_argument("--notes", help="the release notes, checked for private details")
    p.add_argument("--published-latest", help="the newest published full release, instead of asking github.com")
    return p


def main(argv):
    try:
        args = parser().parse_args(argv)
        written = run(args)
    except (ReleaseError, OSError) as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    if args.check_archives:
        print("checked the archives in %s: nothing private found" % args.check_archives)
    for path in written:
        print("wrote %s" % path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
