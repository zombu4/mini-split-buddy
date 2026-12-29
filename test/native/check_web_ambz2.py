# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Checks of the AmebaZ2 build's pages (src/hal/ambz2/web_ui.py): web/ is left as it is, the packed pages fit the budget,
# the update page takes the .uf2 file, offers the check, shows the slots and asks for a web login, the over-the-air
# password is hidden, the scripts still parse and the update page's script behaves on a stub page (needs node), and a
# text that is gone from web/ fails the build.
# Use: check_web_ambz2.py <work directory>
import gzip
import hashlib
import json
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
expect(total <= web_ui.BUDGET, "within the budget")

with open(os.path.join(out_dir, "web_assets.h")) as source:
    header = source.read()
pages = {}
for symbol, body in re.findall(r"static const uint8_t WEB_(\w+)\[\] PROGMEM = \{\n(.*?)\};", header, re.S):
    pages[symbol] = gzip.decompress(bytes(int(x, 16) for x in body.replace("\n", "").split(",") if x)).decode()
expect(len(pages) == len(os.listdir(web)), "every file is packed")

page, script = pages["update_html"], pages["update_js"]
expect('accept=".uf2"' in page and "firmware.bin.gz" not in page, "the update page takes the .uf2 file")
expect("Online update" in page and "slot is lost" not in script and "loses the other slot" in page,
       "the online update card with its note on the other slot")
expect('id="check"' in page and 'id="state"' in page and 'id="install"' in page, "check button and slot state")
expect("Set a web login" in page, "the login note")
expect('class="card about"' in page and 'id="lib"' in page, "the library notice stays")
expect('q.push("check=1")' in script and "Set a web login first" in script and "showState(i.update)" in script,
       "the script checks, asks for a login and shows the state")
expect("#form .item:has(#f-ota_pass){display:none}" in pages["app_css"], "the OTA password is hidden")
expect("#detect" not in pages["app_css"] and '<a href="/update">Update</a>' in pages["index_html"],
       "detection and the Update tab are as on ESP8266")

js = os.path.join(work, "js")
os.makedirs(js)
for symbol, text in pages.items():
    if symbol.endswith("_js"):
        path = os.path.join(js, symbol[:-3] + ".js")
        with open(path, "w") as out:
            out.write(text)
        expect(subprocess.run(["node", "--check", path]).returncode == 0, symbol + " parses")

# The update page's script on a stub page.
STUB = """
"use strict";
var els={},urls=[],answer={};
function element(id){return els[id]||(els[id]={id:id,textContent:"",hidden:false,disabled:false,style:{},children:[],files:[],
  classList:{add:function(){},remove:function(){}},addEventListener:function(){},appendChild:function(c){this.children.push(c)}})}
global.document={createElement:function(){return element("new"+Object.keys(els).length)}};
global.location={};global.setTimeout=function(){};
global.FormData=function(){this.append=function(){}};
global.XMLHttpRequest=function(){var x=this;x.upload={};x.open=function(m,u){urls.push(u)};
  x.send=function(){x.status=200;x.responseText=JSON.stringify(answer);x.onload()}};
var info=JSON.parse(process.argv[2]);
global.MSB={$:element,say:function(m,text){m.textContent=text||""},
  get:function(){return {then:function(f){f(info);return {catch:function(){}}}}}};
require(process.argv[3]);
function check(ok,what){if(!ok){console.log("FAIL: "+what);process.exitCode=1}}
var values=element("state").children.map(function(c){return c.textContent}).join("|");
if(!info.update.login_set){
  check(element("drop").hidden&&element("install").hidden&&element("check").hidden,"no file field without a login");
  check(element("msg").textContent.indexOf("Set a web login first")===0,"asks for the login")
}else{
  check(values.indexOf("on trial")>=0&&values.indexOf("2.3.0")>=0&&values.indexOf("2.2.9")>=0,"slots and trial: "+values);
  check(values.indexOf("9 min")>=0&&values.indexOf("12 min")>=0,"time left: "+values);
  element("file").files=[{name:"firmware.bin.gz",size:5}];element("file").onchange.call(element("file"));
  check(element("install").disabled&&element("msg").textContent.indexOf(".uf2")>=0,"only .uf2");
  element("file").files=[{name:"a.uf2",size:1400000}];element("file").onchange.call(element("file"));
  check(!element("install").disabled&&!element("check").disabled,"a .uf2 larger than the slot is offered");
  answer={ok:true,detail:"the file checks out; nothing was written"};element("check").onclick();
  check(urls[0]==="/update?check=1"&&element("msg").textContent.indexOf("Checked:")===0,"check only: "+element("msg").textContent);
  answer={ok:true};element("install").onclick();
  check(urls[1]==="/update"&&element("msg").textContent.indexOf("Installed")===0,"install");
}
"""
stub = os.path.join(work, "stub.js")
with open(stub, "w") as out:
    out.write(STUB)
for login in (True, False):
    info = {"update_free": 917504, "signature": {"required": True, "off_step": None, "seconds_left": None}, "update": {
        "slot": 1, "version": "2.3.0", "other_version": "2.2.9", "trial": True, "confirmed": False, "keep_in_s": 500,
        "restart_in_s": 700, "self_test_failed": False, "rolled_back": False, "login_set": login}}
    expect(subprocess.run(["node", stub, json.dumps(info), os.path.join(js, "update.js")]).returncode == 0,
           "the update page's script, login set: %s" % login)

# With signature checking off, Install asks before a file that is not Mini Split Buddy firmware, on both signed boards.
WARN = """
"use strict";
var els={},urls=[],asked=[],yes=false,real=setTimeout,zlib=require("zlib");
function element(id){return els[id]||(els[id]={id:id,textContent:"",hidden:false,disabled:false,style:{},children:[],files:[],
  classList:{add:function(){},remove:function(){}},addEventListener:function(){},appendChild:function(c){this.children.push(c)}})}
global.document={createElement:function(){return element("new"+Object.keys(els).length)}};
global.location={search:""};global.setTimeout=function(){};global.clearTimeout=function(){};
global.confirm=function(t){asked.push(t);return yes};
global.FormData=function(){this.append=function(){}};
global.XMLHttpRequest=function(){var x=this;x.upload={};x.open=function(m,u){urls.push(u)};
  x.send=function(){x.status=200;x.responseText='{"ok":true}';x.onload()}};
var board=process.argv[2],required=process.argv[3]==="on";
var info={signature:{required:required,off_step:null,seconds_left:null}};
global.MSB={$:element,say:function(m,text){m.textContent=text||""},
  get:function(){return {then:function(f){f(info);return {catch:function(){}}}}}};
require(process.argv[4]);
function check(ok,what){if(!ok){console.log("FAIL: "+board+", checking "+process.argv[3]+": "+what);process.exitCode=1}}
// A UF2 of 256 data bytes per block.
function uf2(data){var out=Buffer.alloc(Math.ceil(data.length/256)*512);
  for(var i=0;i*256<data.length;i++){var part=data.subarray(i*256,i*256+256);out.writeUInt32LE(part.length,i*512+16);part.copy(out,i*512+32)}
  return out}
function image(text,at){var b=Buffer.alloc(3000,0xE9);b.write(text,at);return b}
var MINE="Mini Split Buddy - Copyright";
var files=board==="rtl"?[
  ["own.uf2",uf2(image("MSB-AMBZ2-GUARD:2.4.0",250)),true],  // the mark lies across two blocks
  ["foreign.uf2",uf2(image("another project",250)),false],
  ["unversioned.uf2",uf2(image("MSB-AMBZ2-GUARD:x",250)),false]]:[
  ["own.bin",image(MINE,900),true],["foreign.bin",image("another project",900),false],
  ["own.bin.gz",zlib.gzipSync(image(MINE,900)),true],["foreign.bin.gz",zlib.gzipSync(image("another project",900)),false],
  ["signed.bin.gz",Buffer.concat([zlib.gzipSync(image("x",0)),Buffer.from("MSBREL1\\0 and the rest")]),true],
  ["renamed.gz",image("another project",900),false]];
var broken={};
if(board==="4m"){
  var whole=zlib.gzipSync(image("another project",900)),crc=Buffer.from(whole),isize=Buffer.from(whole);
  crc[crc.length-8]^=1;isize.writeUInt32LE(16,isize.length-4);
  broken={"crc.bin.gz":crc,"isize.bin.gz":isize,"cut.bin.gz":whole.subarray(0,whole.length>>1),
    "header.bin.gz":Buffer.concat([Buffer.from([31,0]),whole.subarray(2)])};
}
// Until the click has led somewhere (an upload, a question or the damaged file's message), however long unpacking
// takes on a busy machine, and a moment more for anything behind it.
function wait(){return new Promise(function(done){var n=0;(function look(){
  if(urls.length||asked.length||/damaged/.test(element("msg").textContent)||++n>500)real(done,50);else real(look,10)})()})}
(async function(){
  for(var f of files){
    var name=f[0],mine=f[2];
    for(yes of [false,true]){
      var file=new Blob([f[1]]);file.name=name;
      element("file").files=[file];element("file").onchange.call(element("file"));
      if(required&&board==="4m"&&!/\.gz$/.test(name)){check(element("install").disabled,name+" is not offered");break}
      urls.length=0;asked.length=0;element("install").onclick();await wait();
      var warned=!required&&!mine;
      check(asked.length===(warned?1:0),name+": asked "+asked.length+" times");
      if(warned)check(/not Mini Split Buddy firmware/.test(asked[0])&&/will not roll back by itself/.test(asked[0])&&/only the serial cable/.test(asked[0]),name+": the warning");
      check(urls.length===(warned&&!yes?0:1),name+", answer "+yes+": "+urls.length+" uploads");
    }
  }
  // A gzip file that does not unpack is not sent, and is not offered as another project's firmware.
  for(var name in broken){
    var file=new Blob([broken[name]]);file.name=name;
    element("file").files=[file];element("file").onchange.call(element("file"));
    urls.length=0;asked.length=0;element("msg").textContent="";yes=true;element("install").onclick();await wait();
    if(required)check(urls.length===1&&!asked.length,name+": the dongle judges it");
    else check(!urls.length&&!asked.length&&/damaged/.test(element("msg").textContent),
      name+": "+urls.length+" uploads, "+asked.length+" questions, "+element("msg").textContent);
  }
})();
"""
warn = os.path.join(work, "warn.js")
with open(warn, "w") as out:
    out.write(WARN)
sys.path.insert(0, os.path.join(root, "tools"))
import web_online
four = os.path.join(work, "four")
shutil.copytree(web, four)
web_online.adapt(four, "4m")
for board, script_path in (("rtl", os.path.join(js, "update.js")), ("4m", os.path.join(four, "update.js"))):
    for checking in ("off", "on"):
        expect(subprocess.run(["node", warn, board, checking, script_path]).returncode == 0,
               "the warning before a foreign file: %s, checking %s" % (board, checking))

changed = os.path.join(work, "changed")
shutil.copytree(web, changed)
with open(os.path.join(changed, "update.js"), "a") as out:
    out.write('x.open("POST","/update");\n')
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
