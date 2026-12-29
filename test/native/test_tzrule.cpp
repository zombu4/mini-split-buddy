// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/tzrule.cpp: which POSIX time zone rules are taken, the zones offered and the rule of a fixed
// offset. How a rule is turned into local time is not tested here: that is the C library of the device.
// Build and run: sh test/native/run.sh
#include "tzrule.h"
#include <Arduino.h>

uint32_t fake_ms = 1000;
EspStub ESP;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

static void rules_taken() {
  static const char *const GOOD[] = {
      "UTC0", "<-05>5", "<+0530>-5:30", "<+14>-14", "<-12>12", "EST5EDT,M3.2.0,M11.1.0",
      "EST5EDT,M3.2.0,M11.1.0/2", "AEST-10AEDT,M10.1.0,M4.1.0/3", "<+00>0<+02>-2,M3.5.0/1,M10.5.0/3",
      "EST+05:00:00EDT+04,J60/+2:30:15,300/167", "IST-2IDT,M3.4.4/26,M10.5.0",
      "ABCDEFGHIJ0",       // 10 letters
      "<ABCD+123>0",       // 8 characters in brackets
      "STD-13DST,0,365",   // the implied daylight offset is 14 hours
  };
  for (const char *r : GOOD) expect(tzRuleValid(r), r);
}

static void rules_refused() {
  static const char *const BAD[] = {
      "", "EST", "5", "E5", "ES5", "EST25", "EST15", "EST14:30", "EST5:60", "EST005:00:60", "EST5 ", " EST5", ":EST5",
      "EST5x", "EST5EDT", "EST5EDT4", "EST5,M3.2.0,M11.1.0", "EST5EDT,M3.2.0", "EST5EDT,M13.1.0,M11.1.0",
      "EST5EDT,M0.1.0,M11.1.0", "EST5EDT,M3.6.0,M11.1.0", "EST5EDT,M3.0.0,M11.1.0", "EST5EDT,M3.2.7,M11.1.0",
      "EST5EDT,J0,J365", "EST5EDT,J1,J366", "EST5EDT,0,366", "EST5EDT,M3.2.0/-1,M11.1.0", "EST5EDT,M3.2.0,M11.1.0/-1",
      "EST5EDT,M3.2.0/168,M11.1.0", "EST5EDT,M3.2.0,M11.1.0,", "EST5EDT,M3.2.0,M11.1.0x", "<-05", "<-05>", "<ab>0",
      "<-0 5>5",
      "ABCDEFGHIJK0",      // 11 letters
      "<ABCD+1234>0",      // 9 characters in brackets
      "STD-14DST,0,365",   // the implied daylight offset would be 15 hours
  };
  for (const char *r : BAD) expect(!tzRuleValid(r), r);
  // 63 characters fit cfg.time_zone, 64 do not. Zeros in front of a day number make a rule of any length.
  const std::string fits = "ABCDEFGHIJ+05:00:00KLMNOPQRST+04:00:00,J001/100:00:00,J300/1:00";
  expect(fits.size() == 63 && tzRuleValid(fits.c_str()), "63 characters");
  expect(!tzRuleValid((fits + "0").c_str()), "64 characters");
}

static void offered_zones_are_valid() {
  std::string rule, label;
  size_t n = 0;
  for (; tzChoice(n, rule, label); n++) {
    expect(tzRuleValid(rule.c_str()) && !label.empty(), label.c_str());
    std::string other, otherLabel;
    for (size_t k = 0; k < n; k++) {
      tzChoice(k, other, otherLabel);
      expect(other != rule && otherLabel != label, "listed once");
    }
  }
  expect(n == 23, "23 zones");
  expect(tzChoice(0, rule, label) && rule == "UTC0" && label == "UTC", "UTC first");
  expect(tzChoice(1, rule, label) && rule == "EST5EDT,M3.2.0,M11.1.0" && label == "US Eastern (New York, Toronto)",
         "US Eastern");
}

static void fixed_offsets() {
  static const struct { int16_t minutes; const char *rule; } CASES[] = {
      {0, "UTC0"}, {-300, "<-05>5"}, {330, "<+0530>-5:30"}, {840, "<+14>-14"}, {-720, "<-12>12"},
      {345, "<+0545>-5:45"}, {-210, "<-0330>3:30"}, {1, "<+0001>-0:01"}, {841, "UTC0"}, {-721, "UTC0"},
      {32767, "UTC0"}, {-32768, "UTC0"},
  };
  for (const auto &c : CASES) {
    char out[TZ_RULE_SIZE];
    memset(out, 'x', sizeof(out));
    tzFromOffset(c.minutes, out);
    expect(!strcmp(out, c.rule), c.rule);
    bool rest = true;
    for (size_t i = strlen(out); i < sizeof(out); i++) rest = rest && !out[i];
    expect(rest, "the rest of the buffer is zero");
  }
  for (int m = -720; m <= 840; m++) {
    char out[TZ_RULE_SIZE];
    tzFromOffset(static_cast<int16_t>(m), out);
    if (!tzRuleValid(out)) expect(false, out);
  }
}

// timeText() writes what strftime writes with "%Y-%m-%d %H:%M".
static void time_text() {
  for (long long at = 0; at < 4102444800LL; at += 8640061) {
    const time_t t = static_cast<time_t>(at);
    struct tm parts;
    gmtime_r(&t, &parts);
    char want[24], got[24];
    strftime(want, sizeof(want), "%Y-%m-%d %H:%M", &parts);
    timeText(parts, got);
    if (strcmp(want, got)) expect(false, want);
  }
}

int main() {
  time_text();
  rules_taken();
  rules_refused();
  offered_zones_are_valid();
  fixed_offsets();
  printf("tzrule: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
