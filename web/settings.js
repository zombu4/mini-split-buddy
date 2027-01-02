// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The settings page: builds its form from GET /api/v1/settings and the values of GET /api/config, saves the changed
// fields to POST /api/config, restores a downloaded backup through the same address and has the restart and reset
// actions. The section "Cloud" shows GET /api/cloud and posts its actions there.
(function(){
"use strict";
var $=MSB.$,get=MSB.get,el=MSB.el;
// result: the outcome of the last save or restore, shown in the save bar until dismissed or a new edit.
var schema=null,cfg=null,orig={},rows={},result=null;
var MAXFILE=8192;  // a backup of every setting at its longest is far below this

function post(body,type){return MSB.post("/api/config",body,type||"application/x-www-form-urlencoded")}
// A save or restore that was not answered may have been carried out.
var LOST="The dongle did not answer. It may have saved the change: reload to check.";

/* which fields are shown depends on other fields */
var SHOW={
  rx_pin:function(v){return v.uart_mode==="3"},tx_pin:function(v){return v.uart_mode==="3"},
  haier_variant:function(v){return v.protocol==="3"||v.protocol==="0"},
  mqtt_host:"mqtt",mqtt_port:"mqtt",mqtt_user:"mqtt",mqtt_pass:"mqtt",mqtt_prefix:"mqtt",mqtt_discovery:"mqtt",
  mqtt_disc_prefix:function(v){return v.mqtt_enabled==="1"&&v.mqtt_discovery==="1"},
  bridge_port:function(v){return v.bridge_enabled==="1"},bridge_pause_engine:function(v){return v.bridge_enabled==="1"},
  clean_weekday:"clean",clean_hour:"clean",clean_minute:"clean",
  led_inverted:function(v){return v.led_pin!=="-1"}
};
var GROUPSHOW={aux:function(v){return v.protocol==="1"}};
function vis(name,v){var s=SHOW[name];if(s==="mqtt")return v.mqtt_enabled==="1";if(s==="clean")return v.clean_enabled==="1";return s?s(v):true}

function stored(f){
  var v=cfg[f.name];
  if(f.type==="password")return "";
  if(f.type==="bool")return v?"1":"0";
  if(f.type==="ip")return v&&!/unset/.test(v)?String(v):"";
  return v==null?"":String(v);
}
function current(){
  var v={};schema.fields.forEach(function(f){var c=rows[f.name].ctl;v[f.name]=f.type==="bool"?(c.checked?"1":"0"):c.value});return v;
}

// A closed select cuts a long label off. A long "name (note)" option shows the name and the first words of the note,
// and the whole label of the chosen option stands in a line under the field.
function brief(label){
  var m=label.length>24&&/^(.+?) \(([^)]*)\)$/.exec(label);
  return m?m[1]+" ("+m[2].split(/[:,]/)[0]+")":label;
}

// The value of the "Other" entry of the zone list; no rule is this.
var OTHER="*";
// The control of a time zone: a list of zones by city and, under "Other", a box for a POSIX rule. It stands where the
// other fields have one input: its value is the rule, and id, name and events go to what it is made of.
function zone(f,row,id){
  var sel=el("select"),box=el("span","num rule"),txt=el("input");
  f.options.concat([[OTHER,"Other (POSIX rule)"]]).forEach(function(o){var op=el("option",null,o[1]);op.value=o[0];sel.appendChild(op)});
  txt.type="text";txt.id=id+"-rule";txt.maxLength=f.maxlength;txt.spellcheck=false;txt.autocapitalize="off";
  txt.placeholder="EST5EDT,M3.2.0,M11.1.0";txt.setAttribute("aria-label",f.label+": POSIX rule");
  box.appendChild(txt);box.hidden=true;row.appendChild(sel);row.appendChild(box);
  function show(){box.hidden=sel.value!==OTHER}
  sel.addEventListener("input",show);sel.addEventListener("change",show);
  return {
    get value(){return sel.value===OTHER?txt.value:sel.value},
    set value(v){
      var listed=f.options.some(function(o){return o[0]===v});
      sel.value=listed?v:OTHER;txt.value=listed?"":v;show();
    },
    set id(x){sel.id=x},
    set name(x){sel.name=x},
    setAttribute:function(n,v){sel.setAttribute(n,v);txt.setAttribute(n,v)},
    addEventListener:function(type,g){sel.addEventListener(type,g);txt.addEventListener(type,g)},
    focus:function(){(sel.value===OTHER?txt:sel).focus()}
  };
}

function field(f){
  var row=el("div","item field"),id="f-"+f.name,lab=el("label",null,f.label);lab.htmlFor=id;
  var left=el("div","fl");left.appendChild(lab);
  if(f.reboot){var rb=el("span","tag","after restart");left.appendChild(rb)}
  row.appendChild(left);
  var c,kept=null,full=null,described=[];
  if(f.type==="bool"){
    var w=el("span","sw");c=el("input");c.type="checkbox";c.setAttribute("role","switch");w.appendChild(c);w.appendChild(el("span"));row.appendChild(w);
  }else if(f.type==="zone"){
    c=zone(f,row,id);
  }else if(f.type==="choice"){
    c=el("select");f.options.forEach(function(o){var op=el("option",null,brief(o[1]));op.value=o[0];c.appendChild(op)});row.appendChild(c);
  }else{
    var box=el("span","num");c=el("input");
    c.type=f.type==="password"?"password":(f.type==="number"?"number":"text");
    if(f.type==="number"){c.inputMode="numeric";c.min=f.min;c.max=f.max;c.step=1}
    // An empty address box takes the address kept from an earlier static setup, else the one in use now.
    if(f.type==="ip"){c.inputMode="decimal";c.placeholder=schema.stored[f.name]||schema.live[f.name]||"";c.autocomplete="off"}
    if(f.type==="password"){c.placeholder=cfg[f.name+"_set"]?"Saved, unchanged":"Not set";c.autocomplete="new-password"}
    if(f.maxlength)c.maxLength=f.maxlength;
    c.spellcheck=false;c.autocapitalize="off";
    box.appendChild(c);
    if(f.unit){box.appendChild(el("span","u",f.unit))}
    row.appendChild(box);
  }
  c.id=id;c.name=f.name;row.appendChild(el("p","err"));
  var help=f.help||"";
  if(f.type==="number"&&f.min!=null)help=(help?help+" ":"")+f.min+" to "+f.max+(f.unit?" "+f.unit:"")+".";
  if(f.name==="dns"&&schema.live.dns2&&schema.live.dns2!=="0.0.0.0")help=(help?help+" ":"")+"Second server in use: "+schema.live.dns2+".";
  if(f.type==="choice"&&f.options.some(function(o){return brief(o[1])!==o[1]})){
    full=el("p","help");full.id=id+"-full";full.hidden=true;row.appendChild(full);described.push(full.id);
  }
  if(help){var h=el("p","help",help);h.id=id+"-h";row.appendChild(h);described.push(h.id)}
  if(described.length)c.setAttribute("aria-describedby",described.join(" "));
  if(f.type==="ip"){kept=el("p","help");kept.id=id+"-kept";kept.hidden=true;row.appendChild(kept)}
  if(f.type==="password"&&cfg[f.name+"_set"]){
    var clr=el("label","clear");var cb=el("input");cb.type="checkbox";cb.name=f.name+"_clear";clr.appendChild(cb);clr.appendChild(document.createTextNode(" Remove the saved password"));
    row.appendChild(clr);cb.onchange=edited;rows[f.name+"_clear"]={clear:cb};
  }
  rows[f.name]={row:row,ctl:c,f:f,kept:kept,full:full};
  c.addEventListener("input",edited);c.addEventListener("change",edited);
  return row;
}
function check(f,val){
  if(f.type==="zone"&&!val.trim())return "Enter a POSIX rule, or pick a zone from the list.";
  if(f.type==="number"){if(val==="")return "Enter a number.";var n=+val;if(isNaN(n)||n%1)return "Enter a whole number.";if(n<f.min||n>f.max)return "Enter a number from "+f.min+" to "+f.max+"."}
  if(f.type==="ip"&&val!==""&&!/^(\d{1,3})(\.\d{1,3}){3}$/.test(val))return "Enter an address like 192.168.1.40.";
  if(f.name==="hostname"&&!/^[A-Za-z0-9-]{1,24}$/.test(val))return "Use letters, digits and hyphens, up to 24.";
  if(f.name==="ap_pass"&&val!==""&&(val.length<8||val.length>63))return "Use 8 to 63 characters, or leave it empty.";
  return "";
}
// A field that is hidden, by itself or with its whole section, is neither counted, checked nor sent.
function shown(f,v){var g=GROUPSHOW[f.group];return (!g||g(v))&&vis(f.name,v)&&(f.type!=="ip"||v.static_ip==="1")}
function diff(){
  if(!schema||!cfg)return [];
  var v=current(),out=[];
  schema.fields.forEach(function(f){
    if(!shown(f,v))return;
    if(f.type==="password"){if(v[f.name]!=="")out.push(f.name)}else if(v[f.name]!==orig[f.name])out.push(f.name);
    var cl=rows[f.name+"_clear"];if(cl&&cl.clear.checked)out.push(f.name+"_clear");
  });
  return out;
}

/* ---------- save bar ---------- */
// The bar is there while there are changes, and while the outcome of a save or restore has not been dismissed.
function drawBar(){
  var d=diff(),m=$("msg");
  $("savebar").hidden=!d.length&&!result;
  $("savetext").hidden=$("undo").hidden=$("save").hidden=!d.length;
  $("dismiss").hidden=!result;
  MSB.say(m,result?result.text:"",result&&result.ok);
  if(result&&result.href){
    var a=el("a",null,result.href);a.href=result.href;m.appendChild(a);m.appendChild(document.createTextNode(result.after));
  }
  if(!d.length)return;
  var rb=d.some(function(n){var r=rows[n.replace(/_clear$/,"")];return r&&r.f.reboot});
  $("savetext").textContent=d.length===1?"1 change":d.length+" changes";
  if(rb)$("savetext").textContent+=", restart needed";
  $("save").textContent=rb?"Save and restart":"Save changes";
}
function outcome(text,ok,href,after){result={text:text,ok:ok,href:href||"",after:after||""};drawBar()}

function changed(){
  var v=current();
  schema.fields.forEach(function(f){rows[f.name].row.hidden=!vis(f.name,v)});
  // Without a fixed address the address rows show what the router assigned, read only, and name a kept fixed address
  // that differs from it.
  schema.fields.forEach(function(f){
    if(f.type!=="ip")return;
    var r=rows[f.name],c=r.ctl,ro=v.static_ip!=="1",live=schema.live[f.name]||"",kept=schema.stored[f.name]||"";
    if(ro&&c.dataset.keep==null){c.dataset.keep=c.value;c.value=""}
    if(!ro&&c.dataset.keep!=null){c.value=c.dataset.keep;delete c.dataset.keep}
    c.readOnly=ro;c.placeholder=ro?live:kept||live;
    r.kept.hidden=!(ro&&kept&&kept!==live);
    r.kept.textContent=r.kept.hidden?"":"Stored fixed address: "+kept+".";
  });
  schema.fields.forEach(function(f){
    var r=rows[f.name];if(!r.full)return;
    var o=f.options.filter(function(x){return String(x[0])===v[f.name]})[0];
    r.full.hidden=!o||brief(o[1])===o[1];r.full.textContent=r.full.hidden?"":o[1];
  });
  schema.groups.forEach(function(g){
    var s=$("g-"+g[0]);if(!s)return;
    s.hidden=GROUPSHOW[g[0]]?!GROUPSHOW[g[0]](v):false;
  });
  document.querySelectorAll(".rows").forEach(function(r){var it=r.querySelectorAll(".item"),last=null;it.forEach(function(x){x.classList.remove("last");if(!x.hidden)last=x});if(last)last.classList.add("last")});
  drawBar();
}
function edited(){result=null;changed()}
function build(){
  var form=$("form");form.textContent="";rows={};
  schema.groups.forEach(function(g){
    var fs=schema.fields.filter(function(f){return f.group===g[0]});if(!fs.length)return;
    var sec=el("section","card");sec.id="g-"+g[0];sec.appendChild(el("h2",null,g[1]));
    var list=el("div","rows");fs.forEach(function(f){list.appendChild(field(f))});sec.appendChild(list);form.appendChild(sec);
  });
  schema.fields.forEach(function(f){var c=rows[f.name].ctl,s=stored(f);orig[f.name]=s;if(f.type==="bool")c.checked=s==="1";else c.value=s});
  changed();
}
// The address the pages have once the values v are in use.
function where(v){
  var ip=v.static_ip==="1"&&v.ip;
  return "http://"+(ip?v.ip:(v.hostname||cfg.hostname)+".local")+"/";
}
// What a restarting dongle has stored, as far as this page sent it: it cannot be read back before the restart.
function remember(name,value){
  var m=/^(.*)_clear$/.exec(name),r=rows[m?m[1]:name];
  if(!r||!r.f)return;
  if(r.f.type==="password")cfg[r.f.name+"_set"]=!m;
  else cfg[name]=r.f.type==="bool"?(value==="1"?1:0):value;
  // A sent address is the kept one from now on, whether or not the fixed address stays on.
  if(r.f.type==="ip"&&value)schema.stored[name]=value;
}
var RESTARTS=" in about 20 seconds. If it cannot join the Wi-Fi, it opens its setup hotspot.";
// After a save or restore without a restart: the message, then what the dongle stored (passwords set or cleared,
// names it emptied).
function stayed(j,done){
  var text=j.applied===false?done+", but not in use yet: "+(j.detail||"it takes effect after a restart")+".":done+" and in use.";
  outcome(text,true);
  if(cloud)readCloud();
  return load().catch(function(e){outcome(text+" The values could not be read back: "+e.message,false)});
}
function save(e){
  e.preventDefault();var v=current(),bad=null,sent=diff();
  if(!sent.length)return;
  schema.fields.forEach(function(f){var er=rows[f.name].row.querySelector(".err");er.textContent="";er.hidden=true});
  // A "_clear" entry is a checkbox without a field of its own: nothing to check.
  sent.forEach(function(n){var r=rows[n];if(!r||!r.f)return;var m=check(r.f,v[n]),er=r.row.querySelector(".err");er.textContent=m;er.hidden=!m;if(m&&!bad)bad=r.ctl});
  if(bad){outcome("Not saved. Check the marked field.",false);bad.focus();return}
  // Another Wi-Fi network name ends the cloud link: asked first.
  if(cloud&&cloud.key&&sent.indexOf("wifi_ssid")>=0){
    MSB.ask($("confirm"),{text:"Changing the Wi-Fi network ends the cloud link; you will need a new line from your website's Add a dongle.",
      yes:"Save",back:$("save"),run:function(){send(v,sent)}});
    return;
  }
  send(v,sent);
}
function send(v,sent){
  var p=new URLSearchParams();
  sent.forEach(function(n){if(/_clear$/.test(n))p.append(n,"1");else p.append(n,v[n])});
  $("save").disabled=true;
  post(p.toString()).then(function(j){
    if(!j.reboot)return stayed(j,"Saved");
    // Only what was sent is stored: an edit in a hidden field stays a pending change.
    sent.forEach(function(n){remember(n,v[n])});
    schema.fields.forEach(function(f){if(sent.indexOf(f.name)<0)return;if(f.type==="password")rows[f.name].ctl.value="";else orig[f.name]=v[f.name]});
    Object.keys(rows).forEach(function(k){if(rows[k].clear&&sent.indexOf(k)>=0)rows[k].clear.checked=false});
    result={text:"Saved. The dongle restarts now. Open ",ok:true,href:where(v),after:RESTARTS};
    changed();
  }).catch(function(err){outcome(err.lost?LOST:err.message,false)})
  .then(function(){$("save").disabled=false});
}

/* ---------- restore a backup ---------- */
// Fields that can cut the way to the dongle or its wiring: listed apart and confirmed on their own.
var MARKED={wifi_ssid:1,wifi_pass:1,hostname:1,static_ip:1,ip:1,gateway:1,netmask:1,dns:1,web_user:1,web_pass:1,
  ap_ssid:1,ap_pass:1,ap_always:1,uart_mode:1,rx_pin:1,tx_pin:1,invert:1,led_pin:1,led_inverted:1,button_pin:1};
function fieldOf(name){return schema.fields.filter(function(f){return f.name===name})[0]||null}
function title(f){return (schema.groups.filter(function(g){return g[0]===f.group})[0]||[0,f.group])[1]+": "+f.label}
// A value of the file in the form the settings have: the dongle also takes on / off and the names of the protocol,
// the Haier command set and the weekday (src/settings.cpp readField).
function asText(f,value){
  var s=String(value),low=s.toLowerCase();
  if(f.type==="bool"){if(/^(1|on|true|yes)$/.test(low))return "1";if(/^(0|off|false|no)$/.test(low))return "0"}
  if(f.name==="protocol"||f.name==="haier_variant"||f.name==="clean_weekday")
    f.options.forEach(function(o){if(String(o[1]).toLowerCase()===low)s=String(o[0])});
  return s;
}
// The POSIX rule of a fixed offset in minutes ahead of UTC, which backups of earlier firmware hold as tz_offset_min
// (the same as tzFromOffset in src/tzrule.cpp).
function fixedRule(value){
  var m=Number(value);
  if(!/^\s*[+-]?\d+\s*$/.test(String(value))||m<-720||m>840)throw new Error("The file holds a UTC offset that is not -720 to 840 minutes: "+value+".");
  if(!m)return "UTC0";
  var a=Math.abs(m),h=Math.floor(a/60),n=a%60,two=function(x){return (x<10?"0":"")+x};
  return "<"+(m>0?"+":"-")+two(h)+(n?two(n):"")+">"+(m>0?"-":"")+h+(n?":"+two(n):"");
}
// The settings a backup holds: data by name, had[name] for the passwords the backed up dongle had stored. An Error
// says why a file is refused.
function parseBackup(text){
  var o,data={},had={};
  if(!text.trim())throw new Error("The file is empty.");
  try{o=JSON.parse(text)}catch(_){throw new Error("The file is not JSON, so it is not a settings backup.")}
  if(!o||typeof o!=="object"||Array.isArray(o))throw new Error("The file is not a settings backup.");
  Object.keys(o).forEach(function(k){
    var v=o[k];
    if(v===null||typeof v==="object")throw new Error("The file is not a settings backup: "+k+" is not a single value.");
    // Keys of the form, and the flags and clear boxes of passwords, are not settings.
    if(k==="_form"||k==="protocol_was")return;
    var m=/^(.*)_(set|clear)$/.exec(k),pw=m&&fieldOf(m[1]);
    if(pw&&pw.type==="password"){if(m[2]==="set")had[m[1]]=String(v)==="true"||String(v)==="1";return}
    // The time setting of earlier firmware: a fixed offset, taken unless the file also names a zone.
    if(k==="tz_offset_min"){if(o.time_zone===undefined)data.time_zone=fixedRule(v);return}
    var f=fieldOf(k);
    if(!f)throw new Error("The file has a name this firmware does not know: "+k+".");
    var s=asText(f,v);
    if(f.type==="password"&&s==="")return;
    // "Auto-detect" in a backup only says that nothing was detected yet; it must not erase a detected protocol.
    if(k==="protocol"&&s==="0")return;
    data[k]=s;
  });
  if(!Object.keys(data).length)throw new Error("The file holds no setting.");
  return {data:data,had:had};
}
function display(f,s){
  if(f.type==="bool")return s==="1"?"On":"Off";
  if(f.type==="choice"||f.type==="zone"){var o=f.options.filter(function(x){return String(x[0])===s})[0];return o?o[1]:s}
  return s===""?(f.type==="ip"?"(none stored)":"(empty)"):s;
}
// What restoring a parsed backup does: the lines to show, the passwords to ask for, and whether the stored Wi-Fi
// password has to be removed.
function plan(backup){
  var data=backup.data,had=backup.had,changes=[],ask=[],notes=[],merged={},clearWifi=false;
  schema.fields.forEach(function(f){merged[f.name]=data[f.name]!==undefined?data[f.name]:stored(f)});
  schema.fields.forEach(function(f){
    var n=f.name,to=data[n];
    if(f.type==="password"){
      if(to!==undefined){changes.push({text:title(f)+": replaced by the one in the file",marked:!!MARKED[n]});return}
      var needed=false;
      // The network or the user would be paired with a password the backup does not carry.
      if(n==="wifi_pass")needed=!!data.wifi_ssid&&had.wifi_pass!==false&&(data.wifi_ssid!==cfg.wifi_ssid||!cfg.wifi_pass_set);
      if(n==="web_pass")needed=!!data.web_user&&(data.web_user!==cfg.web_user||!cfg.web_pass_set);
      if(needed||had[n])ask.push({f:f,needed:needed});
      // An open network: a stored password would be used for it, and after the restart it could only be removed
      // through the setup hotspot, so the restore removes it.
      if(n==="wifi_pass"&&had.wifi_pass===false&&cfg.wifi_pass_set&&data.wifi_ssid&&data.wifi_ssid!==cfg.wifi_ssid){
        clearWifi=true;
        changes.push({text:title(f)+": removed, the network in the backup has none",marked:true});
      }
      return;
    }
    // GET /api/config leaves the addresses out without a fixed address; the description names the kept ones.
    var was=f.type==="ip"?schema.stored[n]||"":stored(f);
    if(to===undefined||to===(f.type==="ip"&&merged.static_ip!=="1"?stored(f):was))return;
    // An empty address changes nothing without a fixed address, and is filled in when it is switched on.
    if(f.type==="ip"&&to===""&&(merged.static_ip!=="1"||!cfg.static_ip))return;
    changes.push({text:title(f)+": "+display(f,was)+" \u2192 "+display(f,to),marked:!!MARKED[n]});
  });
  if(data.static_ip==="0")notes.push("The backup was made with the router assigning the address, so it carries no addresses. Fixed addresses stored here stay stored.");
  if(merged.static_ip==="1"&&!merged.ip)merged.ip=schema.stored.ip||schema.live.ip||"";
  return {changes:changes,ask:ask,notes:notes,clearWifi:clearWifi,where:where(merged)};
}
function restored(body,j,address){
  if(!j.reboot)return stayed(j,"Restored");
  Object.keys(body).forEach(function(k){remember(k,body[k])});
  build();
  outcome("Restored. The dongle restarts now. Open ",true,address,RESTARTS);
}
function offer(backup){
  var p=plan(backup),extra=[],inputs=[],ack=null;
  // A password that is only offered, and stays stored if left empty, is no reason to restore.
  if(!p.changes.length&&!p.ask.some(function(a){return a.needed})){
    MSB.say($("actmsg"),["Nothing to restore: the backup matches the stored settings."].concat(p.notes).join(" "),true);return;
  }
  var list=el("ul","changes");
  p.changes.forEach(function(c){list.appendChild(el("li",c.marked?"marked":null,c.text))});
  extra.push(list);
  if(p.ask.length){
    extra.push(el("p",null,"A backup holds no passwords. One that is left empty here is not restored: the dongle keeps what it has stored for it."));
    p.ask.forEach(function(a){
      var lab=el("label","pw",title(a.f)+(a.needed?" (needed)":" (optional)")),i=el("input");
      i.type="password";i.id="r-"+a.f.name;i.autocomplete="new-password";if(a.f.maxlength)i.maxLength=a.f.maxlength;
      lab.appendChild(i);extra.push(lab);inputs.push({a:a,i:i});
    });
  }
  p.notes.forEach(function(n){extra.push(el("p",null,n))});
  extra.push(el("p",null,"Address of the dongle afterwards: "+p.where));
  extra.push(el("p",null,"If it cannot join the Wi-Fi, it opens its setup hotspot."));
  if(p.changes.some(function(c){return c.marked})||p.ask.some(function(a){return a.needed})){
    var l=el("label","ack");ack=el("input");ack.type="checkbox";ack.id="r-ack";l.appendChild(ack);
    l.appendChild(document.createTextNode(" I have checked the marked changes: a wrong one can make the dongle unreachable."));
    extra.push(l);
  }
  var unsaved=diff().length,n=p.changes.length;
  MSB.ask($("confirm"),{
    text:"Restoring this backup changes "+(n===1?"1 setting":n+" settings")+"."+
      (unsaved?" The unsaved changes on this page are lost.":""),
    extra:extra,yes:"Restore these settings",back:$("restorefile"),
    check:function(){
      var miss=inputs.filter(function(x){return x.a.needed&&!x.i.value})[0];
      if(miss)return "Enter the password: "+title(miss.a.f)+".";
      // A typed password the dongle would refuse is caught here, while the box and what was typed are still there.
      var bad=inputs.map(function(x){var m=x.i.value?check(x.a.f,x.i.value):"";return m&&title(x.a.f)+": "+m})
        .filter(Boolean)[0];
      if(bad)return bad;
      return ack&&!ack.checked?"Tick the box to confirm the marked changes.":"";
    },
    run:function(){
      var body={};Object.keys(backup.data).forEach(function(k){body[k]=backup.data[k]});
      inputs.forEach(function(x){if(x.i.value)body[x.a.f.name]=x.i.value});
      if(p.clearWifi)body.wifi_pass_clear="1";
      post(JSON.stringify(body),"application/json").then(function(j){return restored(body,j,p.where)})
        .catch(function(e){outcome(e.lost?LOST:"Not restored: "+e.message,false)});
    }
  });
}
function restore(file){
  var m=$("actmsg");MSB.say(m,"");$("confirm").hidden=true;
  if(!file)return;
  if(!schema||!cfg){MSB.say(m,"The settings could not be loaded, so a backup cannot be checked.");return}
  if(file.size>MAXFILE){MSB.say(m,"The file is larger than 8 KB, so it is not a settings backup.");return}
  file.text().then(function(text){offer(parseBackup(text))}).catch(function(e){MSB.say(m,e.message)});
}

/* ---------- cloud ---------- */
// The document of GET /api/cloud, the timer of its next reading, and what waits behind the web password popup.
var cloud=null,timer=0,pending=null;
function readCloud(){return get("/api/cloud").then(showCloud,function(){later()})}
function later(){
  clearTimeout(timer);
  // While a line waits or the link is on, its state changes by itself.
  if(cloud&&(cloud.on||cloud.linking))timer=setTimeout(readCloud,cloud.linking?3000:10000);
}
function serverName(){return cloud.server+" ("+(cloud.source==="own"?"a server entered on this dongle":"public server")+")"}
// What the dongle and the server sent is shown as text only.
function showCloud(c){
  if(typeof c.on!=="boolean")return;
  cloud=c;$("cloud").hidden=false;
  $("c-server").textContent=c.server?"Server: "+serverName():"No server chosen.";
  $("c-state").textContent=c.status;
  $("c-account").textContent=c.linked?("Linked"+(c.account?" to "+c.account:"")):"Not linked";
  $("c-cancel").hidden=!c.linking;
  // The status line may say the same as the last failure: it is then shown once.
  MSB.say($("c-fail"),c.last_error===c.status?"":c.last_error);
  $("c-on").textContent=c.on?"Turn off":"Turn on";
  later();
}
function cloudDo(action,line){
  var p=new URLSearchParams();p.append("action",action);if(line)p.append("line",line);
  MSB.say($("c-msg"),"");
  return MSB.post("/api/cloud",p.toString(),"application/x-www-form-urlencoded").then(function(c){
    if(line)$("c-line").value="";
    showCloud(c);
  }).catch(function(e){MSB.say($("c-msg"),e.message);return readCloud()});
}
function hasPassword(){return !!(cfg&&cfg.web_user&&cfg.web_pass_set)}
// Without a web password, turning the link on opens the popup first.
function guarded(go){
  if(hasPassword())return go();
  pending=go;$("c-pass").showModal();
}
$("c-nopass").onclick=function(){$("c-pass").close();pending()};
$("c-setpass").onclick=function(){$("c-pass").close();if(rows.web_user)rows.web_user.ctl.focus()};
$("c-on").onclick=function(){
  if(cloud.on)cloudDo("off");else guarded(function(){cloudDo("on")});
};
// Asks before linking: the line decides which server, and whose account, gets control of the unit.
$("c-use").onclick=function(){
  var line=$("c-line").value.trim();if(!line)return;
  var part=line.split(";");
  // Anything else is not a link line: the dongle says why.
  if(part[0]!=="msb2"||!part[1])return cloudDo("link",line);
  var text="Link this dongle to "+part[1]+"?";
  if(cloud.linked){
    if(cloud.account&&cloud.server!==part[1])text+=" It is linked to "+cloud.account+" at "+cloud.server+" now.";
    text+=" The link is down while this line waits, up to 30 minutes; Cancel linking brings it back.";
  }
  var extra=hasPassword()?[]:[el("p",null,"Anyone on your network can open this page and link the dongle elsewhere; set a web password under Settings to prevent it.")];
  MSB.ask($("c-confirm"),{text:text,extra:extra,yes:"Link",back:$("c-use"),run:function(){cloudDo("link",line)}});
};
$("c-cancel").onclick=function(){cloudDo("cancel")};
$("c-forget").onclick=function(){cloudDo("forget")};

// The description first, then the values: the dongle serves one request at a time.
function load(){
  return get("/api/v1/settings").then(function(s){
    schema=s;return get("/api/config");
  }).then(function(c){
    cfg=c;
    var notes=[];
    if(schema.safe_defaults)notes.push("The dongle runs on its built-in defaults after repeated crashes. These fields show the stored settings; changes are saved and used after the next normal start.");
    notes=notes.concat(schema.pins_ignored);
    var b=$("banner");b.hidden=!notes.length;b.textContent=notes.join(" ");
    build();
  });
}
$("form").addEventListener("submit",save);
$("undo").onclick=function(){result=null;build()};
$("dismiss").onclick=function(){result=null;drawBar()};
$("restorefile").onchange=function(){var file=this.files[0];this.value="";restore(file)};
MSB.maintenance(function(s){return s},function(){
  var n=diff().length;return n?" The unsaved changes on this page ("+n+") are lost.":"";
});
// The backup's file name is the dongle's name. It changes while the page is open (a save, a restore, a rename after
// protocol detection), so it is read behind the settings and again when the link is used: that click waits for it and
// then clicks the link itself. Without an answer the backup keeps the name read before.
function readName(){return get("/api/v1/info").then(function(i){MSB.backupName(i.name)},function(){})}
var named=false;
$("backup").onclick=function(e){
  if(named){named=false;return}
  e.preventDefault();
  readName().then(function(){named=true;$("backup").click()});
};
load().catch(function(e){var b=$("banner");b.hidden=false;b.className="banner bad";b.textContent="Settings could not be loaded. "+e.message})
  .then(readName).then(readCloud);
})();
