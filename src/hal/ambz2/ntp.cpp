// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ntp.cpp - see ntp_inl.h.
#include <Arduino.h>

extern "C" {
#include <lwip/apps/sntp.h>
#include <lwip/priv/tcpip_priv.h>
}

namespace hal::ntp {
static char serverName[64];  // lwIP keeps the pointer it is given

static err_t run(struct tcpip_api_call_data *) {
  sntp_stop();
  sntp_setoperatingmode(SNTP_OPMODE_POLL);
  sntp_setservername(0, serverName);
  sntp_init();
  return ERR_OK;
}

void sntpStart(const char *server) {
  strlcpy(serverName, server, sizeof(serverName));
  struct tcpip_api_call_data data;
  tcpip_api_call(run, &data);
}
}
