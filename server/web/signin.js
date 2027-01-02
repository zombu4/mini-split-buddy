// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var busy = false;

  $("made").hidden = window.location.hash !== "#new";
  function check() {
    MSB.session().then(function (reply) {
      if (reply.data.user) { window.location.replace("dongles.html"); return; }
      $("forgot").hidden = !reply.data.reset_available;
      $("noreset").hidden = !!reply.data.reset_available;
      $("signup").hidden = !reply.data.signup_open;
    });
  }
  check();
  // A page brought back by the back button runs no script again: ask the server once more.
  window.addEventListener("pageshow", function (event) { if (event.persisted) check(); });

  $("form").addEventListener("submit", function (event) {
    event.preventDefault();
    if (busy) return;
    busy = true;
    $("submit").disabled = true;
    MSB.banner($("error"), "");
    var body = { user: $("user").value.trim(), password: $("password").value };
    if (!$("code").hidden) body.code = $("code").value.trim();
    MSB.send("POST", "session", body).then(function (reply) {
      busy = false;
      $("submit").disabled = false;
      if (reply.status === 200) { window.location.assign("dongles.html"); return; }
      // The account has a second factor: the field for its code appears.
      if (reply.data.error === "code_needed") {
        $("code").hidden = $("codelabel").hidden = false;
        return;
      }
      MSB.banner($("error"), MSB.errorText(reply));
    });
  });
})();
