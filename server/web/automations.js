// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The automations of one dongle. Everything from the server goes on the page as text. Temperatures are shown in the
// account's unit and sent in degrees Celsius.
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var found = /[?&]ref=([0-9a-f]{16})(&|$)/.exec(window.location.search);
  if (!found) { window.location.replace("dongles.html"); return; }
  var ref = found[1];
  var base = "dongles/" + ref + "/";
  var unit = "F";
  var data = null;          // the last reply of GET automations
  var editing = null;       // the id of the rule in the editor, null for a new one
  var trigger = "time";
  var days = [0, 1, 2, 3, 4, 5, 6], pairDays = [0, 1, 2, 3, 4, 5, 6];
  var tell = false, channels = [], selfClean = false;

  var DAY_NAMES = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"];
  var TRIGGERS = [["time", "Time"], ["sun", "Sunrise or sunset"], ["room", "Room temperature"], ["clean", "Self clean"],
    ["filter", "Filter"]];
  var CHANNELS = [["web", "Website"], ["push", "Push"], ["mail", "E-mail"]];
  var FLAGS = ["eco", "turbo", "sleep"];

  function said(text) { $("said").textContent = text; $("said").hidden = !text; }
  function warn(text) { MSB.banner($("error"), text); }
  function problem(reply) {
    if (reply.status === 401) { window.location.replace("signin.html"); return; }
    said("");
    warn(MSB.errorText(reply));
  }
  function change(method, path, body, then) {
    warn("");
    MSB.send(method, path, body).then(function (reply) {
      if (reply.status === 200) then(reply.data);
      else problem(reply);
    });
  }
  function button(text, action, className) {
    var b = MSB.el("button", className || "second", text);
    b.type = "button";
    b.addEventListener("click", action);
    return b;
  }
  function tile(text, on, action) {
    var b = button(text, action, "tile");
    b.setAttribute("aria-pressed", on ? "true" : "false");
    return b;
  }
  function when(seconds) { return new Date(seconds * 1000).toLocaleString(); }

  // ---- the sentence of a rule
  function dayWords(list) {
    var all = list.join(",");
    if (list.length === 7) return "Every day";
    if (all === "1,2,3,4,5") return "Weekdays";
    if (all === "0,6") return "Weekends";
    return list.map(function (d) { return DAY_NAMES[d]; }).join(", ");
  }
  function valueWords(field, value) {
    if (field === "power") return value ? "switch on" : "switch off";
    if (field === "mode") return String(value).replace("_", " ");
    if (field === "target") return TEMP.reading(value, unit);
    if (field === "self_clean") return "self clean";
    if (value === true) return field + " on";
    if (value === false) return field + " off";
    return field + " " + value;
  }
  function sentence(rule) {
    var t = rule.trigger, start;
    if (t.type === "time") start = dayWords(t.days) + " at " + t.at;
    else if (t.type === "sun") {
      start = dayWords(t.days) + " at " + (t.event === "rise" ? "sunrise" : "sunset") +
        (t.offset_min ? (t.offset_min > 0 ? " +" : " \u2212") + Math.abs(t.offset_min) + " min" : "");
    } else if (t.type === "room") {
      start = "When the room is " + t.op + " " + TEMP.reading(t.value, unit) +
        (t.days.length === 7 ? "" : " (" + dayWords(t.days) + ")");
    } else if (t.type === "clean") start = "When a self clean " + (t.event === "started" ? "starts" : "finishes");
    else start = "When the filter is due";
    var then = Object.keys(rule.actions).map(function (field) { return valueWords(field, rule.actions[field]); });
    if (rule.notify.on) then.push("notify me");
    var only = [], c = rule.only_if;
    if (c.power) only.push("the unit is " + c.power);
    if (c.from) only.push("between " + c.from + " and " + c.to);
    return start + ": " + then.join(", ") + (only.length ? ", only if " + only.join(" and ") : "");
  }

  // ---- the list
  function ruleCard(rule, index) {
    var card = MSB.el("div", "card");
    var head = MSB.add(MSB.el("div", "row"), MSB.el("h3", "", rule.name),
      tile(rule.enabled ? "On" : "Off", rule.enabled, function () {
        change("PATCH", base + "automations/" + rule.id, { enabled: !rule.enabled }, load);
      }));
    var notes = [];
    if (rule.enabled && rule.next_due) notes.push("Next: " + when(rule.next_due));
    if (rule.last_fired) notes.push("Last run: " + when(rule.last_fired));
    if (rule.last_result) notes.push(TEMP.reword(rule.last_result, unit));
    var tools = MSB.el("div", "row");
    if (Object.keys(rule.actions).length) {
      tools.appendChild(button("Run now", function () {
        change("POST", base + "automations/" + rule.id + "/run", {}, function (reply) {
          said(reply.result === "sending" ? "Sending to the unit." : "Waiting: the dongle is not connected.");
          load();
        });
      }));
    }
    tools.appendChild(button("Edit", function () { edit(rule); }));
    if (index > 0) {
      tools.appendChild(button("Move up", function () {
        var ids = data.automations.map(function (r) { return r.id; });
        ids.splice(index - 1, 2, ids[index], ids[index - 1]);
        change("PUT", base + "automations/order", { ids: ids }, load);
      }));
    }
    tools.appendChild(button("Delete", function () {
      if (!window.confirm("Delete the rule " + rule.name + "?")) return;
      change("DELETE", base + "automations/" + rule.id, {}, load);
    }));
    return MSB.add(card, head, MSB.el("p", "", sentence(rule)), MSB.el("p", "note", notes.join(" \u00B7 ")), tools);
  }

  function render() {
    $("name").textContent = data.name || "Unnamed dongle";
    var needs = data.timezone ? "" : "Set your time zone first (Account page, or below for this dongle).";
    $("needs").textContent = needs;
    $("needs").hidden = !needs;
    var list = MSB.clear($("list"));
    if (!data.automations.length) list.appendChild(MSB.el("p", "card note", "No rules yet."));
    data.automations.forEach(function (rule, index) { list.appendChild(ruleCard(rule, index)); });
    var pending = MSB.clear($("pending"));
    if (!data.pending.length) pending.appendChild(MSB.el("p", "note", "Nothing is waiting."));
    data.pending.forEach(function (p) {
      var text = valueWords(p.field, p.value) + " \u00B7 due " + when(p.due) + " \u00B7 " + p.rule +
        (p.restore ? " \u00B7 as it was before the self clean" : "") +
        (p.sent ? " \u00B7 sent, not confirmed yet" : "");
      pending.appendChild(MSB.add(MSB.el("div", "row"), MSB.el("span", "", text), button("Cancel", function () {
        change("DELETE", base + "automation-pending/" + p.field, {}, load);
      })));
    });
    if (data.warnings.length) said(data.warnings.join(" "));
  }

  function load() {
    MSB.get(base + "automations").then(function (reply) {
      if (reply.status === 404) { window.location.replace("dongles.html"); return; }
      if (reply.status !== 200) { problem(reply); return; }
      data = reply.data;
      render();
    });
  }

  // ---- the editor
  function toggle(list, value) {
    var i = list.indexOf(value);
    if (i >= 0) list.splice(i, 1);
    else list.push(value);
    list.sort();
  }
  function drawDays(id, list) {
    var where = MSB.clear($(id));
    DAY_NAMES.forEach(function (name, d) {
      where.appendChild(tile(name, list.indexOf(d) >= 0, function () { toggle(list, d); drawDays(id, list); }));
    });
  }
  function options(id, list, chosen) {
    var select = MSB.clear($(id));
    [["", "leave"]].concat(list).forEach(function (o) {
      var option = MSB.el("option", "", o[1]);
      option.value = o[0];
      select.appendChild(option);
    });
    select.value = chosen || "";
  }
  function same(list) { return list.map(function (v) { return [v, String(v).replace("_", " ")]; }); }

  function drawTriggers() {
    var where = MSB.clear($("triggers"));
    TRIGGERS.forEach(function (t) {
      where.appendChild(tile(t[1], trigger === t[0], function () { trigger = t[0]; drawTriggers(); }));
    });
    TRIGGERS.forEach(function (t) { $("f-" + t[0]).hidden = trigger !== t[0]; });
    $("f-days").hidden = trigger === "clean" || trigger === "filter";
  }

  function drawNotify() {
    $("tell").setAttribute("aria-pressed", tell ? "true" : "false");
    $("notifyfields").hidden = !tell;
    var where = MSB.clear($("channeltiles"));
    where.hidden = $("channels").value !== "own";
    CHANNELS.forEach(function (c) {
      where.appendChild(tile(c[1], channels.indexOf(c[0]) >= 0, function () { toggle(channels, c[0]); drawNotify(); }));
    });
  }

  function flagOptions(flag) {
    if (flag.options) return same(flag.options);
    return [["on", "on"], ["off", "off"]];
  }

  function drawActions(actions) {
    var o = data.offers;
    $("nocaps").hidden = o.caps;
    $("nocaps").textContent = o.caps ? "" : o.note;
    ["power", "mode", "target", "fan", "swing", "eco", "turbo", "sleep", "clean"].forEach(function (k) {
      $("a-" + k).hidden = !o.caps;
    });
    $("cleannote").hidden = true;
    selfClean = !!actions.self_clean;
    if (!o.caps) return;
    $("a-power-v").value = actions.power === undefined ? "" : actions.power ? "on" : "off";
    options("a-mode-v", same(o.modes), actions.mode);
    $("a-target").hidden = !o.target;
    $("targetlabel").textContent = "Set temperature (\u00B0" + unit + ", empty: leave)";
    $("a-target-v").value = actions.target === undefined ? "" : String(TEMP.number(actions.target, unit));
    $("a-target-v").step = unit === "F" ? "1" : String(o.target ? o.target.step : 0.5);
    options("a-fan-v", same(o.fan), actions.fan);
    options("a-swing-v", same(o.swing), actions.swing);
    $("a-fan").hidden = !o.fan.length;
    $("a-swing").hidden = !o.swing.length;
    FLAGS.forEach(function (key) {
      var flag = o.flags.filter(function (f) { return f.key === key; })[0];
      $("a-" + key).hidden = !flag;
      if (!flag) return;
      var v = actions[key];
      options("a-" + key + "-v", flagOptions(flag), v === true ? "on" : v === false ? "off" : v);
    });
    $("a-clean").hidden = !o.self_clean;
    $("selfclean").setAttribute("aria-pressed", selfClean ? "true" : "false");
    $("cleannote").textContent = o.self_clean_note ? "Self clean " + o.self_clean_note + "." : "";
    $("cleannote").hidden = !o.self_clean_note;
  }

  function edit(rule) {
    editing = rule ? rule.id : null;
    var r = rule || { name: "", trigger: { type: "time", days: [0, 1, 2, 3, 4, 5, 6] }, only_if: {}, actions: {},
      notify: { on: false } };
    var t = r.trigger;
    $("editortitle").textContent = rule ? "Change rule" : "New rule";
    $("rulename").value = r.name;
    trigger = t.type;
    days = (t.days || [0, 1, 2, 3, 4, 5, 6]).slice();
    $("at").value = t.at || "07:00";
    $("event").value = t.type === "sun" ? t.event : "rise";
    $("offset").value = String(t.offset_min || 0);
    $("op").value = t.op || "below";
    $("level").value = t.type === "room" ? String(TEMP.number(t.value, unit)) : "";
    $("levellabel").textContent = "Degrees \u00B0" + unit;
    $("cleanevent").value = t.type === "clean" ? t.event : "finished";
    $("ifpower").value = r.only_if.power || "";
    $("iffrom").value = r.only_if.from || "";
    $("ifto").value = r.only_if.to || "";
    tell = r.notify.on;
    channels = (r.notify.channels || []).slice();
    $("channels").value = r.notify.channels ? "own" : "";
    $("notifytext").value = r.notify.text || "";
    drawTriggers();
    drawDays("days", days);
    drawActions(r.actions);
    drawNotify();
    $("editor").hidden = false;
    $("pair").hidden = true;
  }

  function degrees(text) { return Math.round(TEMP.toC(Number(text), unit, 0.1) * 10) / 10; }

  function actionsOfForm() {
    var out = {}, o = data.offers;
    if (!o.caps) return out;
    var power = $("a-power-v").value;
    if (power) out.power = power === "on";
    if ($("a-mode-v").value) out.mode = $("a-mode-v").value;
    var target = String($("a-target-v").value).trim();
    if (o.target && target !== "") out.target = TEMP.toC(Number(target), unit, o.target.step);
    if ($("a-fan-v").value) out.fan = $("a-fan-v").value;
    if ($("a-swing-v").value) out.swing = $("a-swing-v").value;
    o.flags.forEach(function (flag) {
      var v = $("a-" + flag.key + "-v").value;
      if (v) out[flag.key] = flag.options ? v : v === "on";
    });
    if (selfClean && o.self_clean) out.self_clean = true;
    return out;
  }

  function ruleOfForm() {
    var t = { type: trigger };
    if (trigger === "time") { t.at = $("at").value; t.days = days; }
    if (trigger === "sun") { t.event = $("event").value; t.offset_min = Math.round(Number($("offset").value || 0)); t.days = days; }
    if (trigger === "room") { t.op = $("op").value; t.value = degrees($("level").value); t.days = days; }
    if (trigger === "clean") t.event = $("cleanevent").value;
    var only = { power: $("ifpower").value || null, from: $("iffrom").value || null, to: $("ifto").value || null };
    var notify = { on: tell };
    if (tell && $("channels").value === "own") notify.channels = channels;
    if (tell && $("notifytext").value.trim()) notify.text = $("notifytext").value.trim();
    return { name: $("rulename").value.trim(), trigger: t, only_if: only, actions: actionsOfForm(), notify: notify };
  }

  // What an empty field would be turned into without anybody having said so.
  function missing() {
    if (trigger === "room" && String($("level").value).trim() === "") return "Give the room temperature.";
    if (selfClean && data.offers.self_clean && $("a-power-v").value === "off")
      return "A self clean switches the unit off itself and puts it back afterwards: leave Power as it is.";
    if (tell && $("channels").value === "own" && !channels.length) return "Choose at least one way to be notified.";
    return "";
  }

  function saved(reply) {
    $("editor").hidden = true;
    said(reply && reply.warnings && reply.warnings.length ? reply.warnings.join(" ") : "Saved.");
    load();
  }

  $("new").addEventListener("click", function () { if (data) edit(null); });
  $("cancel").addEventListener("click", function () { $("editor").hidden = true; });
  $("editor").addEventListener("submit", function (event) {
    event.preventDefault();
    var lacking = missing();
    warn(lacking);
    if (lacking) return;
    var rule = ruleOfForm();
    if (editing === null) change("POST", base + "automations", rule, saved);
    else change("PATCH", base + "automations/" + editing, rule, saved);
  });
  $("tell").addEventListener("click", function () { tell = !tell; drawNotify(); });
  $("channels").addEventListener("change", drawNotify);
  $("selfclean").addEventListener("click", function () {
    selfClean = !selfClean;
    $("selfclean").setAttribute("aria-pressed", selfClean ? "true" : "false");
  });

  // "On and off times": two rules of the type "time".
  $("onoff").addEventListener("click", function () {
    $("editor").hidden = true;
    $("pair").hidden = false;
    drawDays("pairdays", pairDays);
  });
  $("paircancel").addEventListener("click", function () { $("pair").hidden = true; });
  $("pair").addEventListener("submit", function (event) {
    event.preventDefault();
    var on = $("ontime").value, off = $("offtime").value;
    if (!on || !off) { warn("give both times"); return; }
    function rule(name, at, power) {
      return { name: name, trigger: { type: "time", at: at, days: pairDays }, actions: { power: power } };
    }
    // One request: both rules are saved or neither.
    change("POST", base + "automations/pair", { rules: [rule("On at " + on, on, true), rule("Off at " + off, off, false)] },
      function () {
        $("pair").hidden = true;
        said("Saved.");
        load();
      });
  });

  // ---- filter, time zone and place of this dongle, copying
  function coordinate(id) { var v = String($(id).value).trim(); return v === "" ? null : Number(v); }
  function loadSettings() {
    MSB.get(base + "automation-settings").then(function (reply) {
      if (reply.status !== 200) return;
      var s = reply.data;
      $("hours").textContent = String(s.run_hours);
      $("filterhours").value = s.filter_hours === null ? "" : String(s.filter_hours);
      $("zone").value = s.timezone || "";
      $("latitude").value = s.latitude === null ? "" : String(s.latitude);
      $("longitude").value = s.longitude === null ? "" : String(s.longitude);
      $("effective").textContent = (s.effective_timezone ? "In force: " + s.effective_timezone : "No time zone is set") +
        (s.has_place ? ", with a place for sunrise and sunset." : ", no place for sunrise and sunset.");
    });
  }
  function settings(body) {
    change("PATCH", base + "automation-settings", body, function () { said("Saved."); loadSettings(); load(); });
  }
  $("filter").addEventListener("submit", function (event) {
    event.preventDefault();
    var v = String($("filterhours").value).trim();
    settings({ filter_hours: v === "" ? null : Number(v) });
  });
  $("filterreset").addEventListener("click", function () {
    change("POST", base + "filter-reset", {}, function () { said("The filter count starts again."); loadSettings(); });
  });
  $("where").addEventListener("submit", function (event) {
    event.preventDefault();
    settings({ timezone: $("zone").value.trim() || null, latitude: coordinate("latitude"), longitude: coordinate("longitude") });
  });
  $("locate").addEventListener("click", function () {
    if (typeof navigator === "undefined" || !navigator.geolocation) { said("This browser cannot tell its location."); return; }
    navigator.geolocation.getCurrentPosition(function (position) {
      $("latitude").value = position.coords.latitude.toFixed(3);
      $("longitude").value = position.coords.longitude.toFixed(3);
      said("Press Save to keep this place.");
    }, function () { said("The location was not given."); });
  });
  $("copy").addEventListener("click", function () {
    change("POST", base + "automations/copy", { from: $("from").value }, function (reply) {
      said("Copied " + reply.copied + "." + reply.skipped.map(function (s) { return " Not " + s.name + ": " + s.why + "."; }).join(""));
      load();
    });
  });

  $("back").href = "dongle.html?ref=" + ref;
  MSB.session().then(function (reply) {
    if (!reply.data.user) { window.location.replace("signin.html"); return; }
    unit = TEMP.unit(reply.data.unit);
    load();
    loadSettings();
    MSB.get("dongles").then(function (list) {
      if (list.status !== 200) return;
      var others = list.data.dongles.filter(function (d) { return d.ref !== ref; });
      var select = MSB.clear($("from"));
      others.forEach(function (d) {
        var option = MSB.el("option", "", d.name || "Unnamed dongle");
        option.value = d.ref;
        select.appendChild(option);
      });
      if (others.length) select.value = others[0].ref;
      $("copycard").hidden = !others.length;
    });
  });
  window.setInterval(load, 30000);
})();
