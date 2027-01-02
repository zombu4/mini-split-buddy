// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// One dongle: its state live, and the commands the unit's capabilities name.
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var found = /[?&]ref=([0-9a-f]{16})(&|$)/.exec(window.location.search);
  if (!found) { window.location.replace("dongles.html"); return; }
  var ref = found[1];
  $("automations").href = "automations.html?ref=" + ref;
  var path = "dongles/" + ref + "/command";
  var online = false, caps = null, state = null, name = "", blocked = false, needsKey = false;
  var unit = "F";        // the account's unit
  var note = "";         // what the status line says about the last command that did not go as asked
  var built = null;      // what the controls were last built from; null builds them again

  // Every command of this page goes through one queue: one POST is unanswered at a time, so the dongle gets them in the
  // order they were made. An entry is {target: true, v} with v the set point in the shown unit, or {fields}.
  var queue = [], flight = null;
  var want = null;       // the set point pressed and not yet in the queue, in the shown unit
  var timer = null;      // sends "want" 800 ms after the last press
  var sent = null;       // the newest set point sent and not yet judged: {c, seq, timer}
  var others = [];       // the other commands the unit has not finished: {keys, seq, timer}
  var gen = 0, targetGen = 0;   // raised when commands are dropped: an older answer only frees the queue
  var locked = null;     // the mode in which the dongle refused a set point: no buttons until it changes
  var asked = null;      // the mode this page asked for and has not yet seen
  var count = 0;         // numbers the commands in the order they leave the queue
  var states = 0;        // counts the states the socket has brought
  var seenMode = null;

  // A command is finished once the state's cmd_seq has reached its number (docs: "What became of a command").
  function finished(seq, done) { return seq !== null && typeof done === "number" && ((done - seq) & 0xFFFF) < 256; }
  function same(a, c) { return typeof a === "number" && Math.abs(a - c) < 0.01; }

  function limits() { return (caps.target.modes || {})[state.mode] || [caps.target.min, caps.target.max]; }
  function clampC(c) { var l = limits(); return Math.min(l[1], Math.max(l[0], c)); }
  function clampShown(v) {
    var l = limits();
    return Math.min(TEMP.number(l[1], unit), Math.max(TEMP.number(l[0], unit), v));
  }
  function fixedMode() { return !!(caps && caps.target && state && (caps.target.fixed_modes || []).indexOf(state.mode) >= 0); }

  function queuedTarget() {
    for (var i = queue.length - 1; i >= 0; i--) if (queue[i].target) return queue[i];
    return null;
  }
  // The set point as last asked for or reported, without the one being pressed: in the shown unit.
  function reference() {
    var entry = queuedTarget();
    if (entry) return entry.v;
    if (sent) return TEMP.number(sent.c, unit);
    return state && typeof state.target === "number" ? TEMP.number(state.target, unit) : null;
  }
  function shownTarget() { return want !== null ? want : reference(); }

  function ready() {
    return online && !!state && typeof state.target === "number" && !!(caps && caps.target) &&
      !fixedMode() && state.mode !== "off" && locked === null;
  }

  // One press of - or +: one degree Fahrenheit, or one step of the unit in Celsius, from what is on screen.
  function step(direction) {
    if (!ready()) return;
    var s = caps.target.step, base = shownTarget(), next, c;
    // The °C behind the number on screen.
    var from = want !== null ? TEMP.toC(want, unit, s) : queuedTarget() ? TEMP.toC(queuedTarget().v, unit, s) :
      sent ? sent.c : state.target;
    from = clampC(from);
    var grid = direction > 0 ? Math.floor(from / s) * s + s : Math.ceil(from / s) * s - s;
    c = unit === "F" ? TEMP.toC(base + direction, unit, s) : grid;
    // Where the unit's step is coarser than a degree Fahrenheit, the next step it has.
    if ((c - from) * direction <= 0) c = grid;
    // The number shown is that of the °C which will be sent.
    next = clampShown(TEMP.number(clampC(c), unit));
    if ((next - base) * direction <= 0) return;   // at the limit
    note = "";
    want = next;
    // A set point still waiting at the end of the queue goes with the newest value, after the pause.
    if (queue.length && queue[queue.length - 1].target) queue.pop();
    window.clearTimeout(timer);
    timer = window.setTimeout(flush, 800);
    draw();
  }

  // Puts the pressed set point into the queue, unless it is what was asked for or reported already.
  function close() {
    window.clearTimeout(timer);
    timer = null;
    if (want === null) return;
    // A value whose answer was lost is sent again when it is asked for again: the dongle may never have had it.
    if (want !== reference() || (!queuedTarget() && sent && sent.lost)) queue.push({ target: true, v: want });
    want = null;
  }
  function flush() {
    close();
    pump();
    draw();
  }

  // A mode, fan, swing or extra command: a waiting set point goes first.
  function command(fields) {
    MSB.banner($("error"), "");
    note = "";
    if (fields.mode !== undefined) asked = fields.mode;
    close();
    queue.push({ fields: fields });
    pump();
    draw();
  }

  function fieldsOf(entry) {
    if (!entry.target) return entry.fields;
    return { target: clampC(TEMP.toC(entry.v, unit, caps.target.step)) };
  }

  function pump() {
    if (flight || !queue.length) return;
    var entry = flight = queue.shift();
    entry.body = fieldsOf(entry);
    if (entry.target) {
      if (sent) window.clearTimeout(sent.timer);
      entry.wait = sent = { c: entry.body.target, seq: null, timer: null, n: ++count };
      entry.gen = targetGen;
    } else {
      entry.wait = { keys: Object.keys(entry.body), fields: entry.body, seq: null, timer: null, n: ++count };
      entry.gen = gen;
    }
    post(entry);
  }

  function post(entry) {
    MSB.send("POST", path, entry.body).then(function (reply) { answered(entry, reply); });
  }

  function dropped(entry) { return entry.gen !== (entry.target ? targetGen : gen); }

  function answered(entry, reply) {
    if (dropped(entry)) { flight = null; pump(); draw(); return; }
    // Too many commands in a moment: the same one once more, and nothing overtakes it meanwhile.
    if (reply.status === 429 && !entry.retried) {
      entry.retried = true;
      entry.retryTimer = window.setTimeout(function () {
        entry.retryTimer = null;
        if (dropped(entry)) { flight = null; pump(); draw(); } else post(entry);
      }, 2000);
      return;
    }
    flight = null;
    var wait = entry.wait;
    var seq = reply.status === 200 && typeof reply.data.seq === "number" ? reply.data.seq : null;
    // No answer (status 0, 504): the dongle may have the command. It is not sent again; the state tells.
    if (seq !== null || reply.status === 0 || reply.status === 504) {
      wait.seq = seq;
      if (seq === null) wait.lost = true;
      wait.timer = window.setTimeout(function () { expire(wait); }, 10000);
      if (!entry.target) others.push(wait);
    } else {
      if (entry.target && sent === wait) sent = null;
      if (reply.status !== 200) {
        if (!entry.target && entry.body.mode === asked) asked = null;
        var text = MSB.errorText(reply);
        note = TEMP.reword(text, unit);
        built = null;
        // "no set temperature in fan mode" and its like: the buttons stay off until the mode changes.
        if (entry.target && reply.status === 409 && /set temperature/.test(text) && state) {
          dropTarget();
          locked = state.mode;
        }
      }
    }
    judge();
    pump();
    draw();
  }

  // The state names the command as not taken.
  function failed(key, seq) {
    var keys = state.error_keys || [], numbers = state.error_seq || {};
    return keys.indexOf(key) >= 0 || numbers[key] === seq;
  }
  function replaced(key) { return (state.replaced_keys || []).indexOf(key) >= 0; }

  function notTaken(c) {
    var last = (state.extras || {}).last_error;
    if (last && /(^|[ ,;])(target|set ?point)\b/.test(last)) return TEMP.reword(last, unit);
    return "The unit did not take " + TEMP.number(c, unit) + "\u00B0.";
  }

  function label(key) {
    var extra = ((caps && caps.extras) || []).filter(function (x) { return x.key === key; })[0];
    return extra && extra.name ? extra.name : key.replace(/_/g, " ");
  }

  // The dongle replaced an older command of this page with a newer one of this page: nothing to tell.
  function own(wait) { return wait.n < count || queue.length > 0; }

  function endTarget() {
    window.clearTimeout(sent.timer);
    sent = null;
  }

  // Ends what the latest state ends. A command counts only once the dongle has finished it (cmd_seq).
  function judge() {
    if (!state) return;
    if (sent && finished(sent.seq, state.cmd_seq)) {
      if (same(state.target, sent.c)) endTarget();
      else if (failed("target", sent.seq)) {
        if (!replaced("target")) note = notTaken(sent.c);
        else if (!own(sent)) note = "Another command changed this.";
        built = null;
        endTarget();
      }
    }
    others = others.filter(function (wait) {
      if (!finished(wait.seq, state.cmd_seq)) return true;
      wait.keys.forEach(function (key) {
        if (failed(key, wait.seq)) {
          if (!replaced(key)) note = "The unit did not take " + label(key) + ".";
          else if (!own(wait)) note = "Another command changed this.";
          built = null;   // a refused choice does not stay on screen
          if (key === "mode" && wait.fields.mode === asked) asked = null;
        }
      });
      window.clearTimeout(wait.timer);
      return false;
    });
  }

  // The state shows every value a command asked for.
  function holds(fields) {
    if (!state) return false;
    return Object.keys(fields).every(function (key) {
      return (state[key] !== undefined ? state[key] : (state.extras || {})[key]) === fields[key];
    });
  }

  // 10 s after the answer. A set point is looked up once more before the page gives it up.
  function expire(wait) {
    if (wait === sent) {
      if (state && same(state.target, wait.c)) { endTarget(); draw(); return; }
      var before = states;
      MSB.get("dongles/" + ref).then(function (reply) {
        if (wait !== sent) return;
        // A state the socket brought meanwhile is newer than this answer.
        if (reply.status === 200 && states === before) take(reply.data);
        if (wait !== sent) return;
        if (!state || !same(state.target, wait.c)) {
          note = state && finished(wait.seq, state.cmd_seq) ? notTaken(wait.c) : "No answer from the unit yet.";
          built = null;
        }
        endTarget();
        draw();
      });
    } else if (others.indexOf(wait) >= 0) {
      others.splice(others.indexOf(wait), 1);
      // A command whose answer was lost, or that was never reported as finished, may have been taken all the same.
      if (!holds(wait.fields)) {
        note = "No answer from the unit yet.";
        built = null;
      }
      if (wait.fields.mode === asked) asked = null;
      draw();
    }
  }

  // Gives up the set point: the number goes back to the reported one.
  function dropTarget() {
    targetGen++;
    window.clearTimeout(timer);
    timer = null;
    want = null;
    queue = queue.filter(function (entry) { return !entry.target; });
    if (sent) endTarget();
  }

  function dropAll() {
    dropTarget();
    gen++;
    queue = [];
    others.forEach(function (wait) { window.clearTimeout(wait.timer); });
    others = [];
    built = null;
  }

  // What a new state, capabilities or online flag change.
  function applied() {
    var mode = state ? state.mode : null;
    // A set point pressed or sent and not yet confirmed is not dropped without a word.
    var pending = want !== null || !!queuedTarget() || !!sent;
    if (!online) {
      if (pending) note = "The set temperature was not confirmed.";
      if (pending || flight || queue.length || others.length) dropAll();
      asked = null;
    } else if (state && (mode === "off" || fixedMode())) {
      if (pending && mode !== asked) note = "The set temperature was not confirmed.";
      if (pending || (flight && flight.target)) dropTarget();
    } else if (mode !== seenMode && state && caps && caps.target) {
      // The new mode may have other limits.
      if (want !== null) want = clampShown(want);
      queue.forEach(function (entry) { if (entry.target) entry.v = clampShown(entry.v); });
    }
    if (mode !== seenMode && mode === asked) asked = null;
    seenMode = mode;
    if (locked !== null && mode !== locked) locked = null;
    judge();
  }

  // The page is going away: what waits is sent now, a command waiting to be tried again too, all of it in one POST so
  // that its parts cannot arrive in another order. Against a POST already on the wire the order is not guaranteed.
  function leave() {
    close();
    var waiting = [];
    if (flight && flight.retryTimer && !dropped(flight)) {
      window.clearTimeout(flight.retryTimer);
      if (flight.wait === sent) sent = null;
      waiting.push(flight);
      flight = null;
    }
    waiting = waiting.concat(queue.splice(0));
    if (!waiting.length) return;
    var fields = {};
    waiting.forEach(function (entry) {
      var part = fieldsOf(entry);
      Object.keys(part).forEach(function (key) { fields[key] = part[key]; });
    });
    // A mode without a set point takes none.
    var fixed = (caps && caps.target && caps.target.fixed_modes) || [];
    if (fields.mode === "off" || fields.mode === "fan_only" || fixed.indexOf(fields.mode) >= 0) delete fields.target;
    MSB.send("POST", path, fields, { keepalive: true });
    // A page restored from the back/forward cache goes on from what was sent.
    if (fields.target !== undefined) {
      if (sent) window.clearTimeout(sent.timer);
      var wait = sent = { c: fields.target, seq: null, timer: null };
      wait.timer = window.setTimeout(function () { expire(wait); }, 10000);
    }
  }

  function tiles(title, key, names, current) {
    var card = MSB.add(MSB.el("div", "card"), MSB.el("h3", "", title));
    var grid = MSB.el("div", "tiles");
    names.forEach(function (value) {
      var tile = MSB.el("button", "tile", String(value).replace(/_/g, " "));
      tile.type = "button";
      tile.disabled = !online;
      tile.setAttribute("aria-pressed", value === current ? "true" : "false");
      tile.addEventListener("click", function () { var f = {}; f[key] = value; command(f); });
      grid.appendChild(tile);
    });
    return MSB.add(card, grid);
  }

  // One extra setting as a row: a switch, a choice, a number, or a reading.
  function extra(x, value) {
    // The unit's own display setting is not the account's unit: the label says which it is.
    var title = x.key === "fahrenheit" ? "Unit\u2019s display in \u00B0F" : x.name || x.key.replace(/_/g, " ");
    var row = MSB.add(MSB.el("div", "row"), MSB.el("span", "", title));
    var send = function (v) { var f = {}; f[x.key] = v; command(f); };
    var control;
    if (!x.writable) {
      control = MSB.el("span", "number", value === true ? "on" : value === false ? "off" : value);
    } else if (x.kind === "number") {
      control = MSB.el("input", "number");
      control.type = "number";
      control.min = x.min; control.max = x.max; control.step = x.step;
      control.value = value;
      control.disabled = !online || x.available === false;
      control.addEventListener("change", function () { send(Number(control.value)); });
    } else if (x.kind === "choice") {
      control = MSB.el("select");
      x.options.forEach(function (option, i) {
        var item = MSB.el("option", "", x.labels ? x.labels[i] : option);
        item.value = option;
        control.appendChild(item);
      });
      control.value = String(value);
      control.disabled = !online || x.available === false;
      control.addEventListener("change", function () { send(control.value); });
    } else {
      control = MSB.el("button", "second", value ? "On" : "Off");
      control.type = "button";
      control.setAttribute("aria-pressed", value ? "true" : "false");
      control.disabled = !online || x.available === false;
      control.addEventListener("click", function () { send(!value); });
    }
    return MSB.add(row, control);
  }

  // The controls that can hold the focus, each with its card's title and its own words.
  function focusable(controls) {
    var out = [], each = Array.prototype.forEach;
    each.call(controls.children, function (card) {
      var title = card.children[0].textContent;
      each.call(card.children, function (part, i) {
        if (part.className === "tiles") {
          each.call(part.children, function (tile) { out.push({ title: title, words: tile.textContent, element: tile }); });
        } else if (i > 0) {
          out.push({ title: title, words: part.children[0].textContent, element: part.children[1] });
        }
      });
    });
    return out;
  }

  function write(element, text) { if (element.textContent !== text) element.textContent = text; }

  function drawTarget() {
    var value = shownTarget(), known = typeof value === "number";
    write($("target-number"), known ? value + "\u00B0" : "\u2013");
    write($("target-unit"), known ? (unit === "F" ? " Fahrenheit" : " Celsius") : "");
    var usable = ready(), ends = usable ? limits() : null;
    // At a limit a button stays in the focus order and does nothing.
    [["down", 0], ["up", 1]].forEach(function (button) {
      var at = usable && (value - TEMP.number(ends[button[1]], unit)) * (button[1] ? 1 : -1) >= 0;
      $(button[0]).disabled = !usable;
      $(button[0]).setAttribute("aria-disabled", at ? "true" : "false");
    });
  }

  function drawStatus() {
    var waiting = want !== null || !!flight || queue.length > 0 || !!sent || others.length > 0;
    var text = note || (waiting ? "waiting for the unit" : "");
    write($("status-line"), text);
    $("status-line").title = text;
  }

  function draw() {
    $("name").textContent = name || "Unnamed dongle";
    MSB.clear($("status")).appendChild(MSB.pill(blocked ? "blocked" : needsKey ? "needs linking" : online ? "online" : "offline"));
    var s = state || {};
    drawTarget();
    write($("room"), TEMP.reading(s.room, unit));
    write($("outdoor"), TEMP.reading(s.outdoor, unit));
    drawStatus();
    $("blocked").hidden = $("unblock").hidden = !blocked;
    // The controls are made again only when what they show has changed, so that focus and typing stay.
    var key = JSON.stringify([caps, s.mode, s.fan, s.swing, s.extras, online]);
    if (key === built) return;
    built = key;
    var held = focusable($("controls")).filter(function (x) { return x.element === document.activeElement; })[0];
    var controls = MSB.clear($("controls"));
    if (!caps || !caps.modes) return;
    controls.appendChild(tiles("Mode", "mode", caps.modes, s.mode));
    controls.appendChild(tiles("Fan", "fan", caps.fan_modes || [], s.fan));
    if ((caps.swing_modes || []).length > 1) controls.appendChild(tiles("Swing", "swing", caps.swing_modes, s.swing));
    var values = s.extras || {};
    var rows = (caps.extras || []).filter(function (x) { return values[x.key] !== undefined; });
    if (rows.length) {
      var card = MSB.add(MSB.el("div", "card"), MSB.el("h3", "", "Extras"));
      rows.forEach(function (x) { card.appendChild(extra(x, values[x.key])); });
      controls.appendChild(card);
    }
    if (held) {
      focusable(controls).forEach(function (x) {
        if (x.title === held.title && x.words === held.words) x.element.focus();
      });
    }
  }

  function take(detail) {
    name = detail.name;
    online = detail.online;
    blocked = detail.status === "blocked";
    needsKey = detail.status === "needs linking";
    caps = detail.caps || caps;
    state = detail.state || state;
    if (document.activeElement !== $("newname")) $("newname").value = detail.name || "";
    applied();
    draw();
  }

  function load() {
    return MSB.get("dongles/" + ref).then(function (reply) {
      if (reply.status === 401) window.location.replace("signin.html");
      else if (reply.status === 404) window.location.replace("dongles.html");
      else if (reply.status !== 200) MSB.banner($("error"), MSB.errorText(reply), load);
      else take(reply.data);
    });
  }

  function live(message) {
    if (message.type === "removed") { window.location.replace("dongles.html"); return; }
    if (message.type === "detail") { if (message.status === 200) take(message.data); return; }
    if (message.type === "online") online = message.data;
    if (message.type === "caps") caps = message.data;
    if (message.type === "state") { state = message.data; states++; }
    applied();
    draw();
  }

  $("down").addEventListener("click", function () { step(-1); });
  $("up").addEventListener("click", function () { step(1); });
  window.addEventListener("pagehide", leave);
  window.addEventListener("pageshow", function (event) { if (event.persisted) load(); });
  $("rename").addEventListener("submit", function (event) {
    event.preventDefault();
    MSB.send("PATCH", "dongles/" + ref, { name: $("newname").value }).then(function (reply) {
      if (reply.status === 200) load();
      else MSB.banner($("error"), MSB.errorText(reply));
    });
  });
  $("remove").addEventListener("click", function () {
    if (!window.confirm("Remove this dongle from your account? To bring it back, press Add a dongle and paste the new line into it.")) return;
    MSB.send("DELETE", "dongles/" + ref).then(function (reply) {
      if (reply.status === 200) window.location.assign("dongles.html");
      else MSB.banner($("error"), MSB.errorText(reply));
    });
  });
  $("unblock").addEventListener("click", function () {
    MSB.send("POST", "dongles/" + ref + "/unblock").then(function (reply) {
      if (reply.status === 200) load();
      else MSB.banner($("error"), MSB.errorText(reply));
    });
  });

  MSB.session().then(function (reply) {
    if (!reply.data.user) { window.location.replace("signin.html"); return; }
    unit = TEMP.unit(reply.data.unit);
    load().then(function () { MSB.socket(ref, live); });
  });
})();
