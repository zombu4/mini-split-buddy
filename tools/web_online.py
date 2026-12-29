# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# The update page of the signed builds (MSB_ONLINE_UPDATE): changes a copy of web/ before it is packed. The online
# update gets a card of its own, and the texts and the manual upload speak of signed files. web/ and the pages of the
# other builds are not touched. Each change names the text it replaces and how often that text is there; any other
# count fails the build. Used by tools/web_embed.py (4 MB build) and src/hal/ambz2/web_ui.py (after its own changes).
import os

CARD = """  <section class="card">
    <h2>Online update</h2>
    <p class="lead2" id="onstate">&nbsp;</p>
    <div class="bar" id="onbar" hidden><span id="onfill"></span></div>
    <p class="msg ok" id="onmsg" role="status" hidden></p>
    <div class="acts"><button type="button" class="btn" id="oncheck">Check for updates</button> <button type="button" class="btn" id="oninstall" hidden>Install</button></div>
    <p><label><input type="checkbox" id="ondaily"> Check once a day (never installs)</label></p>
    <p><label><input type="checkbox" id="onpre"> Offer pre-releases</label></p>
    <p class="help" id="onstay" hidden>This pre-release stays until a newer full release.</p>
    <p class="help">Install needs a web login and a newer release.@EXTRA@</p>
    <p class="help" id="sigtext">&nbsp;</p>
    <p><button type="button" class="btn" id="sigbtn" hidden></button></p>
  </section>
"""

JS = """(function(){
"use strict";
var $=MSB.$,timer=null,version="",signing="";
function sig(s){
  if(!s)return;
  var step=s.off_step,min=Math.ceil(s.seconds_left/60),off=!s.required;
  MSB.unsigned=off;$("sigoff").hidden=!off;
  $("sigtext").textContent=step==="power_cycle"?"Now pull the plug and put it back within "+min+" min."
    :step==="confirm"?"Power cycled. Confirm within "+min+" min."
    :off?"Unsigned and older uploads are installed."
    :"Only signed firmware is installed. Switching that off takes a web login and the plug.";
  signing=off?"on":step==="confirm"?"confirm":"off";
  $("sigbtn").textContent=off?"Require signed firmware":step==="confirm"?"Confirm: checking off":"Switch signature checking off";
  $("sigbtn").hidden=step==="power_cycle";
  if(step)later();
}
function ago(s){return s<90?s+" s":s<5400?Math.round(s/60)+" min":Math.round(s/3600)+" h"}
function show(i){
  sig(i.signature);
  var o=i.online;if(!o)return;
  var busy=o.state==="checking"||o.state==="downloading";
  var t="Running version "+i.firmware+".";
  if(o.latest)t+=" GitHub reports "+o.latest+(o.prerelease?" (pre-release)":"")+"; the file is verified when you install it. Checked "+ago(o.checked_s_ago)+" ago.";
  $("onstate").textContent=t;
  version=o.latest||"";
  $("oninstall").hidden=!(o.installable&&!busy&&o.state!=="restarting");
  $("oninstall").textContent="Install "+version;
  $("oncheck").disabled=busy||o.state==="restarting";
  $("onbar").hidden=o.progress===null;$("onfill").style.width=(o.progress||0)+"%";
  var m=o.note||"";
  if(o.state==="checking")m="Checking";
  if(o.state==="downloading")m="Downloading: "+o.progress+" %. Keep the dongle powered.";
  if(o.state==="restarting")m="Installed. The dongle restarts now; this page reloads in 30 seconds.";
  if(o.state==="error")m=o.install_failed?"Not installed: "+o.error+". The running firmware stays.":o.error;
  MSB.say($("onmsg"),m,o.state!=="error");
  $("ondaily").checked=o.daily;$("onpre").checked=o.offer_pre;
  $("onstay").hidden=!(/-rc[0-9]+$/.test(i.firmware)&&!o.offer_pre);
  if(o.state==="restarting"){setTimeout(function(){location.href="/"},30000);return}
  if(busy)later();
}
function later(){clearTimeout(timer);timer=setTimeout(load,2000)}
function load(){MSB.get("/api/v1/info").then(show).catch(later)}
function ask(path){
  MSB.post(path).then(load).catch(function(e){MSB.say($("onmsg"),e.message,false)});
}
$("sigbtn").onclick=function(){ask("/update/signing/"+signing)};
$("oncheck").onclick=function(){ask("/update/check")};
$("oninstall").onclick=function(){$("oninstall").hidden=true;ask("/update/online?version="+encodeURIComponent(version))};
$("ondaily").onchange=function(){ask("/update/options?daily="+(this.checked?1:0))};
$("onpre").onchange=function(){ask("/update/options?prerelease="+(this.checked?1:0))};
load();
})();
"""

# On every page of a signed build, asked again every 30 s so that a page left open shows it too: a request to switch
# the signature check off that is still pending (signing.h), so that one the owner did not make is seen before the next
# power cycle (a restart drops it), and the check being off (the Update page has its own line for that, #sigoff).
PENDING = ('(function(){var e;function f(){MSB.get("/api/v1/info").then(function(i){var s=i.signature||{},'
           't=s.off_step?"Signature checking is being switched off. A restart stops that.":'
           's.required===false&&!MSB.$("sigoff")?"Signature checking is off":"";'
           'if(e)e.remove();e=t&&MSB.el("p","msg",t);if(e)document.body.prepend(e)}).catch(function(){})}'
           'f();setInterval(f,30000)})();\n')

ABOUT = '  <section class="card about">'
HEAD = '<div class="head"><h1>Update</h1></div>'
OFF = '\n  <p class="msg" id="sigoff" hidden>Signature checking is off</p>'

# With the check off, Install looks at the chosen file first and asks before one that is not Mini Split Buddy firmware.
# The dongle does not depend on the answer: it is a warning to the person at the page.
ASK = ('confirm("This file is not Mini Split Buddy firmware. It will not roll back by itself; if it fails, only the '
       'serial cable recovers the dongle. Install it?")')

# 4 MB: a gzip file is unpacked to look into it, and one that does not unpack (cut, or a wrong CRC32 or length) is not
# sent. A signed release file holds its statement's magic (relsig.h). The words searched for are part of the copyright
# text of every build.
KNOWN_4M = ('function known(go){if(MSB.unsigned===false){go();return}'
            'function ask(s){if(s.indexOf("Mini Split Buddy - ")>=0||' + ASK + ')go()}'
            'file.text().then(function(s){if(s.indexOf("MSBREL1")>=0)go();else if(s.charCodeAt(0)!==31)ask(s);'
            'else if(typeof DecompressionStream==="undefined")ask("");'
            'else new Response(file.stream().pipeThrough(new DecompressionStream("gzip"))).text()'
            '.then(ask,function(){say("This gzip file is damaged.",true)})})}\n')

# RTL8720CF: the guard's mark (slot_image.h), looked for in the data of the UF2 blocks put together, as the dongle does.
KNOWN_RTL = ('function known(go){if(MSB.unsigned===false){go();return}file.arrayBuffer().then(function(b){'
             'var d=new DataView(b),s="",i=0;for(;i+512<=b.byteLength;i+=512)s+=String.fromCharCode.apply(null,'
             'new Uint8Array(b,i+32,Math.min(d.getUint32(i+16,true),476)));'
             'if(/MSB-AMBZ2-GUARD:\\d/.test(s)||' + ASK + ')go()})}\n')

# board -> (file, text, replacement, occurrences). "4m" starts from web/, "rtl" from web_ui.py's copy of it.
CHANGES = {
    "4m": [
        ("update.html", "Choose the file <b>firmware.bin.gz</b> from the release.",
         "Choose the file <b>minisplit-buddy-4m.bin.gz</b> from the release.", 1),
        ("update.html", "Also possible: ArduinoOTA on port 8266 with espota.py -f firmware.bin.gz. PlatformIO's upload "
         "sends the raw firmware.bin, which does not fit beside version 2.0.0; use it for flashing over serial only.",
         "Also possible: ArduinoOTA on port 8266 with espota.py and the same signed file. PlatformIO's upload over the "
         "network sends an unsigned file, which is refused; use it for flashing over serial only.", 1),
        ("update.js", '  if(!gz&&!/\\.bin$/i.test(f.name)){say("This is not a firmware file. Choose firmware.bin.gz.",true);return}\n',
         '  if(!gz&&!(MSB.unsigned&&/\\.bin$/i.test(f.name))){say("This is not a release file. Choose minisplit-buddy-4m.bin.gz.",true);return}\n', 1),
        ("update.js", 'x.open("POST","/update");', 'x.open("POST",target());', 1),
        ("update.js", 'say("Installed. The dongle restarts now; this page reloads in 20 seconds.")',
         'say("Installed"+(j.detail?" ("+j.detail+")":"")+". The dongle restarts now; this page reloads in 20 seconds.")', 1),
        ("update.js", '$("install").onclick=install;', '$("install").onclick=function(){known(install)};', 1),
        ("update.js", "function install(){", KNOWN_4M + "function target(){return /[?&]testbuild=1/.test(location.search)"
         '?"/update?testbuild=1":"/update"}\nfunction install(){', 1),
    ],
    "rtl": [
        ("update.js", 'x.open("POST",check?"/update?check=1":"/update");', 'x.open("POST",target(check));', 1),
        ("update.js", 'say("Installed. The dongle restarts now; this page reloads in 20 seconds.")',
         'say("Installed"+(j.detail?" ("+j.detail+")":"")+". The dongle restarts now; this page reloads in 20 seconds.")', 1),
        ("update.js", '$("install").onclick=function(){install(false)};',
         '$("install").onclick=function(){known(function(){install(false)})};', 1),
        ("update.js", "function install(check){", KNOWN_RTL + "function target(check){var q=[];if(check)q.push(\"check=1\");"
         'if(/[?&]testbuild=1/.test(location.search))q.push("testbuild=1");return "/update"+(q.length?"?"+q.join("&"):"")}'
         "\nfunction install(check){", 1),
    ],
}

# What the card adds on one board.
EXTRA = {"4m": "", "rtl": " A stopped download keeps the running version but loses the other slot's. "
              "An older build does not roll back by itself."}


def _read(path):
    with open(path, encoding="utf-8", newline="") as source:
        return source.read().replace("\r\n", "\n")


def _write(path, text):
    with open(path, "w", encoding="utf-8", newline="") as out:
        out.write(text)


def adapt(web_dir, board):
    """Changes the pages in web_dir, a copy of web/. ValueError if a text is not there as named."""
    changes = CHANGES[board] + [("update.html", ABOUT, CARD.replace("@EXTRA@", EXTRA[board]) + ABOUT, 1),
                                ("update.html", HEAD, HEAD + OFF, 1)]
    for name, old, new, count in changes:
        path = os.path.join(web_dir, name)
        text = _read(path)
        if text.count(old) != count:
            raise ValueError("web/%s: %r is there %d times, not %d" % (name, old, text.count(old), count))
        _write(path, text.replace(old, new))
    for name, more in (("update.js", JS), ("common.js", PENDING)):
        script = os.path.join(web_dir, name)
        _write(script, _read(script) + more)
