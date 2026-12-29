# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO pre-build script of the AmebaZ2 environment, in place of tools/web_embed.py: packs the pages of web/ with
# that script's own functions, after taking out of a copy what this image cannot do: the firmware upload (ota_inl.h), the
# over-the-air password, and protocol detection (acuart.cpp opens no port). The update page stays as "About", for the
# version, the copyright and the library notice. web/ itself and the other environments are not touched. Each change
# names the text it replaces and how often that text is there; any other count fails the build.
import importlib.util
import os
import shutil
import sys

# (file, text, replacement, occurrences)
CHANGES = [
    ("index.html", '<a href="/update">Update</a>', '<a href="/update">About</a>', 1),
    ("settings.html", '<a href="/update">Update</a>', '<a href="/update">About</a>', 1),
    ("log.html", '<a href="/update">Update</a>', '<a href="/update">About</a>', 1),
    ("update.html", '<a href="/update" aria-current="page">Update</a>',
     '<a href="/update" aria-current="page">About</a>', 1),
    ("update.html", "<title>Mini Split Buddy update</title>", "<title>Mini Split Buddy about</title>", 1),
    ("update.html", "<h1>Update</h1>", "<h1>About</h1>", 1),
    ("app.js", "Settings, update and restart work. ", "Settings and restart work. ", 1),
    ("common.js", "Settings, update and restart work,", "Settings and restart work,", 1),
    ("app.js", 'else lines.push("No unit has been found yet."+(dev.detect?" Protocol detection: "+dev.detect+".":""));',
     'else lines.push("The link to the air conditioner is off in this build.");', 1),
    ("app.js", 'else text="No unit found yet";', 'else text="Unit link off";', 1),
    ("app.js", '["Protocol detection",st&&c.detect==="detected "+st.protocol?null:c.detect],',
     '["Protocol detection",null],', 1),
]

# Appended to app.css. The elements stay in the pages, so the scripts that look them up still find them.
HIDE = """
[data-page="update"] main>section.card:not(.about){display:none}
[data-page="update"] .about{grid-column:1/-1}
#detect{display:none!important}
#form .item:has(#f-ota_pass){display:none}
.rows .item:has(+.item #f-ota_pass){border-bottom:0}
"""


def read(path):
    with open(path, encoding="utf-8", newline="") as source:
        return source.read()


def write(path, text):
    with open(path, "w", encoding="utf-8", newline="") as out:
        out.write(text)


def adapt(web_dir, out_dir):
    """out_dir becomes web_dir with CHANGES made and HIDE appended. ValueError if a text is not there as named."""
    shutil.rmtree(out_dir, ignore_errors=True)
    shutil.copytree(web_dir, out_dir, ignore=shutil.ignore_patterns(".*"))
    for name, old, new, count in CHANGES:
        path = os.path.join(out_dir, name)
        text = read(path)
        if text.count(old) != count:
            raise ValueError("web/%s: %r is there %d times, not %d" % (name, old, text.count(old), count))
        write(path, text.replace(old, new))
    css = os.path.join(out_dir, "app.css")
    write(css, read(css) + HIDE)


def packer(project_dir):
    """tools/web_embed.py as a module; it builds nothing when it is imported."""
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location("web_embed", os.path.join(project_dir, "tools", "web_embed.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def pack_to(project_dir, build_dir):
    """Writes build_dir/web_assets/web_assets.h; returns that directory and the gzipped size."""
    embed = packer(project_dir)
    web = os.path.join(build_dir, "web_ui")
    adapt(os.path.join(project_dir, "web"), web)
    text, total = embed.generate(web)
    if total > embed.BUDGET:
        raise ValueError("web pages: %d bytes gzipped, at most %d" % (total, embed.BUDGET))
    out_dir = os.path.join(build_dir, "web_assets")
    embed.write_if_changed(os.path.join(out_dir, "web_assets.h"), text)
    return out_dir, total


if "Import" in globals():  # run by PlatformIO; test/native/check_web_ambz2.py imports it
    Import("env")  # noqa: F821  (provided by PlatformIO)
    try:
        out_dir, total = pack_to(env.subst("$PROJECT_DIR"), env.subst("$BUILD_DIR"))  # noqa: F821
    except ValueError as error:
        sys.stderr.write("%s\n" % error)
        env.Exit(1)  # noqa: F821
    print("web pages of this board: %d bytes gzipped" % total)
    env.Append(CPPPATH=[out_dir])  # noqa: F821
