# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# PlatformIO pre-build script of the AmebaZ2 environment, in place of tools/web_embed.py: packs the pages of web/ with
# that script's own functions, after changing a copy where this board differs: the update page takes the .uf2 file, can
# check it without installing it, shows the two image slots and the state of a trial and asks for a web login first; the
# over-the-air password is hidden (there is no ArduinoOTA here). web/ itself and the other environments are not touched.
# Each change names the text it replaces and how often that text is there; any other count fails the build.
import importlib.util
import os
import shutil
import sys

# The state of the slots and of a trial under the upload, from the "update" member of /api/v1/info.
STATE_JS = """function showState(u){
  if(!u)return;
  var rows=[["Running slot",u.slot+", version "+u.version],
    ["Other slot",u.other_version?"version "+u.other_version:"no guarded image"],
    ["State",u.trial?"on trial: settings are locked":u.confirmed?"kept":"not kept yet"]];
  if(u.keep_in_s!==null)rows.push(["Kept in",Math.ceil(u.keep_in_s/60)+" min, if healthy and in use"]);
  if(u.restart_in_s!==null)rows.push(["Restarts in",Math.ceil(u.restart_in_s/60)+" min, unless it is kept before"]);
  if(u.self_test_failed)rows.push(["Self test","failed; retried each minute"]);
  if(u.rolled_back)rows.push(["Rolled back","the last update was taken back"]);
  var dl=$("state");dl.textContent="";
  rows.forEach(function(r){var t=document.createElement("dt"),v=document.createElement("dd");t.textContent=r[0];v.textContent=r[1];dl.appendChild(t);dl.appendChild(v)});
  if(!u.login_set){$("drop").hidden=true;$("install").hidden=true;$("check").hidden=true;say("Set a web login first (Settings): without one the dongle takes no update.",true)}
}
"""

# (file, text, replacement, occurrences)
CHANGES = [
    ("update.html", 'Choose the file <b>firmware.bin.gz</b> from the release.',
     'Choose the <b>.uf2</b> file of the release.', 1),
    ("update.html", 'accept=".gz,.bin"', 'accept=".uf2"', 1),
    ("update.html", '<button type="button" class="btn" id="install" disabled>Install</button>',
     '<button type="button" class="btn" id="install" disabled>Install</button> '
     '<button type="button" class="btn" id="check" disabled>Check only</button>', 1),
    ("update.html", '<p class="help">Also possible: ArduinoOTA on port 8266 with espota.py -f firmware.bin.gz. '
     "PlatformIO's upload sends the raw firmware.bin, which does not fit beside version 2.0.0; use it for flashing "
     "over serial only.</p>",
     '<p class="help">Set a web login after installing and after a factory reset: until then anyone on your network '
     'can set one. A new version is kept after 10 healthy minutes in which the web page was used; else the previous '
     'one returns.</p>\n    <dl class="kv" id="state"></dl>', 1),
    ("update.js", 'function pick(f){\n  file=null;$("install").disabled=true;say("");',
     STATE_JS + 'function pick(f){\n  file=null;$("install").disabled=true;$("check").disabled=true;say("");', 1),
    ("update.js", '  var gz=/\\.gz$/i.test(f.name),free=info&&info.update_free;\n', '', 1),
    ("update.js", '  if(!gz&&!/\\.bin$/i.test(f.name)){say("This is not a firmware file. Choose firmware.bin.gz.",true);return}\n'
     '  if(free&&f.size>free){say("The file is "+kb(f.size)+" and the dongle has room for "+kb(free)+". Use '
     'firmware.bin.gz, not firmware.bin.",true);return}\n  file=f;$("install").disabled=false;',
     '  if(!/\\.uf2$/i.test(f.name)){say("This is not a firmware file. Choose the .uf2 file.",true);return}\n'
     '  file=f;$("install").disabled=false;$("check").disabled=false;', 1),
    ("update.js", 'function install(){\n  if(!file)return;$("install").disabled=true;',
     'function install(check){\n  if(!file)return;$("install").disabled=true;$("check").disabled=true;', 1),
    ("update.js", 'x.open("POST","/update");', 'x.open("POST",check?"/update?check=1":"/update");', 1),
    ("update.js", 'if(x.status===200&&j.ok){',
     'if(x.status===200&&j.ok&&check){say("Checked: "+(j.detail||"the file is good")+".");$("install").disabled=false;'
     '$("check").disabled=false}\n    else if(x.status===200&&j.ok){', 1),
    ("update.js", '+". The running firmware stays.",true);$("install").disabled=false}};',
     '+". The running firmware stays.",true);$("install").disabled=false;$("check").disabled=false}};', 1),
    ("update.js", 'say("The upload broke off. The running firmware stays. Try again.",true);$("install").disabled=false};',
     'say("The upload broke off. The running firmware stays. Try again.",true);$("install").disabled=false;'
     '$("check").disabled=false};', 1),
    ("update.js", '$("install").onclick=install;',
     '$("install").onclick=function(){install(false)};\n$("check").onclick=function(){install(true)};', 1),
    ("update.js", '$("space").textContent=i.update_free?"Room for "+kb(i.update_free)+".":"";',
     '$("space").textContent=i.update_free?"Room for an image of "+kb(i.update_free)+".":"";\n  showState(i.update);', 1),
]

# This board's own limit for the packed pages, in place of web_embed.BUDGET: its image slot is 896 KB, while that
# budget is sized for the ESP8266.
BUDGET = 36 * 1024

# Appended to app.css.
HIDE = """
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
    sys.path.insert(0, os.path.join(project_dir, "tools"))
    import web_online
    web_online.adapt(web, "rtl")
    text, total = embed.generate(web, False)  # no MSB_TELEMETRY in this build
    if total > BUDGET:
        raise ValueError("web pages: %d bytes gzipped, at most %d" % (total, BUDGET))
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
