// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// build_defaults.h - compile-time defaults that differ per site.
// Put site values in src/secrets.h (not tracked by git), for example:
//   #define DEFAULT_WIFI_SSID   "my-network"
//   #define DEFAULT_WIFI_PASS   "my-password"
//   #define DEFAULT_HOSTNAME    "minisplit-1"
//   #define DEFAULT_NTP_SERVER  "192.0.2.1"
//   #define DEFAULT_TIME_ZONE   "CET-1CEST,M3.5.0,M10.5.0/3"   (POSIX TZ rule, tzrule.h; UTC without it)
// Without secrets.h the WiFi credentials are empty: the dongle opens its setup access point
// (minisplitbuddy-<chip id>) and the network is set on the Settings page. An empty DEFAULT_HOSTNAME means that
// same per-chip name. Defining NO_SITE_SECRETS ignores src/secrets.h (used by the host tests).
#pragma once

#if !defined(NO_SITE_SECRETS) && __has_include("secrets.h")
#include "secrets.h"
#endif

#ifndef DEFAULT_WIFI_SSID
#define DEFAULT_WIFI_SSID ""
#endif
#ifndef DEFAULT_WIFI_PASS
#define DEFAULT_WIFI_PASS ""
#endif
#ifndef DEFAULT_HOSTNAME
#define DEFAULT_HOSTNAME ""
#endif
#ifndef DEFAULT_NTP_SERVER
#define DEFAULT_NTP_SERVER "pool.ntp.org"
#endif
#ifndef DEFAULT_TIME_ZONE
#define DEFAULT_TIME_ZONE "UTC0"
#endif
// A longer rule would be cut off and read as another zone or none (cfg.time_zone holds 64 bytes).
static_assert(sizeof(DEFAULT_TIME_ZONE) <= 64, "DEFAULT_TIME_ZONE: 63 characters at most");
