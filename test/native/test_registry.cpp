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
  ~Fake() override { trace += std::string("delete-") + tag_ + " "; }
  ProtoId id() const override { return id_; }
  const char *name() const override { return tag_; }
  LineSettings line() const override { return LineSettings{baud_, 8, 'E', 1}; }
  void begin() override { trace += std::string("begin-") + tag_ + " "; }
  void end() override { trace += std::string("end-") + tag_ + " "; }
  void loop() override {}
  bool linkUp() const override { return false; }
  bool busy() const override { return false; }
  KeyMask failedKeys() const override { return failed; }
  uint32_t failed = 0;
  KeyMask replacedKeys() const override { return replaced; }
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
  void setListenOnly(bool on) override { listening = on; }
  bool listening = false;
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

// What the next module of each kind starts with, and whether there is memory for it.
static bool noMemory = false;
static Fake *made = nullptr;
static AcProtocol *make(ProtoId id, uint32_t baud, const char *tag) {
  if (noMemory) return nullptr;
  trace += std::string("new-") + tag + " ";
  made = new Fake(id, baud, tag);
  return made;
}
static AcProtocol *makeA() { return make(PROTO_AUX, 4800, "a"); }
static AcProtocol *makeM() { return make(PROTO_MIDEA, 9600, "m"); }
static const ProtoModule A = {PROTO_AUX, "a", makeA}, M = {PROTO_MIDEA, "m", makeM};

static Fake &running() { return *static_cast<Fake *>(protoActive()); }

int main() {
  expect(!protoRegistered(PROTO_AUX) && protoActive() == nullptr, "empty at start");
  protoActivate(PROTO_AUX);
  expect(protoActive() == nullptr && trace.empty(), "unregistered id does nothing");

  protoRegister(A);
  protoRegister(M);
  expect(protoRegistered(PROTO_AUX) && protoRegistered(PROTO_MIDEA) && std::string(protoName(PROTO_MIDEA)) == "m",
         "lookup by id");
  expect(!protoRegistered(PROTO_NONE) && !protoRegistered(PROTO_TCL) && protoName(PROTO_TCL) == nullptr,
         "no module for none / unregistered");
  expect(!protoRegistered(static_cast<ProtoId>(200)), "id out of range");
  expect(trace.empty(), "registering creates nothing");

  protoActivate(PROTO_AUX);
  expect(protoActive() == made && protoActive()->id() == PROTO_AUX && trace == "new-a open4800 begin-a ",
         "created, open before begin");

  trace.clear();
  protoActivate(PROTO_AUX);
  expect(protoActive() == made && trace == "end-a open4800 begin-a ", "the same id starts the module over");

  trace.clear();
  protoActivate(PROTO_MIDEA);
  expect(trace == "end-a delete-a new-m open9600 begin-m ", "the old module is gone before the new one is made");

  trace.clear();
  protoActivate(PROTO_NONE);
  expect(protoActive() == nullptr && trace == "end-m delete-m ", "none ends and deletes the running module");

  protoActivate(PROTO_AUX);
  trace.clear();
  protoActivate(PROTO_HAIER);
  expect(protoActive() == nullptr && trace == "end-a delete-a ", "unregistered id ends the running module");

  trace.clear();
  uartOk = false;
  protoActivate(PROTO_AUX);
  expect(protoActive() == nullptr && trace == "new-a open4800 delete-a ", "no begin and no module without a UART");
  uartOk = true;

  trace.clear();
  noMemory = true;
  protoActivate(PROTO_AUX);
  expect(protoActive() == nullptr && trace.empty() && protoError() &&
             std::string(protoError()) == "no memory for the protocol module",
         "no memory is reported");
  noMemory = false;
  protoActivate(PROTO_AUX);
  expect(protoActive() && protoError() == nullptr, "and forgotten by the next switch");

  bridgePaused = true;
  protoActivate(PROTO_MIDEA);
  expect(running().paused, "a new module takes over the bridge pause");
  bridgePaused = false;
  protoActivate(PROTO_AUX);
  protoActivate(PROTO_MIDEA);
  expect(!running().paused, "and the end of it");

  protoSetListenOnly(true);
  expect(running().listening, "listen only holds for the running module");
  protoActivate(PROTO_AUX);
  expect(running().listening, "and for the next one");
  protoSetListenOnly(false);
  expect(!running().listening, "off again");
  protoActivate(PROTO_MIDEA, true);
  expect(running().listening, "listen only set with the switch");
  protoSetListenOnly(false);
  protoActivate(PROTO_NONE);

  // What a stopped module had failed is kept until it is asked for, once.
  protoDroppedKeys();
  protoActivate(PROTO_MIDEA);
  running().failed = 5;
  protoActivate(PROTO_AUX);
  running().failed = 2;
  protoActivate(PROTO_NONE);
  expect(protoDroppedKeys() == 7, "the failed keys of the stopped modules");
  expect(protoDroppedKeys() == 0, "given once");

  // Round 22 R22-6: with them, which of them had been replaced; a later module's plain failure of a key wins.
  KeyMask replaced = 99;
  protoActivate(PROTO_MIDEA);
  running().failed = running().replaced = 5;
  protoActivate(PROTO_AUX);
  running().failed = 2;
  protoActivate(PROTO_NONE);
  expect(protoDroppedKeys(&replaced) == 7 && replaced == 5, "replaced keys of the stopped modules");
  expect(protoDroppedKeys(&replaced) == 0 && replaced == 0, "replaced keys given once");
  protoActivate(PROTO_MIDEA);
  running().failed = running().replaced = 5;
  protoActivate(PROTO_AUX);
  running().failed = 1;
  protoActivate(PROTO_NONE);
  expect(protoDroppedKeys(&replaced) == 5 && replaced == 4, "the later plain failure of a key");

  if (failures) { printf("%d failure(s)\n", failures); return 1; }
  printf("registry tests passed\n");
  return 0;
}
