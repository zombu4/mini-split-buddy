# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Runs test_bearclient against "openssl s_server" on 127.0.0.1 with throwaway RSA and ECDSA certificates: full size
# records with the large buffer; with the small one the server is asked for short records (BearSSL sends
# max_fragment_length, which OpenSSL honours), also when it would send short ones by itself; and with the answer read
# only behind a close that connected() has seen.
# Use: test_bearclient.py <test_bearclient binary> <work directory>
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

binary = os.path.abspath(sys.argv[1])
work = tempfile.mkdtemp(dir=sys.argv[2])
size = 60000
with open(os.path.join(work, "file"), "w") as out:
    out.write("".join(chr(ord("a") + i % 26) for i in range(size)))
certs = {"rsa": ["-newkey", "rsa:2048"], "ec": ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256"]}
for name, how in certs.items():
    subprocess.run(["openssl", "req", "-x509", "-nodes", "-subj", "/CN=localhost", "-days", "1", "-keyout",
                    name + ".key", "-out", name + ".crt"] + how, cwd=work, check=True, capture_output=True)

LARGE, SMALL = 16384 + 325, 4096 + 325
fails = checks = 0
for name in certs:
    for buffer, extra, late in ((LARGE, [], []), (SMALL, [], []), (SMALL, ["-max_send_frag", "1024"], []),
                                (SMALL, [], ["late"])):
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        server = subprocess.Popen(["openssl", "s_server", "-accept", "127.0.0.1:%d" % port, "-cert", name + ".crt",
                                   "-key", name + ".key", "-tls1_2", "-WWW", "-naccept", "1"] + extra,
                                  cwd=work, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        try:
            # s_server writes "ACCEPT" once it listens.
            while True:
                line = server.stdout.readline()
                if not line or line.startswith(b"ACCEPT"):
                    break
            done = subprocess.run([binary, str(port), str(buffer), "file", str(size)] + late, timeout=30)
        finally:
            server.kill()
            server.wait()
        checks += 1
        if done.returncode:
            fails += 1
            print("FAIL: %s, buffer %d %s %s: exit %d" % (name, buffer, extra, late, done.returncode))
shutil.rmtree(work)
print("TLS client: %d checks, %d failures" % (checks, fails))
sys.exit(1 if fails else 0)
