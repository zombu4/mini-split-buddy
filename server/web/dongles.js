// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The list of the account's dongles, and "Add a dongle" with a link line.
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var KEY = "msb-add";
  var NAME_TRIES = 10;   // how often the new dongle's name is asked for before it is announced without one
  var current = "";      // the claim the page follows: an older one that ends is not told
  var busy = false;
  var told = "";         // why the last try did not link, as shown
  var user = "";         // who is signed in: a kept line belongs to one account
  var unit = "F";        // the account's unit of temperature
  var loadFailed = false;   // the banner that shows came from load()

  function warn(text, retry) {
    loadFailed = false;
    MSB.banner($("error"), text, retry);
  }

  function said(text) { $("said").textContent = text; $("said").hidden = !text; }

  // The dongle says its name after it has linked: ask for a moment before doing without it.
  function announce(ref, data, tries) {
    if (data.name || tries >= NAME_TRIES) {
      said(data.name ? data.name + " is linked" : "Your dongle is linked");
      load();
      return;
    }
    window.setTimeout(function () {
      MSB.get("claims/" + ref).then(function (reply) {
        announce(ref, reply.status === 200 ? reply.data : data, reply.status === 200 ? tries + 1 : NAME_TRIES);
      });
    }, 2000);
  }

  function wait(claim) {
    current = claim.ref;
    told = "";
    $("addcard").hidden = false;
    $("waiting").hidden = false;
    MSB.linkLine($("line"), claim.line);
    MSB.follow(claim.ref, function (state, text, data) {
      if (claim.ref !== current) return;
      current = told = "";
      MSB.keep(KEY, null);
      $("waiting").hidden = true;
      MSB.clear($("line"));
      if (state !== "done") { warn(text); return; }
      $("addcard").hidden = true;
      announce(claim.ref, data, 0);
    }, function (text) {
      if (claim.ref !== current || (text || "") === told) return;
      told = text || "";
      warn(told);
    });
  }

  function newLine() {
    if (busy) return;
    busy = true;
    $("submit").disabled = true;
    said("");
    warn("");
    MSB.send("POST", "claims", {}).then(function (reply) {
      busy = false;
      $("submit").disabled = false;
      if (reply.status !== 200) { warn(MSB.errorText(reply)); return; }
      var claim = { ref: reply.data.ref, line: reply.data.line, user: user };
      MSB.keep(KEY, claim);
      wait(claim);
    });
  }

  // "Add": the waiting line where there is one, else a new one.
  function openAdd() {
    $("addcard").hidden = false;
    if (!current) newLine();
  }

  function emptyState() {
    var card = MSB.el("div", "card empty");
    var circle = MSB.add(MSB.el("span", "circle"), MSB.icon("unit"));
    var button = MSB.el("button", "primary", "Add a dongle");
    button.addEventListener("click", openAdd);
    return MSB.add(card, circle, MSB.el("h3", "", "No dongles yet"),
      MSB.el("p", "note", "Press Add a dongle, then paste the line it shows into your dongle's settings page."), button);
  }

  function card(dongle) {
    var link = MSB.el("a", "card press");
    link.href = "dongle.html?ref=" + encodeURIComponent(dongle.ref);
    var head = MSB.add(MSB.el("div", "row"), MSB.el("h3", "", dongle.name || "Unnamed dongle"), MSB.pill(dongle.status));
    var room = TEMP.reading(dongle.room, unit);
    var line = MSB.add(MSB.el("div", "row"), MSB.el("span", "number", room), MSB.el("span", "note", dongle.mode || ""));
    return MSB.add(link, head, line);
  }

  var newest = 0;        // the newest notice shown

  function loadNotices() {
    MSB.get("notices").then(function (reply) {
      if (reply.status !== 200) return;
      var unread = reply.data.notices.filter(function (n) { return !n.seen; });
      var list = MSB.clear($("notes"));
      newest = 0;
      unread.forEach(function (n) {
        if (n.id > newest) newest = n.id;
        list.appendChild(MSB.el("p", "", new Date(n.at * 1000).toLocaleString() + " \u00B7 " + n.text));
      });
      $("notecard").hidden = !unread.length;
    });
  }

  function load() {
    loadNotices();
    MSB.get("dongles").then(function (reply) {
      if (reply.status === 401) { window.location.replace("signin.html"); return; }
      if (reply.status !== 200) { warn(MSB.errorText(reply), load); loadFailed = true; return; }
      if (loadFailed) warn("");
      var list = MSB.clear($("list"));
      if (!reply.data.dongles.length) list.appendChild(emptyState());
      reply.data.dongles.forEach(function (dongle) { list.appendChild(card(dongle)); });
    });
  }

  MSB.session().then(function (reply) {
    if (!reply.data.user) { window.location.replace("signin.html"); return; }
    user = reply.data.user;
    unit = TEMP.unit(reply.data.unit);
    var claim = MSB.kept(KEY);
    // Another account in the same tab is not shown the line: pasting it would give an unlinked dongle to its maker.
    if (claim && claim.user !== user) MSB.keep(KEY, claim = null);
    if (claim) wait(claim);
    PUSH.renew(user);
    load();
  });
  $("dismiss").addEventListener("click", function () {
    MSB.send("POST", "notices/seen", { up_to: newest }).then(function (reply) {
      if (reply.status === 200) $("notecard").hidden = true;
      else warn(MSB.errorText(reply));
    });
  });
  $("add").addEventListener("click", openAdd);
  $("addcard").addEventListener("submit", function (event) {
    event.preventDefault();
    newLine();
  });
  window.setInterval(load, 15000);
})();
