// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Shared by all pages: requests that answer JSON, message lines, the confirm step inside the page and the restart and
// reset actions of the Control and Settings pages. Loaded before the page's own script.
var MSB=(function(){
"use strict";
var $=function(id){return document.getElementById(id)};

// No request waits longer than this (ms). "lost": no answer came, so a POST may or may not have been carried out. The
// firmware upload of update.js does not go through here and has no limit.
var WAIT=8000;
function silent(){var e=new Error("The dongle did not answer.");e.lost=true;return e}
function req(path,opt,read){
  var a=new AbortController(),t=setTimeout(function(){a.abort()},WAIT);
  opt.signal=a.signal;
  return fetch(path,opt).then(read,function(){throw silent()}).then(
    function(v){clearTimeout(t);return v},
    function(e){clearTimeout(t);throw a.signal.aborted?silent():e});
}

function get(path){
  return req(path,{cache:"no-store"},function(r){
    if(!r.ok){var e=new Error("The dongle answered "+r.status+".");e.status=r.status;throw e}
    return r.json();
  });
}
// A POST that answers JSON; a refusal is an Error with the dongle's reason. An answer that is not JSON, such as the
// login refusal, is named by its status.
function post(path,body,type){
  return req(path,{method:"POST",headers:type?{"Content-Type":type}:{},body:body},function(r){
    return r.json().then(
      function(j){if(!r.ok)throw new Error(j.error||("The dongle refused the request ("+r.status+")."));return j},
      // An accepted request whose answer does not arrive whole is as good as unanswered.
      function(){if(r.ok)throw silent();throw new Error("The dongle answered "+r.status+".")});
  });
}
function el(tag,cls,text){var e=document.createElement(tag);if(cls)e.className=cls;if(text!=null)e.textContent=text;return e}
// A message line: green for what worked, coral for a refusal. Without a text it is hidden.
function say(m,text,ok){m.hidden=!text;m.className=ok?"msg ok":"msg";m.textContent=text||""}

// The settings backup of the Control and Settings pages (#backup) is saved under the name the control page has in its
// heading (/api/v1/info "name"), without what a file name cannot hold and without dots or spaces at its ends; without a
// name, under the program's short name.
function backupName(name){
  var n=String(name||"").replace(/[\\\/:*?"<>|\x00-\x1f]/g,"").replace(/^[. ]+|[. ]+$/g,"");
  $("backup").download=(n||"minisplit")+"-settings.json";
}

function close(box){box.hidden=true;box.textContent=""}
// The confirm step: fills box with the text, any extra elements and two buttons. o.check() returns why the yes button
// may not act yet, or ""; o.run() does the work; o.back takes the focus again after No.
function ask(box,o){
  box.textContent="";box.hidden=false;
  box.appendChild(el("p",null,o.text));
  (o.extra||[]).forEach(function(n){box.appendChild(n)});
  var why=el("p","msg");why.hidden=true;box.appendChild(why);
  var acts=el("div","acts"),yes=el("button","btn",o.yes),no=el("button","btn quiet",o.no||"Cancel");
  yes.type=no.type="button";yes.id="confirmyes";no.id="confirmno";
  yes.onclick=function(){var bad=o.check?o.check():"";if(bad){say(why,bad);return}close(box);o.run()};
  no.onclick=function(){close(box);if(o.back)o.back.focus()};
  acts.appendChild(yes);acts.appendChild(no);box.appendChild(acts);
  if(box.scrollIntoView)box.scrollIntoView({block:"center"});
  no.focus();
}

var ACTIONS=[
  {id:"restart",path:"/reboot",yes:"Restart now",
    text:"The dongle restarts. It does not answer for about 20 seconds.",
    done:"The dongle restarts now. Reload this page in about 20 seconds."},
  {id:"safemode",path:"/safemode",yes:"Restart in safe mode",
    text:"The dongle restarts into safe mode: the link to the air conditioner, the TCP bridge and MQTT are off there. Settings, update and restart work, and another restart leaves safe mode.",
    done:"The dongle restarts into safe mode. Reload this page in about 20 seconds."},
  {id:"reset",path:"/factory",yes:"Erase all settings",no:"Keep them",
    text:"This erases every setting, including the Wi-Fi password. The dongle restarts and opens its setup hotspot.",
    done:"Reset sent."}
];
// Wires the buttons #restart, #safemode and #reset, each behind the confirm step in #confirm, with the answer in
// #actmsg. why words a refusal; warning, if given, is added to the question (unsaved edits).
function maintenance(why,warning){
  ACTIONS.forEach(function(a){
    var button=$(a.id);
    button.onclick=function(){
      var msg=$("actmsg");say(msg,"");
      ask($("confirm"),{text:a.text+(warning?warning():""),yes:a.yes,no:a.no,back:button,run:function(){
        post(a.path).then(function(j){say(msg,a.done+(j.detail?" ("+j.detail+")":""),true)})
          .catch(function(e){say(msg,e.lost?"The dongle did not answer. It may be restarting.":why(e.message))});
      }});
    };
  });
}

return {$:$,req:req,get:get,post:post,el:el,say:say,ask:ask,maintenance:maintenance,backupName:backupName};
})();
