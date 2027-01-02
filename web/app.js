// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The control page: it reads the state, the capabilities and the device details as JSON, draws them, and sends
// commands to /api/v1/command. The state also arrives over the event stream /api/v1/events.
(function(){
"use strict";
var $=MSB.$,get=MSB.get,post=MSB.post,el=MSB.el;
var NAMES={off:"Off",auto:"Auto",cool:"Cool",dry:"Dry",heat:"Heat",fan_only:"Fan",
  low:"Low",medium:"Medium",high:"High",turbo:"Turbo",quiet:"Quiet",
  vertical:"Up-down",horizontal:"Left-right",both:"Both"};
var DOING={cool:"Cooling to",heat:"Heating to",dry:"Drying at",auto:"Keeping",fan_only:"Fan only, set to",off:"Off, set to"};
var EXTRA={turbo:"Turbo",mute:"Quiet fan",sleep:"Sleep",health:"Ionizer",clean:"Self clean",display:"Unit display",
  mildew:"Anti-fungus",power_limit:"Power limit",power_limit_value:"Power limit level",vertical_louver:"Vertical louver",
  eco:"Eco",fahrenheit:"Show °F on the unit",freeze_protection:"Freeze protection",beeper:"Beep on command",
  self_clean:"Self clean",sterilize_clean:"Sterilize clean",horizontal_louver:"Horizontal louver"};
// The further Midea controls (src/proto/proto_midea.cpp).
EXTRA.fresh_air="Fresh air";EXTRA.jet_cool="Jet cool";EXTRA.outdoor_silent="Quiet outdoor unit";EXTRA.ieco="iECO";
EXTRA.gear="Gear";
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
var caps=null,st=null,info=null,dev=null,unreachable=false,updating=false,capsKey="",streaming=false,es=null,loading=null;
// The API's words ("upper middle", "stop") in sentence case for the page; the values sent back stay as they are.
function sentence(s){s=String(s).replace(/_/g," ");return s.charAt(0).toUpperCase()+s.slice(1)}
function name(k){return NAMES[k]||sentence(k)}
function txt(el,s){el.textContent=s}
function why(s){return WHY[s]||s}

/* ---------- what may be operated ---------- */
function safeMode(){return !!(dev&&dev.boot_mode&&dev.boot_mode!=="normal")}
// The dongle answers for a few seconds between a failed install and the restart behind it, with no protocol module
// (installFail, src/online.cpp). "online"."install_failed" of /api/v1/info tells that from a unit never found.
function restarting(){return !!(st&&!st.protocol&&info&&info.online&&info.online.install_failed)}
function ready(){return !!(st&&st.protocol&&st.link&&st.valid&&!(dev&&dev.engine_paused)&&!unreachable&&!updating)}
// No unit controls at all: safe mode, or the dongle has no protocol module running.
function alone(){return safeMode()||!!(st&&!st.protocol)}

/* ---------- readout and scale ---------- */
// How temperatures are shown; the API carries degrees Celsius. Fahrenheit, unless Celsius is chosen on this page (kept
// in this browser, never written to the unit). The unit's own display unit is not followed.
var PREF="msb-unit";
function chosen(){
  try{var p=window.localStorage.getItem(PREF);return p==="f"||p==="c"?p:""}catch(_){return ""}
}
var pref=chosen();
function F(){return pref?pref==="f":true}
function choose(){
  var s=$("tunit").value;pref=s==="f"||s==="c"?s:"";
  // Without storage the choice lasts until the page is left.
  try{window.localStorage.setItem(PREF,pref)}catch(_){}
  draw();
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
// The entry whose value a control shows as wanted: a pending one that no newer command has superseded.
function live(k){var p=pend[k];return p&&!p.by?p:null}
function curT(){return pend.target?pend.target.want:(st?st.target:null)}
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
  var busy=!!(pend.target&&st&&pend.target.want!==st.target);
  h.classList.toggle("pending",busy);$("sending").hidden=!busy;
  if(!st)txt($("state"),"Connecting to the dongle");
  else if(!st.link)txt($("state"),"The unit is not answering, last seen");
  else txt($("state"),DOING[st.mode]||"Set to");
  var r=st?st.room:null;txt($("room"),r==null?"--":show(r)+"°");
  var kept=st&&st.protocol==="AUX"&&dev&&dev.big_last?dev.big_last.t_outdoor:null;
  $("outbox").hidden=!(caps&&caps.outdoor_temperature);
  txt($("outdoor"),st&&st.outdoor!=null?show(st.outdoor)+"°":kept!=null?show(kept)+"° (last known)":"--");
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
  clearTimeout(delay.target);begin("target",n);drawReadout();
  delay.target=setTimeout(function(){send("target")},800);
}
// A typed set point: kept within the limits and on the unit's steps; the box then shows the value that is sent, and a
// note says so when that is not what was typed.
function typed(){
  var n=$("spin"),v=parseFloat(n.value),l=limsShown(),u=" "+unit();
  if(!caps||!caps.target||!ready())return;
  if(isNaN(v)){said("target","Enter a temperature from "+l[0]+" to "+l[1]+u+".");n.value=curT()==null?"":show(curT());return}
  setTarget(F()?(v-32)*5/9:v);
  var sent=show(pend.target.want);n.value=sent;
  if(v<l[0]||v>l[1])said("target",v+u+" is outside "+l[0]+" to "+l[1]+u+". Set to "+sent+u+".",true);
  else if(Number(sent)!==v)said("target","The unit cannot take exactly "+v+u+". Set to "+sent+u+".",true);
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

/* ---------- banner ---------- */
function title(k){return k==="target"?"Set point":EXTRA[k]||sentence(k)}
function drawBanner(){
  var lines=[],bad=false;
  if(unreachable){lines.push("The dongle is not answering. Showing the last values.");bad=true}
  if(updating)lines.push("The dongle is installing an update and is not talking to the air conditioner. "+
    "The controls are off until it has restarted.");
  if(restarting())lines.push("The update was not installed. The dongle is restarting and is not talking to the air "+
    "conditioner. The controls are back when it has restarted.");
  if(safeMode()){
    lines.push("Safe mode ("+(dev.boot_mode==="safe_defaults"?"built-in default settings":"stored settings")+
      ", crash resets in a row: "+dev.crash_count+", last reset: "+dev.reset_reason+
      "). The link to the air conditioner, the TCP bridge and MQTT are off. Settings, update and restart work. "+
      (dev.boot_mode==="safe_defaults"?"Restart to try the stored settings again, or reset all settings.":
        "Restart to leave safe mode, or reset all settings."));
  }
  if(st&&!st.protocol&&!safeMode()&&dev&&!restarting()){
    if(info&&info.detecting)lines.push("Looking for the unit. Detection running: "+(dev.detect||info.detect)+".");
    else lines.push("No unit has been found yet."+(dev.detect?" Protocol detection: "+dev.detect+".":""));
  }
  if(dev&&dev.engine_paused)lines.push("A TCP bridge client is connected. The dongle does not send to the unit until it disconnects.");
  if(dev&&dev.uart_error){lines.push("Wiring: "+dev.uart_error);bad=true}
  if(st&&st.error){lines.push("The unit reports error code "+st.error+".");bad=true}
  // Without unit controls their messages would be hidden with them: they are shown here.
  if(alone())for(var k in msgs)if(msgs[k])lines.push(title(k)+": "+msgs[k]);
  var b=$("banner");b.hidden=!lines.length;b.className=bad?"banner bad":"banner";txt(b,lines.join(" "));
}

/* ---------- sent, waiting, confirmed, refused ---------- */
// One model for every control. A control's
// key: "target", "mode", "fan", "swing", "power" or the key of a unit setting.
// pend[k] = {want, sent, from, same, seq, timer, due, by, nope}: a command the unit has not reported yet. "sent" is
// unset while a set point is still held back; "from": the state at the send, which confirms nothing; "same": that state
// showed the wanted value already, so only a finished command or the 10 s can confirm it; "seq": the number the dongle
// gave the command; "due": the state held when the 10 s ran out; "by": the newer command of another control that
// superseded it; "nope": the dongle refused its POST.
// gave[k] = {want, text, p}: a value given up on; its message goes if the value arrives after all.
// "n": the number of its POST among this page's (posts). open: the POSTs not answered yet, by that number; later: the
// newest one the dongle took or may have taken.
// gens[k] is the number of the key's last command from one counter that is never reset, so that the answer to an
// earlier command changes nothing. msgs[k] is the key's message; the page is only a view of it. rows[k] = {seen, shown}:
// the "last_error" a slider row has seen and the one it shows, kept while rows are made again. "old": the state held
// when a detection was accepted, which names nothing of what comes after.
var pend={},gave={},gens={},msgs={},delay={},rows={},old=null,seq=0,noteOk=false,posts=0,open={},later=0;
var UNCONFIRMED="The unit did not confirm.";
// Controls that end each other: an off unit takes no mode, fan or swing (only when power goes off), a mode switches it
// on, and "fan" and "fan_step" are one setting (src/api_core.cpp). What else a command turns off, the dongle says in
// "replaced_keys".
var ENDS_TOO={power:["mode","fan","swing"],mode:["power"],fan:["fan_step"],fan_step:["fan"]};
// The controls whose values the state has beside "extras" (apiClimateJson, src/api_core.cpp).
var TOP={target:1,mode:1,fan:1,swing:1};
function lastErr(){return (st&&st.extras&&st.extras.last_error)||""}
// The key as a whole word: power_limit is part of power_limit_value (refusedText and buildWrite, src/proto/proto_midea.cpp).
function names(le,k){return new RegExp("(^| )"+k+"( |,|;|$)").test(le)}
// The dongle has finished the command: "cmd_seq" has reached its number (16 bit, wrapping). A number 256 or more past
// it is another boot's count; the 10 s decide then.
function done(p){return !!(p&&p.seq!=null&&st&&st.cmd_seq!=null&&((st.cmd_seq-p.seq)&65535)<256)}
// A module without a power setting takes "power" as the mode.
function named(k,has){
  return has(k)||(k==="power"&&has("mode")&&!((caps&&caps.extras)||[]).some(function(x){return x.key==="power"}));
}
// "error_keys" names the control, or "error_seq" the number of its command (a newer command of the setting takes the
// name out of "error_keys").
function failed(k,p){
  var e=(st&&st.error_keys)||[],n=(st&&st.error_seq)||{};
  return named(k,function(x){return e.indexOf(x)>=0||n[x]===p.seq});
}
// Whether the state held shows the wanted value. A state without the key is no report of "off".
function reports(k,w){
  if(k==="power")return st.mode!=null&&(st.mode!=="off")===w;
  if(TOP[k])return st[k]===w;
  var x=st.extras&&st.extras[k];
  return x!=null&&(typeof w==="boolean"?!!x===w:String(x)===String(w));
}
// The message lines: mode, fan and swing have one under their buttons, a unit setting has one in its row. The set
// point and the power button each have their own line inside the hero.
function line(k){
  if(k==="mode"||k==="fan"||k==="swing")return $("e-"+k);
  var r=$("extras").querySelector('[data-k="'+k+'"]');return r&&r.querySelector(".err");
}
// A message line is always there, so that a screen reader hears its text change; it is written only when it changes.
// The style shows two lines of it under a control (app.css); "title" has all of it.
function showErr(el,s){s=s||"";if(el.textContent!==s){txt(el,s);el.title=s}}
function said(k,s,ok){
  msgs[k]=s||"";
  if(k==="target"){noteOk=!!ok;var m=$("msg");m.className=noteOk?"msg ok heromsg":"msg heromsg";showErr(m,s);return}
  if(k==="power"){showErr($("msgp"),s);return}
  var e=line(k);if(e)showErr(e,msgs[k]);
}
function drop(k){if(pend[k]){clearTimeout(pend[k].timer);delete pend[k]}}
function forget(k){gens[k]=++seq;drop(k);delete gave[k];said(k,"")}
// A command of one control supersedes what is pending of another (ENDS_TOO): that one stays pending without a mark, and
// ends without a word once the newer command is finished or gone. Only if the dongle refuses the newer POST is it
// judged on its own again.
function begin(k,want){
  forget(k);var p=pend[k]={want:want};
  ((k!=="power"||!want)&&ENDS_TOO[k]||[]).forEach(function(o){
    delete gave[o];said(o,"");if(pend[o]){pend[o].by=p;pend[o].byKey=k}
  });
}
// Sends pend[k], once. The 10 s start when the POST is answered, or after the read that follows a lost one.
function send(k){
  var p=pend[k],g=gens[k],o={};o[k]=p.want;
  p.sent=true;p.from=st;p.same=!!st&&reports(k,p.want);
  var n=p.n=++posts;open[n]=1;
  function answered(taken){delete open[n];if(taken&&n>later)later=n}
  function arm(){if(gens[k]===g&&pend[k]===p)p.timer=setTimeout(function(){p.due=st;readState()},10000)}
  return post("/api/v1/command",JSON.stringify(o),"application/json").then(function(j){
    // The state held may be ahead of this answer: it is judged again with the number.
    p.seq=j.seq;answered(1);arm();draw();
  },function(e){
    // No answer: the dongle may have the command. It is never sent again; the state is read and judges.
    answered(e.lost);
    if(e.lost)return readState().then(arm);
    // A refusal is told also after a report has ended the entry.
    p.nope=true;
    if(gens[k]===g){drop(k);said(k,why(e.message))}
    draw();
  });
}
function unconfirmed(k,w){
  if(k==="target")return "The unit did not take "+show(w)+"°.";
  if(k==="power")return "The unit did not turn "+(w?"on":"off")+".";
  return TOP[k]?"The unit did not take "+k+" "+name(w)+".":UNCONFIRMED;
}
// "last_error" is told where it names the control; else the Dongle card has it (drawLists).
function refused(k,w){
  var le=lastErr();
  if(le&&(names(le,k)||(k==="target"&&/(^|; )set point /.test(le))))return le;
  return unconfirmed(k,w)+(le?" See Last setting not sent.":"");
}
// A command without a report of its value.
function unseen(k,p){
  return unconfirmed(k,p.want)+(lastErr()?" See Last setting not sent.":"");
}
// p: given for a command the dongle has not finished, so what it says of it later replaces the message.
function give(k,text,p){gave[k]={want:pend[k].want,text:text,p:p};drop(k);said(k,text)}
// The message of a finished command the dongle names as failed. "replaced_keys": a later command turned it off; that
// is no news where this page sent it. null: a later POST is not answered yet, so whose command it was is not known.
function verdict(k,p){
  var r=(st&&st.replaced_keys)||[],n;
  if(!named(k,function(x){return r.indexOf(x)>=0}))return refused(k,p.want);
  if(later>p.n)return "";
  for(n in open)if(n>p.n)return null;
  return "Another command changed this. Your choice was not kept.";
}
// Ends what the latest state ends: confirmed, refused (the command is finished and "error_keys" names the control), or
// unconfirmed on a state read after the 10 s. Superseded entries are looked at last, so that the newer command of the
// same state has been judged.
function judge(){
  var k,p;
  Object.keys(pend).sort(function(a,b){return (pend[a].by?1:0)-(pend[b].by?1:0)}).forEach(function(k){
    p=pend[k];
    if(p.by){
      if(done(p.by)){drop(k);return}
      if(p.by.nope)p.by=null;
      else if(pend[p.byKey]!==p.by){drop(k);return}
    }
    if(!p.sent)return;
    if(st!==p.from&&reports(k,p.want)&&(!p.same||done(p)||(p.due&&p.due!==st)))drop(k);
    else if(p.by)return;
    else if(done(p)&&failed(k,p)){
      var t=verdict(k,p);
      if(t)give(k,t);else if(t==="")drop(k);
    }else if(p.due&&p.due!==st){
      // "cmd_seq" below the command's number: the dongle is still working on it.
      if(p.seq!=null&&st.cmd_seq!=null&&!done(p))give(k,"No answer from the unit yet.",p);
      else give(k,unseen(k,p));
    }
  });
  for(k in gave){
    p=gave[k].p;
    if(p&&done(p)&&msgs[k]===gave[k].text){
      var s=failed(k,p)?verdict(k,p):unseen(k,p);
      if(s!==null){said(k,s);gave[k].text=s;delete gave[k].p}
    }
  }
  for(k in gave)if(reports(k,gave[k].want)){
    // Only the message itself is taken away, not one that has replaced it.
    if(msgs[k]===gave[k].text)said(k,"");
    delete gave[k];
  }
}
// An accepted detection: the unit and its protocol may be other ones afterwards. Nothing waits, nothing held back is
// sent, and no answer still under way says anything.
function cancel(){
  var k;
  for(k in delay)clearTimeout(delay[k]);
  for(k in pend)drop(k);
  gens={};gave={};rows={};old=st;
  for(k in msgs)said(k,"");
  Array.prototype.forEach.call($("extras").children,function(row){if(row.reset)row.reset()});
  draw();
}
/* ---------- segmented ---------- */
function seg(id,list,cur,key){
  var box=$(id),values=(list||[]).filter(function(v){return !(key==="mode"&&v==="off")});
  // The buttons are made again only when the choices change, so that keyboard focus stays where it is.
  if(box.dataset.k!==values.join()){
    box.dataset.k=values.join();box.textContent="";
    values.forEach(function(v){
      var b=document.createElement("button");b.type="button";b.setAttribute("role","radio");b.dataset.v=v;txt(b,name(v));
      b.onclick=function(){begin(key,v);send(key);drawSegs()};
      box.appendChild(b);
    });
  }
  Array.prototype.forEach.call(box.children,function(b){
    var v=b.dataset.v;
    b.setAttribute("aria-checked",v===cur?"true":"false");
    var p=live(key);b.classList.toggle("want",!!p&&p.want===v&&v!==cur);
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
    // A slider has its own rule against being overwritten (slider below), also while it keeps the focus.
    if(row.draw){row.draw(v);return}
    // A box or a list in use is not overwritten. A switch has nothing to overwrite and keeps the focus after it is used.
    if(document.activeElement===c&&c.type!=="checkbox")return;
    // A pending value is shown until the command ends.
    var p=live(e.key);
    if(c.type==="checkbox"){
      c.checked=p?p.want:!!v;c.setAttribute("aria-busy",p?"true":"false");
    }
    else if(c.type==="number"){
      // A level outside the range (a unit reports 0 for a limit it never had) is no level: an empty box, as in Home Assistant.
      var none=v!=null&&((e.min!=null&&v<e.min)||(e.max!=null&&v>e.max));
      c.placeholder=none&&!p?"Not set":"";if(!c.dataset.edited)c.value=p?String(p.want):v==null||none?"":String(v);
    }
    else{
      // A value outside the options (angle 0) is shown, not offered.
      var u=c.querySelector("option.unlisted");if(u)u.remove();
      if(p)v=p.want;
      if(v==null)c.selectedIndex=-1;
      else{c.value=String(v);if(c.value!==String(v)){u=document.createElement("option");u.className="unlisted";u.value=v;u.disabled=true;
        txt(u,String(v));c.insertBefore(u,c.firstChild);c.value=String(v)}}
    }
  });
  kv($("flags"),flags.map(function(e){
    var v=st&&st.extras?st.extras[e.key]:null;return [label(e),v==null?"--":v?"On":"Off"];
  }));
}
function build(e){
  var row=document.createElement("div");row.className="item";row.dataset.k=e.key;
  var id="x-"+e.key,l=document.createElement("label");l.htmlFor=id;txt(l,label(e));
  row.appendChild(l);
  var kind=e.kind||(e.type==="bool"?"bool":"number"),err=document.createElement("p");err.className="err";
  err.setAttribute("role","status");
  function set(val){begin(e.key,val);send(e.key)}
  function help(s){var h=document.createElement("p");h.className="help";txt(h,s);row.appendChild(h)}
  if(kind==="bool"){
    row.className="item bool";
    var w=document.createElement("span");w.className="sw";
    var i=document.createElement("input");i.type="checkbox";i.id=id;i.setAttribute("role","switch");
    // A pending switch is not flipped by a further activation, so it is not announced as changed.
    i.onclick=function(ev){if(live(e.key))ev.preventDefault()};
    i.onchange=function(){
      if(live(e.key)){i.checked=live(e.key).want;return} // one command while pending
      set(i.checked);drawExtras();
    };
    w.appendChild(i);w.appendChild(document.createElement("span"));row.appendChild(w);
  }else if(ranged(e)){
    slider(e,row,id);
  }else if(kind==="choice"){
    var s=document.createElement("select");s.id=id;
    (e.options||[]).forEach(function(o,n){var op=document.createElement("option");op.value=o;txt(op,sentence(e.labels?e.labels[n]:o));s.appendChild(op)});
    s.onchange=function(){set(isNaN(+s.value)?s.value:+s.value);s.blur();drawExtras()};row.appendChild(s);
  }else{
    var d=document.createElement("span");d.className="num";
    var n=document.createElement("input");n.type="number";n.id=id;n.inputMode="numeric";
    if(e.min!=null)n.min=e.min;if(e.max!=null)n.max=e.max;n.step=e.step||1;
    n.oninput=function(){if(n.value==="")delete n.dataset.edited;else n.dataset.edited="1"};
    var b=document.createElement("button");b.type="button";b.className="btn";txt(b,"Set");
    b.onclick=function(){
      var x=+n.value;
      if(n.value===""||isNaN(x)||(e.min!=null&&x<e.min)||(e.max!=null&&x>e.max)){said(e.key,"Enter a whole number from "+e.min+" to "+e.max+".");return}
      delete n.dataset.edited;set(x)};
    d.appendChild(n);if(e.unit){var u=document.createElement("span");u.className="u";txt(u,e.unit);d.appendChild(u)}
    d.appendChild(b);row.appendChild(d);
    if(e.min!=null)help(e.min+" to "+e.max+(e.unit?" "+e.unit:""));
  }
  if(e.help)help(e.help);
  row.appendChild(err);showErr(err,msgs[e.key]);return row;
}

/* ---------- sliders ---------- */
// The extras drawn as a slider, with the words at its left and right ends: the Midea swing angles (owner: vertical 1 is
// all the way up, 100 all the way down; horizontal 1 points the air right, 100 left) and the AUX vertical louver, whose
// positions are 1 (top) to 5 (bottom) while 0 (swing) and 7 (stop) are no positions and get a button each
// (src/proto/proto_aux.cpp). The louvers of Haier and TCL stay selects: their values are not in the order of a scale.
var ENDS={swing_angle_v:["Up","Down"],swing_angle_h:["Left","Right"],vertical_louver:["Top","Bottom"]};
function ranged(e){
  return e.kind==="choice"&&!!ENDS[e.key]&&(e.key!=="vertical_louver"||String(e.options)==="0,1,2,3,4,5,7");
}
// The range runs over the index of the position. The horizontal angle's positions are taken in reverse, 100 first, so
// that the slider reads like the room. The list is reversed and the input stays left to right: with CSS direction:rtl
// WebKit mirrors the thumb but not the arrow keys (Source/WebCore/html/RangeInputType.cpp, handleKeydownEvent). While
// the value is no position there is one notch more, -1, at the low end: the thumb rests there and every position, the
// first too, is a change. A command goes out on "change" (release), 0.7 s after the last one, so that arrow keys
// pressed in a row make one command. From the first "input" until the answer, or 3 s, a reported state does not move
// the thumb. While a pointer is down on the slider neither the send nor that 3 s ends: both wait again, at most 40
// times in all, so that a lost "pointerup" cannot block them for ever. After the answer the thumb shows what was sent
// for as long as the command is pending (the model above).
function slider(e,row,id){
  var at=[],other=[],keys=[],value=null,edits=0,expire=0;
  var held=false,waits=0,pick=0;
  (e.options||[]).forEach(function(o,n){
    var c={v:+o,t:sentence(e.labels?e.labels[n]:o)};
    (e.key==="vertical_louver"&&(c.v<1||c.v>5)?other:at).push(c);
  });
  if(e.key==="swing_angle_h")at.reverse();
  var now=el("span","now"),box=el("div","ends"),r=el("input");r.type="range";r.id=id;r.step=1;r.max=at.length-1;
  // The words for a value that is no position. 0 is what a Midea unit reports while no angle is set.
  function off(v){
    for(var i=0;i<other.length;i++)if(other[i].v===v)return other[i].t;
    return v==null?"--":v===0?"Default":v+" %";
  }
  // v is the position shown, if it is one. The end words are not tied to the input, so a screen reader is told which
  // way the two ends of the horizontal angle point.
  function tell(s,v){
    var way=e.key!=="swing_angle_h"?"":v===100?", left":v===1?", right":"";
    txt(now,s);r.setAttribute("aria-valuetext",s+way);
  }
  function release(){if(held&&waits++<40){hold();return}held=false;clearTimeout(expire);delete r.dataset.edited;drawExtras()}
  function hold(){clearTimeout(expire);expire=setTimeout(release,3000)}
  function later(){delay[e.key]=setTimeout(function(){if(held&&waits++<40){later();return}go(pick)},700)}
  function go(v){
    var mine=edits;begin(e.key,v);hold();
    send(e.key).then(function(){if(mine===edits)release()});
    drawExtras();
  }
  // A detection was accepted (cancel()).
  row.reset=function(){clearTimeout(expire);held=false;delete r.dataset.edited};
  r.onpointerdown=function(){held=true;waits=0};
  r.onpointerup=r.onpointercancel=r.onblur=function(){held=false};
  r.oninput=function(){
    edits++;r.dataset.edited="1";hold();
    var i=+r.value;if(i<0)tell(off(value));else tell(at[i].t,at[i].v);
  };
  r.onchange=function(){
    clearTimeout(delay[e.key]);
    var i=+r.value;if(i<0){held=false;release();return}
    r.dataset.edited="1";clearTimeout(expire);pick=at[i].v;later();
  };
  row.className="item rng";row.appendChild(now);
  box.appendChild(el("span",null,ENDS[e.key][0]));box.appendChild(r);box.appendChild(el("span",null,ENDS[e.key][1]));
  row.appendChild(box);
  if(other.length){
    var set=el("div","keys");
    other.forEach(function(c){
      var b=el("button","btn quiet",c.t);b.type="button";b.dataset.v=c.v;
      b.onclick=function(){clearTimeout(delay[e.key]);edits++;delete r.dataset.edited;go(c.v)};
      keys.push(b);set.appendChild(b);
    });
    row.appendChild(set);
  }
  row.draw=function(v){
    value=v;
    // "last_error" names a setting the unit refused or did not get (src/proto/proto_midea.cpp): shown in its row, also
    // when no command of this page is pending. While one is pending and not finished, the text is from before it.
    var le=lastErr(),n=rows[e.key]||(rows[e.key]={shown:null}),w=pend[e.key];
    if(st!==old&&!(w&&!done(w))){
      if(le&&names(le,e.key)){if(le!==n.seen||!msgs[e.key])said(e.key,le);n.shown=le}
      else if(n.shown!==null){if(msgs[e.key]===n.shown)said(e.key,"");n.shown=null}
      n.seen=le;
    }
    var p=live(e.key),s=p?p.want:v,i=-1;
    keys.forEach(function(b){b.disabled=!ready();b.setAttribute("aria-pressed",+b.dataset.v===s?"true":"false")});
    if(r.dataset.edited)return;
    at.forEach(function(c,n){if(c.v===s)i=n});
    r.min=i<0?-1:0;r.value=i;if(i<0)tell(off(s));else tell(at[i].t,at[i].v);
  };
}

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
function measure(v,u){return v!=null?v+" "+u:null}
function drawLists(){
  var c=dev||{},n=c.stats,x=(st&&st.extras)||{},aux=!!(st&&st.protocol==="AUX");
  // "big_last" of /api/state (src/web.cpp): an AUX unit is off and its long status is old. The readings it sent last are
  // shown as that, with their age; key's own value wins where there is one.
  var was=aux&&c.big_last||{},age=c.big_age_s<60?c.big_age_s+" s":Math.round(c.big_age_s/60)+" min";
  var last=function(key,text){
    return c[key]!=null?text(c[key]):was[key]!=null?text(was[key])+" (last known, "+age+" ago)":null};
  var percent=function(v){return v+" %"};
  kv($("readings"),[
    ["Indoor coil",last("t_inbound",degrees)],["Outdoor coil",last("t_outbound",degrees)],
    ["Discharge pipe",degrees(c.t_discharge)],
    ["Compressor",c.compressor_hz!=null?c.compressor_hz+" Hz"+(c.compressor_target_hz!=null?
      " (target "+c.compressor_target_hz+" Hz)":""):null],
    ["Compressor current",measure(c.compressor_amps,"A")],["Supply voltage",measure(c.supply_volts,"V")],
    ["Outdoor fan",measure(c.outdoor_fan_rpm,"rpm")],["Outdoor unit power",measure(c.outdoor_power_w,"W")],
    ["Indoor fan",c.indoor_fan_rpm!=null?c.indoor_fan_rpm+" rpm"+(c.indoor_fan_target_rpm!=null?
      " (target "+c.indoor_fan_target_rpm+" rpm)":""):null],
    ["Humidity",measure(c.humidity,"%")],["Target humidity",measure(c.target_humidity,"%")],
    ["Filter alert",c.filter_alert!=null?(c.filter_alert?"yes":"no"):null],
    // AUX reports its display under the same key; its row stays with its switch.
    ["Display",!aux&&c.display!=null?(c.display?"on":"off"):null],
    ["Follow-Me",c.follow_me!=null?(c.follow_me?"on":"off"):null],
    // Numbers the unit sends whose meaning is not known: never an error and nothing on the banner.
    ["Unit code",st&&st.unit_codes?st.unit_codes.map(function(n){return "unit code "+n}).join(", ")||"none":null],
    ["Compressor",last("t_compressor",degrees)],["Inverter",c.inverter===false?"no":null],
    ["Inverter output",c.inverter===false?null:last("inverter_power",percent)],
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
  if(info)MSB.backupName(info.name);
  var p=$("linkpill"),kind="bad",text;
  if(unreachable)text="Dongle not answering";
  else if(updating){text="Installing an update";kind="warn"}
  else if(restarting()){text="Restarting after an update";kind="warn"}
  else if(safeMode()){text="Safe mode";kind="warn"}
  else if(!st){text="Connecting";kind=""}
  else if(st.link){text="Unit answering";kind="ok"}
  else if(st.protocol)text="Unit not answering";
  else if(info&&info.detecting){text="Looking for the unit";kind="warn"}
  else text="No unit found yet";
  p.className=kind?"pill "+kind:"pill";txt(p,text);
}

/* ---------- loop ---------- */
function draw(){
  judge();
  var none=alone();
  // Without unit controls their column is empty: the desktop layout gives the width to the remaining cards.
  document.body.dataset.alone=none?"1":"0";
  $("hero").hidden=none;document.querySelector(".ops").hidden=none;
  drawHead();drawBanner();drawTicks();drawReadout();drawSegs();drawExtras();drawLists();
}
function reachable(){unreachable=false;updating=false}
// A 503 is an answer: the dongle gives it to these reads while an online check or install runs (src/busyweb.h). The
// short /api/v1/info is answered during both, and its online.state tells which. During a check the values shown stay
// and nothing is said. An install has ended the link to the unit: the page says so, with the controls off.
function lost(e){
  if(e.status!==503){unreachable=true;updating=false;draw();return}
  return get("/api/v1/info").then(function(i){
    var s=i.online&&i.online.state;
    // The short answer lacks members of the full one: it serves only a page that has none yet.
    if(!info)info=i;
    unreachable=false;updating=s==="downloading"||s==="restarting";draw();
  },function(x){
    unreachable=x.status!==503;if(unreachable)updating=false;draw();
  });
}
// A protocol that is gone since the last state: the status is read before the state is drawn (restarting()).
function readState(){
  return get("/api/v1/state").then(function(s){
    var gone=!!(st&&st.protocol&&!s.protocol);
    return (gone?get("/api/v1/info").then(function(i){info=i}):Promise.resolve()).then(function(){st=s;reachable();draw()});
  }).catch(lost);
}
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
    // What was sent before ends only if the dongle accepts the detection; a refused one leaves it all.
    // A read that is already under way may predate the request: it is let finish, then everything is read again.
    post("/api/detect").then(function(){cancel();return loading||null}).then(readAll)
      .catch(function(e){
        if(!e.lost){MSB.say($("actmsg"),why(e.message));return}
        return (loading||Promise.resolve()).then(readAll).then(function(){
          if(info&&info.detecting)cancel();else MSB.say($("actmsg"),e.message);
        });
      });
  }});
}
// A mode in which the dongle sends no set temperature (capabilities "target"."fixed_modes"; AUX in auto while
// "Unit holds its own temperature in AUTO" is on):
// the value is shown and nothing sets it. The drawing and input functions above are wrapped.
function fixedTarget(){
  var t=caps&&caps.target;
  return !!(st&&t&&t.fixed_modes&&t.fixed_modes.indexOf(st.mode)>=0);
}
var fixedNote=null,readoutAny=drawReadout,spinAny=drawSpin,targetAny=setTarget,typedAny=typed,judgeAny=judge;
drawSpin=function(t){spinAny(t);if(fixedTarget())$("spin").disabled=true};
setTarget=function(n){if(!fixedTarget())targetAny(n)};
typed=function(){if(!fixedTarget())typedAny()};
drawReadout=function(){
  readoutAny();
  var fixed=fixedTarget();
  if(!fixedNote){
    fixedNote=el("p","eyebrow","No set temperature is sent in Auto.");
    $("sending").parentNode.appendChild(fixedNote);
  }
  fixedNote.hidden=!fixed;
  if(!fixed)return;
  $("dn").disabled=true;$("up").disabled=true;$("scale").setAttribute("aria-disabled","true");
};
// A set point still pending when such a mode arrives is dropped without a word: the mode replaced it.
judge=function(){
  if(fixedTarget()&&(pend.target||gave.target)){clearTimeout(delay.target);forget("target")}
  judgeAny();
};
function start(){
  $("dn").onclick=function(){step(-1)};$("up").onclick=function(){step(1)};
  var sc=$("scale"),drag=false;
  sc.onpointerdown=function(e){if(!ready())return;drag=true;sc.setPointerCapture(e.pointerId);setTarget(scaleAt(e.clientX))};
  sc.onpointermove=function(e){if(drag)setTarget(scaleAt(e.clientX))};
  sc.onpointerup=sc.onpointercancel=function(){drag=false};
  sc.onkeydown=function(e){if(e.key==="ArrowLeft"||e.key==="ArrowDown"){step(-1);e.preventDefault()}if(e.key==="ArrowRight"||e.key==="ArrowUp"){step(1);e.preventDefault()}};
  $("spin").onchange=typed;$("spin").onblur=function(){drawSpin(curT())};
  $("power").onclick=function(){begin("power",!(st&&st.mode!=="off"));send("power");drawSegs()};
  $("detect").onclick=detect;
  $("tunit").value=pref==="c"?"c":"";$("tunit").onchange=choose;
  MSB.maintenance(why);
  draw();
  readAll().then(stream);
  document.addEventListener("visibilitychange",function(){stream();if(!document.hidden)readAll()});
  setInterval(function(){if(!document.hidden&&!streaming)readState()},5000);
  setInterval(function(){if(!document.hidden){readAll().then(stream)}},15000);
}
start();
})();
