// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// registry.cpp - protocol module table and switching (see registry.h).
#include "registry.h"
#include "../acuart.h"
#include "../bridge.h"

static const ProtoModule *table[PROTO_TCL + 1];  // indexed by ProtoId; entry PROTO_NONE stays empty
static AcProtocol *active = nullptr;             // the only module that exists
static KeyMask dropped = 0, droppedReplaced = 0;  // protoDroppedKeys()
static bool listening = false;                    // protoSetListenOnly()
static const char *error = nullptr;               // protoError()

static const ProtoModule *moduleOf(ProtoId id) { return id <= PROTO_TCL ? table[id] : nullptr; }

void protoRegister(const ProtoModule &m) {
  if (m.id == PROTO_NONE || m.id > PROTO_TCL) return;
  table[m.id] = &m;
}

bool protoRegistered(ProtoId id) { return moduleOf(id) != nullptr; }

const char *protoName(ProtoId id) { return moduleOf(id) ? moduleOf(id)->name : nullptr; }

AcProtocol *protoActive() { return active; }

const char *protoError() { return error; }

void protoSetListenOnly(bool on) {
  listening = on;
  if (active) active->setListenOnly(on);
}

KeyMask protoDroppedKeys(KeyMask *replaced) {
  const KeyMask keys = dropped;
  if (replaced) *replaced = droppedReplaced;
  dropped = droppedReplaced = 0;
  return keys;
}

void protoActivate(ProtoId id) {
  error = nullptr;
  // The old module stops first: the line settings are about to change under it, and its memory is for the new one.
  AcProtocol *p = nullptr;
  if (active) {
    active->end();
    const KeyMask failed = active->failedKeys();
    dropped |= failed;
    droppedReplaced = (droppedReplaced & ~failed) | active->replacedKeys();
    if (active->id() == id) p = active;
    else delete active;
    active = nullptr;
  }
  const ProtoModule *m = moduleOf(id);
  if (!m) return;  // p is then nullptr: an existing module has a registered id
  if (!p) p = m->create();
  if (!p) {
    error = "no memory for the protocol module";
    return;
  }
  p->setListenOnly(listening);
  if (!acUartOpen(p->line())) {
    delete p;
    return;
  }
  active = p;
  // The module takes over the bridge pause before its first loop(): a client that owns the line keeps it across a
  // switch of module.
  active->setPaused(bridgeEnginePaused());
  active->begin();
}

void protoActivate(ProtoId id, bool listenOnly) {
  listening = listenOnly;
  if (active && active->id() == id) active->setListenOnly(listenOnly);  // before end(): what waits is not sent
  protoActivate(id);
}
