// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The control page: it reads the state, the capabilities and the device details as JSON, draws them, and sends
// commands to /api/v1/command. The state also arrives over the event stream /api/v1/events.
(function(){
"use strict";
var $=MSB.$,get=MSB.get,post=MSB.post;
var NAMES={off:"Off",auto:"Auto",cool:"Cool",dry:"Dry",heat:"Heat",fan_only:"Fan",
  low:"Low",medium:"Medium",high:"High",turbo:"Turbo",quiet:"Quiet",
  vertical:"Up-down",horizontal:"Left-right",both:"Both"};
var DOING={cool:"Cooling to",heat:"Heating to",dry:"Drying at",auto:"Keeping",fan_only:"Fan only, set to",off:"Off, set to"};
var EXTRA={turbo:"Turbo",mute:"Quiet fan",sleep:"Sleep",health:"Ionizer",clean:"Self clean",display:"Unit display",
  mildew:"Anti-fungus",power_limit:"Power limit",power_limit_value:"Power limit level",vertical_louver:"Vertical louver",
  eco:"Eco",fahrenheit:"Show °F on the unit",freeze_protection:"Freeze protection",beeper:"Beep on command",
  self_clean:"Self clean",sterilize_clean:"Sterilize clean",horizontal_louver:"Horizontal louver"};
// The refusals the dongle gives that have a plainer wording; any other is shown as it comes.
var WHY={"not allowed while off":"The unit is off. Turn it on to change this.",
  "no status from the unit":"The unit is not answering.",
  "TCP bridge connected":"A TCP bridge client is connected, so the dongle does not send to the unit.",
  "safe mode":"The dongle is in safe mode and does not talk to the unit.",
  "protocol detection running":"The dongle is still looking for the unit.",
  "no protocol active":"No unit has been found yet."};
// What detection does (src/protodetect.h).
var DETECT="Detect protocol: the dongle first listens for about 40 seconds without sending anything. If it hears no unit, "+
  "it sends the read-only status query of Midea, Haier and TCL, up to three times each. No setting is sent to the unit, "+
  "and the controls are not available while it searches.";
var caps=null,st=null,info=null,dev=null,want={},taken={},timer=0,given=0,unreachable=false,capsKey="",streaming=false,
  es=null,loading=null;

// The API's words ("upper middle", "stop") in sentence case for the page; the values sent back stay as they are.
function sentence(s){s=String(s).replace(/_/g," ");return s.charAt(0).toUpperCase()+s.slice(1)}
function name(k){return NAMES[k]||sentence(k)}
function txt(el,s){el.textContent=s}
function why(s){return WHY[s]||s}

/* ---------- what may be operated ---------- */
function safeMode(){return !!(dev&&dev.boot_mode&&dev.boot_mode!=="normal")}
function ready(){return !!(st&&st.protocol&&st.link&&st.valid&&!(dev&&dev.engine_paused)&&!unreachable)}
// No unit controls at all: safe mode, or the dongle has no protocol module running.
function alone(){return safeMode()||!!(st&&!st.protocol)}

/* ---------- readout and scale ---------- */
// The unit's own display unit decides how temperatures are shown; the API carries degrees Celsius.
function F(){
  var x=st&&st.extras;
  if(x&&x.fahrenheit!=null)return !!x.fahrenheit;
  return !!(dev&&dev.fahrenheit);
}
function toF(c){return c*9/5+32}
function unit(){return F()?"°F":"°C"}
function show(c){if(c==null)return "--";if(F())return String(Math.round(toF(c)));return (c%1?c.toFixed(1):String(c))}
function lims(){var t=caps&&caps.target;if(!t)return [16,32];var m=st&&t.modes&&t.modes[st.mode];return m||[t.min,t.max]}
// The limits in the unit shown: the ends the number box takes.
function limsShown(){var l=lims();return F()?[Math.round(toF(l[0])),Math.round(toF(l[1]))]:l}
function pct(c){var l=lims();return Math.max(0,Math.min(100,(c-l[0])/(l[1]-l[0])*100))}
function drawTicks(){
  var box=$("ticks"),l=lims(),f=F(),toC=function(u){return f?(u-32)*5/9:u};box.textContent="";
  var lo=f?Math.ceil(toF(l[0])):Math.ceil(l[0]),hi=f?Math.floor(toF(l[1])):Math.floor(l[1]),every=f?4:2;
  for(var u=lo;u<=hi;u++){
    var i=document.createElement("i"),lab=u%every===0;if(lab)i.className="l";i.style.left=pct(toC(u))+"%";box.appendChild(i);
    if(lab){var b=document.createElement("b");b.textContent=String(u);b.style.left=pct(toC(u))+"%";box.appendChild(b)}
  }
}
function curT(){return want.target!=null?want.target:(st?st.target:null)}
// The box for typing the set point. It is not overwritten while somebody types in it.
function drawSpin(t){
  var n=$("spin"),l=limsShown();n.min=l[0];n.max=l[1];n.disabled=!ready()||!(caps&&caps.target);
  txt($("spinunit"),unit());
  if(document.activeElement!==n)n.value=t==null?"":show(t);
}
function drawReadout(){
  var h=$("hero"),on=!!(st&&st.mode&&st.mode!=="off"),t=curT();
  h.dataset.mode=st?st.mode||"off":"off";
  txt($("sp"),show(t));txt($("unit"),unit());
  var pend=!!(want.target!=null&&st&&want.target!==st.target);
  h.classList.toggle("pending",pend);$("sending").hidden=!pend;
  if(!st)txt($("state"),"Connecting to the dongle");
  else if(!st.link)txt($("state"),"The unit is not answering, last seen");
  else txt($("state"),DOING[st.mode]||"Set to");
  var r=st?st.room:null;txt($("room"),r==null?"--":show(r)+"°");
  $("outbox").hidden=!(caps&&caps.outdoor_temperature);txt($("outdoor"),st&&st.outdoor!=null?show(st.outdoor)+"°":"--");
  var p=$("power");p.setAttribute("aria-pressed",on?"true":"false");txt(p,on?"Turn off":"Turn on");
  var ok=ready(),l=lims();
  $("dn").disabled=!ok||t==null||t<=l[0];$("up").disabled=!ok||t==null||t>=l[1];p.disabled=!ok;
  drawSpin(t);
  var sc=$("scale");sc.setAttribute("aria-disabled",ok?"false":"true");
  $("mset").hidden=t==null;$("mroom").hidden=t==null||r==null;$("gap").hidden=t==null;
  if(t!=null){
    var a=pct(t),b=r!=null?pct(r):a;
    $("mset").style.left=a+"%";$("mroom").style.left=b+"%";
    $("gap").style.left=Math.min(a,b)+"%";$("gap").style.width=Math.abs(a-b)+"%";
    sc.setAttribute("aria-valuemin",l[0]);sc.setAttribute("aria-valuemax",l[1]);sc.setAttribute("aria-valuenow",t);
    sc.setAttribute("aria-valuetext",show(t)+" "+unit());
  }
}
// A change is sent 0.8 s after the last input, so several taps make one command.
function setTarget(n){
  if(!caps||!caps.target||!ready())return;
  var l=lims(),stp=caps.target.step;n=Math.min(l[1],Math.max(l[0],Math.round(n/stp)*stp));
  say("");want.target=n;drawReadout();
  clearTimeout(timer);clearTimeout(given);
  timer=setTimeout(function(){
    command({target:n});
    given=setTimeout(function(){
      if(want.target===n&&st&&st.target!==n){delete want.target;drawReadout();say("The unit did not take "+show(n)+"°.")}
    },10000);
  },800);
}
// A typed set point: kept within the limits and on the unit's steps; the box then shows the value that is sent, and a
// note says so when that is not what was typed.
function typed(){
  var n=$("spin"),v=parseFloat(n.value),l=limsShown(),u=" "+unit();
  if(!caps||!caps.target||!ready())return;
  if(isNaN(v)){say("Enter a temperature from "+l[0]+" to "+l[1]+u+".");n.value=curT()==null?"":show(curT());return}
  setTarget(F()?(v-32)*5/9:v);
  var sent=show(want.target);n.value=sent;
  if(v<l[0]||v>l[1])say(v+u+" is outside "+l[0]+" to "+l[1]+u+". Set to "+sent+u+".",true);
  else if(Number(sent)!==v)say("The unit cannot take exactly "+v+u+". Set to "+sent+u+".",true);
}
function step(dir){
  var t=curT();if(!caps||!caps.target||t==null)return;
  var stp=caps.target.step,n=t+dir*stp;
  if(F()){
    // One degree Fahrenheit, as the nearest step of the protocol; where the step is coarser than that, one step.
    var f=(Math.round(toF(t))+dir-32)*5/9,near=Math.round(f/stp)*stp;
    if((near-t)*dir>0)n=near;
  }
  setTarget(n);
}
function scaleAt(x){var r=$("track").getBoundingClientRect(),l=lims();return l[0]+(l[1]-l[0])*Math.max(0,Math.min(1,(x-r.left)/r.width))}
// The message line inside the hero keeps its room when empty, so that nothing below moves.
function say(s,ok){var m=$("msg");m.className=ok?"msg ok heromsg":"msg heromsg";txt(m,s||"")}

/* ---------- banner ---------- */
function drawBanner(){
  var lines=[],bad=false;
  if(unreachable){lines.push("The dongle is not answering. Showing the last values.");bad=true}
  if(safeMode()){
    lines.push("Safe mode ("+(dev.boot_mode==="safe_defaults"?"built-in default settings":"stored settings")+
      ", crash resets in a row: "+dev.crash_count+", last reset: "+dev.reset_reason+
      "). The link to the air conditioner, the TCP bridge and MQTT are off. Settings, update and restart work. "+
      (dev.boot_mode==="safe_defaults"?"Restart to try the stored settings again, or reset all settings.":
        "Restart to leave safe mode, or reset all settings."));
  }
  if(st&&!st.protocol&&!safeMode()&&dev){
    if(info&&info.detecting)lines.push("Looking for the unit. Detection running: "+(dev.detect||info.detect)+".");
    else lines.push("No unit has been found yet."+(dev.detect?" Protocol detection: "+dev.detect+".":""));
  }
  if(dev&&dev.engine_paused)lines.push("A TCP bridge client is connected. The dongle does not send to the unit until it disconnects.");
  if(dev&&dev.uart_error){lines.push("Wiring: "+dev.uart_error);bad=true}
  if(st&&st.error){lines.push("The unit reports error code "+st.error+".");bad=true}
  var b=$("banner");b.hidden=!lines.length;b.className=bad?"banner bad":"banner";txt(b,lines.join(" "));
}

/* ---------- segmented ---------- */
// A mode, fan or swing the unit never reports is given up after 10 s, with a word about it.
function choose(key,v){
  var o={};o[key]=v;want[key]=v;clearTimeout(taken[key]);
  command(o).then(function(){
    if(want[key]!==v)return;
    taken[key]=setTimeout(function(){
      if(want[key]===v&&st&&st[key]!==v){delete want[key];drawSegs();say("The unit did not take "+key+" "+name(v)+".")}
    },10000);
  });
  drawSegs();
}
function seg(id,list,cur,key){
  var box=$(id),values=(list||[]).filter(function(v){return !(key==="mode"&&v==="off")});
  // The buttons are made again only when the choices change, so that keyboard focus stays where it is.
  if(box.dataset.k!==values.join()){
    box.dataset.k=values.join();box.textContent="";
    values.forEach(function(v){
      var b=document.createElement("button");b.type="button";b.setAttribute("role","radio");b.dataset.v=v;txt(b,name(v));
      b.onclick=function(){choose(key,v)};
      box.appendChild(b);
    });
  }
  Array.prototype.forEach.call(box.children,function(b){
    var v=b.dataset.v;
    b.setAttribute("aria-checked",v===cur?"true":"false");
    b.classList.toggle("want",want[key]===v&&v!==cur);
    b.disabled=!ready();
  });
  box.closest(".op").hidden=!values.length;
}
function drawSegs(){
  var c=caps||{},s=st||{};
  seg("mode",c.modes,s.mode,"mode");seg("fan",c.fan_modes,s.fan,"fan");seg("swing",c.swing_modes,s.swing,"swing");
}

/* ---------- unit settings, from capabilities ---------- */
function label(e){return e.name||EXTRA[e.key]||e.key.replace(/_/g," ")}
function drawExtras(){
  var box=$("extras"),all=(caps&&caps.extras)||[];
  // "power" has the button above.
  var list=all.filter(function(e){return e.writable&&e.available!==false&&e.key!=="power"});
  // On / off readings, such as a cleaning cycle that runs, are shown as status rows.
  var flags=all.filter(function(e){return !e.writable&&e.type==="bool"&&e.available!==false});
  box.closest("section").hidden=!(list.length||flags.length)||alone();
  // The rows are made again only when the descriptions change, so that typing is not overwritten.
  var k=JSON.stringify(list);
  if(k!==capsKey){capsKey=k;box.textContent="";list.forEach(function(e){box.appendChild(build(e))})}
  list.forEach(function(e){
    var row=box.querySelector('[data-k="'+e.key+'"]'),v=st&&st.extras?st.extras[e.key]:null;
    var c=row.querySelector("input,select"),b=row.querySelector("button");
    c.disabled=!ready();if(b)b.disabled=!ready();
    if(document.activeElement===c)return;
    if(c.type==="checkbox")c.checked=!!v;
    else if(c.type==="number"){
      // A level outside the range (a unit reports 0 for a limit it never had) is no level: an empty box, as in Home Assistant.
      var none=v!=null&&((e.min!=null&&v<e.min)||(e.max!=null&&v>e.max));
      c.placeholder=none?"Not set":"";if(!c.dataset.edited)c.value=v==null||none?"":String(v);
    }
    else if(v!=null&&!c.dataset.edited)c.value=String(v);
  });
  kv($("flags"),flags.map(function(e){
    var v=st&&st.extras?st.extras[e.key]:null;return [label(e),v==null?"--":v?"On":"Off"];
  }));
}
function build(e){
  var row=document.createElement("div");row.className="item";row.dataset.k=e.key;
  var id="x-"+e.key,l=document.createElement("label");l.htmlFor=id;txt(l,label(e));
  row.appendChild(l);
  var kind=e.kind||(e.type==="bool"?"bool":"number"),err=document.createElement("p");err.className="err";err.hidden=true;
  function go(val){var o={};o[e.key]=val;command(o,err)}
  function help(s){var h=document.createElement("p");h.className="help";txt(h,s);row.appendChild(h)}
  if(kind==="bool"){
    var w=document.createElement("span");w.className="sw";
    var i=document.createElement("input");i.type="checkbox";i.id=id;i.setAttribute("role","switch");
    // The switch goes back to the reported value; it moves when the unit reports the new one.
    i.onchange=function(){go(i.checked);i.checked=!i.checked;i.blur()};
    w.appendChild(i);w.appendChild(document.createElement("span"));row.appendChild(w);
  }else if(kind==="choice"){
    var s=document.createElement("select");s.id=id;
    (e.options||[]).forEach(function(o,n){var op=document.createElement("option");op.value=o;txt(op,sentence(e.labels?e.labels[n]:o));s.appendChild(op)});
    s.onchange=function(){go(isNaN(+s.value)?s.value:+s.value);s.blur();drawExtras()};row.appendChild(s);
  }else{
    var d=document.createElement("span");d.className="num";
    var n=document.createElement("input");n.type="number";n.id=id;n.inputMode="numeric";
    if(e.min!=null)n.min=e.min;if(e.max!=null)n.max=e.max;n.step=e.step||1;
    n.oninput=function(){if(n.value==="")delete n.dataset.edited;else n.dataset.edited="1"};
    var b=document.createElement("button");b.type="button";b.className="btn";txt(b,"Set");
    b.onclick=function(){
      var x=+n.value;
      if(n.value===""||isNaN(x)||(e.min!=null&&x<e.min)||(e.max!=null&&x>e.max)){showErr(err,"Enter a whole number from "+e.min+" to "+e.max+".");return}
      delete n.dataset.edited;go(x)};
    d.appendChild(n);if(e.unit){var u=document.createElement("span");u.className="u";txt(u,e.unit);d.appendChild(u)}
    d.appendChild(b);row.appendChild(d);
    if(e.min!=null)help(e.min+" to "+e.max+(e.unit?" "+e.unit:""));
  }
  if(e.help)help(e.help);
  row.appendChild(err);return row;
}
function showErr(el,s){el.hidden=!s;txt(el,s||"")}

/* ---------- readings and device details ---------- */
function kv(box,pairs){
  box.textContent="";
  pairs.forEach(function(p){if(p[1]==null||p[1]==="")return;
    var t=document.createElement("dt"),d=document.createElement("dd");txt(t,p[0]);txt(d,p[1]);box.appendChild(t);box.appendChild(d)});
}
function up(s){var h=Math.floor(s/3600),m=Math.floor(s%3600/60);return h?h+" h "+m+" min":m+" min"}
function degrees(c){return c!=null?show(c)+"°":null}
function ago(s){return s!=null?s+" s ago":null}
// "wifi" of /api/state (netStatusText, src/netmgr.cpp:144-153) is "connected to <ssid>, <ip>, RSSI <n> dBm" or
// "station not connected", followed by ", AP <name> at <ip>" while the hotspot is on. Each fact gets one row. Without
// a connection the signal and the address mean nothing and are left out.
function wifiRows(c){
  var m=/^(?:connected to (.*), [0-9.]+, RSSI -?\d+ dBm|station not connected)(?:, AP (.*) at ([0-9.]+))?$/.exec(c.wifi||"");
  var up=!m||m[1]!=null;
  return [["Wi-Fi",m?(m[1]!=null?m[1]:"Not connected"):c.wifi],["Signal",up&&c.rssi!=null?c.rssi+" dBm":null],
    ["Address",up?c.ip:null],["Setup hotspot",m&&m[2]?m[2]+", address "+m[3]:null]];
}
// self_clean_schedule of CleanScheduler::json() in src/cleansched.cpp. Its "text" is one line for the state document; the page words the
// parts itself. clock: the dongle's local time, null until NTP has set it.
function selfClean(s,clock){
  if(!s)return null;
  var t=!s.supported?"Not supported by this unit":!s.enabled?"Off":s.next?"Next: "+s.next:
    !clock?"Not scheduled yet: the clock is not set":"No night found in the next two weeks";
  if(s.last)t+=". Last: "+s.last+", "+s.last_result;
  else if(s.supported&&s.enabled)t+=". No run recorded yet";
  if(/not stored in settings/.test(s.text))t+=". Not saved in the settings (no intact record or flash write failed)";
  return t;
}
// Only a unit with a running protocol can be said to lack the self clean.
function cleanRow(c){
  if(!st||!st.protocol||!caps)return ["Self clean",null];
  if(caps.self_clean===false)return ["Self clean","not supported"];
  return ["Weekly self clean",caps.self_clean?selfClean(c.self_clean_schedule,c.time):null];
}
function drawLists(){
  var c=dev||{},n=c.stats,x=(st&&st.extras)||{},aux=!!(st&&st.protocol==="AUX");
  kv($("readings"),[
    ["Indoor coil",degrees(c.t_inbound)],["Outdoor coil",degrees(c.t_outbound)],
    ["Compressor",degrees(c.t_compressor)],["Inverter",c.inverter===false?"no":null],
    ["Inverter output",c.inverter?c.inverter_power+" %":null],
    ["Indoor fan",c.real_fan!=null?"step "+c.real_fan:null],["Defrosting",c.defrost!=null?(c.defrost?"yes":"no"):null],
    ["Unit error",st&&st.error!=null?(st.error?"code "+st.error:"none"):null]]);
  $("readcard").hidden=!$("readings").children.length;
  kv($("dongle"),[
    ["Protocol",st&&st.protocol?st.protocol+(st.link?", answering":", not answering"):"none yet"],
    // "detected <protocol>" (src/protodetect.cpp:244) says nothing the row above does not.
    ["Protocol detection",st&&c.detect==="detected "+st.protocol?null:c.detect],
    ["Last setting not sent",x.last_error],
    ["Last command refused",info?info.last_command_error:null],
    cleanRow(c)].concat(wifiRows(c),[
    ["Wiring",c.uart],["Board pins",c.pins_ignored],
    ["Firmware",info?info.firmware+" ("+info.build_id+")":null],
    ["Running for",c.uptime_s!=null?up(c.uptime_s):null],["Time",c.time],
    ["Last reset",c.reset_reason],["Previous run",c.prev_text],
    ["Home Assistant",c.mqtt!=null?(c.mqtt?"MQTT connected":"MQTT not connected"):null],
    ["TCP bridge client",c.bridge_client],
    ["Bridge bytes to / from the unit",n?n.bridge_to_ac+" / "+n.bridge_from_ac:null],
    ["Bridge bytes dropped",c.bridge_dropped||null],
    // The AUX engine's ages and counters (src/web.cpp stateJson).
    ["Short status received",aux?ago(c.small_age_s):null],
    ["Long status received",aux?ago(c.big_age_s):null],
    ["Pings from the unit",n&&aux?n.pings:null],
    ["Status polls ok / timed out",n&&aux?n.poll_ok+" / "+n.poll_timeouts:null],
    ["Frames received / sent",n&&aux?n.rx_frames+" / "+n.tx_frames:null],
    ["Checksum errors / timeouts / junk bytes",n&&aux?n.rx_crc_errors+" / "+n.rx_timeouts+" / "+n.rx_junk_bytes:null],
    ["Commands ok / failed",n&&aux?n.cmd_ok+" / "+n.cmd_failed:null],
    ["Free memory",c.free_heap!=null?c.free_heap+" bytes":null]]));
}
function drawHead(){
  txt($("name"),info?info.name:"Air conditioner");
  var p=$("linkpill"),kind="bad",text;
  if(unreachable)text="Dongle not answering";
  else if(safeMode()){text="Safe mode";kind="warn"}
  else if(!st){text="Connecting";kind=""}
  else if(st.link){text="Unit answering";kind="ok"}
  else if(st.protocol)text="Unit not answering";
  else if(info&&info.detecting){text="Looking for the unit";kind="warn"}
  else text="No unit found yet";
  p.className=kind?"pill "+kind:"pill";txt(p,text);
}

/* ---------- commands ---------- */
function command(o,errEl){
  // A note about a typed set point stays while that set point goes out.
  if(o.target==null)say("");
  if(errEl)showErr(errEl,"");
  return post("/api/v1/command",JSON.stringify(o),"application/json").catch(function(e){
    if(errEl)showErr(errEl,why(e.message));else say(why(e.message));
    for(var k in o)delete want[k];drawReadout();drawSegs();
  });
}
function settle(){
  if(!st)return;
  for(var k in want)if(want[k]===st[k])delete want[k];
}

/* ---------- loop ---------- */
function draw(){
  settle();
  var none=alone();
  // Without unit controls their column is empty: the desktop layout gives the width to the remaining cards.
  document.body.dataset.alone=none?"1":"0";
  $("hero").hidden=none;document.querySelector(".ops").hidden=none;
  drawHead();drawBanner();drawTicks();drawReadout();drawSegs();drawExtras();drawLists();
}
function reachable(){unreachable=false}
function lost(){unreachable=true;draw()}
function readState(){return get("/api/v1/state").then(function(s){st=s;reachable();draw()}).catch(lost)}
// The device details, the capabilities and the state, one request after the other: the dongle serves one at a time.
function readAll(){
  if(loading)return loading;
  loading=get("/api/state").then(function(d){dev=d;return get("/api/v1/info")})
    .then(function(i){info=i;return get("/api/v1/capabilities")})
    .then(function(c){caps=c;return readState()})
    .catch(lost).then(function(){loading=null});
  return loading;
}
// The event stream is open while the page is visible; the dongle serves two of them. A closed one reconnects after
// the 30 s the dongle asks for, or is opened again here if the browser gave it up.
function stream(){
  if(!window.EventSource)return;
  if(document.hidden){if(es)es.close();es=null;streaming=false;return}
  if(es&&es.readyState!==2)return;
  es=new EventSource("/api/v1/events");
  es.addEventListener("state",function(ev){
    var was=st&&st.protocol;
    try{st=JSON.parse(ev.data)}catch(_){return}
    streaming=true;reachable();draw();
    if(st.protocol!==was)readAll();
  });
  es.onerror=function(){streaming=false};
}

/* ---------- detection ---------- */
function detect(){
  MSB.say($("actmsg"),"");
  MSB.ask($("confirm"),{text:DETECT,yes:"Start detection",back:$("detect"),run:function(){
    // A read that is already under way may predate the request: it is let finish, then everything is read again.
    post("/api/detect").then(function(){return loading||null}).then(readAll)
      .catch(function(e){MSB.say($("actmsg"),why(e.message))});
  }});
}

function start(){
  $("dn").onclick=function(){step(-1)};$("up").onclick=function(){step(1)};
  var sc=$("scale"),drag=false;
  sc.onpointerdown=function(e){if(!ready())return;drag=true;sc.setPointerCapture(e.pointerId);setTarget(scaleAt(e.clientX))};
  sc.onpointermove=function(e){if(drag)setTarget(scaleAt(e.clientX))};
  sc.onpointerup=sc.onpointercancel=function(){drag=false};
  sc.onkeydown=function(e){if(e.key==="ArrowLeft"||e.key==="ArrowDown"){step(-1);e.preventDefault()}if(e.key==="ArrowRight"||e.key==="ArrowUp"){step(1);e.preventDefault()}};
  $("spin").onchange=typed;$("spin").onblur=function(){drawSpin(curT())};
  $("power").onclick=function(){command({power:!(st&&st.mode!=="off")})};
  $("detect").onclick=detect;
  MSB.maintenance(why);
  draw();
  readAll().then(stream);
  document.addEventListener("visibilitychange",function(){stream();if(!document.hidden)readAll()});
  setInterval(function(){if(!document.hidden&&!streaming)readState()},5000);
  setInterval(function(){if(!document.hidden){readAll().then(stream)}},15000);
}
start();
})();
