# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# What the release tools and the build check share (design 23.2, 23.8): versions, the signed statement (src/relsig.h),
# the carrier of the signed file, the public key header, and signing and verifying through the openssl command.
import gzip
import hashlib
import importlib.util
import os
import re
import struct
import subprocess
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
MAGIC = b"MSBREL1\0"
SIZE, SIGNED = 116, 52
TARGET_ESP4M = 1
PRERELEASE, TEST, FINAL = 1, 2, 0xFF
ESP_ASSET = "minisplit-buddy-4m.bin.gz"
ESP_MARK = b"MSB-ESP4M-VERSION:"
TEST_KEY_DIR = os.path.join("test", "native", "test_keys")


LICENCES_ASSET = "licenses.zip"


class ReleaseError(Exception):
    pass


def inside(path, root):
    """True if path is root or below it. Directories are compared as files (samefile), not as strings, so that a
    differently cased spelling on a case-insensitive volume counts too."""
    path = os.path.realpath(path)
    while True:
        if os.path.exists(path) and os.path.samefile(path, root):
            return True
        parent = os.path.dirname(path)
        if parent == path:
            return False
        path = parent


def licences_zip(path, repo=REPO):
    """Writes the licence files of a release (LICENSE, THIRD-PARTY.md and licenses/) to path. Entries carry a fixed
    time and no owner, so the same files give the same archive."""
    folder = os.path.join(repo, "licenses")
    names = ["LICENSE", "THIRD-PARTY.md"] + ["licenses/" + n for n in sorted(os.listdir(folder))
                                             if not n.startswith(".")]
    with zipfile.ZipFile(path, "w") as out:
        for name in names:
            entry = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            entry.compress_type = zipfile.ZIP_DEFLATED
            entry.external_attr = 0o644 << 16
            with open(os.path.join(repo, *name.split("/")), "rb") as f:
                out.writestr(entry, f.read())


def version_number(text):
    """The 32 bit number of "X.Y.Z", "X.Y.Z-rcN" or "X.Y.Z-<name>"; ReleaseError for anything else."""
    part = r"(0|[1-9][0-9]*)"
    found = re.fullmatch(part + r"\." + part + r"\." + part + r"(?:-([0-9A-Za-z._-]+))?", text)
    if not found:
        raise ReleaseError("not a version: %r" % text)
    major, minor, patch = (int(found.group(i)) for i in (1, 2, 3))
    name = found.group(4)
    pre = FINAL
    if name is not None:
        rc = re.fullmatch(r"rc([0-9].*)", name)
        if rc:
            if not re.fullmatch(r"[1-9][0-9]*", rc.group(1)) or int(rc.group(1)) > 254:
                raise ReleaseError("not a version: %r" % text)
            pre = int(rc.group(1))
        else:
            pre = 0
    if major > 99 or minor > 255 or patch > 255:
        raise ReleaseError("not a version: %r" % text)
    return major << 24 | minor << 16 | patch << 8 | pre


def flags_of(number):
    pre = number & 0xFF
    return 0 if pre == FINAL else PRERELEASE if pre else TEST


def statement_head(target, number, length, digest):
    return MAGIC + struct.pack("<BBHII", target, flags_of(number), 0, number, length) + digest


def openssl(args, data=None):
    done = subprocess.run(["openssl"] + args, input=data, capture_output=True)
    if done.returncode:
        raise ReleaseError("openssl %s failed: %s" % (args[0], done.stderr.decode(errors="replace").strip()))
    return done.stdout


def pass_args(passphrase):
    """(-passin arguments, standard input) for a key; nothing of the passphrase is put on a command line."""
    if passphrase is None:
        return [], None
    return ["-passin", "stdin"], passphrase.encode() + b"\n"


def public_point(key_path, passphrase=None):
    """The 65 byte uncompressed point of a private key file."""
    args, stdin = pass_args(passphrase)
    der = openssl(["pkey", "-in", key_path, "-pubout", "-outform", "DER"] + args, stdin)
    if len(der) != 91 or der[-65] != 4:
        raise ReleaseError("%s is not a P-256 key" % key_path)
    return der[-65:]


def der_of_point(point):
    """SubjectPublicKeyInfo of a P-256 point."""
    return bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200") + point


def _der_int(data, at):
    if data[at] != 0x02:
        raise ReleaseError("unexpected signature encoding")
    n = data[at + 1]
    value = int.from_bytes(data[at + 2:at + 2 + n], "big")
    return value.to_bytes(32, "big"), at + 2 + n


def raw_signature(der):
    if der[0] != 0x30:
        raise ReleaseError("unexpected signature encoding")
    r, at = _der_int(der, 2)
    s, _ = _der_int(der, at)
    return r + s


def der_signature(raw):
    def integer(b):
        v = b.lstrip(b"\0") or b"\0"
        if v[0] & 0x80:
            v = b"\0" + v
        return b"\x02" + bytes([len(v)]) + v

    body = integer(raw[:32]) + integer(raw[32:])
    return b"\x30" + bytes([len(body)]) + body


def sign(head, key_path, passphrase=None):
    """head (52 bytes) followed by its signature: a statement."""
    with tempfile.TemporaryDirectory() as tmp:
        data = os.path.join(tmp, "head")
        with open(data, "wb") as f:
            f.write(head)
        args, stdin = pass_args(passphrase)
        der = openssl(["dgst", "-sha256", "-sign", key_path] + args + [data], stdin)
    return head + raw_signature(der)


def verify(statement, point):
    """True if statement's signature is point's."""
    with tempfile.TemporaryDirectory() as tmp:
        key, sig, data = (os.path.join(tmp, n) for n in ("key.der", "sig", "head"))
        for path, content in ((key, der_of_point(point)), (sig, der_signature(statement[SIGNED:SIZE])),
                              (data, statement[:SIGNED])):
            with open(path, "wb") as f:
                f.write(content)
        done = subprocess.run(["openssl", "dgst", "-sha256", "-verify", key, "-keyform", "DER", "-signature", sig,
                               data], capture_output=True)
    return done.returncode == 0


# ---------------------------------------------------------------- the key headers
def c_array(name, data):
    rows = ["    " + " ".join("0x%02x," % b for b in data[i:i + 16]) for i in range(0, len(data), 16)]
    return "static const uint8_t %s[%d] = {\n%s\n};\n" % (name, len(data), "\n".join(rows))


def arrays_in(text):
    """name -> bytes of the arrays of a header."""
    found = {}
    for name, size, body in re.findall(r"static const uint8_t (\w+)\[(\d+)\] = \{(.*?)\};", text, re.S):
        data = bytes(int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]{2}", body))
        if len(data) != int(size):
            raise ReleaseError("array %s is damaged" % name)
        found[name] = data
    return found


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def keys_of(header_path):
    """(release point, backup point) of a public key header (its own arrays, not those it includes)."""
    found = arrays_in(read(header_path))
    try:
        return found["RELSIG_RELEASE_KEY"], found["RELSIG_BACKUP_KEY"]
    except KeyError:
        raise ReleaseError("%s holds no key pair" % header_path)


def test_keys_of(repo=REPO):
    return keys_of(os.path.join(repo, TEST_KEY_DIR, "test_release_key.h"))


def holds_test_key(points, repo=REPO):
    return bool(set(points) & set(test_keys_of(repo)))


LICENCE = ("// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy "
           "Firmware License 1.0 (see LICENSE).\n")


def key_header(release, backup, test):
    """The text of src/release_key.h (test False) or of the test keys' header (test True)."""
    arrays = c_array("RELSIG_RELEASE_KEY", release) + c_array("RELSIG_BACKUP_KEY", backup)
    if test:
        return (LICENCE + "// TEST KEYS ONLY. Their private halves are in this directory and public: a build that holds "
                "them is never\n// released (tools/release_key_guard.py).\n#pragma once\n#include <cstdint>\n" + arrays)
    return (LICENCE + "// release_key.h - the public keys a release file has to be signed with: the release key and the "
            "offline backup key\n// (65 byte P-256 points). Written by tools/make_release_keys.py. With -DMSB_TEST_KEYS "
            "(test builds) the test keys\n// stand in.\n#pragma once\n#include <cstdint>\n#ifdef MSB_TEST_KEYS\n"
            "#include \"../test/native/test_keys/test_release_key.h\"\n#else\n" + arrays + "#endif\n")


def write_text(path, text):
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write(text)


# ---------------------------------------------------------------- the ESP8266 carrier (.bin.gz)
def _gzip_fw():
    spec = importlib.util.spec_from_file_location("gzip_fw", os.path.join(HERE, "gzip_fw.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def esp_check_built(data):
    """ReleaseError unless data is a .bin.gz as tools/gzip_fw.py writes it for a 4 MB build, not yet signed."""
    crc = _gzip_fw().crc8266
    if (len(data) < 36 or data[:4] != b"\x1f\x8b\x08\x04" or data[12:14] != b"M4"
            or struct.unpack_from("<I", data, 16)[0] != len(data) - 28
            or struct.unpack_from("<I", data, 20)[0] != crc(data[24:])):
        raise ReleaseError("not the firmware.bin.gz of a 4 MB build (or already signed)")


def esp_digest(original):
    return hashlib.sha256(original[:16] + original[24:]).digest()


def esp_attach(original, statement):
    """original, then the statement and ISIZE once more, with the extra field's length and CRC covering them."""
    crc = _gzip_fw().crc8266
    tail = original[24:] + statement + original[-4:]
    total = 24 + len(tail)
    return original[:16] + struct.pack("<II", total - 28, crc(tail)) + tail


def esp_image(data):
    """The inflated application image of an unsigned or signed .bin.gz."""
    inflate = __import__("zlib").decompressobj(31)
    return inflate.decompress(data)


def mark_version(image, mark):
    """The version behind mark in an image; ReleaseError if there is none or more than one. Only a whole version
    counts."""
    version = rb"([0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z._-]+)?)\x00"
    found = set(re.findall(re.escape(mark) + version, image))
    if len(found) != 1:
        raise ReleaseError("the image names %d versions, not one" % len(found))
    return found.pop().decode()
