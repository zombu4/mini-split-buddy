// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The account page; for the administrator also notices, accounts, blocked dongles and the audit list.
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var users = {};       // account id -> user name, from the list shown
  var after = 0;        // last account id shown
  var oldest = null;    // last audit id shown
  var unit = "F";       // the unit of temperature the server has
  var signup = false;   // whether sign-up is open
  var totp = false;     // whether the second factor is on

  function said(text) { $("said").textContent = text; $("said").hidden = !text; }
  function problem(reply) {
    // Too many wrong passwords end this sign-in.
    if (reply.status === 401) { window.location.replace("signin.html"); return; }
    said("");
    MSB.banner($("error"), MSB.errorText(reply));
  }
  function change(method, path, body, then) {
    MSB.banner($("error"), "");
    MSB.send(method, path, body).then(function (reply) {
      if (reply.status === 200) then(reply.data);
      else problem(reply);
    });
  }
  function button(text, action) {
    var b = MSB.el("button", "second", text);
    b.type = "button";
    b.addEventListener("click", action);
    return b;
  }
  function when(seconds) { return seconds ? new Date(seconds * 1000).toLocaleString() : "never"; }

  function loadAccount() {
    MSB.get("account").then(function (reply) {
      if (reply.status === 401) { window.location.replace("signin.html"); return; }
      if (reply.status !== 200) { MSB.banner($("error"), MSB.errorText(reply), loadAccount); return; }
      var a = reply.data;
      $("who").textContent = a.user;
      $("address").textContent = a.pending_email ? a.email + " (waiting for " + a.pending_email + ")" : a.email;
      $("unconfirmed").hidden = a.confirmed;
      $("resend").hidden = !a.mail || (a.confirmed && !a.pending_email);
      $("delete").hidden = a.admin;
      $("unit").value = unit = a.unit === "C" ? "C" : "F";
      if (a.admin) showTotp(!!a.totp);
    });
  }

  function showTotp(on) {
    totp = on;
    $("totpnote").textContent = on ? "On: signing in asks for a code." :
      "Off: your password alone opens this account. Turn the second factor on.";
    $("totpstart").hidden = on;
    $("totpoff").hidden = !on;
    $("totpcode").hidden = $("totpcodelabel").hidden = !on;
    $("totpsetup").hidden = $("totpconfirm").hidden = true;
    $("totpcode").value = "";
  }

  function showSignup() {
    $("signupstate").textContent = signup ? "Open: anybody can make an account with a dongle." :
      "Closed: nobody can make a new account.";
    $("signupswitch").textContent = signup ? "Close sign-up" : "Open sign-up";
  }

  function auditText(r) {
    if (r.action === "signup_on") return "opened sign-up";
    if (r.action === "signup_off") return "closed sign-up";
    if (r.action === "release") return "released a dongle of " + r.target;
    return r.action + " \u00B7 " + r.target + " (dongles " + r.dongles + ")";
  }

  function loadTokens() {
    MSB.get("tokens").then(function (reply) {
      if (reply.status !== 200) return;
      var list = MSB.clear($("tokens"));
      if (!reply.data.tokens.length) list.appendChild(MSB.el("p", "note", "No app is signed in."));
      reply.data.tokens.forEach(function (t) {
        var row = MSB.add(MSB.el("div", "row"), MSB.el("span", "", t.name + ", last used " + when(t.last_used)));
        row.appendChild(button("Revoke", function () { change("DELETE", "tokens/" + t.id, {}, loadTokens); }));
        list.appendChild(row);
      });
    });
  }

  function accountRow(a) {
    users[a.id] = a.user;
    var text = a.user + " \u00B7 " + a.email + " \u00B7 dongles " + a.dongles + (a.blocked ? ", blocked " + a.blocked : "") +
      (a.disabled ? " \u00B7 disabled" : "") + (a.admin ? " \u00B7 administrator" : "");
    var row = MSB.add(MSB.el("div", "row"), MSB.el("span", "", text));
    if (!a.admin) {
      var verb = a.disabled ? "enable" : "disable";
      row.appendChild(button(a.disabled ? "Enable" : "Disable", function () {
        change("POST", "admin/accounts/" + a.id + "/" + verb, {}, reloadAdmin);
      }));
      row.appendChild(button("Delete", function () {
        if (!window.confirm("Delete the account " + a.user + " and its dongles?")) return;
        change("DELETE", "admin/accounts/" + a.id, { password: $("adminpassword").value }, reloadAdmin);
      }));
    }
    return row;
  }

  function loadAccounts() {
    MSB.get("admin/accounts?after=" + after).then(function (reply) {
      if (reply.status !== 200) { problem(reply); return; }
      reply.data.accounts.forEach(function (a) { $("accounts").appendChild(accountRow(a)); after = a.id; });
      $("moreaccounts").hidden = !reply.data.next;
      loadBlocked();
    });
  }

  function loadBlocked() {
    MSB.get("admin/blocked").then(function (reply) {
      if (reply.status !== 200) return;
      var list = MSB.clear($("blocked"));
      if (!reply.data.length) list.appendChild(MSB.el("p", "note", "No dongle is blocked."));
      reply.data.forEach(function (b) {
        var who = users[b.account] || "account " + b.account;
        var row = MSB.add(MSB.el("div", "row"),
          MSB.el("span", "", who + " \u00B7 " + (b.until === null ? "until unblocked" : "until " + when(b.until))));
        row.appendChild(button("Unblock", function () {
          change("POST", "admin/blocked/" + b.ref + "/unblock", {}, reloadAdmin);
        }));
        list.appendChild(row);
      });
    });
  }

  function loadAudit() {
    MSB.get("admin/audit" + (oldest === null ? "" : "?before=" + oldest)).then(function (reply) {
      if (reply.status !== 200) return;
      var rows = reply.data;
      rows.forEach(function (r) {
        $("audit").appendChild(MSB.el("p", "note", when(r.time) + " \u00B7 " + r.admin + " \u00B7 " + auditText(r) +
          " \u00B7 " + r.address));
        oldest = r.id;
      });
      $("older").hidden = rows.length < 50;
    });
  }

  function reloadAdmin() {
    after = 0;
    oldest = null;
    MSB.clear($("accounts"));
    MSB.clear($("audit"));
    loadAccounts();
    loadAudit();
  }

  // ---- time, place and notices
  var me = "";              // who is signed in
  var switches = { web: false, push: false, mail: false };

  function pressed(id, on) { $(id).setAttribute("aria-pressed", on ? "true" : "false"); }
  function browserZone() {
    try { return Intl.DateTimeFormat().resolvedOptions().timeZone || ""; } catch (e) { return ""; }
  }
  function coordinate(id) { var v = $(id).value.trim(); return v === "" ? null : Number(v); }

  function loadSettings() {
    MSB.get("automation-settings").then(function (reply) {
      if (reply.status !== 200) return;
      var s = reply.data;
      $("zone").value = s.timezone || browserZone();
      $("zonenote").hidden = !!s.timezone || !$("zone").value;
      $("latitude").value = s.latitude === null ? "" : String(s.latitude);
      $("longitude").value = s.longitude === null ? "" : String(s.longitude);
      ["web", "push", "mail"].forEach(function (c) {
        switches[c] = !!s["notify_" + c];
        pressed("notify_" + c, switches[c]);
      });
      $("notify_mail").disabled = !s.mail_available;
      $("mailnote").hidden = s.mail_available && s.mail_confirmed;
      $("mailnote").textContent = !s.mail_available ? "Mail is not set up on this server." :
        "Mail goes only to a confirmed address.";
    });
  }

  function loadSubscriptions() {
    MSB.get("push/subscriptions").then(function (reply) {
      if (reply.status !== 200) return;
      var list = MSB.clear($("subscriptions"));
      reply.data.subscriptions.forEach(function (s) {
        var row = MSB.add(MSB.el("div", "row"),
          MSB.el("span", "", (s["this"] ? "This browser" : "A device") + " \u00B7 " + s.service + " \u00B7 since " + when(s.created)));
        row.appendChild(button("Remove", function () {
          change("DELETE", "push/subscriptions", { id: s.id }, function () {
            if (s["this"]) PUSH.forget();
            loadSubscriptions();
          });
        }));
        list.appendChild(row);
      });
    });
  }

  ["web", "push", "mail"].forEach(function (c) {
    $("notify_" + c).addEventListener("click", function () {
      var body = {};
      body["notify_" + c] = !switches[c];
      change("PATCH", "automation-settings", body, loadSettings);
    });
  });
  $("timeplace").addEventListener("submit", function (event) {
    event.preventDefault();
    change("PATCH", "automation-settings",
      { timezone: $("zone").value.trim() || null, latitude: coordinate("latitude"), longitude: coordinate("longitude") },
      function () { said("Saved."); loadSettings(); });
  });
  $("locate").addEventListener("click", function () {
    if (typeof navigator === "undefined" || !navigator.geolocation) { said("This browser cannot tell its location."); return; }
    navigator.geolocation.getCurrentPosition(function (position) {
      $("latitude").value = position.coords.latitude.toFixed(3);
      $("longitude").value = position.coords.longitude.toFixed(3);
      said("Press Save to keep this place.");
    }, function () { said("The location was not given."); });
  });
  $("allowpush").addEventListener("click", function () {
    PUSH.allow(me).then(function (problemText) {
      loadSubscriptions();
      if (problemText) { said(problemText); return; }
      // Allowing a device also switches the account's Push on.
      change("PATCH", "automation-settings", { notify_push: true }, function () {
        said("This device gets push notices.");
        loadSettings();
      });
    });
  });
  $("testpush").addEventListener("click", function () {
    change("POST", "push/test", {}, function (data) {
      said(data.sent ? "Test sent to " + data.sent + " device(s)." : "No device took the test.");
      loadSubscriptions();
    });
  });

  MSB.session().then(function (reply) {
    if (!reply.data.user) { window.location.replace("signin.html"); return; }
    me = reply.data.user;
    loadAccount();
    loadTokens();
    loadSettings();
    PUSH.renew(me).then(loadSubscriptions);
    if (!reply.data.admin) return;
    var notices = MSB.clear($("notices"));
    (reply.data.notices || []).forEach(function (n) {
      notices.appendChild(MSB.add(MSB.el("div", "card banner"), MSB.icon("warning"), MSB.el("p", "", n.text)));
    });
    $("admin").hidden = false;
    signup = !!reply.data.signup_open;
    showSignup();
    reloadAdmin();
  });

  $("unit").addEventListener("change", function () {
    var chosen = $("unit").value;
    MSB.banner($("error"), "");
    MSB.send("PATCH", "preferences", { unit: chosen }).then(function (reply) {
      if (reply.status === 200) { unit = chosen; said("Saved."); return; }
      $("unit").value = unit;
      problem(reply);
    });
  });
  $("signupswitch").addEventListener("click", function () {
    change("PUT", "admin/signup", { open: !signup }, function (data) {
      signup = !!data.open;
      showSignup();
      reloadAdmin();
    });
  });
  $("totpstart").addEventListener("click", function () {
    change("POST", "admin/totp/start", { password: $("totppassword").value }, function (data) {
      $("totppassword").value = "";
      $("totpsecret").textContent = data.secret;
      $("totplink").href = data.link;
      $("totpstart").hidden = true;
      $("totpsetup").hidden = $("totpconfirm").hidden = false;
      $("totpcode").hidden = $("totpcodelabel").hidden = false;
    });
  });
  $("totpconfirm").addEventListener("click", function () {
    change("POST", "admin/totp/confirm", { code: $("totpcode").value.trim() }, function (data) {
      var list = MSB.clear($("recoverycodes"));
      data.recovery.forEach(function (code) { list.appendChild(MSB.el("code", "line", code)); });
      $("recovery").hidden = false;
      $("totpsecret").textContent = "";
      $("totplink").href = "";
      showTotp(true);
      loadTokens();
    });
  });
  $("totpoff").addEventListener("click", function () {
    change("POST", "admin/totp/off", { password: $("totppassword").value, code: $("totpcode").value.trim() }, function () {
      $("totppassword").value = "";
      $("recovery").hidden = true;
      MSB.clear($("recoverycodes"));
      showTotp(false);
    });
  });
  $("moreaccounts").addEventListener("click", loadAccounts);
  $("older").addEventListener("click", loadAudit);
  $("resend").addEventListener("click", function () {
    change("POST", "account/confirm", {}, function () { said("The confirmation is on its way."); });
  });
  $("mail").addEventListener("submit", function (event) {
    event.preventDefault();
    change("PATCH", "account", { email: $("newemail").value.trim(), password: $("mailpassword").value }, function (data) {
      said(data.email === "pending" ? "Open the link sent to the new address." : "The address is changed.");
      $("newemail").value = $("mailpassword").value = "";
      loadAccount();
    });
  });
  $("secret").addEventListener("submit", function (event) {
    event.preventDefault();
    change("PATCH", "account", { password: $("oldpassword").value, new_password: $("newpassword").value }, function () {
      said("The password is changed. Other sessions and app tokens have ended.");
      $("oldpassword").value = $("newpassword").value = "";
      loadTokens();
    });
  });
  $("delete").addEventListener("submit", function (event) {
    event.preventDefault();
    if (!window.confirm("Delete your account and its dongles?")) return;
    change("DELETE", "account", { password: $("deletepassword").value }, function () {
      window.location.assign("signin.html");
    });
  });
})();
