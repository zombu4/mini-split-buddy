# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Host tests of the cloud server tools: tools/set_cloud_server.py, make_cloud_key.py, cloud_server_guard.py and the
# server check of sign_release.py, with throwaway keys made in a temporary directory and a local openssl s_server. No
# network beyond 127.0.0.1. Use: test_cloud_tools.py <work dir>
import base64
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(REPO, "tools"))
import cloud_server_guard  # noqa: E402
import make_cloud_key  # noqa: E402
import relsign  # noqa: E402
import set_cloud_server  # noqa: E402
import sign_release  # noqa: E402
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


work = tempfile.mkdtemp(dir=sys.argv[1] if len(sys.argv) > 1 else None)
repo = os.path.join(work, "repo")
keys = os.path.join(work, "keys")
os.makedirs(os.path.join(repo, "src"))
os.makedirs(os.path.join(repo, "test", "native", "test_keys"))
os.makedirs(keys)
for name in ("test_cloud_server.h", "test_release_key.h"):
    shutil.copy(os.path.join(HERE, "test_keys", name), os.path.join(repo, "test", "native", "test_keys", name))

# ---------------------------------------------------------------- make_cloud_key.py
paths = [os.path.join(keys, n + ".pem") for n in ("main", "spare", "other")]
lines = [make_cloud_key.run(p, repo, lambda _: "") for p in paths]
expect(all(len(line) == 124 for line in lines), "a public key line is 124 characters")
expect(os.stat(paths[0]).st_mode & 0o077 == 0, "the key file is the owner's alone")
refused("a key inside the repository", lambda: make_cloud_key.run(os.path.join(repo, "k.pem"), repo, lambda _: ""),
        "inside the repository")
refused("a key is not written over", lambda: make_cloud_key.run(paths[0], repo, lambda _: ""), "exists")
locked = os.path.join(keys, "locked.pem")
line = make_cloud_key.run(locked, repo, lambda _: "a passphrase")
with open(locked, "rb") as f:
    expect(b"ENCRYPTED" in f.read(), "with a passphrase the key file is encrypted")
expect(len(line) == 124, "and its public line is printed")

# ---------------------------------------------------------------- set_cloud_server.py
good = "msb1;cloud.example.org;8883;8443;%s;%s" % (lines[0], lines[1])
server = set_cloud_server.parse_line("  " + good + "\n")
expect(server[:3] == ("cloud.example.org", 8883, 8443), "a line's name and ports")
for what, line in (("a line without a spare", good.rsplit(";", 1)[0]),
                   ("an address as the name", good.replace("cloud.example.org", "192.0.2.7")),
                   ("port 0", good.replace(";8883;", ";0;")),
                   ("white space inside", good.replace("cloud.", "cloud. ")),
                   ("the main key as the spare", good.rsplit(";", 1)[0] + ";" + lines[0]),
                   ("a key that is none", good.rsplit(";", 1)[0] + ";" + "A" * 124)):
    refused(what, lambda: set_cloud_server.parse_line(line))
test = set_cloud_server.read_header(os.path.join(HERE, "test_keys", "test_cloud_server.h"))
test_key = base64.b64encode(test[3]).decode()
refused("a test key", lambda: set_cloud_server.run(good.rsplit(";", 1)[0] + ";" + test_key, repo), "a test key")
refused("the test server's name",
        lambda: set_cloud_server.run(good.replace("cloud.example.org", "cloud.example.invalid"), repo), "test server")
header = os.path.join(repo, "src", "cloud_server.h")
expect(cloud_server_guard.check(repo, [("FW_VERSION", "x")]) == [cloud_server_guard.MISSING],
       "a build without the header stops with the instruction")
expect("set_cloud_server.py" in cloud_server_guard.MISSING, "which names the tool")
expect(not cloud_server_guard.check(repo, ["MSB_TEST_KEYS"]), "a test build needs no header")
expect(set_cloud_server.run(good, repo) == header, "the header is written")
expect(set_cloud_server.read_header(header) == server, "and says what the line says")
expect(not cloud_server_guard.check(repo, []), "with the header the build goes on")


# ---------------------------------------------------------------- the release check
def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def serve(key):
    """An openssl s_server with a certificate of key; (process, port)."""
    cert = key + ".crt"
    relsign.openssl(["req", "-new", "-x509", "-key", key, "-out", cert, "-days", "1", "-subj", "/CN=test"])
    port = free_port()
    process = subprocess.Popen(["openssl", "s_server", "-accept", "127.0.0.1:%d" % port, "-cert", cert, "-key", key,
                                "-quiet"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", port), 0.2).close()
            break
        except OSError:
            time.sleep(0.05)
    return process, port


image = b"code\0" + server[0].encode() + b"\0" + server[3] + b"more" + server[4] + b"end"
presents = {}
processes = []
for which, key in (("main", paths[0]), ("spare", paths[1]), ("other", paths[2])):
    process, port = serve(key)
    processes.append(process)
    presents[which] = lambda name, _, port=port: set_cloud_server.server_key(name, 0, "127.0.0.1:%d" % port)
try:
    for which in ("main", "spare"):
        set_cloud_server.check_release(image, repo, presents[which])
        expect(True, "a server with the %s key" % which)
    refused("a server with another key", lambda: set_cloud_server.check_release(image, repo, presents["other"]),
            "neither key")
    for what, broken in (("an image without the name", image.replace(server[0].encode(), b"elsewhere.invalid")),
                         ("an image without the key", image.replace(server[3], b"")),
                         ("an image without the spare", image.replace(server[4], b""))):
        refused(what, lambda: set_cloud_server.check_release(broken, repo, presents["main"]), "not built with")
    shutil.copy(os.path.join(HERE, "test_keys", "test_cloud_server.h"), header)
    refused("a header with test values", lambda: set_cloud_server.check_release(image, repo, presents["main"]),
            "test")
    os.remove(header)
    refused("no header", lambda: set_cloud_server.check_release(image, repo, presents["main"]), "missing")

    # sign_release.run() makes the check before it asks for the passphrase.
    set_cloud_server.run(good, repo)
    release, backup = os.path.join(keys, "release.pem"), os.path.join(keys, "backup.pem")
    import make_release_keys  # noqa: E402
    make_release_keys.run(release, backup, repo, lambda _: "")
    import gzip  # noqa: E402
    real_prepare, real_private = sign_release.prepare, sign_release.private_items
    sign_release.prepare = lambda *a: (relsign.version_number("2.5.0-rc1"), gzip.compress(image), b"", [])
    sign_release.private_items = lambda _: []

    def no_prompt(_):
        raise AssertionError("asked for the passphrase")

    args = sign_release.parser().parse_args(["--version", "2.5.0-rc1", "--key", release, "--out",
                                             os.path.join(work, "out")])
    refused("signing while the server presents another key",
            lambda: sign_release.run(args, repo, no_prompt, lambda: "", presents["other"]), "neither key")
    sign_release.prepare, sign_release.private_items = real_prepare, real_private
    expect(not os.path.exists(os.path.join(work, "out")), "nothing is written")
finally:
    for process in processes:
        process.kill()
        process.wait()

shutil.rmtree(work)
print("cloud server tools: %d checks, %d failed" % (checks, fails))
sys.exit(1 if fails else 0)
