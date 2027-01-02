// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Asking for a password reset, and the two pages a mailed link opens. The token stands after "#".
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var found = /^#(reset|confirm)=([0-9a-f]{64})$/.exec(window.location.hash);

  function finished(text) {
    $("ask").hidden = $("set").hidden = $("confirm").hidden = true;
    MSB.banner($("error"), "");
    $("done").textContent = text;
    $("done").hidden = false;
  }
  function submit(form, path, body, text) {
    var busy = false;
    $(form).addEventListener("submit", function (event) {
      event.preventDefault();
      if (busy) return;
      var values = body();
      if (!values) return;
      busy = true;
      MSB.send("POST", path, values).then(function (reply) {
        busy = false;
        if (reply.status === 200) finished(text);
        else if (reply.data.error === "reset_unavailable") { $(form).hidden = true; $("unavailable").hidden = false; }
        else MSB.banner($("error"), MSB.errorText(reply));
      });
    });
  }

  if (found && found[1] === "reset") {
    MSB.session().then(function () { $("set").hidden = false; });
    submit("set", "reset/" + found[2], function () {
      if ($("first").value !== $("second").value) {
        MSB.banner($("error"), "the two passwords differ");
        return null;
      }
      return { password: $("first").value };
    }, "Your password is set. Sign in with it.");
  } else if (found) {
    MSB.session().then(function () { $("confirm").hidden = false; });
    submit("confirm", "confirm/" + found[2], function () { return {}; }, "The address is confirmed.");
  } else {
    MSB.session().then(function (reply) {
      $("ask").hidden = !reply.data.reset_available;
      $("unavailable").hidden = !!reply.data.reset_available;
    });
    submit("ask", "reset", function () { return { email: $("email").value.trim() }; },
      "If that address has an account, a mail is on its way.");
  }
})();
