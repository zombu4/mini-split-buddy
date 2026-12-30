// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host tests write every discovery payload they build to the file MSB_TPL_DUMP names (one "topic<TAB>payload" per
// line), for check_templates.py.
#pragma once
#include "api_core.h"
#include <cstdio>
#include <cstdlib>
#include <string>

inline void tplDump(const std::string &topic, const std::string &payload) {
  const char *path = getenv("MSB_TPL_DUMP");
  if (!path || payload.empty()) return;
  if (FILE *f = fopen(path, "a")) {
    fprintf(f, "%s\t%s\n", topic.c_str(), payload.c_str());
    fclose(f);
  }
}

// The discovery payloads of a real module as it stands (it has reported its status): its own option and label texts.
inline void tplDumpModule(const AcProtocol &p) {
  String x;
  p.extrasJson(x);
  DiscoveryInfo d;
  d.id = d.base = "dev";
  d.name = "dev";
  d.firmware = "1";
  d.discPrefix = "homeassistant";
  d.protocol = p.name();
  d.caps = p.caps();
  apiTargetSpan(p, d.targetMin, d.targetMax);
  d.auxSensors = false;
#ifdef MSB_TELEMETRY
  UnitCodes codes;
  d.unitCodes = p.unitCodes(codes);
#endif
  d.extras = apiExtras(x.c_str());
  for (const JsonField &f : d.extras) {
    if (p.extraReadOnly(f.key.c_str())) d.readOnly.push_back(f.key);
    ExtraInfo info;
    if (p.extraInfo(f.key.c_str(), info)) d.info.emplace_back(f.key, info);
  }
  apiDiscovery(d, [](void *, const std::string &t, const std::string &payload) { tplDump(t, payload); }, nullptr);
}
