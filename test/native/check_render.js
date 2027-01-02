// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// What a browser makes of the packed pages, against their sources:
//  - the style sheet: the same number of rules with the same text (CSSStyleSheet drops a rule it cannot parse
//    without a word, so the count is compared too),
//  - each document: the same tree and attributes, runs of white space taken as one space,
//  - each page with a stub dongle, at 390, 520, 720, 1000 and 1280 px, light and dark: no pixel differs. In headless Chromium, and on
//    macOS in WebKit as well (check_render.swift, needs swiftc).
// Needs a playwright-core directory in MSB_PLAYWRIGHT and its Chromium, or one named by MSB_CHROMIUM.
// Use: node check_render.js <web directory> <directory of the unpacked pages> <settings description> <config document>
"use strict";
const fs = require("fs");
const os = require("os");
const path = require("path");
const { execFileSync } = require("child_process");
const { chromium } = require(path.resolve(process.env.MSB_PLAYWRIGHT));

const [sources, packed, descriptionFile, configFile] = process.argv.slice(2).map((p) => path.resolve(p));
let checks = 0;
const fails = [];
function expect(ok, what) {
  checks++;
  if (!ok) fails.push(what);
}

const PAGES = { "/": "index.html", "/settings": "settings.html", "/log": "log.html", "/update": "update.html" };
const WIDTHS = [390, 520, 720, 1000, 1280];
const THEMES = ["light", "dark"];
const TYPES = { ".html": "text/html; charset=utf-8", ".css": "text/css; charset=utf-8",
  ".js": "text/javascript; charset=utf-8" };
// An element each page's script has to have filled, so that two empty pages are not found equal.
const FILLED = { "/": "#extras > *", "/settings": "#form section", "/log": "#log li", "/update": "#about dt" };

// The stub dongle: an AUX unit, so that the page shows a slider, switches, a number box and the raw frame sender.
function choice(key, options, labels) {
  return { key, type: "number", writable: true, kind: "choice", available: true, options, labels };
}
const flag = (key, writable) => ({ key, type: "bool", writable, kind: "bool", available: true });
const extras = [flag("turbo", true), flag("display", true), flag("clean", false),
  { key: "power_limit_value", type: "number", writable: true, kind: "number", available: true, min: 30, max: 100,
    step: 1, unit: "%" },
  choice("vertical_louver", ["0", "1", "2", "3", "4", "5", "7"],
    ["swing", "top", "upper middle", "middle", "lower middle", "bottom", "stop"])];
const limits = [16, 32];
const api = {
  "/api/v1/state": { protocol: "AUX", link: true, valid: true, mode: "cool", target: 23.5, fan: "high",
    swing: "horizontal", room: 20.8, outdoor: 17, error: 0,
    extras: { turbo: false, display: true, clean: false, power_limit_value: 60, vertical_louver: 3 } },
  "/api/v1/capabilities": { protocol: "AUX", modes: ["off", "auto", "cool", "dry", "heat", "fan_only"],
    fan_modes: ["auto", "low", "medium", "high"], swing_modes: ["off", "vertical", "horizontal", "both"],
    target: { min: 16, max: 32, step: 0.5, modes: { cool: limits } }, outdoor_temperature: true, self_clean: true,
    extras },
  "/api/v1/info": { name: "Bedroom", firmware: "2.0.0", build_id: "0000000", sketch_size: 553648,
    flash_size: 4194304, update_free: 401408, copyright: "Copyright", library_notice: "Libraries" },
  "/api/state": { wifi: "connected to home, 192.168.1.40, RSSI -61 dBm", rssi: -61, ip: "192.168.1.40",
    uptime_s: 8681, time: "2027-01-01 10:00", free_heap: 30000, reset_reason: "Software/System restart" },
  "/api/v1/settings": JSON.parse(fs.readFileSync(descriptionFile, "utf8")),
  "/api/config": Object.assign(JSON.parse(fs.readFileSync(configFile, "utf8")), { mqtt_enabled: 1 }),
  "/api/cloud": { on: true, source: "public", server: "cloud.example.invalid", connected: true, status: "connected",
    key: true, linked: true, account: "owner", net_changed: false, code: "", left: 0, web: "", last_error: "" },
  "/api/log": [{ ms: 8000000, dir: "rx", hex: "bb 00 07 00 00 00 00 00" },
    { ms: 8600000, dir: "tx", hex: "bb 00 06 80 00 00 02 00" }]
};
// The same clock for every run, no event stream and nothing that moves.
const INIT = "Date.now=function(){return 1800000000000};window.EventSource=undefined;" +
  "document.addEventListener('DOMContentLoaded',function(){var s=document.createElement('style');" +
  "s.textContent='*,*::before,*::after{transition:none!important;animation:none!important;caret-color:transparent!important}';" +
  "document.head.appendChild(s)});";

// The stub dongle with the pages of dir.
function serve(route, dir) {
  const at = new URL(route.request().url()).pathname;
  if (api[at]) return route.fulfill({ contentType: "application/json", body: JSON.stringify(api[at]) });
  const file = path.join(dir, PAGES[at] || path.basename(at));
  if (!fs.existsSync(file)) return route.fulfill({ status: 404, body: "" });
  return route.fulfill({ contentType: TYPES[path.extname(file)], body: fs.readFileSync(file) });
}

async function shoot(browser, dir, url, width, theme) {
  const context = await browser.newContext({ viewport: { width, height: 900 }, colorScheme: theme });
  const page = await context.newPage();
  const errors = [];
  page.on("pageerror", (e) => errors.push(e.message));
  await page.addInitScript(INIT);
  await page.route("**/*", (route) => serve(route, dir));
  await page.goto("http://dongle.test" + url);
  await page.waitForSelector(FILLED[url], { state: "attached" });
  await page.waitForTimeout(500);
  const image = await page.screenshot({ fullPage: true, animations: "disabled" });
  expect(errors.length === 0, url + " " + dir + ": " + errors.join("; "));
  await context.close();
  return image;
}

// In the browser: the rules of a style sheet, nested ones included.
function rules(text) {
  const sheet = new CSSStyleSheet();
  sheet.replaceSync(text);
  const walk = (list) => Array.from(list, (r) => r.cssRules && r.cssRules.length
    ? [r.cssText.slice(0, r.cssText.indexOf("{")).trim(), walk(r.cssRules)] : r.cssText);
  return walk(sheet.cssRules);
}
const count = (list) => list.reduce((n, r) => n + (Array.isArray(r) ? 1 + count(r[1]) : 1), 0);
// In the browser: a document as nested lists. Comments are left out, the text around them is one text.
function tree(text) {
  const doc = new DOMParser().parseFromString(text, "text/html");
  const walk = (node) => {
    const out = [];
    let run = "";
    const flush = () => {
      const t = run.replace(/[ \t\r\n\f]+/g, " ");
      if (t) out.push(t);
      run = "";
    };
    for (const c of node.childNodes) {
      if (c.nodeType === Node.TEXT_NODE) run += c.data;
      if (c.nodeType !== Node.ELEMENT_NODE && c.nodeType !== Node.DOCUMENT_TYPE_NODE) continue;
      flush();
      out.push(c.nodeType === Node.DOCUMENT_TYPE_NODE ? "!" + c.name
        : [c.tagName, Array.from(c.attributes, (a) => a.name + "=" + a.value), walk(c)]);
    }
    flush();
    return out;
  };
  return walk(doc);
}
// In the browser: the number of pixels in which two PNG pictures differ, -1 if their sizes do.
async function differing([a, b]) {
  const load = async (data) => {
    const image = await createImageBitmap(await (await fetch("data:image/png;base64," + data)).blob());
    const canvas = new OffscreenCanvas(image.width, image.height).getContext("2d");
    canvas.drawImage(image, 0, 0);
    return canvas.getImageData(0, 0, image.width, image.height);
  };
  const x = await load(a), y = await load(b);
  if (x.width !== y.width || x.height !== y.height) return -1;
  const p = new Uint32Array(x.data.buffer), q = new Uint32Array(y.data.buffer);
  let n = 0;
  for (let i = 0; i < p.length; i++) if (p[i] !== q[i]) n++;
  return n;
}

(async () => {
  // Without --disable-partial-raster headless Chromium draws the rounded tab bar of one unchanged page in either of two
  // ways, a few edge pixels apart (seen on the log page at 1280 px, from the sources and from the packed files alike).
  const options = { args: ["--disable-partial-raster"] };
  if (process.env.MSB_CHROMIUM) options.executablePath = process.env.MSB_CHROMIUM;
  const browser = await chromium.launch(options);
  const tool = await browser.newPage();
  const read = (dir, name) => fs.readFileSync(path.join(dir, name), "utf8");

  let sheets = 0;
  for (const name of fs.readdirSync(sources).filter((n) => n.endsWith(".css"))) {
    const a = await tool.evaluate(rules, read(sources, name)), b = await tool.evaluate(rules, read(packed, name));
    sheets += count(a);
    expect(count(a) > 0 && count(a) === count(b), name + ": " + count(a) + " rules in the source, " + count(b) + " packed");
    expect(JSON.stringify(a) === JSON.stringify(b), name + ": the rules have the same text");
  }
  for (const name of Object.values(PAGES)) {
    const a = await tool.evaluate(tree, read(sources, name)), b = await tool.evaluate(tree, read(packed, name));
    expect(JSON.stringify(a) === JSON.stringify(b), name + ": the same document");
  }

  const out = fs.mkdtempSync(path.join(os.tmpdir(), "msb_render_"));
  const pairs = [];  // [what, source picture, packed picture]
  const cases = [];
  for (const url of Object.keys(PAGES)) for (const width of WIDTHS) for (const theme of THEMES) {
    cases.push({ name: (PAGES[url].replace(".html", "")) + "-" + width + "-" + theme, url, file: PAGES[url], width,
      theme, filled: FILLED[url] });
  }
  for (const c of cases) {
    const a = await shoot(browser, sources, c.url, c.width, c.theme);
    const b = await shoot(browser, packed, c.url, c.width, c.theme);
    pairs.push(["chromium " + c.name, a, b]);
  }
  let engines = "Chromium";
  if (process.platform === "darwin") {
    engines += " and WebKit";
    const program = path.join(out, "shot");
    execFileSync("swiftc", ["-o", program, path.join(__dirname, "check_render.swift")], { stdio: "inherit" });
    fs.writeFileSync(path.join(out, "stub.json"), JSON.stringify({ init: INIT, cases,
      api: Object.fromEntries(Object.entries(api).map(([k, v]) => [k, JSON.stringify(v)])) }));
    for (const [dir, side] of [[sources, "source"], [packed, "packed"]]) {
      fs.mkdirSync(path.join(out, side));
      execFileSync(program, [path.join(out, "stub.json"), dir, path.join(out, side)], { stdio: "inherit" });
    }
    for (const c of cases) {
      pairs.push(["webkit " + c.name, fs.readFileSync(path.join(out, "source", c.name + ".png")),
        fs.readFileSync(path.join(out, "packed", c.name + ".png"))]);
    }
  }
  for (const [what, a, b] of pairs) {
    const n = await tool.evaluate(differing, [a.toString("base64"), b.toString("base64")]);
    expect(n === 0, what + ": " + (n < 0 ? "the sizes differ" : n + " pixels differ"));
    if (n !== 0) {
      fs.writeFileSync(path.join(out, what.replace(" ", "-") + "-source.png"), a);
      fs.writeFileSync(path.join(out, what.replace(" ", "-") + "-packed.png"), b);
    }
  }
  // The comparison does see a difference: the light and the dark picture of one page.
  for (const engine of engines.split(" and ")) {
    const of = (theme) => pairs.find((p) => p[0] === engine.toLowerCase() + " index-390-" + theme)[1].toString("base64");
    expect(await tool.evaluate(differing, [of("light"), of("dark")]) !== 0, engine + ": light and dark differ");
  }
  // The control page's messages lie in kept room: long ones move neither the set point panel nor the buttons under it.
  for (const width of [360, 1280]) {
    const context = await browser.newContext({ viewport: { width, height: 900 } });
    const page = await context.newPage();
    await page.addInitScript(INIT);
    await page.route("**/*", (route) => serve(route, packed));
    await page.goto("http://dongle.test/");
    await page.waitForSelector(FILLED["/"], { state: "attached" });
    await page.waitForTimeout(500);
    const places = () => page.evaluate(() => ["#hero", "#mode button", "#fan button", "#swing button"].map((s) => {
      const r = document.querySelector(s).getBoundingClientRect();
      return [r.top, r.height].join();
    }).join(" "));
    const empty = await places();
    await page.evaluate(() => {
      for (const id of ["msg", "msgp", "e-mode", "e-fan", "e-swing"]) document.getElementById(id).textContent =
        "A TCP bridge client is connected, so the dongle does not send to the unit. The unit did not take 24\u00b0. " +
        "See Last setting not sent.";
    });
    const full = await places();
    expect(empty === full, "messages at " + width + " px move nothing: " + empty + " | " + full);
    await context.close();
  }
  await browser.close();

  for (const what of fails) console.log("FAIL: " + what);
  console.log("rendering: " + sheets + " style rules, " + Object.keys(PAGES).length + " documents, " + pairs.length +
    " picture pairs in " + engines + ", " + checks + " checks, " + fails.length + " failed");
  if (fails.length) console.log("pictures that differ are in " + out);
  else fs.rmSync(out, { recursive: true, force: true });
  process.exit(fails.length ? 1 : 0);
})().catch((e) => {
  console.log("FAIL: " + e.stack);
  process.exit(1);
});
