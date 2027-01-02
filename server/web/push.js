// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// This browser's push subscription. It belongs to the sign-in that sends it to the server, so it is sent again on each
// visit of the same person who allowed it; the name is kept in this browser and cleared at sign-out. Only "Allow on
// this device" enrols: a device that was removed from elsewhere is refused at a visit (410) and forgets its
// subscription.
"use strict";
var PUSH = (function () {
  var KEY = "msb-push";

  function supported() {
    return typeof navigator !== "undefined" && !!navigator.serviceWorker && !!window.PushManager && !!window.Notification;
  }
  function kept() { try { return window.localStorage.getItem(KEY); } catch (e) { return null; } }
  function keep(name) { try { window.localStorage.setItem(KEY, name); } catch (e) { /* asked again next time */ } }

  // The server's key, base64url, as the bytes subscribe() takes.
  function bytes(text) {
    var raw = window.atob(text.replace(/-/g, "+").replace(/_/g, "/") + "===".slice((text.length + 3) % 4));
    var out = new Uint8Array(raw.length);
    for (var i = 0; i < raw.length; i++) out[i] = raw.charCodeAt(i);
    return out;
  }

  function register(subscription, enroll) {
    var j = subscription.toJSON();
    var body = { endpoint: j.endpoint, p256dh: j.keys.p256dh, auth: j.keys.auth };
    if (enroll) body.enroll = true;
    return MSB.send("POST", "push/subscriptions", body);
  }

  function current() {
    return navigator.serviceWorker.getRegistration().then(function (registration) {
      return registration ? registration.pushManager.getSubscription() : null;
    });
  }

  // Asks the person's leave and subscribes. Resolves to "" or to why not.
  function allow(user) {
    if (!supported()) return Promise.resolve("This browser cannot take push notices.");
    return window.Notification.requestPermission().then(function (permission) {
      if (permission !== "granted") return "Notices were not allowed.";
      return MSB.get("push/key").then(function (reply) {
        if (reply.status !== 200) return MSB.errorText(reply);
        return navigator.serviceWorker.register("sw.js")
          .then(function () { return navigator.serviceWorker.ready; })
          .then(function (registration) {
            return registration.pushManager.subscribe({ userVisibleOnly: true, applicationServerKey: bytes(reply.data.key) });
          })
          .then(function (subscription) { return register(subscription, true); })
          .then(function (answer) {
            if (answer.status !== 200) return MSB.errorText(answer);
            keep(user);
            return "";
          });
      });
    }).catch(function () { return "This browser did not subscribe."; });
  }

  function renew(user) {
    if (!supported() || window.Notification.permission !== "granted" || kept() !== user) return Promise.resolve();
    return current().then(function (subscription) {
      return subscription ? register(subscription, false).then(function (answer) {
        return answer.status === 410 ? forget() : null;
      }) : null;
    }).catch(function () { return null; });
  }

  function forget() {
    keep("");
    if (!supported()) return Promise.resolve();
    return current().then(function (subscription) {
      return subscription ? subscription.unsubscribe() : null;
    }).catch(function () { return null; });
  }

  return { supported: supported, allow: allow, renew: renew, forget: forget };
})();
