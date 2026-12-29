// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The command sequence test of the protocol modules (midea-props-design.md, Addendum 18.5 and its resolutions): each
// case is put into the module from one unit state, the frame it then sends is decoded, and "error_keys" and
// "replaced_keys" are compared with what the case says.
//
// The sequences are chosen by hand, at most 300 runs over the four modules (each module's limit is at its table):
// - every inventory entry of Addendum 18.1 (AUX A1-A13, Haier H1-H11, Midea M1-M8, TCL T1-T4) and the entries its
//   resolutions add (C1, C2, C3, C9, C17), as two commands in both orders; an order the module refuses is a case that
//   says so, and a Haier entry that hOn and smartAir2 share is run on both;
// - three commands, and sequences that start with a fan value, where the loss depends on what came before;
// - the two Haier faults fixed in c2f4dae (a fan flag switched on again; a power switch with no mode queued brings
//   back the unit's own mode);
// - a switch's own "off", which must never be named failed where the frame carries it.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "proto/protocol.h"

// One command: a setting by key and value.
struct PairItem {
  std::string key, value;
  uint32_t bit;    // keyBit() of the key
  uint32_t group;  // keyBit() of the setting where two keys are one ("power" with "mode", TCL "fan_step" with "fan")
  uint32_t setting() const { return group ? group : bit; }
};
typedef std::vector<PairItem> PairSeq;

// One case: the unit state, "key=value key=value", and the names of "error_keys" and "replaced_keys" afterwards,
// space separated. failed == nullptr: the module refuses one of the commands, the one "replaced" holds as it is written
// in "commands", or the last one where "replaced" is nullptr.
struct PairCase {
  uint8_t state;
  const char *commands, *failed, *replaced;
};

// What a module did with a sequence from one unit state.
struct PairOutcome {
  bool accepted = true;       // every command was taken
  int refused = -1;           // the index of the command that was refused, -1 = none
  std::vector<bool> carried;  // per command: what the unit was told holds its value
  uint32_t failed = 0, replaced = 0;
};

static const struct {
  const char *name;
  ApiKey key;
} PAIR_KEYS[] = {
    {"beeper", AK_BEEPER}, {"target", AK_TARGET}, {"mode", AK_MODE}, {"fan", AK_FAN}, {"swing", AK_SWING}, {"power", AK_POWER},
    {"turbo", AK_TURBO}, {"mute", AK_MUTE}, {"sleep", AK_SLEEP}, {"health", AK_HEALTH}, {"clean", AK_CLEAN},
    {"display", AK_DISPLAY}, {"mildew", AK_MILDEW}, {"fahrenheit", AK_FAHRENHEIT}, {"power_limit", AK_POWER_LIMIT},
    {"power_limit_value", AK_POWER_LIMIT_VALUE}, {"vertical_louver", AK_VERTICAL_LOUVER},
    {"horizontal_louver", AK_HORIZONTAL_LOUVER}, {"eco", AK_ECO}, {"comfort", AK_COMFORT},
    {"vertical_swing_range", AK_VERTICAL_SWING_RANGE}, {"horizontal_swing_range", AK_HORIZONTAL_SWING_RANGE},
    {"fan_step", AK_FAN_STEP}, {"quiet", AK_QUIET}, {"heat_10c", AK_HEAT_10C}, {"lock_remote", AK_LOCK_REMOTE},
    {"breeze_away", AK_BREEZE_AWAY}, {"ionizer", AK_IONIZER}, {"freeze_protection", AK_FREEZE_PROTECTION},
    {"swing_angle_v", AK_SWING_ANGLE_V}, {"swing_angle_h", AK_SWING_ANGLE_H}};

// keyBit() of a name; 0 for "selfclean" and "restore", which are actions and not settings.
static inline uint32_t pairBit(const std::string &name) {
  for (const auto &k : PAIR_KEYS)
    if (name == k.name) return keyBit(k.key);
  return 0;
}
static inline std::vector<std::string> pairWords(const char *s) {
  std::vector<std::string> v;
  std::string w;
  for (;; s++) {
    if (*s && *s != ' ') w += *s;
    else {
      if (!w.empty()) v.push_back(w);
      w.clear();
      if (!*s) return v;
    }
  }
}
static inline uint32_t pairMask(const char *names) {
  uint32_t m = 0;
  for (const std::string &n : pairWords(names)) m |= pairBit(n);
  return m;
}
static inline std::string pairNames(uint32_t m) {
  std::string s;
  for (const auto &k : PAIR_KEYS)
    if (m & keyBit(k.key)) s += std::string(s.empty() ? "" : " ") + k.name;
  return s;
}
// powerKey: the module has a "power" setting of its own (Haier); else a power command is the mode.
static inline PairSeq pairItems(const char *commands, bool powerKey) {
  PairSeq s;
  for (const std::string &w : pairWords(commands)) {
    const size_t at = w.find('=');
    PairItem i{w.substr(0, at), w.substr(at + 1), 0, 0};
    i.bit = pairBit(i.key);
    if (i.key == "power") {
      if (powerKey) i.group = pairBit("mode");
      else i.bit = pairBit("mode");
    }
    if (i.key == "fan_step") i.group = pairBit("fan");
    s.push_back(i);
  }
  return s;
}

// A value the unit is asked to take. "off" of a switch or of the power asks nothing that has to show, and an action
// ("selfclean", "restore") is judged by the case alone.
static inline bool pairAsks(const PairItem &c) {
  if (!c.bit) return false;
  return c.value != "off" || c.key == "mode" || c.key == "swing";
}

// Gives the commands of a sequence to a module up to the first one it refuses.
static inline void pairGive(PairOutcome &o, const PairSeq &s, bool (*give)(const PairItem &)) {
  for (size_t i = 0; i < s.size() && o.accepted; i++) {
    o.accepted = give(s[i]);
    if (!o.accepted) o.refused = static_cast<int>(i);
  }
}

// Runs one case and returns the number of broken rules.
static inline int pairCheck(const char *label, const PairCase &pc, bool powerKey,
                            const std::function<PairOutcome(const PairSeq &)> &run) {
  int broken = 0;
  const PairSeq s = pairItems(pc.commands, powerKey);
  const PairOutcome o = run(s);
  auto report = [&](const char *why, const std::string &what) {
    broken++;
    printf("PAIR %s: %s | %s%s%s (failed \"%s\" replaced \"%s\")\n", label, pc.commands, why, what.empty() ? "" : " ",
           what.c_str(), pairNames(o.failed).c_str(), pairNames(o.replaced).c_str());
  };
  if (!pc.failed) {
    int want = static_cast<int>(s.size()) - 1;
    for (size_t i = 0; pc.replaced && i < s.size(); i++)
      if (s[i].key + "=" + s[i].value == pc.replaced) want = static_cast<int>(i);
    if (o.accepted) report("is taken, the case expects a refusal", "");
    else if (o.refused != want) report("is refused at another command than", s[want].key + "=" + s[want].value);
    return broken;
  }
  if (!o.accepted) {
    report("is refused", "");
    return broken;
  }
  if (o.failed != pairMask(pc.failed)) report("error_keys is not", std::string("\"") + pc.failed + "\"");
  if (o.replaced != pairMask(pc.replaced)) report("replaced_keys is not", std::string("\"") + pc.replaced + "\"");
  if (o.replaced & ~o.failed) report("replaced is not a part of failed", "");
  // A failure is named for a setting a command asked for, or for the other name of it: a turbo, quiet or mute that a
  // "fan" value set, and the "fan" value of such a switch.
  uint32_t asked = 0;
  bool action = false;
  for (const PairItem &c : s) {
    asked |= c.bit | c.group;
    action = action || !c.bit;  // a self clean or a restore names settings of its own
  }
  const uint32_t flags = pairMask("turbo quiet mute");
  if (asked & pairMask("fan")) asked |= flags;
  if (asked & flags) asked |= pairMask("fan");
  if (!action && (o.failed & ~asked)) report("names what no command asked for", pairNames(o.failed & ~asked));
  for (size_t i = 0; i < s.size(); i++) {
    bool overwritten = false;
    for (size_t j = i + 1; j < s.size(); j++) overwritten = overwritten || s[j].setting() == s[i].setting();
    if (overwritten || !s[i].bit) continue;
    const std::string item = s[i].key + "=" + s[i].value;
    if (o.carried[i]) {
      if (o.failed & s[i].bit) report("is carried and named failed:", item);
    } else if (pairAsks(s[i]) && !(o.failed & s[i].bit)) {
      report("is lost and not named:", item);
    }
  }
  return broken;
}
