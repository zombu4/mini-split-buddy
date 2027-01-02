// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The control page's scripts (web/app.js with web/common.js), run on the host against a stub page, a stub dongle and a
// clock the checks move by hand: which extras are sliders, and how every control behaves from a tap until the unit has
// confirmed it, the dongle or the unit has refused it, or 10 s have passed.
// Use: node check_app_page.js <directory of the unpacked pages (check_web.py)>
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const web = (name) => fs.readFileSync(path.join(process.argv[2], name), "utf8");
const scripts = [web("common.js"), web("app.js")];

let checks = 0;
const fails = [];
function expect(ok, what) {
  checks++;
  if (!ok) fails.push(what);
}

// As much of an element as the two scripts use. A range keeps its value as text, as a browser does; a select takes
// only the value of one of its options.
class Element {
  constructor(tag) {
    Object.assign(this, { tag, children: [], parent: null, className: "", id: "", hidden: false, disabled: false,
      text: "", dataset: {}, style: {}, attrs: {}, held: "" });
    this.classes = new Set();
    this.classList = { add: () => {}, remove: () => {},
      toggle: (c, on) => { if (on) this.classes.add(c); else this.classes.delete(c); } };
  }
  appendChild(e) { e.parent = this; this.children.push(e); return e; }
  insertBefore(e) { e.parent = this; this.children.unshift(e); return e; }
  remove() { this.parent.children = this.parent.children.filter((c) => c !== this); }
  get firstChild() { return this.children[0] || null; }
  set textContent(s) { this.text = String(s); this.children = []; }
  get textContent() { return this.text; }
  set value(v) {
    const s = String(v);
    if (this.tag !== "select" || this.children.some((o) => o.value === s)) this.held = s;
    else this.held = "";
  }
  get value() { return this.held; }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  blur() { this.blurred = true; }
  focus() {}
  addEventListener() {}
  closest() { return this.wrapper || (this.wrapper = new Element("div")); }
  all() { return this.children.reduce((out, c) => out.concat(c, c.all()), []); }
  matches(sel) {
    const attr = /^\[data-k="(.*)"\]$/.exec(sel);
    if (attr) return this.dataset.k === attr[1];
    if (sel === "option.unlisted") return this.tag === "option" && this.className === "unlisted";
    if (sel[0] === ".") return this.className.split(" ").indexOf(sel.slice(1)) >= 0;
    return sel.split(",").indexOf(this.tag) >= 0;
  }
  querySelector(sel) { return this.all().find((e) => e.matches(sel)) || null; }
}

const wait = () => new Promise((resolve) => setImmediate(resolve));
async function settle() { for (let i = 0; i < 20; i++) await wait(); }

const choice = (key, options, labels) =>
  ({ key, type: "number", writable: true, kind: "choice", available: true, options: options.map(String), labels });
const ANGLES = [1, 25, 50, 75, 100];
const angle = (key) => choice(key, ANGLES, ANGLES.map((a) => a + " %"));
const AUX_LOUVER = choice("vertical_louver", [0, 1, 2, 3, 4, 5, 7],
  ["swing", "top", "upper middle", "middle", "lower middle", "bottom", "stop"]);

// One control page. dongle.refuse: the reason the next commands are refused with; dongle.hold keeps their answers until
// answer() gives them; dongle.down fails the state reads, which dongle.reads counts. dongle.lose fails a POST on the
// network; dongle.stall leaves every request unanswered until the page aborts it, counted in dongle.aborted.
// dongle.busy answers as while an online check runs (src/busyweb.h): 503 to everything but the short /api/v1/info. An
// accepted command is answered with a number as the dongle gives it (src/apiv1.cpp), dongle.seq the last one; a state
// carries "cmd_seq" only where a check sets it.
// The checks read Celsius: the browser has that choice stored. "more" gives other device details and what the browser
// has stored instead.
async function open(protocol, extras, values, caps, more = {}) {
  const fixed = {};
  const stored = more.stored || { "msb-unit": "c" };
  const body = new Element("body");
  for (const m of web("index.html").matchAll(/ id="([^"]+)"/g)) (fixed[m[1]] = new Element("div")).id = m[1];
  const ops = new Element("section");
  // The line about a mode without a set temperature goes beside this one, under the readout.
  fixed.sending.parentNode = new Element("div");
  const document = {
    body, hidden: false, activeElement: null,
    getElementById: (id) => fixed[id],
    createElement: (tag) => new Element(tag),
    querySelector: () => ops,
    addEventListener: (_, f) => { document.listener = f; }
  };
  const dongle = { refuse: "", posts: [], hold: false, held: [], down: false, reads: 0, lose: false, stall: false,
    aborted: 0, seq: 0, busy: false, fail: 0 };
  const state = { protocol, link: true, valid: true, mode: "cool", target: 23, room: 24,
    extras: Object.assign({}, values) };
  const replies = {
    "/api/state": more.dev || { fahrenheit: false }, "/api/v1/info": { name: "AC" }, "/api/v1/capabilities": Object.assign({ extras }, caps), "/api/v1/state": state
  };
  const respond = (status, reply) => {
    const answer = JSON.stringify(reply);
    return { ok: status === 200, status, json: () => Promise.resolve(JSON.parse(answer)) };
  };
  const fetch = (url, options) => {
    let status = 200, reply = replies[url];
    const silent = () => new Promise((_, reject) => options.signal.addEventListener("abort", () => {
      dongle.aborted++;
      reject(new Error("aborted"));
    }));
    if (url === "/api/v1/state") {
      dongle.reads++;
      if (dongle.down) return Promise.reject(new Error("unreachable"));
    }
    if (dongle.stall && !(options && options.method === "POST")) return silent();
    if (dongle.fail && url === "/api/state") return Promise.resolve(respond(dongle.fail, {}));
    if (dongle.busy && url !== "/api/v1/info")
      return Promise.resolve(respond(503, { ok: false, error: "busy with an online update" }));
    if (options && options.method === "POST") {
      dongle.posts.push(options.body);
      if (dongle.lose) return Promise.reject(new Error("connection lost"));
      if (dongle.stall) return silent();
      reply = {};
      if (url === "/api/v1/command" && !dongle.refuse) reply = { seq: dongle.seq = (dongle.seq % 65535) + 1 };
      if (dongle.refuse) { status = 409; reply = { error: dongle.refuse }; }
      if (dongle.hold) {
        const taken = reply;
        return new Promise((resolve) => dongle.held.push((why) =>
          resolve(why ? respond(409, { error: why }) : respond(200, taken))));
      }
    }
    return Promise.resolve(respond(status, reply));
  };
  let time = 0, ids = 0;
  const timers = new Map();
  const setTimeout = (f, ms) => { timers.set(++ids, { f, at: time + ms }); return ids; };
  const clearTimeout = (id) => { timers.delete(id); };
  let event = null, source = null;
  function EventSource() {
    source = this;
    this.readyState = 1; this.addEventListener = (_, f) => { event = f; }; this.close = () => {};
  }
  // The page's own refreshes, by their interval: the checks run them by hand.
  const every = {};
  const window = { EventSource, localStorage: { getItem: (k) => (k in stored ? stored[k] : null),
    setItem: (k, v) => { stored[k] = v; } } };
  const context = vm.createContext({ document, window, EventSource, fetch, setTimeout, clearTimeout,
    setInterval: (f, ms) => { every[ms] = f; }, AbortController });
  for (const s of scripts) vm.runInContext(s, context);
  await settle();
  const row = (key) => fixed.extras.querySelector('[data-k="' + key + '"]');
  const page = {
    stored, document, dongle, row, state, replies,
    async refresh(ms) { every[ms](); await settle(); },
    // The stream breaks, as when the dongle closes it.
    broken() { source.onerror(); },
    box: (key) => row(key).querySelector("input"),
    // The switch is activated: "click" first, and only if that is not prevented the box is flipped and "change" comes.
    async tap(key) {
      const b = page.box(key);
      page.prevented = false;
      b.onclick({ preventDefault: () => { page.prevented = true; } });
      if (!page.prevented) { b.checked = !b.checked; b.onchange(); }
      await settle();
    },
    message: (key) => row(key).querySelector(".err"),
    // The two message lines inside the hero, the set point's first.
    heading: () => [fixed.msg.textContent, fixed.msgp.textContent].filter(Boolean).join("\n"),
    // The dongle reports the command it answered last as finished, with keys as the ones it did not take.
    async finished(keys, changes, more) {
      await page.report(changes || {}, Object.assign({ cmd_seq: dongle.seq, error_keys: keys }, more));
    },
    // The message line under the mode, fan or swing buttons.
    under: (key) => (fixed["e-" + key] || {}).textContent,
    action: () => fixed.actmsg.textContent,
    power: fixed.power,
    fixed,
    busy: (key) => page.box(key).attrs["aria-busy"] === "true",
    // The first held POST is answered: refused with a reason, taken without one.
    async answer(why) { dongle.held.shift()(why); await settle(); },
    range: (key) => row(key).querySelector("input"),
    select: (key) => row(key).querySelector("select"),
    now: (key) => row(key).querySelector(".now").textContent,
    err: (key) => row(key).querySelector(".err").textContent,
    ends: (key) => row(key).querySelector(".ends").children.filter((c) => c.tag === "span").map((c) => c.textContent),
    buttons: (key) => row(key).querySelector(".keys") ? row(key).querySelector(".keys").children : [],
    async pass(ms) {
      const until = time + ms;
      for (;;) {
        const due = [...timers].filter((t) => t[1].at <= until).sort((a, b) => a[1].at - b[1].at || a[0] - b[0])[0];
        if (!due) break;
        time = due[1].at;
        timers.delete(due[0]);
        due[1].f();
        await settle();
      }
      time = until;
    },
    // The dongle reports a changed state over the event stream.
    async report(changes, more) {
      Object.assign(state.extras, changes);
      Object.assign(state, more);
      event({ data: JSON.stringify(state) });
      await settle();
    },
    // The thumb is moved ("input"); release also lets go ("change").
    drag(key, index) { const r = page.range(key); r.value = index; r.oninput(); },
    async release(key, index) {
      page.drag(key, index);
      page.range(key).onchange();
      await settle();
    },
    async press(key, n) { page.buttons(key)[n].onclick(); await settle(); },
    // The thumb as drawn: lowest notch, index, label, and the label a screen reader gets (the same, but for the ends of
    // the horizontal angle).
    shows(key, min, index, text, spoken = text) {
      const r = page.range(key);
      return String(r.min) === String(min) && r.value === String(index) && page.now(key) === text &&
        r.attrs["aria-valuetext"] === spoken;
    }
  };
  return page;
}

const sent = (page) => page.dongle.posts.join(" ");

async function midea() {
  const extras = [angle("swing_angle_v"), angle("swing_angle_h")];
  let page = await open("Midea", extras, { swing_angle_v: 0, swing_angle_h: 50 });
  const v = "swing_angle_v", h = "swing_angle_h";
  expect(page.range(v).type === "range" && page.range(h).type === "range", "both angles are sliders");
  expect(page.range(v).step === 1 && page.range(v).max === 4, "one step for each position");
  expect(page.ends(v).join() === "Up,Down", "vertical ends");
  expect(page.ends(h).join() === "Left,Right", "horizontal ends");
  expect(page.buttons(v).length === 0, "no buttons beside an angle");
  expect(page.shows(v, -1, -1, "Default"), "0 is the Default notch below position 1");
  expect(page.shows(h, 0, 2, "50 %"), "a position has no extra notch");

  page.drag(v, 0);
  await page.pass(1000);
  expect(sent(page) === "" && page.now(v) === "1 %", "no command while the thumb is moved");
  page.range(v).onchange();
  await page.pass(699);
  expect(sent(page) === "", "not before 0.7 s");
  await page.pass(1);
  expect(sent(page) === '{"swing_angle_v":1}', "position 1 can be picked from Default");
  expect(page.shows(v, 0, 0, "1 %"), "what was sent stays until the unit reports it");
  await page.report({ swing_angle_v: 1 });
  await page.report({ swing_angle_v: 0 });
  expect(page.shows(v, -1, -1, "Default"), "after the report the unit's value is shown again");

  // Arrow keys: a change for each step, one command.
  page.dongle.posts.length = 0;
  await page.release(h, 1);
  await page.pass(300);
  await page.release(h, 0);
  await page.pass(700);
  expect(sent(page) === '{"swing_angle_h":100}', "steps in a row make one command");

  page.dongle.posts.length = 0;
  await page.release(v, -1);
  await page.pass(1000);
  expect(sent(page) === "", "the Default notch sends nothing");

  // A state that arrives during a drag leaves the thumb alone; 3 s after a drag without a release it is drawn.
  page = await open("Midea", extras, { swing_angle_v: 50, swing_angle_h: 50 });
  page.drag(v, 4);
  await page.report({ swing_angle_v: 25 });
  expect(page.range(v).value === "4" && page.now(v) === "100 %", "a report does not move a dragged thumb");
  await page.pass(2999);
  expect(page.range(v).value === "4", "still held before 3 s");
  await page.pass(1);
  expect(page.shows(v, 0, 1, "25 %"), "the reported value after 3 s");

  // The unit never takes it: given up after 10 s.
  await page.release(v, 3);
  await page.pass(700 + 9999);
  expect(page.shows(v, 0, 3, "75 %"), "the sent value is kept for 10 s");
  await page.pass(1);
  expect(page.shows(v, 0, 1, "25 %"), "then the reported value returns");

  // The dongle refuses.
  page.dongle.refuse = "no swing angle while off";
  await page.release(v, 4);
  await page.pass(700);
  expect(page.shows(v, 0, 1, "25 %"), "a refusal returns the thumb");
  expect(page.err(v) === "no swing angle while off", "with the reason in the row");

  // The unit refuses: "cmd_seq" and "error_keys" say so, "last_error" says why.
  page.dongle.refuse = "";
  await page.release(v, 4);
  await page.pass(700);
  await page.finished(["swing_angle_v"], { last_error: "unit refused swing_angle_v" });
  expect(page.shows(v, 0, 1, "25 %"), "a unit refusal returns the thumb");
  expect(page.err(v) === "unit refused swing_angle_v" && page.err(h) === "", "named in its own row only");
  await page.release(v, 2);
  await page.pass(700);
  expect(page.shows(v, 0, 2, "50 %"), "an old last_error does not drop a new value");
  await page.report({ last_error: undefined });
  expect(page.err(v) === "", "the row is clear once the error is gone");

  await page.report({ swing_angle_v: null, swing_angle_h: 10 });
  await page.pass(10000);
  expect(page.shows(v, -1, -1, "--"), "no reading");
  expect(page.shows(h, -1, -1, "10 %"), "an angle outside the positions is named");
  await page.report({}, { link: false });
  expect(page.range(v).disabled === true, "disabled while the unit does not answer");
}

// Horizontal angle 1 points the air right and 100 left, so the slider runs from 100 at its left end to 1 at its right.
async function horizontal() {
  const extras = [angle("swing_angle_v"), angle("swing_angle_h")];
  const h = "swing_angle_h", v = "swing_angle_v";
  let page = await open("Midea", extras, { swing_angle_v: 50, swing_angle_h: 50 });
  const spoken = ["100 %, left", "75 %", "50 %", "25 %", "1 %, right"];
  [100, 75, 50, 25, 1].forEach((a, i) => {
    page.drag(h, i);
    expect(page.now(h) === a + " %" && page.range(h).attrs["aria-valuetext"] === spoken[i],
      "horizontal notch " + i + " is " + a);
  });
  // The vertical one is not mirrored and names no direction.
  page.drag(v, 0);
  expect(page.now(v) === "1 %" && page.range(v).attrs["aria-valuetext"] === "1 %", "vertical notch 0 is 1");
  page.drag(v, 4);
  expect(page.now(v) === "100 %" && page.range(v).attrs["aria-valuetext"] === "100 %", "vertical notch 4 is 100");

  for (const [index, value] of [[0, 100], [1, 75], [4, 1]]) {
    page = await open("Midea", extras, { swing_angle_h: 50 });
    await page.release(h, index);
    await page.pass(700);
    expect(sent(page) === '{"swing_angle_h":' + value + "}", "horizontal notch " + index + " sends " + value);
  }

  page = await open("Midea", extras, { swing_angle_h: 100 });
  expect(page.shows(h, 0, 0, "100 %", "100 %, left"), "100 is at the left end");
  await page.report({ swing_angle_h: 25 });
  expect(page.shows(h, 0, 3, "25 %"), "25 is next to the right end");
  await page.report({ swing_angle_h: 1 });
  expect(page.shows(h, 0, 4, "1 %", "1 %, right"), "1 is at the right end");

  // Default stays one notch below the left end.
  await page.report({ swing_angle_h: 0 });
  expect(page.shows(h, -1, -1, "Default"), "horizontal Default");
  await page.release(h, -1);
  await page.pass(1000);
  expect(sent(page) === "", "the horizontal Default notch sends nothing");
  await page.release(h, 0);
  await page.pass(700);
  expect(sent(page) === '{"swing_angle_h":100}', "left from Default");
  page = await open("Midea", extras, { swing_angle_h: 0 });
  await page.release(h, 4);
  await page.pass(700);
  expect(sent(page) === '{"swing_angle_h":1}', "right from Default");
}

// A tapped switch shows the tapped position at once and takes one command until that one ends.
async function switches() {
  const flag = (key) => ({ key, type: "bool", writable: true, kind: "bool", available: true });
  const extras = [flag("turbo"), flag("power_limit"), flag("eco")];
  const off = { turbo: false, power_limit: false, eco: false };
  const open3 = () => open("Midea", extras, off);
  const t = "turbo", p = "power_limit", none = "The unit did not confirm.";
  const is = (page, key, on, busy) => page.box(key).checked === on && page.busy(key) === busy;

  let page = await open3();
  expect(page.row(t).className === "item bool", "a switch row takes the tap style");
  expect(page.row(t).querySelector(".err").attrs.role === "status", "the row's message is announced");
  page.document.activeElement = page.box(t);
  await page.tap(t);
  expect(sent(page) === '{"turbo":true}', "a tap sends one command");
  expect(is(page, t, true, true), "the tapped position shows at once, pending");
  expect(!page.box(t).blurred && !page.box(t).disabled, "it keeps the focus and stays enabled");
  // ARIA in HTML forbids aria-checked on a checkbox; the state announced is the native "checked".
  const plain = () => page.box(t).attrs["aria-checked"] === undefined;
  expect(!page.prevented && plain(), "no aria-checked on the checkbox");
  await page.tap(t);
  expect(page.prevented && is(page, t, true, true), "a further activation is prevented: box unchanged");
  await page.tap(t);
  expect(sent(page) === '{"turbo":true}' && is(page, t, true, true), "taps while pending send nothing");
  expect(!page.message(t).hidden, "the message line is always there");
  let writes = 0;
  const line = page.message(t);
  Object.defineProperty(line, "textContent", { get: () => line.text, set: (s) => { writes++; line.text = String(s); } });
  await page.report({}, { room: 24 });
  await page.report({}, { room: 25 });
  expect(writes === 0, "a message line is not written again with the same text");
  await page.report({}, { room: 25 });
  expect(is(page, t, true, true), "the old value with an unrelated change keeps it pending");
  await page.report({ turbo: true });
  expect(is(page, t, true, false) && page.err(t) === "", "the report of the new value confirms");
  await page.report({ turbo: false });
  expect(is(page, t, false, false) && plain(), "then the reported value is shown, also with the focus");
  await page.pass(10000);
  expect(page.err(t) === "", "no timer is left behind");
  page.dongle.posts.length = 0;
  await page.tap(t);
  expect(sent(page) === '{"turbo":true}', "a confirmed switch takes the next tap");

  // A state without the key is no report of "off".
  page = await open("Midea", extras, { turbo: true });
  await page.tap(t);
  await page.report({ turbo: undefined });
  expect(is(page, t, false, true), "a state without the key does not confirm an off tap");

  // "error_keys" with the command's number: the key itself, not one that contains it.
  page = await open3();
  await page.tap(p);
  await page.finished(["power_limit_value"], { last_error: "unit refused power_limit_value" });
  expect(is(page, p, true, true) && page.err(p) === "", "another key that contains the name is not a refusal");
  await page.finished(["power_limit"], { last_error: "no reply to power_limit" });
  expect(is(page, p, false, false) && page.err(p) === "no reply to power_limit", "a finished command in error_keys reverts");
  expect(page.err(t) === "", "in its own row only");
  page.dongle.hold = true;
  await page.tap(p);
  expect(page.err(p) === "", "the next tap clears the message");
  await page.report({}, { room: 26 });
  expect(is(page, p, true, true), "before the answer, an error that was there at the tap is not a refusal");
  await page.answer();
  page.dongle.hold = false;
  expect(is(page, p, true, true), "nor is it one on the state held when the POST is answered");
  await page.report({}, { room: 27 });
  expect(is(page, p, true, true), "nor on a later state that has not reached the command's number");
  await page.finished(["power_limit"], {}, { room: 28 });
  expect(is(page, p, false, false) && page.err(p) === "no reply to power_limit", "the finished command is refused");
  await page.tap(t);
  await page.finished(["turbo"], { last_error: "turbo not sent" });
  expect(is(page, t, false, false) && page.err(t) === "turbo not sent", "a dropped command reverts");

  // The dongle refuses the POST, or the request fails.
  page = await open3();
  page.dongle.refuse = "not allowed while off";
  await page.tap(t);
  expect(is(page, t, false, false), "a refused POST reverts");
  expect(page.err(t) === "The unit is off. Turn it on to change this.", "with the reason in the row");

  // A late refusal of an earlier tap leaves a newer one alone.
  page = await open3();
  page.dongle.hold = true;
  await page.tap(t);
  await page.report({ turbo: true });
  await page.tap(t);
  await page.answer("no status from the unit");
  expect(is(page, t, false, true), "a late refusal does not end a newer tap");
  await page.answer("no status from the unit");
  expect(is(page, t, true, false), "its own refusal does");

  // 10 s without the value: the state is read, and only then judged.
  page = await open3();
  await page.tap(t);
  let reads = page.dongle.reads;
  await page.pass(9999);
  expect(page.dongle.reads === reads && is(page, t, true, true), "still pending just before 10 s, nothing read");
  await page.pass(1);
  expect(page.dongle.reads === reads + 1, "at 10 s the state is read once");
  expect(is(page, t, false, false) && page.err(t) === none, "a fresh report without the value reverts");
  await page.report({ turbo: true });
  expect(is(page, t, true, false) && page.err(t) === "", "a late confirmation takes the message away");

  // The read itself brings the value; no event did.
  page = await open3();
  await page.tap(t);
  page.state.extras.turbo = true;
  await page.pass(10000);
  expect(is(page, t, true, false) && page.err(t) === "", "the read at 10 s confirms");

  // The read fails: nothing to judge by until a report arrives.
  page = await open3();
  await page.tap(t);
  page.dongle.down = true;
  await page.pass(10000);
  expect(is(page, t, true, true) && page.err(t) === "", "a failed read gives nothing up");
  await page.tap(t);
  expect(sent(page) === '{"turbo":true}', "and no second command goes out");
  await page.report({});
  expect(is(page, t, false, false) && page.err(t) === none, "the next report without the value reverts");

  // The rows are made again while pending (a property of the list changes; read after the protocol changed).
  for (const end of ["timeout", "refusal", "confirm"]) {
    page = await open3();
    page.dongle.hold = true;
    await page.tap(t);
    const before = page.box(t);
    extras[2].name = "Eco " + end;
    await page.report({}, { protocol: "Midea2" });
    expect(page.box(t) !== before && is(page, t, true, true), end + ": a rebuilt row is still pending");
    if (end === "timeout") {
      await page.answer();
      await page.pass(10000);
      expect(is(page, t, false, false) && page.err(t) === none, "the message goes to the rebuilt row");
    } else if (end === "refusal") {
      await page.answer("safe mode");
      expect(is(page, t, false, false) && page.err(t) === "The dongle is in safe mode and does not talk to the unit.",
        "a refused POST is shown in the rebuilt row");
    } else {
      await page.report({ turbo: true });
      expect(is(page, t, true, false), "and confirms");
    }
  }
}

// F04, F11: a list of keys in last_error, and an error that names none.
async function lastErrors() {
  const flag = (key) => ({ key, type: "bool", writable: true, kind: "bool", available: true });
  const extras = [flag("turbo"), flag("eco")];
  const open2 = () => open("Midea", extras, { turbo: false, eco: false });
  let page = await open2();
  await page.tap("eco");
  await page.finished(["turbo", "eco"], { last_error: "unit refused turbo, eco" });
  expect(!page.box("eco").checked && !page.busy("eco") && page.err("eco") === "unit refused turbo, eco",
    "the second key of a list reverts its switch");
  page = await open2();
  await page.tap("turbo");
  await page.report({ last_error: "no answer to the set command" });
  expect(page.busy("turbo"), "an error that names no key gives nothing up at once");
  await page.pass(10000);
  expect(page.err("turbo") === "The unit did not confirm. See Last setting not sent.", "but is told at 10 s");
  expect(page.fixed.dongle.children.some((c) => c.textContent === "no answer to the set command"),
    "and the error is whole in the Dongle card");
}

// F01-F03: a pointer that is down on a slider.
async function held() {
  const extras = [angle("swing_angle_v")];
  const v = "swing_angle_v";
  const fresh = () => open("Midea", extras, { swing_angle_v: 50 });
  let page = await fresh();
  page.dongle.hold = true;
  await page.release(v, 4);
  await page.pass(700);
  page.range(v).onpointerdown();
  page.drag(v, 1);
  await page.pass(700);
  await page.answer("safe mode");
  expect(page.range(v).value === "1" && sent(page) === '{"swing_angle_v":100}',
    "the answer to an earlier send leaves a second drag alone");
  page.dongle.hold = false;
  page.range(v).onpointerup();
  page.range(v).onchange();
  await page.pass(700);
  expect(sent(page) === '{"swing_angle_v":100} {"swing_angle_v":25}', "which is sent once it ends");

  page = await fresh();
  await page.release(v, 4);
  page.range(v).onpointerdown();
  page.drag(v, 0);
  page.drag(v, 4);
  await page.pass(2000);
  expect(sent(page) === "", "nothing is sent while the thumb is held");
  page.range(v).onpointerup();
  await page.pass(700);
  expect(sent(page) === '{"swing_angle_v":100}', "after the pointer is up, the released value once");

  page = await fresh();
  page.range(v).onpointerdown();
  page.drag(v, 4);
  await page.pass(5000);
  await page.report({ swing_angle_v: 25 });
  expect(page.range(v).value === "4", "a thumb held still over 3 s is not moved");
  page.range(v).onpointercancel();
  await page.pass(3000);
  expect(page.range(v).value === "1", "after the cancel the report is drawn");

  // A pointerup that never comes does not block the send for ever.
  page = await fresh();
  page.range(v).onpointerdown();
  await page.release(v, 4);
  await page.pass(40 * 700);
  expect(sent(page) === "", "waits up to the cap");
  await page.pass(700);
  expect(sent(page) === '{"swing_angle_v":100}', "then sends");
}

// F08, F10: requests without an answer.
async function unanswered() {
  const flag = (key) => ({ key, type: "bool", writable: true, kind: "bool", available: true });
  const extras = [flag("turbo"), angle("swing_angle_v"), choice("fan_step", [0, 1], ["auto", "low"]),
    { key: "level", type: "number", writable: true, kind: "number", available: true, min: 30, max: 100 }];
  const values = { turbo: false, swing_angle_v: 50, fan_step: 0, level: 60 };
  const fresh = () => open("Midea", extras, values);
  const t = "turbo", v = "swing_angle_v", none = "The unit did not confirm.", quiet = "The dongle did not answer.";
  const off = "The unit did not turn off.";

  let page = await fresh();
  page.dongle.stall = true;
  await page.tap(t);
  await page.pass(7999);
  expect(page.dongle.aborted === 0, "a POST waits 8 s");
  await page.pass(1);
  expect(page.dongle.aborted === 1, "then is aborted");
  await page.pass(8000);
  expect(page.dongle.aborted >= 2, "and so is the read after it");

  // A read that never settles does not keep "loading" set.
  page = await fresh();
  page.dongle.stall = true;
  let reads = page.dongle.reads;
  page.document.listener();
  await page.pass(8000);
  expect(page.dongle.aborted === 1, "a stalled read is aborted");
  page.dongle.stall = false;
  page.document.listener();
  await settle();
  expect(page.dongle.reads === reads + 1, "and the next refresh reads again");

  for (const kept of [true, false]) {
    page = await fresh();
    page.dongle.lose = true;
    if (kept) page.state.extras.turbo = true;
    reads = page.dongle.reads;
    await page.tap(t);
    expect(page.dongle.reads === reads + 1, "a lost POST is followed by a read");
    if (kept) expect(page.box(t).checked && !page.busy(t) && page.err(t) === "", "the dongle had it: the switch stays");
    else expect(page.box(t).checked && page.busy(t) && page.err(t) === "", "not reported yet: still pending");
    await page.pass(10000);
    expect(page.err(t) === (kept ? "" : none), "judged at 10 s");
    expect(sent(page) === '{"turbo":true}', "one POST");

    page = await fresh();
    page.dongle.lose = true;
    if (kept) page.state.extras.swing_angle_v = 100;
    await page.release(v, 4);
    await page.pass(700);
    expect(page.shows(v, 0, 4, "100 %") && page.err(v) === "", "the slider keeps what was sent");
    await page.pass(10000);
    expect(page.err(v) === (kept ? "" : none) && page.range(v).value === (kept ? "4" : "2"), "slider judged at 10 s");
    expect(sent(page) === '{"swing_angle_v":100}', "one slider POST");
    if (!kept) {
      await page.report({ swing_angle_v: 100 });
      expect(page.err(v) === "", "a late slider report takes the message away");
    }

    page = await fresh();
    page.dongle.lose = true;
    if (kept) page.state.extras.fan_step = 1;
    page.select("fan_step").value = "1";
    page.select("fan_step").onchange();
    await settle();
    expect(page.err("fan_step") === "", "list without an answer: nothing is said at once");
    await page.pass(10000);
    expect(page.err("fan_step") === (kept ? "" : none), "list judged at 10 s");
    await page.report({ fan_step: 1 });
    expect(page.err("fan_step") === "", "the list's message goes when the value arrives");

    page = await fresh();
    page.dongle.lose = true;
    if (kept) page.state.extras.level = 70;
    page.box("level").value = "70";
    page.row("level").querySelector("button").onclick();
    await settle();
    expect(page.err("level") === "", "number box without an answer: nothing is said at once");
    await page.pass(10000);
    expect(page.err("level") === (kept ? "" : none), "number box judged at 10 s");
    await page.report({ level: 70 });
    expect(page.err("level") === "", "the number box's message goes when the value arrives");

    page = await fresh();
    page.dongle.lose = true;
    if (kept) page.state.mode = "off";
    page.power.onclick();
    await settle();
    expect(page.heading() === "" && sent(page) === '{"power":false}', "power without an answer: nothing is said at once");
    await page.pass(10000);
    expect(page.heading() === (kept ? "" : off), "power judged at 10 s");
    await page.report({}, { mode: "off" });
    expect(page.heading() === "", "the power message goes when the state arrives");
  }

  // Detection: the page reads again and only then says that there was no answer.
  page = await fresh();
  page.dongle.lose = true;
  reads = page.dongle.reads;
  page.fixed.detect.onclick();
  page.fixed.confirm.all().find((e) => e.id === "confirmyes").onclick();
  await settle();
  expect(page.dongle.reads === reads + 1 && page.action() === quiet, "detection without an answer");
}

// How the page shows temperatures: Fahrenheit whatever the unit's own display shows, unless Celsius is chosen and kept
// in the browser; the choice sends nothing to the dongle.
async function temperatureUnit() {
  const caps = { modes: ["off", "cool"], target: { min: 16, max: 30, step: 1 } };
  const shows = (page, value, unit) => page.fixed.sp.textContent === value && page.fixed.unit.textContent === unit &&
    page.fixed.spinunit.textContent === unit;
  let page = await open("TCL", [], {}, caps, { dev: {}, stored: {} });
  expect(shows(page, "73", "\u00B0F"), "no display flag: Fahrenheit");
  page = await open("Midea", [], { fahrenheit: false }, caps, { dev: {}, stored: {} });
  expect(shows(page, "73", "\u00B0F"), "the unit's flag off: still Fahrenheit");
  page = await open("AUX", [], {}, caps, { dev: { fahrenheit: false }, stored: {} });
  expect(shows(page, "73", "\u00B0F"), "the flag of /api/state is not followed either");
  page = await open("TCL", [], {}, caps, { dev: {}, stored: { "msb-unit": "c" } });
  expect(shows(page, "23", "\u00B0C") && page.fixed.tunit.value === "c", "a kept choice of Celsius");
  page = await open("AUX", [], {}, caps, { stored: { "msb-unit": "f" } });
  expect(shows(page, "73", "\u00B0F") && page.fixed.tunit.value === "", "a kept choice of Fahrenheit");
  page.fixed.tunit.value = "c";
  page.fixed.tunit.onchange();
  expect(shows(page, "23", "\u00B0C") && page.stored["msb-unit"] === "c", "a choice is shown and kept");
  page.fixed.tunit.value = "";
  page.fixed.tunit.onchange();
  expect(shows(page, "73", "\u00B0F") && page.stored["msb-unit"] === "", "back to Fahrenheit");
  expect(page.dongle.posts.length === 0, "the choice is not sent to the dongle");
}

// M2: the 10 s of the set point and of mode, fan and swing are judged only on a state read after them, and the message
// goes when the value arrives.
async function notTaken() {
  const caps = { modes: ["off", "cool", "heat"], fan_modes: ["low", "high"], swing_modes: ["off", "vertical"],
    target: { min: 16, max: 30, step: 1 } };
  const cases = [
    { key: "target", old: 23, to: 24, text: "The unit did not take 24°.", act: (p) => p.fixed.up.onclick() },
    { key: "mode", old: "cool", to: "heat", text: "The unit did not take mode Heat.",
      act: (p) => p.fixed.mode.children.find((b) => b.dataset.v === "heat").onclick() },
    { key: "fan", old: "low", to: "high", text: "The unit did not take fan High.",
      act: (p) => p.fixed.fan.children.find((b) => b.dataset.v === "high").onclick() }
  ];
  for (const c of cases) {
    const fresh = async () => {
      const page = await open("Midea", [], {}, caps);
      await page.report({}, { [c.key]: c.old });
      page.dongle.lose = true;
      page.dongle.down = true;
      c.act(page);
      await page.pass(20000);
      return page;
    };
    const said = (p) => c.key === "target" ? p.heading() : p.under(c.key);
    let page = await fresh();
    expect(page.dongle.posts.length === 1 && said(page) === "", c.key + ": nothing is judged on the old state");
    await page.report({}, { room: 25 });
    expect(said(page) === c.text, c.key + ": the next state without the value says so");
    await page.report({}, { [c.key]: c.to });
    expect(said(page) === "", c.key + ": the message goes when the value arrives");
    page = await fresh();
    await page.report({}, { [c.key]: c.to });
    expect(said(page) === "", c.key + ": a first state with the value says nothing");

    // With a dongle that answers, the state read at 10 s judges.
    page = await open("Midea", [], {}, caps);
    await page.report({}, { [c.key]: c.old });
    page.state[c.key] = c.old;
    c.act(page);
    await page.pass(20000);
    expect((c.key === "target" ? page.heading() : page.under(c.key)) === c.text, c.key + ": told after 10 s");
  }
}

// M3 and Addendum 17 critique B2: a lost POST has no number, so it is judged by value and time, not by the error.
async function refusedAndLost() {
  const v = "swing_angle_v";
  const page = await open("Midea", [angle(v)], { swing_angle_v: 50 });
  page.dongle.lose = true;
  await page.release(v, 4);
  page.state.extras.last_error = "unit refused swing_angle_v";
  await page.pass(700);
  expect(page.shows(v, 0, 4, "100 %") && page.err(v) === "", "without a number the error alone ends nothing");
  await page.pass(10000);
  expect(page.shows(v, 0, 2, "50 %") && page.err(v) === "unit refused swing_angle_v", "at 10 s the value goes back");
  await page.pass(10000);
  expect(page.err(v) === "unit refused swing_angle_v", "and the refusal stays named");
}

// M5, M6: a key followed by ";" is named; a long message is cut to its room and kept whole in "title".
async function longMessages() {
  const flag = (key) => ({ key, type: "bool", writable: true, kind: "bool", available: true });
  const page = await open("Midea", [flag("breeze_away")], { breeze_away: false });
  await page.tap("breeze_away");
  const two = "unit refused breeze_away; swing_angle_v not sent";
  await page.finished(["breeze_away"], { last_error: two });
  expect(!page.busy("breeze_away") && page.err("breeze_away") === two, "a key before ';' is named");
  expect(page.message("breeze_away").title === two, "the whole message is its title");
  const rule = /#extras \.item \.err\s*\{[^}]*\}/.exec(web("app.css"));
  expect(!!rule && /-webkit-line-clamp:\s*2/.test(rule[0]) && /overflow:\s*hidden/.test(rule[0]), "two lines at most");
}

// Round 12 R1: a lost POST whose following read hangs comes after the 10 s; the value is still said to be unconfirmed.
async function lostLate() {
  const v = "swing_angle_v", none = "The unit did not confirm.";
  const fresh = () => open("Midea", [angle(v)], { swing_angle_v: 50 });
  let page = await fresh();
  page.dongle.stall = true;
  await page.release(v, 4);
  // POST aborted at 8 s, the read after it at 16 s; the 10 s start then.
  await page.pass(700 + 25999);
  expect(page.shows(v, 0, 4, "100 %") && page.err(v) === "", "pending until 10 s after the lost send's read");
  page.dongle.stall = false;
  await page.pass(1);
  expect(page.err(v) === none && page.shows(v, 0, 2, "50 %"), "aborted POST and hung read: did not confirm");
  await page.report({ swing_angle_v: 100 });
  expect(page.err(v) === "", "and the message goes when the value arrives");

  // The value was reported while the request was still open, and changed again: nothing is unconfirmed.
  page = await fresh();
  page.dongle.stall = true;
  await page.release(v, 4);
  await page.pass(700);
  await page.report({ swing_angle_v: 100 });
  await page.report({ swing_angle_v: 25 });
  await page.pass(26000);
  expect(page.err(v) === "", "a value that was reported is not called unconfirmed");
}

// Round 12 R2: a message's entry ends with the next command of its setting, and with a detection.
async function oldEntries() {
  const none = "The unit did not confirm.";
  const level = { key: "level", type: "number", writable: true, kind: "number", available: true, min: 30, max: 100 };
  const set = async (page, value) => {
    page.box("level").value = value;
    page.row("level").querySelector("button").onclick();
    await settle();
  };
  let page = await open("Midea", [level], { level: 60 });
  page.dongle.stall = true;
  await set(page, "70");
  page.dongle.stall = false;
  page.dongle.lose = true;
  await set(page, "80");
  expect(page.err("level") === "", "the newer command was not answered: still waiting");
  await page.pass(10000);
  expect(page.err("level") === none, "and is judged");
  await page.report({ level: 70 });
  expect(page.err("level") === none, "the older command's value does not clear the newer message");
  await page.report({ level: 80 });
  expect(page.err("level") === "", "its own value does");

  page = await open("Midea", [level], { level: 60 });
  page.dongle.lose = true;
  await set(page, "70");
  page.power.onclick();
  await settle();
  await page.pass(10000);
  expect(page.heading() === "The unit did not turn off." && page.err("level") === none, "two unconfirmed messages");
  page.dongle.lose = false;
  page.fixed.detect.onclick();
  page.fixed.confirm.all().find((e) => e.id === "confirmyes").onclick();
  await settle();
  expect(page.heading() === "" && page.err("level") === "", "detection takes the messages and their entries away");
}

// One 10 s timer per control. A mode, fan or swing tapped again before the first
// answer is judged 10 s after the answer to the last tap, not after an earlier one.
async function repeatTap() {
  const caps = { modes: ["off", "cool", "heat"], fan_modes: ["low", "high"], swing_modes: ["off", "vertical"] };
  const cases = [["mode", "cool", "heat", "mode Heat"], ["fan", "low", "high", "fan High"],
    ["swing", "off", "vertical", "swing Up-down"]];
  for (const [key, old, to, words] of cases) {
    const page = await open("Midea", [], {}, caps);
    await page.report({}, { [key]: old });
    page.dongle.hold = true;
    const tap = async () => { page.fixed[key].children.find((b) => b.dataset.v === to).onclick(); await settle(); };
    await tap();
    await tap();
    await page.answer();
    await page.pass(5000);
    await page.answer();
    await page.pass(9999);
    expect(page.under(key) === "", key + ": tapped twice, nothing is said before 10 s from the last answer");
    await page.pass(1);
    expect(page.under(key) === "The unit did not take " + words + ".", key + ": tapped twice, told at 10 s");
  }
}

// Addendum 15 D2: a switch's or slider's "did not confirm" message ends when a detection starts.
async function detectionClears() {
  const t = "turbo", v = "swing_angle_v", none = "The unit did not confirm.";
  const extras = [{ key: t, type: "bool", writable: true, kind: "bool", available: true }, angle(v)];
  const detect = async (page) => {
    page.dongle.lose = false;
    page.fixed.detect.onclick();
    page.fixed.confirm.all().find((e) => e.id === "confirmyes").onclick();
    await settle();
  };
  const fresh = async () => {
    const page = await open("Midea", extras, { turbo: false, swing_angle_v: 50 });
    await page.tap(t);
    page.dongle.lose = true;
    await page.release(v, 4);
    await page.pass(20000);
    expect(page.err(t) === none && page.err(v) === none, "switch and slider not confirmed");
    return page;
  };
  let page = await fresh();
  await detect(page);
  expect(page.err(t) === "", "detection takes the switch's message away");
  expect(page.err(v) === "", "detection takes the slider's message away");

  // A refusal that has replaced the slider's message is not this message: it stays, also if detection is refused.
  page = await fresh();
  await page.report({ last_error: "unit refused swing_angle_v" });
  page.dongle.refuse = "safe mode";
  await detect(page);
  expect(page.err(v) === "unit refused swing_angle_v", "a refusal is not taken away by detection");
}

// Addendum 16: every control through every outcome. A control: how a command is made ("act", "again": a second, newer
// one), what the state shows once the unit has taken it, where its message stands, and the words for no confirmation.
const CAPS = { modes: ["off", "cool", "heat", "dry"], fan_modes: ["low", "medium", "high"],
  swing_modes: ["off", "vertical", "horizontal"], target: { min: 16, max: 30, step: 1 } };
const flagOf = (key) => ({ key, type: "bool", writable: true, kind: "bool", available: true });
const LEVEL = { key: "level", type: "number", writable: true, kind: "number", available: true, min: 30, max: 100 };
const ALL = [flagOf("turbo"), angle("swing_angle_v"), AUX_LOUVER, choice("fan_step", [0, 1, 2], ["auto", "low", "high"]), LEVEL];
const BEFORE = { turbo: false, swing_angle_v: 50, vertical_louver: 3, fan_step: 0, level: 60 };
const OTHER = "Another command changed this. Your choice was not kept.", NOANSWER = "No answer from the unit yet.";
const NONE = "The unit did not confirm.", SAFE = "The dongle is in safe mode and does not talk to the unit.";

const everything = async () => {
  const page = await open("Midea", ALL, BEFORE, CAPS);
  await page.report({}, { fan: "low", swing: "off" });
  return page;
};
const click = async (e) => { e.onclick(); await settle(); };
const segment = (key, v) => (page) => click(page.fixed[key].children.find((b) => b.dataset.v === v));
const top = (key) => ({ said: (page) => page.under(key), takes: (v) => [{}, { [key]: v }] });
const row = (key) => ({ said: (page) => page.err(key), takes: (v) => [{ [key]: v }, {}] });
const slide = (i) => async (page) => { await page.release("swing_angle_v", i); await page.pass(700); };
const pick = (v) => async (page) => { page.select("fan_step").value = v; page.select("fan_step").onchange(); await settle(); };
const box = (v) => async (page) => { page.box("level").value = v; await click(page.row("level").querySelector("button")); };
const CONTROLS = [
  { key: "target", said: (p) => p.heading(), takes: (v) => [{}, { target: v }], value: 24, value2: 25,
    act: async (p) => { await click(p.fixed.up); await p.pass(800); },
    again: async (p) => { await click(p.fixed.up); await p.pass(800); },
    none: "The unit did not take 24°.", none2: "The unit did not take 25°.", line: "set point 24.0 not sent (16.0..30.0)" },
  Object.assign({ key: "mode", value: "heat", value2: "dry", act: segment("mode", "heat"), again: segment("mode", "dry"),
    none: "The unit did not take mode Heat.", none2: "The unit did not take mode Dry.", line: "mode not sent" }, top("mode")),
  Object.assign({ key: "fan", value: "high", value2: "medium", act: segment("fan", "high"),
    again: segment("fan", "medium"), none: "The unit did not take fan High.", none2: "The unit did not take fan Medium.",
    line: "fan speed not sent" }, top("fan")),
  Object.assign({ key: "swing", value: "vertical", value2: "horizontal", act: segment("swing", "vertical"),
    again: segment("swing", "horizontal"), none: "The unit did not take swing Up-down.",
    none2: "The unit did not take swing Left-right.", line: "swing not sent" }, top("swing")),
  // Nothing in "last_error" names power. A second press before a report sends the same again.
  { key: "power", said: (p) => p.heading(), takes: (v) => [{}, { mode: v ? "cool" : "off" }], value: false, value2: false,
    act: (p) => click(p.power), again: (p) => click(p.power), none: "The unit did not turn off.",
    none2: "The unit did not turn off." },
  // A switch takes no second command while one is pending: the newer one follows the report of the first.
  Object.assign({ key: "turbo", value: true, value2: false, act: (p) => p.tap("turbo"), again: (p) => p.tap("turbo"),
    between: true, none: NONE, none2: NONE, line: "turbo not sent" }, row("turbo")),
  Object.assign({ key: "swing_angle_v", value: 100, value2: 75, act: slide(4), again: slide(3), none: NONE, none2: NONE, passive: true,
    line: "unit refused swing_angle_v" }, row("swing_angle_v")),
  Object.assign({ key: "vertical_louver", value: 7, value2: 0, act: (p) => p.press("vertical_louver", 1),
    again: (p) => p.press("vertical_louver", 0), none: NONE, none2: NONE, passive: true, line: "vertical_louver not sent" },
    row("vertical_louver")),
  Object.assign({ key: "fan_step", value: 1, value2: 2, act: pick("1"), again: pick("2"), none: NONE, none2: NONE,
    line: "fan_step not sent, unit off" }, row("fan_step")),
  Object.assign({ key: "level", value: 70, value2: 80, act: box("70"), again: box("80"), none: NONE, none2: NONE,
    line: "unit refused level" }, row("level"))
];
const confirmDetection = async (page) => {
  page.fixed.detect.onclick();
  await click(page.fixed.confirm.all().find((e) => e.id === "confirmyes"));
};
const commands = (page) => page.dongle.posts.filter((b) => b).length;

const OUTCOMES = {
  async confirmed(c, page, is) {
    await c.act(page);
    await page.report(...c.takes(c.value));
    await page.pass(20000);
    is(c.said(page) === "" && commands(page) === 1, "one command, no message");
  },
  async refused(c, page, is) {
    page.dongle.refuse = "safe mode";
    await c.act(page);
    is(c.said(page) === SAFE, "the POST's reason at once");
    await page.pass(20000);
    is(c.said(page) === SAFE, "and it stays");
    if (!c.line) return;
    page = await everything();
    await c.act(page);
    await page.finished([c.key], { last_error: c.line });
    is(c.said(page) === c.line, "last_error: " + c.line);
    await page.report(...c.takes(c.value));
    // A slider row names its key for as long as "last_error" does, command or not.
    if (c.passive) {
      is(c.said(page) === c.line, "a slider row keeps naming the error while the dongle reports it");
      await page.report({ last_error: undefined });
    }
    is(c.said(page) === "", "a value that arrives after all takes it away");
  },
  async lost(c, page, is) {
    page.dongle.lose = true;
    await c.act(page);
    await page.pass(9999);
    is(c.said(page) === "", "a lost POST is not judged before 10 s");
    await page.pass(1);
    is(c.said(page) === c.none && commands(page) === 1, "then unconfirmed, sent once");
  },
  async unconfirmed(c, page, is) {
    await c.act(page);
    await page.pass(9999);
    is(c.said(page) === "", "nothing before 10 s");
    await page.pass(1);
    is(c.said(page) === c.none, "told at 10 s");
    await page.report(...c.takes(c.value));
    is(c.said(page) === "", "a late value takes it away");
  },
  async older(c, page, is) {
    page.dongle.hold = true;
    await c.act(page);
    if (c.between) await page.report(...c.takes(c.value));
    await c.again(page);
    is(commands(page) === 2, "two commands");
    await page.answer("safe mode");
    is(c.said(page) === "", "the older command's refusal says nothing");
    await page.answer();
    await page.pass(9999);
    is(c.said(page) === "", "the 10 s run from the newer answer");
    await page.pass(1);
    // The same value twice (power): the state read at 10 s still lacks it.
    is(c.said(page) === c.none2, "and judge the newer value");
  },
  async detected(c, page, is) {
    await c.act(page);
    await confirmDetection(page);
    await page.pass(20000);
    is(c.said(page) === "", "nothing pending survives an accepted detection");
    page = await everything();
    await c.act(page);
    await page.pass(10000);
    await confirmDetection(page);
    is(c.said(page) === "", "nor does a message");
    page = await everything();
    page.dongle.hold = true;
    await c.act(page);
    page.dongle.hold = false;
    await confirmDetection(page);
    await page.answer("safe mode");
    is(c.said(page) === "", "nor an answer still under way");
  },
  async detectionRefused(c, page, is) {
    await c.act(page);
    page.dongle.refuse = "safe mode";
    await confirmDetection(page);
    await page.pass(10000);
    is(c.said(page) === c.none, "what was pending is still judged");
    await confirmDetection(page);
    is(c.said(page) === c.none, "and its message stays");
  }
};

async function table() {
  for (const c of CONTROLS) {
    for (const [outcome, run] of Object.entries(OUTCOMES)) {
      const is = (ok, what) => expect(ok, "table " + c.key + " / " + outcome + ": " + what);
      try {
        await run(c, await everything(), is);
      } catch (e) {
        is(false, e.message);
      }
    }
  }
}

// Addendum 16, critique: the cases between the controls.
async function between() {
  // A report that confirms before the POST is answered ends the entry; a refusal is still told (B4).
  let page = await everything();
  page.dongle.hold = true;
  await segment("mode", "heat")(page);
  await page.report({}, { mode: "heat" });
  await page.answer("safe mode");
  expect(page.under("mode") === SAFE, "a refusal after the confirming report is told");

  // The selected value tapped again: confirmed by the next state.
  page = await everything();
  await segment("mode", "cool")(page);
  await page.pass(20000);
  expect(page.under("mode") === "" && commands(page) === 1, "the same value tapped is not called unconfirmed");

  // A lost POST and a failed read: nothing is judged on the old state.
  page = await everything();
  page.dongle.lose = true;
  page.dongle.down = true;
  await page.press("vertical_louver", 1);
  await page.pass(20000);
  expect(page.err("vertical_louver") === "", "lost POST, failed read: still waiting");
  await page.report({});
  expect(page.err("vertical_louver") === NONE, "judged on the next report");

  // Rows made again: the message and the pending command go with them.
  page = await everything();
  await box("70")(page);
  await page.pass(10000);
  await box("80")(page);
  await page.tap("turbo");
  await page.pass(10000);
  ALL[0] = Object.assign({}, ALL[0], { name: "Boost" });
  const before = page.box("turbo");
  await page.report({}, { protocol: "Midea2" });
  expect(page.box("turbo") !== before && page.err("turbo") === NONE && page.err("level") === NONE,
    "rebuilt rows show their messages");
  ALL[0] = flagOf("turbo");

  // Detection while a set point or a slider position is still held back: neither is sent.
  page = await everything();
  await click(page.fixed.up);
  await page.release("swing_angle_v", 4);
  await confirmDetection(page);
  await page.pass(20000);
  expect(commands(page) === 0 && page.heading() === "" && page.err("swing_angle_v") === "",
    "nothing held back is sent after a detection");
  expect(page.shows("swing_angle_v", 0, 2, "50 %"), "and the thumb shows the reported value");

  // A detection without an answer that the dongle is running: the same as accepted.
  page = await everything();
  await page.tap("turbo");
  page.dongle.lose = true;
  const info = page.replies["/api/v1/info"];
  info.detecting = true;
  await confirmDetection(page);
  await page.pass(20000);
  expect(page.err("turbo") === "" && !page.busy("turbo"), "a running detection without an answer ends what was pending");

  // Power off ends a pending mode, fan or swing; a mode ends a pending power.
  page = await everything();
  await segment("mode", "heat")(page);
  await segment("fan", "high")(page);
  await segment("swing", "vertical")(page);
  await click(page.power);
  await page.report({}, { mode: "off" });
  await page.pass(20000);
  expect(page.under("mode") === "" && page.under("fan") === "" && page.under("swing") === "" && page.heading() === "",
    "power off ends the mode, fan and swing commands");
  page = await everything();
  await click(page.power);
  await segment("mode", "heat")(page);
  await page.report({}, { mode: "heat" });
  await page.pass(20000);
  expect(page.heading() === "", "a mode ends the pending power off");

  // Set point and power share the hero, one line each; a command of another control clears neither.
  page = await everything();
  await click(page.fixed.up);
  await page.pass(800);
  await click(page.power);
  await page.pass(10000);
  const both = "The unit did not take 24°.\nThe unit did not turn off.";
  expect(page.heading() === both, "two messages in the hero");
  await page.tap("turbo");
  await segment("fan", "high")(page);
  expect(page.heading() === both, "an unrelated tap clears nothing");
  await page.pass(10000);
  expect(page.under("fan") === "The unit did not take fan High." && page.err("turbo") === NONE && page.heading() === both,
    "each control keeps its own message");
  const hero = /\.heromsg\{[^}]*\}/.exec(web("app.css"));
  expect(!!hero && /[^-]height:\s*40px/.test(hero[0]) && /overflow:\s*auto/.test(hero[0]) &&
    /id="msg"[^>]*><\/p>\s*<p[^>]*id="msgp"/.test(web("index.html")), "the hero's two messages have a line each, uncut");

  // An older set point's refusal does not touch the value being entered.
  page = await everything();
  await click(page.fixed.up);
  await page.pass(800);
  await click(page.fixed.up);
  await page.finished(["target"], { last_error: "set point 24.0 not sent (16.0..23.0)" });
  expect(page.heading() === "" && page.fixed.sp.textContent === "25", "the held set point is not refused by an old one");

  // A slider touched while its send is lost and let go on Default: the lost send is still resolved.
  page = await everything();
  await page.press("vertical_louver", 1);
  await page.release("vertical_louver", -1);
  await page.pass(20000);
  expect(page.err("vertical_louver") === NONE, "letting go on no position leaves the sent command to resolve");
}

// The number of a command and "error_keys".
async function numbers() {
  const flag = (key) => flagOf(key);
  const open1 = () => open("Midea", [flag("turbo")], { turbo: false });
  const t = "turbo", line = "turbo not sent";
  const pending = (page) => page.box(t).checked && page.busy(t) && page.err(t) === "";
  const gone = (page) => !page.box(t).checked && !page.busy(t) && page.err(t) === line;
  const refusal = { last_error: line };

  let page = await open1();
  page.dongle.seq = 40;
  await page.tap(t);
  await page.report(refusal, { cmd_seq: 40, error_keys: [t] });
  expect(pending(page), "numbers: an older number refuses nothing");
  await page.report({}, { cmd_seq: 41, error_keys: undefined });
  expect(pending(page), "numbers: finished, value not there, no key: still waiting");
  await page.pass(10000);
  expect(!page.busy(t) && page.err(t) === NONE + " See Last setting not sent.", "numbers: the 10 s then decide");

  // The state with the number can be there before the POST's answer: it is judged when the answer comes.
  page = await open1();
  page.dongle.hold = true;
  await page.tap(t);
  await page.report(refusal, { cmd_seq: 1, error_keys: [t] });
  expect(pending(page), "numbers: not judged without the answer");
  await page.answer();
  expect(gone(page), "numbers: judged on the answer");

  // Wrap: 65535 is followed by 1, 0 is no number.
  page = await open1();
  page.dongle.seq = 65534;
  await page.tap(t);
  await page.report(refusal, { cmd_seq: 65534, error_keys: [t] });
  expect(pending(page), "numbers: 65534 is before 65535");
  await page.report({}, { cmd_seq: 1 });
  expect(gone(page), "numbers: 1 is past 65535");
  page = await open1();
  await page.tap(t);
  await page.report(refusal, { cmd_seq: 65535, error_keys: [t] });
  expect(pending(page), "numbers: 65535 is before 1");

  // The dongle restarted and counts somewhere else: the 10 s decide.
  page = await open1();
  page.dongle.seq = 499;
  await page.tap(t);
  await page.report(refusal, { cmd_seq: 30000, error_keys: [t] });
  expect(pending(page), "numbers: a count 256 or more past is unknown");
  await page.report({}, { cmd_seq: 3 });
  expect(pending(page), "numbers: a count far behind is not reached");
  await page.pass(10000);
  expect(!page.busy(t) && page.err(t) === NOANSWER, "numbers: the 10 s end it, not the error");

  // A refusal whose "last_error" is gone or about another setting is worded by the page.
  page = await open1();
  await page.tap(t);
  await page.finished([t]);
  expect(page.err(t) === NONE, "numbers: no last_error left");
  page = await everything();
  await segment("mode", "heat")(page);
  await page.finished(["mode"], { last_error: "set point 16.0 not sent (17.0..30.0)" });
  expect(page.under("mode") === "The unit did not take mode Heat. See Last setting not sent.",
    "numbers: another setting's text is not shown under mode");

  // "power": the mode where the module has no power setting, its own key where it has one.
  page = await everything();
  await click(page.power);
  await page.finished(["mode"]);
  expect(page.heading() === "The unit did not turn off.", "numbers: power fails as mode");
  page = await open("Haier", [flagOf("power")], { power: true });
  await click(page.power);
  await page.finished(["mode"]);
  expect(page.heading() === "", "numbers: an old mode failure is not the power's where there is a power setting");
  await page.finished(["power"]);
  expect(page.heading() === "The unit did not turn off.", "numbers: its own key");

  // The value the unit still shows, picked while another is pending, is not confirmed before the command is finished.
  page = await everything();
  await segment("mode", "heat")(page);
  await segment("mode", "cool")(page);
  await page.report({}, { room: 25 });
  await page.finished(["mode"], {}, { mode: "dry" });
  expect(page.under("mode") === "The unit did not take mode Cool.", "numbers: the shown value picked again is judged");
  page = await everything();
  await segment("mode", "heat")(page);
  await segment("mode", "cool")(page);
  await page.finished([]);
  await page.pass(20000);
  expect(page.under("mode") === "", "numbers: and confirmed when finished");

  // A state without a mode confirms no "power on".
  page = await everything();
  await page.report({}, { mode: "off" });
  await click(page.power);
  await page.report({}, { mode: null });
  await page.pass(20000);
  expect(page.heading() === "The unit did not turn on.", "numbers: no mode is not on");

  // A newer command of another control: finished, the older one ends without a word; refused by the dongle, the older
  // one is judged on its own.
  page = await everything();
  await segment("mode", "heat")(page);
  await click(page.power);
  expect(!page.fixed.mode.children.some((b) => b.classes.has("want")), "numbers: the superseded mode loses its mark");
  await page.finished(["mode"], {}, { room: 26 });
  await page.pass(20000);
  expect(page.under("mode") === "" && page.heading() === "The unit did not turn off.", "numbers: only the newer one");
  page = await everything();
  await segment("mode", "heat")(page);
  page.dongle.refuse = "safe mode";
  await click(page.power);
  expect(page.heading() === SAFE, "numbers: the newer one refused");
  await page.pass(20000);
  expect(page.under("mode") === "The unit did not take mode Heat.", "numbers: the older one is told");

  // A list and a number box show what was picked while it is pending.
  page = await everything();
  page.document.activeElement = null;
  await pick("2")(page);
  await page.report({}, { room: 25 });
  expect(page.select("fan_step").value === "2", "numbers: the list shows the picked value");
  await box("80")(page);
  await page.report({}, { room: 26 });
  expect(page.box("level").value === "80", "numbers: the number box shows the picked value");
  await page.pass(20000);
  expect(page.select("fan_step").value === "0" && page.box("level").value === "60", "numbers: then the reported one");

  // With no unit controls the messages stand in the line at the top.
  page = await everything();
  await segment("mode", "heat")(page);
  await page.tap("turbo");
  await page.report({}, { protocol: null, mode: null });
  await page.pass(20000);
  expect(page.fixed.banner.textContent.indexOf("Mode: The unit did not take mode Heat.") >= 0 &&
    page.fixed.banner.textContent.indexOf("Turbo: " + NONE) >= 0, "numbers: hidden controls' messages in the banner");

  // The set point's green note stays green while the power button has a message.
  page = await everything();
  page.fixed.spin.value = "99";
  page.fixed.spin.onchange();
  await click(page.power);
  await page.finished(["mode"]);
  expect(page.fixed.msg.className === "msg ok heromsg" && page.fixed.msgp.textContent !== "",
    "numbers: the note and the power message are apart");

  // A slider row made again keeps track of the text it shows.
  page = await everything();
  await page.report({ last_error: "unit refused swing_angle_v" });
  ALL[0] = Object.assign({}, ALL[0], { name: "Boost" });
  await page.report({}, { protocol: "Midea2" });
  await page.report({ last_error: undefined });
  expect(page.err("swing_angle_v") === "", "numbers: a rebuilt row's text goes with the error");
  await slide(4)(page);
  await page.pass(10000);
  ALL[0] = Object.assign({}, ALL[0], { name: "Boost 2" });
  await page.report({}, { protocol: "Midea3" });
  expect(page.err("swing_angle_v") === NONE, "numbers: and keeps its own message");
  ALL[0] = flagOf("turbo");

  // An accepted detection is not followed by the old unit's error again.
  page = await everything();
  await page.report({ last_error: "unit refused swing_angle_v" });
  page.state.extras.last_error = "unit refused swing_angle_v";
  page.dongle.down = true;
  await confirmDetection(page);
  expect(page.err("swing_angle_v") === "", "numbers: the old state's error is not written back");

  // The set point typed or stepped keeps its own gate.
  page = await everything();
  await click(page.fixed.up);
  await page.pass(800);
  await page.finished(["target"]);
  expect(page.heading() === "The unit did not take 24°.", "numbers: set point refused");
}

// Round 16 review V5: on AUX and Haier a fan speed and the turbo / quiet / mute switches take each other's place.
async function fanFlags() {
  const caps = Object.assign({}, CAPS, { fan_modes: ["low", "medium", "high", "turbo", "quiet"] });
  const page1 = async (protocol, on) => {
    const extras = ["turbo", "quiet", "mute"].map(flagOf);
    const page = await open(protocol, extras, { turbo: on, quiet: on, mute: on }, caps);
    await page.report({}, { fan: "medium", swing: "off" });
    return page;
  };
  const message = (page, k) => k === "fan" ? page.under("fan") : page.err(k);
  for (const protocol of ["Haier", "AUX"]) {
    for (const [flag, value] of [["turbo", "turbo"], ["quiet", "quiet"], ["mute", "quiet"]]) {
      // [first, second, the switch's state at the start]: the first is superseded and ends without a word.
      const orders = [["switch on, then fan low", flag, "low", false], ["fan " + value + ", then switch off", "fan", value, true],
        ["fan low, then switch on", "fan", "low", false]];
      for (const [what, first, want, on] of orders) {
        const page = await page1(protocol, on);
        if (first === "fan") {
          await segment("fan", want)(page);
          await page.tap(flag);
        } else {
          await page.tap(flag);
          await segment("fan", want)(page);
        }
        await page.finished([first], {}, { replaced_keys: [first] });
        await page.pass(20000);
        const second = first === "fan" ? flag : "fan";
        expect(message(page, first) === "" && message(page, second) !== "",
          protocol + " " + flag + ": " + what + ": only the newer one is told");
      }
      // The dongle lists the replaced switch in "error_keys": the page's own newer tap still ends it without a word.
      const own = await page1(protocol, false);
      await own.tap(flag);
      await segment("fan", "low")(own);
      await own.finished([flag], {}, { fan: "low", replaced_keys: [flag] });
      await own.pass(20000);
      expect(own.err(flag) === "" && own.under("fan") === "", protocol + " " + flag + ": listed, own fan speed");
      // Replaced by another client: the row says so.
      const other = await page1(protocol, false);
      await other.tap(flag);
      await other.finished([flag], {}, { fan: "low", replaced_keys: [flag] });
      expect(!other.busy(flag) && other.err(flag) === OTHER, protocol + " " + flag + ": another client's fan");
      // A switch turned off says nothing about another fan speed.
      const page = await page1(protocol, true);
      await segment("fan", "low")(page);
      await page.tap(flag);
      await page.pass(20000);
      expect(page.under("fan") === "The unit did not take fan Low.", protocol + " " + flag + " off leaves fan low");
    }
  }
  const page = await page1("Midea", false);
  await page.tap("turbo");
  await segment("fan", "low")(page);
  await page.pass(20000);
  expect(page.err("turbo") === NONE && page.under("fan") !== "", "Midea: the turbo preset and the fan are apart");
}

// Round 17 review W5: a flag switched on takes the place of the flags it excludes, and of the fan speed that is one of
// them. A switch turned off that waits stands.
async function flags() {
  const caps = Object.assign({}, CAPS, { fan_modes: ["low", "medium", "high", "turbo", "quiet"] });
  const all = ["turbo", "quiet", "mute", "sleep", "heat_10c", "health"];
  const page1 = async (protocol, values) => {
    const page = await open(protocol, all.map(flagOf), Object.assign(
      { turbo: false, quiet: false, mute: false, sleep: false, heat_10c: false, health: false }, values), caps);
    await page.report({}, { fan: "medium", swing: "off" });
    return page;
  };
  const cases = { Haier: [["turbo", "quiet"], ["quiet", "turbo"], ["turbo", "sleep"], ["sleep", "heat_10c"],
    ["heat_10c", "turbo"]], AUX: [["turbo", "mute"], ["mute", "turbo"], ["turbo", "health"], ["sleep", "health"],
    ["health", "sleep"]] };
  for (const protocol of ["Haier", "AUX"]) {
    for (const [first, second] of cases[protocol]) {
      const page = await page1(protocol, {});
      await page.tap(first);
      await page.tap(second);
      await page.finished([first], {}, { replaced_keys: [first] });
      await page.pass(20000);
      expect(page.err(first) === "" && page.err(second) !== "", protocol + " " + first + " then " + second);
    }
    // A fan speed that is a flag gives way to a switch that excludes it.
    for (const [value, second] of protocol === "Haier" ? [["turbo", "sleep"], ["quiet", "heat_10c"], ["turbo", "quiet"]] :
      [["turbo", "mute"], ["quiet", "health"], ["turbo", "health"]]) {
      const page = await page1(protocol, {});
      await segment("fan", value)(page);
      await page.tap(second);
      await page.finished(["fan"], {}, { replaced_keys: ["fan"] });
      await page.pass(20000);
      expect(page.under("fan") === "" && page.err(second) !== "", protocol + " fan " + value + " then " + second);
    }
    // A switch turned off that waits is not replaced.
    const page = await page1(protocol, { turbo: true });
    await page.tap("turbo");
    await page.tap(protocol === "Haier" ? "quiet" : "mute");
    await page.finished(["turbo"]);
    expect(page.err("turbo") !== "", protocol + " turbo off stands");
  }
  // Haier: sleep leaves a fan speed that is no flag.
  const page = await page1("Haier", {});
  await segment("fan", "low")(page);
  await page.tap("sleep");
  await page.pass(20000);
  expect(page.under("fan") === "The unit did not take fan Low.", "Haier sleep leaves fan low");
}

// Round 16 review V9: "error_seq" tells a failure that a newer command of another client took out of "error_keys".
async function errorSeq() {
  const t = "turbo";
  let page = await open("Midea", [flagOf(t)], { turbo: false });
  page.dongle.seq = 40;
  await page.tap(t);
  await page.report({}, { cmd_seq: 41, error_seq: { turbo: 40 } });
  expect(page.busy(t) && page.err(t) === "", "error_seq: another command's number refuses nothing");
  await page.report({}, { cmd_seq: 42, error_seq: { turbo: 41 } });
  expect(!page.busy(t) && page.err(t) === NONE, "error_seq: its own number does");
  page = await everything();
  await click(page.power);
  await page.report({}, { cmd_seq: page.dongle.seq, error_seq: { mode: page.dongle.seq } });
  expect(page.heading() === "The unit did not turn off.", "error_seq: power fails as mode");
}

// Addendum 18 and its resolutions: "replaced_keys" against this page's own later commands (C8), and the 10 s of a
// command the dongle has not finished (C13).
async function replacedKeys() {
  const caps = Object.assign({}, CAPS, { modes: ["off", "cool", "dry", "fan_only"],
    fan_modes: ["low", "medium", "high", "turbo", "quiet"] });
  const all = ["turbo", "sleep", "health"];
  const page1 = async () => {
    const page = await open("AUX", all.map(flagOf), { turbo: false, sleep: false, health: false }, caps);
    await page.report({}, { fan: "medium", swing: "off" });
    return page;
  };
  const gone = (keys) => ({ error_keys: keys, replaced_keys: keys });
  // The page's own later tap: no message in the row of the replaced one.
  for (const [first, second] of [["turbo", (p) => segment("fan", "quiet")(p)], ["turbo", (p) => segment("fan", "low")(p)],
    ["turbo", segment("mode", "dry")], ["sleep", segment("mode", "fan_only")], ["sleep", (p) => p.tap("health")]]) {
    const page = await page1();
    await page.tap(first);
    await second(page);
    await page.finished([first], {}, gone([first]));
    expect(!page.busy(first) && page.err(first) === "", "replaced: own later tap after " + first);
  }
  // The state comes before the later POST is answered: the row waits, and then says nothing.
  let page = await page1();
  await page.tap("turbo");
  page.dongle.hold = true;
  await segment("mode", "dry")(page);
  await page.report({}, Object.assign({ cmd_seq: 1 }, gone(["turbo"])));
  expect(page.busy("turbo") && page.err("turbo") === "", "replaced: waits for the later answer");
  await page.answer();
  expect(!page.busy("turbo") && page.err("turbo") === "", "replaced: silent once the later command is taken");
  // The later POST's answer is lost: the dongle may have it, no message.
  page = await page1();
  await page.tap("turbo");
  page.dongle.lose = true;
  await segment("mode", "dry")(page);
  await page.report({}, Object.assign({ cmd_seq: 1 }, gone(["turbo"])));
  expect(!page.busy("turbo") && page.err("turbo") === "", "replaced: later POST lost");
  // The later POST is refused: it replaced nothing, another command did.
  page = await page1();
  await page.tap("turbo");
  page.dongle.hold = true;
  await segment("mode", "dry")(page);
  await page.report({}, Object.assign({ cmd_seq: 1 }, gone(["turbo"])));
  expect(page.err("turbo") === "", "replaced: waits for the refusal too");
  await page.answer("no status from the unit");
  expect(!page.busy("turbo") && page.err("turbo") === OTHER, "replaced: the refused one is not the cause");
  // Another client, and an earlier tap of this page does not count.
  page = await page1();
  await page.tap("sleep");
  await page.tap("turbo");
  await page.finished(["turbo"], {}, gone(["turbo"]));
  expect(!page.busy("turbo") && page.err("turbo") === OTHER, "replaced: another client, after an earlier own tap");
  // Listed as failed but not as replaced: the unit did not confirm.
  page = await page1();
  await page.tap("turbo");
  await page.finished(["turbo"]);
  expect(page.err("turbo") === NONE, "replaced: a refusal of the unit is still unconfirmed");
  // "power" is the mode on a unit without a power setting.
  page = await page1();
  await click(page.power);
  await page.finished([], {}, gone(["mode"]));
  expect(page.heading() === OTHER, "replaced: power as mode");
  // Not finished at 10 s; what the dongle says later takes the message's place.
  for (const [keys, then] of [[gone(["turbo"]), OTHER], [{ error_keys: ["turbo"] }, NONE]]) {
    page = await page1();
    page.dongle.seq = 40;
    await page.tap("turbo");
    await page.report({}, { cmd_seq: 40 });
    await page.pass(10000);
    expect(!page.busy("turbo") && page.err("turbo") === NOANSWER, "no answer yet at 10 s");
    await page.report({}, Object.assign({ cmd_seq: 41, replaced_keys: [] }, keys));
    expect(page.err("turbo") === then, "no answer yet, then " + then);
    await page.report({ turbo: true }, { error_keys: [], replaced_keys: [] });
    expect(page.err("turbo") === "", "no answer yet: the value shows after all");
  }
  // Round 22 R22-5: finished without a failure and still not shown.
  page = await page1();
  page.dongle.seq = 40;
  await page.tap("turbo");
  await page.report({}, { cmd_seq: 40 });
  await page.pass(10000);
  expect(page.err("turbo") === NOANSWER, "no answer yet");
  await page.report({}, { cmd_seq: 41 });
  expect(page.err("turbo") === NONE, "no answer yet, then finished without the value");
  await page.report({ turbo: true });
  expect(page.err("turbo") === "", "finished without the value: it shows after all");
  // Round 23 S1: a later tap of this page says nothing about an earlier control, with the failure named or not.
  for (const keys of [[], ["turbo"]]) {
    page = await page1();
    await page.tap("turbo");
    await segment("fan", "low")(page);
    await page.report({ fan: "low" }, { cmd_seq: page.dongle.seq, error_keys: keys });
    if (!keys.length) await page.pass(10000);
    if (!keys.length) await page.report({}, { room: 25 });
    expect(page.err("turbo") === NONE, "turbo, then fan low: did not confirm");
  }
}

async function aux() {
  const v = "vertical_louver";
  const page = await open("AUX", [AUX_LOUVER], { vertical_louver: 0 });
  expect(page.range(v).type === "range" && page.range(v).max === 4, "five positions");
  expect(page.ends(v).join() === "Top,Bottom", "ends");
  const keys = page.buttons(v);
  const pressed = () => keys.map((b) => b.attrs["aria-pressed"]).join();
  expect(keys.map((b) => b.textContent).join() === "Swing,Stop", "Swing and Stop stay their own choices");
  expect(page.shows(v, -1, -1, "Swing") && pressed() === "true,false", "swinging");
  await page.release(v, 0);
  await page.pass(700);
  expect(sent(page) === '{"vertical_louver":1}', "top from Swing");
  await page.report({ vertical_louver: 1 });
  expect(page.shows(v, 0, 0, "Top") && pressed() === "false,false", "at the top");

  page.dongle.posts.length = 0;
  await page.press(v, 1);
  expect(sent(page) === '{"vertical_louver":7}', "Stop sends 7 at once");
  expect(page.shows(v, -1, -1, "Stop") && pressed() === "false,true", "stopped");
  await page.report({ vertical_louver: 7 });

  // A button drops a position that has not gone out yet.
  page.dongle.posts.length = 0;
  await page.release(v, 4);
  await page.press(v, 0);
  await page.pass(1000);
  expect(sent(page) === '{"vertical_louver":0}', "only Swing goes out");
}

// A mode in which the dongle sends no set temperature (capabilities "target"."fixed_modes"): the value is shown,
// nothing sets it, and a set point still pending goes without a word.
async function fixedMode() {
  const caps = { target: { min: 16, max: 32, step: 0.5, modes: {}, fixed_modes: ["auto"] } };
  const page = await open("AUX", [], {}, caps);
  const $ = page.fixed;
  const note = () => $.sending.parentNode.children.find((e) => e.textContent ===
    "No set temperature is sent in Auto.");
  const off = () => $.dn.disabled && $.up.disabled && $.spin.disabled && $.scale.attrs["aria-disabled"] === "true";
  const on = () => !$.dn.disabled && !$.up.disabled && !$.spin.disabled && $.scale.attrs["aria-disabled"] === "false";
  expect(on() && note().hidden === true, "fixed: cool sets as before");

  // Still held back when the mode turns: never sent.
  $.up.onclick();
  expect($.sp.textContent === "23.5", "fixed: a set point is pending");
  await page.report({}, { mode: "auto", target: 25 });
  expect(off() && note().hidden === false && $.sp.textContent === "25", "fixed: auto shows the unit's value");
  await page.pass(2000);
  expect(sent(page) === "" && page.heading() === "", "fixed: the held set point is dropped without a message");
  $.up.onclick();
  $.dn.onclick();
  $.scale.onkeydown({ key: "ArrowUp", preventDefault: () => {} });
  $.spin.value = "20";
  $.spin.onchange();
  $.spin.onblur();
  await page.pass(2000);
  expect(sent(page) === "" && off() && $.sp.textContent === "25", "fixed: no input sends a set point");

  // Sent and not answered by the state when the mode turns: no message, also after its 10 s.
  await page.report({}, { mode: "cool", target: 23 });
  expect(on() && note().hidden === true, "fixed: back in cool");
  $.up.onclick();
  await page.pass(800);
  expect(sent(page) === '{"target":23.5}', "fixed: sent in cool");
  await page.report({}, { mode: "auto", target: 25 });
  await page.pass(11000);
  expect(page.heading() === "" && $.sp.textContent === "25", "fixed: the sent set point ends without a message");

  // Off keeps the controls, and the dongle's refusal is shown as it comes.
  await page.report({}, { mode: "off" });
  expect(on() && note().hidden === true, "fixed: off keeps the controls");
  page.dongle.refuse = "no set temperature while the stored mode is auto: name another mode";
  $.up.onclick();
  await page.pass(800);
  expect(page.heading() === page.dongle.refuse, "fixed: the refusal of an off unit is shown");
}

// Code numbers of the unit (state "unit_codes"): a Readings row, no row while not known, and nothing on the banner.
async function unitCodes() {
  const page = await open("TCL", [], {});
  const row = () => {
    const cells = page.fixed.readings.children, i = cells.findIndex((c) => c.textContent === "Unit code");
    return i < 0 ? null : cells[i + 1].textContent;
  };
  expect(row() === null, "unit codes: no row without the key");
  await page.report({}, { error: null, unit_codes: null });
  expect(row() === null, "unit codes: no row while not read");
  await page.report({}, { unit_codes: [] });
  expect(row() === "none", "unit codes: none");
  await page.report({}, { unit_codes: [42, 49] });
  expect(row() === "unit code 42, unit code 49", "unit codes: each number named");
  expect(page.fixed.banner.textContent.indexOf("code") < 0 && page.fixed.banner.textContent.indexOf("error") < 0,
    "unit codes: no banner line");
}

// The 15 s and 5 s refreshes while an online check runs: the dongle refuses them with 503, which is an answer.
async function busyCheck() {
  const flag = { key: "turbo", type: "bool", writable: true, kind: "bool", available: true };
  const page = await open("Midea", [flag], { turbo: false });
  const $ = page.fixed;
  const quiet = () => $.linkpill.textContent === "Unit answering" && $.banner.hidden === true && !$.up.disabled &&
    !page.box("turbo").disabled;
  const lost = () => $.linkpill.textContent === "Dongle not answering" &&
    $.banner.textContent === "The dongle is not answering. Showing the last values.";
  await page.report({});
  expect(quiet(), "check: before it the page is in order");
  page.replies["/api/v1/info"] = { name: "AC", online: { state: "checking" } };
  page.dongle.busy = true;
  await page.refresh(15000);
  expect(quiet(), "check: the 15 s refresh during a check is not a silent dongle, with the stream open");
  page.broken();
  const reads = page.dongle.reads;
  await page.refresh(5000);
  expect(page.dongle.reads === reads + 1 && quiet(), "check: nor is the 5 s state read once the stream is closed");
  page.dongle.busy = false;
  page.dongle.down = true;
  await page.refresh(5000);
  expect(lost(), "check: a request without an answer is still told");
  page.dongle.down = false;
  page.dongle.busy = true;
  await page.refresh(15000);
  expect(quiet(), "check: a 503 after that shows the dongle answers again");
  // Any other refusal of a read is reported as before.
  page.dongle.busy = false;
  page.dongle.fail = 500;
  await page.refresh(15000);
  expect(lost(), "check: another error status is still told");
}

// The same refreshes while an online install runs: the 503 is followed by the short /api/v1/info, whose online.state
// tells the install. The dongle has ended the link to the unit: the page says so and the controls are off.
async function busyInstall() {
  const flag = { key: "turbo", type: "bool", writable: true, kind: "bool", available: true };
  const banner = "The dongle is installing an update and is not talking to the air conditioner. " +
    "The controls are off until it has restarted.";
  for (const state of ["downloading", "restarting"]) {
    const page = await open("Midea", [flag], { turbo: false });
    const $ = page.fixed;
    const told = () => $.linkpill.textContent === "Installing an update" && $.banner.hidden === false &&
      $.banner.textContent === banner;
    const off = () => $.up.disabled && $.dn.disabled && $.power.disabled && $.spin.disabled &&
      page.box("turbo").disabled && $.scale.attrs["aria-disabled"] === "true";
    const usual = () => $.linkpill.textContent === "Unit answering" && $.banner.hidden === true && !$.up.disabled &&
      !$.power.disabled && !page.box("turbo").disabled;
    await page.report({});
    page.replies["/api/v1/info"] = { name: "AC", online: { state } };
    page.dongle.busy = true;
    page.broken();
    await page.refresh(5000);
    expect(told() && off(), state + ": the state read says that an install runs, with the controls off");
    await page.refresh(15000);
    expect(told() && off(), state + ": so does the 15 s refresh");
    page.dongle.down = true;
    await page.refresh(5000);
    expect($.linkpill.textContent === "Dongle not answering" && $.banner.textContent.indexOf("installing") < 0,
      state + ": without an answer the dongle is silent, not installing");
    page.dongle.down = false;
    await page.refresh(5000);
    expect(told() && off(), state + ": the next 503 tells the install again");
    page.dongle.busy = false;
    await page.refresh(15000);
    expect(usual(), state + ": answered reads turn the controls on again");
    // A check right after: quiet, as ever.
    page.replies["/api/v1/info"] = { name: "AC", online: { state: "checking" } };
    page.dongle.busy = true;
    await page.refresh(15000);
    expect(usual(), state + ": then a check is quiet");
  }
  // A failed install: until the restart the dongle answers again, without a protocol.
  const page = await open("Midea", [flag], { turbo: false });
  const $ = page.fixed;
  const again = () => $.linkpill.textContent === "Restarting after an update" && $.banner.hidden === false &&
    $.banner.textContent === "The update was not installed. The dongle is restarting and is not talking to the air " +
    "conditioner. The controls are back when it has restarted." && $.hero.hidden === true;
  await page.report({});
  page.replies["/api/v1/info"] = { name: "AC", online: { state: "downloading", install_failed: false } };
  page.dongle.busy = true;
  page.broken();
  await page.refresh(5000);
  page.dongle.busy = false;
  page.replies["/api/v1/info"] = { name: "AC", online: { state: "error", install_failed: true } };
  Object.assign(page.state, { protocol: null, link: false, valid: false });
  await page.refresh(5000);
  expect(again(), "failed install: the state read says that the dongle restarts, not that no unit was found");
  await page.refresh(15000);
  expect(again(), "failed install: so does the 15 s refresh");
  page.replies["/api/v1/info"] = { name: "AC", online: { state: "idle", install_failed: false } };
  Object.assign(page.state, { protocol: "Midea", link: true, valid: true });
  await page.refresh(5000);
  expect($.linkpill.textContent === "Unit answering" && $.banner.hidden === true && $.hero.hidden === false &&
    !$.power.disabled, "failed install: after the restart the page is as usual");
  Object.assign(page.state, { protocol: null, link: false, valid: false });
  await page.refresh(5000);
  expect($.linkpill.textContent === "No unit found yet", "no protocol without a failed install: no unit found");
}

// The settings backup is saved under the name in the heading.
async function backupName() {
  const page = await open("Midea", [], {});
  const $ = page.fixed;
  expect($.name.textContent === "AC" && $.backup.download === "AC-settings.json", "backup: named at the first read");
  for (const [name, file] of [["midea-A1B2C3", "midea-A1B2C3-settings.json"], ["a/b:c d..", "abc d-settings.json"],
    ["ac.bedroom", "ac.bedroom-settings.json"],
    [undefined, "minisplit-settings.json"]]) {
    page.replies["/api/v1/info"] = { name };
    await page.refresh(15000);
    expect($.backup.download === file, "backup: " + name + " is saved as " + file);
  }
}

async function others() {
  const haier = choice("vertical_louver", [1, 2, 4, 6, 8, 10, 3], ["a", "b", "c", "d", "e", "f", "g"]);
  const tcl = choice("vertical_louver", [0, 1, 2, 3, 4, 5], ["last", "b", "c", "d", "e", "f"]);
  for (const [name, extra] of [["Haier", haier], ["TCL", tcl]]) {
    const page = await open(name, [extra, choice("fan_step", [0, 1], ["auto", "low"])], { vertical_louver: 1 });
    expect(!page.range("vertical_louver") && page.select("vertical_louver").value === "1", name + ": louver is a select");
    expect(!!page.select("fan_step"), name + ": other choices are selects");
  }
}

// The further Midea controls: their names in the page, switches and lists.
async function further() {
  const flag = (key) => ({ key, type: "bool", writable: true });
  const extras = [choice("fresh_air", [0, 40, 60, 80, 100], ["Off", "Low", "Medium", "High", "Boost"]), flag("jet_cool"),
    flag("outdoor_silent"), flag("ieco"), choice("gear", [100, 75, 50], ["Off", "75", "50"])];
  const page = await open("Midea", extras, { fresh_air: 0, jet_cool: false, outdoor_silent: false, ieco: false, gear: 100 });
  const names = { fresh_air: "Fresh air", jet_cool: "Jet cool", outdoor_silent: "Quiet outdoor unit", ieco: "iECO",
    gear: "Gear" };
  const texts = page.fixed.extras.all().map((e) => e.textContent);
  for (const key of Object.keys(names))
    expect(!!page.row(key) && texts.indexOf(names[key]) >= 0, key + " is named " + names[key]);
  expect(!!page.select("fresh_air") && !!page.select("gear"), "speed and level are lists");
  await page.tap("jet_cool");
  expect(sent(page) === '{"jet_cool":true}', "jet cool is a switch");
}

// GET /api/state of an AUX unit that is off with an old long status, as stateJson() of src/web.cpp sends it: the keys
// of the long status are null and "big_last" holds what the unit sent last.
async function lastKnown() {
  const old = { power: false, big_valid: true, big_age_s: 300, inverter: null, ambient: null, t_inbound: null,
    t_outdoor: null, t_outbound: null, t_compressor: null, inverter_power: null, real_fan: null, defrost: null,
    error_byte: null, big_last: { t_inbound: 34, t_outdoor: 14, t_outbound: 12, t_compressor: 44, inverter_power: 0 } };
  const rows = async (dev) => {
    const page = await open("AUX", [], {}, { outdoor_temperature: true },
      { dev: Object.assign({ fahrenheit: false }, dev) });
    const cells = page.fixed.readings.children, map = {};
    for (let i = 0; i + 1 < cells.length; i += 2) map[cells[i].textContent] = cells[i + 1].textContent;
    return { map, outside: page.fixed.outdoor.textContent };
  };
  let got = await rows(old);
  const mark = " (last known, 5 min ago)";
  expect(got.map["Indoor coil"] === "34°" + mark && got.map["Outdoor coil"] === "12°" + mark &&
    got.map.Compressor === "44°" + mark && got.map["Inverter output"] === "0 %" + mark, "last known: readings");
  expect(got.outside === "14° (last known)", "last known: outside");
  got = await rows(Object.assign({}, old, { big_age_s: 25 }));
  expect(got.map["Indoor coil"] === "34° (last known, 25 s ago)", "last known: age under a minute");
  got = await rows({ power: false, big_valid: true, big_age_s: 3, inverter: true, t_inbound: 30, inverter_power: 5 });
  expect(got.map["Indoor coil"] === "30°" && got.map["Inverter output"] === "5 %", "last known: fresh, no mark");
  got = await rows(Object.assign({}, old, { power: true, big_last: undefined }));
  expect(got.map["Indoor coil"] === undefined && got.map["Inverter output"] === undefined && got.outside === "--",
    "last known: unit on, old readings left out");
}

async function main() {
  await midea();
  await horizontal();
  await aux();
  await switches();
  await lastErrors();
  await held();
  await unanswered();
  await notTaken();
  await refusedAndLost();
  await longMessages();
  await lostLate();
  await oldEntries();
  await repeatTap();
  await detectionClears();
  await table();
  await between();
  await numbers();
  await fanFlags();
  await flags();
  await replacedKeys();
  await errorSeq();
  await fixedMode();
  await unitCodes();
  await further();
  await busyCheck();
  await busyInstall();
  await others();
  await backupName();
  await temperatureUnit();
  await lastKnown();
  for (const what of fails) console.log("FAIL: " + what);
  console.log("control page: " + checks + " checks, " + fails.length + " failed");
  process.exit(fails.length ? 1 : 0);
}

main().catch((e) => { console.log("FAIL: " + e.stack); process.exit(1); });
