#!/usr/bin/env python3
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Writes src/cloud_server.h, the public cloud server of a build (design 7.3), from the connection line the server's
# installer prints, for the owner to run.
#   tools/set_cloud_server.py '<connection line>'
# A line without a spare key, with a test key or with a test name is refused. The header holds the server's dongle
# name, its two ports and its two public keys, and nothing else of the server.
import base64
import binascii
import os
import re
import subprocess
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import relsign  # noqa: E402
from relsign import ReleaseError  # noqa: E402

TEST_HEADER = os.path.join(relsign.TEST_KEY_DIR, "test_cloud_server.h")
# SubjectPublicKeyInfo of a P-256 key up to the point's first byte (04, uncompressed).
KEY_HEAD = relsign.der_of_point(b"\x04")
KEYS = ("CLOUD_PUBLIC_KEY", "CLOUD_PUBLIC_SPARE")


def parse_line(line):
    """(name, broker port, sign-up port, main key, spare key) of msb1;<name>;<broker>;<sign-up>;<key>;<spare>, by the
    rules of src/cloud_id.cpp, with the spare required."""
    line = line.strip()
    if len(line) > 400 or any(c in line for c in " \t\r\n"):
        raise ReleaseError("a connection line is one piece of at most 400 characters")
    parts = line.split(";")
    if len(parts) != 6 or parts[0] != "msb1":
        raise ReleaseError("not a connection line with a spare key: msb1;name;port;port;key;spare")
    name = parts[1]
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.-]{0,63}", name) or re.fullmatch(r"(.*\.)?[0-9]+\.?", name):
        raise ReleaseError("the server name must be a host name of at most 64 characters, not an address")
    ports = []
    for text in parts[2:4]:
        if not re.fullmatch(r"[0-9]{1,5}", text) or not 1 <= int(text) <= 65535:
            raise ReleaseError("a port must be a number from 1 to 65535")
        ports.append(int(text))
    keys = []
    for text in parts[4:]:
        try:
            der = base64.b64decode(text, validate=True)
        except (binascii.Error, ValueError):
            der = b""
        # 65 bytes of point: the head ends with its first byte.
        if len(text) != 124 or len(der) != 91 or not der.startswith(KEY_HEAD):
            raise ReleaseError("a key of the line is not a P-256 public key")
        keys.append(der)
    if keys[0] == keys[1]:
        raise ReleaseError("the spare is the main key")
    return name, ports[0], ports[1], keys[0], keys[1]


def read_header(path):
    """(name, broker port, sign-up port, main key, spare key) of a cloud server header."""
    text = relsign.read(path)
    name = re.search(r'CLOUD_PUBLIC_NAME\[\] PROGMEM = "([^"\\]*)";', text)
    broker = re.search(r"CLOUD_PUBLIC_BROKER_PORT = ([0-9]+);", text)
    enrol = re.search(r"CLOUD_PUBLIC_ENROL_PORT = ([0-9]+);", text)
    keys = {}
    for key, body in re.findall(r"(CLOUD_PUBLIC_(?:KEY|SPARE))\[91\] PROGMEM = \{(.*?)\};", text, re.S):
        keys[key] = bytes(int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]{2}", body))
    if not (name and broker and enrol and all(len(keys.get(k, b"")) == 91 for k in KEYS)):
        raise ReleaseError("%s is not a cloud server header: write it with tools/set_cloud_server.py" % path)
    return name.group(1), int(broker.group(1)), int(enrol.group(1)), keys[KEYS[0]], keys[KEYS[1]]


def test_values(server, repo=relsign.REPO):
    """What of server is a test value, "" if nothing is."""
    test = read_header(os.path.join(repo, TEST_HEADER))
    if server[0].lower() == test[0].lower():
        return "the test server's name"
    if set(server[3:]) & set(test[3:]):
        return "a test key"
    return ""


def header_text(server):
    name, broker, enrol, main_key, spare = server
    arrays = "".join(
        "static const uint8_t %s[91] PROGMEM = {\n%s\n};\n"
        % (key, "\n".join("    " + " ".join("0x%02x," % b for b in der[i:i + 16]) for i in range(0, 91, 16)))
        for key, der in zip(KEYS, (main_key, spare)))
    return (relsign.LICENCE
            + "// cloud_server.h - the public cloud server, written by tools/set_cloud_server.py. The name is meant to be"
              "\n// published. No other value of the server belongs in this repository.\n"
              "#pragma once\n#include <Arduino.h>\n#include <cstdint>\n"
            + 'static const char CLOUD_PUBLIC_NAME[] PROGMEM = "%s";\n' % name
            + "static const uint16_t CLOUD_PUBLIC_BROKER_PORT = %d;\n" % broker
            + "static const uint16_t CLOUD_PUBLIC_ENROL_PORT = %d;\n" % enrol
            + arrays)


def run(line, repo=relsign.REPO):
    """Writes src/cloud_server.h of repo and returns its path."""
    server = parse_line(line)
    what = test_values(server, repo)
    if what:
        raise ReleaseError("the line holds %s" % what)
    path = os.path.join(repo, "src", "cloud_server.h")
    relsign.write_text(path, header_text(server))
    return path


def server_key(name, port, connect=None):
    """The DER public key the server presents for the SNI name; connect: host:port instead of name:port."""
    try:
        shown = subprocess.run(["openssl", "s_client", "-connect", connect or "%s:%d" % (name, port),
                                "-servername", name], input=b"", capture_output=True, timeout=30).stdout
    except subprocess.TimeoutExpired:
        raise ReleaseError("%s port %d does not answer" % (name, port))
    pem = re.search(rb"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----", shown, re.S)
    if not pem:
        raise ReleaseError("%s port %d presented no certificate" % (name, port))
    public = relsign.openssl(["x509", "-pubkey", "-noout"], pem.group(0) + b"\n")
    return relsign.openssl(["pkey", "-pubin", "-outform", "DER"], public)


def check_release(image, repo=relsign.REPO, probe=server_key):
    """ReleaseError unless image holds the name and both keys of src/cloud_server.h, the header holds no test value and
    the server at that name presents one of the two keys on its broker port."""
    path = os.path.join(repo, "src", "cloud_server.h")
    if not os.path.isfile(path):
        raise ReleaseError("src/cloud_server.h is missing: run tools/set_cloud_server.py")
    server = read_header(path)
    what = test_values(server, repo)
    if what:
        raise ReleaseError("src/cloud_server.h holds %s" % what)
    name, broker, _, main_key, spare = server
    if name.encode() + b"\0" not in image or main_key not in image or spare not in image:
        raise ReleaseError("the image was not built with the server of src/cloud_server.h")
    if probe(name, broker) not in (main_key, spare):
        raise ReleaseError("the server at %s port %d presents neither key of src/cloud_server.h" % (name, broker))


def main(argv):
    if len(argv) != 1:
        print("usage: set_cloud_server.py '<connection line>'", file=sys.stderr)
        return 2
    try:
        path = run(argv[0])
    except (ReleaseError, OSError) as error:
        print("error: %s" % error, file=sys.stderr)
        return 1
    print("wrote %s" % path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
