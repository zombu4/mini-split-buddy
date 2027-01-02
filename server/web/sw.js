// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The service worker: it only shows the push notices. It caches nothing.
"use strict";
self.addEventListener("push", function (event) {
  var data = {};
  try { data = event.data.json(); } catch (e) { data = {}; }
  event.waitUntil(self.registration.showNotification(String(data.title || "Mini Split Buddy"),
    { body: String(data.body || ""), icon: "app-icon.png" }));
});
self.addEventListener("notificationclick", function (event) {
  event.notification.close();
  event.waitUntil(self.clients.openWindow("dongles.html"));
});
