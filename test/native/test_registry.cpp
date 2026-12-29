// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of src/proto/registry.cpp with two fake protocol modules and a fake UART.
#include <cstdio>
#include <string>
#include "acuart.h"
#include "bridge.h"
#include "proto/registry.h"

static std::string trace;  // order of the calls made by the registry
static bool uartOk = true;
static bool bridgePaused = false;
bool bridgeEnginePaused() { return bridgePaused; }

bool acUartOpen(const LineSettings &l) {
  trace += "open" + std::to_string(l.baud) + " ";
  return uartOk;
}

class Fake : public AcProtocol {
 public:
  Fake(ProtoId id, uint32_t baud, const char *tag) : id_(id), baud_(baud), tag_(tag), st_() {}
  ProtoId id() const override { return id_; }
  const char *name() const override { return tag_; }
  LineSettings line() const override { return LineSettings{baud_, 8, 'E', 1}; }
  void begin() override { trace += std::string("begin-") + tag_ + " "; }
  void end() override { trace += std::string("end-") + tag_ + " "; }
  void loop() override {}
  bool linkUp() const override { return false; }
  bool busy() const override { return false; }
  uint32_t failedKeys() const override { return failed; }
  uint32_t failed = 0;
  uint32_t replacedKeys() const override { return replaced; }
  uint32_t replaced = 0;
  void numbered(uint16_t) override {}
  uint16_t unfinished() const override { return 0; }
  const ClimateState &state() const override { return st_; }
  uint32_t caps() const override { return 0; }
  void targetRange(ClMode, float &lo, float &hi) const override { lo = 16.0f; hi = 30.0f; }
  bool apply(const ClimateCommand &, String &) override { return false; }
  void extrasJson(String &) const override {}
  bool applyExtra(const String &, const String &, String &) override { return false; }
  size_t probe(uint8_t *, size_t) const override { return 0; }
  bool frameSeen() const override { return false; }
  void setListenOnly(bool) override {}
  void setPaused(bool on) override { paused = on; }
  bool paused = false;
  uint32_t trafficCount() const override { return 0; }

 private:
  ProtoId id_;
  uint32_t baud_;
  const char *tag_;
  ClimateState st_;
};

static int failures = 0;
static void expect(bool ok, const char *what) {
  if (!ok) { printf("FAIL: %s (trace: %s)\n", what, trace.c_str()); failures++; }
}

int main() {
  Fake a(PROTO_AUX, 4800, "a"), m(PROTO_MIDEA, 9600, "m");
  expect(protoById(PROTO_AUX) == nullptr && protoActive() == nullptr, "empty at start");
  protoActivate(PROTO_AUX);
  expect(protoActive() == nullptr && trace.empty(), "unregistered id does nothing");

  protoRegister(a);
  protoRegister(m);
  expect(protoById(PROTO_AUX) == &a && protoById(PROTO_MIDEA) == &m, "lookup by id");
  expect(protoById(PROTO_NONE) == nullptr && protoById(PROTO_TCL) == nullptr, "no module for none / unregistered");
  expect(protoById(static_cast<ProtoId>(200)) == nullptr, "id out of range");

  protoActivate(PROTO_AUX);
  expect(protoActive() == &a && trace == "open4800 begin-a ", "open before begin");

  trace.clear();
  protoActivate(PROTO_MIDEA);
  expect(protoActive() == &m && trace == "end-a open9600 begin-m ", "end, open, begin on a switch");

  trace.clear();
  protoActivate(PROTO_NONE);
  expect(protoActive() == nullptr && trace == "end-m ", "none ends the running module");

  protoActivate(PROTO_AUX);
  trace.clear();
  protoActivate(PROTO_HAIER);
  expect(protoActive() == nullptr && trace == "end-a ", "unregistered id ends the running module");

  trace.clear();
  uartOk = false;
  protoActivate(PROTO_AUX);
  expect(protoActive() == nullptr && trace == "open4800 ", "no begin when the UART does not open");

  uartOk = true;
  bridgePaused = true;
  protoActivate(PROTO_MIDEA);
  expect(m.paused, "a new module takes over the bridge pause");
  bridgePaused = false;
  protoActivate(PROTO_AUX);
  protoActivate(PROTO_MIDEA);
  expect(!m.paused, "and the end of it");

  // What a stopped module had failed is kept until it is asked for, once.
  protoDroppedKeys();
  m.failed = 5;
  protoActivate(PROTO_AUX);
  a.failed = 2;
  protoActivate(PROTO_NONE);
  expect(protoDroppedKeys() == 7, "the failed keys of the stopped modules");
  expect(protoDroppedKeys() == 0, "given once");

  // Round 22 R22-6: with them, which of them had been replaced; a later module's plain failure of a key wins.
  uint32_t replaced = 99;
  m.failed = 5;
  m.replaced = 5;
  a.failed = 2;
  a.replaced = 0;
  protoActivate(PROTO_MIDEA);
  protoActivate(PROTO_AUX);
  protoActivate(PROTO_NONE);
  expect(protoDroppedKeys(&replaced) == 7 && replaced == 5, "replaced keys of the stopped modules");
  expect(protoDroppedKeys(&replaced) == 0 && replaced == 0, "replaced keys given once");
  protoActivate(PROTO_MIDEA);
  a.failed = 1;
  protoActivate(PROTO_AUX);
  protoActivate(PROTO_NONE);
  expect(protoDroppedKeys(&replaced) == 5 && replaced == 4, "the later plain failure of a key");
  a.failed = 0;
  m.failed = m.replaced = 0;

  if (failures) { printf("%d failure(s)\n", failures); return 1; }
  printf("registry tests passed\n");
  return 0;
}
