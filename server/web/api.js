// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// What every page shares: calls to /api/v1/, the live socket, the theme choice and the small building blocks.
// Everything from the server is put on the page as text, never as markup.
"use strict";
var MSB = (function () {
  var csrf = "";
  // Who this page was loaded for, as its first "session" answer named them. null: not told yet.
  var identity = null;

  // ---- theme: auto follows the system; light and dark are kept in the browser.
  var THEMES = ["auto", "light", "dark"];
  function theme() {
    var t = null;
    try { t = window.localStorage.getItem("msb-theme"); } catch (e) { t = null; }
    return THEMES.indexOf(t) >= 0 ? t : "auto";
  }
  function applyTheme(t) {
    if (t === "auto") document.documentElement.removeAttribute("data-theme");
    else document.documentElement.setAttribute("data-theme", t);
  }
  function chooseTheme(t) {
    try { window.localStorage.setItem("msb-theme", t); } catch (e) { /* the choice then lasts for this page */ }
    applyTheme(t);
  }
  applyTheme(theme());

  // ---- calls. Each resolves to {status, data}; data is {} where the reply is not JSON, status 0 where none came.
  // No call waits longer than this (ms): longer than the server's 10 s for a command's answer (commands.py).
  var WAIT = 15000;
  function unreachable() { return { status: 0, data: { error: "cannot reach the server" } }; }
  function call(method, path, body, again, keepalive) {
    var options = { method: method, credentials: "same-origin", headers: {} };
    var abort = new AbortController();
    var limit = window.setTimeout(function () { abort.abort(); }, WAIT);
    options.signal = abort.signal;
    if (keepalive) options.keepalive = true;   // the request outlives the page
    if (method !== "GET") {
      options.headers["Content-Type"] = "application/json";
      if (csrf) options.headers["X-CSRF-Token"] = csrf;
      options.body = JSON.stringify(body || {});
    }
    function done(result) {
      window.clearTimeout(limit);
      return result;
    }
    return fetch("/api/v1/" + path, options).then(function (reply) {
      // A proxy's bot check cannot be solved by a background call: loading the page again lets the browser do it.
      if (reply.headers.get("cf-mitigated") === "challenge") {
        window.location.reload();
        return done({ status: reply.status, data: {} });
      }
      return reply.json().catch(function () { return {}; }).then(function (data) {
        done();
        if (abort.signal.aborted) return unreachable();
        // The account's number, not its name: a deleted account's name can be taken by a new one.
        if (path === "session" && reply.status === 200 && identity === null && data.account) identity = data.account;
        // Signing in, out or up changes who the page is for; only what such a page does itself.
        if (path === "session" && method === "POST" && reply.status === 200 && data.account) identity = data.account;
        if (data && data.csrf && (identity === null || !data.account || data.account === identity)) csrf = data.csrf;
        // The page's token is older than its sign-in (another tab, the back button): fetch the current one and
        // send the same request once more, instead of telling the person to reload.
        if (reply.status === 403 && data && data.error === "the page is out of date, reload it" && !again) {
          // Only for the same person: what the form shows is theirs. Anybody else: nothing is sent, the page loads anew.
          return call("GET", "session").then(function (current) {
            if (current.status !== 200) return { status: reply.status, data: data };
            if (identity === null || current.data.account !== identity) {
              window.location.reload();
              return { status: 409, data: { error: "signed in as somebody else: loading the page again" } };
            }
            return call(method, path, body, true, keepalive);
          });
        }
        return { status: reply.status, data: data || {} };
      });
    }, function () {
      return done(unreachable());
    });
  }
  function get(path) { return call("GET", path); }
  function send(method, path, body, options) {
    return call(method, path, body, false, !!(options && options.keepalive));
  }
  function session() { return get("session"); }
  function errorText(reply) { return (reply.data && reply.data.error) || "that did not work (" + reply.status + ")"; }

  // ---- the live socket of one dongle. A socket that will not open is followed by an ordinary call.
  function socket(ref, onMessage) {
    var ws = null, opened = false, stopped = false;
    function again(seconds) { if (!stopped) window.setTimeout(open, seconds * 1000); }
    function open() {
      if (stopped) return;
      opened = false;
      ws = new WebSocket("wss://" + window.location.host + "/api/v1/ws");
      ws.onopen = function () { opened = true; ws.send(JSON.stringify({ type: "watch", dongle: ref })); };
      ws.onmessage = function (event) {
        var message;
        try { message = JSON.parse(event.data); } catch (e) { return; }
        if (message.type === "removed") stopped = true;
        onMessage(message);
      };
      ws.onclose = function () {
        if (stopped) return;
        if (opened) { again(3); return; }
        get("dongles/" + ref).then(function (reply) {
          onMessage({ type: "detail", dongle: ref, data: reply.data, status: reply.status });
          again(10);
        });
      };
    }
    open();
    return { close: function () { stopped = true; if (ws) ws.close(); } };
  }

  // ---- building blocks
  function el(tag, className, text) {
    var e = document.createElement(tag);
    if (className) e.className = className;
    if (text !== undefined && text !== null) e.textContent = String(text);
    return e;
  }
  function add(parent) {
    for (var i = 1; i < arguments.length; i++) if (arguments[i]) parent.appendChild(arguments[i]);
    return parent;
  }
  function clear(e) { e.textContent = ""; return e; }
  function icon(name) {
    var ns = "http://www.w3.org/2000/svg";
    var svg = document.createElementNS(ns, "svg"), use = document.createElementNS(ns, "use");
    use.setAttribute("href", "icons.svg#" + name);
    svg.setAttribute("aria-hidden", "true");
    svg.appendChild(use);
    return svg;
  }
  function pill(status) {
    var kind = { online: "online", offline: "offline", blocked: "blocked", "needs linking": "needs" }[status] || "waiting";
    return el("span", "pill " + kind, status);
  }
  // Shows an error card in the element, with "Retry" where there is something to try again; no message hides it.
  function banner(where, message, retry) {
    clear(where);
    where.hidden = !message;
    if (!message) return;
    var card = el("div", "card banner");
    add(card, icon("warning"), el("p", "", message));
    if (retry) {
      var button = el("button", "action", "Retry");
      button.addEventListener("click", retry);
      card.appendChild(button);
    }
    where.appendChild(card);
  }
  // The link line with its copy button and note (sign-up and "Add a dongle"). It holds a one time token: it is put on
  // the page as text and never into an address.
  function linkLine(where, line) {
    clear(where);
    var copy = el("button", "second", "Copy");
    copy.type = "button";
    copy.addEventListener("click", function () {
      navigator.clipboard.writeText(line).then(function () { copy.textContent = "Copied"; });
    });
    add(where, el("p", "note", "Paste this line on your dongle's settings page, under Cloud, and press Link. It works once, for 30 minutes."),
      el("code", "line number", line), copy);
  }

  // A waiting line ({ref, line}) is kept for this tab, so that a reload shows it again. null forgets it.
  function keep(key, value) {
    try {
      if (value) window.sessionStorage.setItem(key, JSON.stringify(value));
      else window.sessionStorage.removeItem(key);
    } catch (e) { /* the line then lasts for this page */ }
  }
  function kept(key) {
    try {
      var value = JSON.parse(window.sessionStorage.getItem(key));
      return value && value.ref && value.line ? value : null;
    } catch (e) { return null; }
  }

  // Asks how a claim ends; calls done(state, text, data) once it is no longer waiting. waiting(text), if given, hears
  // why the last try did not link while the claim goes on.
  function follow(ref, done, waiting) {
    get("claims/" + ref).then(function (reply) {
      if (reply.status === 200 && reply.data.state === "waiting" || reply.status === 0 || reply.status === 429 || reply.status >= 500) {
        if (waiting && reply.status === 200) waiting(reply.data.text);
        window.setTimeout(function () { follow(ref, done, waiting); }, 2000);
      } else if (reply.status === 200) {
        done(reply.data.state, reply.data.text, reply.data);
      } else if (reply.status === 404) {
        done("gone", "this line has ended: make a new one", {});
      } else {
        done("refused", errorText(reply), {});
      }
    });
  }

  // The theme button every page has in its header.
  var button = document.getElementById("theme");
  if (button) {
    button.textContent = "Theme: " + theme();
    button.addEventListener("click", function () {
      var next = THEMES[(THEMES.indexOf(theme()) + 1) % THEMES.length];
      chooseTheme(next);
      button.textContent = "Theme: " + next;
    });
  }
  // "Sign out" on the pages of a signed-in person.
  var out = document.getElementById("signout");
  if (out) {
    out.addEventListener("click", function () {
      out.disabled = true;
      send("DELETE", "session").then(function (reply) {
        out.disabled = false;
        // Gone only where the server says so, or says there is no session.
        if (reply.status !== 200 && reply.status !== 401) {
          var where = document.getElementById("error");
          if (where) banner(where, "Not signed out: " + errorText(reply), function () { out.click(); });
          return;
        }
        keep("msb-add", null);
        // This browser's push is not given to whoever signs in next (push.js renews only for the same name).
        try { window.localStorage.setItem("msb-push", ""); } catch (e) { /* nothing was kept */ }
        window.location.assign("signin.html");
      });
    });
  }
  // The start page only forwards.
  if (document.body && document.body.dataset && document.body.dataset.page === "index") {
    session().then(function (reply) {
      window.location.replace(reply.data.user ? "dongles.html" : "signin.html");
    });
  }

  return {
    get: get, send: send, session: session, socket: socket, errorText: errorText, follow: follow,
    el: el, add: add, clear: clear, icon: icon, pill: pill, banner: banner, linkLine: linkLine, keep: keep, kept: kept,
    theme: theme, chooseTheme: chooseTheme
  };
})();
