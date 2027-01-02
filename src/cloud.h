// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloud.h - the cloud link: the dongle is linked to an account by pasting the line that the website's "Add a dongle"
// gives, which names the server and a one time token; then it holds one MQTT connection over TLS to that server, with
// the server's key pinned, on which it publishes its state and takes commands.
// The link is off until a line is pasted, gives all its heap back for update checks and installs, and ends when the
// stored Wi-Fi network name changes (cloudprefs.h).
#pragma once
#include <Arduino.h>
#include <string>

void cloudBegin();  // in setup(), after the settings
void cloudLoop();   // every loop() pass of a normal boot while no update is written
// Drops the connection and frees everything the link holds; it comes back 2 s after the update work has ended.
// Allocates nothing. Before an update check, an install and any Update.begin().
void cloudPause();
void cloudStop();  // before a factory reset: drops the link; nothing of the record is written until the restart

// A request of the settings page: on, off, link, cancel or forget; line is the link line of "link", else "". Returns
// 200, or 400 / 409 with the reason in error. "link" never ends a working link before the server has taken the new one.
int cloudAction(const char *action, const char *line, std::string &error);
// The document of GET /api/cloud (docs/api.md), every field present; empty where the memory for it is missing.
String cloudDocument();
