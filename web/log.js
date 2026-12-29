// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The log page: the frames of GET /api/log, newest first, and the raw frame sender for AUX.
(function(){
"use strict";
var $=MSB.$,get=MSB.get,req=MSB.req;
var timer=0,booted=null;  // booted: the browser's time at which the dongle's millisecond counter was zero
// The dongle may have restarted: booted has to be read again before ages are computed from it.
var stale=true,newest=0;
function when(ms,now){var s=Math.max(0,Math.round((now-ms)/1000));return s<60?s+" s ago":Math.round(s/60)+" min ago"}
// Ages count from now (by the dongle's running time); until that is known, from the newest entry. Beside each age
// stands the entry's own time since the dongle started.
function draw(list){
  var ol=$("log");ol.textContent="";
  var now=booted!=null?Date.now()-booted:(list.length?list[list.length-1].ms:0);
  list.slice().reverse().forEach(function(e){
    var li=document.createElement("li");li.className="d-"+e.dir;
    var d=document.createElement("b");d.textContent=e.dir;var t=document.createElement("span");t.className="t";
    var a=document.createElement("span");a.textContent=when(e.ms,now);
    var u=document.createElement("span");u.textContent=(e.ms/1000).toFixed(2)+" s after start";
    t.appendChild(a);t.appendChild(u);
    var h=document.createElement("code");h.textContent=e.hex;li.appendChild(d);li.appendChild(h);li.appendChild(t);ol.appendChild(li);
  });
  $("count").textContent=list.length+" frames";$("count").className="pill";
}
function clock(){
  return get("/api/state").then(function(s){booted=Date.now()-s.uptime_s*1000;stale=false}).catch(function(){booted=null});
}
// The raw sender is for AUX only, and detection may settle on a protocol after the page was opened.
function sender(){
  return get("/api/v1/state").then(function(s){
    var aux=s.protocol==="AUX";$("rawcard").hidden=!aux;document.body.dataset.raw=aux?"1":"0";
  }).catch(function(){});
}
// The clock is read on the first load, after a failed one, after the page was hidden and when the newest entry is older
// than the one before (the millisecond counter started again). The requests go one after the other: the dongle serves
// one at a time.
function load(){
  return get("/api/log").then(function(list){
    var last=list.length?list[list.length-1].ms:0;
    if(last<newest)stale=true;
    newest=last;
    if(!stale){draw(list);return sender()}
    return clock().then(function(){draw(list);return sender()});
  }).catch(function(){stale=true;$("count").textContent="Not answering";$("count").className="pill bad"});
}
document.addEventListener("visibilitychange",function(){if(document.hidden)stale=true});
function loop(){clearInterval(timer);if($("live").checked)timer=setInterval(function(){if(!document.hidden)load()},3000)}
$("live").onchange=loop;
$("rawsend").onclick=function(){
  var m=$("rawmsg"),t=$("rt").value.trim(),b=$("rb").value.trim();
  if(!/^[0-9a-f]{2}$/i.test(t)||!/^([0-9a-f]{2}( |$))*$/i.test(b)){MSB.say(m,"Write the type as two hex digits and the body as hex bytes separated by spaces.");return}
  req("/api/raw",{method:"POST",headers:{"Content-Type":"application/x-www-form-urlencoded"},body:"type="+encodeURIComponent(t)+"&body="+encodeURIComponent(b)},function(r){
     return r.json().then(function(j){MSB.say(m,r.ok?"Sent.":(j.error||"Refused."),r.ok);if(r.ok)load()},
       // An answer that is not JSON, such as the login refusal.
       function(e){if(e.name==="AbortError")throw e;MSB.say(m,"Not sent: the dongle answered "+r.status+".")});
   })
   .catch(function(){MSB.say(m,"The dongle did not answer. The frame may not have been sent.")});
};
load();
loop();
})();
