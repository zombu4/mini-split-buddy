# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Checks of the web pages on the host: the header tools/web_embed.py makes unpacks to the files of web/, the pages fit
# the budget, and the settings description written by test_settings.cpp is one JSON document with what the settings
# page reads, and so is the settings document of /api/config. The packed files are written, unpacked, to a directory:
# the page checks (check_settings_page.js, check_app_page.js, check_packed.js, check_render.js) run on those.
# Use: check_web.py <settings description file> <config document file> <directory for the unpacked files>
import gzip
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile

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
os.makedirs(sys.argv[3], exist_ok=True)
for name in names:
    symbol = web_embed.symbol(name)
    array = re.search(r"static const uint8_t WEB_%s\[\] PROGMEM = \{(.*?)\};" % symbol, header, re.S)
    expect(array is not None, name + ": array")
    if array is None:
        continue
    packed = bytes(int(x, 16) for x in array.group(1).replace("\n", "").split(","))
    with open(os.path.join(web, name), "rb") as f:
        source = f.read()
    shipped = web_embed.strip(name, source)
    expect(gzip.decompress(packed) == shipped, name + ": unpacks to the stripped source")
    expect(web_embed.strip(name, shipped) == shipped, name + ": stripping again changes nothing")
    expect(re.search(rb"(?m)^[ \t]|[ \t]$|\n\n", shipped) is None, name + ": no indentation, trailing blank or empty line")
    expect(shipped.count(b"<!--" if name.endswith(".html") else b"Licensed under") == 1, name + ": one licence comment")
    with open(os.path.join(sys.argv[3], name), "wb") as out:
        out.write(gzip.decompress(packed))
    if name.endswith(".js"):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, name)
            with open(path, "wb") as out:
                out.write(shipped)
            expect(subprocess.run(["node", "--check", path]).returncode == 0, name + ": stripped script parses")
    expect(packed[3:8] == b"\0\0\0\0\0", name + ": no flags, no time stamp")
    expect(b"Licensed under the Mini Split Buddy Firmware License" in shipped, name + ": licence header")
    expect(b"mock" not in source.lower(), name + ": no test fixture in a shipped page")
    # Every file a page loads is one of web/.
    for wanted in re.findall(rb'(?:src|href)="([a-z]+\.(?:js|css))"', source):
        expect(wanted.decode() in names, name + ": loads " + wanted.decode())

# What goes and what stays, by language.
for kind, given, left in (
        (".js", b"// Licensed under x\n  // a\n\n  var u=\"http://x/*y*/\"; // c\n", b"// Licensed under x\nvar u=\"http://x/*y*/\";"),
        (".js", b"var a=/\\/\\/[/]\"'/g; // c\ns.replace(/_/g,\" \");\nt.split(/[:,]/)[0];\n",
         b"var a=/\\/\\/[/]\"'/g;\ns.replace(/_/g,\" \");\nt.split(/[:,]/)[0];"),
        (".js", b"  x = (a + 1) / 2 / b[0] /* d */ / 3;  \n", b"x = (a + 1) / 2 / b[0]   / 3;"),
        (".js", b"  return\n  ++i\n  (f)()\n\n  x.in / 2\n", b"return\n++i\n(f)()\nx.in / 2"),
        (".js", b"a/* one\n two */b\nc+/**/+d\nf(/* e */1)\n", b"a\nb\nc+ +d\nf( 1)"),
        (".js", b"return /a b/.test(s) // /\n", b"return /a b/.test(s)"),
        (".css", b"/* Licensed under x */\n/* a\n b */\na :hover , b{ color : red ; }\n",
         b"/* Licensed under x */\na :hover , b{color :red;}"),
        (".css", b"@media (max-width: 9px) and (min-width: 1px) {\n  p { width: calc(1px + 2px); margin: 0 auto }\n}\n",
         b"@media (max-width: 9px) and (min-width: 1px){p{width:calc(1px + 2px);margin:0 auto}}"),
        (".css", b"a  b::after{content:\"/*  x\"; --v: 1px,  2px}\n", b"a b::after{content:\"/*  x\";--v:1px, 2px}"),
        (".css", b".x {\n  font-family: a, \"b  c\";\n  b: url(d  e.png)\n}\n", b".x{font-family:a,\"b  c\";b:url(d  e.png)}"),
        (".html", b"<!doctype html>\n<!-- Licensed under x -->\n<!-- a\n b -->\n<p>\n    one   two<!-- c -->\n  <b>x</b> <i>y</i>\n</p>\n",
         b"<!doctype html>\n<!-- Licensed under x -->\n<p>\none two\n<b>x</b> <i>y</i>\n</p>"),
        (".html", b"<p title=\"a  >  b\n  c\">  d</p>\n<script src=\"a.js\"></script>\n",
         b"<p title=\"a  >  b\n  c\"> d</p>\n<script src=\"a.js\"></script>")):
    got = web_embed.strip("t" + kind, given)
    expect(got == left, "stripping of %r gives %r" % (given, got))
    expect(web_embed.strip("t" + kind, got) == got, "stripping %r again changes nothing" % given)
for kind, given in (
        (".js", b"var s=`x`;\n"), (".js", b"if(a) /x/.test(b)\n"), (".js", b"{}\n/x/.test(b)\n"), (".js", b"a++ / 2\n"),
        (".js", b"var s=\"a\\\nb\";\n"), (".js", b"var s=\"a\n"), (".js", b"/* a\n"), (".js", b"x=/a\n"),
        (".css", b"a/**/.b{}\n"), (".css", b"a{b:\"c}\n"), (".css", b"a{b:c\n"), (".css", b"/* a\n"),
        (".html", b"<pre> a </pre>\n"), (".html", b"<textarea></textarea>\n"), (".html", b"<style>p{}</style>\n"),
        (".html", b"<script>a()</script>\n"), (".html", b"<script src=\"a.js\">a()</script>\n"), (".html", b"<!-- a\n")):
    try:
        web_embed.strip("t" + kind, given)
        expect(False, "%r is refused" % given)
    except ValueError:
        expect(True, "%r is refused" % given)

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

# One flash sector of the update room has to be left over a build.
room = gzip_fw.update_room(gzip_fw.sketch_size(small), FS)
expect(not gzip_fw.check_room(room - 4096, small, FS)[1], "4096 bytes of update room spare passes")
expect(gzip_fw.check_room(room - 4095, small, FS)[1] ==
       ["less than 4096 bytes of update room are left over this build"], "4095 bytes spare fails")

# pack(): Zopfli's stream inflates to the image, and the same image gives the same file.
given = bytearray(b"\xe9\x01\x03\x20") + bytearray((i * 7 + (i >> 9)) & 0xFF for i in range(4, 30000))
packed = gzip_fw.pack(bytes(given))
expect(gzip.decompress(packed) == bytes(given) and packed == gzip_fw.pack(bytes(given)), "the packed image")
with open(os.path.join(root, "web", "app.js"), "rb") as f:
    text = f.read()
expect(web_embed.pack(text) == web_embed.pack(text) and gzip.decompress(web_embed.pack(text)) == text, "a packed page")

# What the flash layout needs of a build (tools/gzip_fw.py check_layout).
ld = os.path.join(root, "ld", "eagle.flash.4m.vault.ld")
four = bytearray(image(100))
four[3] = 0x40
expect(not gzip_fw.check_layout(bytes(four), ld), "a 4 MB image with its script passes")
with tempfile.TemporaryDirectory() as tmp:
    stock = os.path.join(tmp, "stock.ld")
    with open(ld) as f, open(stock, "w") as out:
        out.write(f.read().replace("0x405F0000", "0x405FA000"))
    expect(any("_FS_end" in why for why in gzip_fw.check_layout(bytes(four), stock)),
           "a script that does not keep the vault's zone free is refused")
small1m = bytearray(image(100))
small1m[3] = 0x20
expect(gzip_fw.check_layout(bytes(small1m), ld) == ["the image header carries flash size code 2"],
       "a build with a 1 MB header")

for what in fails:
    print("FAIL: " + what)
print("web pages: %d bytes gzipped, %d checks, %d failed" % (total, checks, len(fails)))
sys.exit(1 if fails else 0)
