// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The update page: checks the chosen file against the free space, uploads it to POST /update and shows the result;
// below it the version, the copyright and the library notice.
(function(){
"use strict";
var $=MSB.$,get=MSB.get;
var info=null,file=null,infoError="";  // infoError: why the details below could not be read
function kb(n){return Math.round(n/1024)+" KB"}
function say(s,bad){MSB.say($("msg"),s,!bad)}
function pick(f){
  file=null;$("install").disabled=true;say("");
  if(!f)return;
  var gz=/\.gz$/i.test(f.name),free=info&&info.update_free;
  $("droptext").textContent=f.name+", "+kb(f.size);
  if(!gz&&!/\.bin$/i.test(f.name)){say("This is not a firmware file. Choose firmware.bin.gz.",true);return}
  if(free&&f.size>free){say("The file is "+kb(f.size)+" and the dongle has room for "+kb(free)+". Use firmware.bin.gz, not firmware.bin.",true);return}
  file=f;$("install").disabled=false;
  say(infoError,true);  // the size was not checked here
}
function install(){
  if(!file)return;$("install").disabled=true;$("bar").hidden=false;say("Uploading");
  var fd=new FormData();fd.append("firmware",file,file.name);
  var x=new XMLHttpRequest();x.open("POST","/update");
  x.upload.onprogress=function(e){if(e.lengthComputable){$("barfill").style.width=(e.loaded/e.total*100)+"%";if(e.loaded===e.total)say("Checking the image")}};
  x.onload=function(){var j={};try{j=JSON.parse(x.responseText)}catch(_){}
    if(x.status===200&&j.ok){say("Installed. The dongle restarts now; this page reloads in 20 seconds.");setTimeout(function(){location.href="/"},20000)}
    else{say("Not installed: "+(j.error||("the dongle answered "+x.status))+". The running firmware stays.",true);$("install").disabled=false}};
  x.onerror=function(){say("The upload broke off. The running firmware stays. Try again.",true);$("install").disabled=false};
  x.send(fd);
}
var d=$("drop");
["dragenter","dragover"].forEach(function(e){d.addEventListener(e,function(v){v.preventDefault();d.classList.add("over")})});
["dragleave","drop"].forEach(function(e){d.addEventListener(e,function(v){v.preventDefault();d.classList.remove("over")})});
d.addEventListener("drop",function(e){pick(e.dataTransfer.files[0])});
$("file").onchange=function(){pick(this.files[0])};
$("install").onclick=install;
// The About box, filled anew whenever the version changes (also by the online card of the signed builds). The size for
// pick() and the line under the file field are set only from a status that names the free space; the short one during an
// online check or install does not.
MSB.about=function(i){
  var rows=[["Version",i.firmware],["Build",i.build_id],["Device",i.name],
    ["Sketch size",i.sketch_size?kb(i.sketch_size):""],["Flash chip",i.flash_size?kb(i.flash_size):""]];
  var dl=$("about");dl.textContent="";
  rows.forEach(function(r){var t=document.createElement("dt"),v=document.createElement("dd");t.textContent=r[0];v.textContent=r[1]||"";dl.appendChild(t);dl.appendChild(v)});
  $("copy").textContent=i.copyright||"";$("lib").textContent=i.library_notice||"";
  if(i.update_free){info=i;
    $("space").textContent="Room for "+kb(i.update_free)+".";}
};
get("/api/v1/info").then(function(i){
  MSB.about(i);
}).catch(function(){
  infoError="The dongle's details could not be read, so the file size is not checked here. The dongle still checks the file.";
  say(infoError,true);
});
})();
