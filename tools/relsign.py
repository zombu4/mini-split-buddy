# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# What the release tools and the build check share (design 23.2, 23.8): versions, the signed statement (src/relsig.h),
# the two carriers, the public key and self-test headers, and signing and verifying through the openssl command.
import gzip
import hashlib
import hmac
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
TARGET_ESP4M, TARGET_RTL, TARGET_SELFTEST = 1, 2, 0xF2
PRERELEASE, TEST, FINAL = 1, 2, 0xFF
SELFTEST_NUMBER = 0x000000FF  # 0.0.0, so that every running release takes it
ESP_ASSET, RTL_ASSET = "minisplit-buddy-4m.bin.gz", "minisplit-buddy-rtl8720cf.uf2"
ESP_MARK, RTL_MARK = b"MSB-ESP4M-VERSION:", b"MSB-AMBZ2-GUARD:"
RTL_BOARD, RTL_FIRMWARE = b"generic-rtl8720cf-2mb-896k", b"minisplitbuddy-rtl"
RTL_TEST_FIRMWARE = b"minisplitbuddy-rtl-test"  # env rtl_test_* (platformio.ini)
RTL_FAMILY = 0xE08F7564
# The public key of the board's image keys (LibreTiny boards/_base/realtek-ambz2-image.json), which the build passes
# to the firmware as IMAGE_PUBLIC_KEY, and the image hash key (ota1 = ota2). Both are public.
IMAGE_PUBLIC = bytes.fromhex("68513ef83e396b12ba059a900f36b6d31d11fe1c5d25eb8aa7c550307f9c2405")
IMAGE_HASH_KEY = bytes(range(31)) + b"\x5f"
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


def test_image():
    """testImage() of src/hal/ambz2/selftest.h with serial 2: the image of the writer's self test."""
    image = bytearray(b"\xff" * 0x4200)

    def mac(data):
        return hmac.new(IMAGE_HASH_KEY, bytes(data), hashlib.sha256).digest()

    image[0x20:0x40] = IMAGE_PUBLIC
    first, second = 0x200, 0x120
    struct.pack_into("<II", image, 0xE0, first, 0x4000 - 0xE0)
    image[0xE8] = 0x02
    struct.pack_into("<I", image, 0xF4, 2)
    struct.pack_into("<II", image, 0x4000, second, 0xFFFFFFFF)
    image[0x4008] = 0x08
    image[0x4060:0x4060 + second] = bytes(i & 0xFF for i in range(second))
    mark = RTL_MARK + b"0\0"  # inside a hashed part, with its end (TEST_MARK_OFFSET)
    image[0x40A0:0x40A0 + len(mark)] = mark
    image[0:32] = mac(image[0xE0:0x140])
    image[0xE0 + 0x60 + first:0xE0 + 0x60 + first + 32] = mac(image[:0xE0 + 0x60 + first])
    image[0x4000 + 0x60 + second:0x4000 + 0x60 + second + 32] = mac(image[0x4000:0x4000 + 0x60 + second])
    return bytes(image)


def rtl_digest(image):
    return hashlib.sha256(hashlib.sha256(image[:0x1000]).digest() + hashlib.sha256(image[0x1000:]).digest()).digest()


def selftest_head():
    image = test_image()
    return statement_head(TARGET_SELFTEST, SELFTEST_NUMBER, len(image), rtl_digest(image))


def selftest_header(a, b, test):
    """The text of src/hal/ambz2/selftest_sig.h or of the test one: the statements of the writer's self test."""
    arrays = c_array("SELFTEST_STATEMENT_A", a) + c_array("SELFTEST_STATEMENT_B", b)
    if test:
        return LICENCE + "// Signed with the TEST keys.\n#pragma once\n#include <cstdint>\n" + arrays
    return (LICENCE + "// selftest_sig.h - the statements of the writer's self test (selftest.h), signed with the release "
            "key (A) and the\n// backup key (B). Written by tools/make_release_keys.py or tools/sign_release.py "
            "--selftest.\n#pragma once\n#include <cstdint>\n#ifdef MSB_TEST_KEYS\n"
            "#include \"../../../test/native/test_keys/test_selftest_sig.h\"\n#else\n" + arrays + "#endif\n")


def write_text(path, text):
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write(text)


def selftest_statements(release_path, backup_path, release_pass=None, backup_pass=None):
    head = selftest_head()
    return sign(head, release_path, release_pass), sign(head, backup_path, backup_pass)


def check_selftest(header_path, release, backup):
    """ReleaseError unless the header's statements are these keys' signatures of the current test image."""
    found = arrays_in(read(header_path))
    head = selftest_head()
    for name, point in (("SELFTEST_STATEMENT_A", release), ("SELFTEST_STATEMENT_B", backup)):
        statement = found.get(name, b"")
        if statement[:SIGNED] != head or not verify(statement, point):
            raise ReleaseError("%s: %s is not the signature of the writer's test image; run "
                               "tools/sign_release.py --selftest" % (header_path, name))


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
    counts: the RTL8720CF image also holds the mark of the writer's self-test image, followed by "0" (selftest.h)."""
    version = rb"([0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z._-]+)?)\x00"
    found = set(re.findall(re.escape(mark) + version, image))
    if len(found) != 1:
        raise ReleaseError("the image names %d versions, not one" % len(found))
    return found.pop().decode()


# ---------------------------------------------------------------- the RTL8720CF carrier (UF2)
def _tags(block):
    """[(type, value)] of a UF2 block, and the offset in the data area behind the zero terminator."""
    flags, length = struct.unpack_from("<I", block, 8)[0], struct.unpack_from("<I", block, 16)[0]
    tags, at = [], length
    end = 476 - (24 if flags & 0x4000 else 0)
    if not flags & 0x8000:
        return tags, None
    while at + 4 <= end:
        size = block[32 + at]
        kind = int.from_bytes(block[33 + at:36 + at], "little")
        if not size or not kind:
            return tags, at + 4
        if size < 4 or at + size > end:
            raise ReleaseError("a UF2 block with damaged tags")
        tags.append((kind, bytes(block[36 + at:32 + at + size])))
        at += (size + 3) & ~3
    return tags, None


def _part_is_ota(value, target):
    index = value[0] & 0x0F if target == 1 else value[1] >> 4
    names = value[3:].split(b"\0")
    return bool(index) and index <= len(names) and names[index - 1] == b"ota%d" % target


def uf2_firmware(data):
    """The firmware name tag of block 0."""
    tags, _ = _tags(data[:512])
    return dict(tags).get(0x00DE43)


def uf2_image(data, target=1):
    """The image an update into slot target writes, as ota_slot.h takes it from the file."""
    if len(data) % 512 or not data:
        raise ReleaseError("not a UF2 file")
    header, body, parts, inside, names = {}, bytearray(), 0, False, {}
    for n in range(len(data) // 512):
        b = data[512 * n:512 * n + 512]
        if struct.unpack_from("<II", b, 0) != (0x0A324655, 0x9E5D5157) or struct.unpack_from("<I", b, 508)[0] != 0x0AB16F30:
            raise ReleaseError("not a UF2 file")
        flags, addr, length, seq, count, family = struct.unpack_from("<IIIIII", b, 8)
        if family != RTL_FAMILY or seq != n or count != len(data) // 512:
            raise ReleaseError("not a whole UF2 file for this chip")
        tags, _ = _tags(b)
        for kind, value in tags:
            if n == 0:
                names[kind] = value
            if kind == 0xC0EE0C:
                inside = _part_is_ota(value, target)
                parts += inside
        if not n or not inside or not length or flags & 1:
            continue
        chunk = b[32:32 + length]
        if parts == 2:
            header[addr] = chunk
        elif addr >= 0x1000:
            if addr != 0x1000 + len(body):
                raise ReleaseError("the blocks of the UF2 are out of order")
            body += chunk
    if names.get(0xCA25C8) != RTL_BOARD or names.get(0x00DE43) not in (RTL_FIRMWARE, RTL_TEST_FIRMWARE):
        raise ReleaseError("the UF2 is for another board or holds another firmware")
    first = b"".join(header[a] for a in sorted(header))
    if parts != 2 or len(first) != 0x1000 or not body:
        raise ReleaseError("the UF2 does not hold the image for slot %d" % target)
    return bytes(first + body)


def uf2_serial(data):
    return struct.unpack_from("<I", uf2_image(data), 0xF4)[0]


def uf2_statement_at(data):
    """The offset in the file of the 116 bytes behind the tags of block 0."""
    _, behind = _tags(data[:512])
    flags = struct.unpack_from("<I", data, 8)[0]
    end = 476 - (24 if flags & 0x4000 else 0)
    if behind is None or behind + SIZE > end:
        raise ReleaseError("block 0 of the UF2 has no room for the statement behind its tags")
    return 32 + behind


# ltchiptool (uf2tool/models/uf2.py, write_header) writes this note into the unused room of block 0, behind the tags.
UF2_NOTE = b"Hi! Please visit https://docs.libretiny.eu/ to read specifications of this file format."


def uf2_room(data):
    """(offset in the file of the statement, end of block 0's data area); ReleaseError unless the room behind the tags
    holds nothing but zeros and the note, which the statement then takes the place of."""
    at = uf2_statement_at(data)
    end = 32 + 476 - (24 if struct.unpack_from("<I", data, 8)[0] & 0x4000 else 0)
    if any(data[at:end].replace(UF2_NOTE, b"")):
        raise ReleaseError("the room behind the tags of block 0 is not empty (already signed?)")
    return at, end


def uf2_attach(data, statement):
    at, end = uf2_room(data)
    return data[:at] + statement + bytes(end - at - SIZE) + data[end:]
