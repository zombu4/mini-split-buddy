// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The pages of the web app run against a stub page and a stub server: each loads its HTML's elements and its
// scripts, gets fixed API replies, and what it shows and sends is looked at.
// Use: node server/tests/check_pages.js
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const WEB = path.join(__dirname, "..", "web");
const file = (name) => fs.readFileSync(path.join(WEB, name), "utf8");

let checks = 0;
const fails = [];
function expect(ok, what) {
  checks++;
  if (!ok) fails.push(what);
}

// As much of an element as the scripts use.
class Element {
  constructor(tag) {
    Object.assign(this, { tag, children: [], className: "", id: "", value: "", hidden: false, disabled: false,
      listeners: {}, text: "", dataset: {}, attributes: {}, href: "", type: "" });
  }
  appendChild(e) { this.children.push(e); return e; }
  set textContent(s) { this.text = String(s); this.children = []; }
  get textContent() { return this.text; }
  set innerHTML(s) { fails.push("a script wrote markup: " + s); }
  setAttribute(name, value) { this.attributes[name] = String(value); }
  removeAttribute(name) { delete this.attributes[name]; }
  addEventListener(type, f) { (this.listeners[type] = this.listeners[type] || []).push(f); }
  fire(type) {
    let prevented = false;
    (this.listeners[type] || []).forEach((f) => f({ preventDefault: () => { prevented = true; } }));
    return prevented;
  }
  all() { return this.children.reduce((out, c) => out.concat(c, c.all()), []); }
}
const said = (e) => (e.hidden ? "" : e.text + e.children.map((c) => " " + said(c)).join(""));

const wait = () => new Promise((resolve) => setImmediate(resolve));
async function settle() { for (let i = 0; i < 30; i++) await wait(); }

// One page: name is the HTML file's stem, replies maps "METHOD path" to [status, body], or to a function that gives
// that for the request's body. A key in replies.hold is left unanswered until the check releases it (page.held) or the
// page aborts it.
async function open(name, replies, location = {}, stored = {}, tab = {}) {
  const html = file(name + ".html");
  const root = new Element("body");
  const attribute = /<([a-z][a-z0-9]*)\b[^>]*?\bid="([^"]+)"[^>]*>/g;
  for (let m = attribute.exec(html); m; m = attribute.exec(html)) {
    const e = root.appendChild(new Element(m[1]));
    e.id = m[2];
    e.hidden = /\shidden[\s>]/.test(m[0]);
    e.disabled = /\sdisabled[\s>]/.test(m[0]);
  }
  const documentElement = new Element("html");
  const document = {
    documentElement, body: root, activeElement: null,
    getElementById: (id) => root.all().find((e) => e.id === id) || null,
    createElement: (tag) => new Element(tag),
    createElementNS: (ns, tag) => new Element(tag)
  };
  const sent = [], moves = [], timers = [], sockets = [];
  const held = [], listeners = {};
  const answer = (status, body) => ({ status, headers: { get: (h) => (body.challenge && h === "cf-mitigated" ? "challenge" : null) },
    json: () => Promise.resolve(body) });
  let ids = 0;
  const fetch = (url, options) => {
    const key = options.method + " " + url.replace("/api/v1/", "");
    const body = options.body ? JSON.parse(options.body) : null;
    sent.push({ key, body, headers: options.headers, keepalive: !!options.keepalive });
    let given = replies[key] || [404, { error: "not found" }];
    if (typeof given === "function") given = given(body);
    if (replies.hold && replies.hold.includes(key)) {
      return new Promise((resolve, reject) => {
        held.push({ key, body, release: (status, reply) => resolve(answer(status || given[0], reply || given[1])) });
        options.signal.addEventListener("abort", () => reject(new Error("aborted")));
      });
    }
    return Promise.resolve(answer(given[0], given[1]));
  };
  let reloads = 0;
  const window = {
    location: Object.assign({ hostname: "web.example.org", host: "web.example.org", search: "", hash: "",
      assign: (u) => moves.push(u), replace: (u) => moves.push(u), reload: () => { reloads++; } }, location),
    localStorage: { getItem: (k) => (k in stored ? stored[k] : null), setItem: (k, v) => { stored[k] = v; } },
    sessionStorage: { getItem: (k) => (k in tab ? tab[k] : null), setItem: (k, v) => { tab[k] = v; },
      removeItem: (k) => { delete tab[k]; } },
    setTimeout: (f, ms) => { timers.push({ id: ++ids, f, ms }); return ids; },
    clearTimeout: (id) => { const i = timers.findIndex((t) => t.id === id); if (i >= 0) timers.splice(i, 1); },
    setInterval: () => 0,
    addEventListener: (type, f) => { listeners[type] = f; },
    confirm: () => true
  };
  class WebSocket {
    constructor(url) { this.url = url; this.frames = []; sockets.push(this); }
    send(s) { this.frames.push(JSON.parse(s)); }
    close() {}
  }
  const context = vm.createContext({ window, document, fetch, WebSocket, AbortController,
    navigator: { clipboard: { writeText: () => Promise.resolve() } } });
  for (const m of html.matchAll(/<script src="([^"]+)"><\/script>/g)) vm.runInContext(file(m[1]), context);
  await settle();
  const $ = document.getElementById;
  // Runs the timers that are waiting now: all of them, or those of one delay.
  async function tick(ms) {
    const due = timers.filter((t) => ms === undefined || t.ms === ms);
    due.forEach((t) => timers.splice(timers.indexOf(t), 1));
    due.forEach((t) => t.f());
    await settle();
  }
  const fire = async (type, event) => { listeners[type](event); await settle(); };
  Element.prototype.focus = function () { document.activeElement = this; };
  return { replies, $, root, sent, moves, timers, tick, held, fire, context, sockets, documentElement, stored, tab, reloads: () => reloads,
    text: () => said(root), find: (tag) => root.all().filter((e) => e.tag === tag) };
}

const LINE = "msb2;dongle.example.org;8883;8884;AAAA;;ABCDEFGHIJKLMNOPQRSTUVWXY4";
const anonymous = [200, { user: null, reset_available: false, signup_open: true }];
const signedIn = [200, { user: "alice", account: 1, reset_available: true, csrf: "c" }];
const EVIL = "<img src=x onerror=alert(1)>";
const REF = "0123456789abcdef";

const caps = { protocol: "AUX", modes: ["off", "cool"], fan_modes: ["auto", "low"], swing_modes: ["off", "vertical"],
  target: { min: 16, max: 32, step: 0.5, modes: { cool: [16, 32] } },
  extras: [{ key: "turbo", writable: true, kind: "bool", available: true, name: "Turbo" }] };
const state = { protocol: "AUX", mode: "cool", target: 24, fan: "auto", swing: "off", room: 25.5, outdoor: 18,
  cmd_seq: 10, extras: { turbo: false } };

const URL_DONGLE = "GET dongles/" + REF;
const URL_COMMAND = "POST dongles/" + REF + "/command";

// The dongle page of one unit. o: unit ("C"; none in the session otherwise), state and caps over the ones above,
// online, hold (leave commands unanswered), command (the reply to a command).
async function dongle(o = {}) {
  const theCaps = Object.assign({}, caps, o.caps);
  const current = Object.assign({}, state, o.state);
  const online = o.online !== false;
  let seq = 10;
  const session = Object.assign({}, signedIn[1], o.unit ? { unit: o.unit } : {});
  const replies = {
    "GET session": [200, session],
    [URL_DONGLE]: () => [200, { ref: REF, name: "Hall", online, status: online ? "online" : "offline", caps: theCaps,
      state: Object.assign({}, current) }],
    [URL_COMMAND]: o.command || (() => [200, { queued: true, seq: ++seq }]),
    hold: o.hold ? [URL_COMMAND] : []
  };
  const page = await open("dongle", replies, { search: "?ref=" + REF });
  const socket = page.sockets[0];
  const message = async (m) => { socket.onmessage({ data: JSON.stringify(Object.assign({ dongle: REF }, m)) }); await settle(); };
  return Object.assign(page, {
    replies, current, socket, message,
    state: (patch) => { Object.assign(current, patch); return message({ type: "state", data: current }); },
    async press(id, times = 1) { for (let i = 0; i < times; i++) page.$(id).fire("click"); await settle(); },
    number: () => page.$("target-number").textContent,
    status: () => page.$("status-line").textContent,
    commands: () => page.sent.filter((s) => s.key === URL_COMMAND).map((s) => s.body),
    values: () => JSON.stringify(page.sent.filter((s) => s.key === URL_COMMAND).map((s) => s.body.target)),
    tile: (name) => page.root.all().find((e) => e.className === "tile" && e.textContent === name),
    at: (id) => page.$(id).attributes["aria-disabled"] === "true",
    async release(status, reply) { page.held.shift().release(status, reply); await settle(); }
  });
}

async function dongleChecks() {
  // The account's unit: Fahrenheit unless it says "C", whatever the unit's own display is.
  let page = await dongle();
  expect(page.$("name").textContent === "Hall", "the name");
  expect(page.number() === "75\u00B0" && page.$("room").textContent === "78 \u00B0F" &&
    page.$("outdoor").textContent === "64 \u00B0F", "no unit in the session: \u00B0F");
  expect(page.$("target-unit").textContent === " Fahrenheit" &&
    /id="target" class="value" role="status"><span id="target-number">[^<]*<\/span><span id="target-unit" class="sr-only">/
      .test(file("dongle.html")) && !/aria-label="Set temp/.test(file("dongle.js")) && /\.sr-only\{position:absolute/.test(file("app.css")),
    "the value is announced with its unit");
  page = await dongle({ unit: "C" });
  expect(page.$("target-unit").textContent === " Celsius", "announced in Celsius");
  expect(page.number() === "24\u00B0" && page.$("room").textContent === "25.5 \u00B0C" &&
    page.$("outdoor").textContent === "18.0 \u00B0C", "unit C is honoured");
  for (const [unit, room] of [[undefined, "70 \u00B0F"], ["C", "21.0 \u00B0C"]]) {
    const list = await open("dongles", { "GET session": [200, Object.assign({ unit }, signedIn[1])],
      "GET dongles": [200, { dongles: [{ ref: REF, name: "Hall", status: "online", room: 21, mode: "cool" }] }] });
    expect(list.text().includes(room), "list room in " + (unit || "F"));
  }
  const celsius = { key: "fahrenheit", writable: true, kind: "bool", available: true, name: "Fahrenheit display" };
  page = await dongle({ state: { extras: { fahrenheit: false } }, caps: { extras: [celsius] } });
  expect(page.number() === "75\u00B0", "the unit's display flag is not followed");
  expect(page.text().includes("Unit\u2019s display in \u00B0F") && !page.text().includes("Fahrenheit display"),
    "the unit's own display setting is named as such");

  // Offline.
  page = await dongle({ online: false });
  expect(page.$("name").textContent === "Hall" && page.$("down").disabled && page.$("up").disabled, "offline: the steps are disabled");
  expect(page.find("button").filter((b) => b.className === "tile").every((b) => b.disabled), "offline: tiles disabled");

  // Optimistic, debounced, one POST for several presses.
  page = await dongle({ state: { target: 23.5 } });
  expect(page.number() === "74\u00B0" && !page.$("up").disabled, "23.5 shows 74");
  await page.press("up");
  expect(page.number() === "75\u00B0" && page.commands().length === 0 && page.status() === "waiting for the unit",
    "a press shows at once and sends nothing yet");
  await page.tick(800);
  expect(page.values() === "[24]" && page.sent.find((s) => s.key === URL_COMMAND).headers["X-CSRF-Token"] === "c",
    "after the pause the set point goes with the CSRF token");
  expect(page.socket.url === "wss://web.example.org/api/v1/ws", "the socket");
  await page.state({ room: 25 });
  expect(page.number() === "75\u00B0", "a state with the old target does not take the number back");
  await page.state({ target: 24, cmd_seq: 11 });
  expect(page.number() === "75\u00B0" && page.status() === "", "confirmed");

  page = await dongle({ state: { target: 23.5 } });
  await page.press("up", 3);
  await page.tick(800);
  expect(page.number() === "77\u00B0" && page.values() === "[25]", "three presses, one POST");

  page = await dongle({ state: { target: 23.5 } });
  await page.press("up");
  await page.press("down");
  await page.tick(800);
  expect(page.number() === "74\u00B0" && page.commands().length === 0 && page.status() === "", "+ then - sends nothing");

  page = await dongle({ state: { target: 23.5 } });
  await page.press("up");
  await page.tick(800);
  await page.press("down");
  await page.tick(800);
  expect(page.values() === "[24,23.5]" && page.number() === "74\u00B0", "back to 23.5 after a send");

  page = await dongle({ state: { target: 23.5 }, hold: true });
  await page.press("up");
  await page.tick(800);
  await page.press("up");
  await page.tick(800);
  expect(page.values() === "[24]", "no second POST while one is unanswered");
  await page.release();
  expect(page.values() === "[24,24.5]" && page.number() === "76\u00B0", "the next leaves with the answer");

  // Half values: every press moves the \u00B0C the right way, in both step sizes, from one limit to the other.
  for (const step of [1, 0.5]) {
    page = await dongle({ state: { target: 16 }, caps: { target: { min: 16, max: 32, step } } });
    for (const [id, direction, end] of [["up", 1, 32], ["down", -1, 16]]) {
      let last = direction > 0 ? 16 : 32, presses = 0;
      while (!page.at(id) && presses < 60) {
        await page.press(id);
        const shown = page.number();
        await page.tick(800);
        const c = page.commands()[page.commands().length - 1].target;
        expect(shown === Math.round(c * 9 / 5 + 32) + "\u00B0" && page.number() === shown,
          "step " + step + " " + id + ": shows " + shown + " and sends " + c);
        expect((c - last) * direction > 0 && c >= 16 && c <= 32 && c % step === 0, "step " + step + " " + id + " from " + last + " to " + c);
        last = c;
        presses++;
      }
      expect(last === end && page.at(id), "step " + step + ": " + id + " ends at " + end);
      const count = page.commands().length;
      await page.press(id);
      await page.tick(800);
      expect(page.commands().length === count && !page.$(id).disabled, "at the limit a press does nothing");
    }
  }
  for (const [id, value] of [["up", 24], ["down", 23]]) {
    page = await dongle({ unit: "C", state: { target: 23.5 }, caps: { target: { min: 16, max: 32, step: 1 } } });
    await page.press(id);
    await page.tick(800);
    expect(page.commands()[0].target === value && page.number() === value + "\u00B0", "\u00B0C from 23.5 " + id);
  }

  // Refusals.
  page = await dongle({ state: { target: 23.5 }, command: [409, { error: "target outside 16..32" }] });
  await page.press("up");
  await page.tick(800);
  expect(page.number() === "74\u00B0" && page.status() === "target outside 61..90 \u00B0F" &&
    page.$("status-line").title === page.status() && !page.$("status-line").hidden, "a refused reply, in \u00B0F");
  await page.press("up");
  expect(page.status() === "waiting for the unit", "a new press takes the message away");

  for (const [keys, last, text] of [
    [{ error_seq: { target: 11 } }, undefined, "The unit did not take 75\u00B0."],
    [{ error_keys: ["target"], replaced_keys: ["target"] }, undefined, "Another command changed this."],
    [{ error_keys: ["target"] }, "set point 31.0 not sent (16.0..30.0)", "set point 88 \u00B0F not sent (61..86 \u00B0F)"]]) {
    page = await dongle({ state: { target: 23.5 } });
    await page.press("up");
    await page.tick(800);
    await page.state({ cmd_seq: 11 });
    expect(page.number() === "75\u00B0" && page.status() === "waiting for the unit", "finished without the value or an error: waited");
    await page.state(Object.assign({ extras: { turbo: false, last_error: last } }, keys));
    expect(page.number() === "74\u00B0" && page.status() === text, "the unit refuses: " + text);
  }

  // A lost answer: sent once, looked up once after 10 s.
  for (const status of [504, 0]) {
    page = await dongle({ state: { target: 23.5 }, command: [status, { error: "no answer" }] });
    await page.press("up");
    await page.tick(800);
    expect(page.number() === "75\u00B0" && page.status() === "waiting for the unit", status + ": kept");
    const gets = () => page.sent.filter((s) => s.key === URL_DONGLE).length;
    const before = gets();
    await page.tick(10000);
    expect(page.values() === "[24]" && gets() === before + 1 && page.number() === "74\u00B0" &&
      page.status() === "No answer from the unit yet.", status + ": one POST, a GET, a message");
  }
  page = await dongle({ state: { target: 23.5 }, command: [504, { error: "no answer" }] });
  await page.press("up");
  await page.tick(800);
  await page.state({ target: 24 });
  await page.tick(10000);
  expect(page.number() === "75\u00B0" && page.status() === "", "after 10 s a matching target ends the wait");

  // Order: a command never overtakes another; a waiting set point goes first.
  page = await dongle({ state: { target: 23.5 }, hold: true });
  await page.press("up");
  await page.tick(800);
  await page.press("up");
  page.tile("off").fire("click");
  await settle();
  expect(page.commands().length === 1, "nothing leaves while a POST is unanswered");
  await page.release();
  expect(page.commands().length === 2 && page.commands()[1].target === 24.5, "the second set point");
  await page.release();
  expect(page.commands().length === 3 && page.commands()[2].mode === "off", "then the mode");

  page = await dongle({ state: { target: 23.5 } });
  await page.press("up");
  page.tile("low").fire("click");
  await settle();
  expect(JSON.stringify(page.commands()) === '[{"target":24},{"fan":"low"}]', "a tile sends the waiting target first");

  page = await dongle({ state: { target: 23.5 } });
  await page.press("up");
  await page.fire("pagehide");
  expect(page.values() === "[24]" && page.sent.find((s) => s.key === URL_COMMAND).keepalive, "leaving sends the target");
  await page.tick(800);
  expect(page.commands().length === 1, "once");
  page = await dongle({ state: { target: 23.5 }, hold: true });
  await page.press("up");
  await page.tick(800);
  await page.press("up");
  await page.fire("pagehide");
  expect(page.values() === "[24,24.5]" && page.sent.filter((s) => s.key === URL_COMMAND)[1].keepalive,
    "leaving sends the newest press past an unanswered POST");

  // A request that never settles is given up after 15 s and the queue goes on.
  page = await dongle({ state: { target: 23.5 }, hold: true });
  await page.press("up");
  await page.tick(800);
  page.tile("low").fire("click");
  await settle();
  expect(page.commands().length === 1, "held");
  await page.tick(15000);
  expect(page.commands().length === 2 && page.commands()[1].fan === "low", "given up after 15 s");

  // The answer of an older command keeps newer presses; 429 is tried once more.
  page = await dongle({ state: { target: 23.5 }, hold: true });
  await page.press("up");
  await page.tick(800);
  await page.press("up");
  await page.release(409, { error: "offline" });
  expect(page.number() === "76\u00B0", "a newer press stays");
  await page.tick(800);
  expect(page.values() === "[24,24.5]", "and is sent");
  page = await dongle({ state: { target: 23.5 }, command: [429, { error: "too many commands, wait a moment" }] });
  await page.press("up");
  await page.tick(800);
  expect(page.values() === "[24]" && page.number() === "75\u00B0", "429: the value stays");
  await page.tick(2000);
  expect(page.values() === "[24,24]" && page.number() === "74\u00B0" && page.status() === "too many commands, wait a moment",
    "429: tried once more, then told");
  await page.tick(2000);
  expect(page.commands().length === 2, "no third try");

  // A state confirms only the command the dongle has finished.
  page = await dongle({ state: { target: 23.5 } });
  for (const id of ["up", "up", "down"]) {
    await page.press(id);
    await page.tick(800);
  }
  expect(page.values() === "[24,24.5,24]", "three commands");
  await page.state({ target: 24, cmd_seq: 11 });
  expect(page.number() === "75\u00B0" && page.status() === "waiting for the unit", "the first command's state confirms nothing else");
  await page.state({ target: 24.5, cmd_seq: 12 });
  expect(page.number() === "75\u00B0", "the number does not flicker");
  await page.state({ target: 24, cmd_seq: 13 });
  expect(page.number() === "75\u00B0" && page.status() === "", "confirmed by its own number");
  // The state may come before the reply.
  page = await dongle({ state: { target: 23.5 }, hold: true });
  await page.press("up");
  await page.tick(800);
  await page.state({ target: 24, cmd_seq: 11 });
  await page.release();
  expect(page.status() === "" && page.number() === "75\u00B0", "judged when the reply arrives");

  // A late reply does not revive what was dropped.
  for (const drop of [(p) => p.message({ type: "online", data: false }), (p) => p.state({ mode: "auto" })]) {
    page = await dongle({ state: { target: 23.5 }, hold: true, caps: { target: { min: 16, max: 32, step: 0.5, fixed_modes: ["auto"] } } });
    await page.press("up");
    await page.tick(800);
    await drop(page);
    expect(page.number() === "74\u00B0", "dropped: the reported value");
    await page.release(504, { error: "no answer" });
    await page.tick(10000);
    expect(page.number() === "74\u00B0" && page.status() === "The set temperature was not confirmed." &&
      page.$("up").disabled, "the late reply only frees the queue");
  }

  // Off, and a refusal of the set temperature as such: no buttons until the mode changes.
  page = await dongle({ state: { mode: "off" } });
  expect(page.$("up").disabled && page.$("down").disabled, "off: no steps");
  page = await dongle({ state: { target: 23.5 }, command: [409, { error: "no set temperature in fan mode" }] });
  await page.press("up");
  await page.tick(800);
  expect(page.$("up").disabled && page.number() === "74\u00B0" && page.status() === "no set temperature in fan mode", "locked");
  await page.state({ room: 20 });
  expect(page.$("up").disabled, "still locked in the same mode");
  await page.state({ mode: "heat" });
  expect(!page.$("up").disabled, "another mode frees the buttons");

  // A new mode's limits hold for a waiting set point.
  page = await dongle({ state: { target: 23.5 }, caps: { target: { min: 16, max: 32, step: 0.5, modes: { heat: [16, 24] } } } });
  await page.press("up", 4);
  await page.state({ mode: "heat" });
  expect(page.number() === "75\u00B0", "clamped to the new mode");
  await page.tick(800);
  expect(page.values() === "[24]", "and sent within it");

  // Mode, fan, swing and extras wait and fail too, and a refused choice does not stay on screen.
  const list = { key: "louver", writable: true, kind: "choice", available: true, name: "Louver", options: ["1", "2"] };
  page = await dongle({ caps: { extras: [list] }, state: { extras: { louver: "1" } } });
  const select = () => page.find("select")[0];
  page.root.all().find((e) => e.tag === "select").value = "2";
  select().fire("change");
  await settle();
  expect(page.commands()[0].louver === "2" && page.status() === "waiting for the unit", "an extra waits");
  await page.state({ cmd_seq: 11, error_keys: ["louver"] });
  expect(page.status() === "The unit did not take Louver." && select().value === "1", "told, and the old choice is back");
  page = await dongle({ caps: { extras: [list] }, state: { extras: { louver: "1" } }, command: [409, { error: "offline" }] });
  page.root.all().find((e) => e.tag === "select").value = "2";
  page.root.all().find((e) => e.tag === "select").fire("change");
  await settle();
  expect(page.find("select")[0].value === "1" && page.status() === "offline", "a refused reply builds the controls again");
  page = await dongle();
  page.tile("low").fire("click");
  await settle();
  await page.tick(10000);
  expect(page.status() === "No answer from the unit yet.", "a command the dongle never finishes");

  // No rebuild where nothing changed.
  page = await dongle();
  const tile = page.tile("low");
  await page.state({});
  await page.state({ room: 22 });
  expect(page.tile("low") === tile, "the same tiles");
  await page.state({ fan: "low" });
  expect(page.tile("low") !== tile && page.tile("low").attributes["aria-pressed"] === "true", "built again on a change");

  // The dongle's \u00B0C texts.
  const reword = vm.runInContext("TEMP.reword", page.context);
  for (const [text, shown] of [
    ["target outside 16..32", "target outside 61..90 \u00B0F"],
    ["bad target (17.0..30.0)", "bad target (63..86 \u00B0F)"],
    ["bad target (16..31, whole degrees)", "bad target (61..88 \u00B0F)"],
    ["setpoint outside 16..32", "setpoint outside 61..90 \u00B0F"],
    ["set point 31.0 not sent (16.0..30.0)", "set point 88 \u00B0F not sent (61..86 \u00B0F)"],
    ["cleaning: only power on is accepted", "cleaning: only power on is accepted"]]) {
    expect(reword(text, "F") === shown && reword(text, "C") === text, "reworded: " + text + " -> " + reword(text, "F"));
  }

  // Single presses up and down, then a rapid burst, against a unit that takes what it gets: the page, the reported
  // target and what was sent agree.
  page = await dongle({ state: { target: 22 } });
  const takes = async () => {
    const commands = page.commands();
    await page.state({ target: commands[commands.length - 1].target, cmd_seq: 10 + commands.length });
  };
  const agrees = (shown) => page.number() === shown + "\u00B0" && page.status() === "" &&
    Math.round(page.current.target * 9 / 5 + 32) === shown;
  for (const [id, shown] of [["up", 73], ["up", 74], ["down", 73]]) {
    await page.press(id);
    await page.tick(800);
    await takes();
    expect(agrees(shown), "single press " + id + " to " + shown);
  }
  await page.press("up", 9);
  await page.press("down", 2);
  await page.tick(800);
  await takes();
  expect(page.commands().length === 4 && agrees(80), "a rapid burst is one command with the last value");

  // Leaving: one POST with everything that waits, in order.
  const leaving = async (mode) => {
    const p = await dongle({ state: { target: 23.5 }, hold: true, caps: { modes: ["off", "cool", "dry"] } });
    await p.press("up");
    await p.tick(800);
    await p.press("up");
    p.tile(mode).fire("click");
    await settle();
    await p.fire("pagehide");
    return p;
  };
  for (const [mode, body] of [["dry", '{"target":24.5,"mode":"dry"}'], ["off", '{"mode":"off"}']]) {
    page = await leaving(mode);
    const posts = page.sent.filter((s) => s.key === URL_COMMAND);
    expect(posts.length === 2 && JSON.stringify(posts[1].body) === body && posts[1].keepalive,
      "one POST on leaving: " + body);
  }
  page = await dongle({ state: { target: 23.5 }, command: [429, { error: "too many commands, wait a moment" }] });
  await page.press("up");
  await page.tick(800);
  await page.fire("pagehide");
  expect(page.values() === "[24,24]" && page.sent.filter((s) => s.key === URL_COMMAND)[1].keepalive,
    "leaving during a 429 wait sends");
  await page.tick(2000);
  expect(page.commands().length === 2, "and the timer is gone");

  // Restored from the back/forward cache.
  page = await dongle({ state: { target: 23.5 } });
  await page.press("up");
  await page.fire("pagehide");
  const loads = () => page.sent.filter((s) => s.key === URL_DONGLE).length;
  const loaded = loads();
  await page.fire("pageshow", { persisted: false });
  expect(loads() === loaded, "a first showing loads nothing more");
  await page.fire("pageshow", { persisted: true });
  expect(loads() === loaded + 1 && page.number() === "75\u00B0", "restored: loaded again, the sent value stays");
  await page.press("up");
  expect(page.number() === "76\u00B0", "and the next press steps from it");
  page = await dongle({ state: { target: 23.5 } });
  await page.press("up");
  await page.fire("pagehide");
  await page.tick(10000);
  expect(page.number() === "74\u00B0" && page.status() === "No answer from the unit yet.", "given up after 10 s");

  // After a lost answer the same value goes again.
  page = await dongle({ state: { target: 23.5 }, command: [504, { error: "no answer" }] });
  await page.press("up");
  await page.tick(800);
  await page.press("down");
  await page.press("up");
  await page.tick(800);
  expect(page.values() === "[24,24]", "lost: sent again when asked again");

  // A GET that comes late does not put an older state back.
  page = await dongle({ state: { target: 23.5 }, command: [504, { error: "no answer" }] });
  await page.press("up");
  await page.tick(800);
  page.replies.hold.push(URL_DONGLE);
  await page.tick(10000);
  await page.state({ target: 24, room: 20 });
  await page.release();
  expect(page.number() === "75\u00B0" && page.$("room").textContent === "68 \u00B0F" && page.status() === "",
    "the newer socket state is kept and judged");

  // A lost answer of a mode, fan or extra command that took effect is not reported.
  page = await dongle({ command: [504, { error: "no answer" }] });
  page.tile("low").fire("click");
  await settle();
  await page.state({ fan: "low" });
  await page.tick(10000);
  expect(page.status() === "", "the state shows what was asked: no message");
  const turboButton = (p) => p.find("button").filter((b) => b.className === "second" && /^(On|Off)$/.test(b.textContent))[0];
  page = await dongle({ command: [504, { error: "no answer" }] });
  turboButton(page).fire("click");
  await settle();
  await page.state({ extras: { turbo: true } });
  await page.tick(10000);
  expect(page.commands()[0].turbo === true && page.status() === "", "an extra too");

  // The page's own later command replacing an earlier one is not news.
  page = await dongle({ caps: { modes: ["off", "cool", "dry"] } });
  turboButton(page).fire("click");
  await settle();
  page.tile("dry").fire("click");
  await settle();
  await page.state({ mode: "dry", cmd_seq: 12, error_keys: ["turbo"], replaced_keys: ["turbo"] });
  expect(page.commands().length === 2 && page.status() === "", "mode after turbo: silent");
  page = await dongle({ state: { target: 23.5 }, caps: { modes: ["off", "cool", "fan_only"] } });
  await page.press("up");
  page.tile("fan only").fire("click");
  await settle();
  await page.state({ mode: "fan_only", cmd_seq: 12, error_keys: ["target"], replaced_keys: ["target"] });
  expect(page.commands().length === 2 && page.status() === "", "fan only after a set point: silent");

  // A pending press is not dropped without a word, except for the mode the page asked for.
  for (const drop of [(p) => p.message({ type: "online", data: false }), (p) => p.state({ mode: "off" })]) {
    page = await dongle({ state: { target: 23.5 } });
    await page.press("up");
    await drop(page);
    expect(page.number() === "74\u00B0" && page.status() === "The set temperature was not confirmed.", "dropped and told");
  }
  page = await dongle({ state: { target: 23.5 } });
  await page.press("up");
  page.tile("off").fire("click");
  await settle();
  await page.state({ mode: "off" });
  expect(page.status() !== "The set temperature was not confirmed.", "the page asked for off itself");
  page = await dongle({ state: { target: 23.5 } });
  await page.state({ mode: "off" });
  expect(page.status() === "", "nothing pending: nothing said");

  // A command that went well builds nothing again; where the controls are built again, the focus stays on its control.
  page = await dongle();
  const focus = () => page.context.document.activeElement;
  const low = page.tile("low");
  low.focus();
  low.fire("click");
  await settle();
  await page.state({ cmd_seq: 11 });
  expect(page.tile("low") === low, "finished without a change: not built again");
  await page.state({ fan: "low" });
  expect(page.tile("low") !== low && focus() === page.tile("low"), "the focus is on the new tile");
  const off = turboButton(page);
  off.focus();
  await page.state({ extras: { turbo: true } });
  expect(turboButton(page) !== off && focus() === turboButton(page), "and on the new switch");

  // The fixed boxes.
  const css = file("app.css");
  expect(/\.setpoint \.value\{width:4\.5ch;flex:0 0 auto;/.test(css) && /\.status-line\{min-height:3em/.test(css) &&
    /\.step\{flex:none/.test(css) && /#room,#outdoor\{display:inline-block;min-width:6ch\}/.test(css), "nothing moves: the rules");

  // The account's unit on the account page.
  const account = { "GET session": signedIn, "GET tokens": [200, { tokens: [] }],
    "GET account": [200, { user: "alice", email: "a@example.org", confirmed: true, admin: false, mail: false, pending_email: null, unit: "C" }],
    "PATCH preferences": [200, { ok: true }] };
  page = await open("account", account);
  expect(page.$("unit").value === "C", "the select shows the account's unit");
  page.$("unit").value = "F";
  page.$("unit").fire("change");
  await settle();
  expect(page.sent.find((s) => s.key === "PATCH preferences").body.unit === "F" && page.$("said").textContent === "Saved.",
    "a change is saved");
  account["PATCH preferences"] = [503, { error: "the server is not ready, try again" }];
  page.$("unit").value = "C";
  page.$("unit").fire("change");
  await settle();
  expect(page.$("unit").value === "F" && page.text().includes("not ready"), "a refused save puts the old choice back");
}

async function main() {
  // Sign-up: one submission gives the line; the page waits and signs in when the dongle has linked.
  const replies = { "GET session": anonymous, "POST claims": [200, { ref: "r1", line: LINE }],
    "GET claims/r1": [200, { state: "waiting", text: null }], "POST claims/r1/session": [200, { user: "alice", csrf: "c" }] };
  let page = await open("signup", replies);
  expect(!page.$("form").hidden && page.$("linkcard").hidden, "sign-up starts with the form");
  expect(page.$("operator").textContent.includes("web.example.org"), "the privacy notice names who runs the server");
  expect(/administrator[^<]*user name is kept for 365 days/.test(file("signup.html")),
    "the privacy notice says how long an administrator's action is kept");
  expect(!/id="code"/.test(file("signup.html")) && !/id="code"/.test(file("dongles.html")), "no field for a cloud key");
  page.$("user").value = "alice";
  page.$("email").value = "a@example.org";
  page.$("password").value = "a long password";
  expect(page.$("form").fire("submit"), "the form is not sent by the browser itself");
  page.$("form").fire("submit");
  await settle();
  expect(page.sent.filter((s) => s.key === "POST claims").length === 1, "a second submit sends nothing");
  expect(page.$("form").hidden && !page.$("linkcard").hidden && page.text().includes(LINE) &&
    page.text().includes("It works once, for 30 minutes"), "the line, waiting");
  expect(page.tab["msb-signup"] && JSON.parse(page.tab["msb-signup"]).line === LINE &&
    !JSON.stringify(page.stored).includes("msb2") && page.moves.length === 0, "the line is kept for this tab only");
  // A reload shows the same waiting line and sends nothing.
  const again = await open("signup", replies, {}, {}, { "msb-signup": page.tab["msb-signup"] });
  expect(again.text().includes(LINE) && again.$("form").hidden && !again.sent.some((s) => s.key === "POST claims"),
    "a reload shows the line again");
  replies["GET claims/r1"] = [200, { state: "done", text: null }];
  await page.tick();
  expect(page.sent.some((s) => s.key === "POST claims/r1/session") && page.moves.includes("dongles.html") &&
    !("msb-signup" in page.tab), "done: signed in");
  page = await open("signup", { "GET session": anonymous, "GET claims/r1": [200, { state: "refused", text: "Could not create this account." }] },
    {}, {}, { "msb-signup": JSON.stringify({ ref: "r1", line: LINE }) });
  expect(!page.$("form").hidden && page.text().includes("Could not create this account.") && !("msb-signup" in page.tab),
    "refused: the form again, with the reason");

  // A 429 while the page polls is tried again; "Start again" gives the line up and brings the form back.
  const polled = { "GET session": anonymous, "GET claims/r1": [429, { error: "too many requests" }],
    "DELETE claims/r1": [409, { error: "a dongle is linking with this line" }] };
  const line = { "msb-signup": JSON.stringify({ ref: "r1", line: LINE }) };
  page = await open("signup", polled, {}, {}, Object.assign({}, line));
  expect(page.$("form").hidden && page.timers.length === 1 && "msb-signup" in page.tab, "429: the line stays, asked again");
  page.$("again").fire("click");
  await settle();
  expect(page.$("form").hidden && page.text().includes("a dongle is linking") && "msb-signup" in page.tab,
    "a line that is linking is not given up");
  polled["DELETE claims/r1"] = [200, { ok: true }];
  page.$("again").fire("click");
  await settle();
  expect(!page.$("form").hidden && page.$("linkcard").hidden && !("msb-signup" in page.tab) && !page.$("submit").disabled &&
    page.sent.filter((s) => s.key === "DELETE claims/r1").length === 2, "start again: the form is back");
  polled["GET claims/r1"] = [200, { state: "refused", text: "this line was cancelled" }];
  await page.tick();
  expect(!page.text().includes("cancelled") && page.timers.length === 0, "the given up line is not told");

  // Sign-in: reset text while mail is unset.
  page = await open("signin", { "GET session": anonymous });
  expect(!page.$("noreset").hidden && page.$("forgot").hidden, "sign-in says reset is not available");

  // Reset: only the unavailable text while mail is unset; the form otherwise.
  page = await open("reset", { "GET session": anonymous });
  expect(!page.$("unavailable").hidden && page.$("ask").hidden && page.$("set").hidden && page.$("confirm").hidden,
    "reset shows only the unavailable text");
  page = await open("reset", { "GET session": signedIn });
  expect(!page.$("ask").hidden && page.$("unavailable").hidden, "reset shows the address form");
  page = await open("reset", { "GET session": signedIn }, { hash: "#reset=" + "a".repeat(64) });
  expect(!page.$("set").hidden && page.$("ask").hidden, "a reset link shows the two password fields");

  // Dongle list: names as text, the empty state, the line on "Add a dongle".
  page = await open("dongles", { "GET session": signedIn,
    "GET dongles": [200, { dongles: [{ ref: REF, name: EVIL, status: "offline", room: 21, mode: "cool" }] }] });
  expect(page.text().includes(EVIL), "a dongle name appears as text");
  expect(page.find("img").length === 0, "no element is made from a name");
  expect(page.$("addcard").hidden, "the add card is closed at first");
  page.$("add").fire("click");
  await settle();
  expect(!page.$("addcard").hidden && page.sent.some((s) => s.key === "POST claims"), "Add asks for a line");

  // Add a dongle: the line, what the server says while it waits, and the dongle by its name.
  const adding = { "GET session": signedIn, "GET dongles": [200, { dongles: [] }],
    "POST claims": [200, { ref: "r2", line: LINE }],
    "GET claims/r2": [200, { state: "waiting", text: "this account has 20 dongles; remove one first" }] };
  page = await open("dongles", adding);
  page.$("add").fire("click");
  await settle();
  expect(page.text().includes(LINE) && !page.$("waiting").hidden &&
    page.text().includes("this account has 20 dongles; remove one first"), "the line, waiting, with the reason");
  page = await open("dongles", adding, {}, {}, { "msb-add": page.tab["msb-add"] });
  expect(page.text().includes(LINE) && !page.sent.some((s) => s.key === "POST claims"), "a reload shows the same line");
  adding["GET claims/r2"] = [200, { state: "done", text: null, dongle: REF, name: "" }];
  await page.tick();
  adding["GET claims/r2"] = [200, { state: "done", text: null, dongle: REF, name: "Hall unit" }];
  await page.tick();
  expect(page.$("said").textContent === "Hall unit is linked" && page.$("addcard").hidden && !("msb-add" in page.tab) &&
    !page.text().includes(LINE), "the linked dongle is named and the line is gone");
  page = await open("dongles", { "GET session": signedIn, "GET dongles": [200, { dongles: [] }] });
  expect(page.text().includes("Add a dongle") && page.text().includes("No dongles yet"), "empty state");

  // The banner of a failed load goes with the next good one.
  const list = { "GET session": signedIn, "GET dongles": [503, { error: "the server is not ready, try again" }] };
  page = await open("dongles", list);
  expect(page.text().includes("the server is not ready"), "a failed load says so");
  list["GET dongles"] = [200, { dongles: [] }];
  page.$("error").all().find((e) => e.tag === "button").fire("click");
  await settle();
  expect(page.$("error").hidden && !page.text().includes("not ready") && page.text().includes("No dongles yet"),
    "the next good load takes the banner away");

  // A kept line is shown to the account that made it alone.
  for (const [who, shown] of [["alice", true], ["mallory", false]]) {
    page = await open("dongles", { "GET session": signedIn, "GET dongles": [200, { dongles: [] }],
      "GET claims/r2": [200, { state: "waiting", text: null }] }, {}, {},
    { "msb-add": JSON.stringify({ ref: "r2", line: LINE, user: who }) });
    expect(page.text().includes(LINE) === shown && ("msb-add" in page.tab) === shown &&
      page.sent.some((s) => s.key === "GET claims/r2") === shown, "line kept by " + who);
  }

  await dongleChecks();

  // Sign-up closed: no form, the reason, and no link to it on the sign-in page.
  const closed = { "GET session": [200, { user: null, reset_available: false, signup_open: false }] };
  page = await open("signup", closed);
  expect(page.$("form").hidden && !page.$("closed").hidden, "closed sign-up shows no form");
  page = await open("signin", closed);
  expect(page.$("signup").hidden, "closed sign-up: no link on the sign-in page");
  page = await open("signin", { "GET session": [200, { user: null, reset_available: false, signup_open: true }] });
  expect(!page.$("signup").hidden && page.$("code").hidden, "open sign-up: the link, and no code field at first");

  // A second factor: the code field appears, and the code is sent with the next try.
  const coded = { "GET session": closed["GET session"],
    "POST session": (body) => (body.code ? [200, { user: "root" }] : [401, { error: "code_needed" }]) };
  page = await open("signin", coded);
  page.$("user").value = "root";
  page.$("password").value = "correct horse battery";
  page.$("form").fire("submit");
  await settle();
  expect(!page.$("code").hidden && !page.$("codelabel").hidden && !page.text().includes("code_needed"), "asks for the code");
  page.$("code").value = "123456";
  page.$("form").fire("submit");
  await settle();
  expect(page.sent.some((s) => s.key === "POST session" && s.body.code === "123456") && page.moves.includes("dongles.html"),
    "signs in with the code");

  // The administrator's switch and second factor.
  const factor = {
    "GET session": [200, { user: "root", csrf: "c", admin: true, notices: [], signup_open: false }],
    "GET account": [200, { user: "root", email: "r@example.org", confirmed: true, admin: true, mail: false, pending_email: null, totp: false }],
    "GET tokens": [200, { tokens: [] }], "GET admin/accounts?after=0": [200, { accounts: [], next: null }],
    "GET admin/blocked": [200, []],
    "GET admin/audit": [200, [{ id: 1, time: 1, admin: "console", action: "release", target: "alice", dongles: 1, address: "console" },
      { id: 2, time: 1, admin: "root", action: "signup_on", target: "", dongles: 0, address: "192.0.2.1" }]],
    "PUT admin/signup": [200, { ok: true, open: true }],
    "POST admin/totp/start": [200, { secret: "ABCDEFGH", link: "otpauth://totp/x?secret=ABCDEFGH" }],
    "POST admin/totp/confirm": [200, { ok: true, recovery: ["AAAABBBBCCCCDDDD"] }] };
  page = await open("account", factor);
  expect(!page.$("totpstart").hidden && page.$("totpoff").hidden && page.text().includes("Off:"), "a note while it is off");
  expect(page.text().includes("released a dongle of alice") && page.text().includes("opened sign-up"), "audit wording");
  expect(page.$("signupswitch").textContent === "Open sign-up", "sign-up is closed");
  page.$("signupswitch").fire("click");
  await settle();
  expect(page.sent.some((s) => s.key === "PUT admin/signup" && s.body.open === true) &&
    page.$("signupswitch").textContent === "Close sign-up", "the switch opens sign-up");
  page.$("totpstart").fire("click");
  await settle();
  expect(page.$("totpsecret").textContent === "ABCDEFGH" && !page.$("totpconfirm").hidden, "the secret is shown");
  page.$("totpcode").value = "123456";
  page.$("totpconfirm").fire("click");
  await settle();
  expect(!page.$("recovery").hidden && page.text().includes("AAAABBBBCCCCDDDD") && !page.$("totpoff").hidden &&
    page.$("totpsecret").textContent === "", "recovery codes once, the secret gone");

  // Too many wrong passwords end the sign-in: the page goes to sign-in.
  page = await open("account", { "GET session": signedIn, "GET tokens": [200, { tokens: [] }],
    "GET account": [200, { user: "alice", email: "a@example.org", confirmed: true, admin: false, mail: false, pending_email: null }],
    "PATCH account": [401, { error: "signed out after too many wrong passwords" }] });
  page.$("secret").fire("submit");
  await settle();
  expect(page.moves.includes("signin.html"), "signed out goes to sign-in");

  // A tab left open while another signs in as somebody else: its change is not sent under that account.
  const stale = [403, { error: "the page is out of date, reload it" }];
  const switched = { "GET session": signedIn, "GET tokens": [200, { tokens: [] }],
    "GET account": [200, { user: "alice", email: "a@example.org", confirmed: true, admin: false, mail: false, pending_email: null }],
    "PATCH preferences": stale };
  page = await open("account", switched);
  switched["GET session"] = [200, { user: "bob", account: 2, csrf: "d" }];
  page.$("unit").value = "C";
  page.$("unit").fire("change");
  await settle();
  expect(page.sent.filter((s) => s.key === "PATCH preferences").length === 1 && page.reloads() === 1,
    "somebody else is signed in: not sent again, the page loads anew");
  // The same person with a newer token: sent once more.
  const renewed = { ...switched, "GET session": signedIn };
  page = await open("account", renewed);
  renewed["PATCH preferences"] = (() => { let n = 0; return () => (n++ ? [200, { ok: true }] : stale); })();
  page.$("unit").value = "C";
  page.$("unit").fire("change");
  await settle();
  expect(page.sent.filter((s) => s.key === "PATCH preferences").length === 2 && page.reloads() === 0,
    "the same person: sent again with the current token");

  // The account was deleted and another made under its name: the same name is not the same person.
  const recreated = { ...switched, "GET session": signedIn };
  page = await open("account", recreated);
  recreated["GET session"] = [200, { user: "alice", account: 7, csrf: "d" }];
  page.$("unit").value = "C";
  page.$("unit").fire("change");
  await settle();
  expect(page.sent.filter((s) => s.key === "PATCH preferences").length === 1 && page.reloads() === 1,
    "a new account under the old name: not sent again, the page loads anew");

  // Sign out leaves the page only where the session is gone.
  for (const [status, body, gone] of [[200, { ok: true }, true], [401, { error: "sign in first" }, true],
    [429, { error: "too many requests, wait a moment" }, false], [503, { error: "the server is not ready, try again" }, false]]) {
    page = await open("account", { ...switched, "DELETE session": [status, body] }, {}, { "msb-push": "alice" });
    page.$("signout").fire("click");
    await settle();
    expect(page.moves.includes("signin.html") === gone && (page.stored["msb-push"] === "") === gone &&
      page.$("error").hidden === gone, "sign out answered " + status);
  }
  const offline = { ...switched, hold: ["DELETE session"] };
  offline["DELETE session"] = [200, { ok: true }];
  page = await open("account", offline, {}, { "msb-push": "alice" });
  page.$("signout").fire("click");
  await settle();
  await page.tick(15000);
  expect(!page.moves.includes("signin.html") && page.stored["msb-push"] === "alice" &&
    page.text().includes("Not signed out") && page.text().includes("Retry"), "no answer: still signed in, says so");

  // Account: the administrator's parts, and no self deletion for the administrator.
  const row = { id: 2, user: EVIL, email: "a@example.org", confirmed: false, disabled: false, admin: false, dongles: 1, blocked: 1 };
  page = await open("account", {
    "GET session": [200, { user: "root", csrf: "c", admin: true, notices: [{ id: "cert", text: "certificate ends soon", since: 1 }] }],
    "GET account": [200, { user: "root", email: "r@example.org", confirmed: false, admin: true, mail: true, pending_email: null }],
    "GET tokens": [200, { tokens: [{ id: 1, name: EVIL, created: 1, last_used: 1 }] }],
    "GET admin/accounts?after=0": [200, { accounts: [row], next: null }],
    "GET admin/blocked": [200, [{ ref: REF, account: 2, until: null }]],
    "GET admin/audit": [200, []] });
  expect(page.text().includes("certificate ends soon"), "open notices at the top");
  expect(!page.$("admin").hidden && page.$("delete").hidden, "administrator: lists shown, no account deletion");
  expect(!page.$("resend").hidden, "send the confirmation again while unconfirmed and mail is set");
  expect(page.text().includes("Disable") && page.text().includes("Unblock") && page.find("img").length === 0, "account actions, names as text");
  page = await open("account", { "GET session": signedIn,
    "GET account": [200, { user: "alice", email: "a@example.org", confirmed: true, admin: false, mail: false, pending_email: null }],
    "GET tokens": [200, { tokens: [] }] });
  expect(page.$("admin").hidden && !page.$("delete").hidden && page.$("resend").hidden, "ordinary account page");

  // Theme choice auto, light, dark, kept in localStorage.
  const stored = {};
  page = await open("signin", { "GET session": anonymous }, {}, stored);
  expect(!("data-theme" in page.documentElement.attributes), "auto sets no theme");
  page.$("theme").fire("click");
  expect(stored["msb-theme"] === "light" && page.documentElement.attributes["data-theme"] === "light", "light");
  page.$("theme").fire("click");
  expect(stored["msb-theme"] === "dark", "dark");
  page = await open("signin", { "GET session": anonymous }, {}, stored);
  expect(page.documentElement.attributes["data-theme"] === "dark", "the choice is kept");

  // A bot check on a background call reloads the page.
  page = await open("signin", { "GET session": [403, { challenge: true }] });
  expect(page.reloads() === 1, "cf-mitigated: challenge reloads");

  // Automations of one dongle.
  const rule = { id: 7, name: EVIL, enabled: true, trigger: { type: "time", at: "07:00", days: [1, 2, 3, 4, 5] },
    only_if: { power: null, from: null, to: null }, actions: { mode: "cool", target: 22.2222 }, notify: { on: false },
    next_due: 1800000000, last_fired: null, last_result: "" };
  const offers = { caps: true, protocol: "AUX", modes: ["cool"], fan: ["auto"], swing: [], target: { step: 0.5 },
    flags: [{ key: "turbo", type: "bool" }], self_clean: true, self_clean_note: "" };
  const listing = { name: "Office", automations: [rule], offers, timezone: null, place: false, warnings: [],
    pending: [{ field: "power", value: false, due: 1800000000, rule: "night", sent: false }] };
  const AUTO = "GET dongles/" + REF + "/automations";
  const about = { timezone: null, latitude: null, longitude: null, effective_timezone: null, has_place: false,
    filter_hours: null, run_hours: 12, filter_due: false };
  const automationReplies = { "GET session": signedIn, [AUTO]: [200, listing],
    ["GET dongles/" + REF + "/automation-settings"]: [200, about], "GET dongles": [200, { dongles: [] }],
    ["POST dongles/" + REF + "/automations"]: [200, { ok: true, id: 8, warnings: [] }],
    ["POST dongles/" + REF + "/automations/7/run"]: [200, { ok: true, result: "waiting" }],
    ["POST dongles/" + REF + "/automations/pair"]: [200, { ok: true, ids: [8, 9], warnings: [] }],
    ["DELETE dongles/" + REF + "/automation-pending/power"]: [200, { ok: true }] };
  page = await open("automations", automationReplies, { search: "?ref=" + REF });
  expect(page.text().includes("Weekdays at 07:00: cool, 72 \u00B0F") && page.find("img").length === 0,
    "the rule as a sentence, its name as text");
  expect(!page.$("needs").hidden && page.$("needs").textContent.includes("time zone"), "asks for a time zone first");
  expect(page.$("pending").all().some((e) => e.textContent.startsWith("switch off")), "the waiting setting is shown");
  expect(page.$("hours").textContent === "12" && page.$("copycard").hidden, "run hours; nothing to copy from");
  page.$("pending").all().find((e) => e.textContent === "Cancel").fire("click");
  await settle();
  expect(page.sent.some((s) => s.key === "DELETE dongles/" + REF + "/automation-pending/power"), "cancel");
  page.$("list").all().find((e) => e.textContent === "Run now").fire("click");
  await settle();
  expect(page.$("said").textContent.includes("Waiting"), "run now while away");
  page.$("new").fire("click");
  page.$("rulename").value = "warm";
  page.$("at").value = "06:30";
  page.$("a-power-v").value = "on";
  page.$("a-target-v").value = "72";
  page.$("editor").fire("submit");
  await settle();
  const made = page.sent.find((s) => s.key === "POST dongles/" + REF + "/automations");
  expect(made && made.body.trigger.at === "06:30" && made.body.actions.power === true &&
    made.body.actions.target === 22 && made.body.notify.on === false, "a new rule, the temperature sent in \u00B0C");
  // A value nobody typed is not saved: a room rule without a temperature, own channels with none chosen.
  const posts = () => page.sent.filter((s) => s.key === "POST dongles/" + REF + "/automations").length;
  page.$("new").fire("click");
  page.$("rulename").value = "cold";
  page.$("triggers").all().find((e) => e.textContent === "Room temperature").fire("click");
  let before = posts();
  page.$("editor").fire("submit");
  await settle();
  expect(posts() === before && page.text().includes("Give the room temperature"), "an empty room level is not sent as 0");
  page.$("level").value = "66";
  page.$("tell").fire("click");
  page.$("channels").value = "own";
  page.$("channels").fire("change");
  page.$("editor").fire("submit");
  await settle();
  expect(posts() === before && page.text().includes("Choose at least one way"), "no channel chosen is not saved");
  page.$("channeltiles").all().find((e) => e.textContent === "Website").fire("click");
  page.$("editor").fire("submit");
  await settle();
  expect(posts() === before + 1, "saved once a channel is chosen");
  page.$("onoff").fire("click");
  page.$("ontime").value = "07:00";
  page.$("offtime").value = "22:00";
  before = posts();
  page.$("pair").fire("submit");
  await settle();
  const paired = page.sent.filter((s) => s.key === "POST dongles/" + REF + "/automations/pair");
  expect(paired.length === 1 && posts() === before && paired[0].body.rules.length === 2 &&
    paired[0].body.rules[0].actions.power === true && paired[0].body.rules[1].actions.power === false,
    "on and off times are saved in one request");
  // A dongle that never said what it can do: only a notice is offered.
  page = await open("automations", Object.assign({}, automationReplies, { [AUTO]: [200, Object.assign({}, listing,
    { offers: { caps: false, note: "Open the dongle once while it is online" }, automations: [], pending: [] })] }),
    { search: "?ref=" + REF });
  page.$("new").fire("click");
  expect(page.$("a-power").hidden && page.$("a-mode").hidden && !page.$("nocaps").hidden &&
    page.$("nocaps").textContent.includes("Open the dongle once"), "only a notice without capabilities");
  page = await open("automations", automationReplies, { search: "" });
  expect(page.moves.includes("dongles.html"), "no dongle named: back to the list");

  // Account: time, place and notices. Dongles: unread notices.
  page = await open("account", { "GET session": signedIn, "GET tokens": [200, { tokens: [] }],
    "GET account": [200, { user: "alice", email: "a@example.org", confirmed: true, admin: false, mail: false, pending_email: null }],
    "GET automation-settings": [200, { timezone: "America/New_York", latitude: 26.6, longitude: -82.2, notify_web: true,
      notify_push: false, notify_mail: false, mail_available: false, mail_confirmed: true }],
    "GET push/subscriptions": [200, { subscriptions: [{ id: 1, service: "web.push.apple.com", created: 1, this: false }] }],
    "PATCH automation-settings": [200, { ok: true }] });
  expect(page.$("zone").value === "America/New_York" && page.$("notify_mail").disabled &&
    page.$("mailnote").textContent.includes("not set up"), "zone shown; mail greyed without a mail account");
  expect(page.text().includes("web.push.apple.com") && page.text().includes("Remove"), "devices with push listed");
  page.$("notify_push").fire("click");
  await settle();
  expect(page.sent.some((s) => s.key === "PATCH automation-settings" && s.body.notify_push === true), "a switch");
  // Allowing this browser also turns the account's Push switch on.
  const subscription = { toJSON: () => ({ endpoint: "https://web.push.apple.com/x", keys: { p256dh: "p", auth: "a" } }) };
  const registration = { pushManager: { subscribe: () => Promise.resolve(subscription),
    getSubscription: () => Promise.resolve(subscription) } };
  Object.assign(page.context.window, { PushManager: function () {}, atob,
    Notification: { permission: "default", requestPermission: () => Promise.resolve("granted") } });
  page.context.navigator.serviceWorker = { register: () => Promise.resolve(registration), ready: Promise.resolve(registration),
    getRegistration: () => Promise.resolve(registration) };
  page.replies["GET push/key"] = [200, { key: "AAAA" }];
  page.replies["POST push/subscriptions"] = [200, { ok: true, id: 2 }];
  const switchedOn = () => page.sent.filter((s) => s.key === "PATCH automation-settings" && s.body.notify_push === true).length;
  const switchedBefore = switchedOn();
  page.$("allowpush").fire("click");
  await settle();
  expect(page.sent.some((s) => s.key === "POST push/subscriptions" && s.body.p256dh === "p"), "this browser subscribed");
  expect(switchedOn() === switchedBefore + 1 && page.text().includes("This device gets push notices."),
    "allowing switches the account's Push on");
  const pushPosts = () => page.sent.filter((s) => s.key === "POST push/subscriptions");
  expect(pushPosts().some((s) => s.body.enroll === true), "Allow on this device enrols");
  // A visit renews without enrolling; refused because the device was removed elsewhere, the browser lets it go.
  let dropped = 0;
  subscription.unsubscribe = () => { dropped++; return Promise.resolve(true); };
  page.context.window.Notification.permission = "granted";
  await page.context.PUSH.renew("alice");
  expect(pushPosts().pop().body.enroll === undefined && dropped === 0 && page.stored["msb-push"] === "alice", "a visit renews");
  page.replies["POST push/subscriptions"] = [410, { error: "removed" }];
  await page.context.PUSH.renew("alice");
  expect(dropped === 1 && page.stored["msb-push"] === "", "a removed device forgets its subscription");
  expect(/Alerts to this device stop 12 hours after your last visit/.test(file("account.html")),
    "the page says when alerts stop");
  page = await open("dongles", { "GET session": signedIn, "GET dongles": [200, { dongles: [] }],
    "GET notices": [200, { unread: 1, notices: [{ id: 4, at: 1, ref: REF, text: EVIL, seen: false }] }],
    "POST notices/seen": [200, { ok: true }] });
  expect(!page.$("notecard").hidden && page.text().includes(EVIL) && page.find("img").length === 0, "unread notices as text");
  page.$("dismiss").fire("click");
  await settle();
  expect(page.sent.some((s) => s.key === "POST notices/seen" && s.body.up_to === 4) && page.$("notecard").hidden,
    "dismissed");
  expect(/id="automations"/.test(file("dongle.html")), "the dongle page leads to its automations");

  // Files: nothing from another origin, no inline script or style, motion rules for those who ask for less.
  for (const name of fs.readdirSync(WEB)) {
    if (name.endsWith(".png")) continue;
    const content = file(name).replace(/xmlns(:\w+)?="http:\/\/www\.w3\.org\/[^"]*"/g, "")
      .replace(/"http:\/\/www\.w3\.org\/2000\/svg"/g, "");
    expect(!/(https?:)?\/\/[a-z0-9-]+\.[a-z]{2,}/i.test(content.replace(/^\s*\/\/.*$/gm, "")), name + " names another origin");
    if (name.endsWith(".html")) {
      expect(!/<script(?![^>]*\bsrc=)/.test(content) && !/<style|\sstyle=|\son[a-z]+=/.test(content), name + " has inline script or style");
    }
  }
  const css = file("app.css");
  const reduced = css.slice(css.indexOf("@media (prefers-reduced-motion:reduce)"));
  expect(/\.wave\{animation:none\}/.test(reduced) && /transform:none/.test(reduced), "reduced motion stops wave and scaling");

  if (fails.length) {
    console.log(fails.join("\n"));
    console.log(fails.length + " of " + checks + " page checks failed");
    process.exit(1);
  }
  console.log(checks + " page checks passed");
}

main();
