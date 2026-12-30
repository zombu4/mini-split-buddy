// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// signing.h - the setting "Require signed firmware" of the signed builds (design 23.12). It is on unless the record of
// onlineprefs.h says otherwise. While it is off, web upload and ArduinoOTA take unsigned files and older
// versions; the format and slot checks still apply. An online download is signed, and newer, whatever it says. The
// network alone cannot switch it off without a power-on; without a web login, any power-on within 10 minutes of a
// request counts:
//   1. signingRequestOff()                                        stores a request with the time of day,
//   2. a start by power-on within 10 minutes of the request       (the plug pulled and put back),
//   3. signingConfirmOff() within 10 minutes after that start.
// A pending request is shown on every page; asking again while one is pending changes nothing.
// The request counts for the one start that follows it: signingBegin() takes it out of flash before anything else, so
// any other restart drops it. Switching it on again is one request, and a factory reset switches it on.
#pragma once
#include <string>

class FixedOut;  // jsonout.h

bool signingRequired();  // read from flash; true if the record is missing or damaged

void signingBegin();   // in setup(), after the settings
void signingLoop();    // every loop() pass: drops a request or a confirmation that has run out
void signingForget();  // the factory reset

// The requests of web.cpp, which has checked the login and the origin. Each returns the HTTP status of the answer and,
// unless it is 200, the reason in why.
int signingRequestOff(const char *&why);
int signingConfirmOff(const char *&why);
int signingRequireOn(const char *&why);

void signingAppendInfo(std::string &json);  // the "signature" member of /api/v1/info
void signingStatusInfo(FixedOut &json);     // the same, into a buffer (busyweb.h)
