// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host stand-in for lwIP's DNS calls, as far as src/hal/ambz2/wifi.cpp uses them.
#pragma once
struct ip_addr_t {
  unsigned addr;
};
inline ip_addr_t fakeSecondDns = {0};
inline const ip_addr_t *dns_getserver(int) { return &fakeSecondDns; }
inline bool ip_addr_isany(const ip_addr_t *a) { return !a || !a->addr; }
inline const char *ipaddr_ntoa(const ip_addr_t *) { return "9.9.9.9"; }
