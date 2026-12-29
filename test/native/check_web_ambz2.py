# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Checks of the AmebaZ2 build's pages (src/hal/ambz2/web_ui.py): web/ is left as it is, the packed pages fit the budget,
# name the update page "About", hide the upload, the over-the-air password and the detection button, keep the elements
# the scripts look up, their scripts still parse (needs node), and a text that is gone from web/ fails the build.
# Use: check_web_ambz2.py <work directory>
import gzip
import hashlib
import importlib.util
import os
import re
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.abspath(os.path.join(here, "..", ".."))
spec = importlib.util.spec_from_file_location("web_ui", os.path.join(root, "src", "hal", "ambz2", "web_ui.py"))
web_ui = importlib.util.module_from_spec(spec)
spec.loader.exec_module(web_ui)

fails = []
checks = 0


def expect(ok, what):
    global checks
    checks += 1
    if not ok:
        fails.append(what)


def digest(directory):
    h = hashlib.sha256()
    for name in sorted(os.listdir(directory)):
        with open(os.path.join(directory, name), "rb") as source:
            h.update(name.encode() + source.read())
    return h.hexdigest()


work = sys.argv[1]
shutil.rmtree(work, ignore_errors=True)
web = os.path.join(root, "web")
before = digest(web)
out_dir, total = web_ui.pack_to(root, work)
expect(digest(web) == before, "web/ is unchanged")
expect(total <= web_ui.packer(root).BUDGET, "within the budget")

with open(os.path.join(out_dir, "web_assets.h")) as source:
    header = source.read()
pages = {}
for symbol, body in re.findall(r"static const uint8_t WEB_(\w+)\[\] PROGMEM = \{\n(.*?)\};", header, re.S):
    pages[symbol] = gzip.decompress(bytes(int(x, 16) for x in body.replace("\n", "").split(",") if x)).decode()
expect(len(pages) == len(os.listdir(web)), "every file is packed")

for symbol in ("index_html", "settings_html", "log_html", "update_html"):
    expect(">About</a>" in pages[symbol] and ">Update</a>" not in pages[symbol], symbol + ": the tab is About")
expect('id="detect"' in pages["index_html"], "the detect button stays for the script")
expect("#detect{display:none!important}" in pages["app_css"], "and is hidden")
expect("#form .item:has(#f-ota_pass){display:none}" in pages["app_css"], "the OTA password is hidden")
expect('[data-page="update"] main>section.card:not(.about){display:none}' in pages["app_css"], "the upload is hidden")
expect('class="card about"' in pages["update_html"] and 'id="lib"' in pages["update_html"],
       "the library notice stays")
expect("update and restart work" not in pages["app_js"] + pages["common_js"], "no update in the safe mode texts")
expect("No unit found yet" not in pages["app_js"] and "Protocol detection: " not in pages["app_js"],
       "no detection state on the control page")

js = os.path.join(work, "js")
os.makedirs(js)
for symbol, text in pages.items():
    if symbol.endswith("_js"):
        path = os.path.join(js, symbol[:-3] + ".js")
        with open(path, "w") as out:
            out.write(text)
        expect(subprocess.run(["node", "--check", path]).returncode == 0, symbol + " parses")

changed = os.path.join(work, "changed")
shutil.copytree(web, changed)
with open(os.path.join(changed, "app.js"), "a") as out:
    out.write('var again="Settings, update and restart work. ";\n')
try:
    web_ui.adapt(changed, os.path.join(work, "out"))
    expect(False, "a text that is there twice is refused")
except ValueError:
    expect(True, "")

shutil.rmtree(work)
for what in fails:
    print("FAIL:", what)
print("ambz2 web pages: %d checks, %d failures" % (checks, len(fails)))
sys.exit(1 if fails else 0)
