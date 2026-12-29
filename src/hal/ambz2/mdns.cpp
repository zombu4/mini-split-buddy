// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// mdns.cpp - AmebaZ2 side of ../mdns.h on lwIP 2.1's responder (lwip/apps/mdns.h). Every call into lwIP runs through
// tcpip_api_call(), in the context that owns the stack; the responder reads the TXT values there too.
#include <Arduino.h>
#include <string>
#include "../mdns.h"

extern "C" {
#include <lwip/apps/mdns.h>
#include <lwip/igmp.h>
#include <lwip/netif.h>
#include <lwip/priv/tcpip_priv.h>
#include <lwip_netconf.h>
extern struct netif xnetif[NET_IF_NUM];
}

namespace hal::mdns {
static const int SERVICES = 2, TEXTS = 4;

struct Entry {
  std::string type;
  uint16_t port;
  std::string key[TEXTS], text[TEXTS];  // text[i] is "key=value"
};

static Entry entries[SERVICES];
static int entryCount = 0;
static char hostName[64] = "";
static bool started = false;

struct Netif {
  bool added = false;
  uint32_t address = 0;
  s8_t slot[SERVICES] = {-1, -1};
};
static Netif netifs[NET_IF_NUM];

enum Job : uint8_t { J_INIT, J_POLL, J_ANNOUNCE, J_RENAME, J_TEXT };

struct Call {
  struct tcpip_api_call_data base;  // first member: lwIP hands this pointer back
  Job job;
  Entry *entry;
  const char *key;
  const char *value;
};

static void txtRecords(struct mdns_service *service, void *userdata) {
  const Entry &e = *static_cast<const Entry *>(userdata);
  for (int i = 0; i < TEXTS; i++)
    if (!e.text[i].empty())
      mdns_resp_add_service_txtitem(service, e.text[i].c_str(), static_cast<u8_t>(e.text[i].size()));
}

static void addServices(int n) {
  for (int i = 0; i < entryCount; i++)
    if (netifs[n].slot[i] < 0)
      netifs[n].slot[i] = mdns_resp_add_service(&xnetif[n], hostName, entries[i].type.c_str(), DNSSD_PROTO_TCP,
                                                entries[i].port, 255, txtRecords, &entries[i]);
}

// An interface joins when it is up with an address, is announced again when the address changes and leaves when it
// goes down.
static void poll() {
  for (int n = 0; n < NET_IF_NUM; n++) {
    struct netif *nif = &xnetif[n];
    const uint32_t address = netif_is_up(nif) ? ip4_addr_get_u32(netif_ip4_addr(nif)) : 0;
    Netif &s = netifs[n];
    if (!address) {
      if (s.added) {
        mdns_resp_remove_netif(nif);
        s = Netif();
      }
      continue;
    }
    if (!s.added) {
      if (!(nif->flags & NETIF_FLAG_IGMP)) {
        nif->flags |= NETIF_FLAG_IGMP;
        igmp_start(nif);
      }
      if (mdns_resp_add_netif(nif, hostName, 255) != ERR_OK) continue;
      s.added = true;
      addServices(n);
      mdns_resp_announce(nif);
    } else {
      addServices(n);
      if (address != s.address) mdns_resp_announce(nif);
    }
    s.address = address;
  }
}

static void setTextNow(Entry &e, const char *key, const char *value) {
  int at = -1;
  for (int i = 0; i < TEXTS; i++) {
    if (e.key[i] == key) { at = i; break; }
    if (at < 0 && e.key[i].empty()) at = i;
  }
  if (at < 0) return;
  e.key[at] = key;
  e.text[at] = e.key[at] + "=" + value;
}

static err_t run(struct tcpip_api_call_data *data) {
  Call &c = *reinterpret_cast<Call *>(data);
  switch (c.job) {
    case J_INIT:
      mdns_resp_init();
      break;
    case J_POLL:
      poll();
      break;
    case J_ANNOUNCE:
      for (int n = 0; n < NET_IF_NUM; n++)
        if (netifs[n].added) mdns_resp_announce(&xnetif[n]);
      break;
    case J_RENAME:
      strlcpy(hostName, c.value, sizeof(hostName));
      for (int n = 0; n < NET_IF_NUM; n++) {
        if (!netifs[n].added) continue;
        mdns_resp_rename_netif(&xnetif[n], hostName);
        for (int i = 0; i < entryCount; i++)
          if (netifs[n].slot[i] >= 0) mdns_resp_rename_service(&xnetif[n], netifs[n].slot[i], hostName);
      }
      break;
    case J_TEXT:
      setTextNow(*c.entry, c.key, c.value);
      break;
  }
  return ERR_OK;
}

static void call(Job job, const char *value = nullptr, Entry *entry = nullptr, const char *key = nullptr) {
  Call c = {};
  c.job = job;
  c.entry = entry;
  c.key = key;
  c.value = value;
  tcpip_api_call(run, &c.base);
}

void responderBegin(const char *host) {
  strlcpy(hostName, host, sizeof(hostName));
  call(J_INIT);
  started = true;
}

// Once a second is often enough to notice an interface that came up or changed.
void responderHandle() {
  static uint32_t last = 0;
  if (!started || millis() - last < 1000) return;
  last = millis();
  call(J_POLL);
}

// Called from setup(), before the first responderHandle(): no interface has joined yet.
Entry *responderAdd(const char *type, uint16_t port) {
  if (entryCount == SERVICES) return nullptr;
  Entry &e = entries[entryCount];
  e.type = type;
  e.port = port;
  entryCount++;
  return &e;
}

void responderText(Entry *s, const char *key, const char *value) {
  if (s && started) call(J_TEXT, value, s, key);
}

void responderRename(const char *host) {
  if (started) call(J_RENAME, host);
}

void responderAnnounce() {
  if (started) call(J_ANNOUNCE);
}
}
