// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Sign-up: name, address and password give a link line; the account is made when a dongle links with it.
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var KEY = "msb-signup";
  var busy = false;   // one submission while its answer is out
  var current = "";   // the claim the page follows: one that was given up is not told
  var open = false;   // the administrator's sign-up switch

  $("operator").textContent = "This server is run by whoever operates " + window.location.hostname + ".";

  function form() {
    busy = false;
    $("submit").disabled = false;
    $("form").hidden = !open;
    $("closed").hidden = open;
    $("linkcard").hidden = true;
  }

  function wait(claim) {
    current = claim.ref;
    $("form").hidden = true;
    $("closed").hidden = true;
    $("linkcard").hidden = false;
    MSB.linkLine($("line"), claim.line);
    var told = "";   // why the last try did not link, as shown
    MSB.follow(claim.ref, function (state, text) {
      if (claim.ref !== current) return;
      current = "";
      MSB.keep(KEY, null);
      if (state === "done") {
        MSB.send("POST", "claims/" + claim.ref + "/session").then(function (reply) {
          window.location.assign(reply.status === 200 ? "dongles.html" : "signin.html#new");
        });
        return;
      }
      form();
      MSB.banner($("error"), text);
    }, function (text) {
      if (claim.ref !== current || (text || "") === told) return;
      told = text || "";
      MSB.banner($("error"), told);
    });
  }

  // "Start again": the waiting line is given up and the form is back.
  $("again").addEventListener("click", function () {
    var ref = current;
    if (!ref) return;
    MSB.send("DELETE", "claims/" + ref).then(function (reply) {
      if (ref !== current) return;
      // 404: the line has ended already.
      if (reply.status !== 200 && reply.status !== 404) { MSB.banner($("error"), MSB.errorText(reply)); return; }
      current = "";
      MSB.keep(KEY, null);
      form();
      MSB.banner($("error"), "");
    });
  });

  MSB.session().then(function (reply) {
    if (reply.data.user) { window.location.replace("dongles.html"); return; }
    open = !!reply.data.signup_open;
    var claim = MSB.kept(KEY);
    if (claim) wait(claim);
    else form();
  });

  $("form").addEventListener("submit", function (event) {
    event.preventDefault();
    if (busy) return;
    busy = true;
    $("submit").disabled = true;
    MSB.banner($("error"), "");
    MSB.send("POST", "claims", {
      user: $("user").value.trim(), email: $("email").value.trim(), password: $("password").value
    }).then(function (reply) {
      if (reply.status !== 200) { form(); MSB.banner($("error"), MSB.errorText(reply)); return; }
      var claim = { ref: reply.data.ref, line: reply.data.line };
      MSB.keep(KEY, claim);
      wait(claim);
    });
  });
})();
