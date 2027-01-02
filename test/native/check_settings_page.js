// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// web/settings.js with web/common.js, run on the host against a stub page and a stub dongle: it loads the settings
// description test_settings.cpp wrote, edits fields, presses Save, restores backups and looks at what was posted and
// shown. Also the section "Cloud": what it shows of GET /api/cloud and what it posts there.
// Use: node check_settings_page.js <settings description file> <directory of the unpacked pages (check_web.py)>
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const web = (name) => fs.readFileSync(path.join(process.argv[3], name), "utf8");
const scripts = [web("common.js"), web("settings.js")];
const description = fs.readFileSync(process.argv[2], "utf8");

let checks = 0;
const fails = [];
function expect(ok, what) {
  checks++;
  if (!ok) fails.push(what);
}

// As much of an element as the two scripts use.
class Element {
  constructor(tag) {
    Object.assign(this, { tag, children: [], className: "", id: "", value: "", checked: false, hidden: false,
      listeners: {}, text: "", focused: false, dataset: {}, readOnly: false, placeholder: "" });
    this.classList = {
      add: (c) => { this.className += " " + c; },
      remove: (c) => { this.className = this.className.split(" ").filter((x) => x !== c).join(" "); }
    };
  }
  appendChild(e) { this.children.push(e); return e; }
  set textContent(s) { this.text = String(s); this.children = []; }
  get textContent() { return this.text; }
  setAttribute() {}
  addEventListener(type, f) { (this.listeners[type] = this.listeners[type] || []).push(f); }
  focus() { this.focused = true; }
  removeAttribute(name) { delete this[name]; }
  showModal() { this.open = true; }
  close() { this.open = false; }
  all() { return this.children.reduce((out, c) => out.concat(c, c.all()), []); }
  querySelectorAll(selector) {
    return this.all().filter((e) => e.className.split(" ").indexOf(selector.slice(1)) >= 0);
  }
  querySelector(selector) { return this.querySelectorAll(selector)[0] || null; }
}

// Everything the element and its children say.
const said = (e) => e.text + e.children.map((c) => " " + said(c)).join("");

const wait = () => new Promise((resolve) => setImmediate(resolve));
async function settle() { for (let i = 0; i < 20; i++) await wait(); }

const IDS = ["form", "savebar", "savetext", "save", "undo", "msg", "banner", "dismiss", "restart", "safemode", "reset", "restorefile", "confirm", "actmsg", "backup", "cloud", "c-server", "c-state", "c-account", "c-fail", "c-line", "c-use", "c-on", "c-cancel", "c-forget", "c-confirm", "c-msg", "c-pass", "c-setpass", "c-nopass"];

// One page: config is what GET /api/config gives, reply what a POST answers, edit changes the description, info is what
// GET /api/v1/info gives (null: no answer), link what GET /api/cloud gives ({}: nothing the page shows).
async function open(config, reply, edit, info = {}, link = {}) {
  const root = new Element("body");
  const fixed = {};
  for (const id of IDS) {
    fixed[id] = root.appendChild(new Element("div"));
    fixed[id].id = id;
  }
  fixed.backup.download = "minisplit-settings.json";  // as settings.html has it
  const document = {
    getElementById: (id) => root.all().find((e) => e.id === id) || null,
    createElement: (tag) => new Element(tag),
    createTextNode: (s) => { const e = new Element("#text"); e.textContent = s; return e; },
    querySelectorAll: (selector) => root.querySelectorAll(selector)
  };
  const posts = [], sentTo = [], gets = [];
  let infoFails = false;
  const fetch = (url, options) => {
    let body = url === "/api/v1/settings" ? JSON.parse(description) : config;
    if (url === "/api/v1/settings" && edit) edit(body);
    let status = 200;
    if (options && options.method === "POST") {
      posts.push(options.body);
      if (reply.lost) return Promise.reject(new Error("connection lost"));
      sentTo.push(url);
      body = reply;
      status = typeof reply.status === "number" ? reply.status : 200;  // a cloud document has a "status" text
    } else {
      gets.push(url);
      if (url === "/api/cloud") body = link;
      if (url === "/api/v1/info") {
        if (!info || infoFails) return Promise.reject(new Error("unreachable"));
        body = info;
      }
    }
    return Promise.resolve({ ok: status === 200, status, json: () => Promise.resolve(body) });
  };
  fixed.cloud.hidden = true;  // as settings.html has it
  // A request's time limit (common.js, 8 s) runs as it is; the page's next reading of the cloud link is only noted.
  const timers = [];
  const later = (f, ms) => (ms === 8000 ? setTimeout(f, ms) : (timers.push(ms), 0));
  const context = vm.createContext({ document, fetch, URLSearchParams, AbortController, setTimeout: later, clearTimeout });
  for (const s of scripts) vm.runInContext(s, context);
  await settle();
  const fire = (e, type, event) => (e.listeners[type] || []).forEach((f) => f(event));
  const byId = (id) => document.getElementById(id);
  const page = {
    posts,
    sentTo,
    gets,
    timers,
    // From now on GET /api/v1/info gets no answer.
    failInfo() { infoFails = true; },
    fixed,
    byId,
    el: (name) => byId("f-" + name),
    set(name, value) {
      const c = page.el(name);
      if (typeof value === "boolean") c.checked = value;
      else c.value = value;
      fire(c, "change");
    },
    clearBox(name) {
      const box = root.all().find((e) => e.name === name + "_clear");
      box.checked = true;
      box.onchange();
    },
    // The fields of the one request a Save sends, as an object; null if nothing was sent.
    async save() {
      const before = posts.length;
      fire(fixed.form, "submit", { preventDefault() {} });
      await settle();
      return posts.length > before ? Object.fromEntries(new URLSearchParams(posts[posts.length - 1])) : null;
    },
    async click(id) {
      byId(id).onclick();
      await settle();
    },
    // Chooses a backup file: an object is written as the dongle would, a string is taken as it is.
    async restore(content, size) {
      const text = typeof content === "string" ? content : JSON.stringify(content);
      const input = fixed.restorefile;
      input.files = [{ size: size === undefined ? text.length : size, text: () => Promise.resolve(text) }];
      input.onchange.call(input);
      await settle();
    },
    bar: () => fixed.savetext.textContent
  };
  return page;
}

// Stored settings: everything empty or off, a Wi-Fi password saved, numbers at the low end of their range.
function config(changes) {
  const out = {};
  for (const f of JSON.parse(description).fields) {
    if (f.type === "bool") out[f.name] = 0;
    else if (f.type === "number") out[f.name] = f.min;
    else if (f.type === "choice" || f.type === "zone") out[f.name] = f.options[0][0];
    else if (f.type === "password") out[f.name + "_set"] = false;
    else out[f.name] = "";
  }
  return Object.assign(out, { hostname: "dongle", wifi_ssid: "net", wifi_pass_set: true }, changes);
}

// The same keys with the same values, in any order.
const sorted = (o) => JSON.stringify(o && Object.keys(o).sort().map((k) => [k, o[k]]));
const same = (a, b) => sorted(a) === sorted(b);

async function saveChecks() {
  let page = await open(config(), { saved: true, reboot: false });
  page.clearBox("wifi_pass");
  expect(same(await page.save(), { wifi_pass_clear: "1" }), "removing a saved password is posted");

  page = await open(config(), { saved: true, reboot: false });
  page.clearBox("wifi_pass");
  page.set("hostname", "other");
  expect(same(await page.save(), { hostname: "other", wifi_pass_clear: "1" }),
    "removing a password goes with the other changes");

  // A bad value in a field that is then hidden neither blocks the save nor is sent.
  page = await open(config({ bridge_enabled: 1, bridge_port: 2323 }), { saved: true, reboot: false });
  page.set("bridge_port", "0");
  expect((await page.save()) === null, "a bad port that is shown is refused");
  expect(!page.fixed.savebar.hidden && said(page.fixed.msg).indexOf("Not saved") === 0, "the bar says it was not saved");
  page.set("bridge_enabled", false);
  expect(same(await page.save(), { bridge_enabled: "0" }), "a hidden field is neither checked nor sent");

  page = await open(config(), { saved: true, reboot: false });
  page.set("static_ip", true);
  page.set("ip", "192.0.2.7");
  page.set("static_ip", false);
  expect((await page.save()) === null, "an address typed and hidden again is not a change");

  // The AUX section is hidden as a whole for another protocol.
  const aux = JSON.parse(description).fields.find((f) => f.name === "poll_ms");
  page = await open(config({ protocol: "1" }), { saved: true, reboot: false });
  expect(!page.byId("g-aux").hidden, "the AUX timing section shows with AUX");
  page.set("poll_ms", String(aux.min + 1));
  page.set("protocol", "2");
  expect(page.byId("g-aux").hidden, "another protocol hides the AUX timing section");
  expect(same(await page.save(), { protocol: "2" }), "a field of a hidden section is not sent");
  page = await open(config({ protocol: "0" }), { saved: true, reboot: false });
  expect(page.byId("g-aux").hidden, "no AUX timing while no protocol is settled");

  // After a save that restarts the dongle the page keeps a hidden edit as a pending change.
  page = await open(config({ bridge_enabled: 1, bridge_port: 2323 }), { saved: true, reboot: true });
  page.set("bridge_port", "2400");
  page.set("bridge_enabled", false);
  page.set("hostname", "other");
  expect(same(await page.save(), { hostname: "other", bridge_enabled: "0" }), "only shown changes are sent");
  page.set("bridge_enabled", true);
  expect(same(await page.save(), { bridge_enabled: "1", bridge_port: "2400" }),
    "an edit that was hidden is sent once it is shown");
}

async function resultChecks() {
  // The outcome stays in the save bar until it is dismissed or something is edited.
  let page = await open(config(), { saved: true, reboot: true });
  expect(page.fixed.savebar.hidden, "no bar without changes");
  page.set("hostname", "other");
  await page.save();
  expect(!page.fixed.savebar.hidden && said(page.fixed.msg).indexOf("http://other.local/") >= 0,
    "the result of a restart save stays in the bar");
  expect(page.fixed.msg.className === "msg ok" && page.fixed.savetext.hidden && !page.fixed.dismiss.hidden,
    "a green result with a dismiss button");
  await page.click("dismiss");
  expect(page.fixed.savebar.hidden, "dismiss closes the bar");
  page.set("hostname", "third");
  await page.save();
  page.set("hostname", "fourth");
  expect(page.fixed.msg.hidden && page.bar() === "1 change, restart needed", "a new edit clears the result");

  page = await open(config(), { saved: true, reboot: false });
  page.set("hostname", "other");
  await page.save();
  expect(!page.fixed.savebar.hidden && said(page.fixed.msg).indexOf("Saved and in use.") === 0,
    "the result survives reading the values back");

  page = await open(config(), { status: 400, error: "bad hostname" });
  page.set("hostname", "other");
  await page.save();
  expect(said(page.fixed.msg).indexOf("bad hostname") === 0 && page.fixed.msg.className === "msg",
    "a refusal is shown in the bar");

  // A restart asks first, and says that unsaved changes are lost.
  page = await open(config(), { ok: true });
  page.set("hostname", "other");
  await page.click("restart");
  expect(page.posts.length === 0 && said(page.fixed.confirm).indexOf("unsaved") >= 0, "restart asks and warns");
  await page.click("confirmyes");
  expect(same(page.sentTo, ["/reboot"]), "restart after the confirmation");
  for (const [button, url] of [["safemode", "/safemode"], ["reset", "/factory"]]) {
    page = await open(config(), { ok: true });
    await page.click(button);
    await page.click("confirmno");
    expect(page.posts.length === 0 && page.fixed.confirm.hidden, button + ": no leaves it");
    await page.click(button);
    await page.click("confirmyes");
    expect(same(page.sentTo, [url]), button + " after the confirmation");
  }
}

// A save or restore that gets no answer may have been carried out.
async function lostChecks() {
  const text = "The dongle did not answer. It may have saved the change: reload to check.";
  let page = await open(config(), { lost: true });
  page.set("hostname", "other");
  await page.save();
  expect(said(page.fixed.msg).trim() === text && page.posts.length === 1, "a lost save says it may have been saved");
  page = await open(config(), { lost: true });
  await page.restore(config({ protocol: "2" }));
  await page.click("confirmyes");
  expect(said(page.fixed.msg).trim() === text, "a lost restore does not say it was not restored");
  page = await open(config(), { lost: true });
  await page.click("restart");
  await page.click("confirmyes");
  expect(said(page.fixed.actmsg).trim() === "The dongle did not answer. It may be restarting.", "a lost restart");
}

async function addressChecks() {
  // A fixed address kept from an earlier setup is named while the router assigns the address.
  const kept = (d) => {
    d.live.ip = "192.0.2.9";
    d.stored.ip = "192.0.2.50";
  };
  let page = await open(config(), { saved: true, reboot: false }, kept);
  let line = page.byId("f-ip-kept");
  expect(!line.hidden && line.textContent === "Stored fixed address: 192.0.2.50.", "the stored address is named");
  page.set("static_ip", true);
  expect(line.hidden, "not with a fixed address");
  page = await open(config(), { saved: true, reboot: false }, (d) => {
    d.live.ip = "192.0.2.50";
    d.stored.ip = "192.0.2.50";
  });
  expect(page.byId("f-ip-kept").hidden, "not when it is the address in use");

  // After a save that restarts the dongle the line names the address that was saved.
  page = await open(config(), { saved: true, reboot: true }, kept);
  page.set("static_ip", true);
  page.set("ip", "192.0.2.88");
  await page.save();
  page.set("static_ip", false);
  expect(page.byId("f-ip-kept").textContent === "Stored fixed address: 192.0.2.88.", "the saved address is the kept one");
}

// A long option is shortened in the box and named in full under it; the values stay.
async function optionChecks() {
  const page = await open(config({ led_pin: "2" }), { saved: true, reboot: false });
  const pin = page.el("led_pin"), full = page.byId("f-led_pin-full");
  const two = pin.children.find((o) => String(o.value) === "2");
  expect(two.textContent === "GPIO2 (boot strap)", "a long option is shortened");
  expect(!full.hidden && full.textContent === "GPIO2 (boot strap: must be high at boot)", "the whole label is shown");
  page.set("led_pin", "5");
  expect(full.hidden, "no line for a short label");
  page.set("led_pin", "15");
  expect(same(await page.save(), { led_pin: "15" }), "the value of a shortened option is posted");
}

// The restore with a fixed address over a dongle that keeps one, an open network, the hotspot and a short password.
async function restoreAddressChecks() {
  const kept = (d) => {
    Object.assign(d.stored, { ip: "192.0.2.50", gateway: "192.0.2.1", netmask: "255.255.255.0", dns: "192.0.2.1" });
  };
  const fixed = (ip) => config({ static_ip: 1, ip, gateway: "192.0.2.1", netmask: "255.255.255.0", dns: "192.0.2.1",
    wifi_pass_set: true });
  let page = await open(config(), { saved: true, reboot: true }, kept);
  await page.restore(fixed("192.0.2.77"));
  let text = said(page.fixed.confirm);
  expect(text.indexOf("192.0.2.50 \u2192 192.0.2.77") >= 0 && text.indexOf("(none stored)") < 0,
    "the kept address is the old value");
  expect(text.indexOf("Gateway:") < 0, "a kept address that stays is not a change");
  page.byId("r-ack").checked = true;
  await page.click("confirmyes");
  page.set("static_ip", false);
  expect(page.byId("f-ip-kept").textContent === "Stored fixed address: 192.0.2.77.", "the restored address is kept");

  page = await open(config(), { saved: true, reboot: true });
  await page.restore(config({ wifi_ssid: "open", wifi_pass_set: false }));
  text = said(page.fixed.confirm);
  expect(text.indexOf("Password: removed") >= 0, "an open network removes the stored password");
  await page.click("confirmyes");
  expect(page.posts.length === 0, "the removal is a marked change");
  page.byId("r-ack").checked = true;
  await page.click("confirmyes");
  expect(JSON.parse(page.posts[0]).wifi_pass_clear === "1", "the removal is posted");

  page = await open(config(), { saved: true, reboot: false });
  await page.restore(config({ ap_ssid: "spare", ap_always: 1, ap_pass_set: true }));
  const marked = page.fixed.confirm.querySelectorAll(".marked").map(said).join(" ");
  expect(marked.indexOf("Hotspot name") >= 0 && marked.indexOf("Keep the hotspot on") >= 0, "the hotspot is marked");
  page.byId("r-ap_pass").value = "short";
  page.byId("r-ack").checked = true;
  await page.click("confirmyes");
  expect(page.posts.length === 0 && !page.fixed.confirm.hidden && page.byId("r-ap_pass").value === "short",
    "a short password is refused with the box kept");
  page.byId("r-ap_pass").value = "longenough";
  await page.click("confirmyes");
  expect(page.posts.length === 1, "then posted");
}

const EASTERN = "EST5EDT,M3.2.0,M11.1.0";

// The time zone: a list of cities, and a box for any other rule.
async function zoneChecks() {
  const custom = "<+0545>-5:45";
  let page = await open(config({ time_zone: custom }), { saved: true, reboot: false });
  const other = () => page.byId("f-time_zone-rule"), hidden = () => page.byId("f-time_zone-rule").value;
  expect(page.el("time_zone").value === "*" && other().value === custom, "an unlisted rule shows as Other");
  expect(page.fixed.savebar.hidden && (await page.save()) === null, "and is no change");

  page = await open(config({ time_zone: EASTERN }), { saved: true, reboot: false });
  const box = () => other() && page.byId("g-time").all().find((e) => e.className === "num rule");
  expect(page.el("time_zone").value === EASTERN && box().hidden && hidden() === "", "a listed rule is selected");
  expect(page.el("time_zone").children.some((o) => o.textContent === "US Eastern (New York, Toronto)"), "by city");
  page.set("time_zone", "*");
  expect(!box().hidden, "Other shows the box");
  expect((await page.save()) === null && said(page.fixed.msg).indexOf("Not saved") === 0, "an empty box is refused");
  page.set("time_zone-rule", custom);
  expect(same(await page.save(), { time_zone: custom }), "the typed rule is sent");
  page.set("time_zone", "UTC0");
  expect(box().hidden && same(await page.save(), { time_zone: "UTC0" }), "a picked zone sends its rule");
}

// A backup of earlier firmware holds tz_offset_min.
async function restoreZoneChecks() {
  const old = (offset, more) => {
    const b = config(more);
    delete b.time_zone;
    b.tz_offset_min = offset;
    return b;
  };
  for (const [offset, rule] of [[-300, "<-05>5"], [330, "<+0530>-5:30"], [840, "<+14>-14"], [-210, "<-0330>3:30"]]) {
    const page = await open(config({ time_zone: EASTERN }), { saved: true, reboot: false });
    await page.restore(old(offset));
    expect(said(page.fixed.confirm).indexOf("US Eastern (New York, Toronto) \u2192 " + rule) >= 0, "listed: " + rule);
    await page.click("confirmyes");
    const body = JSON.parse(page.posts[0]);
    expect(body.time_zone === rule && body.tz_offset_min === undefined, "posted: " + rule);
  }
  let page = await open(config({ time_zone: EASTERN }), { saved: true, reboot: false });
  await page.restore(old(0));
  expect(said(page.fixed.confirm).indexOf("\u2192 UTC") >= 0, "offset 0 is UTC");

  page = await open(config({ time_zone: EASTERN }), { saved: true, reboot: false });
  await page.restore(Object.assign(config({ time_zone: "JST-9" }), { tz_offset_min: -300 }));
  await page.click("confirmyes");
  expect(JSON.parse(page.posts[0]).time_zone === "JST-9", "time_zone counts beside the old name");

  page = await open(config(), { saved: true, reboot: false });
  for (const offset of [841, -721, "1h", ""]) {
    await page.restore(old(offset));
    expect(said(page.fixed.actmsg).indexOf("UTC offset") >= 0 && page.fixed.confirm.hidden, "refused: " + offset);
  }
}

async function restoreChecks() {
  // Files that are refused, with nothing sent.
  let page = await open(config(), { saved: true, reboot: false });
  const refused = [["", "empty"], ["not json", "not JSON"], ["[1]", "not a settings backup"], ["null", "not a settings"],
    [{ hostname: { a: 1 } }, "not a single value"], [{ hostname: null }, "not a single value"],
    [{ hostname: "other", colour: "red" }, "does not know: colour"], [{ _form: 1 }, "no setting"],
    [{}, "no setting"], ['{"__proto__":1}', "does not know"]];
  for (const [content, why] of refused) {
    await page.restore(content);
    expect(said(page.fixed.actmsg).indexOf(why) >= 0 && page.fixed.confirm.hidden,
      "refused: " + JSON.stringify(content));
  }
  await page.restore({ hostname: "other" }, 8193);
  expect(said(page.fixed.actmsg).indexOf("8 KB") >= 0, "a large file is refused");
  expect(page.posts.length === 0, "nothing sent for a refused file");

  await page.restore(config());
  expect(said(page.fixed.actmsg).indexOf("Nothing to restore") === 0, "the stored settings restore nothing");

  // A backup of another network and name, taken before anything was detected.
  page = await open(config({ protocol: "1" }), { saved: true, reboot: true });
  const backup = config({ hostname: "other", wifi_ssid: "away", protocol: "0", _form: 1, protocol_was: "1",
    wifi_pass_clear: 1, mqtt_pass_set: true });
  await page.restore(backup);
  let text = said(page.fixed.confirm);
  expect(text.indexOf("dongle \u2192 other") >= 0 && text.indexOf("net \u2192 away") >= 0, "every change old and new");
  expect(text.indexOf("http://other.local/") >= 0, "where the dongle is afterwards");
  expect(text.indexOf("no addresses") >= 0, "a DHCP backup carries no addresses");
  expect(text.indexOf("Protocol:") < 0, "auto-detect does not erase a detected protocol");
  expect(page.byId("r-wifi_pass") && page.byId("r-mqtt_pass"), "asks for the passwords");
  await page.click("confirmyes");
  expect(page.posts.length === 0, "not without the needed password");
  page.byId("r-wifi_pass").value = "secret123";
  await page.click("confirmyes");
  expect(page.posts.length === 0, "not without confirming the marked changes");
  page.byId("r-ack").checked = true;
  await page.click("confirmyes");
  expect(page.posts.length === 1 && page.sentTo[0] === "/api/config", "the backup is posted");
  const body = JSON.parse(page.posts[0]);
  const names = JSON.parse(description).fields.map((f) => f.name);
  expect(Object.keys(body).every((k) => names.indexOf(k) >= 0), "only names of settings are sent");
  expect(body.protocol === undefined, "protocol 0 is left out");
  expect(body.hostname === "other" && body.wifi_ssid === "away" && body.wifi_pass === "secret123", "the values");
  expect(body.mqtt_pass === undefined, "a password left empty is not sent");
  expect(said(page.fixed.msg).indexOf("Restored. The dongle restarts now.") === 0, "the result of a restart restore");

  // A web user needs its password; a password that stays stored is only offered.
  page = await open(config(), { saved: true, reboot: false });
  await page.restore(config({ web_user: "admin", web_pass_set: true, wifi_pass_set: true }));
  expect(said(page.fixed.confirm).indexOf("(needed)") >= 0, "the web password is needed");
  page.byId("r-ack").checked = true;
  await page.click("confirmyes");
  expect(page.posts.length === 0, "not without the web password");
  page.byId("r-web_pass").value = "secret123";
  const reads = page.gets.length;
  await page.click("confirmyes");
  expect(same(JSON.parse(page.posts[0]).web_pass, "secret123"), "the web password is sent");
  expect(JSON.parse(page.posts[0]).wifi_pass === undefined, "the Wi-Fi password stays");
  expect(page.gets.length === reads + 2 && said(page.fixed.msg).indexOf("Restored and in use.") === 0,
    "the values are read again");

  // A refusal is shown, unsaved edits are warned about, and a chosen protocol is kept.
  page = await open(config({ protocol: "1" }), { status: 400, error: "MQTT broker host required" });
  page.set("hostname", "edited");
  await page.restore(config({ protocol: "2" }));
  expect(said(page.fixed.confirm).indexOf("unsaved") >= 0, "restore warns about unsaved edits");
  await page.click("confirmyes");
  expect(page.posts.length === 1 && JSON.parse(page.posts[0]).protocol === "2", "a protocol in the backup is sent");
  expect(said(page.fixed.msg).indexOf("Not restored: MQTT broker host required") === 0, "the refusal is shown");
}

// "Unit holds its own temperature in AUTO" (test_settings.cpp).
async function autoOwnChecks() {
  const field = JSON.parse(description).fields.find((f) => f.name === "aux_auto_own");
  const backup = () => config({ protocol: "1", aux_auto_own: 0 });
  expect(field.type === "bool" && field.group === "aux", "a switch of the AUX section");
  let page = await open(config({ protocol: "1", aux_auto_own: 1 }), { saved: true, reboot: false });
  expect(page.el("aux_auto_own").checked && !page.byId("g-aux").hidden, "the switch shows on");
  page.set("aux_auto_own", false);
  expect(same(await page.save(), { aux_auto_own: "0" }), "switching it off is posted");
  page = await open(config({ protocol: "1", aux_auto_own: 1 }), { saved: true, reboot: false });
  await page.restore(backup());
  expect(said(page.fixed.confirm).indexOf(field.label + ": On \u2192 Off") >= 0, "restore: On to Off");
  await page.click("confirmyes");
  expect(page.posts.length === 1 && JSON.parse(page.posts[0]).aux_auto_own === "0", "restore: off is sent");
}

// The link is used: how often the browser was let follow it, and how often the page clicked it itself.
async function use(page) {
  const link = page.fixed.backup, got = { followed: 0, clicks: 0 };
  const run = () => {
    let prevented = false;
    link.onclick({ preventDefault: () => { prevented = true; } });
    if (!prevented) got.followed++;
  };
  link.click = () => { got.clicks++; run(); };
  run();
  await settle();
  return got;
}

// The backup is saved under the name the control page has in its heading.
async function backupNameChecks() {
  const saved = async (info) => (await open(config(), {}, undefined, info)).fixed.backup.download;
  expect((await saved({ name: "midea-A1B2C3" })) === "midea-A1B2C3-settings.json", "the backup is named after the dongle");
  expect((await saved({ name: "ac.bedroom" })) === "ac.bedroom-settings.json", "a dot inside the name stays");
  expect((await saved({ name: 'a/b\\c:d "e"*?<>|\n.._f. ' })) === "abcd e.._f-settings.json", "only what a file name can hold");
  expect((await saved({ name: " .hidden" })) === "hidden-settings.json", "no dot or space at the start");
  for (const info of [{}, { name: "" }, { name: "/.." }, null])
    expect((await saved(info)) === "minisplit-settings.json", "without a name: " + JSON.stringify(info));
  const info = { name: "midea-A1B2C3" };
  const page = await open(config(), {}, undefined, info);
  expect(page.gets.join() === "/api/v1/settings,/api/config,/api/v1/info,/api/cloud", "the name is read behind the settings");
  // Renamed while the page is open: the link reads the name before it is followed.
  info.name = "bedroom";
  let got = await use(page);
  expect(page.fixed.backup.download === "bedroom-settings.json", "the name when the link is used");
  expect(got.clicks === 1 && got.followed === 1, "followed once, behind the read: " + JSON.stringify(got));
  info.name = "attic";
  got = await use(page);
  expect(page.fixed.backup.download === "attic-settings.json" && got.followed === 1, "read again at the next use");
  // Without an answer the link is still followed, under the name read before.
  page.failInfo();
  got = await use(page);
  expect(got.followed === 1 && page.fixed.backup.download === "attic-settings.json", "without an answer: the name before");
}

// GET /api/cloud of a dongle with the link off, and with the given changes.
function cloudDoc(changes) {
  return Object.assign({ on: false, source: "public", server: "cloud.example.invalid", connected: false, status: "off",
    key: false, linked: false, account: "", net_changed: false, linking: false, last_error: "", tls_error: 0 }, changes);
}

async function cloudChecks() {
  const withPassword = config({ web_user: "me", web_pass_set: true });
  const opened = (cfg, doc, reply) => open(cfg, reply || doc, undefined, {}, doc);
  const form = (page) => Object.fromEntries(new URLSearchParams(page.posts[page.posts.length - 1]));
  const text = (page, id) => page.byId(id).textContent;
  const NOPASS = "Anyone on your network can open this page and link the dongle elsewhere; set a web password under " +
    "Settings to prevent it.";
  const LINE = "msb2;other.example.invalid;8883;8884;KEY;;ABCDEFGHIJKLMNOPQRSTUVWXY4";

  let page = await opened(config(), {});
  expect(page.byId("cloud").hidden, "no section without a document");

  page = await opened(config(), cloudDoc({}));
  expect(!page.byId("cloud").hidden && text(page, "c-server") === "Server: cloud.example.invalid (public server)" &&
    text(page, "c-state") === "off" && text(page, "c-account") === "Not linked", "off: server, state, account");
  expect(page.byId("c-cancel").hidden && page.byId("c-fail").hidden && text(page, "c-on") === "Turn on" &&
    !page.timers.length, "off: nothing waits, no timer");

  page = await opened(config(), cloudDoc({ source: "own", server: "<b>x</b>", on: true, status: "connected",
    linked: true, account: "<i>a</i>" }));
  expect(text(page, "c-server") === "Server: <b>x</b> (a server entered on this dongle)" &&
    text(page, "c-account") === "Linked to <i>a</i>" && text(page, "c-on") === "Turn off",
    "an own server, linked; what it sent is text");
  expect(page.timers[0] === 10000, "read again while on");

  page = await opened(config(), cloudDoc({ source: "none", server: "", status: "the cloud record cannot be read" }));
  expect(text(page, "c-server") === "No server chosen.", "no server");

  page = await opened(config(), cloudDoc({ on: true, key: true, linking: true, status: "linking" }));
  expect(!page.byId("c-cancel").hidden && page.byId("c-fail").hidden && page.timers[0] === 3000, "a waiting line");
  const failed = "secure connection to cloud.example.invalid port 8884 failed (error 62)";
  page = await opened(config(), cloudDoc({ on: true, linking: true, status: "linking", last_error: failed }));
  expect(!page.byId("c-fail").hidden && text(page, "c-fail") === failed, "the last failure");
  page = await opened(config(), cloudDoc({ on: true, linking: true, status: failed, last_error: failed }));
  expect(page.byId("c-fail").hidden, "and not twice");

  // A pasted line: the question names the line's server; Cancel posts nothing; Link posts the line.
  page = await opened(withPassword, cloudDoc({}), cloudDoc({ on: true, linking: true }));
  page.byId("c-line").value = "  " + LINE + "  ";
  await page.click("c-use");
  expect(said(page.byId("c-confirm")).indexOf("Link this dongle to other.example.invalid?") >= 0 &&
    said(page.byId("c-confirm")).indexOf(NOPASS) < 0 && !page.posts.length, "the question before linking");
  await page.click("confirmno");
  expect(!page.posts.length && page.byId("c-line").value !== "", "cancelled, the line stays");
  await page.click("c-use");
  await page.click("confirmyes");
  expect(page.sentTo[0] === "/api/cloud" && same(form(page), { action: "link", line: LINE }) &&
    !page.byId("c-pass").open && page.byId("c-line").value === "", "linked with one click");

  page = await opened(config(), cloudDoc({ linked: true, account: "owner", key: true }));
  page.byId("c-line").value = LINE;
  await page.click("c-use");
  expect(said(page.byId("c-confirm")).indexOf(NOPASS) >= 0, "without a web password the page says so");
  expect(said(page.byId("c-confirm")).indexOf("It is linked to owner at cloud.example.invalid now") >= 0,
    "another server than the linked one is named");
  const DOWN = "The link is down while this line waits, up to 30 minutes; Cancel linking brings it back.";
  expect(said(page.byId("c-confirm")).indexOf(DOWN) >= 0 && said(page.byId("c-confirm")).indexOf("ends when") < 0,
    "a linked dongle is told that its link is down meanwhile");
  page = await opened(config(), cloudDoc({ linked: true, account: "owner", key: true, server: "other.example.invalid" }));
  page.byId("c-line").value = LINE;
  await page.click("c-use");
  expect(said(page.byId("c-confirm")).indexOf(DOWN) >= 0 && said(page.byId("c-confirm")).indexOf("It is linked to") < 0,
    "the same server too");
  page = await opened(withPassword, cloudDoc({}));
  page.byId("c-line").value = LINE;
  await page.click("c-use");
  expect(said(page.byId("c-confirm")).indexOf("The link is down") < 0, "not without a link");

  // What is no link line goes to the dongle without a question: it says why.
  page = await opened(withPassword, cloudDoc({}), { status: 400, error: "not a link line" });
  page.byId("c-line").value = "msb1;a.example;1;2;K+/=";
  await page.click("c-use");
  expect(same(form(page), { action: "link", line: "msb1;a.example;1;2;K+/=" }) && text(page, "c-msg") === "not a link line" &&
    page.byId("c-line").value !== "", "refused by the dongle, the line stays");

  // No web password: the popup before turning on.
  page = await opened(config(), cloudDoc({}), cloudDoc({ on: true }));
  await page.click("c-on");
  expect(page.byId("c-pass").open && !page.posts.length, "the popup first");
  await page.click("c-nopass");
  expect(!page.byId("c-pass").open && form(page).action === "on", "without one");
  page = await opened(config(), cloudDoc({}));
  await page.click("c-on");
  await page.click("c-setpass");
  expect(!page.byId("c-pass").open && !page.posts.length && page.el("web_user").focused, "set one now");

  for (const [id, action] of [["c-on", "off"], ["c-cancel", "cancel"], ["c-forget", "forget"]]) {
    page = await opened(config(), cloudDoc({ on: true, source: "own" }));
    await page.click(id);
    expect(page.sentTo[0] === "/api/cloud" && same(form(page), { action }) && !page.byId("c-pass").open, id);
  }
  page = await opened(config(), cloudDoc({ on: true }), { status: 409, error: "not in safe mode" });
  await page.click("c-forget");
  expect(!page.byId("c-msg").hidden && text(page, "c-msg") === "not in safe mode", "a refusal is shown");

  // Another Wi-Fi name: asked while there is a link, and only then.
  page = await opened(config(), cloudDoc({ on: true, key: true }), { saved: true, reboot: true });
  page.set("wifi_ssid", "cafe");
  expect((await page.save()) === null && said(page.fixed.confirm).indexOf("Changing the Wi-Fi network ends the cloud " +
    "link; you will need a new line from your website's Add a dongle.") >= 0, "asked before the save");
  await page.click("confirmyes");
  expect(form(page).wifi_ssid === "cafe", "then saved");
  page = await opened(config(), cloudDoc({ on: true, key: true }), { saved: true, reboot: true });
  page.set("hostname", "other");
  expect(same(await page.save(), { hostname: "other" }), "another field: not asked");
  page = await opened(config(), cloudDoc({}), { saved: true, reboot: true });
  page.set("wifi_ssid", "cafe");
  expect(same(await page.save(), { wifi_ssid: "cafe" }), "without a link: not asked");
}

async function main() {
  await cloudChecks();
  await backupNameChecks();
  await saveChecks();
  await autoOwnChecks();
  await resultChecks();
  await lostChecks();
  await addressChecks();
  await restoreChecks();
  await zoneChecks();
  await restoreZoneChecks();
  await optionChecks();
  await restoreAddressChecks();
  for (const what of fails) console.log("FAIL: " + what);
  console.log("settings page: " + checks + " checks, " + fails.length + " failed");
  process.exit(fails.length ? 1 : 0);
}

main().catch((e) => { console.log("FAIL: " + e.stack); process.exit(1); });
