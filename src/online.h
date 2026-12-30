// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// online.h - online updates from this repository's GitHub releases (design 23), of which only signed files are
// taken. A check only reports the newest release; installing is a request of a logged-in user (web.cpp).
// The download goes piece by piece into the calls of upload.h, which verify the file's signature; nothing here
// decides what is installed. All work happens in onlineLoop(), one step per loop() pass.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

class FixedOut;  // jsonout.h

void onlineBegin();   // in setup(), after the settings
void onlineLoop();    // every loop() pass
bool onlineActive();  // a download is being installed: no settings save, restart, factory reset or other upload

// The requests of web.cpp. Each returns the HTTP status of the answer and, unless it is 200, the reason in why.
int onlineCheck(const char *&why);  // at most one a minute
int onlineInstall(const char *version, const char *&why);  // version: what the last check reported
int onlineOptions(int daily, int offerPre, const char *&why);  // -1: unchanged

void onlineAppendInfo(std::string &json);  // the "online" member of /api/v1/info
void onlineStatusInfo(FixedOut &json);     // the same, into a buffer (busyweb.h)

// A check or an install runs, or an install waits for its restart: the web server's requests are answered by busyweb.h.
bool onlineBusy();
void onlineCancel(const char *why);  // ends a job that runs, with why as its error
// apiv1.cpp, apiMakeRoom: what its first look read and how many event streams were open before it and are kept, for the
// "room" of the "online" member.
void onlineNoteRoom(uint32_t free, uint32_t block, size_t openBefore, size_t openAfter);
