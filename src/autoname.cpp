// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// autoname.cpp - see autoname.h.
#include "autoname.h"
#include "hal/sys.h"
#include <cstdio>
#include <cstring>

// "<prefix>-<chip id>"
void chipName(char (&out)[DEVICE_NAME_MAX], const char *prefix) {
  snprintf(out, sizeof(out), "%s-%06X", prefix, hal::sys::chipId());
}

// The name a settled protocol gives; "" for PROTO_NONE and unknown ids.
String defaultDeviceNameFor(ProtoId id) {
  const char *prefix = id == PROTO_AUX     ? "aux"
                       : id == PROTO_MIDEA ? "midea"
                       : id == PROTO_HAIER ? "haier"
                       : id == PROTO_TCL   ? "tcl"
                                           : nullptr;
  if (!prefix) return String("");
  char buf[DEVICE_NAME_MAX];
  chipName(buf, prefix);
  return String(buf);
}

bool autoNameApply(Config &c) {
  if (c.proto_detected != 1) return false;
  const String name = defaultDeviceNameFor(static_cast<ProtoId>(c.protocol));
  if (!name.c_str()[0] || !strcmp(c.hostname, name.c_str())) return false;
  char first[DEVICE_NAME_MAX];
  chipName(first, "minisplitbuddy");
  bool ours = !strcmp(c.hostname, first);
  for (int id = PROTO_AUX; id <= PROTO_TCL; id++)
    ours = ours || !strcmp(c.hostname, defaultDeviceNameFor(static_cast<ProtoId>(id)).c_str());
  if (!ours) return false;
  if (!c.mqtt_prefix[0]) memcpy(c.mqtt_prefix, c.hostname, sizeof(c.mqtt_prefix));
  memset(c.hostname, 0, sizeof(c.hostname));
  strncpy(c.hostname, name.c_str(), sizeof(c.hostname) - 1);
  return true;
}
