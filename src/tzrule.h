// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tzrule.h - POSIX time zone rules as the core's TZ setting takes them: the check of a typed rule, the zones the
// settings page offers by city, and the rule of a fixed UTC offset. No network and no clock, so the host tests
// compile it as it is (test/native/test_tzrule.cpp).
#pragma once
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>

static const size_t TZ_RULE_SIZE = 64;  // cfg.time_zone: 63 characters and the terminating zero

// True if rule is a POSIX TZ rule that the C library on the dongle reads as written:
//   std offset [dst [offset] ,start[/time],end[/time]]
// A name is 3..10 letters, or 3..8 letters, digits, '+' or '-' between '<' and '>'. An offset is [+-]h[:mm[:ss]] of
// at most 14 hours, the daylight offset too where it is left out (one hour ahead of standard). A date is Mm.w.d, Jn
// or n; its time is h[:mm[:ss]] of 0..167 hours, not negative. A daylight name without the two dates is refused, so
// that no built-in default dates are used.
bool tzRuleValid(const char *rule);

// The rule of a fixed offset in minutes ahead of UTC, as settings of earlier versions hold it: 0 is "UTC0", -300
// "<-05>5", 330 "<+0530>-5:30". A value outside -720..840 gives "UTC0". The whole buffer is written.
void tzFromOffset(int16_t minutes, char (&out)[TZ_RULE_SIZE]);

// The i-th zone the settings page offers: its rule and the cities it is known by. false past the last one.
bool tzChoice(size_t i, std::string &rule, std::string &label);

// "YYYY-MM-DD HH:MM" of a broken down time, as strftime's "%Y-%m-%d %H:%M" writes it; strftime itself takes about
// 3 KB of flash, which the image needs to stay within the update room (tools/gzip_fw.py).
void timeText(const struct tm &t, char (&out)[24]);
