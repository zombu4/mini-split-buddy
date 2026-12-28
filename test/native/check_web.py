# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Checks of the web pages on the host: the header tools/web_embed.py makes unpacks to the files of web/, the pages fit
# the budget, and the settings description written by test_settings.cpp is one JSON document with what the settings
# page reads, and so is the settings document of /api/config.
# Use: check_web.py <settings description file> <config document file>
import gzip
import importlib.util
import json
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.join(here, "..", "..")
spec = importlib.util.spec_from_file_location("web_embed", os.path.join(root, "tools", "web_embed.py"))
web_embed = importlib.util.module_from_spec(spec)
spec.loader.exec_module(web_embed)

fails = []
checks = 0


def expect(ok, what):
    global checks
    checks += 1
    if not ok:
        fails.append(what)


web = os.path.join(root, "web")
header, total = web_embed.generate(web)
expect(header == web_embed.generate(web)[0], "the same sources give the same header")
expect(total <= web_embed.BUDGET, "the pages fit the budget")
names = sorted(os.listdir(web))
expect(re.search(r'#define WEB_ASSETS_HASH "[0-9a-f]{8}"', header) is not None, "asset hash")
for name in names:
    symbol = web_embed.symbol(name)
    array = re.search(r"static const uint8_t WEB_%s\[\] PROGMEM = \{(.*?)\};" % symbol, header, re.S)
    expect(array is not None, name + ": array")
    if array is None:
        continue
    packed = bytes(int(x, 16) for x in array.group(1).replace("\n", "").split(","))
    with open(os.path.join(web, name), "rb") as f:
        source = f.read()
    expect(gzip.decompress(packed) == source, name + ": unpacks to the source")
    expect(packed[3:8] == b"\0\0\0\0\0", name + ": no flags, no time stamp")
    expect(b"Licensed under the Mini Split Buddy Firmware License" in source, name + ": licence header")
    expect(b"mock" not in source.lower(), name + ": no test fixture in a shipped page")
    # Every file a page loads is one of web/.
    for wanted in re.findall(rb'(?:src|href)="([a-z]+\.(?:js|css))"', source):
        expect(wanted.decode() in names, name + ": loads " + wanted.decode())

with open(sys.argv[1], encoding="utf-8") as f:
    document = json.load(f)
groups = [g[0] for g in document["groups"]]
for field in document["fields"]:
    expect(field["group"] in groups, field["name"] + ": known group")
    expect(field["type"] in ("text", "password", "bool", "choice", "number", "ip", "zone"), field["name"] + ": type")
    expect(field["type"] not in ("choice", "zone") or len(field["options"]) > 1, field["name"] + ": options")
for key in ("live", "stored", "pins_ignored", "safe_defaults"):
    expect(key in document, "description: " + key)

# The document of GET /api/config, as settingsConfigDocument() writes it.
with open(sys.argv[2], encoding="utf-8") as f:
    config = json.load(f)
expect(config.get("time_zone") == "UTC0", "config: time_zone is a string")
expect("tz_offset_min" not in config, "config: the old name is not listed")
for field in document["fields"]:
    key = field["name"] + ("_set" if field["type"] == "password" else "")
    expect(key in config, "config: " + key)

# The update room guard of tools/gzip_fw.py, on a made-up image: bootloader sector, then one segment.
spec = importlib.util.spec_from_file_location("gzip_fw", os.path.join(root, "tools", "gzip_fw.py"))
gzip_fw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gzip_fw)
FS = 0x402EB000


def image(segment):
    return (b"\0" * 0x1000 + b"\xe9\x01\x03\x20" + b"\0" * 4 + b"\0" * 4 + segment.to_bytes(4, "little")
            + b"\0" * segment)


expect(gzip_fw.sketch_size(image(100)) == (0x1000 + 16 + 100 + 16) & ~15, "sketch size of an image")
expect(gzip_fw.update_room(529040, FS) == 425984, "update room of a 529040 byte sketch")
expect(gzip_fw.unpack_limit(376053, 425984, FS) == 0xEB000 - 0x5D000, "unpack limit of an upload")
small = image(500000)
expect(not gzip_fw.check_room(376053, small, FS)[1], "an image that fits passes")
expect(gzip_fw.check_room(460000, small, FS)[1] == ["the gzip image does not fit the update room over this build"],
       "too large for the room fails")
# Bytes behind the last segment make the file longer than the sketch the dongle measures.
expect(gzip_fw.check_room(200000, image(100000) + b"\0" * 700000, FS)[1] ==
       ["the image is too large to unpack below the upload over this build"], "an image too large to unpack fails")

for what in fails:
    print("FAIL: " + what)
print("web pages: %d bytes gzipped, %d checks, %d failed" % (total, checks, len(fails)))
sys.exit(1 if fails else 0)
