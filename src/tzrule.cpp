// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tzrule.cpp - see tzrule.h.
//
// The limits are those of the parser behind setTZ(), newlib's tzset(): it reads a name of letters with a width of 10
// and one in angle brackets with a width of 9 counting the '<', and rule times as unsigned numbers. A rule it cannot
// read leaves the zone as it was, without an error, so such a rule is refused here.
#include "tzrule.h"
#include <Arduino.h>  // PROGMEM, memcpy_P
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

const long MAX_OFFSET_S = 14 * 3600;

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isLetter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

// Each reader below takes its part from the front of p and moves p behind it. False if the part is not there.

bool name(const char *&p) {
  int n = 0;
  if (*p == '<') {
    for (p++; isLetter(*p) || isDigit(*p) || *p == '+' || *p == '-'; p++) n++;
    if (*p != '>') return false;
    p++;
    return n >= 3 && n <= 8;
  }
  for (; isLetter(*p); p++) n++;
  return n >= 3 && n <= 10;
}

// 1 to maxDigits digits with a value of lo..hi.
bool number(const char *&p, int maxDigits, long lo, long hi, long &value) {
  int n = 0;
  value = 0;
  for (; isDigit(*p) && n < maxDigits; p++, n++) value = value * 10 + (*p - '0');
  return n && !isDigit(*p) && value >= lo && value <= hi;
}

// h[:mm[:ss]], as seconds.
bool clockTime(const char *&p, long maxHours, long &seconds) {
  long part;
  if (!number(p, 3, 0, maxHours, part)) return false;
  seconds = part * 3600;
  for (long unit = 60; unit >= 1 && *p == ':'; unit /= 60) {
    p++;
    if (!number(p, 2, 0, 59, part)) return false;
    seconds += part * unit;
  }
  return true;
}

// The offset of a zone, with its sign as written (positive is west of Greenwich).
bool offset(const char *&p, long &seconds) {
  const bool minus = *p == '-';
  if (*p == '+' || *p == '-') p++;
  if (!clockTime(p, MAX_OFFSET_S / 3600, seconds) || seconds > MAX_OFFSET_S) return false;
  if (minus) seconds = -seconds;
  return true;
}

// A ',' and the day a change happens, with an optional time.
bool change(const char *&p) {
  if (*p++ != ',') return false;
  long x;
  if (*p == 'M') {
    p++;
    if (!number(p, 2, 1, 12, x) || *p++ != '.') return false;
    if (!number(p, 1, 1, 5, x) || *p++ != '.') return false;
    if (!number(p, 1, 0, 6, x)) return false;
  } else if (*p == 'J') {
    p++;
    if (!number(p, 3, 1, 365, x)) return false;
  } else if (!number(p, 3, 0, 365, x)) {
    return false;
  }
  if (*p != '/') return true;
  p++;
  if (*p == '+') p++;
  return clockTime(p, 167, x);
}

// The zones of the settings page. Each rule is the one of the core's TZ.h (cores/esp8266/TZ.h) at the line named.
// The table is in flash; an entry is copied out before it is used.
struct Zone {
  char rule[32], label[36];
};
const Zone TZ_CHOICES[] PROGMEM = {
    {"UTC0", "UTC"},                                                                 // Etc_UTC, line 472
    {"EST5EDT,M3.2.0,M11.1.0", "US Eastern (New York, Toronto)"},                    // 168, 209
    {"CST6CDT,M3.2.0,M11.1.0", "US Central (Chicago)"},                              // 102
    {"MST7MDT,M3.2.0,M11.1.0", "US Mountain (Denver)"},                              // 111
    {"MST7", "Arizona (Phoenix)"},                                                   // 180
    {"PST8PDT,M3.2.0,M11.1.0", "US Pacific (Los Angeles)"},                          // 148
    {"AKST9AKDT,M3.2.0,M11.1.0", "Alaska (Anchorage)"},                              // 68
    {"HST10", "Hawaii (Honolulu)"},                                                  // 418
    {"AST4ADT,M3.2.0,M11.1.0", "Atlantic (Halifax)"},                                // 128
    {"NST3:30NDT,M3.2.0,M11.1.0", "Newfoundland (St. John's)"},                      // 199
    {"GMT0BST,M3.5.0/1,M10.5.0", "UK and Ireland (London)"},                         // 357
    {"CET-1CEST,M3.5.0,M10.5.0/3", "Central Europe (Berlin, Paris)"},                // 337, 366
    {"EET-2EEST,M3.5.0/3,M10.5.0/4", "Eastern Europe (Athens)"},                     // 335
    {"MSK-3", "Moscow"},                                                             // 364
    {"IST-5:30", "India (Kolkata)"},                                                 // 267
    {"CST-8", "China (Shanghai)"},                                                   // 291
    {"JST-9", "Japan (Tokyo)"},                                                      // 299
    {"AEST-10AEDT,M10.1.0,M4.1.0/3", "Australia Eastern (Sydney)"},                  // 331
    {"ACST-9:30ACDT,M10.1.0,M4.1.0/3", "Australia Central (Adelaide)"},              // 320
    {"AWST-8", "Australia Western (Perth)"},                                         // 330
    {"NZST-12NZDT,M9.5.0,M4.1.0/3", "New Zealand (Auckland)"},                       // 404
    {"<-03>3", "Brazil (Sao Paulo)"},                                                // 195
    {"CST6", "Mexico City"},                                                         // 160
};

}  // namespace

bool tzRuleValid(const char *rule) {
  if (strlen(rule) >= TZ_RULE_SIZE) return false;
  const char *p = rule;
  long std_;
  if (!name(p) || !offset(p, std_)) return false;
  if (!*p) return true;  // no daylight saving
  if (!name(p)) return false;
  long dst = std_ - 3600;  // one hour east of standard when not written
  if (*p == '+' || *p == '-' || isDigit(*p)) {
    if (!offset(p, dst)) return false;
  }
  if (dst < -MAX_OFFSET_S) return false;
  return change(p) && change(p) && !*p;
}

void tzFromOffset(int16_t minutes, char (&out)[TZ_RULE_SIZE]) {
  memset(out, 0, sizeof(out));
  if (!minutes || minutes < -720 || minutes > 840) {
    strcpy(out, "UTC0");
    return;
  }
  const int a = abs(minutes), h = a / 60, m = a % 60;
  char mm[3] = "", after[4] = "";
  if (m) {
    snprintf(mm, sizeof(mm), "%02d", m);
    snprintf(after, sizeof(after), ":%02d", m);
  }
  // The name says the offset ahead of UTC; the number behind it is POSIX, positive west of Greenwich.
  snprintf(out, sizeof(out), "<%c%02d%s>%s%d%s", minutes > 0 ? '+' : '-', h, mm, minutes > 0 ? "-" : "", h, after);
}

bool tzChoice(size_t i, std::string &rule, std::string &label) {
  if (i >= sizeof(TZ_CHOICES) / sizeof(TZ_CHOICES[0])) return false;
  Zone z;
  memcpy_P(&z, &TZ_CHOICES[i], sizeof(z));
  rule = z.rule;
  label = z.label;
  return true;
}

void timeText(const struct tm &t, char (&out)[24]) {
  snprintf_P(out, sizeof(out), PSTR("%04u-%02u-%02u %02u:%02u"), (t.tm_year + 1900) % 10000u, (t.tm_mon + 1) % 100u,
             t.tm_mday % 100u, t.tm_hour % 100u, t.tm_min % 100u);
}
