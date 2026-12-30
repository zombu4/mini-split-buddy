# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Host tests of the release tools: tools/relsign.py, make_release_keys.py, sign_release.py, release_key_guard.py and
# web_online.py, with throwaway keys made in a temporary directory. No network. Use: test_release_tools.py <work dir>
import gzip
import hashlib
import importlib.util
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(REPO, "tools"))
import make_release_keys  # noqa: E402
import relsign  # noqa: E402
import release_key_guard  # noqa: E402
import sign_release  # noqa: E402
import web_online  # noqa: E402
from relsign import ReleaseError  # noqa: E402

checks = fails = 0


def expect(ok, what):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
        print("FAIL: %s" % what)


def refused(what, call, text=""):
    try:
        call()
    except ReleaseError as error:
        expect(text in str(error), "%s: refused with %r" % (what, str(error)))
        return
    expect(False, "%s: not refused" % what)


def load(path):
    with open(path, "rb") as f:
        return f.read()


def save(path, data):
    with open(path, "wb") as f:
        f.write(data)


def module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    loaded = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(loaded)
    return loaded


work = tempfile.mkdtemp(dir=sys.argv[1] if len(sys.argv) > 1 else None)
repo = os.path.join(work, "repo")
keys = os.path.join(work, "keys")
os.makedirs(os.path.join(repo, "src"))
os.makedirs(os.path.join(repo, "tools"))
os.makedirs(os.path.join(repo, "test", "native"))
os.makedirs(keys)
shutil.copytree(os.path.join(HERE, "test_keys"), os.path.join(repo, "test", "native", "test_keys"))
for name in ("relsign.py", "gzip_fw.py"):
    shutil.copy(os.path.join(REPO, "tools", name), os.path.join(repo, "tools", name))
shutil.copy(os.path.join(REPO, "src", "release_key.h"), os.path.join(repo, "src", "release_key.h"))

# ---------------------------------------------------------------- versions
for text, number in (("2.4.0-rc1", 0x02040001), ("2.4.0-rc254", 0x020400FE), ("2.4.0", 0x020400FF),
                     ("2.4.1-neverkeeps", 0x02040100), ("99.255.255", 0x63FFFFFF), ("0.0.1", 0x000001FF)):
    expect(relsign.version_number(text) == number, "version " + text)
for text in ("", "2.4", "2.4.0.", "2.04.0", "2.4.0-", "2.4.0-rc0", "2.4.0-rc255", "2.4.0-rc01", "2.4.0-rc1x",
             "100.0.0", "2.256.0", "v2.4.0", "2.4.0 "):
    refused("version %r" % text, lambda: relsign.version_number(text))


def env_version(name):
    """FW_VERSION of an environment of platformio.ini."""
    ini = load(os.path.join(REPO, "platformio.ini")).decode()
    section = ini.split("[env:%s]\n" % name, 1)[1].split("\n[", 1)[0]
    return re.search(r'-DFW_VERSION=\\"([^"\\]+)\\"', section).group(1)


# A dongle refuses an older version: the build with the fault built in has to stay newer than the release build.
expect(relsign.version_number(env_version("esp8266_4m_test_nomem"))
       > relsign.version_number(env_version("esp8266_4m")), "esp8266_4m_test_nomem is newer than esp8266_4m")

# ---------------------------------------------------------------- the TEST keys are never a release's
expect(relsign.holds_test_key(relsign.keys_of(os.path.join(REPO, "test", "native", "test_keys",
                                                           "test_release_key.h")), REPO), "test keys are known")
# The repository's own release_key.h holds the test keys until the owner's keys are made; each state is checked.
points = relsign.keys_of(os.path.join(REPO, "src", "release_key.h"))
here = release_key_guard.check(REPO, [("FW_VERSION", '\\"2.4.1\\"')])
if relsign.holds_test_key(points, REPO):
    expect(here[1] and "test keys" in here[1][0], "this repository (test keys): no release is built")
else:
    expect(here == ([], []), "this repository (release keys): a release is built: %r" % (here,))
# The scratch repository starts with the test keys, whichever this one holds.
relsign.write_text(os.path.join(repo, "src", "release_key.h"), relsign.key_header(
    *relsign.keys_of(os.path.join(HERE, "test_keys", "test_release_key.h")), False))
guard = release_key_guard.check(repo, [("FW_VERSION", '\\"2.4.1\\"')])
expect(guard[1] and "test keys" in guard[1][0], "a release is not built with test keys in release_key.h")
expect(release_key_guard.check(repo, [("FW_VERSION", '\\"2.4.1-rc1\\"')])[1], "nor a pre-release")
expect(release_key_guard.check(repo, ["MSB_TEST_KEYS", ("FW_VERSION", '\\"2.4.1\\"')])[1],
       "nor a release version with -DMSB_TEST_KEYS")
warned, errors = release_key_guard.check(repo, ["MSB_TEST_KEYS", ("FW_VERSION", '\\"2.4.0-testkeys\\"')])
expect(warned and not errors, "a test-key build of a test version, with a warning")
warned, errors = release_key_guard.check(repo, [("FW_VERSION", '\\"2.4.1-hangsetup\\"')])
expect(warned and not errors, "a test version, with a warning")

# ---------------------------------------------------------------- make_release_keys.py
release, backup = os.path.join(keys, "release.pem"), os.path.join(keys, "backup.pem")


def answers(*given):
    left = list(given)
    return lambda _: left.pop(0)


one, two = "first passphrase 1", "second passphrase 2"
refused("a key inside the repository",
        lambda: make_release_keys.run(os.path.join(repo, "k.pem"), backup, repo, answers()), "inside the repository")
if os.path.exists(repo.upper()):  # a case-insensitive volume: another spelling of the same directory
    refused("a key inside the repository, spelled in capitals",
            lambda: make_release_keys.run(os.path.join(repo.upper(), "k.pem"), backup, repo, answers()),
            "inside the repository")
os.symlink(repo, os.path.join(work, "link"))
refused("a key inside the repository through a link",
        lambda: make_release_keys.run(os.path.join(work, "link", "src", "k.pem"), backup, repo, answers()),
        "inside the repository")
refused("one file for both", lambda: make_release_keys.run(release, release, repo, answers()), "two files")
refused("two different entries", lambda: make_release_keys.run(release, backup, repo, answers(one, two)), "differ")
expect(not os.path.exists(release) and not os.path.exists(backup), "nothing written so far")
# any passphrase the owner chooses, the same one for both keys, or none at all (Enter): then the files are unencrypted
plain_r, plain_b = os.path.join(work, "plain-r.pem"), os.path.join(work, "plain-b.pem")
make_release_keys.run(plain_r, plain_b, repo, answers("", "", "", ""))
expect(b"ENCRYPTED" not in load(plain_r) and b"BEGIN PRIVATE KEY" in load(plain_r), "no passphrase: unencrypted key")
expect(not os.stat(plain_r).st_mode & 0o077, "unencrypted key readable by the owner only")
expect(len(make_release_keys.relsign.sign(b"head", plain_r, None)) > 0, "an unencrypted key signs without a passphrase")
short_r, short_b = os.path.join(work, "short-r.pem"), os.path.join(work, "short-b.pem")
make_release_keys.run(short_r, short_b, repo, answers("ab", "ab", "ab", "ab"))
expect(b"ENCRYPTED PRIVATE KEY" in load(short_r) and b"ENCRYPTED PRIVATE KEY" in load(short_b),
       "a short passphrase, the same for both keys, is taken")
make_release_keys.run(release, backup, repo, answers(one, one, two, two))
expect(b"ENCRYPTED PRIVATE KEY" in load(release) and b"ENCRYPTED PRIVATE KEY" in load(backup), "encrypted")
expect(not os.stat(release).st_mode & 0o077, "readable by the owner only")
refused("a key is not written over", lambda: make_release_keys.run(release, backup, repo, answers()), "exists")
header = os.path.join(repo, "src", "release_key.h")
public = relsign.keys_of(header)
expect(not relsign.holds_test_key(public, repo), "new public keys")
expect(b"PRIVATE" not in load(header), "no private key in the header")
expect(release_key_guard.check(repo, [("FW_VERSION", '\\"2.4.1\\"')]) == ([], []), "a release builds now")

for text, version in ((b"2.4.1", "2.4.1"), (b"2.4.1-rc2", "2.4.1-rc2")):
    expect(relsign.mark_version(b"x" + relsign.ESP_MARK + text + b"\0y", relsign.ESP_MARK) == version, "the version")
refused("no version", lambda: relsign.mark_version(b"x" + relsign.ESP_MARK + b"0\0", relsign.ESP_MARK), "0 versions")
refused("two versions", lambda: relsign.mark_version(
    relsign.ESP_MARK + b"2.4.0\0" + relsign.ESP_MARK + b"2.4.1\0", relsign.ESP_MARK), "2 versions")

# ---------------------------------------------------------------- sign_release.py
gzip_fw = module(os.path.join(REPO, "tools", "gzip_fw.py"), "gzip_fw_t")


def esp_file(version, key_points, extra=b""):
    raw = bytearray(b"\xe9\x01\x03\x40") + bytearray(20000)
    body = relsign.ESP_MARK + version.encode() + b"\0" + b"".join(key_points)
    raw[0x2000:0x2000 + len(body)] = body
    raw[0x3000:0x3000 + len(extra)] = extra
    return gzip_fw.pack(bytes(raw))


esp_path = os.path.join(work, "esp.bin.gz")


def built(version, key_points=None, extra=b""):
    save(esp_path, esp_file(version, key_points or public, extra))


def archive(path, files, owner="root"):
    with tarfile.open(path, "w:gz") as tar:
        for name, data in files:
            info = tarfile.TarInfo(name)
            info.size = len(data)
            info.uname = info.gname = owner
            tar.addfile(info, io.BytesIO(data))


# What a release carries besides the signed file: the source archives.
archives = os.path.join(work, "archives")
os.makedirs(archives)
for name in sign_release.ARCHIVES:
    archive(os.path.join(archives, name), [(name[:-7] + "/a.c", b"int a;")])
release_notes = os.path.join(work, "release-notes.txt")
save(release_notes, b"Faster updates.\n")


def args(version, *more, key=release, out="out", latest="2.3.0"):
    return sign_release.parser().parse_args(
        ["--version", version, "--key", key, "--out", os.path.join(work, out), "--esp", esp_path,
         "--published-latest", latest, "--archives", archives, "--notes", release_notes] + list(more))


def sign(a, passphrase=one):
    return sign_release.run(a, repo, answers(passphrase), lambda: "2.3.0")


built("2.4.1")
written = sign(args("2.4.1"))
COPIED = [(n, os.path.join(archives, n)) for n in
          ("minisplit-buddy-source.tar.gz", "framework-arduinoespressif8266-3.30102.0.tar.gz",
           "PubSubClient-2.8.tar.gz")]
expect([os.path.basename(p) for p in written]
       == [relsign.ESP_ASSET, relsign.LICENCES_ASSET] + [n for n, _ in COPIED]
       + ["SHA256SUMS.txt"], "a final release writes the signed file, licenses.zip, the three archives and SHA256SUMS.txt")
expect(sorted(os.listdir(os.path.join(work, "out"))) == sorted(os.path.basename(p) for p in written),
       "and nothing else")
expect(all(load(p) == load(source) for p, (_, source) in zip(written[2:-1], COPIED)), "copied as they are")
signed = load(written[0])
expect(relsign.esp_image(signed) == gzip.decompress(load(esp_path)), "the signed gzip inflates to the built image")
statement = signed[-120:-4]
expect(relsign.verify(statement, public[0]) and not relsign.verify(statement, public[1]), "signed by the release key")
expect(statement[:52] == relsign.statement_head(1, 0x020401FF, len(load(esp_path)),
                                                relsign.esp_digest(load(esp_path))), "the ESP statement")
sums = load(written[-1]).decode().split()
want = [hashlib.sha256(signed).hexdigest(), relsign.ESP_ASSET, hashlib.sha256(load(written[1])).hexdigest(),
        relsign.LICENCES_ASSET]
for name, source in COPIED:
    want += [hashlib.sha256(load(source)).hexdigest(), name]
expect(sums == want, "SHA256SUMS.txt names every file")
with zipfile.ZipFile(written[1]) as bundle:
    held = bundle.namelist()
    expect(held == ["LICENSE", "THIRD-PARTY.md"]
           + ["licenses/" + n for n in sorted(os.listdir(os.path.join(REPO, "licenses"))) if not n.startswith(".")]
           and "licenses/LGPL-2.1.txt" in held, "licenses.zip holds every licence text")
    expect(all(bundle.read(n) == load(os.path.join(REPO, n)) for n in held), "as they are in the repository")
again = os.path.join(work, "again.zip")
relsign.licences_zip(again)
expect(load(again) == load(written[1]), "licenses.zip is the same from the same files")
# Only the release key signs; the backup key when the release key is lost, and never a test build.
refused("the backup key", lambda: sign(args("2.4.1", key=backup), two), "only the release key")
lost = load(sign(args("2.4.1", "--release-key-lost", key=backup, out="lost"), two)[0])
expect(relsign.verify(lost[-120:-4], public[1]) and not relsign.verify(lost[-120:-4], public[0]),
       "--release-key-lost signs with the backup key")
refused("--release-key-lost with the release key", lambda: sign(args("2.4.1", "--release-key-lost")), "backup key")
built("2.4.1-neverkeeps")
refused("--release-key-lost for a test build",
        lambda: sign(args("2.4.1-neverkeeps", "--release-key-lost", key=backup), two), "not for a test build")
built("2.4.1")


def nothing(what, text, *more, version="2.4.1"):
    # No passphrase is given: the refusal comes before it is asked for.
    refused(what, lambda: sign_release.run(args(version, *more, out="withheld"), repo, answers(), lambda: "2.3.0"),
            text)
    expect(not os.path.exists(os.path.join(work, "withheld")), "%s: nothing written" % what)


# The source archives of a release.
nothing("no --archives", "give --archives", "--archives", "")
bad = os.path.join(work, "bad-archives")
for name in sign_release.ARCHIVES:
    shutil.rmtree(bad, ignore_errors=True)
    shutil.copytree(archives, bad)
    os.remove(os.path.join(bad, name))
    nothing("without " + name, name + " is missing", "--archives", bad)
    save(os.path.join(bad, name), b"")
    nothing("an empty " + name, name + " is missing or empty", "--archives", bad)
    save(os.path.join(bad, name), b"not an archive")
    nothing("not a tar.gz: " + name, "not a readable", "--archives", bad)
    save(os.path.join(bad, name), load(os.path.join(archives, name))[:-20])
    nothing("cut: " + name, "not a readable", "--archives", bad)
built("2.4.1-rc2")
candidate = [os.path.basename(p) for p in sign(args("2.4.1-rc2", out="rc"))]
expect("minisplit-buddy-source.tar.gz" in candidate and len(candidate) == 6, "a pre-release carries the archives")
nothing("a pre-release without archives", "give --archives", "--archives", "", version="2.4.1-rc2")
# Archives made by hand, checked alone.


def check_only(folder):
    return sign_release.run(sign_release.parser().parse_args(["--check-archives", folder]), repo,
                            answers(), lambda: "2.3.0")


before = sorted(os.listdir(archives))
expect(check_only(archives) == [] and sorted(os.listdir(archives)) == before, "--check-archives writes nothing")
shutil.rmtree(bad, ignore_errors=True)
shutil.copytree(archives, bad)
os.remove(os.path.join(bad, sign_release.ARCHIVES[1]))
refused("--check-archives without one of them", lambda: check_only(bad), "is missing")

# An image with a built-in test fault.
built("2.4.0-rc11", extra=b"MSB-TEST-NOMEM\0")
nothing("a test hook", "never published", version="2.4.0-rc11")
hooked = sign(args("2.4.0-rc11", "--allow-test-hook", "--archives", "", out="hook"))
expect([os.path.basename(p) for p in hooked] == [relsign.ESP_ASSET, relsign.LICENCES_ASSET, "SHA256SUMS.txt"],
       "a test hook is signed with --allow-test-hook, for no release")
built("2.4.0-rc8")
nothing("--allow-test-hook for an image without the hook", "no test hook", "--allow-test-hook", version="2.4.0-rc8")
built("2.4.1")
nothing("--allow-test-hook in a full release", "no test hook", "--allow-test-hook")
refused("a key inside the repository", lambda: sign(args("2.4.1", key=os.path.join(repo, "k.pem"))), "inside")
refused("below the published release", lambda: sign(args("2.4.1", latest="2.5.0")), "below")
refused("another version than built", lambda: sign(args("2.4.2")), "not 2.4.2")
built("2.4.1", key_points=relsign.keys_of(os.path.join(HERE, "test_keys", "test_release_key.h")))
refused("built with other keys", lambda: sign(args("2.4.1")), "public keys")
built("2.4.1")
for text in ("write to someone@example.org", "the unit at 192.168.1.4", "see /Users/somebody/x", "in ~/keys"):
    notes = os.path.join(work, "notes.md")
    save(notes, text.encode())
    refused("notes: " + text, lambda: sign(args("2.4.1", "--notes", notes)), "holds")
third = os.path.join(keys, "third.pem")
make_release_keys.generate(third, one)
refused("a third key", lambda: sign(args("2.4.1", key=third)), "neither")
refused("no file to sign", lambda: sign(args("2.4.1", "--esp", "")), "no file to sign")
built("2.4.1-neverkeeps")
test_build = sign(args("2.4.1-neverkeeps", out="test"))
expect([os.path.basename(p) for p in test_build] == [relsign.ESP_ASSET, relsign.LICENCES_ASSET, "SHA256SUMS.txt"],
       "a test build")
expect(load(test_build[0])[-120:-4][9] == relsign.TEST, "flagged as a test build")

# The bootloader's inflate of what was signed: a file that does not give the built image is not signed.
good = load(esp_path)
sign_release.eboot_inflate(relsign.esp_image(good), [good])
refused("eboot writes another image", lambda: sign_release.eboot_inflate(relsign.esp_image(good)[:-1] + b"x", [good]),
        "inflate")
# run() asks it: with a program in its place that refuses, nothing is signed.
inflater = sign_release._inflater
sign_release._inflater = lambda: shutil.which("false")
built("2.4.1")
refused("run() with an inflate that fails", lambda: sign(args("2.4.1", out="withheld")), "inflate")
expect(not os.path.exists(os.path.join(work, "withheld")), "run() with an inflate that fails: nothing written")
sign_release._inflater = inflater
# firmware.bin beside the file (esp.bin here) is what the file has to hold.
built("2.4.1")
good = load(esp_path)
beside = esp_path[:-3]
save(beside, relsign.esp_image(good)[:-1] + b"x")
nothing("another image beside the file", "does not hold the image of esp.bin")
save(beside, relsign.esp_image(good))
expect(len(sign(args("2.4.1", out="beside"))) == 6, "the image beside the file is the one it holds")
os.remove(beside)

# ---------------------------------------------------------------- private details are never signed
# A made-up signer and a made-up src/secrets.h in the scratch repository.
saved = {n: os.environ.get(n) for n in ("HOME", "USER", "LOGNAME", "LNAME", "USERNAME")}
os.environ.update(HOME="/srv/people/signerhome", USER="signeracct", LOGNAME="signeracct", LNAME="signeracct",
                  USERNAME="signeracct")
secrets = os.path.join(repo, "src", "secrets.h")
save(secrets, rb"""#pragma once
#include "not_private.h"
// #define OLD_PASS "commented-away"
/* "also-commented" */
#define DEFAULT_WIFI_SSID   "net//work \"one\""   // "a comment"
#define DEFAULT_WIFI_PASS   "split-" /* between */ "secret"
#define DEFAULT_HOSTNAME    "abc"
#define DEFAULT_NTP_SERVER  \
    "time\056example"
#define DEFAULT_TIME_ZONE   "EST5EDT,M3.2.0,M11.1.0"
""")
expect(sign_release.c_strings(load(secrets)) == [b'net//work "one"', b"split-secret", b"abc", b"time.example"],
       "the strings of secrets.h")


def private_build(esp_extra=b""):
    built("2.4.1", extra=esp_extra)


def withheld(what, text, value, *more):
    try:
        # No passphrase is given: the refusal comes before it is asked for.
        sign_release.run(args("2.4.1", *more, out="withheld"), repo, answers(), lambda: "2.3.0")
    except ReleaseError as error:
        expect(text in str(error) and value not in str(error), "%s: refused with %r" % (what, str(error)))
    else:
        expect(False, "%s: not refused" % what)
    expect(not os.path.exists(os.path.join(work, "withheld")), "%s: nothing written" % what)


for value, kind in ((b"/srv/people/signerhome/sdk/a.c", "the signer's home directory"),
                    (b"/srv/people/signerhome\0", "the signer's home directory"),
                    (b"/Users/signeracct/a.c", "the signer's account name"),
                    (b"/home/signerhome/a.c", "the signer's account name"),
                    (b"D:\\Users\\signeracct\\a.c", "the signer's account name"),
                    (b'net//work "one"', "a value of src/secrets.h"),
                    (b"split-secret", "a value of src/secrets.h"),
                    (b"time.example", "a value of src/secrets.h")):
    private_build(esp_extra=value)
    withheld("ESP image, " + kind, "esp.bin.gz (unpacked) holds " + kind, value.decode())
private_build(esp_extra=b"split-secret")
withheld("the offset", "at offset %d" % 0x3000, "split-secret")
# Other accounts' paths, short and public values and commented-out strings are signed.
allowed = (b"/Users/builder/newlib/a.c\0/home/runner/b.c\0C:\\Users\\other\\c.c\0/Users/signeracct2/d.c\0"
           b"/srv/people/signerhome2/e.c\0abc\0EST5EDT,M3.2.0,M11.1.0\0commented-away\0also-commented\0"
           b"not_private.h\0a comment\0")
private_build(esp_extra=allowed)
expect(len(sign(args("2.4.1", out="allowed"))) == 6, "what is not private is signed")

# Nor in the other files of a release: archive member and owner names and the files of this project's source.
private_build()
source_name = sign_release.SOURCE_ARCHIVE
for what, files, owner, text in (
        ("a member name", [("Users/signeracct/a.c", b"x")], "root", "a member name holds"),
        ("an owner name", [("a/a.c", b"x")], "signeracct", "account name as the owner"),
        ("a secret in the source", [("a/a.c", b"split-secret")], "root", "a value of src/secrets.h")):
    shutil.rmtree(bad, ignore_errors=True)
    shutil.copytree(archives, bad)
    archive(os.path.join(bad, source_name), files, owner)
    withheld("source archive, " + what, text, "split-secret", "--archives", bad)

notes = os.path.join(work, "notes.md")
private_build()
for value, kind in (("split-secret", "a value of src/secrets.h"),
                    ("in /srv/people/signerhome", "the signer's home directory")):
    save(notes, value.encode())
    withheld("notes, " + kind, "notes.md holds " + kind, value, "--notes", notes)
save(notes, load(release_notes))
expect(len(sign(args("2.4.1", "--notes", notes, out="clean-notes"))) == 6, "clean notes")
# licenses.zip: a made-up value that a licence text holds.
save(secrets, b'#define DEFAULT_HOSTNAME "General Public"\n')
withheld("licenses.zip", "licenses.zip: ", "General Public")
os.remove(secrets)
for name, value in saved.items():
    if value is None:
        os.environ.pop(name, None)
    else:
        os.environ[name] = value

test_repo_header = os.path.join(repo, "src", "release_key.h")
save(test_repo_header, relsign.key_header(*relsign.keys_of(os.path.join(HERE, "test_keys", "test_release_key.h")),
                                          False).encode())
built("2.4.1")
refused("test keys in release_key.h", lambda: sign(args("2.4.1")), "test keys")

# ---------------------------------------------------------------- the pages of the signed builds
web4 = os.path.join(work, "web4")
shutil.copytree(os.path.join(REPO, "web"), web4)
web_online.adapt(web4)
page = load(os.path.join(web4, "update.html")).decode()
expect("Online update" in page and "minisplit-buddy-4m.bin.gz" in page and "Offer pre-releases" in page, "4 MB page")
expect('id="sigoff" hidden>Signature checking is off<' in page and 'id="sigbtn"' in page, "the signature warning and button")
embed = module(os.path.join(REPO, "tools", "web_embed.py"), "web_embed_t")
_, total = embed.generate(web4)
expect(total <= embed.BUDGET, "the signed pages fit the budget: %d bytes" % total)

# The online card's script on a stub page.
STUB = """
"use strict";
var els={},posts=[],fail=null;
function element(id){return els[id]||(els[id]={id:id,hidden:false,disabled:false,checked:false,style:{},
  children:[],files:[],classList:{add:function(){},remove:function(){}},addEventListener:function(){},
  appendChild:function(c){this.children.push(c)},text:"",
  get textContent(){return this.text},set textContent(t){this.text=t;if(t==="")this.children=[]}})}
global.document={createElement:function(){return element("new"+Object.keys(els).length)}};
global.location={search:""};global.setTimeout=function(){return 1};global.clearTimeout=function(){};
var info={firmware:"2.4.0-rc1",online:{state:"idle",latest:null,prerelease:false,installable:false,checked_s_ago:null,
  progress:null,error:null,note:null,daily:false,offer_pre:false,install_failed:false}};
function done(v){return {then:function(f){f(v);return {catch:function(){}}},catch:function(){}}}
global.MSB={$:element,say:function(m,t){m.textContent=t||""},get:function(){return done(info)},
  post:function(u){posts.push(u);return done({ok:true})}};
require(process.argv[2]);
function check(ok,what){if(!ok){console.log("FAIL: "+what);process.exitCode=1}}
check(element("oninstall").hidden&&element("onbar").hidden&&!element("onstay").hidden,"before a check");
function says(latest,installable,prerelease,age){
  info.online.latest=latest;info.online.installable=installable;info.online.prerelease=prerelease;
  info.online.checked_s_ago=age;element("oncheck").onclick();return element("onstate").textContent}
var run="Running version 2.4.0-rc1.";
check(element("onstate").textContent===run+" Not checked for a newer release yet.","never checked");
check(says("2.4.1",true,false,5)===run+" A newer release is available: Install 2.4.1. The file is verified when you "
  +"install it. Checked 5 s ago.","installable: "+element("onstate").textContent);
check(says("2.4.1",true,true,5).indexOf("Install 2.4.1 (pre-release). The file is verified")>0,"a pre-release");
check(says("2.4.0-rc1",false,false,5)==="You run the newest release (2.4.0-rc1). Checked 5 s ago.","the newest");
check(says("2.3.0",false,false,5)===run+" No newer release: the newest one offered is 2.3.0. Checked 5 s ago.","older");
check(says(null,false,false,5)===run+" No release was reported.","checked, none reported");
says(null,false,false,null);posts.length=0;
info.online.latest="2.4.1";info.online.installable=true;info.online.checked_s_ago=5;
element("oncheck").onclick();
check(posts[0]==="/update/check","check");
check(!element("oninstall").hidden&&element("onstate").textContent.indexOf("Install 2.4.1.")>=0,
  "found: "+element("onstate").textContent);
element("oninstall").onclick();
check(posts[1]==="/update/online?version=2.4.1","install");
element("ondaily").onchange.call({checked:true});element("onpre").onchange.call({checked:false});
check(posts[2]==="/update/options?daily=1"&&posts[3]==="/update/options?prerelease=0","switches");
info.online.state="error";info.online.error="the file was refused";info.online.install_failed=true;
element("oncheck").onclick();
check(element("onmsg").textContent.indexOf("Not installed: the file was refused")===0,"a failed install");
function step(required,off_step,left){info.signature={required:required,off_step:off_step,seconds_left:left};element("oncheck").onclick();posts.length=0;}
function press(){element("sigbtn").onclick();return posts.pop()}
step(true,null,null);
check(element("sigoff").hidden&&!element("sigbtn").hidden&&press()==="/update/signing/off","signature: required");
step(true,"power_cycle",540);
check(element("sigbtn").hidden&&element("sigtext").textContent.indexOf("pull the plug")>=0
  &&element("sigtext").textContent.indexOf("9 min")>=0,"signature: waiting for the plug: "+element("sigtext").textContent);
step(true,"confirm",600);
check(element("sigoff").hidden&&!element("sigbtn").hidden&&press()==="/update/signing/confirm","signature: confirm");
step(false,null,null);
check(!element("sigoff").hidden&&global.MSB.unsigned===true&&press()==="/update/signing/on","signature: off");
// The About box follows the running version: one set of rows, from the status every page asks for.
function rows(){return element("about").children.map(function(c){return c.textContent}).join("|")}
check(element("about").children.length===10&&rows().indexOf("Version|2.4.0-rc1|")===0,"about: "+rows());
element("space").textContent="Room for 500 KB.";
info={firmware:"2.4.1",build_id:"abc123",online:{state:"idle",latest:"2.4.1",prerelease:false,installable:false,
  checked_s_ago:5,progress:null,error:null,note:null,daily:false,offer_pre:false,install_failed:false}};
global.MSB.onInfo(info);
check(element("about").children.length===10&&rows().indexOf("Version|2.4.1|Build|abc123|")===0,"about anew: "+rows());
check(element("space").textContent==="Room for 500 KB.","a status without update_free leaves the line");
check(element("onstate").textContent.indexOf("You run the newest release (2.4.1).")===0,"the card too");
element("onmsg").textContent="refused";global.MSB.onInfo(info);
check(element("onmsg").textContent==="refused","an unchanged status leaves the message");
info.online.note="a note";global.MSB.onInfo(info);
check(element("onmsg").textContent==="a note","a changed one is shown");
"""
stub = os.path.join(work, "stub.js")
save(stub, STUB.encode())
# The page's whole script: web/update.js as adapted, with the card's script behind it.
expect(subprocess.run(["node", stub, os.path.join(web4, "update.js")]).returncode == 0, "the online card's script")
PENDING_STUB = """
"use strict";
var info={},shown=[],timers=[],update=false,fail=false;
global.document={body:{prepend:function(e){shown.push(e);e.remove=function(){var i=shown.indexOf(e);if(i>=0)shown.splice(i,1)}}}};
global.setInterval=function(f,ms){timers.push([f,ms])};
global.MSB={el:function(t,c,x){return {tag:t,cls:c,text:x}},$:function(id){return update&&id==="sigoff"?{}:null},
  get:function(){return {then:function(f){if(!fail)f(info);return {catch:function(){}}}}}};
function load(signature){info={signature:signature};shown=[];timers=[];
  delete require.cache[require.resolve(process.argv[2])];require(process.argv[2])}
function poll(signature){info={signature:signature};timers[0][0]()}
function check(ok,what){if(!ok){console.log("FAIL: "+what);process.exitCode=1}}
load({required:true,off_step:null});check(!shown.length,"nothing pending");
check(timers.length===1&&timers[0][1]===30000,"asked again every 30 s");
load(undefined);check(!shown.length,"no signature member");
["power_cycle","confirm"].forEach(function(step){load({required:true,off_step:step});
  check(shown.length===1&&shown[0].cls==="msg"&&shown[0].text.indexOf("being switched off")>0,"pending: "+step)});
// A page that is already open.
load({required:true,off_step:null});
poll({required:true,off_step:"power_cycle"});poll({required:true,off_step:"power_cycle"});
check(shown.length===1&&shown[0].text.indexOf("being switched off")>0,"a request made later, one line");
fail=true;timers[0][0]();fail=false;check(shown.length===1,"a dongle that does not answer keeps the line");
poll({required:false,off_step:null});
check(shown.length===1&&shown[0].text==="Signature checking is off","off, after the confirmation");
poll({required:true,off_step:null});check(!shown.length,"gone once it is on again");
update=true;poll({required:false,off_step:null});check(!shown.length,"the Update page has its own line for off");
"""
stub = os.path.join(work, "pending-stub.js")
save(stub, PENDING_STUB.encode())
script = os.path.join(work, "pending.js")
save(script, web_online.PENDING.encode())
expect(subprocess.run(["node", stub, script]).returncode == 0, "the pending request's line")
expect(load(os.path.join(web4, "common.js")).decode().endswith(web_online.PENDING), "on every page: common.js")
for name in ("update.js", "common.js"):
    expect(subprocess.run(["node", "--check", os.path.join(web4, name)]).returncode == 0, name + " parses")

# ---------------------------------------------------------------- handlers that wait during a download
web_cpp = load(os.path.join(REPO, "src", "web.cpp")).decode()
for start in ("static void saveFromRequest() {", "static void handleReboot() {", "static void handleSafeMode() {",
              "static void handleFactory() {", 'server.on("/api/reboot", HTTP_POST'):
    at = web_cpp.index(start)
    expect("onlineRefuses()" in web_cpp[at:at + 250], "waits during a download: " + start)

shutil.rmtree(work)
print("release tools: %d checks, %d failures" % (checks, fails))
sys.exit(1 if fails else 0)
